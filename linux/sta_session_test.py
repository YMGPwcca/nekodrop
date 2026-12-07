# SPDX-License-Identifier: GPL-2.0-only
from sta_session import split_nm, valid_mac, station_channel, profile_bytes

assert split_nm(r'*:00\:11\:22\:33\:44\:55:my\:ssid\\x:6:2437 MHz:WPA2') == [
    '*', '00:11:22:33:44:55', 'my:ssid\\x', '6', '2437 MHz', 'WPA2']
assert valid_mac('02:11:22:33:44:55')
assert not valid_mac('00:00:00:00:00:00') and not valid_mac('01:11:22:33:44:55')
assert station_channel(6, 2437) and station_channel(149, 5745)
assert not station_channel(5, 5975) and not station_channel(14, 2484)
assert not station_channel(36, 2437) and not station_channel(42, 5210)
profile = profile_bytes('IEEE', '02:11:22:33:44:55', 6, '02:00:00:00:00:01', 'password')
assert b'psk=f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e\n' in profile
assert b'password' not in profile and b'tap=nekosta0\n' in profile
for bad in ('bad\npsk=evil', 'x' * 33, ''):
    try:
        profile_bytes(bad, '02:11:22:33:44:55', 6, '02:00:00:00:00:01', 'password')
    except ValueError:
        pass
    else:
        raise AssertionError('invalid profile accepted')
print('Linux station profile parsing and WPA2 PMK fixture PASS')
