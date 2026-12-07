#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Bounded AirDrop DNS-SD query on the isolated AWDL link (no advertisement)."""
import argparse
import ipaddress
import socket
import struct
import time

SERVICE = (b'_airdrop', b'_tcp', b'local')
GROUP = ipaddress.IPv6Address('ff02::fb')


def query():
    name = b''.join(bytes([len(part)]) + part for part in SERVICE) + b'\0'
    return struct.pack('!6H', 0, 0, 1, 0, 0, 0) + name + struct.pack('!HH', 12, 1)


def read_name(packet, start):
    labels, end, pos, size = [], None, start, 1
    for _ in range(128):
        if pos >= len(packet):
            raise ValueError('name outside packet')
        length = packet[pos]
        if length & 0xc0 == 0xc0:
            if pos + 1 >= len(packet):
                raise ValueError('truncated pointer')
            dest = ((length & 0x3f) << 8) | packet[pos + 1]
            if dest < 12 or dest >= pos:
                raise ValueError('invalid compression pointer')
            if end is None:
                end = pos + 2
            pos = dest
            continue
        pos += 1
        if not length:
            return tuple(labels), pos if end is None else end
        if length > 63 or pos + length > len(packet) or size + length + 1 > 255:
            raise ValueError('invalid DNS label')
        labels.append(packet[pos:pos + length].lower())
        size += length + 1
        pos += length
    raise ValueError('name traversal limit')


def airdrop_ptr_count(packet):
    if not 12 <= len(packet) <= 1232:
        return 0
    ident, flags, questions, answers, authority, additional = struct.unpack_from('!6H', packet)
    if ident or flags & 0xfa0f != 0x8000 or questions + answers + authority + additional > 128:
        return 0
    pos, count = 12, 0
    try:
        for _ in range(questions):
            _, pos = read_name(packet, pos)
            pos += 4
            if pos > len(packet):
                return 0
        for _ in range(answers + authority + additional):
            owner, pos = read_name(packet, pos)
            if pos + 10 > len(packet):
                return 0
            typ, cls, ttl, length = struct.unpack_from('!HHIH', packet, pos)
            pos += 10
            end = pos + length
            if end > len(packet):
                return 0
            if owner == SERVICE and typ == 12 and cls & 0x7fff == 1 and ttl:
                target, next_pos = read_name(packet, pos)
                if next_pos != end:
                    return 0
                if len(target) == 4 and target[1:] == SERVICE:
                    count += 1
            pos = end
    except ValueError:
        return 0
    return count if pos == len(packet) else 0


def probe(source):
    iface = socket.if_nametoindex('awdl0')
    index = struct.pack('=I', iface)
    sent = received = matches = 0
    with socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as s:
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_IF, iface)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_HOPS, 255)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_LOOP, 0)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_RECVPKTINFO, 1)
        s.bind(('::', 5353))
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_JOIN_GROUP, GROUP.packed + index)
        start = time.monotonic()
        schedule = (0, 2, 5)
        print('P3c2 DNS-SD browsing _airdrop._tcp.local on awdl0', flush=True)
        while time.monotonic() - start < 9:
            if sent < len(schedule) and time.monotonic() - start >= schedule[sent]:
                wire = query()
                if s.sendmsg([wire], [(socket.IPPROTO_IPV6, socket.IPV6_PKTINFO,
                                       source.packed + index)], 0,
                             (str(GROUP), 5353, 0, iface)) != len(wire):
                    raise RuntimeError('short mDNS send')
                sent += 1
            s.settimeout(0.1)
            try:
                packet, ancillary, flags, peer = s.recvmsg(1232, socket.CMSG_SPACE(20))
            except TimeoutError:
                continue
            addr = ipaddress.IPv6Address(peer[0])
            if (flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC) or peer[1] != 5353 or
                    not addr.is_link_local or addr == source or not sent):
                continue
            if not any(level == socket.IPPROTO_IPV6 and typ == socket.IPV6_PKTINFO and
                       len(value) == 20 and value[16:] == index and
                       value[:16] in (source.packed, GROUP.packed)
                       for level, typ, value in ancillary):
                continue
            received += 1
            if airdrop_ptr_count(packet):
                matches += 1
    print(f'P3c2 DNS-SD queries={sent} remote-mdns={received} airdrop-ptr-packets={matches}', flush=True)
    return 0 if sent and matches else 1


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=ipaddress.IPv6Address)
    a = p.parse_args()
    if not a.source.is_link_local or a.source.scope_id:
        p.error('expected unscoped awdl0 link-local address')
    try:
        return probe(a.source)
    except (OSError, RuntimeError) as e:
        print(f'P3c2 DNS-SD probe failed: {e}', flush=True)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
