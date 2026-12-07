// SPDX-License-Identifier: MIT
// Reuse Owly's nl80211 GO and native AWDL transport; never take over the STA.
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read};
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use std::process::Command;
use std::thread::sleep;
use std::time::{Duration, Instant};

use nix::fcntl::{Flock, FlockArg};
use nix::sys::signal::{SigSet, Signal};
use nix::sys::signalfd::{SfdFlags, SignalFd};
use owly_awdl::{Channel, Config, MacAddr, Presence, RadioConstraints};
use owly_radio::native::Native;
use owly_radio::nl80211::{IfType, Kind};
use owly_radio::sys::{Ops, System};
use tokio::sync::watch;

const GO: &str = "nekogo0";
const MON: &str = "nekomon0";
const TAP: &str = "nekoawdl0";
const FREQ: u32 = 2437;
const DURATION: Duration = Duration::from_secs(45);

fn err(s: impl Into<String>) -> io::Error { io::Error::other(s.into()) }

fn valid_bdf(s: &str) -> bool {
    let b = s.as_bytes();
    b.len() == 12 && b[4] == b':' && b[7] == b':' && b[10] == b'.' &&
        b.iter().enumerate().all(|(i, c)| [4, 7, 10].contains(&i) || c.is_ascii_hexdigit()) &&
        b[11].is_ascii_digit() && b[11] <= b'7'
}

fn selected_station(bdf: &str) -> io::Result<String> {
    if !valid_bdf(bdf) { return Err(err("invalid PCI BDF")); }
    let dev = Path::new("/sys/bus/pci/devices").join(bdf);
    if fs::read_to_string(dev.join("vendor"))?.trim() != "0x8086" ||
        fs::read_to_string(dev.join("device"))?.trim() != "0x2725" ||
        fs::canonicalize(dev.join("driver"))?.file_name().and_then(|x| x.to_str()) != Some("iwlwifi") {
        return Err(err("expected AX210 8086:2725 bound to iwlwifi"));
    }
    let mut names = Vec::new();
    for entry in fs::read_dir(dev.join("net"))? {
        let entry = entry?;
        let name = entry.file_name().into_string().map_err(|_| err("invalid netdev name"))?;
        if System.iface_type(&name).as_deref() == Some("managed") { names.push(name); }
    }
    if names.len() != 1 { return Err(err("expected one managed interface on selected PCI device")); }
    Ok(names.remove(0))
}

fn associated_bssid(sta: &str) -> io::Result<MacAddr> {
    let out = Command::new("iw").args(["dev", sta, "link"]).env("LC_ALL", "C").output()?;
    if !out.status.success() { return Err(err("iw link query failed")); }
    let text = String::from_utf8_lossy(&out.stdout);
    let mac = text.lines().next().and_then(|l| l.trim().strip_prefix("Connected to "))
        .and_then(|l| l.split_whitespace().next()).ok_or_else(|| err("STA not associated"))?;
    mac.parse().map_err(|_| err("invalid association address"))
}

struct Sta { name: String, phy: String, index: u32, freq: u32, profile: String, bssid: MacAddr }
impl Sta {
    fn new(name: String) -> io::Result<Self> {
        let phy = System.phy(&name).ok_or_else(|| err("missing STA PHY"))?;
        let index = System.index(&name).ok_or_else(|| err("missing STA index"))?;
        let freq = System.link_freq(&name).ok_or_else(|| err("missing STA frequency"))?;
        let profile = System.nm_connection(&name).ok_or_else(|| err("missing active NM connection"))?;
        let bssid = associated_bssid(&name)?;
        let w = System.wiphy(&phy).ok_or_else(|| err("nl80211 PHY query failed"))?;
        let mut modes = vec![IfType::Station, IfType::P2pGo, IfType::Monitor];
        // Reserve the advertised P2P-device slot too, as NM/wpa_supplicant may own one.
        if w.supports(IfType::Other(10)) { modes.push(IfType::Other(10)); }
        if !w.allows_on(&modes, 2) || !w.channel(FREQ).is_some_and(|c| c.may_transmit()) {
            return Err(err("kernel does not allow the requested concurrent combination/channel"));
        }
        let s = Self { name, phy, index, freq, profile, bssid };
        s.check()?;
        Ok(s)
    }
    fn check(&self) -> io::Result<()> {
        if System.driver(&self.name).as_deref() != Some("iwlwifi") ||
            System.index(&self.name) != Some(self.index) || System.phy(&self.name).as_deref() != Some(self.phy.as_str()) ||
            System.link_freq(&self.name) != Some(self.freq) || System.nm_connection(&self.name).as_deref() != Some(self.profile.as_str()) ||
            associated_bssid(&self.name)? != self.bssid || !System.gateway_reachable(&self.name) {
            return Err(err("original association/profile/gateway no longer intact; stop AWDL"));
        }
        Ok(())
    }
}

struct Trial { owned: Vec<(&'static str, u32)>, node: Option<Native> }
impl Trial {
    fn add(&mut self, phy: &str, name: &'static str, kind: Kind) -> io::Result<()> {
        if System.exists(name) { return Err(err(format!("{name} already exists"))); }
        System.add_iface(phy, name, kind)?;
        let index = System.index(name).ok_or_else(|| err(format!("{name} created but index unavailable; inspect manually")))?;
        self.owned.push((name, index));
        Ok(())
    }
    fn cleanup(&mut self) -> io::Result<()> {
        if let Some(node) = self.node.take() { node.stop(); }
        let mut failed = false;
        while let Some((name, index)) = self.owned.pop() {
            if !System.exists(name) { continue; }
            if System.index(name) != Some(index) || System.del_iface(name).is_err() || System.exists(name) {
                eprintln!("cleanup not confirmed for {name}; inspect iw dev (no driver reset attempted)");
                failed = true;
            }
        }
        if System.exists(TAP) || failed { return Err(err("temporary interface cleanup incomplete")); }
        Ok(())
    }
}
impl Drop for Trial { fn drop(&mut self) { let _ = self.cleanup(); } }

// NetworkManager does not necessarily export an NMDevice for an externally
// created P2P-GO or monitor. A successful list with no matching device is
// different from a failed query, and from a registered managed device.
fn parse_nm_state<'a>(listing: &'a str, name: &str) -> io::Result<Option<&'a str>> {
    let mut found = None;
    for line in listing.lines() {
        let Some((device, state)) = line.split_once(':') else {
            return Err(err("unexpected nmcli device status format"));
        };
        if device == name {
            if found.is_some() || state.is_empty() {
                return Err(err(format!("ambiguous NetworkManager state for {name}")));
            }
            found = Some(state);
        }
    }
    Ok(found)
}

fn nm_state(name: &str) -> io::Result<Option<String>> {
    let out = Command::new("nmcli")
        .args(["--wait", "3", "--terse", "--escape", "no", "--fields", "DEVICE,STATE", "device", "status"])
        .env("LC_ALL", "C").output()?;
    if !out.status.success() {
        return Err(err(format!("nmcli device status failed ({}): {}",
            out.status, String::from_utf8_lossy(&out.stderr).trim())));
    }
    let listing = String::from_utf8(out.stdout).map_err(|_| err("invalid nmcli device status output"))?;
    Ok(parse_nm_state(&listing, name)?.map(str::to_owned))
}

fn verify_radio_iface(trial: &Trial, sta: &Sta, name: &str) -> io::Result<()> {
    let expected_type = match name {
        GO => "P2P-GO",
        MON => "monitor",
        _ => return Err(err("not a dedicated trial radio interface")),
    };
    let expected_index = trial.owned.iter().find(|(n, _)| *n == name).map(|(_, i)| *i)
        .ok_or_else(|| err(format!("{name} is not owned by this trial")))?;
    if System.index(name) != Some(expected_index) ||
        System.phy(name).as_deref() != Some(sta.phy.as_str()) ||
        System.iface_type(name).as_deref() != Some(expected_type) {
        return Err(err(format!("{name} identity or interface type changed")));
    }
    Ok(())
}

fn release_radio(trial: &Trial, sta: &Sta, name: &str) -> io::Result<()> {
    let mut absent = 0;
    let mut last = String::new();
    for _ in 0..8 {
        verify_radio_iface(trial, sta, name)?;
        match nm_state(name)?.as_deref() {
            Some("unmanaged") => {
                println!("P4 kernel NM: {name} unmanaged");
                return Ok(());
            }
            None => {
                absent += 1;
                // Allow discovery time; a single absent snapshot is not enough.
                if absent >= 4 {
                    verify_radio_iface(trial, sta, name)?;
                    println!("P4 kernel NM: {name} present in kernel, not exported by NetworkManager");
                    return Ok(());
                }
            }
            Some(state) => {
                absent = 0;
                verify_radio_iface(trial, sta, name)?;
                let out = Command::new("nmcli").args(["--wait", "3", "device", "set", name, "managed", "no"])
                    .env("LC_ALL", "C").output()?;
                last = format!("state={state}, {}: {}", out.status, String::from_utf8_lossy(&out.stderr).trim());
                if !out.status.success() && out.status.code() != Some(10) {
                    return Err(err(format!("NetworkManager release failed for {name}: {last}")));
                }
            }
        }
        sleep(Duration::from_millis(250));
    }
    Err(err(format!("NetworkManager release not confirmed for {name}: {last}")))
}

fn check_radio_nm(trial: &Trial, sta: &Sta, name: &str) -> io::Result<()> {
    verify_radio_iface(trial, sta, name)?;
    match nm_state(name)?.as_deref() {
        None | Some("unmanaged") => Ok(()),
        Some(state) => Err(err(format!("NetworkManager now owns {name} (state={state}); stop trial"))),
    }
}

fn run(sta: &Sta, target: Option<MacAddr>, signals: &SignalFd, trial: &mut Trial) -> Result<(), Box<dyn std::error::Error>> {
    if [GO, MON, TAP, "awdl0", "owlygo0", "owlymon0"].iter().any(|n| System.exists(n)) {
        return Err(err("existing AWDL/test interfaces; refusing to take them over").into());
    }
    let mut bytes = [0u8; 6];
    File::open("/dev/urandom")?.read_exact(&mut bytes)?;
    bytes[0] = (bytes[0] | 2) & !1;
    let mac = MacAddr(bytes);
    sta.check()?;
    trial.add(&sta.phy, GO, Kind::P2pGo)?;
    release_radio(trial, sta, GO)?;
    sta.check()?;
    System.sysctl(&format!("net/ipv6/conf/{GO}/disable_ipv6"), "1")?;
    System.set_mac(GO, mac)?;
    System.set_up(GO, true)?;
    check_radio_nm(trial, sta, GO)?;
    sta.check()?;
    if signals.read_signal()?.is_some() { return Err(err("interrupted").into()); }
    System.start_go(GO, FREQ, mac)?;
    check_radio_nm(trial, sta, GO)?;
    if System.link_freq(GO) != Some(FREQ) { return Err(err("GO did not confirm channel 6").into()); }
    sta.check()?;
    println!("P4 kernel GO PASS: STA {} MHz + GO {} MHz", sta.freq, FREQ);
    trial.add(&sta.phy, MON, Kind::Monitor { active: false })?;
    release_radio(trial, sta, MON)?;
    sta.check()?;
    System.set_mac(MON, mac)?;
    System.set_up(MON, true)?;
    check_radio_nm(trial, sta, GO)?;
    check_radio_nm(trial, sta, MON)?;
    sta.check()?;
    if signals.read_signal()?.is_some() { return Err(err("interrupted").into()); }
    // Same fixed-channel native AWDL path as Owly concurrent mode. No peer echo,
    // app listener, file acceptance, forced frequency, or regulatory override.
    let mut cfg = Config::new(mac, "NekoDrop-Linux", RadioConstraints { channel: Channel(6), presence: Presence::Fixed });
    cfg.rssi_threshold = Some(-85);
    cfg.neighbour_echo = false;
    let (tx, rx) = watch::channel(Vec::new());
    let node = Native::start(MON, TAP, cfg, tx)?;
    let failed = node.failed();
    trial.node = Some(node);
    check_radio_nm(trial, sta, GO)?;
    check_radio_nm(trial, sta, MON)?;
    sta.check()?;
    println!("P4 kernel AWDL ready: {TAP}; no application receiver; 45s trial");
    let start = Instant::now();
    let mut checks = 0;
    let mut peak = 0;
    let mut target_seen = false;
    while start.elapsed() < DURATION {
        if signals.read_signal()?.is_some() { return Err(err("interrupted").into()); }
        if failed.borrow().is_some() || failed.has_changed().is_err() || !System.exists(MON) ||
            !System.exists(TAP) || System.link_freq(GO) != Some(FREQ) {
            return Err(err("native AWDL link failed").into());
        }
        check_radio_nm(trial, sta, GO)?;
        check_radio_nm(trial, sta, MON)?;
        sta.check()?;
        checks += 1;
        {
            let peers = rx.borrow();
            peak = peak.max(peers.len());
            target_seen |= target.is_some_and(|m| peers.iter().any(|p| p.mac == m));
        }
        if checks == 1 || checks % 5 == 0 {
            println!("P4 kernel continuity: checks={checks} peak-valid-peers={peak} own-target-seen={}",
                if target.is_some() { if target_seen { "yes" } else { "no" } } else { "not selected" });
        }
        sleep(Duration::from_secs(1));
    }
    if checks < 10 { return Err(err("too few continuity samples").into()); }
    println!("P4 concurrent link observation complete: checks={checks} peak-valid-peers={peak} own-target-seen={}",
        if target.is_some() { if target_seen { "yes" } else { "no" } } else { "not selected" });
    Ok(())
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    if !(args.len() == 2 || args.len() == 3) || !nix::unistd::Uid::effective().is_root() {
        return Err(err("usage (sudo): neko_kernel_coex PCI_BDF [OWN_AWDL_MAC]").into());
    }
    let target = if args.len() == 3 {
        let m: MacAddr = args[2].parse().map_err(|_| err("invalid target MAC"))?;
        if m.0 == [0; 6] || m.0[0] & 1 != 0 { return Err(err("target must be nonzero unicast").into()); }
        Some(m)
    } else { None };
    let lock = OpenOptions::new().create(true).truncate(false).write(true).mode(0o600)
        .custom_flags(nix::libc::O_NOFOLLOW).open("/run/nekodrop-kernel.lock")?;
    let _lock = Flock::lock(lock, FlockArg::LockExclusiveNonblock).map_err(|(_, e)| e)?;
    let mut mask = SigSet::empty();
    mask.add(Signal::SIGINT); mask.add(Signal::SIGTERM); mask.add(Signal::SIGHUP);
    mask.thread_block()?;
    let signals = SignalFd::with_flags(&mask, SfdFlags::SFD_NONBLOCK | SfdFlags::SFD_CLOEXEC)?;
    let sta = Sta::new(selected_station(&args[1])?)?;
    println!("P4 kernel preflight PASS: {}, {}, STA {} MHz; no VFIO or driver handoff", sta.name, sta.phy, sta.freq);
    let mut trial = Trial { owned: Vec::new(), node: None };
    let result = run(&sta, target, &signals, &mut trial);
    let cleanup = trial.cleanup();
    let after = sta.check();
    if let Err(e) = &cleanup { eprintln!("{e}"); }
    if let Err(e) = &after { eprintln!("post-trial Wi-Fi check failed: {e}"); }
    result?; cleanup?; after?;
    println!("P4 kernel concurrent Wi-Fi continuity PASS (sampled gateway, same association/index/profile; no deliberate disconnect)");
    Ok(())
}

#[test]
fn bdf_validation() {
    assert!(valid_bdf("0000:c0:00.0"));
    for bad in ["../c0:00.0", "0000:c0:00.8", "0000:xx:00.0", "0000:c0:00.0/", ""] {
        assert!(!valid_bdf(bad));
    }
}

#[test]
fn nm_device_listing_distinguishes_absent_unmanaged_and_managed() {
    let listing = "wlan18:connected\np2p-dev-wlan18:disconnected\nnekogo0:unmanaged\nnekogo01:connected\n";
    assert_eq!(parse_nm_state(listing, GO).unwrap(), Some("unmanaged"));
    assert_eq!(parse_nm_state(listing, MON).unwrap(), None);
    assert_eq!(parse_nm_state(listing, "wlan18").unwrap(), Some("connected"));
    assert_eq!(parse_nm_state("nekogo01:connected\n", GO).unwrap(), None);
    assert!(parse_nm_state("nekogo0:unmanaged\nnekogo0:connected\n", GO).is_err());
    assert!(parse_nm_state("nekogo0:\n", GO).is_err());
    assert!(parse_nm_state("unexpected output", GO).is_err());
}
