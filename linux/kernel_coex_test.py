# SPDX-License-Identifier: GPL-2.0-only
import tempfile
from pathlib import Path
from kernel_coex import capability_sections, handoff_error, inspect, HEADINGS

INFO = '''Wiphy phy18
\tSupported interface modes:
\t\t * managed
\t\t * P2P-GO
\t\t * monitor
\tBand 1:
\t\tFrequencies:
\t\t\t* 2437.0 MHz [6] (22.0 dBm)
\tsoftware interface modes (can always be added):
\t\t * monitor
\tvalid interface combinations:
\t\t * #{ managed } <= 1, #{ P2P-client, P2P-GO } <= 1,
\t\t   total <= 2, #channels <= 2
\t\t * #{ managed } <= 2,
\t\t   total <= 2, #channels <= 1
\tSupported commands:
\t\t * new_interface
'''
sections = capability_sections(INFO)
assert len(sections[HEADINGS[0]]) == 3
assert len(sections[HEADINGS[1]]) == 1
assert len(sections[HEADINGS[2]]) == 4
assert '#channels <= 2' in '\n'.join(sections[HEADINGS[2]])
assert 'new_interface' not in str(sections) and '2437' not in str(sections)
assert handoff_error(True, False, False) is not None
assert handoff_error(True, False, True) is None
assert handoff_error(False, True, False) is None
assert handoff_error(False, False, False) is not None
assert handoff_error(True, True, True) is not None
assert handoff_error(False, True, True) is not None
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    bdf = '0000:c0:00.0'
    dev = root / 'bus/pci/devices' / bdf
    iface = dev / 'net/wlan18'
    iface.mkdir(parents=True)
    phy = root / 'phy18'
    phy.mkdir()
    (iface / 'phy80211').symlink_to(phy)
    driver = root / 'iwlwifi'
    driver.mkdir()
    (dev / 'driver').symlink_to(driver)
    calls = []
    def run(cmd, **kwargs):
        calls.append(cmd)
        assert kwargs['env']['LC_ALL'] == 'C'
        if cmd == ['iw', 'dev', 'wlan18', 'link']:
            return 'Connected to 00:11:22:33:44:55\n\tSSID: private\n\tfreq: 5745\n'
        if cmd == ['iw', 'phy', 'phy18', 'info']:
            return INFO
        raise AssertionError('unexpected command')
    name, phy, freq, out = inspect(bdf, root, run)
    assert (name, phy, freq) == ('wlan18', 'phy18', '5745')
    assert 'private' not in str(out) and len(calls) == 2
    (dev / 'driver').unlink()
    (root / 'vfio-pci').mkdir()
    (dev / 'driver').symlink_to(root / 'vfio-pci')
    try:
        inspect(bdf, root, run)
    except RuntimeError:
        pass
    else:
        raise AssertionError('wrong driver accepted')
    assert len(calls) == 2
print('Kernel coexistence inventory and VFIO handoff opt-in fixtures PASS')
