"""Decryption of iOS root filesystem images with strict validation.

Two container formats are supported, chosen by sniffing the image magic:

1. Apple "encrcdsa" (Encrypted Disk Image v2) — what iOS 3-10 root filesystem
   DMGs actually use (verified against the real iPhone6,1 11D257 image).
   Algorithm and header layout ported from imgtools/vfdecrypt.c as shipped in
   blake-lucas/LightTouch crates/lighttouch-firmware/src/vfdecrypt.rs
   (commit 80ddc9100c4a):
     * header: first 0x100 bytes; magic 'encrcdsa' @0; version u32 @8 (=2);
       key length in bytes u32 @12 (=16); block size u32 @52; decrypted data
       length u64 @56; encrypted data offset u64 @64 (all big-endian).
     * the key is 36 bytes = 16-byte AES-128 key || 20-byte HMAC-SHA1 key
       ("72 hex chars" — this is the RootFilesystemKey format on theiphonewiki
       and the format of the key quoted in the project brief).
     * chunk n is decrypted with AES-128-CBC, NoPadding, and
       IV = HMAC-SHA1(hmac_key, be32(n))[0:16].

2. Raw AES-CBC (no container): key 32/48/64 hex chars (AES-128/192/256) plus a
   32-hex-char IV (default zeros). Kept for non-encrcdsa images.

Validation policy (project policy — a key that decrypts is not automatically a
correct key):
  * STRONG checks: the last 512 bytes of the decrypted data contain the UDIF
    'koly' trailer magic; and/or bytes 0x400..0x401 are an HFS+ signature
    ('H+' / 'HX').
  * ADVISORY: non-zero byte ratio in the decrypted head. A wrong key yields
    ~99.6% non-zero output; >90% with no strong check passing is judged a
    wrong key and fails loudly. No output is kept on failure unless --force.
"""

import hashlib
import hmac as hmac_mod
import os
import struct
from concurrent.futures import ThreadPoolExecutor

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

from .errors import (
    DecryptionValidationError,
    DmgFormatError,
    InvalidKeyError,
    KeyLengthError,
)

CBC_KEY_HEX_LENGTHS = {32: "AES-128", 48: "AES-192", 64: "AES-256"}
VFDECRYPT_KEY_HEX_LENGTH = 72  # 16-byte AES-128 key + 20-byte HMAC-SHA1 key
IV_HEX_LENGTH = 32
BLOCK = 16
ENCRCDSA_MAGIC = b"encrcdsa"
ENCRCDSA_HEADER_SIZE = 0x100


def parse_key(key_hex):
    """Parse a key string. Returns ('vfdecrypt', 36 bytes) for 72 hex chars,
    ('cbc', key bytes) for 32/48/64 hex chars."""
    s = (key_hex or "").strip().lower().replace(" ", "")
    if not s:
        raise InvalidKeyError("no key supplied")
    try:
        raw = bytes.fromhex(s)
    except ValueError:
        raise InvalidKeyError("key is not valid hex") from None
    if len(s) == VFDECRYPT_KEY_HEX_LENGTH:
        return "vfdecrypt", raw
    if len(s) in CBC_KEY_HEX_LENGTHS:
        return "cbc", raw
    raise KeyLengthError(
        "key is %d hex chars (%d bits) — expected 72 hex chars for an encrcdsa "
        "root filesystem key (16-byte AES-128 key + 20-byte HMAC-SHA1 key, the "
        "'RootFilesystemKey' format) or 32/48/64 for a raw AES-CBC key"
        % (len(s), len(s) * 4)
    )


def parse_iv(iv_hex):
    if iv_hex is None or str(iv_hex).strip() == "":
        return bytes(BLOCK)
    s = str(iv_hex).strip().lower().replace(" ", "")
    try:
        bytes.fromhex(s)
    except ValueError:
        raise InvalidKeyError("IV is not valid hex") from None
    if len(s) != IV_HEX_LENGTH:
        raise InvalidKeyError(
            "IV must be %d hex chars (128-bit CBC IV), got %d" % (IV_HEX_LENGTH, len(s))
        )
    return bytes.fromhex(s)


def sniff_image(path):
    """Return 'encrcdsa' or 'raw' based on the first bytes of the file."""
    with open(path, "rb") as f:
        magic = f.read(8)
    if magic == ENCRCDSA_MAGIC:
        return "encrcdsa"
    return "raw"


def parse_encrcdsa_header(header):
    """Parse the 0x100-byte encrcdsa header (field offsets per vfdecrypt.rs)."""
    if len(header) < ENCRCDSA_HEADER_SIZE or header[:8] != ENCRCDSA_MAGIC:
        raise DmgFormatError("not an encrcdsa image (bad magic)")
    be = lambda off, n: int.from_bytes(header[off:off + n], "big")
    h = {
        "magic": "encrcdsa",
        "version": be(8, 4),
        "key_bytes": be(12, 4),
        "block_size": be(52, 4),
        "data_length": be(56, 8),
        "data_offset": be(64, 8),
    }
    bs = h["block_size"]
    if bs == 0 or bs % 16 != 0 or bs > (1 << 24):
        raise DmgFormatError("encrcdsa block size %d is invalid" % bs)
    if h["key_bytes"] != 16:
        raise DmgFormatError(
            "encrcdsa header says %d key bytes; this tool implements the v2 "
            "AES-128 format (16)" % h["key_bytes"]
        )
    return h


# --------------------------------------------------------------------------
# encrcdsa (vfdecrypt) path
# --------------------------------------------------------------------------

def _chunk_iv(hmac_key, index):
    return hmac_mod.new(hmac_key, struct.pack(">I", index), hashlib.sha1).digest()[:16]


def _decrypt_chunk(ciphertext, aes_key, iv):
    dec = Cipher(algorithms.AES(aes_key), modes.CBC(iv)).decryptor()
    return dec.update(ciphertext) + dec.finalize()


def read_encrcdsa_header(path):
    with open(path, "rb") as f:
        header = f.read(ENCRCDSA_HEADER_SIZE)
    return parse_encrcdsa_header(header)


def _read_ciphertext_range(path, header, first_chunk, n_chunks):
    """Read ciphertext of chunks [first_chunk, first_chunk+n_chunks) from disk."""
    bs = header["block_size"]
    start = header["data_offset"] + first_chunk * bs
    # The final chunk of the image can be a partial block on disk when the
    # container was truncated to the ciphertext length; read what exists.
    want = n_chunks * bs
    with open(path, "rb") as f:
        f.seek(start)
        data = f.read(want)
    if len(data) % 16:
        raise DmgFormatError("ciphertext read is not AES-block aligned")
    return data


def decrypt_encrcdsa_chunks(path, header, key36, first_chunk, n_chunks):
    """Decrypt whole chunks; returns plaintext bytes for the chunk range."""
    bs = header["block_size"]
    aes_key, hmac_key = key36[:16], key36[16:]
    ct = _read_ciphertext_range(path, header, first_chunk, n_chunks)
    n_full = len(ct) // bs

    def work(i):
        iv = _chunk_iv(hmac_key, first_chunk + i)
        return _decrypt_chunk(ct[i * bs:(i + 1) * bs], aes_key, iv)

    if n_full <= 1:
        parts = [work(i) for i in range(n_full)]
    else:
        workers = min(8, (os.cpu_count() or 2))
        with ThreadPoolExecutor(max_workers=workers) as pool:
            parts = list(pool.map(work, range(n_full)))
    out = b"".join(parts)
    tail_len = len(ct) - n_full * bs
    if tail_len:
        iv = _chunk_iv(hmac_key, first_chunk + n_full)
        out += _decrypt_chunk(ct[n_full * bs:], aes_key, iv)
    return out


def _check_plaintext(head, tail512, data_length):
    checks = {
        "koly_trailer": len(tail512) >= 512 and tail512[-512:-508] == b"koly",
        "hfs_signature_at_0x400": (head[0x400:0x402] in (b"H+", b"HX"))
        if len(head) >= 0x402 else None,
        "head_nonzero_ratio": round(
            (sum(1 for b in head[:4096] if b) / min(4096, len(head) or 1)), 4),
    }
    strong = checks["koly_trailer"] or checks["hfs_signature_at_0x400"] is True
    return checks, strong


def quick_check_encrcdsa(path, key36):
    """Decrypt chunk 0 and the last chunks of an encrcdsa image and validate."""
    header = read_encrcdsa_header(path)
    bs = header["block_size"]
    data_len = header["data_length"]
    n_blocks = (data_len + bs - 1) // bs

    head = decrypt_encrcdsa_chunks(path, header, key36, 0, 1)[:4096]
    tail_first = max(0, n_blocks - 2)
    tail = decrypt_encrcdsa_chunks(path, header, key36, tail_first,
                                   n_blocks - tail_first)
    # Position of the last 512 plaintext bytes inside the decrypted tail.
    plaintext_start = tail_first * bs
    koly_pos = data_len - 512 - plaintext_start
    tail512 = tail[max(0, koly_pos):max(0, koly_pos) + 512] if koly_pos >= 0 else b""
    checks, strong = _check_plaintext(head, tail512, data_len)
    if not strong and checks["head_nonzero_ratio"] > 0.90:
        raise DecryptionValidationError(
            "wrong key (probably): decrypted head is %.1f%% non-zero bytes and "
            "neither the UDIF 'koly' trailer nor an HFS+ signature validates; "
            "no output written" % (100 * checks["head_nonzero_ratio"])
        )
    if not strong:
        raise DecryptionValidationError(
            "decrypted output does not validate (no 'koly' trailer magic, no "
            "HFS+ signature at 0x400); refusing to trust this key without --force"
        )
    checks.update({
        "ok": True,
        "block_size": bs,
        "data_length": data_len,
        "data_offset": header["data_offset"],
        "blocks": n_blocks,
    })
    return checks


def decrypt_file_encrcdsa(src, dst, key36, progress=True):
    """Fully decrypt an encrcdsa image to `dst` (streaming, parallel chunks)."""
    header = read_encrcdsa_header(src)
    bs = header["block_size"]
    data_len = header["data_length"]
    n_blocks = (data_len + bs - 1) // bs

    aes_key, hmac_key = key36[:16], key36[16:]
    written = 0
    batch_chunks = max(1, (8 << 20) // bs)
    workers = min(8, (os.cpu_count() or 2))
    last_report = 0.0
    import time

    with open(src, "rb") as fin, open(dst, "wb") as fout:
        fin.seek(header["data_offset"])
        chunk_index = 0
        carried = b""
        while written < data_len:
            want = batch_chunks * bs - len(carried)
            ct = carried + fin.read(want)
            if not ct:
                break
            usable = len(ct) - (len(ct) % bs)
            carried = ct[usable:]
            ct = ct[:usable]
            chunks = len(ct) // bs

            def work(i):
                iv = _chunk_iv(hmac_key, chunk_index + i)
                return _decrypt_chunk(ct[i * bs:(i + 1) * bs], aes_key, iv)

            if chunks == 1:
                buf = work(0)
            else:
                with ThreadPoolExecutor(max_workers=workers) as pool:
                    buf = b"".join(pool.map(work, range(chunks)))
            take = min(len(buf), data_len - written)
            fout.write(buf[:take])
            written += take
            chunk_index += chunks
            now = time.time()
            if progress and now - last_report >= 5.0:
                print("  decrypted %d / %d bytes (%.1f%%)"
                      % (written, data_len, 100.0 * written / data_len))
                last_report = now
    if written != data_len:
        os.unlink(dst)
        raise DmgFormatError(
            "decrypted %d of %d bytes — ciphertext truncated" % (written, data_len)
        )
    with open(dst, "rb") as f:
        f.seek(max(0, written - 512))
        tail = f.read(512)
        f.seek(0)
        head = f.read(min(1 << 20, written))
    checks, strong = _check_plaintext(head, tail, data_len)
    report = {
        "src": src, "dst": dst, "decrypted_bytes": written,
        "block_size": bs, "data_offset": header["data_offset"],
        **checks,
    }
    if not strong:
        os.unlink(dst)
        raise DecryptionValidationError(
            "decrypted %d bytes but plaintext failed validation (koly=%s, "
            "hfs=%s); output deleted" % (written, checks["koly_trailer"],
                                         checks["hfs_signature_at_0x400"])
        )
    return report


# --------------------------------------------------------------------------
# raw AES-CBC path (kept for non-encrcdsa images)
# --------------------------------------------------------------------------

def _decryptor(key, iv):
    return Cipher(algorithms.AES(key), modes.CBC(iv)).decryptor()


def decrypt_range(path, key, iv, start, end):
    size = os.path.getsize(path)
    if start % BLOCK or end % BLOCK:
        raise ValueError("decrypt_range requires 16-aligned bounds")
    start = max(0, min(start, (size // BLOCK) * BLOCK))
    end = min(end, (size // BLOCK) * BLOCK)
    if end <= start:
        return b""
    chain_iv = iv
    with open(path, "rb") as f:
        if start > 0:
            f.seek(start - BLOCK)
            chain_iv = f.read(BLOCK)
        f.seek(start)
        data = f.read(end - start)
    dec = _decryptor(key, chain_iv)
    return dec.update(data) + dec.finalize()


def quick_check(path, key, iv, head_bytes=1 << 20):
    size = os.path.getsize(path)
    if size % BLOCK:
        raise DecryptionValidationError(
            "encrypted size %d is not a multiple of 16 — not an AES-CBC disk image" % size
        )
    head = decrypt_range(path, key, iv, 0, min(head_bytes, size))
    tail_start = max(0, ((size - 512) // BLOCK) * BLOCK)
    tail = decrypt_range(path, key, iv, tail_start, (size // BLOCK) * BLOCK)
    checks, strong = _check_plaintext(head[:4096], tail, size)
    if not strong and checks["head_nonzero_ratio"] > 0.90:
        raise DecryptionValidationError(
            "wrong key (probably): plaintext head is %.1f%% non-zero bytes; "
            "no output written" % (100 * checks["head_nonzero_ratio"])
        )
    if not strong:
        raise DecryptionValidationError(
            "decrypted output does not validate; refusing to trust this key "
            "without --force"
        )
    checks["ok"] = True
    return checks


def decrypt_file(src, dst, key, iv, force=False, chunk=4 << 20, progress=True):
    size = os.path.getsize(src)
    if size % BLOCK and not force:
        raise DecryptionValidationError(
            "encrypted size %d is not a multiple of 16 — refusing to decrypt a "
            "non-AES-CBC input (use --force to decrypt anyway)" % size
        )
    dec = _decryptor(key, iv)
    written = 0
    with open(src, "rb") as fin, open(dst, "wb") as fout:
        while True:
            data = fin.read(chunk)
            if not data:
                break
            if len(data) % BLOCK:
                data = data[:(len(data) // BLOCK) * BLOCK]
            fout.write(dec.update(data))
            written += len(data)
        try:
            fout.write(dec.finalize())
        except ValueError as e:
            os.unlink(dst)
            raise DecryptionValidationError("CBC finalize failed: %s" % e) from e
    with open(dst, "rb") as f:
        f.seek(max(0, written - 512))
        tail = f.read(512)
        f.seek(0)
        head = f.read(min(1 << 20, written))
    checks, strong = _check_plaintext(head[:4096], tail, written)
    report = {"src": src, "dst": dst, "decrypted_bytes": written, **checks}
    if not strong and not force:
        os.unlink(dst)
        raise DecryptionValidationError(
            "decrypted %d bytes but plaintext failed validation; output deleted"
            % written
        )
    report["forced"] = force and not strong
    return report
