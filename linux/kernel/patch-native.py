#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Harden the private pinned Owly build; optionally isolate its TAP."""
import sys
from pathlib import Path

REPLACEMENTS = [
    [
        "        let monitor_index = if_index(monitor)?;",
        "        Self::start_in_netns(monitor, tap, cfg, peers, None)\n    }\n\n    /// Private NekoDrop trial entry. The monitor and air socket stay in the host.\n    pub fn start_in_netns(\n        monitor: &str, tap: &str, cfg: Config,\n        peers: watch::Sender<Vec<PeerInfo>>, namespace: Option<&std::fs::File>,\n    ) -> io::Result<Native> {\n        let monitor_index = if_index(monitor)?;"
    ],
    [
        "        let tap_fd = open_tap(tap)?;\n        let index = if_index(tap)?;\n        // No address of the kernel's own beside ours.\n        let _ = std::fs::write(format!(\"/proc/sys/net/ipv6/conf/{tap}/addr_gen_mode\"), \"1\");\n        let _ = std::fs::write(format!(\"/proc/sys/net/ipv6/conf/{tap}/accept_dad\"), \"0\");\n        let mac = cfg.addr;\n        rtnl.set_mac(index, mac)?;\n        rtnl.set_mtu(index, TAP_MTU)?;\n        rtnl.add_link_local_nodad(index, mac.link_local())?;\n        rtnl.set_up(index, true)?;",
        "        let mac = cfg.addr;\n        let (tap_fd, index, rtnl) = if let Some(namespace) = namespace {\n            let namespace = namespace.try_clone()?;\n            let name = tap.to_owned();\n            // Only this short-lived thread changes namespace. Its TAP and\n            // rtnetlink socket remain bound to that namespace after it exits.\n            std::thread::Builder::new().name(\"neko-tap-netns\".into()).spawn(move || {\n                enter_trial_netns(&namespace)?;\n                create_trial_tap(&name, mac, true)\n            })?.join().map_err(|_| io::Error::other(\"TAP namespace thread panicked\"))??\n        } else {\n            create_trial_tap(tap, mac, false)?\n        };"
    ],
    [
        "/// The monitor interface's packet socket.",
        "#[allow(unsafe_code)]\nfn enter_trial_netns(namespace: &std::fs::File) -> io::Result<()> {\n    use std::os::unix::fs::MetadataExt;\n    let host = std::fs::metadata(\"/proc/thread-self/ns/net\")?;\n    let target = namespace.metadata()?;\n    if (host.dev(), host.ino()) == (target.dev(), target.ino()) {\n        return Err(io::Error::other(\"discovery namespace is the host namespace\"));\n    }\n    // SAFETY: namespace is a live file descriptor; setns affects only this thread.\n    if unsafe { nix::libc::setns(namespace.as_raw_fd(), nix::libc::CLONE_NEWNET) } != 0 {\n        return Err(io::Error::last_os_error());\n    }\n    let now = std::fs::metadata(\"/proc/thread-self/ns/net\")?;\n    if (now.dev(), now.ino()) != (target.dev(), target.ino()) {\n        return Err(io::Error::other(\"TAP namespace switch not confirmed\"));\n    }\n    Ok(())\n}\n\nfn create_trial_tap(tap: &str, mac: MacAddr, isolated: bool) -> io::Result<(OwnedFd, u32, Rtnl)> {\n    let mut rtnl = Rtnl::open()?;\n    let tap_fd = open_tap(tap)?;\n    let index = if_index(tap)?;\n    let write = |key: &str, value: &str| {\n        std::fs::write(format!(\"/proc/sys/net/ipv6/conf/{tap}/{key}\"), value)\n    };\n    if isolated {\n        write(\"disable_ipv6\", \"0\")?;\n        write(\"addr_gen_mode\", \"1\")?;\n        write(\"accept_dad\", \"0\")?;\n    } else {\n        let _ = write(\"addr_gen_mode\", \"1\");\n        let _ = write(\"accept_dad\", \"0\");\n    }\n    rtnl.set_mac(index, mac)?;\n    rtnl.set_mtu(index, TAP_MTU)?;\n    rtnl.add_link_local_nodad(index, mac.link_local())?;\n    for key in [\"accept_ra\", \"autoconf\", \"forwarding\"] { write(key, \"0\")?; }\n    std::fs::write(format!(\"/proc/sys/net/ipv4/conf/{tap}/forwarding\"), \"0\")?;\n    // The host NM cannot manage a TAP in the isolated namespace. Never\n    // send a host nmcli request for its name (awdl0).\n    if !isolated {\n        let mut unmanaged = false;\n        for _ in 0..8 {\n            if std::process::Command::new(\"nmcli\")\n                .args([\"--wait\", \"3\", \"device\", \"set\", tap, \"managed\", \"no\"])\n                .output()?.status.success() {\n                unmanaged = true;\n                break;\n            }\n            std::thread::sleep(std::time::Duration::from_millis(250));\n        }\n        if !unmanaged { return Err(io::Error::other(\"new TAP was not released by NetworkManager\")); }\n    }\n    rtnl.set_up(index, true)?;\n    Ok((tap_fd, index, rtnl))\n}\n\n/// The monitor interface's packet socket."
    ],
    [
        "(IFF_TAP | IFF_NO_PI).to_ne_bytes()",
        "(IFF_TAP | IFF_NO_PI | (0x8000u16 as libc::c_short)).to_ne_bytes()"
    ]
]

def patch(source):
    for old, new in REPLACEMENTS:
        if source.count(old) != 1:
            raise RuntimeError('pinned native.rs anchor missing or ambiguous: ' + old[:80])
        source = source.replace(old, new)
    return source

if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        fixture = '\n'.join(old for old, _ in REPLACEMENTS)
        result = patch(fixture)
        assert 'start_in_netns' in result and 'enter_trial_netns' in result
        assert 'accept_ra' in result and '0x8000u16' in result
        assert 'create_trial_tap(&name, mac, true)' in result and 'if !isolated' in result
        for bad in ('', fixture + fixture, result):
            try:
                patch(bad)
            except RuntimeError:
                pass
            else:
                raise AssertionError('ambiguous/missing anchor accepted')
        print('Private Owly TAP hardening and namespace patch fixture PASS')
    elif len(sys.argv) == 2:
        path = Path(sys.argv[1])
        path.write_text(patch(path.read_text()))
    else:
        raise SystemExit('usage: patch-native.py native.rs | --self-test')
