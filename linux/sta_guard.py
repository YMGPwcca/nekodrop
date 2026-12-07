# SPDX-License-Identifier: GPL-2.0-only
"""Read-only kernel regulatory preflight and bounded Wi-Fi recovery."""
import re
import subprocess
import time
from pathlib import Path


def effective_country(reg, phy):
    section = None
    countries = {}
    for line in reg.splitlines():
        line = line.strip()
        if line == 'global':
            section = 'global'
        elif match := re.fullmatch(r'phy#(\d+)(?:\s+\([^)]*\))?', line):
            section = 'phy' + match[1]
        elif match := re.match(r'^country ([A-Z0-9]{2}):', line):
            if section is not None:
                if section in countries:
                    raise RuntimeError('ambiguous kernel regulatory domain')
                countries[section] = match[1]
    return countries.get(phy, countries.get('global', 'unknown'))


def check_channels(info, channels):
    for ch in sorted(set(channels)):
        freq = (2407 if ch <= 13 else 5000) + 5 * ch
        rows = re.findall(r'^\s*\*\s+' + str(freq) + r'\s+MHz\s+\[' + str(ch) +
                          r'\]([^\r\n]*)$', info, re.MULTILINE)
        if len(rows) != 1:
            raise RuntimeError(f'kernel has no unambiguous channel {ch} entry; no takeover')
        flags = rows[0].lower()
        if any(flag in flags for flag in ('disabled', 'no ir', 'radar', 'no 20mhz', 'no 20 mhz')):
            raise RuntimeError(f'kernel channel {ch} is restricted or requires radar handling; no takeover')
        if not re.search(r'\(\s*\d+(?:\.\d+)?\s+dbm\s*\)', flags):
            raise RuntimeError(f'kernel channel {ch} has no TX power limit; no takeover')


def check_regulatory(reg, info, phy, country, channels):
    domain = effective_country(reg, phy)
    if any(ch > 14 for ch in channels):
        if not re.fullmatch(r'[A-Z]{2}', country) or country == 'ZZ' or domain != country:
            raise RuntimeError(f'kernel {phy} country={domain}, declared={country or "unset"}; '
                               '5 GHz refused before takeover. Check actual router region or use 2.4 GHz.')
    check_channels(info, channels)
    return domain


def inspect_kernel(iface, country, channels):
    phy = (Path('/sys/class/net') / iface / 'phy80211').resolve(strict=True).name
    if not re.fullmatch(r'phy\d+', phy):
        raise RuntimeError('cannot identify kernel Wi-Fi PHY')
    try:
        reg = subprocess.check_output(['iw', 'reg', 'get'], text=True, timeout=5)
        info = subprocess.check_output(['iw', 'phy', phy, 'info'], text=True, timeout=5)
    except FileNotFoundError as exc:
        raise RuntimeError('install iw on the Linux host for read-only preflight') from exc
    domain = check_regulatory(reg, info, phy, country, channels)
    print(f'P4 kernel regulatory preflight PASS: {phy}, country={domain}, channels={sorted(set(channels))}', flush=True)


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
