#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read-only kernel coexistence inventory: no scan, interface creation or PCI handoff."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

HEADINGS = (
    'Supported interface modes:',
    'software interface modes (can always be added):',
    'valid interface combinations:',
)


def capability_sections(info):
    """Keep the kernel's raw limits, including wrapped combination lines."""
    sections = {name: [] for name in HEADINGS}
    section = None
    for raw in info.splitlines():
        line = raw.expandtabs(8)
        stripped = line.strip()
        if stripped in sections:
            section = stripped
            indent = len(line) - len(line.lstrip())
        elif stripped and section is not None:
            if len(line) - len(line.lstrip()) <= indent:
                section = None
            else:
                sections[section].append(line[indent + 1:])
    return sections


def handoff_error(keep_wifi, allow_disconnect, accept_handoff):
    if keep_wifi and allow_disconnect:
        return 'choose --keep-wifi or --allow-wifi-disconnect'
    if accept_handoff and not keep_wifi:
        return '--accept-driver-handoff requires --keep-wifi'
    if keep_wifi and not accept_handoff:
        return ('--keep-wifi is an experimental VFIO station trial, not seamless Wi-Fi. '
                'No driver changed. Run linux/kernel_coex.py for a read-only kernel check. '
                'The VFIO trial requires explicit --accept-driver-handoff.')
    if not keep_wifi and not allow_disconnect:
        return 'exclusive probes require --allow-wifi-disconnect'
    return None


def inspect(bdf, sysfs=Path('/sys'), run=subprocess.check_output):
    if not re.fullmatch(r'[0-9a-f]{4}:[0-9a-f]{2}:[01][0-9a-f]\.[0-7]', bdf):
        raise ValueError('invalid PCI BDF')
    dev = sysfs / 'bus/pci/devices' / bdf
    driver = (dev / 'driver').resolve(strict=True).name
    if driver != 'iwlwifi':
        raise RuntimeError('selected PCI device is not bound to iwlwifi; no change made')
    interfaces = [p for p in (dev / 'net').iterdir() if (p / 'phy80211').exists()]
    if len(interfaces) != 1:
        raise RuntimeError('expected exactly one Wi-Fi netdev on the selected PCI device')
    iface = interfaces[0]
    phy = (iface / 'phy80211').resolve(strict=True).name
    if not re.fullmatch(r'phy\d+', phy):
        raise RuntimeError('invalid kernel PHY name')
    kwargs = dict(text=True, timeout=5, env={**os.environ, 'LC_ALL': 'C'})
    link = run(['iw', 'dev', iface.name, 'link'], **kwargs)
    freq = re.search(r'^\s*freq:\s*(\d+(?:\.\d+)?)\s*$', link, re.MULTILINE)
    if not freq:
        raise RuntimeError('selected station is not connected; no change made')
    info = run(['iw', 'phy', phy, 'info'], **kwargs)
    sections = capability_sections(info)
    if not sections[HEADINGS[0]] or not sections[HEADINGS[2]]:
        raise RuntimeError('iw did not expose interface modes/combinations; no change made')
    return iface.name, phy, freq[1], sections


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--bdf', required=True)
    args = p.parse_args()
    try:
        iface, phy, freq, sections = inspect(args.bdf)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        print(f'Kernel coexistence check: {exc}', file=sys.stderr)
        return 1
    print(f'Kernel coexistence inventory: {iface}, {phy}, iwlwifi, STA {freq} MHz')
    for heading, rows in sections.items():
        print(heading)
        for row in rows:
            print(row)
    print('Read-only inventory complete. These are advertised limits, not an AWDL compatibility test.')
    print('No interface created, no scan, no driver handoff. Wi-Fi unchanged.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
