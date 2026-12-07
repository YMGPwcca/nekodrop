#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read-only preflight for the future Intel PCI/VFIO backend. Never binds a driver."""
import argparse
import json
from pathlib import Path


def read(path):
    try:
        return path.read_text().strip()
    except OSError:
        return None


def link_name(path):
    try:
        return path.resolve(strict=True).name
    except OSError:
        return None


def scan(sysfs):
    cards = []
    for dev in sorted((sysfs / 'bus/pci/devices').glob('*')):
        if read(dev / 'vendor') != '0x8086' or read(dev / 'class') != '0x028000':
            continue
        group = link_name(dev / 'iommu_group')
        members = sorted(p.name for p in (dev / 'iommu_group/devices').glob('*')) if group else []
        cards.append({
            'bdf': dev.name,
            'pci_id': '8086:' + (read(dev / 'device') or 'unknown').removeprefix('0x'),
            'subsystem_vendor': read(dev / 'subsystem_vendor'),
            'subsystem_device': read(dev / 'subsystem_device'),
            'driver': link_name(dev / 'driver'),
            'iommu_group': group,
            'group_members': members,
            'single_device_group': len(members) == 1 and members[0] == dev.name,
            'interfaces': sorted(p.name for p in (dev / 'net').glob('*')),
        })
    return {'intel_wireless_candidates': cards,
            'note': 'Read-only inventory. Not a compatibility verdict. No PCI binding, MMIO or DMA performed.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sysfs', type=Path, default=Path('/sys'), help='sysfs root (also supports test fixtures)')
    args = parser.parse_args()
    if not (args.sysfs / 'bus/pci/devices').is_dir():
        parser.error('PCI sysfs directory not found')
    print(json.dumps(scan(args.sysfs), indent=2))


if __name__ == '__main__':
    main()
