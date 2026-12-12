"""Read-only HFS+/HFSX volume reader (catalog, extents, file data).

Purpose: iDroid Legacy must inspect *real* iOS 7.1.2 user-space binaries
(Mach-O) before writing any loader code. This module walks the extracted
`Apple_HFSX` partition image and returns file bytes, so every Mach-O fact in
the Milestone 2 documents is measured on the real firmware instead of assumed.

Layout reference: `bsd/hfs/hfs_format.h` from apple-oss-distributions/xnu
(tag xnu-2422.115.4). All on-disk integers are big-endian; structs are packed.

Offsets used (volume header at byte 1024 of the volume):
    signature        u16 @0x000   ('H+' = HFS+, 'HX' = HFSX)
    version          u16 @0x002
    attributes       u32 @0x004
    journalInfoBlock u32 @0x00C
    fileCount        u32 @0x020
    folderCount      u32 @0x024
    blockSize        u32 @0x028
    totalBlocks      u32 @0x02C
    freeBlocks       u32 @0x030
    allocationFile   HFSPlusForkData @0x070 (80 B)
    extentsFile      HFSPlusForkData @0x0C0 (80 B)
    catalogFile      HFSPlusForkData @0x110 (80 B)
    attributesFile   HFSPlusForkData @0x160 (80 B)

HFSPlusForkData (80 B): logicalSize u64 @0, clumpSize u32 @8,
totalBlocks u32 @12, extents[8] @16 (startBlock u32, blockCount u32).

Catalog B-tree: node 0 is the header node. BTNodeDescriptor is 14 bytes
(fLink u32, bLink u32, kind u8, height u8, numRecords u16, reserved u16). The header record
starts at offset 14: treeDepth u16, rootNode u32, leafRecords u32,
firstLeafNode u32, lastLeafNode u32, nodeSize u16, maxKeyLength u16,
totalNodes u32, freeNodes u32, reserved1 u16, clumpSize u32, bTreeType u8,
keyCompareType u8, attributes u32.

Catalog keys: keyLength u16, parentID u32, nodeName.length u16,
nodeName.unicode[length] UTF-16BE. keyLength counts the bytes *after* the
keyLength field (6 + 2*length). Thread records are skipped by this reader; file
and folder records carry the IDs and forks we need.

Catalog file record (248 B, `struct HFSPlusCatalogFile`): recordType u16 @0,
flags u16 @2, reserved1 u32 @4, fileID u32 @8, createDate @12,
contentModDate @16, attributeModDate @20, accessDate @24, backupDate @28,
BSDInfo[16] @32, userInfo[16] @48, finderInfo[16] @64, textEncoding @80,
reserved2 @84, dataFork HFSPlusForkData @88, resourceFork @168.

Catalog folder record (88 B): recordType u16 @0, flags u16 @2, valence u32 @4,
folderID u32 @8.

Overflow extents B-tree (the volume header `extentsFile`): keys are
`HFSPlusExtentKey` {keyLength u16, forkType u8 (0 data, 0xFF rsrc), pad u8,
fileID u32, startBlock u32}; records are 8 HFSPlusExtentDescriptor (64 B).
"""

import struct
import zlib

VOLUME_HEADER_OFFSET = 1024

FORK_SIZE = 80
NUM_INLINE_EXTENTS = 8

# decmpfs (bsd/sys/decmpfs.h in xnu-2422.115.4): the xattr is little-endian.
DECMPFS_MAGIC = 0x636D7066  # 'cmpf'
DECMPFS_XATTR = "com.apple.decmpfs"
DECMPFS_HEADER_SIZE = 16
DECMPFS_BLOCK_SIZE = 65536
CMP_TYPE_INLINE = 1     # data in the xattr, uncompressed
CMP_TYPE_ZLIB_INLINE = 3  # zlib data in the xattr (or 0xFF + raw data)
CMP_TYPE_ZLIB_BLOCKS = 4  # 64 KiB zlib blocks in the resource fork
# Attribute B-tree record types (hfs_format.h)
ATTR_RECORD_INLINE = 0x10
ATTR_RECORD_FORK = 0x20
ATTR_RECORD_EXTENTS = 0x30
ATTR_DATA_HEADER_SIZE = 16  # recordType u32 + reserved[2] u32 + attrSize u32
ROOT_PARENT_ID = 2

RECORD_FOLDER = 1
RECORD_FILE = 2
RECORD_FILE_THREAD = 3
RECORD_FOLDER_THREAD = 4

NODE_KIND_HEADER = 1
NODE_KIND_LEAF = 0xFF  # kBTLeafNode


class HFSError(Exception):
    """Raised for malformed or unsupported HFS+ structures."""


def _u16(buf, off):
    return struct.unpack_from(">H", buf, off)[0]


def _u32(buf, off):
    return struct.unpack_from(">I", buf, off)[0]


def _u64(buf, off):
    return struct.unpack_from(">Q", buf, off)[0]


class Fork:
    """HFSPlusForkData (80 bytes) parsed into extents."""

    __slots__ = ("logical_size", "clump_size", "total_blocks", "extents")

    def __init__(self, raw, off=0):
        if len(raw) - off < FORK_SIZE:
            raise HFSError("fork data truncated (%d bytes at %d)" % (len(raw), off))
        self.logical_size = _u64(raw, off + 0)
        self.clump_size = _u32(raw, off + 8)
        self.total_blocks = _u32(raw, off + 12)
        self.extents = []
        for i in range(NUM_INLINE_EXTENTS):
            base = off + 16 + 8 * i
            start = _u32(raw, base)
            count = _u32(raw, base + 4)
            if count:
                self.extents.append((start, count))

    def __repr__(self):
        return "Fork(size=%d, blocks=%d, inline_extents=%d)" % (
            self.logical_size, self.total_blocks, len(self.extents))


class _BTree:
    """Minimal B-tree reader: leaf traversal and record slicing.

    The catalog is small (tens of thousands of records), so the reader indexes
    every leaf record once instead of implementing full B-tree search. This is
    deliberate: correctness and auditability over speed; the target volumes fit
    in memory comfortably. Each record is stored as raw bytes (key + payload)
    so callers slice from the same buffer they validated.
    """

    def __init__(self, volume, fork, name):
        self.volume = volume
        self.name = name
        self.fork = fork
        self.node_size = 0
        self.first_leaf = 0
        self.last_leaf = 0
        self.root_node = 0
        self.total_nodes = 0
        self.leaf_records = 0
        self.key_compare_type = 0
        self.records = []
        self.records_note = None
        self._parse_header()

    def _read_node(self, index):
        if not self.node_size:
            # The header node itself holds the node size; read it with a
            # generous provisional size (HFS+ header nodes are <= 4096 bytes).
            if index != 0:
                raise HFSError("%s B-tree node size unknown" % self.name)
            return self.volume.read_fork(self.fork, min(1024, self.fork.logical_size), 0)
        if index >= self.total_nodes:
            raise HFSError("%s node index %d out of range" % (self.name, index))
        return self.volume.read_fork(self.fork, self.node_size, index * self.node_size)

    def _parse_header(self):
        node = self._read_node(0)
        if len(node) < 64:
            raise HFSError("%s B-tree header node too small" % self.name)
        kind = node[8]
        if kind != NODE_KIND_HEADER:
            raise HFSError("%s node 0 is not a B-tree header (kind=%d)" % (self.name, kind))
        self.tree_depth = _u16(node, 14)
        self.root_node = _u32(node, 16)
        self.leaf_records = _u32(node, 20)
        self.first_leaf = _u32(node, 24)
        self.last_leaf = _u32(node, 28)
        self.node_size = _u16(node, 32)
        self.max_key_length = _u16(node, 34)
        self.total_nodes = _u32(node, 36)
        self.free_nodes = _u32(node, 40)
        self.clump_size = _u32(node, 46)
        self.key_compare_type = node[51]
        if self.node_size < 128 or self.node_size > 65536:
            raise HFSError("%s implausible node size %d" % (self.name, self.node_size))
        if self.fork.logical_size and self.node_size > self.fork.logical_size:
            raise HFSError("%s node size %d larger than the fork" % (self.name, self.node_size))

    def _record_slices(self, node):
        """Return [(start, end)] byte ranges for each record in a node.

        Record offsets are u16 values stored from the end of the node
        backwards; the last one is the offset of free space.
        """
        # BTNodeDescriptor is 14 bytes: fLink u32, bLink u32, kind u8,
        # height u8, numRecords u16, reserved u16 (hfs_format.h).
        num_records = _u16(node, 10)
        node_size = self.node_size
        if num_records > node_size // 2:
            raise HFSError("%s node claims %d records" % (self.name, num_records))
        slices = []
        for i in range(num_records):
            off_pos = node_size - 2 * (i + 1)
            start = _u16(node, off_pos)
            end_pos = node_size - 2 * (i + 2)
            end = _u16(node, end_pos) if end_pos >= 14 else node_size
            if start < 14 or start > node_size or end < start or end > node_size:
                raise HFSError("B-tree record %d has invalid bounds [%d,%d)" % (i, start, end))
            slices.append((start, end))
        return slices

    def _load_leaves(self):
        if self.first_leaf == 0 and self.leaf_records == 0:
            # An empty B-tree (no overflow extents on this volume) is valid.
            self.records_note = "empty B-tree"
            return
        node = self.first_leaf
        seen = set()
        while node != 0 and node not in seen:
            seen.add(node)
            data = self._read_node(node)
            kind = data[8]
            if kind != NODE_KIND_LEAF:
                raise HFSError("%s node %d: expected leaf, got kind=%d" % (self.name, node, kind))
            for start, end in self._record_slices(data):
                if end - start < 2:
                    raise HFSError("%s: empty record at node %d" % (self.name, node))
                self.records.append(data[start:end])
            node = _u32(data, 0)  # fLink
        if not self.records:
            raise HFSError("%s B-tree has no leaf records" % self.name)
        if len(self.records) != self.leaf_records:
            # Not fatal: leafRecords can lag after an unclean unmount.
            self.records_note = "leaf records read %d, header says %d" % (
                len(self.records), self.leaf_records)

    def index(self):
        if not self.records:
            self._load_leaves()
        return self.records

    @staticmethod
    def split_record(record):
        """Split a raw record into (key_bytes, payload_bytes)."""
        if len(record) < 2:
            raise HFSError("record too short for a key length")
        key_len = _u16(record, 0)
        if 2 + key_len > len(record):
            raise HFSError("record key length %d overruns record of %d bytes"
                           % (key_len, len(record)))
        return record[2:2 + key_len], record[2 + key_len:]


class _Catalog(_BTree):
    def __init__(self, volume, fork):
        super().__init__(volume, fork, "catalog")
        self.by_parent = {}
        self.by_id = {}
        self._index_records()

    @staticmethod
    def parse_key(key_bytes):
        if len(key_bytes) < 6:
            raise HFSError("catalog key too short (%d bytes)" % len(key_bytes))
        parent = _u32(key_bytes, 0)
        name_len = _u16(key_bytes, 4)
        if 6 + 2 * name_len > len(key_bytes):
            raise HFSError("catalog key declares %d UTF-16 units beyond the record" % name_len)
        raw = key_bytes[6:6 + 2 * name_len]
        try:
            name = raw.decode("utf-16-be")
        except UnicodeDecodeError as e:
            raise HFSError("undecodable catalog name at parent %d: %s" % (parent, e))
        return parent, name

    def _index_records(self):
        skipped = 0
        for record in self.index():
            try:
                key_bytes, rec = self.split_record(record)
                parent, name = self.parse_key(key_bytes)
            except HFSError:
                skipped += 1
                continue  # thread records / malformed keys never abort the walk
            if len(rec) < 4:
                skipped += 1
                continue
            rtype = _u16(rec, 0)
            if rtype == RECORD_FOLDER:
                if len(rec) < 12:
                    skipped += 1
                    continue
                entry = {"type": "folder", "id": _u32(rec, 8), "name": name,
                         "valence": _u32(rec, 4)}
            elif rtype == RECORD_FILE:
                if len(rec) < 248:
                    skipped += 1
                    continue
                entry = {"type": "file", "id": _u32(rec, 8), "name": name,
                         "data": Fork(rec, 88), "rsrc": Fork(rec, 168)}
            else:
                continue  # thread records (3/4) carry no new information here
            self.by_parent.setdefault(parent, {})[name] = entry
            self.by_id[entry["id"]] = (parent, name, entry)
        self.skipped_records = skipped

    def entry_by_id(self, catalog_id):
        return self.by_id.get(catalog_id, (None, None, None))[2]


class HFSVolume:
    """Read-only view of one HFS+/HFSX volume image."""

    def __init__(self, path):
        self.path = str(path)
        self._f = open(self.path, "rb")
        try:
            self._f.seek(VOLUME_HEADER_OFFSET)
            header = self._f.read(512)
            if len(header) < 512:
                raise HFSError("image too small for an HFS+ volume header")
            sig = header[0:2]
            if sig not in (b"H+", b"HX"):
                raise HFSError("not an HFS+/HFSX volume (signature %r)" % sig)
            self.signature = sig.decode("ascii")
            self.version = _u16(header, 2)
            self.block_size = _u32(header, 40)
            if self.block_size not in (512, 1024, 2048, 4096, 8192, 16384, 32768, 65536):
                raise HFSError("implausible block size %d" % self.block_size)
            self.total_blocks = _u32(header, 44)
            self.free_blocks = _u32(header, 48)
            self.file_count = _u32(header, 32)
            self.folder_count = _u32(header, 36)
            self.catalog_fork = Fork(header, 272)
            self.extents_fork = Fork(header, 192)
            self.attributes_fork = Fork(header, 352)
        except Exception:
            self._f.close()
            raise
        self._overflow = {}
        self._catalog = None
        self._attrs = None
        self._load_overflow()

    # -- low level -----------------------------------------------------
    def close(self):
        self._f.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def read_block(self, block, count=1):
        self._f.seek(block * self.block_size)
        data = self._f.read(count * self.block_size)
        if len(data) != count * self.block_size:
            raise HFSError("short read at block %d" % block)
        return data

    def read_fork(self, fork, size, offset=0):
        if offset < 0 or size < 0 or offset + size > fork.logical_size:
            raise HFSError("fork read out of range (offset=%d size=%d logical=%d)"
                           % (offset, size, fork.logical_size))
        return self._read_runs(fork.extents, size, offset)

    def _read_runs(self, runs, size, offset):
        out = bytearray()
        block = self.block_size
        remaining = offset
        for start, count in runs:
            run_bytes = count * block
            if remaining >= run_bytes:
                remaining -= run_bytes
                continue
            self._f.seek(start * block + remaining)
            take = min(size - len(out), run_bytes - remaining)
            out += self._f.read(take)
            remaining = 0
            if len(out) >= size:
                break
        if len(out) != size:
            raise HFSError("fork run list shorter than expected (%d of %d bytes)"
                           % (len(out), size))
        return bytes(out)

    def fork_runs(self, file_id, fork):
        """All allocation runs of a fork, following overflow extents."""
        runs = list(fork.extents)
        if file_id is None:
            return runs
        covered = sum(c for _, c in runs)
        while True:
            more = self._overflow.get((file_id, 0, covered))
            if not more:
                break
            runs.extend(more)
            covered += sum(c for _, c in more)
        return runs

    def _load_overflow(self):
        if not self.extents_fork.logical_size:
            return
        tree = _BTree(self, self.extents_fork, "extents-overflow")
        for record in tree.index():
            key_len = _u16(record, 0)
            if key_len < 10:
                continue
            fork_type = record[2]
            file_id = _u32(record, 4)
            start_block = _u32(record, 8)
            rec_off = 2 + key_len
            if rec_off + 64 > len(record):
                raise HFSError("overflow record too short (%d bytes)" % len(record))
            payload = record[rec_off:rec_off + 64]
            extents = []
            for i in range(8):
                s = _u32(payload, 8 * i)
                c = _u32(payload, 8 * i + 4)
                if c:
                    extents.append((s, c))
            self._overflow[(file_id, fork_type, start_block)] = extents

    # -- catalog --------------------------------------------------------
    @property
    def catalog(self):
        if self._catalog is None:
            self._catalog = _Catalog(self, self.catalog_fork)
        return self._catalog

    def resolve(self, path):
        """Return (entry, parent_id) for an absolute path, or None."""
        parts = [p for p in path.split("/") if p]
        if not parts:
            root = next((e for e in self.catalog.by_parent.get(ROOT_PARENT_ID, {}).values()
                         if e["id"] == ROOT_PARENT_ID), None)
            return root, ROOT_PARENT_ID
        parent = ROOT_PARENT_ID
        entry = None
        for part in parts:
            grandparent = parent
            children = self.catalog.by_parent.get(parent, {})
            entry = children.get(part)
            if entry is None:
                low = part.lower()
                matches = [e for n, e in children.items() if n.lower() == low]
                if not matches:
                    return None
                entry = matches[0]
            parent = entry["id"]
        if entry is None:
            return entry, parent
        return entry, grandparent

    def listdir(self, path):
        found = self.resolve(path)
        if not found:
            raise HFSError("no such directory: %s" % path)
        entry, _ = found
        if entry["type"] != "folder":
            raise HFSError("not a directory: %s" % path)
        return dict(self.catalog.by_parent.get(entry["id"], {}))

    def read_file(self, path, fork="data"):
        """File content with decmpfs decompression applied to the data fork."""
        found = self.resolve(path)
        if not found:
            raise HFSError("no such file: %s" % path)
        entry, _ = found
        if entry["type"] != "file":
            raise HFSError("not a regular file: %s" % path)
        return self.read_file_entry(entry, fork)

    def read_file_entry(self, entry, fork="data"):
        raw = self.read_entry(entry, fork)
        if fork != "data" or entry["data"].logical_size:
            return raw
        xattr = self.attributes(entry["id"]).get(DECMPFS_XATTR)
        if not xattr:
            return raw
        return self._decmpfs(entry, xattr)

    def read_entry(self, entry, fork="data"):
        """Raw bytes of a fork exactly as stored (no decmpfs expansion)."""
        f = entry["data"] if fork == "data" else entry["rsrc"]
        runs = self.fork_runs(entry["id"], f)
        return self._read_runs(runs, f.logical_size, 0)

    # -- extended attributes / decmpfs ---------------------------------
    def _load_attributes(self):
        self._attrs = {}
        if not self.attributes_fork.logical_size:
            return
        tree = _BTree(self, self.attributes_fork, "attributes")
        for record in tree.index():
            key_len = _u16(record, 0)
            if len(record) < 14 or key_len < 12:
                continue
            file_id = _u32(record, 4)
            name_len = _u16(record, 12)
            if 14 + 2 * name_len > 2 + key_len:
                continue
            try:
                name = record[14:14 + 2 * name_len].decode("utf-16-be")
            except UnicodeDecodeError:
                continue
            payload = record[2 + key_len:]
            if len(payload) < ATTR_DATA_HEADER_SIZE:
                continue
            rec_type = _u32(payload, 0)
            if rec_type != ATTR_RECORD_INLINE:
                # 0x20/0x30 records need attribute-fork reassembly; the iOS
                # 7.1.2 volume uses inline records only, so fail loudly
                # instead of returning truncated data.
                raise HFSError("unsupported attribute record type 0x%x for %s"
                               % (rec_type, name))
            size = _u32(payload, 12)
            data = payload[ATTR_DATA_HEADER_SIZE:ATTR_DATA_HEADER_SIZE + size]
            if len(data) != size:
                raise HFSError("attribute %s truncated (%d of %d bytes)"
                               % (name, len(data), size))
            self._attrs.setdefault(file_id, {})[name] = data

    def attributes(self, file_id):
        """All extended attributes of one file (name -> raw bytes)."""
        if self._attrs is None:
            self._load_attributes()
        return dict(self._attrs.get(file_id, {}))

    def decmpfs_info(self, entry):
        """Return the decmpfs header of a file, or None when uncompressed."""
        raw = self.attributes(entry["id"]).get(DECMPFS_XATTR)
        if not raw or len(raw) < DECMPFS_HEADER_SIZE:
            return None
        magic, ctype, usize = struct.unpack_from("<IIQ", raw, 0)
        if magic != DECMPFS_MAGIC:
            raise HFSError("bad decmpfs magic 0x%x for %s" % (magic, entry["name"]))
        return {"compression_type": ctype, "uncompressed_size": usize,
                "header_bytes": len(raw)}

    def _decmpfs(self, entry, raw):
        magic, ctype, usize = struct.unpack_from("<IIQ", raw, 0)
        if magic != DECMPFS_MAGIC:
            raise HFSError("bad decmpfs magic 0x%x" % magic)
        body = raw[DECMPFS_HEADER_SIZE:]
        if ctype == CMP_TYPE_ZLIB_INLINE:
            data = self._decmpfs_stream(body, usize)
        elif ctype == CMP_TYPE_ZLIB_BLOCKS:
            data = self._decmpfs_blocks(entry, usize)
        elif ctype == CMP_TYPE_INLINE:
            data = body
        else:
            raise HFSError("unsupported decmpfs compression type %d for %s"
                           % (ctype, entry["name"]))
        if len(data) != usize:
            raise HFSError("decmpfs size mismatch for %s: got %d, header says %d"
                           % (entry["name"], len(data), usize))
        return data

    @staticmethod
    def _decmpfs_stream(body, expected):
        """One zlib stream, or 0xFF + raw bytes (decmpfs 'uncompressed' case)."""
        if body[:1] == b"\xff":
            data = body[1:]
            if len(data) != expected:
                raise HFSError("decmpfs raw inline size mismatch (%d of %d)"
                               % (len(data), expected))
            return data
        return zlib.decompress(body)

    def _decmpfs_blocks(self, entry, expected):
        """Type 4: 64 KiB zlib blocks indexed by a table in the resource fork.

        Resource-fork layout (measured on the real volume, see docs):
            u32 BE @0    = 0x100 (offset of the block table)
            u32 BE @4    = resource fork size - 50 (end of compressed data)
            u32 BE @8    = resource fork size - 306
            u32 BE @12   = 50 (trailer size)
            u32 LE @260  = block count
            count * (u32 LE offset from byte 260, u32 LE stored size)
            'cmpf' trailer at the end
        A stored size of expected+1 with a leading 0xFF byte means the block
        was incompressible and is stored raw.
        """
        rsrc = self.read_entry(entry, "rsrc")
        if len(rsrc) < 264:
            raise HFSError("decmpfs resource fork too small for %s (%d bytes)"
                           % (entry["name"], len(rsrc)))
        table_offset = _u32(rsrc, 0)
        if table_offset != 256:
            raise HFSError("unexpected decmpfs table offset %d for %s"
                           % (table_offset, entry["name"]))
        count = struct.unpack_from("<I", rsrc, 260)[0]
        if count == 0 or count > 65536:
            raise HFSError("implausible decmpfs block count %d for %s"
                           % (count, entry["name"]))
        base = 260
        out = bytearray()
        for i in range(count):
            offset, stored = struct.unpack_from("<II", rsrc, 264 + 8 * i)
            begin = base + offset
            if begin + stored > len(rsrc):
                raise HFSError("decmpfs block %d of %s out of range" % (i, entry["name"]))
            chunk = rsrc[begin:begin + stored]
            want = min(DECMPFS_BLOCK_SIZE, expected - len(out))
            if want <= 0:
                raise HFSError("decmpfs has more blocks than data for %s" % entry["name"])
            try:
                data = zlib.decompress(chunk)
            except zlib.error:
                if stored == want + 1 and chunk[:1] == b"\xff":
                    data = chunk[1:]
                else:
                    raise HFSError("decmpfs block %d of %s is neither zlib nor raw"
                                   % (i, entry["name"]))
            if len(data) != want:
                raise HFSError("decmpfs block %d of %s expands to %d bytes, expected %d"
                               % (i, entry["name"], len(data), want))
            out += data
        if len(out) != expected:
            raise HFSError("decmpfs expansion of %s produced %d bytes, expected %d"
                           % (entry["name"], len(out), expected))
        return bytes(out)

    def walk(self, top="/"):
        """Yield (path, entry) for every file under `top` (depth-first)."""
        found = self.resolve(top)
        if not found:
            raise HFSError("no such directory: %s" % top)
        folder = found[0] or {"id": ROOT_PARENT_ID}
        stack = [(top.rstrip("/"), folder)]
        while stack:
            prefix, folder = stack.pop()
            for name, child in sorted(self.catalog.by_parent.get(folder["id"], {}).items()):
                path = prefix + "/" + name
                if child["type"] == "folder":
                    stack.append((path, child))
                else:
                    yield path, child


def open_volume(path):
    return HFSVolume(path)
