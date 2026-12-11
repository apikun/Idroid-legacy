"""BuildManifest identification tests against a synthetic IPSW."""

import os
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from fwprep import firmware
from fwprep.errors import FirmwareMismatchError
from . import fixtures


def make_ipsw(**kw):
    members = fixtures.build_ipsw(**kw)
    fd, path = tempfile.mkstemp(suffix=".ipsw")
    os.close(fd)
    with zipfile.ZipFile(path, "w") as zf:
        for name, data in members.items():
            zf.writestr(name, data)
    return path


class TestIdentify(unittest.TestCase):
    def test_identifies_manifest_rootfs(self):
        path = make_ipsw()
        try:
            result = firmware.identify_ipsw(path, "iPhone6,1", "11D257", "7.1.2")
            self.assertEqual(result["rootfs_path"], "058-4438-009.dmg")
            self.assertEqual(result["device_class"], "n51ap")
            self.assertEqual(result["kernelcache_path"], "kernelcache.release.n51")
            self.assertEqual(result["rootfs_selected_by"], "Manifest.OS.Info.Path")
            self.assertGreater(result["rootfs_size"], 0)
        finally:
            os.unlink(path)

    def test_rejects_other_build(self):
        path = make_ipsw(manifest=fixtures.build_manifest(build="11D999"))
        try:
            with self.assertRaises(FirmwareMismatchError):
                firmware.identify_ipsw(path, "iPhone6,1", "11D257")
        finally:
            os.unlink(path)

    def test_rejects_other_device(self):
        path = make_ipsw(manifest=fixtures.build_manifest(device_class="n53ap"))
        try:
            with self.assertRaises(FirmwareMismatchError):
                firmware.identify_ipsw(path, "iPhone6,1", "11D257")
            # explicit override still works (iPhone6,2 target)
            result = firmware.identify_ipsw(path, "iPhone6,2", "11D257")
            self.assertEqual(result["device_class"], "n53ap")
        finally:
            os.unlink(path)

    def test_not_a_zip(self):
        fd, path = tempfile.mkstemp(suffix=".ipsw")
        os.write(fd, b"not a zip")
        os.close(fd)
        try:
            with self.assertRaises(FirmwareMismatchError):
                firmware.identify_ipsw(path, "iPhone6,1", "11D257")
        finally:
            os.unlink(path)


if __name__ == "__main__":
    unittest.main()
