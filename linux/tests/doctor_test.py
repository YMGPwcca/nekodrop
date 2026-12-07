# SPDX-License-Identifier: GPL-2.0-only
import importlib.util
import tempfile
import unittest
from pathlib import Path

spec = importlib.util.spec_from_file_location('doctor', Path(__file__).resolve().parents[1] / 'doctor.py')
doctor = importlib.util.module_from_spec(spec)
spec.loader.exec_module(doctor)


class DoctorTest(unittest.TestCase):
    def test_inventory(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bdf = '0000:00:14.3'
            dev = root / 'bus/pci/devices' / bdf
            dev.mkdir(parents=True)
            for name, value in {'vendor': '0x8086', 'device': '0x51f0', 'class': '0x028000'}.items():
                (dev / name).write_text(value + '\n')
            group = root / 'kernel/iommu_groups/9'
            (group / 'devices').mkdir(parents=True)
            (group / 'devices' / bdf).symlink_to(dev)
            (dev / 'iommu_group').symlink_to(group)
            driver = root / 'bus/pci/drivers/iwlwifi'
            driver.mkdir(parents=True)
            (dev / 'driver').symlink_to(driver)
            (dev / 'net/wlan0').mkdir(parents=True)
            other = dev.parent / '0000:01:00.0'
            other.mkdir()
            (other / 'vendor').write_text('0x10ec')
            (other / 'class').write_text('0x028000')
            cards = doctor.scan(root)['intel_wireless_candidates']
            self.assertEqual(len(cards), 1)
            self.assertEqual(cards[0]['pci_id'], '8086:51f0')
            self.assertEqual(cards[0]['driver'], 'iwlwifi')
            self.assertEqual(cards[0]['interfaces'], ['wlan0'])
            self.assertTrue(cards[0]['single_device_group'])
            (group / 'devices' / other.name).symlink_to(other)
            self.assertFalse(doctor.scan(root)['intel_wireless_candidates'][0]['single_device_group'])
            (dev / 'iommu_group').unlink()
            self.assertIsNone(doctor.scan(root)['intel_wireless_candidates'][0]['iommu_group'])


if __name__ == '__main__':
    unittest.main()
