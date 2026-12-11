"""UDIF (DMG) parsing and HFS+ partition extraction.

Layout provenance (inspected, not assumed):

* The 512-byte 'koly' trailer field offsets used here are exactly the ones the
  qemu DMG block driver relies on in production: block/dmg.c at
  klugklugtg/qemu-ios commit 1955aea69301 (fork lineage: samhenrigold/qemu-ios
  <- blake-lucas/qemu-ios <- klugklugtg/qemu-ios), functions
  dmg_find_koly_offset / dmg_open: dataForkOffset @0x18, rsrcForkOffset @0x28,
  rsrcForkLength @0x30, xmlOffset @0xD8, xmlLength @0xE0, sectorCount @0x1EC.
* The resource fork walk (u32 data offset at +0, u32 length at +8, then
  (u32 size, blob) records, each blob starting with the 'mish' magic 0x6d697368)
  mirrors dmg_read_resource_fork / dmg_read_mish_block in the same file.
* mish table: sectorNumber @0x08 (u64), dataOffset @0x18 (u64); 40-byte chunk
  entries start at +204: type u32 @+0, sectorNumber u64 @+8 (relative to the
  table's sector number), sectorCount u64 @+0x10, compressedOffset u64 @+0x18
  (relative to data fork offset + table data offset), compressedLength u64 @+0x20.
* Block types follow the same driver's enum plus the libdmg-hfsplus convention:
  0x00000000 zero fill; 0xFFFFFFFF raw (libdmg BLOCK_RAW) — note that qemu names
  0xFFFFFFFF "last entry" and treats 0x00000001 as raw; real-world images have
  used both conventions, so this tool treats 0x00000001 as raw only when its
  compressed length matches sectorCount*512 exactly, and reports what it saw.
  0x80000005 zlib, 0x80000006 bzip2, 0x80000007 lzfse (unsupported here),
  0x80000008 lzma (unsupported), 0x80000004 ADC (unsupported).
"""

import bz2
import os
import struct
import zlib

from .errors import DmgFormatError, UnsupportedCompressionError

KOLY_MAGIC = b"koly"
MISH_MAGIC = 0x6D697368  # 'mish' as a BIG-endian u32 (UDIF fields are big-endian; qemu dmg.c reads them with ldl_be_p)

BLOCK_ZERO = 0x00000000
BLOCK_IGNORE = 0x00000001
BLOCK_IGNORE2 = 0x00000002  # "ignore" region: unbacked, zero-filled (qemu UDIG / dmg2img)
BLOCK_RAW = 0xFFFFFFFF
BLOCK_COMMENT = 0x7FFFFFFE
BLOCK_ADC = 0x80000004
BLOCK_ZLIB = 0x80000005
BLOCK_BZIP2 = 0x80000006
BLOCK_LZFSE = 0x80000007
BLOCK_LZMA = 0x80000008
BLOCK_TERMINATOR = 0xFFFFFFFF

CHUNK_ENTRY_SIZE = 40
MISH_HEADER_SIZE = 204

SECTOR = 512


def parse_koly(path):
    """Read and validate the UDIF trailer at the end of `path`."""
    size = os.path.getsize(path)
    if size < 512:
        raise DmgFormatError("file smaller than a UDIF trailer (%d bytes)" % size)
    with open(path, "rb") as f:
        f.seek(size - 512)
        tail = f.read(512)
    if tail[:4] != KOLY_MAGIC:
        raise DmgFormatError("no 'koly' UDIF trailer at end of file")
    return {
        "version": struct.unpack_from(">I", tail, 4)[0],
        "header_size": struct.unpack_from(">I", tail, 8)[0],
        "flags": struct.unpack_from(">I", tail, 0x0C)[0],
        "data_fork_offset": struct.unpack_from(">Q", tail, 0x18)[0],
        "data_fork_length": struct.unpack_from(">Q", tail, 0x20)[0],
        "rsrc_fork_offset": struct.unpack_from(">Q", tail, 0x28)[0],
        "rsrc_fork_length": struct.unpack_from(">Q", tail, 0x30)[0],
        "xml_offset": struct.unpack_from(">Q", tail, 0xD8)[0],
        "xml_length": struct.unpack_from(">Q", tail, 0xE0)[0],
        "sector_count": struct.unpack_from(">Q", tail, 0x1EC)[0],
        "file_size": size,
    }


def _read_at(f, offset, length):
    f.seek(offset)
    return f.read(length)


def parse_xml_plist(f, xml_offset, xml_length):
    """Parse the UDIF XML-plist variant (qemu dmg_read_plist_xml equivalent).

    Modern Apple DMGs keep the blkx tables inside the koly-pointed XML plist
    (resource-fork -> blkx array, each entry carrying the base64 'mish' blob in
    Data). Verified against the real decrypted iPhone6,1 11D257 root filesystem.
    """
    if xml_offset == 0 or xml_length == 0:
        return []
    blob = _read_at(f, xml_offset, min(xml_length, 16 << 20))
    if len(blob) < xml_length:
        raise DmgFormatError("UDIF XML plist truncated")
    import base64
    import plistlib
    plist = plistlib.loads(blob)
    entries = (plist.get("resource-fork") or {}).get("blkx") or []
    tables = []
    for entry in entries:
        data = entry.get("Data")
        if not data:
            continue
        # plistlib decodes XML <data> to bytes already; handle str defensively.
        if isinstance(data, str):
            import base64
            data = base64.b64decode(data)
        blob = bytes(data)
        if len(blob) >= 4 and struct.unpack_from(">I", blob, 0)[0] == MISH_MAGIC:
            table = parse_mish(blob)
            table["name"] = str(entry.get("Name") or entry.get("CFName") or "")
            table["id"] = entry.get("ID")
            tables.append(table)
    return tables


def parse_resource_fork(f, rsrc_offset, rsrc_length):
    """Return the list of 'mish' blobs in the UDIF resource fork."""
    if rsrc_length == 0:
        return []
    head = _read_at(f, rsrc_offset, 12)
    if len(head) < 12:
        raise DmgFormatError("resource fork truncated")
    data_off, _tag, data_len = struct.unpack_from(">III", head, 0)
    if data_len == 0 or rsrc_offset + data_off + data_len > rsrc_offset + rsrc_length:
        raise DmgFormatError("resource fork data length out of bounds")
    pos = rsrc_offset + data_off
    end = pos + data_len
    blobs = []
    while pos < end:
        size_raw = _read_at(f, pos, 4)
        if len(size_raw) < 4:
            break
        (size,) = struct.unpack(">I", size_raw)
        pos += 4
        if size == 0 or pos + size > end:
            break
        blob = _read_at(f, pos, size)
        pos += size
        if len(blob) >= 4 and struct.unpack_from(">I", blob, 0)[0] == MISH_MAGIC:
            blobs.append(blob)
    if not blobs:
        raise DmgFormatError("no 'mish' blkx tables found in resource fork")
    return blobs


def parse_mish(blob):
    """Parse one mish blob into a table dict (chunk list)."""
    if len(blob) < MISH_HEADER_SIZE or struct.unpack_from(">I", blob, 0)[0] != MISH_MAGIC:
        raise DmgFormatError("invalid mish table")
    table = {
        "sector_number": struct.unpack_from(">Q", blob, 0x08)[0],
        "sector_count": struct.unpack_from(">Q", blob, 0x10)[0],
        "data_offset": struct.unpack_from(">Q", blob, 0x18)[0],
        "chunks": [],
    }
    count = (len(blob) - MISH_HEADER_SIZE) // CHUNK_ENTRY_SIZE
    for i in range(count):
        base = MISH_HEADER_SIZE + i * CHUNK_ENTRY_SIZE
        ctype = struct.unpack_from(">I", blob, base)[0]
        sector = struct.unpack_from(">Q", blob, base + 8)[0]
        sector_count = struct.unpack_from(">Q", blob, base + 0x10)[0]
        comp_off = struct.unpack_from(">Q", blob, base + 0x18)[0]
        comp_len = struct.unpack_from(">Q", blob, base + 0x20)[0]
        # 0xFFFFFFFF is RAW data in the libdmg/dmg2img convention used by the
        # iOS-era images this project targets, but a pure terminator/last-entry
        # in qemu's enum. Distinguish by content: a zero-length entry is a
        # terminator, anything carrying sectors is raw data.
        if ctype == BLOCK_TERMINATOR and sector_count == 0 and comp_len == 0:
            break
        table["chunks"].append({
            "type": ctype,
            "type_name": _type_name(ctype),
            "sector": sector,
            "sector_count": sector_count,
            "compressed_offset": comp_off,
            "compressed_length": comp_len,
        })
    return table


def _type_name(t):
    return {
        BLOCK_ZERO: "ZERO",
        BLOCK_IGNORE: "IGNORE?",
        BLOCK_IGNORE2: "IGNORE",
        BLOCK_RAW: "RAW",
        BLOCK_COMMENT: "COMMENT",
        BLOCK_ADC: "ADC",
        BLOCK_ZLIB: "ZLIB",
        BLOCK_BZIP2: "BZIP2",
        BLOCK_LZFSE: "LZFSE",
        BLOCK_LZMA: "LZMA",
    }.get(t, "0x%08X" % t)


def extract_partition(src_path, out_path, mish_table, progress=True):
    """Write the partition image described by `mish_table` to `out_path`.

    Returns stats: chunk counts per type and output size. Raises
    UnsupportedCompressionError for block types we cannot decode instead of
    skipping them silently.
    """
    koly = parse_koly(src_path)
    base = koly["data_fork_offset"] + mish_table["data_offset"]
    if mish_table["chunks"]:
        last = mish_table["chunks"][-1]
        out_sectors = mish_table["sector_count"] or (last["sector"] + last["sector_count"])
    else:
        out_sectors = mish_table["sector_count"]
    if not out_sectors:
        raise DmgFormatError("mish table declares no sectors and carries no chunks")

    stats = {"chunks": 0, "types": {}, "out_bytes": 0, "unsupported": [],
             "table_name": mish_table.get("name", "")}
    with open(src_path, "rb") as fin, open(out_path, "wb") as fout:
        fout.truncate(out_sectors * SECTOR)
        for ch in mish_table["chunks"]:
            t = ch["type"]
            stats["types"][ch["type_name"]] = stats["types"].get(ch["type_name"], 0) + 1
            target = ch["sector"] * SECTOR
            nbytes = ch["sector_count"] * SECTOR
            if t == BLOCK_ZERO:
                # Zero fill can be gigabytes on real images: write incrementally.
                fout.seek(target)
                remaining = nbytes
                zero_mb = b"\x00" * (1 << 20)
                while remaining > 0:
                    n = min(remaining, len(zero_mb))
                    fout.write(zero_mb[:n])
                    remaining -= n
            elif t == BLOCK_RAW:
                _copy_raw(fin, fout, base + ch["compressed_offset"], target, nbytes)
            elif t == BLOCK_IGNORE:
                # Ambiguous historic convention (qemu UDRW): raw only when the
                # on-disk length matches sectorCount*512 exactly.
                if ch["compressed_length"] == nbytes:
                    _copy_raw(fin, fout, base + ch["compressed_offset"], target, nbytes)
                # else: unbacked region, stays zero
            elif t == BLOCK_IGNORE2:
                # "Ignore": no backing data; the region stays zero-filled.
                pass
            elif t == BLOCK_ZLIB:
                data = _read_at(fin, base + ch["compressed_offset"], ch["compressed_length"])
                out = zlib.decompress(data)
                if len(out) != nbytes:
                    raise DmgFormatError(
                        "zlib chunk at sector %d expanded to %d bytes, expected %d"
                        % (ch["sector"], len(out), nbytes)
                    )
                fout.seek(target)
                fout.write(out)
            elif t == BLOCK_BZIP2:
                data = _read_at(fin, base + ch["compressed_offset"], ch["compressed_length"])
                out = bz2.decompress(data)
                if len(out) != nbytes:
                    raise DmgFormatError("bzip2 chunk size mismatch at sector %d" % ch["sector"])
                fout.seek(target)
                fout.write(out)
            else:
                stats["unsupported"].append(ch["type_name"])
                raise UnsupportedCompressionError(
                    "blkx chunk type %s (0x%08X) at sector %d is not supported by "
                    "this build of fwprep; extraction aborted"
                    % (ch["type_name"], t, ch["sector"])
                )
            stats["chunks"] += 1
    stats["out_bytes"] = os.path.getsize(out_path)
    return stats


def _copy_raw(fin, fout, src_off, dst_off, nbytes):
    if nbytes == 0:
        return
    fin.seek(src_off)
    fout.seek(dst_off)
    remaining = nbytes
    while remaining > 0:
        chunk = fin.read(min(1 << 20, remaining))
        if not chunk:
            raise DmgFormatError("raw chunk truncated reading %d bytes at %d" % (nbytes, src_off))
        fout.write(chunk)
        remaining -= len(chunk)


def list_tables(src_path):
    """Parse koly + all blkx tables; returns (koly, [tables]).

    Tables come from the classic resource fork when present, otherwise from the
    XML plist variant (what modern Apple images use)."""
    koly = parse_koly(src_path)
    with open(src_path, "rb") as f:
        if koly["rsrc_fork_length"]:
            blobs = parse_resource_fork(f, koly["rsrc_fork_offset"], koly["rsrc_fork_length"])
            tables = [parse_mish(b) for b in blobs]
        else:
            tables = parse_xml_plist(f, koly["xml_offset"], koly["xml_length"])
    if not tables:
        raise DmgFormatError(
            "no blkx tables found (resource fork empty and no usable XML plist)")
    return koly, tables
