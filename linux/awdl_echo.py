#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Three source-bound ICMPv6 echo requests inside the temporary AWDL namespace."""
import argparse
import ipaddress
import secrets
import socket
import struct
import time


def matches(packet, sender, local, target, ident, pending, nonce):
    if len(packet) != 8 + len(nonce):
        return None
    kind, code, _, pid, seq = struct.unpack_from('!BBHHH', packet)
    try:
        addr = ipaddress.IPv6Address(sender)
    except ValueError:
        return None
    if (kind != 129 or code != 0 or pid != ident or seq not in pending or
            packet[8:] != nonce or not addr.is_link_local or addr == local or
            (not target.is_multicast and addr != target)):
        return None
    return seq


def probe(source, target):
    iface = socket.if_nametoindex('awdl0')
    nonce = secrets.token_bytes(24)
    ident = secrets.randbelow(65535) + 1
    pending = set()
    replies = set()
    with socket.socket(socket.AF_INET6, socket.SOCK_RAW, socket.IPPROTO_ICMPV6) as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, b'awdl0\0')
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_IF, iface)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_LOOP, 0)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_HOPS, 1)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_UNICAST_HOPS, 1)
        s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_RECVPKTINFO, 1)
        s.bind((str(source), 0, 0, iface))
        if ipaddress.IPv6Address(s.getsockname()[0]) != source:
            raise RuntimeError('ICMPv6 source bind did not stick')
        print(f'P3c2 ICMPv6 bound: {source}%awdl0 -> {target}%awdl0', flush=True)
        start = time.monotonic()
        sent = 0
        while time.monotonic() - start < 7:
            if sent < 3 and time.monotonic() - start >= sent:
                seq = sent + 1
                payload = struct.pack('!BBHHH', 128, 0, 0, ident, seq) + nonce
                # Linux supplies the ICMPv6 checksum for this raw socket.
                s.sendto(payload, (str(target), 0, 0, iface))
                pending.add(seq)
                sent += 1
            s.settimeout(0.1)
            try:
                data, ancillary, flags, peer = s.recvmsg(2048, socket.CMSG_SPACE(20))
            except TimeoutError:
                continue
            if flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC):
                continue
            if not any(level == socket.IPPROTO_IPV6 and typ == socket.IPV6_PKTINFO and
                       len(value) == 20 and value[:16] == source.packed and
                       struct.unpack_from('=I', value, 16)[0] == iface
                       for level, typ, value in ancillary):
                continue
            seq = matches(data, peer[0], source, target, ident, pending, nonce)
            if seq is not None:
                pending.remove(seq)
                replies.add(seq)
                print(f'P3c2 matching remote ICMPv6 Echo Reply seq={seq}', flush=True)
            if len(replies) == 3:
                break
    print(f'P3c2 ICMPv6 sent={sent} matched-remote-replies={len(replies)}', flush=True)
    return 0 if replies else 1


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=ipaddress.IPv6Address)
    p.add_argument('target', type=ipaddress.IPv6Address)
    a = p.parse_args()
    if not a.source.is_link_local or (not a.target.is_link_local and a.target != ipaddress.IPv6Address('ff02::1')) or a.source == a.target or a.source.scope_id or a.target.scope_id:
        p.error('only distinct link-local addresses or ff02::1 on awdl0')
    try:
        return probe(a.source, a.target)
    except (OSError, RuntimeError) as e:
        print(f'P3c2 ICMPv6 probe failed: {e}', flush=True)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
