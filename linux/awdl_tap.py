#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Ephemeral, isolated IPv6 link-local TAP for the AWDL data probe."""
from contextlib import contextmanager
import fcntl
import ipaddress
import os
import secrets
import struct
import subprocess
import sys
from pathlib import Path


def eui64_linklocal(mac):
    iid = bytes([mac[0] ^ 2]) + mac[1:3] + b'\xff\xfe' + mac[3:]
    return str(ipaddress.IPv6Address(b'\xfe\x80' + bytes(6) + iid))


class TapSession:
    def __init__(self):
        self.name = f'nekodrop-awdl-{os.getpid()}'
        self.fd = -1
        self.created = False
        self.mac = bytes([2]) + secrets.token_bytes(5)
        self.address = eui64_linklocal(self.mac)

    @contextmanager
    def enter(self):
        if not hasattr(os, 'setns'):
            raise RuntimeError('Python 3.12+ with os.setns is required')
        orig = os.open('/proc/self/ns/net', os.O_RDONLY | os.O_CLOEXEC)
        try:
            ns = os.open('/run/netns/' + self.name, os.O_RDONLY | os.O_CLOEXEC)
            try:
                os.setns(ns, 0)
                try:
                    yield
                finally:
                    os.setns(orig, 0)
            finally:
                os.close(ns)
        finally:
            os.close(orig)

    def ip(self, *args):
        subprocess.run(['ip', '-n', self.name, *args], check=True)

    def setup(self):
        subprocess.run(['ip', 'netns', 'add', self.name], check=True)
        self.created = True
        with self.enter():
            self.fd = os.open('/dev/net/tun', os.O_RDWR | os.O_NONBLOCK | os.O_CLOEXEC)
            # Linux x86-64 TUNSETIFF, IFF_TAP | IFF_NO_PI, no persistence.
            fcntl.ioctl(self.fd, 0x400454ca, struct.pack('16sH22x', b'awdl0', 0x1002))
        self.ip('link', 'set', 'lo', 'up')
        self.ip('link', 'set', 'dev', 'awdl0', 'address', self.mac.hex(':'))
        self.ip('link', 'set', 'dev', 'awdl0', 'mtu', '1280', 'addrgenmode', 'none')
        subprocess.run(['ip', 'netns', 'exec', self.name, 'sysctl', '-qw',
                        'net.ipv6.conf.all.forwarding=0',
                        'net.ipv6.conf.awdl0.disable_ipv6=0',
                        'net.ipv6.conf.awdl0.accept_ra=0',
                        'net.ipv6.conf.awdl0.autoconf=0'], check=True)
        self.ip('link', 'set', 'dev', 'awdl0', 'up')
        self.ip('-6', 'addr', 'add', self.address + '/64', 'dev', 'awdl0', 'nodad')
        self.ip('-6', 'addr', 'show', 'dev', 'awdl0', 'scope', 'link')
        print(f'P3c2 TAP ready: namespace={self.name} awdl0 {self.address}/64 (no default route)', flush=True)

    def ping(self, peer):
        # Explicit source binding, scope, random nonce and reply validation.
        helper = Path(__file__).resolve().with_name('awdl_echo.py')
        return subprocess.Popen(['ip', 'netns', 'exec', self.name, sys.executable,
                                 '-I', str(helper), self.address, peer])

    def mdns(self, uid, gid):
        # UDP/5353 needs no root privileges; parse remote DNS in the sandbox.
        helper = Path(__file__).resolve().with_name('awdl_mdns.py')
        with self.enter():
            return subprocess.Popen([sys.executable, '-I', str(helper), self.address],
                                    user=uid, group=gid, extra_groups=[],
                                    env={"PATH": os.defpath, "LANG": "C"})

    def discover(self, uid, gid, engine_dir, duration=17):
        helper = Path(__file__).resolve().with_name('awdl_discover.py')
        with self.enter():
            return subprocess.Popen([sys.executable, '-I', '-B', str(helper),
                                     self.address, '--engine-dir', str(engine_dir),
                                     '--duration', str(duration)],
                                    user=uid, group=gid, extra_groups=[],
                                    env={"PATH": os.defpath, "LANG": "C"})

    def close(self):
        if self.fd >= 0:
            os.close(self.fd)
            self.fd = -1
        if self.created:
            subprocess.run(['ip', 'netns', 'del', self.name], check=True)
            self.created = False
            print('P3c2 temporary TAP/network namespace removed', flush=True)
