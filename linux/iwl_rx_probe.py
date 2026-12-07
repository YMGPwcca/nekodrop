#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Count selected-device RX headers at Intel's firmware transport tracepoint.

No pins, tracefs enable writes, packet dump, controller settings or driver reload.
The only kernel-side state is a process-owned BPF link and a per-CPU counter map.
"""
import argparse
import ctypes as C
import ipaddress
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
EVENT = "iwlwifi/iwlwifi_dev_rx"
NAMES = ("all_trace_hits", "selected_pci_hits", "non_mpdu", "layout_error",
         "mpdu", "own_ap_frames", "target_frames", "target_awdl_action",
         "target_awdl_data", "target_other")
BDF_RE = re.compile(r"[0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7]")
MAC_RE = re.compile(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}")
IFACE_RE = re.compile(r"[a-zA-Z0-9_.-]{1,15}")


def mac(value):
    value = value.lower()
    if not MAC_RE.fullmatch(value):
        raise ValueError("invalid MAC")
    b = bytes.fromhex(value.replace(":", ""))
    if b[0] & 1 or not any(b):
        raise ValueError("expected nonzero unicast MAC")
    return b


def format_offsets(text):
    fields = {}
    for decl, offset, size in re.findall(
            r"field:\s*([^;]+);\s*offset:\s*(\d+);\s*size:\s*(\d+);", text):
        name = decl.split()[-1]
        if name in ("dev", "hdr_offset", "rxbuf"):
            if name in fields:
                raise ValueError("duplicate tracepoint field: " + name)
            fields[name] = (decl, int(offset), int(size))
    result = {}
    for name, width, dynamic in (("dev", 4, True), ("hdr_offset", 1, False),
                                 ("rxbuf", 4, True)):
        if name not in fields:
            raise ValueError("missing tracepoint field: " + name)
        decl, offset, size = fields[name]
        if size != width or ("__data_loc" in decl) != dynamic or not 8 <= offset <= 4096:
            raise ValueError("unsupported tracepoint field layout: " + name)
        result[name] = offset
    spans = [(result[k], result[k] + n) for k, n in (("dev", 4),
             ("hdr_offset", 1), ("rxbuf", 4))]
    if any(a < d and c < b for i, (a, b) in enumerate(spans)
           for c, d in spans[i + 1:]):
        raise ValueError("overlapping tracepoint fields")
    return result


def event_format():
    for root in (Path("/sys/kernel/tracing"), Path("/sys/kernel/debug/tracing")):
        f = root / "events" / EVENT / "format"
        if f.is_file():
            return f.read_text()
    raise RuntimeError("Intel RX tracepoint format unavailable; no radio changes made")


def run_output(argv):
    return subprocess.check_output(argv, text=True, stderr=subprocess.STDOUT,
                                   timeout=5, env={**os.environ, "LC_ALL": "C"})


def station(bdf, sta):
    if not BDF_RE.fullmatch(bdf) or not IFACE_RE.fullmatch(sta):
        raise ValueError("invalid PCI BDF or STA name")
    pci = Path("/sys/bus/pci/devices") / bdf
    if ((pci / "vendor").read_text().strip() != "0x8086" or
            (pci / "device").read_text().strip() != "0x2725" or
            (pci / "driver").resolve().name != "iwlwifi" or
            (Path("/sys/class/net") / sta / "device").resolve() != pci.resolve()):
        raise RuntimeError("selected STA is not the AX210 on the requested PCI device")
    out = run_output(["/usr/bin/iw", "dev", sta, "link"])
    m = re.search(r"^Connected to ([0-9a-f:]+)", out, re.M | re.I)
    if not m:
        raise RuntimeError("STA not connected")
    f = re.search(r"^\s*freq:\s*(\d+)", out, re.M)
    if not f:
        raise RuntimeError("STA frequency missing")
    return mac(m[1]), int(f[1])


def gateway(sta):
    out = run_output(["/usr/bin/ip", "-4", "route", "show", "default", "dev", sta])
    m = re.search(r"\bvia\s+(\S+)", out)
    if not m:
        raise RuntimeError("STA IPv4 gateway missing for positive control")
    return str(ipaddress.IPv4Address(m[1]))


def defines(bdf, target, ap, offsets):
    def array(b):
        return "{" + ",".join(str(x) for x in b) + "}"
    return [
        "-DBDF_TEXT=\"" + bdf + "\"",
        "-DTARGET_BYTES=" + array(target),
        "-DAP_BYTES=" + array(ap),
        "-DDEV_OFFSET=" + str(offsets["dev"]),
        "-DHDR_OFFSET=" + str(offsets["hdr_offset"]),
        "-DRX_OFFSET=" + str(offsets["rxbuf"]),
    ]


class Probe:
    def __init__(self):
        self.lib = C.CDLL("libbpf.so.1", use_errno=True)
        self.obj = None
        self.link = None
        p = C.c_void_p
        i = C.c_int
        z = C.c_char_p
        for name, args, result in (
            ("libbpf_get_error", [p], C.c_long),
            ("libbpf_num_possible_cpus", [], i),
            ("bpf_object__open_file", [z, p], p),
            ("bpf_object__load", [p], i),
            ("bpf_object__find_program_by_name", [p, z], p),
            ("bpf_program__attach_tracepoint", [p, z, z], p),
            ("bpf_object__find_map_fd_by_name", [p, z], i),
            ("bpf_map_lookup_elem", [i, p, p], i),
            ("bpf_link__destroy", [p], i),
            ("bpf_object__close", [p], None),
        ):
            fn = getattr(self.lib, name)
            fn.argtypes, fn.restype = args, result

    def pointer(self, p, label):
        error = self.lib.libbpf_get_error(p) if p else -(C.get_errno() or 22)
        if error:
            raise RuntimeError(f"{label}: {os.strerror(abs(error))}")
        return p

    def attach(self, path):
        self.obj = self.pointer(self.lib.bpf_object__open_file(os.fsencode(path), None),
                                "open BPF object")
        rc = self.lib.bpf_object__load(self.obj)
        if rc:
            raise RuntimeError(f"load BPF object: {rc}")
        prog = self.pointer(self.lib.bpf_object__find_program_by_name(
            self.obj, b"neko_iwl_rx"), "find BPF program")
        self.mapfd = self.lib.bpf_object__find_map_fd_by_name(self.obj, b"counters")
        self.cpus = self.lib.libbpf_num_possible_cpus()
        if self.mapfd < 0 or not 0 < self.cpus <= 4096:
            raise RuntimeError("invalid BPF map or CPU count")
        self.link = self.pointer(self.lib.bpf_program__attach_tracepoint(
            prog, b"iwlwifi", b"iwlwifi_dev_rx"), "attach Intel RX tracepoint")

    def snapshot(self):
        key = C.c_uint32(0)
        # Per-CPU array values have an 8-byte aligned stride. All fields are u64.
        row = len(NAMES)
        values = (C.c_uint64 * (row * self.cpus))()
        if self.lib.bpf_map_lookup_elem(self.mapfd, C.byref(key), values):
            raise OSError(C.get_errno(), "BPF map lookup failed")
        return [sum(values[c * row + i] for c in range(self.cpus)) for i in range(row)]

    def close(self):
        if self.link:
            self.lib.bpf_link__destroy(self.link)
            self.link = None
        if self.obj:
            self.lib.bpf_object__close(self.obj)
            self.obj = None


def delta(after, before):
    if len(after) != len(NAMES) or len(before) != len(NAMES):
        raise ValueError("invalid counter vector")
    result = [a - b for a, b in zip(after, before)]
    if min(result) < 0:
        raise RuntimeError("counter snapshot not monotonic")
    return dict(zip(NAMES, result))


def report(label, after, before):
    result = delta(after, before)
    print(label + ": " + " ".join(f"{k}={v}" for k, v in result.items()), flush=True)
    return result


def stop_trial(child):
    if child is not None and child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=10)
        except subprocess.TimeoutExpired:
            print(f"Trial PID {child.pid} still cleaning up; not sending SIGKILL. "
                  "Inspect its interfaces before starting another trial.", file=sys.stderr)


def probe_run(args):
    if os.geteuid() != 0:
        raise RuntimeError("sudo is required to attach the BPF tracepoint")
    bdf = args.bdf.lower()
    target = mac(args.target)
    ap, freq = station(bdf, args.sta)
    if target == ap:
        raise ValueError("target must not be the infrastructure AP")
    offsets = format_offsets(event_format())
    gw = gateway(args.sta)
    clang = shutil.which("clang", path="/usr/bin:/bin")
    if not clang:
        raise RuntimeError("clang with BPF target support is required; no trial started")
    binary = HERE.parent / "build-linux-p0/owly-kernel-target/release/examples/neko_kernel_coex"
    if not binary.is_file() or not os.access(binary, os.X_OK):
        raise RuntimeError("existing compiled P4c5 trial binary required")
    source = HERE / "kernel/iwl_rx_probe.bpf.c"
    print(f"P5 tracepoint layout: {offsets}; STA {freq} MHz; selected PCI {bdf}", flush=True)
    probe = Probe()
    child = None
    try:
        with tempfile.TemporaryDirectory(prefix="neko-iwl-rx-") as d:
            obj = Path(d) / "probe.o"
            subprocess.run([clang, "-target", "bpfel", "-O2", "-g", "-Wall", "-Werror",
                            *defines(bdf, target, ap, offsets), "-c", str(source),
                            "-o", str(obj)], check=True, timeout=30)
            probe.attach(obj)
            print("P5 Intel RX tracepoint attached; counters only, no pinned objects", flush=True)
            start = probe.snapshot()
            # Use the existing associated STA and its current gateway as the
            # positive control. No scan, retune or routing changes.
            subprocess.run(["/usr/bin/ping", "-I", args.sta, "-c", "2", "-W", "1", gw],
                           check=True, timeout=6, stdout=subprocess.DEVNULL)
            time.sleep(1)
            baseline = probe.snapshot()
            control = report("P5 baseline", baseline, start)
            if not (control["selected_pci_hits"] and control["mpdu"] and
                    control["own_ap_frames"]):
                raise RuntimeError("positive control failed; trace layout/device/path not "
                                   "validated; no GO trial started")
            if station(bdf, args.sta) != (ap, freq):
                raise RuntimeError("STA naturally changed before trial; stop")
            print("P5 positive control PASS; starting existing radio-only trial", flush=True)
            child = subprocess.Popen([str(binary), bdf, args.target.lower(),
                                     "--awdl-channel", str(args.awdl_channel)])
            deadline = time.monotonic() + 75
            while child.poll() is None:
                if time.monotonic() >= deadline:
                    raise RuntimeError("trial time limit exceeded")
                time.sleep(0.25)
            end = probe.snapshot()
            measured = report("P5 concurrent RX", end, baseline)
            if child.returncode:
                raise RuntimeError(f"P4 radio trial failed (status {child.returncode}); "
                                   "do not interpret zero RX as a validated result")
            if station(bdf, args.sta) != (ap, freq):
                raise RuntimeError("STA changed during trial")
            if not measured["own_ap_frames"]:
                raise RuntimeError("trial positive control absent; inconclusive")
            if measured["target_awdl_action"] or measured["target_awdl_data"]:
                print("P5 target AWDL reached Intel host RX tracepoint; compare with "
                      "P4 monitor counters in this same trial.")
            elif measured["target_frames"]:
                print("P5 target addr2 reached host, but no classified AWDL frames.")
            else:
                print("P5 no target addr2 at measured Intel RX tracepoint despite "
                      "positive AP control; RF delivery versus firmware filtering unresolved.")
            return 0
    finally:
        try:
            stop_trial(child)
        finally:
            probe.close()
            print("P5 BPF detached; no persistent maps/links", flush=True)


def selftest():
    fixture = """
        field:__data_loc char[] dev; offset:8; size:4; signed:1;
        field:u16 cmd; offset:12; size:2; signed:0;
        field:u8 hdr_offset; offset:14; size:1; signed:0;
        field:__data_loc u8[] rxbuf; offset:16; size:4; signed:0;
    """
    expected = {"dev": 8, "hdr_offset": 14, "rxbuf": 16}
    assert format_offsets(fixture) == expected
    for invalid in (fixture.replace("size:1;", "size:2;"),
                    fixture.replace("__data_loc u8[]", "u32"),
                    fixture.replace("offset:16", "offset:10"),
                    fixture.replace("hdr_offset", "missing"), fixture + fixture):
        try:
            format_offsets(invalid)
        except ValueError:
            pass
        else:
            raise AssertionError("invalid tracepoint layout accepted")
    target = mac("02:be:78:df:7a:f5")
    ap = mac("02:00:00:00:00:01")
    assert defines("0000:c0:00.0", target, ap, expected)[0] == '-DBDF_TEXT="0000:c0:00.0"'
    assert defines("0000:c0:00.0", target, ap, expected)[1] == "-DTARGET_BYTES={2,190,120,223,122,245}"
    assert delta([2] * len(NAMES), [1] * len(NAMES))["target_frames"] == 1
    for invalid in ("ff:ff:ff:ff:ff:ff", "00:00:00:00:00:00", "bad"):
        try:
            mac(invalid)
        except ValueError:
            pass
        else:
            raise AssertionError("invalid target accepted")
    print("P5 RX tracepoint format/filter/counter fixtures PASS")
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--self-test", action="store_true")
    p.add_argument("--bdf")
    p.add_argument("--sta")
    p.add_argument("--target")
    p.add_argument("--awdl-channel", type=int, choices=(6, 44, 149), default=6)
    a = p.parse_args()
    if a.self_test:
        return selftest()
    if not all((a.bdf, a.sta, a.target)):
        p.error("--bdf, --sta and --target are required")
    def interrupted(signum, frame):
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGHUP, interrupted)
    try:
        return probe_run(a)
    except KeyboardInterrupt:
        print("P5 interrupted", file=sys.stderr)
        return 130
    except (ValueError, OSError, RuntimeError, subprocess.SubprocessError) as e:
        print(f"P5 stopped: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
