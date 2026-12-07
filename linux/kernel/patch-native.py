#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Harden only the private pinned Owly build, never installed Owly."""
import sys
from pathlib import Path

OLD = '        rtnl.set_up(index, true)?;'
NEW = '''        // NekoDrop private trial: disable routing/autoconfiguration on the new TAP.
        for key in ["accept_ra", "autoconf", "forwarding"] {
            std::fs::write(format!("/proc/sys/net/ipv6/conf/{tap}/{key}"), "0")?;
        }
        std::fs::write(format!("/proc/sys/net/ipv4/conf/{tap}/forwarding"), "0")?;
        let mut unmanaged = false;
        for _ in 0..8 {
            if std::process::Command::new("nmcli")
                .args(["--wait", "3", "device", "set", tap, "managed", "no"])
                .output()?.status.success() {
                unmanaged = true;
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(250));
        }
        if !unmanaged { return Err(io::Error::other("new TAP was not released by NetworkManager")); }
        rtnl.set_up(index, true)?;'''
FLAGS = '(IFF_TAP | IFF_NO_PI).to_ne_bytes()'
EXCL = '(IFF_TAP | IFF_NO_PI | (0x8000u16 as libc::c_short)).to_ne_bytes()'


def patch(source):
    for anchor in (OLD, FLAGS):
        if source.count(anchor) != 1:
            raise RuntimeError('pinned native.rs anchor missing or ambiguous')
    return source.replace(OLD, NEW).replace(FLAGS, EXCL)


if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        fixture = OLD + '\n' + FLAGS
        result = patch(fixture)
        assert result.count(OLD) == 1 and 'accept_ra' in result and EXCL in result
        for bad in ('', fixture + fixture, result):
            try:
                patch(bad)
            except RuntimeError:
                pass
            else:
                raise AssertionError('ambiguous/missing anchor accepted')
        print('Private Owly TAP hardening patch fixture PASS')
    elif len(sys.argv) == 2:
        path = Path(sys.argv[1])
        path.write_text(patch(path.read_text()))
    else:
        raise SystemExit('usage: patch-native.py native.rs | --self-test')
