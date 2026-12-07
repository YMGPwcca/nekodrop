#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Launch an isolated privileged radio and unprivileged OWL action probe."""
import argparse
from contextlib import nullcontext
import ipaddress
from awdl_tap import TapSession
import os
from pathlib import Path
import re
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
    args = p.parse_args()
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
    radio = owl = ping = None
    tap = TapSession() if args.data_probe else None
    owl_rc = radio_rc = 1
    ping_rc = None
    cleanup_ok = True
    try:
        if tap:
            if target == tap.address:
                raise RuntimeError('test peer must not be the local TAP address')
            tap.setup()
        radio = subprocess.Popen(
            ["bash", str(root / "linux/vfio-smoke.sh"), "--accept-awdl-link",
             args.bdf, str(radio_bin)],
            cwd=root, pass_fds=(a.fileno(),), start_new_session=True,
            env=dict(os.environ, NEKO_RADIO_FD=str(a.fileno()),
                     NEKO_AWDL_DATA="1" if tap else "0"))
        a.close()
        owl_env = {"PATH": os.defpath, "LANG": "C", "NEKO_RADIO_FD": str(b.fileno())}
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
            # Start announcing early enough for a phone scanning the 20s session.
            ping = tap.discover(uid, gid, engine_dir)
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
        owl_rc = owl.wait(timeout=40)
        if ping:
            ping_rc = ping.wait(timeout=10)
    except (KeyboardInterrupt, subprocess.TimeoutExpired, subprocess.CalledProcessError, OSError, RuntimeError) as e:
        print(f"AWDL probe interrupted/failed: {e}", file=sys.stderr)
    finally:
        a.close()
        b.close()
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
                radio_rc = radio.wait(timeout=55)
            except subprocess.TimeoutExpired:
                os.killpg(radio.pid, signal.SIGTERM)
                try:
                    radio_rc = radio.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    print("Radio wrapper did not exit; inspect driver state locally, reboot if needed.",
                          file=sys.stderr)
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
    return 0 if cleanup_ok and owl_rc == radio_rc == 0 and (not tap or ping_rc == 0) else 1

if __name__ == "__main__":
    sys.exit(main())
