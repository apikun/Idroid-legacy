"""HFS+ volume header verification.

Field offsets are taken from `struct HFSPlusVolumeHeader` in
apple-oss-distributions/xnu tag xnu-2422.115.4, file bsd/hfs/hfs_format.h
(lines 661-695; packed struct):
    signature u16 @0x000   ('H+' 0x482B, HFSX 'HX' 0x4858)
    version   u16 @0x002
    fileCount u32 @0x020, folderCount u32 @0x024
    blockSize u32 @0x028, totalBlocks u32 @0x02C, freeBlocks u32 @0x030
The volume header lives at 1024 bytes into the volume.
"""

import struct

HFS_SIG = b"H+"
HFSX_SIG = b"HX"
VOLUME_HEADER_OFFSET = 1024


def read_volume_header(image_path_or_bytes):
    if isinstance(image_path_or_bytes, (bytes, bytearray)):
        data = bytes(image_path_or_bytes)
    else:
        with open(image_path_or_bytes, "rb") as f:
            f.seek(VOLUME_HEADER_OFFSET)
            data = f.read(512)
    if len(data) < 52:
        return {"ok": False, "error": "image smaller than volume header offset+fields"}
    sig = data[0:2]
    if sig not in (HFS_SIG, HFSX_SIG):
        return {
            "ok": False,
            "error": "no HFS+/HFSX signature at offset %d (found %r)"
                     % (VOLUME_HEADER_OFFSET, sig),
            "signature_raw": sig.hex(),
        }
    return {
        "ok": True,
        "signature": sig.decode("ascii"),
        "version": struct.unpack_from(">H", data, 2)[0],
        "attributes": struct.unpack_from(">I", data, 4)[0],
        "file_count": struct.unpack_from(">I", data, 32)[0],
        "folder_count": struct.unpack_from(">I", data, 36)[0],
        "block_size": struct.unpack_from(">I", data, 40)[0],
        "total_blocks": struct.unpack_from(">I", data, 44)[0],
        "free_blocks": struct.unpack_from(">I", data, 48)[0],
        "journaled": struct.unpack_from(">I", data, 12)[0] != 0,
    }
