"""Milestone 2 tests: HFS+/decmpfs reader, Mach-O parser, syscall recovery.

Synthetic structures are built byte-by-byte here (no Apple firmware needed),
so these tests run anywhere. The real-firmware behaviour is exercised by the
C++ loader tests (macho/macho_test) and by the fwprep commands documented in
docs/TEST-REPORT-MILESTONE-2.md.
"""

import struct
import unittest
import zlib

from fwprep import hfsplus, macho, syscalls


def build_fork(size=0x1000, blocks=4, extents=((20002, 3072),), clump=4096):
    raw = bytearray(80)
    struct.pack_into(">Q", raw, 0, size)
    struct.pack_into(">I", raw, 8, clump)
    struct.pack_into(">I", raw, 12, blocks)
    for i, (start, count) in enumerate(extents[:8]):
        struct.pack_into(">II", raw, 16 + 8 * i, start, count)
    return bytes(raw)


def build_catalog_key(parent, name):
    encoded = name.encode("utf-16-be")
    key = struct.pack(">IH", parent, len(encoded) // 2) + encoded
    return struct.pack(">H", len(key)) + key


def build_file_record(file_id, data_size=0, rsrc_size=0):
    rec = bytearray(248)
    struct.pack_into(">H", rec, 0, hfsplus.RECORD_FILE)
    struct.pack_into(">H", rec, 2, 0x86)
    struct.pack_into(">I", rec, 8, file_id)
    rec[88:88 + 80] = build_fork(data_size, 0, ())
    rec[168:168 + 80] = build_fork(rsrc_size, 0, ())
    return bytes(rec)


class TestHfsStructures(unittest.TestCase):
    def test_fork_parse(self):
        fork = hfsplus.Fork(build_fork(0x1234, 7, ((10, 2), (20, 5))))
        self.assertEqual(fork.logical_size, 0x1234)
        self.assertEqual(fork.total_blocks, 7)
        self.assertEqual(fork.extents, [(10, 2), (20, 5)])

    def test_fork_rejects_truncation(self):
        with self.assertRaises(hfsplus.HFSError):
            hfsplus.Fork(b"\x00" * 40)

    def test_catalog_key(self):
        key = build_catalog_key(187, "dyld")[2:]
        parent, name = hfsplus._Catalog.parse_key(key)
        self.assertEqual((parent, name), (187, "dyld"))

    def test_catalog_key_rejects_bad_length(self):
        with self.assertRaises(hfsplus.HFSError):
            hfsplus._Catalog.parse_key(struct.pack(">IH", 6, 2) + b"\x00\x01")

    def test_split_record(self):
        key = build_catalog_key(2, " Applications".strip())
        rec = key + build_file_record(66517)
        key_bytes, payload = hfsplus._BTree.split_record(rec)
        self.assertEqual(len(key_bytes), 6 + len("Applications".encode("utf-16-be")))
        self.assertEqual(len(payload), 248)

    def test_split_record_rejects_overrun(self):
        bad = struct.pack(">H", 0xFFFF) + b"\x00" * 10
        with self.assertRaises(hfsplus.HFSError):
            hfsplus._BTree.split_record(bad)

    def test_volume_header_rejects_bad_signature(self):
        import os
        import tempfile
        img = bytearray(2048)
        img[1024:1026] = b"XX"
        fd, path = tempfile.mkstemp(suffix=".img")
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(img)
            with self.assertRaises(hfsplus.HFSError):
                hfsplus.HFSVolume(path)
        finally:
            os.unlink(path)

    def test_btree_empty_is_valid(self):
        volume = hfsplus.HFSVolume.__new__(hfsplus.HFSVolume)
        volume.extents_fork = hfsplus.Fork(build_fork(0x1000, 1, ((1, 1),)))
        tree = hfsplus._BTree.__new__(hfsplus._BTree)
        tree.volume = volume
        tree.name = "test"
        tree.node_size = 0
        tree.records = []
        tree.records_note = None
        tree.first_leaf = 0
        tree.leaf_records = 0
        tree.total_nodes = 1
        tree._load_leaves()
        self.assertEqual(tree.records, [])
        self.assertEqual(tree.records_note, "empty B-tree")


class FakeVolume:
    """Minimal stand-in for HFSVolume used by the decmpfs tests."""

    def __init__(self, rsrc):
        self._rsrc = rsrc
        self.block_size = 4096

    def read_entry(self, entry, fork="data"):
        return self._rsrc


class TestDecmpfs(unittest.TestCase):
    def test_type4_block_table(self):
        # Build a type-4 resource fork exactly like the real layout:
        # head @0 = 0x100 (table offset), count @260, entries @264,
        # zlib blocks from 328, 64 KiB per block.
        blocks = [bytes(range(256)) * 256, b"\x01\x02\x03"]  # 64 KiB + 3 B
        streams = [zlib.compress(b) for b in blocks]
        table_off = 260
        data_start = 328
        offsets = []
        cur = data_start
        for s in streams:
            offsets.append(cur)
            cur += len(s)
        rsrc = bytearray(cur)
        struct.pack_into(">I", rsrc, 0, 0x100)
        struct.pack_into("<I", rsrc, table_off, len(streams))
        for i, (off, s) in enumerate(zip(offsets, streams)):
            struct.pack_into("<II", rsrc, 264 + 8 * i,
                             off - table_off, len(s))
            rsrc[off:off + len(s)] = s
        expected = sum(len(b) for b in blocks)
        entry = {"name": "synthetic", "id": 7}
        out = hfsplus.HFSVolume._decmpfs_blocks(FakeVolume(bytes(rsrc)), entry, expected)
        self.assertEqual(out, b"".join(blocks))

    def test_type4_raw_block_with_ff_prefix(self):
        payload = b"\xaa\xbb\xcc\xdd"
        raw_block = b"\xff" + payload
        rsrc = bytearray(328 + len(raw_block))
        struct.pack_into(">I", rsrc, 0, 0x100)
        struct.pack_into("<I", rsrc, 260, 1)
        struct.pack_into("<II", rsrc, 264, 328 - 260, len(raw_block))
        rsrc[328:328 + len(raw_block)] = raw_block
        entry = {"name": "raw", "id": 8}
        out = hfsplus.HFSVolume._decmpfs_blocks(FakeVolume(bytes(rsrc)), entry, len(payload))
        self.assertEqual(out, payload)

    def test_type4_rejects_bad_table_offset(self):
        rsrc = bytearray(400)
        struct.pack_into(">I", rsrc, 0, 0x200)  # not 0x100
        with self.assertRaises(hfsplus.HFSError):
            hfsplus.HFSVolume._decmpfs_blocks(FakeVolume(bytes(rsrc)), {"name": "x", "id": 1}, 10)

    def test_type4_rejects_bad_block_size(self):
        rsrc = bytearray(400)
        struct.pack_into(">I", rsrc, 0, 0x100)
        struct.pack_into("<I", rsrc, 260, 1)
        struct.pack_into("<II", rsrc, 264, 328 - 260, 4)
        rsrc[328:332] = b"\xde\xad\xbe\xef"  # neither zlib nor 0xff+raw
        with self.assertRaises(hfsplus.HFSError):
            hfsplus.HFSVolume._decmpfs_blocks(FakeVolume(bytes(rsrc)), {"name": "x", "id": 1}, 10)

    def test_inline_zlib(self):
        body = zlib.compress(b"hello decmpfs")
        out = hfsplus.HFSVolume._decmpfs_stream(body, 14)
        self.assertEqual(out, b"hello decmpfs")

    def test_inline_raw_with_ff(self):
        out = hfsplus.HFSVolume._decmpfs_stream(b"\xffraw!", 4)
        self.assertEqual(out, b"raw!")

    def test_inline_raw_size_mismatch(self):
        with self.assertRaises(hfsplus.HFSError):
            hfsplus.HFSVolume._decmpfs_stream(b"\xffraw!", 9)


def macho_header(is64=True, cputype=macho.CPU_ARM64, filetype=macho.MH_EXECUTE,
                 ncmds=0, sizeofcmds=0, flags=0):
    return struct.pack("<IiiIIII", macho.MH_MAGIC_64 if is64 else macho.MH_MAGIC,
                       cputype, 0, filetype, ncmds, sizeofcmds, flags) + \
        (struct.pack("<I", 0) if is64 else b"")


def segment_command(name, vmaddr, vmsize, fileoff, filesize, sections=(),
                    is64=True):
    seg = name.encode()[:16].ljust(16, b"\x00")
    body = struct.pack("<QQQQiiII", vmaddr, vmsize, fileoff, filesize, 5, 5,
                       len(sections), 0)
    sects = b""
    for s in sections:
        sn = s[0].encode()[:16].ljust(16, b"\x00")
        gn = (s[1] or name).encode()[:16].ljust(16, b"\x00")
        sects += sn + gn + struct.pack("<QQIIIII", s[2], s[3], s[4], 0, 0, 0, 0) \
            + b"\x00" * 12
    return struct.pack("<II", macho.LC_SEGMENT_64 if is64 else 0x1,
                        72 + len(sects)) + seg + body + sects


def main_command(entryoff, stacksize=0):
    return struct.pack("<IIQQ", macho.LC_MAIN, 24, entryoff, stacksize)


def symtab_command(symoff, nsyms, stroff, strsize):
    return struct.pack("<IIIIII", macho.LC_SYMTAB, 24, symoff, nsyms, stroff, strsize)


def codesig_command(off, size):
    return struct.pack("<IIII", macho.LC_CODE_SIGNATURE, 16, off, size)


def dylib_command(name, cmd=macho.LC_LOAD_DYLIB):
    raw = name.encode() + b"\x00"
    total = 24 + len(raw)
    return struct.pack("<IIIIIII", cmd, total, 24, 0, 0, 0, 0) + raw


def build_image(segments, extra_commands, file_size=None):
    """Concatenate header + commands + file data, returning bytes."""
    cmds = b"".join(segments) + b"".join(extra_commands)
    header = macho_header(ncmds=len(segments) + len(extra_commands),
                          sizeofcmds=len(cmds))
    return header + cmds


class TestMachoParser(unittest.TestCase):
    def test_header_and_entry(self):
        seg = segment_command("__TEXT", 0x100000000, 0x4000, 0, 0x4000,
                              sections=[("__text", "__TEXT", 0x100000100, 0x100, 0x100, 0)])
        img = build_image([seg], [main_command(0x100)])
        # pad to fileoff+filesize
        img = img.ljust(0x4000, b"\x00")
        hdr = macho.parse_macho(img)
        self.assertEqual(hdr["filetype"], macho.MH_EXECUTE)
        self.assertEqual(hdr["entry"]["kind"], "LC_MAIN")
        self.assertEqual(hdr["entry"]["entryoff"], 0x100)
        self.assertEqual(hdr["segments"][0]["sections"][0]["sectname"], "__text")
        self.assertTrue(macho.is_macho(img))

    def test_fat_selection(self):
        slice64 = build_image([segment_command("__TEXT", 0x120000000, 0x2000, 0, 0x2000)],
                               [], ).ljust(0x2000, b"\x00")
        slice32 = macho_header(is64=False, cputype=macho.CPU_ARMV7)
        fat = struct.pack(">II", 0xCAFEBABE, 2)
        off1 = 8 + 40
        fat += struct.pack(">IIIII", macho.CPU_ARMV7, 0, off1, len(slice32), 2)
        fat += struct.pack(">IIIII", macho.CPU_ARM64, 0, off1 + len(slice32),
                          len(slice64), 2)
        fat = fat + slice32 + slice64
        arches = macho.parse_fat(fat)
        self.assertEqual(len(arches), 2)
        picked = macho.select_arm64_slice(fat)
        self.assertEqual(picked[:4], struct.pack("<I", macho.MH_MAGIC_64))

    def test_fat_rejects_no_arm64(self):
        fat = struct.pack(">II", 0xCAFEBABE, 1) + \
            struct.pack(">IIIII", macho.CPU_ARMV7, 0, 28, 100, 2) + b"\x00" * 100
        with self.assertRaises(macho.MachOError):
            macho.select_arm64_slice(fat)

    def test_is_macho_endianness(self):
        self.assertTrue(macho.is_macho(struct.pack("<I", macho.MH_MAGIC_64)))
        self.assertTrue(macho.is_macho(struct.pack(">I", 0xCAFEBABE)))
        self.assertFalse(macho.is_macho(b"\x00\x00\x00\x00"))

    def test_rejects_truncated(self):
        seg = segment_command("__TEXT", 0x100000000, 0x4000, 0, 0x4000)
        img = build_image([seg], [main_command(0x100)])
        with self.assertRaises(macho.MachOError):
            macho.parse_macho(img[:20])

    def test_rejects_bad_magic(self):
        with self.assertRaises(macho.MachOError):
            macho.parse_macho(b"ZZZZ" + b"\x00" * 60)

    def test_rejects_wrong_cpu(self):
        seg = segment_command("__TEXT", 0x100000000, 0x4000, 0, 0x4000)
        img = build_image([seg], [main_command(0x100)]).ljust(0x4000, b"\x00")
        img = bytearray(img)
        struct.pack_into("<i", img, 4, macho.CPU_ARMV7)
        with self.assertRaises(macho.MachOError):
            macho.parse_macho(bytes(img))

    def test_rejects_oversized_sizeofcmds(self):
        seg = segment_command("__TEXT", 0x100000000, 0x4000, 0, 0x4000)
        img = bytearray(build_image([seg], [main_command(0x100)]))
        struct.pack_into("<I", img, 20, 0x7FFFFFF0)
        with self.assertRaises(macho.MachOError):
            macho.parse_macho(bytes(img))

    def test_rejects_segment_outside_file(self):
        seg = segment_command("__TEXT", 0x100000000, 0x4000, 0x9000, 0x4000)
        img = build_image([seg], [main_command(0x100)]).ljust(0x4000, b"\x00")
        with self.assertRaises(macho.MachOError):
            macho.parse_macho(img)

    def test_entry_outside_text_rejected(self):
        seg = segment_command("__TEXT", 0x100000000, 0x1000, 0, 0x1000)
        img = build_image([seg], [main_command(0x9000)]).ljust(0x1000, b"\x00")
        with self.assertRaises(macho.MachOError):
            macho.parse_macho(img)

    def test_symbols(self):
        seg = segment_command("__TEXT", 0x100000000, 0x1000, 0, 0x1000)
        strtab = b"\x00_main\x00"
        symoff = 0x100
        nlist = struct.pack("<IBBHQ", 1, 0x0F, 1, 0, 0x100000100)
        extra = [symtab_command(symoff, 1, 0x200, len(strtab)),
                 codesig_command(0x300, 16)]
        img = build_image([seg], extra)
        img = img.ljust(symoff, b"\x00") + nlist
        img = img.ljust(0x200, b"\x00") + strtab
        img = img.ljust(0x300, b"\x00") + b"\xfa\xde\x0c\xc0" + b"\x00" * 12
        img = img.ljust(0x1000, b"\x00")
        hdr = macho.parse_macho(img)
        self.assertTrue(hdr["symtab"]["present"])
        symbols = macho.parse_symbols(img, hdr)
        self.assertEqual([s["name"] for s in symbols], ["_main"])
        self.assertEqual(symbols[0]["value"], 0x100000100)
        self.assertTrue(hdr["code_signature"]["present"])

    def test_dyld_info_bounds(self):
        seg = segment_command("__TEXT", 0x100000000, 0x1000, 0, 0x1000)
        info = struct.pack("<II10I", 0x80000022, 48,
                           0x10, 4, 0x20, 4, 0x30, 4, 0x40, 4, 0x50, 4)
        img = build_image([seg], [info]).ljust(0x1000, b"\x00")
        hdr = macho.parse_macho(img)
        self.assertTrue(hdr["dyld_info"])
        self.assertEqual(hdr["dyld_info"]["bind_size"], 4)


class TestSyscalls(unittest.TestCase):
    def test_decode_movn_x16(self):
        # 0x92800130 = movn x16, #9  -> ~9
        rd, value, kind = syscalls._decode_wide(0x92800130)
        self.assertEqual((rd, kind), (16, "movn"))
        self.assertEqual(value - (1 << 64), -10)

    def test_decode_movn_w16(self):
        # 0x12800050 = movn w16, #2  -> 0xFFFFFFFD (a 32-bit negative)
        rd, value, kind = syscalls._decode_wide(0x12800050)
        self.assertEqual((rd, kind), (16, "movn"))
        self.assertEqual(value, 0xFFFFFFFD)

    def test_decode_movz_x16_shifted(self):
        # 0xD2A003E3 = movz x3, #0x1F, lsl #16
        rd, value, kind = syscalls._decode_wide(0xD2A003E3)
        self.assertEqual(rd, 3)
        self.assertEqual(value, 0x1F0000)

    def test_track_movn_then_svc(self):
        self.assertEqual(
            syscalls.track_x16([0x92800130, syscalls.SVC_0x80], 0),
            (1 << 64) - 10)

    def test_track_movz_then_svc(self):
        self.assertEqual(
            syscalls.track_x16([0xD2802E30, syscalls.SVC_0x80], 0), 0x171)

    def test_track_unknown_write_is_unresolved(self):
        # ldr x16, [x0] (0xF9400010) cannot be resolved from the window alone.
        self.assertIsNone(syscalls.track_x16([0xF9400010, syscalls.SVC_0x80], 0))

    def test_svc_encoding(self):
        # svc #0x80 encodes as 0xD4001001 (imm16 0x80 in bits 5..20).
        self.assertEqual(syscalls.SVC_0x80, 0xD4000001 | (0x80 << 5))

    def test_summarize_classification(self):
        sites = [{"value": 1}, {"value": 20},
                 {"value": (1 << 64) - 10}, {"value": 0xFFFFFFFD},
                 {"value": None}]
        out = syscalls.summarize(sites)
        bsd = [v["bsd_n"] for v in out["values"] if v.get("bsd_n")]
        traps = [v["mach_trap"] for v in out["values"] if "mach_trap" in v]
        self.assertEqual(bsd, [1, 20])
        self.assertIn(-10, traps)
        self.assertIn(-3, traps)
        self.assertEqual(out["unresolved"], 1)


if __name__ == "__main__":
    unittest.main()
