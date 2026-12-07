# SPDX-License-Identifier: GPL-2.0-only
"""Read-only kernel regulatory preflight and bounded Wi-Fi recovery."""
import math
import os
import re
import subprocess
import time
from pathlib import Path


def regulatory_sections(reg):
    sections = {}
    section = None
    for line in reg.splitlines():
        line = line.strip()
        if line == 'global':
            section = 'global'
            self_managed = False
        elif match := re.fullmatch(r'phy#(\d+)(?:\s+\(([^)]*)\))?', line):
            section = 'phy' + match[1]
            self_managed = match[2] == 'self-managed'
        elif match := re.match(r'^country ([A-Z0-9]{2}):', line):
            if section is not None:
                if section in sections:
                    raise RuntimeError('ambiguous kernel regulatory domain')
                sections[section] = (match[1], self_managed, [])
        elif line.startswith('(') and section in sections:
            sections[section][2].append(line)
    return sections


def effective_country(reg, phy):
    sections = regulatory_sections(reg)
    return sections.get(phy, sections.get('global', ('unknown', False, [])))[0]


def channel_frequency(ch):
    return (2407 if ch <= 13 else 5000) + 5 * ch


# Only unconditional 20 MHz operation is covered. Width-related flags
# for wider channels are harmless; unknown flags fail closed.
WIDTH_FLAGS = {'AUTO-BW', 'NO-HT40MINUS', 'NO-HT40PLUS', 'NO-HT40',
               'NO-80MHZ', 'NO-160MHZ', 'NO-320MHZ'}
RULE = re.compile(r'^\(\s*(\d+(?:\.\d+)?)\s*-\s*(\d+(?:\.\d+)?)'
                  r'\s*@\s*(\d+(?:\.\d+)?)\s*\),\s*'
                  r'\(\s*(?:N/A|\d+(?:\.\d+)?)\s*,\s*'
                  r'(-?\d+(?:\.\d+)?)\s*\),\s*\(N/A\)(.*)$')


def rule_power(lines, ch, label):
    freq = channel_frequency(ch)
    limits = []
    for line in lines:
        match = RULE.fullmatch(line)
        if not match:
            # Rules with CAC times or unsupported formats do not authorize TX.
            continue
        low, high, width, power = map(float, match.groups()[:4])
        if low > freq - 10 or high < freq + 10 or width < 20:
            continue
        flags = {flag.strip().upper() for flag in match[5].split(',') if flag.strip()}
        if flags <= WIDTH_FLAGS:
            limits.append(power)
    if not limits:
        raise RuntimeError(f'{label} has no unconditional 20 MHz rule for channel {ch}; no takeover')
    return min(limits)


def check_channels(info, channels):
    powers = {}
    for ch in sorted(set(channels)):
        freq = channel_frequency(ch)
        # iw may print a zero kHz frequency offset as .0 or .000.
        # Match exact centers only, not arbitrary fractional frequencies.
        pattern = re.compile(r'[ \t]*\*[ \t]+' + str(freq) + r'(?:\.0+)?[ \t]+MHz[ \t]+\[' +
                             str(ch) + r'\]([^\r\n]*)')
        rows = set()
        candidates = []
        for line in info.splitlines():
            match = pattern.fullmatch(line)
            if match:
                rows.add(' '.join(match[1].lower().split()))
            if line.lstrip().startswith('*') and re.search(r'\bMHz[ \t]+\[' + str(ch) + r'\]', line):
                candidates.append(line.strip())
        if len(rows) != 1:
            detail = '; '.join(repr(line[:240]) for line in candidates[:6]) or 'none'
            raise RuntimeError(f'kernel channel {ch} ({freq} MHz): {len(rows)} distinct exact entries; '
                               f'channel-number rows: {detail}; no takeover')
        # Duplicate identical records from a split wiphy dump are harmless.
        # Different power/restriction records remain ambiguous and fail closed.
        flags = next(iter(rows))
        if any(flag in flags for flag in ('disabled', 'no ir', 'no-ir', 'radar', 'no 20mhz',
                                         'no 20 mhz', 'no-20mhz', 'passive', 'indoor', 'no outdoor')):
            raise RuntimeError(f'kernel channel {ch} is restricted or requires radar handling; no takeover')
        match = re.search(r'\(\s*(-?\d+(?:\.\d+)?)\s+dbm\s*\)', flags)
        if not match:
            raise RuntimeError(f'kernel channel {ch} has no TX power limit; no takeover')
        powers[ch] = float(match[1])
    return powers


def check_regulatory(reg, info, phy, country, channels):
    sections = regulatory_sections(reg)
    global_domain, _, global_rules = sections.get('global', ('unknown', False, []))
    domain, self_managed, phy_rules = sections.get(phy, (global_domain, False, global_rules))
    powers = check_channels(info, channels)
    if any(ch > 14 for ch in channels):
        if not re.fullmatch(r'[A-Z]{2}', country) or country == 'ZZ' or global_domain != country:
            raise RuntimeError(f'global country={global_domain}, declared={country or "unset"}; '
                               '5 GHz refused before takeover')
        if domain != country and (not self_managed or not re.fullmatch(r'[A-Z]{2}', domain) or domain == 'ZZ'):
            raise RuntimeError(f'kernel {phy} country={domain} is not a known self-managed domain; no takeover')
        for ch, power in powers.items():
            limit = min(rule_power(global_rules, ch, 'global ' + country),
                        rule_power(phy_rules, ch, phy + ' ' + domain))
            if power > limit:
                raise RuntimeError(f'kernel channel {ch} power {power:g} dBm exceeds '
                                   f'common limit {limit:g} dBm; no takeover')
    return domain


def common_power_plan(reg, info, phy, country, awdl, sta):
    """Derive a conservative device-wide cap; never use a caller-supplied dBm."""
    channels = [awdl, sta]
    domain = check_regulatory(reg, info, phy, country, channels)
    if not any(ch > 14 for ch in channels):
        return ''
    if domain != country and (awdl, sta) != (6, 149):
        raise RuntimeError('different PHY country supported only for AWDL 6 / STA 149 trial')
    # Recheck every overlapping rule, including partial overlaps, for
    # restrictions which a permissive full-width rule alone cannot negate.
    sections = regulatory_sections(reg)
    domains = [sections['global'], sections.get(phy, sections['global'])]
    powers = check_channels(info, channels)
    limits = list(powers.values())
    for ch in set(channels):
        freq = channel_frequency(ch)
        for cc, _, rules in domains:
            limits.append(rule_power(rules, ch, cc))
            for line in rules:
                bounds = re.match(r'^\(\s*(\d+(?:\.\d+)?)\s*-\s*(\d+(?:\.\d+)?)', line)
                if not bounds:
                    raise RuntimeError('unrecognized regulatory rule; no power plan')
                low, high = map(float, bounds.groups())
                if low >= freq + 10 or high <= freq - 10:
                    continue
                match = RULE.fullmatch(line)
                if not match:
                    raise RuntimeError(f'channel {ch}: overlapping conditional rule; no power plan')
                flags = {flag.strip().upper() for flag in match[5].split(',') if flag.strip()}
                if float(match[3]) < 20 or not flags <= WIDTH_FLAGS:
                    raise RuntimeError(f'channel {ch}: overlapping restricted rule; no power plan')
                limits.append(float(match[4]))
    # The command uses 1/8 dBm. Stay at least 6 dB below the minimum
    # reported limit, with a hard 16 dBm ceiling for this initial trial.
    # This is a software cap, not a measurement or RF certification.
    cap = min(16, math.floor(min(limits) - 6))
    if cap < 1:
        raise RuntimeError('insufficient margin for bounded power trial')
    return f'{country}:{domain}:{awdl}:{sta}:{cap * 8}'


def inspect_kernel(iface, country, channels):
    phy = (Path('/sys/class/net') / iface / 'phy80211').resolve(strict=True).name
    if not re.fullmatch(r'phy\d+', phy):
        raise RuntimeError('cannot identify kernel Wi-Fi PHY')
    try:
        env = {**os.environ, 'LC_ALL': 'C'}
        reg = subprocess.check_output(['iw', 'reg', 'get'], text=True, timeout=5, env=env)
        info = subprocess.check_output(['iw', 'phy', phy, 'info'], text=True, timeout=5, env=env)
    except FileNotFoundError as exc:
        raise RuntimeError('install iw on the Linux host for read-only preflight') from exc
    domain = check_regulatory(reg, info, phy, country, channels)
    print(f'P4 kernel regulatory preflight PASS: {phy}, country={domain}, channels={sorted(set(channels))}', flush=True)
    # Caller supplies [STA channel, AWDL channel] in this order.
    plan = common_power_plan(reg, info, phy, country, channels[1], channels[0])
    if plan:
        cap = int(plan.rsplit(':', 1)[1]) / 8
        print(f'P4 bounded power plan: {country}/{domain}, channels={sorted(set(channels))}, '
              f'device cap={cap:g} dBm requested; firmware profile and cap command must pass', flush=True)
    return plan


def restore_wifi(bdf, profile, pci_interface, nm, gateway, reachable, timeout=30,
                 clock=time.monotonic, sleep=time.sleep):
    """Wait for both the re-created netdev and NetworkManager; handle renames."""
    deadline = clock() + timeout
    while clock() < deadline:
        try:
            iface = pci_interface(bdf)
            current = nm('-g', 'GENERAL.CON-UUID', 'device', 'show', iface, timeout=3)
            if current != profile:
                remaining = deadline - clock()
                if remaining < 2:
                    break
                wait = min(10, max(1, int(remaining) - 1))
                nm('--wait', str(wait), 'connection', 'up', 'uuid', profile,
                   'ifname', iface, timeout=wait+1)
                current = nm('-g', 'GENERAL.CON-UUID', 'device', 'show', iface, timeout=3)
            if current == profile:
                addr, _ = gateway(iface)
                if reachable(iface, addr):
                    return iface
        except (RuntimeError, OSError, ValueError, subprocess.SubprocessError):
            # sysfs can be ready before NM's Device object exists, and udev
            # may rename it between queries. Re-resolve from the PCI BDF.
            pass
        sleep(0.5)
    raise RuntimeError('iwlwifi restored, but original Wi-Fi profile/gateway not confirmed; check nmcli device status')
