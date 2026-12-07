#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Opt-in, temporary host-network TAP for NekoDrop's upstream WifiStation."""
import fcntl
import getpass
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import time
import uuid
import warnings

from sta_guard import inspect_kernel, restore_wifi

NAME = 'nekosta0'


def nm(*args, secret=False, timeout=8):
    result = subprocess.run(['nmcli', *args], text=True, capture_output=True,
                            timeout=timeout, env={**os.environ, 'LC_ALL': 'C'})
    if result.returncode:
        if secret:
            return ''
        raise RuntimeError('NetworkManager command failed: ' + ' '.join(args[:2]))
    return result.stdout.rstrip('\n')


def ip(*args):
    return subprocess.check_output(['ip', *args], text=True, timeout=5)


def split_nm(line):
    """Parse nmcli terse fields with --escape yes; never shell-evaluate."""
    fields, part, escaped = [], [], False
    for char in line:
        if escaped:
            part.append(char)
            escaped = False
        elif char == '\\':
            escaped = True
        elif char == ':':
            fields.append(''.join(part))
            part = []
        else:
            part.append(char)
    if escaped:
        raise ValueError('invalid nmcli escape')
    return fields + [''.join(part)]


def valid_mac(value):
    return bool(re.fullmatch(r'[0-9a-fA-F]{2}(?::[0-9a-fA-F]{2}){5}', value) and
                value != '00:00:00:00:00:00' and not int(value[:2], 16) & 1)


def station_channel(channel, frequency):
    return ((1 <= channel <= 13 and frequency == 2407 + channel * 5) or
            (channel in (*range(36, 65, 4), *range(100, 145, 4), 149, 153, 157, 161, 165)
             and frequency == 5000 + channel * 5))


def profile_bytes(ssid, bssid, channel, mac, password):
    encoded = ssid.encode('utf-8')
    if not 1 <= len(encoded) <= 32 or any(ord(c) < 32 or ord(c) == 127 for c in ssid):
        raise ValueError('unsupported SSID encoding')
    if not valid_mac(bssid) or not valid_mac(mac):
        raise ValueError('invalid station/AP MAC')
    if re.fullmatch(r'[0-9a-fA-F]{64}', password):
        psk = password.lower()
    else:
        raw = password.encode('utf-8')
        if not 8 <= len(raw) <= 63 or any(b < 32 or b > 126 for b in raw):
            raise ValueError('expected WPA2 ASCII passphrase or 64-digit PSK')
        psk = hashlib.pbkdf2_hmac('sha1', raw, encoded, 4096, 32).hex()
    return (f'ssid={ssid}\nbssid={bssid}\nchannel={channel}\npsk={psk}\n'
            f'tap={NAME}\nmac={mac}\nwidth=20\nba=0\nhe=0\ntap_writers=0\n').encode()


def pci_interface(bdf):
    device = Path('/sys/bus/pci/devices') / bdf
    matches = sorted(p.name for p in (device / 'net').glob('*') if (p / 'wireless').is_dir() or (p / 'phy80211').exists())
    if len(matches) != 1:
        raise RuntimeError('expected exactly one Wi-Fi interface on selected PCI device')
    return matches[0]


def gateway(iface):
    routes = json.loads(ip('-4', '-j', 'route', 'show', 'default', 'dev', iface))
    for route in sorted(routes, key=lambda r: r.get('metric', 0)):
        if 'gateway' in route:
            return str(ipaddress.IPv4Address(route['gateway'])), int(route.get('metric', 600))
    raise RuntimeError('no IPv4 gateway on selected interface')


def reachable(iface, addr):
    try:
        return subprocess.run(['ping', '-4', '-n', '-I', iface, '-c', '1', '-W', '1', addr],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                              timeout=3).returncode == 0
    except subprocess.TimeoutExpired:
        return False


class StaSession:
    def __init__(self, bdf, country, awdl_channel=6):
        self.bdf, self.country = bdf, country
        self.awdl_channel = awdl_channel
        self.tap_fd = self.config_fd = -1
        self.uuid = str(uuid.uuid4())
        self.profile_created = False
        self.original = None
        self.gateway = None
        self.started = False
        self.good = self.bad = 0

    def inspect_current(self):
        self.original = pci_interface(self.bdf)
        self.original_uuid = nm('-g', 'GENERAL.CON-UUID', 'device', 'show', self.original)
        if not re.fullmatch(r'[0-9a-fA-F-]{36}', self.original_uuid):
            raise RuntimeError('selected Wi-Fi has no active NetworkManager profile')
        if nm('-g', 'ipv4.method', 'connection', 'show', 'uuid', self.original_uuid) != 'auto':
            raise RuntimeError('first station port supports DHCP IPv4 profiles only')
        if nm('-g', '802-11-wireless-security.key-mgmt', 'connection', 'show', 'uuid', self.original_uuid) != 'wpa-psk':
            raise RuntimeError('first station port supports WPA2-Personal profiles only')
        rows = nm('-t', '--escape', 'yes', '-f', 'IN-USE,BSSID,SSID,CHAN,FREQ,SECURITY',
                  'device', 'wifi', 'list', 'ifname', self.original, '--rescan', 'no')
        active = [split_nm(line) for line in rows.splitlines() if line.startswith('*:')]
        if len(active) != 1 or len(active[0]) != 6:
            raise RuntimeError('cannot identify the currently associated AP')
        _, bssid, ssid, ch, freq, security = active[0]
        self.channel = int(ch)
        if not station_channel(self.channel, int(freq.split()[0])) or 'WPA2' not in security.split():
            raise RuntimeError('unsupported band/channel or security (need WPA2 on 2.4/5 GHz)')
        if self.channel > 14 and (not re.fullmatch(r'[A-Z]{2}', self.country) or self.country == 'ZZ'):
            raise RuntimeError('5 GHz station requires --reg-country matching the physical operating country')
        self.reg_plan = inspect_kernel(self.original, self.country, [self.channel, self.awdl_channel])
        self.mac = Path('/sys/class/net', self.original, 'address').read_text().strip()
        previous_gateway, metric = gateway(self.original)
        if not reachable(self.original, previous_gateway):
            raise RuntimeError('original Wi-Fi gateway does not answer the continuity check; no takeover')
        return bssid, ssid, metric

    def setup(self):
        if Path('/sys/class/net', NAME).exists():
            raise RuntimeError(f'{NAME} already exists; refusing to take it over')
        bssid, ssid, metric = self.inspect_current()
        # The saved secret stays on this computer and is never printed, put
        # in argv/env, or written to disk. Prompt without echo if unavailable.
        password = nm('--show-secrets', '--escape', 'no', '-g', '802-11-wireless-security.psk',
                      'connection', 'show', 'uuid', self.original_uuid, secret=True)
        if not password or password == '--':
            try:
                with warnings.catch_warnings():
                    warnings.simplefilter('error', getpass.GetPassWarning)
                    password = getpass.getpass('Current Wi-Fi password (local only): ')
            except (EOFError, getpass.GetPassWarning) as exc:
                raise RuntimeError('cannot read Wi-Fi password securely') from exc
        config = profile_bytes(ssid, bssid, self.channel, self.mac, password)
        del password
        self.config_fd = os.memfd_create('nekodrop-sta-profile', os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING)
        if os.write(self.config_fd, config) != len(config):
            raise RuntimeError('short station profile write')
        del config
        os.lseek(self.config_fd, 0, os.SEEK_SET)
        fcntl.fcntl(self.config_fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_WRITE | fcntl.F_SEAL_GROW |
                    fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_SEAL)
        self.tap_fd = os.open('/dev/net/tun', os.O_RDWR | os.O_NONBLOCK | os.O_CLOEXEC)
        fcntl.ioctl(self.tap_fd, 0x400454ca, struct.pack('16sH22x', NAME.encode(), 0x1002))
        # TUNSETCARRIER before raising the link; NM will activate after WPA2.
        fcntl.ioctl(self.tap_fd, 0x400454e2, struct.pack('i', 0))
        ip('link', 'set', 'dev', NAME, 'address', self.mac, 'mtu', '1500')
        for _ in range(30):
            try:
                nm('device', 'set', NAME, 'managed', 'yes', 'autoconnect', 'no')
                break
            except RuntimeError:
                time.sleep(0.1)
        else:
            raise RuntimeError('NetworkManager did not recognize the new TAP')
        nm('connection', 'add', 'save', 'no', 'type', 'tun', 'ifname', NAME,
           'con-name', 'nekodrop-sta-' + str(os.getpid()), 'connection.uuid', self.uuid,
           'connection.autoconnect', 'no', 'tun.mode', 'tap', 'tun.pi', 'no',
           'tun.vnet-hdr', 'no', 'tun.multi-queue', 'no', 'ipv4.method', 'auto',
           'ipv4.may-fail', 'no', 'ipv4.route-metric', str(metric),
           'ipv6.method', 'auto', 'ipv6.may-fail', 'yes', 'ipv6.route-metric', str(metric))
        self.profile_created = True
        print(f'P4 preflight PASS: {self.original}, AP channel={self.channel}; prepared {NAME} (DHCP, no persistent profile)', flush=True)

    def env(self):
        return {'NEKO_STA_TAP_FD': str(self.tap_fd), 'NEKO_STA_CONFIG_FD': str(self.config_fd),
                'NEKO_STA_REG_PLAN': self.reg_plan}

    def fds(self):
        return (self.tap_fd, self.config_fd)

    def close_fds(self):
        for key in ('tap_fd', 'config_fd'):
            fd = getattr(self, key)
            if fd >= 0:
                os.close(fd)
                setattr(self, key, -1)

    def activate(self):
        nm('--wait', '12', 'connection', 'up', 'uuid', self.uuid, 'ifname', NAME, timeout=15)
        if Path('/sys/class/net', NAME, 'address').read_text().strip().lower() != self.mac.lower():
            raise RuntimeError('station TAP MAC changed during activation')
        self.gateway, _ = gateway(NAME)
        if not reachable(NAME, self.gateway):
            raise RuntimeError('station DHCP succeeded but gateway check failed')
        print(f'P4 station DHCP and gateway PASS via {NAME}', flush=True)

    def observe(self, owl):
        end = time.monotonic() + 75
        consecutive = 0
        while owl.poll() is None and time.monotonic() < end:
            if reachable(NAME, self.gateway):
                self.good += 1
                consecutive = 0
            else:
                if owl.poll() is not None:
                    break
                self.bad += 1
                consecutive += 1
            if consecutive >= 3:
                raise RuntimeError('station gateway lost for three checks; restoring iwlwifi')
            if owl.poll() is None:
                time.sleep(1)
        print(f'P4 station gateway checks: success={self.good} failed={self.bad}', flush=True)
        return self.good >= 5 and self.bad == 0

    def close(self):
        self.close_fds()
        failure = None
        if self.profile_created:
            try:
                nm('connection', 'delete', 'uuid', self.uuid)
                self.profile_created = False
            except (RuntimeError, OSError, subprocess.TimeoutExpired) as exc:
                failure = exc
        if self.started:
            driver = Path('/sys/bus/pci/devices', self.bdf, 'driver')
            if not driver.is_symlink() or driver.resolve().name != 'iwlwifi':
                raise RuntimeError('iwlwifi not restored; do not force NetworkManager activation')
            # sysfs can be ready before NetworkManager; resolve by BDF again
            # on each retry and verify the original profile and gateway.
            iface = restore_wifi(self.bdf, self.original_uuid, pci_interface,
                                 nm, gateway, reachable)
            print(f'P4 original NetworkManager Wi-Fi profile and gateway restored via {iface}', flush=True)
        if failure:
            raise failure


if __name__ == '__main__':
    import argparse
    import sys
    parser = argparse.ArgumentParser(description='Read-only concurrent Wi-Fi preflight (no PCI takeover)')
    parser.add_argument('--check', action='store_true', required=True)
    parser.add_argument('--bdf', required=True)
    parser.add_argument('--reg-country', default='')
    parser.add_argument('--channel', type=int, choices=(6, 44, 149), default=6)
    args = parser.parse_args()
    if not re.fullmatch(r'[0-9a-f]{4}:[0-9a-f]{2}:[01][0-9a-f]\.[0-7]', args.bdf):
        parser.error('invalid PCI BDF')
    try:
        sta = StaSession(args.bdf, args.reg_country, args.channel)
        sta.inspect_current()
        print(f'P4 read-only preflight PASS: {sta.original}, AP channel={sta.channel}; Wi-Fi unchanged')
    except (RuntimeError, ValueError, OSError, subprocess.SubprocessError) as exc:
        print(f'P4 preflight refused: {exc}', file=sys.stderr)
        sys.exit(1)
