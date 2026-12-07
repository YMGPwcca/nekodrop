# SPDX-License-Identifier: GPL-2.0-only
import ipaddress
import struct
from awdl_echo import matches

local = ipaddress.IPv6Address('fe80::1')
peer = ipaddress.IPv6Address('fe80::2')
mcast = ipaddress.IPv6Address('ff02::1')
nonce = bytes(range(24))
packet = struct.pack('!BBHHH', 129, 0, 0, 41, 2) + nonce
assert matches(packet, str(peer), local, mcast, 41, {2}, nonce) == 2
assert matches(packet, str(peer), local, peer, 41, {2}, nonce) == 2
assert matches(packet, str(local), local, mcast, 41, {2}, nonce) is None
assert matches(packet, 'fe80::3', local, peer, 41, {2}, nonce) is None
assert matches(packet, '2001:db8::2', local, mcast, 41, {2}, nonce) is None
assert matches(packet, str(peer), local, mcast, 42, {2}, nonce) is None
assert matches(packet, str(peer), local, mcast, 41, {1}, nonce) is None
assert matches(packet, str(peer), local, mcast, 41, {2}, bytes(24)) is None
assert matches(packet[:-1], str(peer), local, mcast, 41, {2}, nonce) is None
assert matches(bytes([128]) + packet[1:], str(peer), local, mcast, 41, {2}, nonce) is None
print('AWDL ICMPv6 nonce/remote reply fixture PASS')
