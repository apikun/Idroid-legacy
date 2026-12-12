"""dyld shared cache reader for the iOS 7.1.2 (dyld-210 era) format.

Why this exists: iOS 7.1.2 keeps almost every system library — including
`libsystem_kernel.dylib`, whose `svc` sites define the Darwin syscall numbers —
*inside* the shared cache, not as a file on the rootfs. Milestone 2 therefore
needs a way to read images out of the cache before any syscall table can be
pinned. Everything here is measured against the real 11D257 cache.

Header (104 bytes, little-endian; verified against the real cache):
    magic[16]          "dyld_v1   arm64\\0"
    mappingOffset u32  @16  (= 104 on the real cache)
    mappingCount  u32  @20  (= 3)
    imagesOffset u32  @24  (= 200)
    imagesCount  u32  @28  (= 702)
    dyldBaseAddress u64 @32 (= 0x120000000, the same base as /usr/lib/dyld)
    codeSignatureOffset u64 @40, codeSignatureSize u64 @48
    slideInfoOffset/Size u64 @56/@64
    localSymbolsOffset/Size u64 @72/@80
    uuid[16] @88

`dyld_cache_mapping_info` (32 B): address u64, size u64, fileOffset u64,
maxProt u32, initProt u32.
`dyld_cache_image_info` (32 B, verified on the real cache): address u64,
mtime u64, inode u64, pathFileOffset u32 (a file offset into the cache's own
string pool), pad u32. The public struct is 28 bytes; iOS 7.1.2 pads every
entry to 32 bytes, and using 28 would silently corrupt the table.
"""

import struct

CACHE_MAGIC = b"dyld_v1   arm64\x00"

HEADER_SIZE = 104
MAPPING_INFO_SIZE = 32
IMAGE_INFO_SIZE = 32


class SharedCacheError(Exception):
    """Raised for a malformed or unexpected shared cache."""


def _u32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def _u64(buf, off):
    return struct.unpack_from("<Q", buf, off)[0]


class SharedCache:
    """Read-only view of one `dyld_shared_cache_arm64` file."""

    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        if len(d) < HEADER_SIZE:
            raise SharedCacheError("file too small for a shared cache header")
        if d[:16] != CACHE_MAGIC:
            raise SharedCacheError("not an iOS 7 dyld shared cache (magic %r)" % d[:16])
        self.mapping_offset = _u32(d, 16)
        self.mapping_count = _u32(d, 20)
        self.images_offset = _u32(d, 24)
        self.images_count = _u32(d, 28)
        self.dyld_base = _u64(d, 32)
        self.code_signature_offset = _u64(d, 40)
        self.code_signature_size = _u64(d, 48)
        self.local_symbols_offset = _u64(d, 72)
        self.local_symbols_size = _u64(d, 80)
        self.uuid = d[88:104]
        if self.mapping_offset != HEADER_SIZE:
            raise SharedCacheError("unexpected mapping offset %d" % self.mapping_offset)
        if self.mapping_count == 0 or self.mapping_count > 16:
            raise SharedCacheError("implausible mapping count %d" % self.mapping_count)
        if self.images_offset < HEADER_SIZE or self.images_offset >= len(d):
            raise SharedCacheError("images table out of range")
        self.mappings = []
        for i in range(self.mapping_count):
            base = self.mapping_offset + i * MAPPING_INFO_SIZE
            if base + MAPPING_INFO_SIZE > len(d):
                raise SharedCacheError("mapping %d out of range" % i)
            addr, size, fileoff, maxprot, initprot = struct.unpack_from("<QQQII", d, base)
            if fileoff + size > len(d):
                raise SharedCacheError("mapping %d points outside the cache" % i)
            self.mappings.append({"address": addr, "size": size, "file_offset": fileoff,
                                  "maxprot": maxprot, "initprot": initprot})
        self.images = []
        for i in range(self.images_count):
            base = self.images_offset + i * IMAGE_INFO_SIZE
            if base + IMAGE_INFO_SIZE > len(d):
                raise SharedCacheError("image %d out of range" % i)
            addr, mtime, inode, path_off, _pad = struct.unpack_from("<QQQII", d, base)
            if path_off >= len(d):
                raise SharedCacheError("image %d path offset out of range" % i)
            end = d.find(b"\x00", path_off)
            if end < 0:
                raise SharedCacheError("image %d path unterminated" % i)
            self.images.append({"address": addr, "mtime": mtime, "inode": inode,
                                "path": d[path_off:end].decode("utf-8", "replace")})
        self._by_path = {img["path"]: img for img in self.images}

    # -- address translation -------------------------------------------
    def addr_to_offset(self, addr):
        for m in self.mappings:
            if m["address"] <= addr < m["address"] + m["size"]:
                return m["file_offset"] + (addr - m["address"])
        raise SharedCacheError("address 0x%x is outside the shared cache mappings" % addr)

    def read_at_address(self, addr, size):
        off = self.addr_to_offset(addr)
        if off + size > len(self.data):
            raise SharedCacheError("read at 0x%x+%d runs past the cache" % (addr, size))
        return self.data[off:off + size]

    # -- image extraction ------------------------------------------------
    def find_image(self, path):
        img = self._by_path.get(path)
        if img is None:
            raise SharedCacheError("no image named %s in the cache" % path)
        return img

    def image_size(self, image):
        """Size of an image = distance to the next image, capped by mappings."""
        end = None
        for other in self.images:
            if other["address"] > image["address"]:
                if end is None or other["address"] < end:
                    end = other["address"]
        if end is None:
            for m in self.mappings:
                mend = m["address"] + m["size"]
                if m["address"] <= image["address"] < mend:
                    end = mend
                    break
        if end is None or end <= image["address"]:
            raise SharedCacheError("cannot size image %s" % image["path"])
        return end - image["address"]

    def read_image(self, path):
        img = self.find_image(path)
        return self.read_at_address(img["address"], self.image_size(img))

    def list_images(self):
        return sorted(self._by_path)
