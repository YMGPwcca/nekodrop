#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Launch an isolated privileged radio and unprivileged OWL action probe."""
import argparse
from contextlib import nullcontext
import ipaddress
from awdl_tap import TapSession
from sta_session import StaSession
from kernel_coex import handoff_error
import os
from pathlib import Path
import re
import select
import signal
import socket
import subprocess
import sys

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bdf", required=True)
    p.add_argument("--rssi-threshold", type=int, default=-65, metavar="DBM",
                   help="OWL probe RSSI threshold, -90 to -65 dBm (default -65)")
    p.add_argument("--data-probe", action="store_true",
                   help="explicit isolated TAP/IPv6 test on channel 6")
    p.add_argument("--peer-ip", help="optional known test peer's link-local IPv6 address")
    p.add_argument("--mdns-probe", action="store_true",
                   help="use isolated TAP and browse AirDrop DNS-SD instead of echo")
    p.add_argument("--discover-probe", action="store_true",
                   help="advertise a discovery-only AirDrop receiver; refuse all transfers")
    p.add_argument("--ble-beacon", action="store_true",
                   help="opt in to a temporary anonymous BlueZ wake advertisement")
    p.add_argument("--ble-adapter", default="hci0", help="existing powered LE adapter")
    p.add_argument("--channel", type=int, choices=(6, 44, 149), default=6,
                   help="fixed AWDL channel; 5 GHz only with firmware ACTIVE authorization")
    p.add_argument("--reg-country", default="",
                   help="actual operating country (ISO alpha-2), required for 5 GHz; must match firmware")
    p.add_argument("--bt-coex", type=int, choices=(1, 2, 3), default=3,
                   help="Intel Bluetooth coexistence: 1 network, 2 Bluetooth first, 3 Wi-Fi first")
    p.add_argument("--observe-peer-mac",
                   help="own test device AWDL transmitter MAC; count matching frames only")
    p.add_argument("--keep-wifi", action="store_true",
                   help="experimental VFIO dual-MAC STA trial; interrupts Wi-Fi during driver handoff")
    p.add_argument("--accept-driver-handoff", action="store_true",
                   help="explicitly accept the VFIO station trial's initial and final Wi-Fi interruptions")
    p.add_argument("--allow-wifi-disconnect", action="store_true",
                   help="explicitly allow the old exclusive radio probes")
    args = p.parse_args()
    refused = handoff_error(args.keep_wifi, args.allow_wifi_disconnect, args.accept_driver_handoff)
    if refused:
        p.error(refused)
    if args.keep_wifi:
        if args.mdns_probe or args.peer_ip:
            p.error("--keep-wifi currently supports discovery only")
        args.discover_probe = True
    if args.observe_peer_mac is not None:
        if not re.fullmatch(r"[0-9a-fA-F]{2}(?::[0-9a-fA-F]{2}){5}", args.observe_peer_mac):
            p.error("--observe-peer-mac requires a six-byte unicast MAC")
        mac = bytes.fromhex(args.observe_peer_mac.replace(":", ""))
        if not any(mac) or mac[0] & 1:
            p.error("--observe-peer-mac requires a nonzero unicast MAC")
    if args.channel != 6 and not args.discover_probe:
        p.error('5 GHz channel selection requires --discover-probe')
    if args.channel != 6 and (not re.fullmatch(r"[A-Z]{2}", args.reg_country) or args.reg_country == "ZZ"):
        p.error('5 GHz requires --reg-country matching your actual physical operating country')
    if args.ble_beacon and not args.discover_probe:
        p.error("--ble-beacon requires --discover-probe")
    if not re.fullmatch(r"hci[0-9]{1,3}", args.ble_adapter):
        p.error("invalid Bluetooth adapter")
    if args.mdns_probe and args.discover_probe:
        p.error("choose --mdns-probe or --discover-probe")
    if (args.mdns_probe or args.discover_probe) and args.peer_ip:
        p.error("--peer-ip is only for the echo test")
    if args.mdns_probe or args.discover_probe:
        args.data_probe = True
    probe_kind = "HTTPS Discover" if args.discover_probe else "DNS-SD" if args.mdns_probe else "IPv6 echo"
    target = "ff02::1"
    if args.peer_ip:
        try:
            addr = ipaddress.IPv6Address(args.peer_ip)
            if not args.data_probe or not addr.is_link_local or "%" in args.peer_ip:
                raise ValueError()
            target = str(addr)
        except ValueError:
            p.error("--peer-ip requires --data-probe and a link-local IPv6 address without zone")
    if not -90 <= args.rssi_threshold <= -65:
        p.error("--rssi-threshold must be between -90 and -65 dBm")
    if os.geteuid() != 0 or not re.fullmatch(r"[0-9a-f]{4}:[0-9a-f]{2}:[01][0-9a-f]\.[0-7]", args.bdf):
        p.error("run via sudo with the exact AX210 PCI BDF")
    try:
        uid, gid = int(os.environ["SUDO_UID"]), int(os.environ["SUDO_GID"])
        if uid <= 0 or gid <= 0:
            raise ValueError()
    except (KeyError, ValueError):
        p.error("sudo from a non-root account is required")
    root = Path(__file__).resolve().parent.parent
    radio_bin = root / "build-linux-p0/neko_iwx_prepare"
    owl_bin = root / "build-linux-p0/owl-build/neko_owl_peer_probe"
    if not all(x.is_file() and os.access(x, os.X_OK) for x in (radio_bin, owl_bin)):
        p.error("build the radio and pinned OWL probe before using sudo")
    engine_dir = root / "build-linux-p0/winawdl-src/airdrop"
    if args.discover_probe and not all((engine_dir / f).is_file() for f in ("receiver.py", "mdns.py", "transfer.py")):
        p.error("run linux/prepare-airdrop.sh as your normal user first")
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    radio = owl = ping = beacon = None
    ready_r = ready_w = -1
    beacon_rc = None
    tap = TapSession() if args.data_probe else None
    owl_rc = radio_rc = 1
    ping_rc = None
    cleanup_ok = True
    station = StaSession(args.bdf, args.reg_country, args.channel) if args.keep_wifi else None
    station_ok = False
    try:
        ble_cmd = [sys.executable, "-I", "-B", str(root / "linux/awdl_ble.py"),
                   "--adapter", args.ble_adapter]
        ble_kwargs = dict(user=uid, group=gid, extra_groups=[],
                          env={"PATH": os.defpath, "LANG": "C"})
        if args.ble_beacon:
            # Do not touch VFIO if the BlueZ dependency or adapter is absent.
            subprocess.run(ble_cmd + ["--check"], check=True, timeout=10, **ble_kwargs)
        if args.discover_probe:
            ready_r, ready_w = os.pipe2(os.O_CLOEXEC)
        if tap:
            if target == tap.address:
                raise RuntimeError('test peer must not be the local TAP address')
            tap.setup()
        radio_env = dict(os.environ, NEKO_RADIO_FD=str(a.fileno()),
                         NEKO_AWDL_DATA="1" if tap else "0",
                         NEKO_AWDL_LONG_DISCOVERY="1" if args.discover_probe else "0",
                         NEKO_READY_FD=str(ready_w), NEKO_AWDL_CHANNEL=str(args.channel),
                         NEKO_BT_COEX=str(args.bt_coex), NEKO_AWDL_REG_COUNTRY=args.reg_country)
        for key in ("NEKO_STA_CONFIG_FD", "NEKO_STA_TAP_FD", "NEKO_STA_REG_PLAN"):
            radio_env.pop(key, None)
        radio_fds = (a.fileno(), ready_w) if ready_w >= 0 else (a.fileno(),)
        if station:
            station.setup()
            radio_fds += station.fds()
            radio_env.update(station.env())
        radio = subprocess.Popen(
            ["bash", str(root / "linux/vfio-smoke.sh"), "--accept-awdl-link",
             args.bdf, str(radio_bin)],
            cwd=root, pass_fds=radio_fds, start_new_session=True, env=radio_env)
        if station:
            station.started = True
            station.close_fds()
        a.close()
        if ready_w >= 0:
            os.close(ready_w)
            ready_w = -1
        owl_env = {"PATH": os.defpath, "LANG": "C", "NEKO_RADIO_FD": str(b.fileno()),
                   "NEKO_AWDL_LONG_DISCOVERY": "1" if args.discover_probe else "0",
                   "NEKO_AWDL_CHANNEL": str(args.channel)}
        if args.observe_peer_mac:
            owl_env["NEKO_OBSERVE_PEER_MAC"] = args.observe_peer_mac
        fds = (b.fileno(),)
        if tap:
            fds += (tap.fd,)
            owl_env.update(NEKO_TAP_FD=str(tap.fd), NEKO_TAP_MAC=tap.mac.hex())
        with tap.enter() if tap else nullcontext():
            owl = subprocess.Popen(
                [str(owl_bin), "--rssi-threshold", str(args.rssi_threshold)],
                cwd=root, pass_fds=fds, start_new_session=True,
                user=uid, group=gid, extra_groups=[], env=owl_env)
        b.close()
        if args.discover_probe:
            # Wait for the privileged radio to accept every OWL control record.
            if not select.select([ready_r], [], [], 30 if station else 20)[0] or os.read(ready_r, 1) != b"R":
                raise RuntimeError("radio readiness handshake did not complete")
            os.close(ready_r)
            ready_r = -1
            if station:
                station.activate()
            ping = tap.discover(uid, gid, engine_dir, duration=17 if station else 50)
            if args.ble_beacon:
                beacon = subprocess.Popen(ble_cmd, **ble_kwargs)
        elif tap:
            # Give OWL time to discover peers and synchronize. No host routes.
            try:
                owl_rc = owl.wait(timeout=7)
            except subprocess.TimeoutExpired:
                if args.mdns_probe:
                    ping = tap.mdns(uid, gid)
                else:
                    print(f"P3c2 IPv6 echo test: {target}%awdl0", flush=True)
                    ping = tap.ping(target)
        if station:
            station_ok = station.observe(owl)
        owl_rc = owl.wait(timeout=80 if args.discover_probe else 40)
        if ping:
            ping_rc = ping.wait(timeout=10)
    except (KeyboardInterrupt, subprocess.TimeoutExpired, subprocess.CalledProcessError, OSError, RuntimeError, ValueError) as e:
        print(f"AWDL probe interrupted/failed: {e}", file=sys.stderr)
    finally:
        a.close()
        b.close()
        for fd in (ready_r, ready_w):
            if fd >= 0:
                os.close(fd)
        if beacon is not None:
            if beacon.poll() is None:
                beacon.terminate()
            try:
                beacon_rc = beacon.wait(timeout=5)
            except subprocess.TimeoutExpired:
                beacon.kill()
                beacon_rc = beacon.wait()
            print(f"P3c3 BLE process exit={beacon_rc}", flush=True)
        if ping is not None and ping.poll() is None:
            ping.terminate()
            try:
                ping.wait(timeout=3)
            except subprocess.TimeoutExpired:
                ping.kill()
                ping.wait()
        if owl is not None and owl.poll() is None:
            owl.terminate()
            try:
                owl.wait(timeout=3)
            except subprocess.TimeoutExpired:
                owl.kill()
                owl.wait()
        if radio is not None:
            try:
                radio_rc = radio.wait(timeout=100 if args.discover_probe else 55)
            except subprocess.TimeoutExpired:
                os.killpg(radio.pid, signal.SIGTERM)
                try:
                    radio_rc = radio.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    print("Radio wrapper did not exit; inspect driver state locally, reboot if needed.",
                          file=sys.stderr)
        if station:
            try:
                station.close()
            except (RuntimeError, OSError, subprocess.SubprocessError) as e:
                print(f"Station cleanup failed: {e}", file=sys.stderr)
                cleanup_ok = False
            print("P4 concurrent station gateway continuity " +
                  ("PASS" if station_ok and radio_rc == 0 and cleanup_ok else "NOT CONFIRMED"), flush=True)
        if tap:
            try:
                tap.close()
            except (OSError, subprocess.CalledProcessError) as e:
                print(f"TAP cleanup failed: {e}", file=sys.stderr)
                cleanup_ok = False
            print(f"P3c2 process exits: OWL={owl_rc}, radio/rollback={radio_rc}, {probe_kind}={ping_rc}")
            if owl_rc == radio_rc == ping_rc == 0 and cleanup_ok:
                if args.discover_probe:
                    print("P3c3 remote HTTPS AirDrop Discover served via AWDL PASS")
                elif args.mdns_probe:
                    print("P3c2 AirDrop DNS-SD service observed via AWDL PASS")
                else:
                    print("P3c2 kernel IPv6 echo round-trip PASS")
            else:
                print(f"P3c2 {probe_kind} not confirmed; inspect TAP/data counters")
        else:
            print(f"P3c1 process exits: OWL={owl_rc}, radio/rollback={radio_rc}")
    return 0 if cleanup_ok and owl_rc == radio_rc == 0 and (not tap or ping_rc == 0) and (not args.ble_beacon or beacon_rc == 0) and (not station or station_ok) else 1

if __name__ == "__main__":
    sys.exit(main())
