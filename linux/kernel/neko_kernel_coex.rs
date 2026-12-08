// SPDX-License-Identifier: MIT
// Reuse Owly's nl80211 GO and native AWDL transport; never take over the STA.
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read};
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitStatus};
use std::os::unix::process::CommandExt;
use std::os::unix::fs::MetadataExt;
use std::net::Ipv6Addr;
use std::thread::sleep;
use std::time::{Duration, Instant};

use nix::fcntl::{Flock, FlockArg};
use nix::sys::signal::{SigSet, Signal};
use nix::sys::signalfd::{SfdFlags, SignalFd};
use owly_awdl::{Channel, Config, MacAddr, Presence, RadioConstraints};
use owly_radio::native::Native;
use owly_radio::nl80211::{IfType, Kind, Wiphy};
use owly_radio::sys::{Ops, System};
use tokio::sync::watch;

const GO: &str = "nekogo0";
const MON: &str = "nekomon0";
const TAP: &str = "nekoawdl0";
const DEFAULT_AWDL_CHANNEL: Channel = Channel(6);
const DURATION: Duration = Duration::from_secs(45);
const DISCOVERY_DURATION: Duration = Duration::from_secs(90);
const PING: &str = "/usr/bin/ping";
const NS_TAP: &str = "awdl0";
const IP: &str = "/usr/bin/ip";
const SETPRIV: &str = "/usr/bin/setpriv";
const PYTHON: &str = "/usr/bin/python3";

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

// Only AWDL social channels are accepted. The associated STA is never
// retuned, disconnected, or reconfigured to accommodate this choice.
fn parse_awdl_channel(value: &str) -> io::Result<Channel> {
    match value {
        "6" => Ok(Channel(6)),
        "44" => Ok(Channel(44)),
        "149" => Ok(Channel(149)),
        _ => Err(err("--awdl-channel must be 6, 44 or 149")),
    }
}

fn channel_freq(channel: Channel) -> io::Result<u32> {
    if !Channel::SOCIAL.contains(&channel) {
        return Err(err("not an AWDL social channel"));
    }
    channel.freq_mhz().ok_or_else(|| err("AWDL channel frequency unavailable"))
}

fn channel_block(w: &Wiphy, sta_freq: u32, channel: Channel) -> io::Result<Option<&'static str>> {
    let freq = channel_freq(channel)?;
    let Some(c) = w.channel(freq) else { return Ok(Some("not advertised by PHY")); };
    if c.disabled { return Ok(Some("disabled")); }
    if c.no_ir { return Ok(Some("No IR: initiating radiation forbidden")); }
    if c.radar { return Ok(Some("radar/DFS: not supported by this trial")); }
    if !c.may_transmit() { return Ok(Some("transmission not permitted")); }
    let mut modes = vec![IfType::Station, IfType::P2pGo, IfType::Monitor];
    // Preserve the upstream check for a P2P device owned by NM/supplicant.
    if w.supports(IfType::Other(10)) { modes.push(IfType::Other(10)); }
    // Equal primary frequencies need only one channel for the combination
    // check; actual chandef/firmware compatibility is still checked by START_AP.
    let channels = if sta_freq == freq { 1 } else { 2 };
    if !w.allows_on(&modes, channels) {
        return Ok(Some("STA + GO + monitor interface/channel combination not advertised"));
    }
    Ok(None)
}

struct Sta { name: String, phy: String, index: u32, freq: u32, profile: String, bssid: MacAddr }
impl Sta {
    fn new(name: String) -> io::Result<Self> {
        let phy = System.phy(&name).ok_or_else(|| err("missing STA PHY"))?;
        let index = System.index(&name).ok_or_else(|| err("missing STA index"))?;
        let freq = System.link_freq(&name).ok_or_else(|| err("missing STA frequency"))?;
        let profile = System.nm_connection(&name).ok_or_else(|| err("missing active NM connection"))?;
        let bssid = associated_bssid(&name)?;
        let s = Self { name, phy, index, freq, profile, bssid };
        s.check()?;
        Ok(s)
    }
    fn report_awdl_channels(&self) -> io::Result<()> {
        self.check()?;
        let w = System.wiphy(&self.phy).ok_or_else(|| err("nl80211 PHY query failed"))?;
        println!("P4 channel preflight: STA {} MHz unchanged; PHY {}", self.freq, self.phy);
        for channel in Channel::SOCIAL {
            let freq = channel_freq(channel)?;
            let primary = if self.freq == freq { "same primary" } else { "different primary" };
            match channel_block(&w, self.freq, channel)? {
                Some(reason) => println!("  AWDL CH {} ({} MHz): BLOCKED ({reason}); {primary}", channel.0, freq),
                None => println!("  AWDL CH {} ({} MHz): ELIGIBLE (preflight only); {primary}", channel.0, freq),
            }
        }
        self.check()
    }

    fn validate_awdl_channel(&self, channel: Channel) -> io::Result<()> {
        self.check()?;
        let w = System.wiphy(&self.phy).ok_or_else(|| err("nl80211 PHY query failed"))?;
        if let Some(reason) = channel_block(&w, self.freq, channel)? {
            return Err(err(format!("AWDL CH {} ({} MHz) blocked: {reason}; STA left unchanged; no fallback",
                channel.0, channel_freq(channel)?)));
        }
        Ok(())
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

struct Discovery {
    root: PathBuf,
    uid: String,
    gid: String,
    ble: bool,
}
impl Discovery {
    fn new(root: &str, ble: bool) -> io::Result<Self> {
        let root = fs::canonicalize(root)?;
        for file in ["linux/awdl_discover.py", "build-linux-p0/winawdl-src/airdrop/receiver.py",
                     "build-linux-p0/winawdl-src/airdrop/mdns.py", "build-linux-p0/winawdl-src/airdrop/transfer.py"] {
            if !root.join(file).is_file() { return Err(err("run linux/prepare-airdrop.sh as your normal user first")); }
        }
        for bin in [IP, SETPRIV, PYTHON] {
            if !Path::new(bin).is_file() { return Err(err(format!("required executable missing: {bin}"))); }
        }
        if ble && !root.join("linux/awdl_ble.py").is_file() { return Err(err("missing BLE helper")); }
        fn sudo_id(key: &str) -> io::Result<String> {
            let id = std::env::var(key).ok().and_then(|s| s.parse::<u32>().ok())
                .filter(|n| *n != 0).ok_or_else(|| err("sudo from a non-root user is required"))?;
            Ok(id.to_string())
        }
        Ok(Self { root, uid: sudo_id("SUDO_UID")?, gid: sudo_id("SUDO_GID")?, ble })
    }
    fn command(&self, namespace: Option<&str>, script: &str) -> Command {
        let mut cmd = if let Some(ns) = namespace {
            let mut cmd = Command::new(IP);
            cmd.args(["netns", "exec", ns, SETPRIV]);
            cmd
        } else { Command::new(SETPRIV) };
        cmd.args(["--reuid", &self.uid, "--regid", &self.gid, "--clear-groups", "--no-new-privs",
            "--", PYTHON, "-I", "-B"]).arg(self.root.join("linux").join(script));
        cmd.env_clear().env("PATH", "/usr/bin:/bin").env("LANG", "C");
        reset_child_signals(&mut cmd);
        cmd
    }
    fn preflight(&self) -> io::Result<()> {
        if self.ble && !self.command(None, "awdl_ble.py").args(["--check", "--adapter", "hci0"]).status()?.success() {
            return Err(err("BlueZ preflight failed; no radio changes made"));
        }
        Ok(())
    }
    fn start(&self, ns: &str, source: Ipv6Addr) -> io::Result<Child> {
        self.command(Some(ns), "awdl_discover.py").arg(source.to_string())
            .arg("--engine-dir").arg(self.root.join("build-linux-p0/winawdl-src/airdrop"))
            .args(["--duration", "70"]).spawn()
    }
}

// The parent receives termination through signalfd. Reset the inherited
// blocked signal mask for child helpers, using async-signal-safe POSIX calls.
#[allow(unsafe_code)]
fn reset_child_signals(cmd: &mut Command) {
    unsafe {
        cmd.pre_exec(|| {
            let mut set: nix::libc::sigset_t = std::mem::zeroed();
            if nix::libc::sigemptyset(&mut set) != 0 ||
                nix::libc::sigprocmask(nix::libc::SIG_SETMASK, &set, std::ptr::null_mut()) != 0 {
                return Err(io::Error::last_os_error());
            }
            Ok(())
        });
    }
}

fn ip_output(args: &[&str]) -> io::Result<String> {
    let out = Command::new(IP).args(args).env("LC_ALL", "C").output()?;
    if !out.status.success() {
        return Err(err(format!("ip {:?} failed: {}", args, String::from_utf8_lossy(&out.stderr).trim())));
    }
    String::from_utf8(out.stdout).map_err(|_| err("invalid ip output"))
}

fn stop_child(child: &mut Child) -> io::Result<()> {
    if child.try_wait()?.is_none() {
        // Child is not reaped; its PID cannot yet be reused.
        let pid = nix::unistd::Pid::from_raw(child.id() as i32);
        let _ = nix::sys::signal::kill(pid, Signal::SIGTERM);
        for _ in 0..20 {
            if child.try_wait()?.is_some() { return Ok(()); }
            sleep(Duration::from_millis(50));
        }
        if child.try_wait()?.is_none() { child.kill()?; }
    }
    child.wait()?;
    Ok(())
}

struct Namespace { name: String, dev: u64, ino: u64 }
impl Namespace {
    fn path(&self) -> PathBuf { Path::new("/run/netns").join(&self.name) }
    fn check(&self) -> io::Result<()> {
        let m = fs::metadata(self.path())?;
        if (m.dev(), m.ino()) != (self.dev, self.ino) { return Err(err("trial namespace identity changed")); }
        Ok(())
    }
}

struct Trial {
    owned: Vec<(&'static str, u32)>,
    node: Option<Native>,
    namespace: Option<Namespace>,
    discovery: Option<Child>,
    beacon: Option<Child>,
    peer_probe: Option<Child>,
}
impl Trial {
    fn add(&mut self, phy: &str, name: &'static str, kind: Kind) -> io::Result<()> {
        if System.exists(name) { return Err(err(format!("{name} already exists"))); }
        System.add_iface(phy, name, kind)?;
        let index = System.index(name).ok_or_else(|| err(format!("{name} created but index unavailable; inspect manually")))?;
        self.owned.push((name, index));
        Ok(())
    }
    fn create_namespace(&mut self) -> io::Result<File> {
        let mut nonce = [0u8; 8];
        File::open("/dev/urandom")?.read_exact(&mut nonce)?;
        let name = format!("nekodrop-kernel-{}-{:016x}", std::process::id(), u64::from_ne_bytes(nonce));
        let path = Path::new("/run/netns").join(&name);
        if path.exists() { return Err(err("trial namespace already exists")); }
        ip_output(&["netns", "add", &name])?;
        let handle = File::open(&path).map_err(|e| err(format!("created {name} but cannot open it: {e}; inspect manually")))?;
        let m = handle.metadata()?;
        self.namespace = Some(Namespace { name: name.clone(), dev: m.dev(), ino: m.ino() });
        ip_output(&["-n", &name, "link", "set", "lo", "up"])?;
        for key in ["net.ipv6.conf.all.forwarding=0", "net.ipv4.ip_forward=0"] {
            let out = Command::new(IP).args(["netns", "exec", &name, "/usr/bin/sysctl", "-qw", key]).output()?;
            if !out.status.success() { return Err(err(format!("namespace sysctl failed: {key}"))); }
        }
        Ok(handle)
    }

    fn check_tap(&self, index: u32, source: Ipv6Addr) -> io::Result<()> {
        if let Some(ns) = self.namespace.as_ref() {
            ns.check()?;
            let name = ns.name.as_str();
            let link = ip_output(&["-n", name, "-o", "link", "show", "dev", NS_TAP])?;
            if !link.starts_with(&format!("{index}: {NS_TAP}:")) { return Err(err("isolated TAP identity changed")); }
            let address = ip_output(&["-n", name, "-6", "addr", "show", "dev", NS_TAP, "scope", "link"])?;
            if !address.split_whitespace().any(|s| s.strip_suffix("/64").and_then(|a| a.parse::<Ipv6Addr>().ok()) == Some(source)) {
                return Err(err("isolated TAP link-local address missing"));
            }
            for family in ["-4", "-6"] {
                if !ip_output(&["-n", name, family, "route", "show", "default"])?.trim().is_empty() {
                    return Err(err("unexpected default route in trial namespace"));
                }
            }
        } else if System.index(TAP) != Some(index) { return Err(err("native TAP identity changed")); }
        Ok(())
    }

    fn cleanup(&mut self) -> io::Result<()> {
        let mut failed = false;
        for child in [&mut self.discovery, &mut self.beacon, &mut self.peer_probe] {
            if let Some(mut child) = child.take() {
                if let Err(e) = stop_child(&mut child) {
                    eprintln!("temporary helper cleanup failed: {e}");
                    failed = true;
                }
            }
        }
        if let Some(node) = self.node.take() { node.stop(); }
        if let Some(ns) = self.namespace.take() {
            if ns.check().is_err() {
                eprintln!("namespace identity not confirmed; refusing to remove {}", ns.name);
                failed = true;
            } else {
                let links = ip_output(&["-n", &ns.name, "-o", "link", "show"]);
                if !matches!(links, Ok(ref s) if !s.is_empty() && s.lines().all(|l| l.split_whitespace().nth(1) == Some("lo:"))) {
                    eprintln!("isolated namespace did not return to loopback-only: {}", ns.name);
                    failed = true;
                }
                if ns.check().is_err() || ip_output(&["netns", "del", &ns.name]).is_err() || ns.path().exists() {
                    eprintln!("namespace cleanup not confirmed: {}", ns.name);
                    failed = true;
                }
            }
        }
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

fn run(sta: &Sta, target: Option<MacAddr>, discovery: Option<&Discovery>, awdl_channel: Channel, strict_rx_channel: bool, probe_peer: bool, signals: &SignalFd, trial: &mut Trial) -> Result<Option<ExitStatus>, Box<dyn std::error::Error>> {
    let freq = channel_freq(awdl_channel)?;
    sta.validate_awdl_channel(awdl_channel)?;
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
    // Regulatory information may change after the initial query. Recheck
    // immediately before START_AP; never request a different regdomain.
    sta.validate_awdl_channel(awdl_channel)?;
    System.start_go(GO, freq, mac).map_err(|e| err(format!(
        "AWDL GO CH {} ({} MHz) start failed: {e}; no channel/STA fallback", awdl_channel.0, freq)))?;
    check_radio_nm(trial, sta, GO)?;
    if System.link_freq(GO) != Some(freq) {
        return Err(err(format!("GO did not confirm requested channel {}", awdl_channel.0)).into());
    }
    sta.check()?;
    println!("P4 kernel GO PASS: STA {} MHz + GO {} MHz (AWDL CH {})", sta.freq, freq, awdl_channel.0);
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
    let mut cfg = Config::new(mac, "NekoDrop-Linux", RadioConstraints { channel: awdl_channel, presence: Presence::Fixed });
    cfg.rssi_threshold = Some(-85);
    cfg.neighbour_echo = false;
    let (tx, rx) = watch::channel(Vec::new());
    let source = mac.link_local();
    let namespace = if discovery.is_some() { Some(trial.create_namespace()?) } else { None };
    println!("P4c RX policy: strict-channel={strict_rx_channel}; GO channel {}; own-target-observer={}", awdl_channel.0, target.is_some());
    let node = Native::start_in_netns(MON, if namespace.is_some() { NS_TAP } else { TAP }, cfg, tx, namespace.as_ref(), strict_rx_channel, target)?;
    let failed = node.failed();
    let index = node.index;
    trial.node = Some(node);
    drop(namespace);
    trial.check_tap(index, source)?;
    check_radio_nm(trial, sta, GO)?;
    check_radio_nm(trial, sta, MON)?;
    sta.check()?;
    let duration = if discovery.is_some() { DISCOVERY_DURATION } else { DURATION };
    if let Some(options) = discovery {
        let ns = trial.namespace.as_ref().ok_or_else(|| err("missing discovery namespace"))?;
        ns.check()?;
        println!("P4c isolated AWDL ready: namespace={}, {NS_TAP}, HTTPS discovery only", ns.name);
        trial.discovery = Some(options.start(&ns.name, source)?);
        if options.ble { trial.beacon = Some(options.command(None, "awdl_ble.py").args(["--adapter", "hci0"]).spawn()?); }
    } else {
        println!("P4 kernel AWDL ready: {TAP}; no application receiver; 45s trial");
    }
    let start = Instant::now();
    let mut discovery_status = None;
    let mut checks = 0;
    let mut peak = 0;
    let mut target_seen = false;
    let mut peer_probe_started = false;
    let mut peer_probe_status = None;
    while start.elapsed() < duration {
        if signals.read_signal()?.is_some() { return Err(err("interrupted").into()); }
        if failed.borrow().is_some() || failed.has_changed().is_err() || !System.exists(MON) ||
            System.link_freq(GO) != Some(freq) {
            return Err(err("native AWDL link failed").into());
        }
        trial.check_tap(index, source)?;
        check_radio_nm(trial, sta, GO)?;
        check_radio_nm(trial, sta, MON)?;
        sta.check()?;
        if let Some(child) = trial.discovery.as_mut() {
            if let Some(status) = child.try_wait()? {
                discovery_status = Some(status);
                trial.discovery = None;
                println!("P4c application result: {status}");
            }
        }
        if let Some(child) = trial.beacon.as_mut() {
            if let Some(status) = child.try_wait()? {
                trial.beacon = None;
                println!("P4c BLE helper result: {status}");
            }
        }
        checks += 1;
        let live_target = {
            let peers = rx.borrow();
            peak = peak.max(peers.len());
            target.filter(|m| peers.iter().any(|p| p.mac == *m))
        };
        target_seen |= live_target.is_some();
        // No traffic to arbitrary peers: only an explicitly selected live
        // unicast address, one bounded echo probe, inside our private namespace.
        // Do not hold the watch borrow while spawning a process.
        if probe_peer && !peer_probe_started {
            if let Some(peer) = live_target.filter(|m| *m != mac) {
                let ns = trial.namespace.as_ref().ok_or_else(|| err("missing probe namespace"))?;
                ns.check()?;
                let dst = peer.link_local().to_string();
                let mut cmd = Command::new(IP);
                cmd.args(["netns", "exec", &ns.name, PING, "-6", "-n", "-I", NS_TAP,
                          "-c", "3", "-W", "1", "-w", "6", &dst]);
                cmd.env_clear().env("PATH", "/usr/bin:/bin").env("LANG", "C");
                reset_child_signals(&mut cmd);
                println!("P5b selected peer live: starting three bounded IPv6 echo requests in private namespace");
                trial.peer_probe = Some(cmd.spawn()?);
                peer_probe_started = true;
            }
        }
        if let Some(child) = trial.peer_probe.as_mut() {
            if let Some(status) = child.try_wait()? {
                peer_probe_status = Some(status);
                trial.peer_probe = None;
                println!("P5b selected-peer IPv6 echo result: {status}");
            }
        }
        if checks == 1 || checks % 5 == 0 {
            println!("P4 kernel continuity: checks={checks} peak-valid-peers={peak} own-target-seen={}",
                if target.is_some() { if target_seen { "yes" } else { "no" } } else { "not selected" });
        }
        if checks == 1 || checks % 10 == 0 {
            if let Some(node) = trial.node.as_ref() {
                println!("P4 native counters: {}", node.trial_diagnostics());
            }
        }
        sleep(Duration::from_secs(1));
    }
    if checks < 10 { return Err(err("too few continuity samples").into()); }
    println!("P4 concurrent link observation complete: checks={checks} peak-valid-peers={peak} own-target-seen={}",
        if target.is_some() { if target_seen { "yes" } else { "no" } } else { "not selected" });
    if let Some(child) = trial.discovery.as_mut() {
        discovery_status = child.try_wait()?;
    }
    if probe_peer {
        if let Some(child) = trial.peer_probe.as_mut() {
            peer_probe_status = child.try_wait()?;
        }
        let outcome = if !peer_probe_started {
            "NOT ATTEMPTED (selected peer never appeared)"
        } else if peer_probe_status.is_some_and(|s| s.success()) {
            "PASS (ping received a reply)"
        } else if peer_probe_status.is_some() {
            "NO REPLY OR PING ERROR (not proof of failed RF)"
        } else {
            "INCOMPLETE (trial ended before ping completed)"
        };
        println!("P5b selected-peer IPv6 echo final: {outcome}");
    }
    Ok(discovery_status)
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 2 || !nix::unistd::Uid::effective().is_root() {
        return Err(err("usage (sudo): neko_kernel_coex PCI_BDF [OWN_AWDL_MAC] [--discover REPO_ROOT] [--ble-beacon] [--strict-rx-channel] [--probe-peer] [--awdl-channel 6|44|149] OR PCI_BDF --list-awdl-channels").into());
    }
    let mut target = None;
    let mut root = None;
    let mut ble = false;
    let mut strict_rx_channel = false;
    let mut awdl_channel = None;
    let mut list_channels = false;
    let mut probe_peer = false;
    let mut rest = args[2..].iter();
    while let Some(arg) = rest.next() {
        match arg.as_str() {
            "--discover" if root.is_none() => root = Some(rest.next().ok_or_else(|| err("--discover requires repository root"))?),
            "--ble-beacon" if !ble => ble = true,
            "--strict-rx-channel" if !strict_rx_channel => strict_rx_channel = true,
            "--probe-peer" if !probe_peer => probe_peer = true,
            "--awdl-channel" if awdl_channel.is_none() => {
                awdl_channel = Some(parse_awdl_channel(rest.next()
                    .ok_or_else(|| err("--awdl-channel requires 6, 44 or 149"))?)?);
            }
            "--list-awdl-channels" if !list_channels => list_channels = true,
            s if !s.starts_with('-') && target.is_none() => {
                let m: MacAddr = s.parse().map_err(|_| err("invalid target MAC"))?;
                if m.0 == [0; 6] || m.0[0] & 1 != 0 { return Err(err("target must be nonzero unicast").into()); }
                target = Some(m);
            }
            _ => return Err(err("unexpected or duplicate option").into()),
        }
    }
    if list_channels && (target.is_some() || root.is_some() || ble || strict_rx_channel || probe_peer || awdl_channel.is_some()) {
        return Err(err("--list-awdl-channels must be used alone after PCI_BDF").into());
    }
    let awdl_channel = awdl_channel.unwrap_or(DEFAULT_AWDL_CHANNEL);
    if (ble || strict_rx_channel) && root.is_none() {
        return Err(err("--ble-beacon and --strict-rx-channel require --discover").into());
    }
    if probe_peer && (root.is_none() || target.is_none() || !Path::new(PING).is_file()) {
        return Err(err("--probe-peer requires --discover, an explicit own peer MAC, and /usr/bin/ping").into());
    }
    let discovery = root.map(|r| Discovery::new(r, ble)).transpose()?;
    if let Some(options) = discovery.as_ref() { options.preflight()?; }
    let lock = OpenOptions::new().create(true).truncate(false).write(true).mode(0o600)
        .custom_flags(nix::libc::O_NOFOLLOW).open("/run/nekodrop-kernel.lock")?;
    let _lock = Flock::lock(lock, FlockArg::LockExclusiveNonblock).map_err(|(_, e)| e)?;
    let mut mask = SigSet::empty();
    mask.add(Signal::SIGINT); mask.add(Signal::SIGTERM); mask.add(Signal::SIGHUP);
    mask.thread_block()?;
    let signals = SignalFd::with_flags(&mask, SfdFlags::SFD_NONBLOCK | SfdFlags::SFD_CLOEXEC)?;
    let sta = Sta::new(selected_station(&args[1])?)?;
    if list_channels {
        sta.report_awdl_channels()?;
        println!("P4 channel preflight complete: no radio interfaces created; no association changes requested");
        return Ok(());
    }
    sta.report_awdl_channels()?;
    sta.validate_awdl_channel(awdl_channel)?;
    println!("P4 kernel preflight PASS: {}, {}, STA {} MHz; requested AWDL CH {}; no VFIO or driver handoff", sta.name, sta.phy, sta.freq, awdl_channel.0);
    let mut trial = Trial { owned: Vec::new(), node: None, namespace: None, discovery: None, beacon: None, peer_probe: None };
    let result = run(&sta, target, discovery.as_ref(), awdl_channel, strict_rx_channel, probe_peer, &signals, &mut trial);
    let cleanup = trial.cleanup();
    let after = sta.check();
    if let Err(e) = &cleanup { eprintln!("{e}"); }
    if let Err(e) = &after { eprintln!("post-trial Wi-Fi check failed: {e}"); }
    let discovery_status = result?; cleanup?; after?;
    println!("P4 kernel concurrent Wi-Fi continuity PASS (sampled gateway, same association/index/profile; no deliberate disconnect)");
    if discovery.is_some() {
        if discovery_status.is_some_and(|s| s.success()) {
            println!("P4c native AirDrop HTTPS Discover PASS (remote request served; no file transfer)");
        } else {
            return Err(err("P4c native AirDrop HTTPS Discover not demonstrated; inspect application summary").into());
        }
    }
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

#[test]
fn awdl_channel_selection_is_limited_to_social_channels() {
    for (arg, freq) in [("6", 2437), ("44", 5220), ("149", 5745)] {
        assert_eq!(channel_freq(parse_awdl_channel(arg).unwrap()).unwrap(), freq);
    }
    assert_eq!(DEFAULT_AWDL_CHANNEL, Channel(6));
    for bad in ["", "0", "36", "161", "2437", "149;echo", "6.0", "-6", " 6", "06", "auto"] {
        assert!(parse_awdl_channel(bad).is_err(), "{bad}");
    }
    assert!(channel_freq(Channel(161)).is_err());
}

#[test]
fn awdl_preflight_rejects_disallowed_channels_and_combinations() {
    use owly_radio::nl80211::{Channel as PhyChannel, Combination};
    let modes = vec![IfType::Station, IfType::P2pGo, IfType::Monitor, IfType::Other(10)];
    let mut w = Wiphy {
        iftypes: modes.clone(),
        software: vec![IfType::Monitor],
        combinations: vec![Combination {
            limits: vec![(1, vec![IfType::Station]), (1, vec![IfType::P2pGo]),
                         (1, vec![IfType::Other(10)])],
            max: 3,
            channels: 2,
        }],
        channels: vec![
            PhyChannel { freq: 2437, disabled: false, no_ir: false, radar: false },
            PhyChannel { freq: 5220, disabled: false, no_ir: true, radar: false },
            PhyChannel { freq: 5745, disabled: false, no_ir: false, radar: false },
        ],
        ..Wiphy::default()
    };
    assert_eq!(channel_block(&w, 5805, Channel(6)).unwrap(), None);
    assert_eq!(channel_block(&w, 5805, Channel(149)).unwrap(), None);
    assert!(channel_block(&w, 5805, Channel(44)).unwrap().unwrap().contains("No IR"));
    w.channels[2].radar = true;
    assert!(channel_block(&w, 5805, Channel(149)).unwrap().unwrap().contains("radar"));
    w.channels[2].radar = false;
    w.channels[2].disabled = true;
    assert_eq!(channel_block(&w, 5805, Channel(149)).unwrap(), Some("disabled"));
    w.channels[2].disabled = false;
    w.combinations[0].channels = 1;
    assert!(channel_block(&w, 5805, Channel(149)).unwrap().unwrap().contains("combination"));
    assert_eq!(channel_block(&w, 5745, Channel(149)).unwrap(), None);
    w.channels.pop();
    assert_eq!(channel_block(&w, 5805, Channel(149)).unwrap(), Some("not advertised by PHY"));
}
