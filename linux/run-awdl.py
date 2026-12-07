#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Launch an isolated privileged radio and unprivileged OWL action probe."""
import argparse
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
    args = p.parse_args()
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
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    radio = owl = None
    owl_rc = radio_rc = 1
    try:
        radio = subprocess.Popen(
            ["bash", str(root / "linux/vfio-smoke.sh"), "--accept-awdl-link",
             args.bdf, str(radio_bin)],
            cwd=root, pass_fds=(a.fileno(),), start_new_session=True,
            env=dict(os.environ, NEKO_RADIO_FD=str(a.fileno())))
        a.close()
        owl = subprocess.Popen(
            [str(owl_bin), "--rssi-threshold", str(args.rssi_threshold)],
            cwd=root, pass_fds=(b.fileno(),),
            start_new_session=True, user=uid, group=gid, extra_groups=[],
            env={"PATH": os.defpath, "LANG": "C", "NEKO_RADIO_FD": str(b.fileno())})
        b.close()
        owl_rc = owl.wait(timeout=40)
    except (KeyboardInterrupt, subprocess.TimeoutExpired, OSError) as e:
        print(f"AWDL probe interrupted/failed: {e}", file=sys.stderr)
    finally:
        a.close()
        b.close()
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
        print(f"P3c1 process exits: OWL={owl_rc}, radio/rollback={radio_rc}")
    return 0 if owl_rc == radio_rc == 0 else 1

if __name__ == "__main__":
    sys.exit(main())
