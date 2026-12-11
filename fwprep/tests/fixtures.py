"""Synthetic fixtures for fwprep tests.

No Apple firmware is committed or required: these builders construct a
byte-accurate synthetic IPSW and a synthetic AES-encrypted UDIF image whose
internal layout follows the same structures as the real thing (koly trailer,
mish blkx tables, BuildManifest identities). Tests verify the parsers against
data whose expected output is known exactly.
"""

import plistlib
import struct
import zlib

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from fwprep import dmg as dmg_mod

TEST_KEY_HEX = "00" * 32
TEST_KEY = bytes.fromhex(TEST_KEY_HEX)
TEST_IV_HEX = "11" * 16
TEST_IV = bytes.fromhex(TEST_IV_HEX)

SECTOR = 512

# --- synthetic partition ------------------------------------------------------

def build_partition(total_sectors=96):
    """A deterministic partition image: HFSX signature at 0x400, patterns."""
    buf = bytearray(total_sectors * SECTOR)
    buf[0x400:0x402] = b"HX"                      # HFSX volume signature
    struct.pack_into(">I", buf, 0x402 + 2, 5)     # version 5 (0x404)
    struct.pack_into(">I", buf, 0x400 + 40, 512)  # blockSize @0x428
    struct.pack_into(">I", buf, 0x400 + 44, total_sectors)  # totalBlocks
    struct.pack_into(">I", buf, 0x400 + 48, 42)   # freeBlocks
    # pattern everywhere except sectors 0-1 and 94-95, which layout "a" zero-fills
    for i in range(0x800, len(buf) - 2 * SECTOR, 512):
        chunk = struct.pack(">Q", i) * 64
        buf[i:i + len(chunk)] = chunk[:512]
    return bytes(buf)


# --- synthetic UDIF -----------------------------------------------------------

def build_udif(partition, with_koly=True, layout="a"):
    """Build a UDIF file whose single blkx reproduces `partition` exactly.

    layout "a": [ZERO 0..1][RAW 2..31][ZLIB 32..93][ZERO 94..95]
                (file head is a zero chunk, so no HFS+ sig at 0x400 of the file)
    layout "b": [RAW 0..63][ZLIB 64..95]
                (file head IS the partition head, HFS+ sig visible at 0x400)
    """
    assert len(partition) % SECTOR == 0
    if layout == "a":
        raw = partition[2 * SECTOR:32 * SECTOR]                    # 30 sectors
        zlib_payload = partition[32 * SECTOR:94 * SECTOR]          # 62 sectors
        blob = zlib.compress(zlib_payload, 9)

        data_fork = raw + blob

        chunks = []
        chunks.append((dmg_mod.BLOCK_ZERO, 0, 2, 0, 0))
        chunks.append((dmg_mod.BLOCK_RAW, 2, 30, 0, len(raw)))
        chunks.append((dmg_mod.BLOCK_ZLIB, 32, 62, len(raw), len(blob)))
        chunks.append((dmg_mod.BLOCK_ZERO, 94, 2, 0, 0))
    elif layout == "b":
        raw = partition[0:64 * SECTOR]                             # 64 sectors
        zlib_payload = partition[64 * SECTOR:96 * SECTOR]          # 32 sectors
        blob = zlib.compress(zlib_payload, 9)

        data_fork = raw + blob

        chunks = []
        chunks.append((dmg_mod.BLOCK_RAW, 0, 64, 0, len(raw)))
        chunks.append((dmg_mod.BLOCK_ZLIB, 64, 32, len(raw), len(blob)))
    else:
        raise ValueError(layout)

    pad = (-len(data_fork)) % 16
    data_fork += b"\x00" * pad

    mish = bytearray()
    mish += struct.pack(">I", dmg_mod.MISH_MAGIC)
    mish += struct.pack(">I", 4)                 # version
    mish += struct.pack(">Q", 0)                 # sectorNumber (0x08)
    mish += struct.pack(">Q", len(partition) // SECTOR)  # sectorCount (0x10)
    mish += struct.pack(">Q", 0)                 # dataOffset (0x18)
    mish += struct.pack(">I", 0)                 # buffersNeeded
    mish += struct.pack(">I", len(chunks))       # blockDescriptors
    mish += b"\x00" * 136                        # checksum area (unused)
    mish += struct.pack(">I", len(chunks))       # NumberOfBlockChunks @176
    mish += b"\x00" * 24                         # reserved -> chunk table starts at 204
    assert len(mish) == 204                      # qemu dmg.c: offset += 204
    for ctype, sector, count, off, ln in chunks:
        mish += struct.pack(">II", ctype, 0)     # EntryType, Comment
        mish += struct.pack(">Q", sector)
        mish += struct.pack(">Q", count)
        mish += struct.pack(">Q", off)
        mish += struct.pack(">Q", ln)
    mish += struct.pack(">II", dmg_mod.BLOCK_TERMINATOR, 0)
    mish += struct.pack(">QQQQ", 0, 0, 0, 0)     # zero-length terminator entry
    mish = bytes(mish)

    rsrc = struct.pack(">III", 16, 0, 0)         # data offset(16), tag, len placeholder
    rsrc += b"\x00" * 4                          # pad to the declared data offset
    rsrc += struct.pack(">I", len(mish))            # first record size (blob only)
    rsrc += mish
    rsrc = bytearray(rsrc)
    struct.pack_into(">I", rsrc, 8, len(mish) + 4)  # data length = size field + blob
    rsrc = bytes(rsrc)

    out = bytearray(data_fork + rsrc)
    # koly must sit at the very end of a 16-aligned file (real encrypted images
    # are AES block aligned); pad between the forks and the trailer.
    pad2 = (-(len(out) + 512)) % 16
    out += b"\x00" * pad2
    data_fork_len = len(data_fork)
    rsrc_off = len(data_fork)
    rsrc_len = len(rsrc)

    if with_koly:
        koly = bytearray(512)
        koly[0:4] = b"koly"
        struct.pack_into(">I", koly, 4, 4)        # version
        struct.pack_into(">I", koly, 8, 512)      # headerSize
        struct.pack_into(">Q", koly, 0x18, 0)     # dataForkOffset
        struct.pack_into(">Q", koly, 0x20, data_fork_len)
        struct.pack_into(">Q", koly, 0x28, rsrc_off)
        struct.pack_into(">Q", koly, 0x30, rsrc_len)
        struct.pack_into(">Q", koly, 0xD8, 0)     # xmlOffset
        struct.pack_into(">Q", koly, 0xE0, 0)     # xmlLength
        struct.pack_into(">Q", koly, 0x1EC, len(partition) // SECTOR)  # sectorCount
        out += bytes(koly)
    assert len(out) % 16 == 0
    return bytes(out)


def encrypt_aes(data, key=TEST_KEY, iv=TEST_IV):
    enc = Cipher(algorithms.AES(key), modes.CBC(iv)).encryptor()
    pad = (-len(data)) % 16
    return enc.update(data + b"\x00" * pad) + enc.finalize()


# --- synthetic IPSW -----------------------------------------------------------

def build_manifest(build="11D257", version="7.1.2", device_class="n51ap",
                   rootfs_path="058-4438-009.dmg", kernelcache="kernelcache.release.n51"):
    """iOS 7-era BuildManifest shape: identity Info carries the rootfs Path."""
    # Mirrors the REAL iPhone6,1 11D257 BuildManifest shape: components live in
    # identity['Manifest']; the root filesystem is the 'OS' entry; Variant /
    # VariantContents distinguish Erase vs Upgrade identities.
    return {
        "BuildIdentities": [
            {
                "ApBoardID": "0x10",
                "ApChipID": "0x8960",
                "Info": {
                    "BuildNumber": build,
                    "DeviceClass": device_class,
                    "OSLongVersion": "iOS %s" % version,
                    "Variant": "Customer Erase Install (IPSW)",
                    "VariantContents": {"SystemImage": "UserSystemImage",
                                        "RestoreRamDisk": "CustomerRamDisk"},
                    "RestoreBehavior": "Erase",
                },
                "Manifest": {
                    "OS": {"Info": {"Path": rootfs_path}},
                    "KernelCache": {"Info": {"Path": kernelcache}},
                    "RestoreKernelCache": {"Info": {"Path": kernelcache}},
                    "RestoreRamDisk": {"Info": {"Path": "058-4345-010.dmg"}},
                },
            }
        ],
        "ManifestVersion": 0,
        "ProductBuildVersion": build,
        "ProductVersion": version,
        "SupportedProductTypes": ["iPhone6,1", "iPhone6,2"],
    }


def build_ipsw(manifest=None, rootfs_bytes=None, extra_members=None):
    """Synthetic IPSW zip members (returned as {name: bytes} for zipfile writestr)."""
    manifest = manifest or build_manifest()
    rootfs_bytes = rootfs_bytes if rootfs_bytes is not None else build_udif(build_partition())
    ident = manifest["BuildIdentities"][0]
    rootfs_name = ident["Manifest"]["OS"]["Info"]["Path"]
    kernelcache_name = ident["Manifest"]["KernelCache"]["Info"]["Path"]
    ramdisk_name = ident["Manifest"]["RestoreRamDisk"]["Info"]["Path"]
    members = {
        "BuildManifest.plist": plistlib.dumps(manifest),
        "Restore.plist": plistlib.dumps({"ProductBuildVersion": manifest["ProductBuildVersion"]}),
        rootfs_name: rootfs_bytes,
        kernelcache_name: b"KERN" + b"\x00" * 4096,
        ramdisk_name: b"RAMDISK" + b"\x00" * 4096,
    }
    if extra_members:
        members.update(extra_members)
    return members
