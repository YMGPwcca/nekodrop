# SPDX-License-Identifier: GPL-2.0-only
import struct
from awdl_mdns import SERVICE, airdrop_ptr_count, query, read_name

q = query()
assert struct.unpack_from('!6H', q) == (0, 0, 1, 0, 0, 0)
assert read_name(q, 12) == (SERVICE, len(q) - 4)
assert airdrop_ptr_count(q) == 0
name = q[12:-4]
# A normal authoritative mDNS PTR response with a compressed instance name.
head = struct.pack('!6H', 0, 0x8400, 0, 1, 0, 0)
rdata = b'\x04test\xc0\x0c'
rr = name + struct.pack('!HHIH', 12, 1, 120, len(rdata)) + rdata
packet = head + rr
assert airdrop_ptr_count(packet) == 1
assert airdrop_ptr_count(packet[:-1]) == 0
assert airdrop_ptr_count(packet + b'\0') == 0
assert airdrop_ptr_count(head + rr[:-2] + b'\xc0\xff') == 0
assert airdrop_ptr_count(head + rr[:-2] + b'\xc0\x00') == 0
assert airdrop_ptr_count(head + name + struct.pack('!HHIH', 12, 1, 0, len(rdata)) + rdata) == 0
assert airdrop_ptr_count(head + rr.replace(b'_airdrop', b'_printer')) == 0
assert airdrop_ptr_count(head + name + struct.pack('!HHIH', 16, 1, 120, len(rdata)) + rdata) == 0
# Bounded compression traversal rejects invalid forward/self pointers.
for bad in (b'\0' * 12 + b'\xc0\x0c', b'\0' * 12 + b'\xc0\x0e\0', b'\0' * 12 + b'\xc0'):
    try:
        read_name(bad, 12)
    except ValueError:
        pass
    else:
        raise AssertionError('invalid DNS pointer accepted')
for n in range(len(packet)):
    assert not airdrop_ptr_count(packet[:n])
print('AirDrop DNS-SD bounded parser fixture PASS')
