# SPDX-License-Identifier: GPL-3.0-only
"""Tests for the mdstat parser and safe boot assessment."""

import importlib.util
import sys
import unittest
from pathlib import Path

SCRIPT_PATH = (
    Path(__file__).resolve().parents[1]
    / "srv"
    / "salt"
    / "omv"
    / "deploy"
    / "mdrescue"
    / "files"
    / "omv-md-rescue-boot.py"
)

spec = importlib.util.spec_from_file_location("omv_md_rescue_boot", SCRIPT_PATH)
boot = importlib.util.module_from_spec(spec)
assert spec.loader is not None
sys.modules[spec.name] = boot
spec.loader.exec_module(boot)

SAMPLE = """\
Personalities : [raid1]
md0 : active raid1 sda1[0]
      1046528 blocks super 1.2 [2/1] [U_]

md1 : inactive sdb1[1](S)
      1046528 blocks super 1.2

md2 : active raid1 sdc1[0] sdd1[1]
      [==>..................]  resync = 12.5% (123/456) finish=2.3min speed=1234K/sec
"""


class MdstatParserTests(unittest.TestCase):
    def setUp(self):
        self.arrays = {array["name"]: array for array in boot.parse_mdstat(SAMPLE)}

    def test_detects_arrays_and_members(self):
        self.assertEqual(set(self.arrays), {"md0", "md1", "md2"})
        self.assertEqual(self.arrays["md0"]["devicefile"], "/dev/md0")
        self.assertEqual(
            [member["devicefile"] for member in self.arrays["md0"]["members"]],
            ["/dev/sda1"],
        )
        self.assertEqual(self.arrays["md1"]["members"][0]["state"], "spare")

    def test_parses_counts_and_sync_progress(self):
        md0 = self.arrays["md0"]
        self.assertEqual(md0["raid_devices"], 2)
        self.assertEqual(md0["active_devices"], 1)
        md2 = self.arrays["md2"]
        self.assertEqual(md2["syncaction"], "resync")
        self.assertEqual(md2["syncprogress"], 12.5)
        self.assertEqual(md2["syncspeed"], "1234K/sec")
        self.assertEqual(md2["synceta"], "2.3min")

    def test_required_members_is_conservative(self):
        self.assertEqual(boot.required_members(2), 1)
        self.assertEqual(boot.required_members(3), 2)
        self.assertEqual(boot.required_members(4), 3)
        self.assertEqual(boot.required_members(1), 1)


class AssessmentTests(unittest.TestCase):
    def setUp(self):
        self.original_is_block_device = boot.is_block_device
        boot.is_block_device = lambda path: True
        self.addCleanup(
            setattr,
            boot,
            "is_block_device",
            self.original_is_block_device,
        )

    def test_single_member_mirror_is_safe(self):
        array = boot.parse_mdstat(SAMPLE)[1]
        result = boot.assess_array(
            array,
            examine=lambda path: {
                "level": "raid1",
                "raid_devices": 2,
                "uuid": "test",
            },
        )
        self.assertIsNotNone(result)
        self.assertEqual(result["members"], ["/dev/sdb1"])

    def test_non_mirror_is_skipped(self):
        array = boot.parse_mdstat(SAMPLE)[1]
        result = boot.assess_array(
            array,
            examine=lambda path: {
                "level": "raid5",
                "raid_devices": 3,
                "uuid": "test",
            },
        )
        self.assertIsNone(result)

    def test_large_mirror_with_too_many_missing_members_is_skipped(self):
        array = {
            "devicefile": "/dev/md5",
            "inactive": True,
            "members": [
                {"devicefile": "/dev/sde1"},
                {"devicefile": "/dev/sdf1"},
            ],
        }
        result = boot.assess_array(
            array,
            examine=lambda path: {
                "level": "raid1",
                "raid_devices": 4,
                "uuid": "test",
            },
        )
        self.assertIsNone(result)

    def test_active_array_is_skipped(self):
        array = boot.parse_mdstat(SAMPLE)[0]
        self.assertIsNone(boot.assess_array(array))


if __name__ == "__main__":
    unittest.main()
