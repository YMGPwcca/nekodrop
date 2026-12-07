#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Aggregate diagnostics in the disposable, pinned Owly trial build only."""
import sys
from pathlib import Path

NATIVE = [
    [
        "use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};",
        "use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};\nuse std::sync::{Arc, atomic::{AtomicU64, AtomicI32, Ordering}};"
    ],
    [
        "    running: Running,\n    /// `awdl0`'s index.",
        "    running: Running,\n    diagnostics: Arc<TrialCounters>,\n    /// `awdl0`'s index."
    ],
    [
        "        let name = tap.to_string();\n        let running = driver::spawn(",
        "        let name = tap.to_string();\n        let diagnostics = Arc::new(TrialCounters::default());\n        let worker_diagnostics = Arc::clone(&diagnostics);\n        let running = driver::spawn("
    ],
    [
        "                    fd: register(air)?,\n                    buf: vec![0; 16 * 1024],",
        "                    fd: register(air)?,\n                    buf: vec![0; 16 * 1024],\n                    mac,\n                    diagnostics: Arc::clone(&worker_diagnostics),"
    ],
    [
        "                    rtnl,\n                    buf: vec![0; 16 * 1024],",
        "                    rtnl,\n                    buf: vec![0; 16 * 1024],\n                    diagnostics: worker_diagnostics,"
    ],
    [
        "        Ok(Native { running, index })",
        "        Ok(Native { running, index, diagnostics })"
    ],
    [
        "    /// Stops the node. `awdl0` goes with its file descriptor, and its",
        "    /// Aggregate counters only: no peer identifiers or captured payloads.\n    pub fn trial_diagnostics(&self) -> String { self.diagnostics.report() }\n\n    /// Stops the node. `awdl0` goes with its file descriptor, and its"
    ],
    [
        "        self.running.stop();",
        "        self.running.stop();\n        eprintln!(\"P4 native final: {}\", self.diagnostics.report());"
    ],
    [
        "/// The monitor interface's packet socket.",
        "// Aggregate observability for this private experiment. These are submission\n// and receive counters, not acknowledgements or evidence of over-air delivery.\n#[derive(Default)]\nstruct TrialCounters {\n    rx_action_freq: [AtomicU64; 5],\n    rx_data_freq: [AtomicU64; 5],\n    rx_data_for_us: AtomicU64,\n    tx_action_submit: AtomicU64,\n    tx_group_submit: AtomicU64,\n    tx_unicast_submit: AtomicU64,\n    tx_retry: AtomicU64,\n    tx_error: AtomicU64,\n    tx_short: AtomicU64,\n    last_tx_errno: AtomicI32,\n    host_ipv6: AtomicU64,\n    host_mdns: AtomicU64,\n    tap_non_ipv6: AtomicU64,\n    peer_ipv6: AtomicU64,\n    peer_mdns: AtomicU64,\n    tap_delivered: AtomicU64,\n    tap_write_error: AtomicU64,\n    neigh_ok: AtomicU64,\n    neigh_error: AtomicU64,\n}\n\nfn count(n: &AtomicU64) { n.fetch_add(1, Ordering::Relaxed); }\nfn value(n: &AtomicU64) -> u64 { n.load(Ordering::Relaxed) }\n\n// The channel in received radiotap metadata, not the configured GO channel.\nfn freq_slot(freq: Option<u16>) -> usize {\n    match freq { Some(2437) => 0, Some(5220) => 1, Some(5745) => 2, Some(_) => 3, None => 4 }\n}\n\n// Count only direct IPv6/UDP headers with source or destination port 5353.\n// Extension-header packets are still counted in total IPv6, not this subset.\nfn ipv6_mdns(packet: &Ipv6Packet) -> bool {\n    let d = &packet.data;\n    d.len() >= 48 && d[0] >> 4 == 6 && d[6] == 17 &&\n        (u16::from_be_bytes([d[40], d[41]]) == 5353 ||\n         u16::from_be_bytes([d[42], d[43]]) == 5353)\n}\n\nimpl TrialCounters {\n    fn report(&self) -> String {\n        let action: [u64; 5] = std::array::from_fn(|i| value(&self.rx_action_freq[i]));\n        let data: [u64; 5] = std::array::from_fn(|i| value(&self.rx_data_freq[i]));\n        format!(concat!(\n            \"rx-action-freq[6,44,149,other,unknown]={:?} rx-data-freq={:?} rx-data-for-us={} \",\n            \"submit-action={} submit-group={} submit-unicast={} retry={} tx-error={} short={} errno={} \",\n            \"host-ipv6={} host-mdns={} tap-non-ipv6={} peer-ipv6={} peer-mdns={} tap-delivered={} tap-write-error={} neigh-ok={} neigh-error={}\"),\n            action, data, value(&self.rx_data_for_us),\n            value(&self.tx_action_submit), value(&self.tx_group_submit), value(&self.tx_unicast_submit),\n            value(&self.tx_retry), value(&self.tx_error), value(&self.tx_short), self.last_tx_errno.load(Ordering::Relaxed),\n            value(&self.host_ipv6), value(&self.host_mdns), value(&self.tap_non_ipv6),\n            value(&self.peer_ipv6), value(&self.peer_mdns), value(&self.tap_delivered),\n            value(&self.tap_write_error), value(&self.neigh_ok), value(&self.neigh_error))\n    }\n}\n\n#[cfg(test)]\nmod neko_diagnostic_tests {\n    use super::*;\n    #[test]\n    fn frequency_and_udp_classification() {\n        assert_eq!([freq_slot(Some(2437)), freq_slot(Some(5220)), freq_slot(Some(5745)), freq_slot(Some(2412)), freq_slot(None)], [0,1,2,3,4]);\n        let mut p = Ipv6Packet { src: MacAddr([2; 6]), dst: MacAddr::BROADCAST, data: vec![0;48] };\n        p.data[0] = 0x60;\n        p.data[6] = 17;\n        p.data[42..44].copy_from_slice(&5353u16.to_be_bytes());\n        assert!(ipv6_mdns(&p));\n        p.data[6] = 6;\n        assert!(!ipv6_mdns(&p));\n        p.data[6] = 17;\n        p.data.truncate(43);\n        assert!(!ipv6_mdns(&p));\n        p.data.resize(48, 0);\n        p.data[40..42].copy_from_slice(&5353u16.to_be_bytes());\n        assert!(ipv6_mdns(&p));\n    }\n}\n\n/// The monitor interface's packet socket."
    ],
    [
        "struct Monitor {\n    fd: AsyncFd<OwnedFd>,\n    buf: Vec<u8>,\n}",
        "struct Monitor {\n    fd: AsyncFd<OwnedFd>,\n    buf: Vec<u8>,\n    mac: MacAddr,\n    diagnostics: Arc<TrialCounters>,\n}"
    ],
    [
        "                    if let Some(rx) = radiotap::parse(&self.buf[..n]) {\n                        return Ok(Received {",
        "                    if let Some(rx) = radiotap::parse(&self.buf[..n]) {\n                        use owly_awdl::frame::{parse, Received as Wire};\n                        match parse(rx.frame) {\n                            Ok(Wire::Action { header, .. }) if header.src != self.mac =>\n                                count(&self.diagnostics.rx_action_freq[freq_slot(rx.freq)]),\n                            Ok(Wire::Data { header, .. }) if header.src != self.mac => {\n                                count(&self.diagnostics.rx_data_freq[freq_slot(rx.freq)]);\n                                if header.dst == self.mac || header.dst.is_multicast() {\n                                    count(&self.diagnostics.rx_data_for_us);\n                                }\n                            }\n                            _ => {}\n                        }\n                        return Ok(Received {"
    ],
    [
        "        match nix::unistd::write(self.fd.get_ref(), &buf) {\n            Ok(_) => Ok(()),\n            Err(nix::errno::Errno::EAGAIN | nix::errno::Errno::ENOBUFS) => Err(frame),\n            Err(e) => {\n                tracing::debug!(\"couldn't inject a frame: {e}\");\n                Ok(())\n            }\n        }",
        "        match nix::unistd::write(self.fd.get_ref(), &buf) {\n            Ok(n) => {\n                if n != buf.len() { count(&self.diagnostics.tx_short); }\n                else if frame.is_action() { count(&self.diagnostics.tx_action_submit); }\n                else if frame.to.is_multicast() { count(&self.diagnostics.tx_group_submit); }\n                else { count(&self.diagnostics.tx_unicast_submit); }\n                Ok(())\n            }\n            Err(nix::errno::Errno::EAGAIN | nix::errno::Errno::ENOBUFS) => {\n                count(&self.diagnostics.tx_retry);\n                Err(frame)\n            }\n            Err(e) => {\n                count(&self.diagnostics.tx_error);\n                self.diagnostics.last_tx_errno.store(e as i32, Ordering::Relaxed);\n                tracing::debug!(\"couldn't inject a frame: {e}\");\n                Ok(())\n            }\n        }"
    ],
    [
        "    rtnl: Rtnl,\n    buf: Vec<u8>,\n}",
        "    rtnl: Rtnl,\n    buf: Vec<u8>,\n    diagnostics: Arc<TrialCounters>,\n}"
    ],
    [
        "                    if let Some(packet) = Ipv6Packet::from_ethernet(&self.buf[..n]) {\n                        return Ok(packet);\n                    }",
        "                    if let Some(packet) = Ipv6Packet::from_ethernet(&self.buf[..n]) {\n                        count(&self.diagnostics.host_ipv6);\n                        if ipv6_mdns(&packet) { count(&self.diagnostics.host_mdns); }\n                        return Ok(packet);\n                    }\n                    count(&self.diagnostics.tap_non_ipv6);"
    ],
    [
        "        let frame = packet.to_ethernet();\n        if let Err(e) = nix::unistd::write(self.fd.get_ref(), &frame)\n            && e != nix::errno::Errno::EAGAIN\n        {\n            tracing::debug!(\"{} refused a packet: {e}\", self.name);\n        }",
        "        count(&self.diagnostics.peer_ipv6);\n        if ipv6_mdns(&packet) { count(&self.diagnostics.peer_mdns); }\n        let frame = packet.to_ethernet();\n        match nix::unistd::write(self.fd.get_ref(), &frame) {\n            Ok(n) if n == frame.len() => count(&self.diagnostics.tap_delivered),\n            Ok(_) => count(&self.diagnostics.tap_write_error),\n            Err(e) => {\n                count(&self.diagnostics.tap_write_error);\n                if e != nix::errno::Errno::EAGAIN {\n                    tracing::debug!(\"{} refused a packet: {e}\", self.name);\n                }\n            }\n        }"
    ],
    [
        "        if let Err(e) = self.rtnl.add_neighbour(self.index, mac.link_local(), mac) {\n            tracing::warn!(\"no neighbour entry for {mac}: {e}\");\n        }",
        "        if let Err(e) = self.rtnl.add_neighbour(self.index, mac.link_local(), mac) {\n            count(&self.diagnostics.neigh_error);\n            tracing::warn!(\"could not install AWDL neighbour: {e}\");\n        } else {\n            count(&self.diagnostics.neigh_ok);\n        }"
    ]
]
DRIVER = [
    [
        "        tracing::info!(\n            \"STATS tx_action",
        "        std::eprintln!(\n            \"P4 AWDL STATS tx_action"
    ],
    [
        "            _ = d.stopped.changed() => return Ok(()),",
        "            _ = d.stopped.changed() => { d.log_stats(); return Ok(()); },"
    ]
]

def apply(source, pairs):
    for old, new in pairs:
        if source.count(old) != 1:
            raise RuntimeError('missing or ambiguous telemetry anchor: ' + old[:80])
        source = source.replace(old, new)
    return source

if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        for pairs, marker in ((NATIVE, 'P4 native final:'), (DRIVER, 'P4 AWDL STATS')):
            fixture = '\n'.join(old for old, _ in pairs)
            result = apply(fixture, pairs)
            assert marker in result
            try:
                apply('', pairs)
            except RuntimeError:
                pass
            else:
                raise AssertionError('missing anchors accepted')
            try:
                apply(fixture + fixture, pairs)
            except RuntimeError:
                pass
            else:
                raise AssertionError('ambiguous anchors accepted')
        print('Private Owly aggregate telemetry patch fixture PASS')
    elif len(sys.argv) == 3:
        native, driver = map(Path, sys.argv[1:])
        n, d = apply(native.read_text(), NATIVE), apply(driver.read_text(), DRIVER)
        native.write_text(n)
        driver.write_text(d)
    else:
        raise SystemExit('usage: patch-telemetry.py native.rs driver.rs | --self-test')
