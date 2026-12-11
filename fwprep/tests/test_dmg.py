"""UDIF parser tests against a synthetic image with known output."""

import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from fwprep import dmg, hfs
from . import fixtures


class TestKoly(unittest.TestCase):
    def setUp(self):
        self.udif = fixtures.build_udif(fixtures.build_partition())
        fd, self.path = tempfile.mkstemp(suffix=".dmg")
        os.write(fd, self.udif)
        os.close(fd)

    def tearDown(self):
        os.unlink(self.path)

    def test_koly_parsed(self):
        koly = dmg.parse_koly(self.path)
        self.assertEqual(koly["version"], 4)
        self.assertEqual(koly["header_size"], 512)
        self.assertEqual(koly["data_fork_offset"], 0)
        # forks are contiguous; alignment padding may precede the koly trailer
        self.assertLessEqual(
            koly["rsrc_fork_offset"] + koly["rsrc_fork_length"],
            len(self.udif) - 512)
        self.assertEqual(koly["data_fork_length"], koly["rsrc_fork_offset"])
        self.assertEqual(koly["sector_count"], 96)

    def test_mish_chunks(self):
        _, tables = dmg.list_tables(self.path)
        self.assertEqual(len(tables), 1)
        chunks = tables[0]["chunks"]
        self.assertEqual(len(chunks), 4)
        self.assertEqual([c["type_name"] for c in chunks],
                         ["ZERO", "RAW", "ZLIB", "ZERO"])
        self.assertEqual(chunks[1]["sector_count"], 30)
        self.assertEqual(chunks[2]["sector"], 32)

    def test_not_a_dmg(self):
        fd, p = tempfile.mkstemp(suffix=".bin")
        os.write(fd, b"garbage" * 100)
        os.close(fd)
        try:
            with self.assertRaises(dmg.DmgFormatError):
                dmg.parse_koly(p)
        finally:
            os.unlink(p)


class TestExtraction(unittest.TestCase):
    def test_partition_reconstruction(self):
        partition = fixtures.build_partition()
        udif = fixtures.build_udif(partition)
        fd, src = tempfile.mkstemp(suffix=".dmg")
        os.write(fd, udif)
        os.close(fd)
        fd, out = tempfile.mkstemp(suffix=".img")
        os.close(fd)
        os.unlink(out)
        try:
            _, tables = dmg.list_tables(src)
            stats = dmg.extract_partition(src, out, tables[0])
            with open(out, "rb") as f:
                got = f.read()
            self.assertEqual(got, partition)
            self.assertEqual(stats["chunks"], 4)
            self.assertEqual(stats["unsupported"], [])
        finally:
            os.unlink(src)
            if os.path.exists(out):
                os.unlink(out)

    def test_volume_header_on_extracted(self):
        partition = fixtures.build_partition()
        udif = fixtures.build_udif(partition)
        fd, src = tempfile.mkstemp(suffix=".dmg")
        os.write(fd, udif)
        os.close(fd)
        out = src + ".img"
        try:
            _, tables = dmg.list_tables(src)
            dmg.extract_partition(src, out, tables[0])
            header = hfs.read_volume_header(out)
            self.assertTrue(header["ok"], header)
            self.assertEqual(header["signature"], "HX")
            self.assertEqual(header["block_size"], 512)
            self.assertEqual(header["total_blocks"], 96)
        finally:
            os.unlink(src)
            if os.path.exists(out):
                os.unlink(out)


if __name__ == "__main__":
    unittest.main()
