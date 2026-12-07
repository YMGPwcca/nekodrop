# SPDX-License-Identifier: GPL-2.0-only
from sta_guard import effective_country, check_regulatory, check_channels, restore_wifi, common_power_plan

REG = '''global
country VN: DFS-FCC
    (2400 - 2483 @ 40), (N/A, 23), (N/A)
    (5150 - 5250 @ 80), (N/A, 23), (N/A), NO-OUTDOOR, AUTO-BW
    (5725 - 5850 @ 80), (N/A, 30), (N/A), AUTO-BW
phy#0 (self-managed)
country US: DFS-UNSET
    (2402 - 2437 @ 40), (6, 22), (N/A), AUTO-BW, NO-HT40MINUS, NO-80MHZ, NO-160MHZ
    (2422 - 2462 @ 40), (6, 22), (N/A), AUTO-BW, NO-80MHZ, NO-160MHZ
    (5735 - 5755 @ 80), (6, 22), (N/A), AUTO-BW, NO-HT40MINUS, NO-160MHZ, NO-320MHZ
phy#1 (self-managed)
country VN: DFS-UNSET
    (2400 - 2483 @ 40), (N/A, 23), (N/A)
    (5725 - 5850 @ 80), (N/A, 30), (N/A), AUTO-BW
'''
INFO = '''Band 1:
    Frequencies:
        * 2437 MHz [6] (20.0 dBm)
        * 2442 MHz [7] (disabled)
Band 2:
    Frequencies:
        * 5745 MHz [149] (22.0 dBm)
        * 5220 MHz [44] (20.0 dBm) (no IR)
        * 5260 MHz [52] (20.0 dBm) (radar detection)
        * 5765 MHz [153] (20.0 dBm) (no 20MHz)
Band 4:
    Frequencies:
        * 6695 MHz [149] (disabled)
'''

def rejects(fn):
    try:
        fn()
    except RuntimeError:
        return
    raise AssertionError('expected refusal')

assert effective_country(REG, 'phy0') == 'US'
assert effective_country(REG, 'phy1') == 'VN'
assert effective_country(REG, 'phy7') == 'VN'
assert effective_country('global\ncountry VN: DFS-UNSET\n', 'phy0') == 'VN'
assert check_regulatory(REG, INFO, 'phy1', 'VN', [6, 149]) == 'VN'
assert check_regulatory(REG, INFO, 'phy0', 'VN', [6]) == 'US'
assert check_regulatory(REG, INFO, 'phy0', 'VN', [6, 149]) == 'US'
rejects(lambda: check_regulatory(REG.replace('country VN:', 'country DE:', 1), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG.replace('phy#0 (self-managed)', 'phy#0'), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG.replace('country US:', 'country 00:'), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG.replace('(5725 - 5850 @ 80)', '(5725 - 5750 @ 80)', 1), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG.replace('(5725 - 5850 @ 80)', '(5725 - 5850 @ 10)', 1), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG.replace('(N/A, 30), (N/A), AUTO-BW', '(N/A, 20), (N/A), AUTO-BW', 1), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG.replace('(5735 - 5755 @ 80), (6, 22), (N/A)', '(5735 - 5755 @ 80), (6, 22), (N/A), NO-IR'), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG.replace('(5735 - 5755 @ 80), (6, 22), (N/A)', '(5735 - 5755 @ 80), (6, 22), (0 ms)'), INFO, 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG, INFO.replace('(22.0 dBm)', '(23.0 dBm)'), 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG, INFO.replace('(22.0 dBm)', '(22.0 dBm) (passive scan)'), 'phy0', 'VN', [6, 149]))
rejects(lambda: check_regulatory(REG, INFO, 'phy1', '', [149]))
for ch in (7, 44, 52, 153, 161):
    rejects(lambda ch=ch: check_channels(INFO, [ch]))
rejects(lambda: check_channels(INFO + '\n * 5745 MHz [149] (20.0 dBm)\n', [149]))
rejects(lambda: check_channels(' * 5745 MHz [149]\n', [149]))
# iw prints a fractional suffix when NL80211_FREQUENCY_ATTR_OFFSET is set.
for suffix in ('.0', '.000'):
    fractional = INFO.replace('2437 MHz', '2437' + suffix + ' MHz').replace('5745 MHz', '5745' + suffix + ' MHz')
    assert check_channels(fractional, [6, 149]) == {6: 20.0, 149: 22.0}
    assert check_regulatory(REG, fractional, 'phy0', 'VN', [6, 149]) == 'US'
assert check_channels(INFO + '\n * 5745.000 MHz [149] (22.0 dBm)\n', [149]) == {149: 22.0}
rejects(lambda: check_channels(INFO.replace('2437 MHz', '2437.5 MHz'), [6]))
rejects(lambda: check_channels(INFO.replace('2437 MHz', '2437.001 MHz'), [6]))
rejects(lambda: check_channels(INFO.replace('2437 MHz [6]', '2437 MHz [7]'), [6]))
rejects(lambda: check_channels(INFO + '\n * 5745.0 MHz [149] (22.0 dBm) (no IR)\n', [149]))
rejects(lambda: check_channels(INFO.replace('2437 MHz [6] (20.0 dBm)', '2437.0 MHz [6] (20.0 dBm) (disabled)'), [6]))
try:
    check_channels(INFO.replace('2437 MHz', '2437.5 MHz'), [6])
except RuntimeError as exc:
    assert '0 distinct exact entries' in str(exc) and '2437.5 MHz [6]' in str(exc)
else:
    raise AssertionError('nonzero offset accepted')

# Same fixture as the observed VN/US pair. Channel 6 is 20 dBm here,
# so the common cap is 14 dBm; a 22 dBm PHY row would yield 16 dBm.
assert common_power_plan(REG, INFO, 'phy0', 'VN', 6, 149) == 'VN:US:6:149:112'
assert common_power_plan(REG, INFO.replace('(20.0 dBm)', '(22.0 dBm)'), 'phy0', 'VN', 6, 149) == 'VN:US:6:149:128'
assert common_power_plan(REG, INFO, 'phy1', 'VN', 6, 6) == ''
rejects(lambda: common_power_plan(REG, INFO, 'phy0', 'VN', 149, 6))
rejects(lambda: common_power_plan(REG.replace('(5725 - 5850 @ 80), (N/A, 30), (N/A), AUTO-BW', '(5725 - 5850 @ 80), (N/A, 30), (N/A), AUTO-BW\n    (5740 - 5750 @ 20), (N/A, 20), (N/A), NO-IR', 1), INFO, 'phy0', 'VN', 6, 149))
rejects(lambda: common_power_plan(REG, INFO.replace('(22.0 dBm)', '(6.0 dBm)'), 'phy0', 'VN', 6, 149))

# Simulate PCI interface appearing before NM, then being renamed and a
# disconnected profile being activated. Verify gateway, not just binding.
now = [0.0]
calls = []
interfaces = iter(['wlan15', 'wlan16', 'wlan16'])
def iface(_):
    return next(interfaces)
def nm(*args, **kw):
    calls.append(args)
    if len(calls) == 1:
        raise RuntimeError('NM not ready')
    if len(calls) == 2:
        return '--'
    if args[0] == '--wait':
        return ''
    return 'original-uuid'
def sleep(n):
    now[0] += n
assert restore_wifi('0000:c0:00.0', 'original-uuid', iface, nm,
                    lambda _: ('192.168.1.1', 600), lambda *_: True,
                    clock=lambda: now[0], sleep=sleep) == 'wlan16'
assert any(c[0] == '--wait' and c[-1] == 'wlan16' for c in calls)
rejects(lambda: restore_wifi('bdf', 'uuid', lambda _: 'wlan0',
                            lambda *a, **kw: 'uuid', lambda _: ('192.168.1.1', 600),
                            lambda *_: False, timeout=2, clock=lambda: now[0], sleep=sleep))
print('Kernel regulatory preflight and NetworkManager recovery fixtures PASS')
