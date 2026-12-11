"""Decryption tests: key parsing, encrcdsa round trip, wrong-key rejection,
raw-CBC fallback, and range decryption."""

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from fwprep import decrypt
from fwprep.errors import (
    DecryptionValidationError,
    DmgFormatError,
    InvalidKeyError,
    KeyLengthError,
)
from . import fixtures

# The exact key string quoted in the project brief: 72 hex chars = 36 bytes =
# 16-byte AES-128 key || 20-byte HMAC-SHA1 key (the encrcdsa RootFilesystemKey
# format). Validated against the REAL iPhone6,1 11D257 root filesystem —
# see docs/TEST-REPORT-MILESTONE-1.md.
BRIEF_KEY_HEX = ("ff95d392a307dfd6bb4f6d9ad4ef5db2ab50e015cee5366b"
                 "5195090a1b4f4c84a86f30f5")

VF_KEY36 = bytes.fromhex(
    "00112233445566778899aabbccddeeff" + "feedface0123456789abcdef0123456789abcdef")


def _build_encrcdsa(udif_bytes, key36, block_size=512):
    """Wrap a plaintext UDIF in an encrcdsa v2 container (test fixture)."""
    import hashlib
    import hmac as hm
    import struct as st
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

    aes_key, hmac_key = key36[:16], key36[16:]
    header = bytearray(0x100)
    header[0:8] = b"encrcdsa"
    st.pack_into(">I", header, 8, 2)            # version
    st.pack_into(">I", header, 12, 16)          # key length in bytes
    st.pack_into(">I", header, 52, block_size)  # block size
    st.pack_into(">Q", header, 56, len(udif_bytes))  # decrypted data length
    st.pack_into(">Q", header, 64, 0x100)       # encrypted data offset
    out = bytearray(header)
    n_blocks = (len(udif_bytes) + block_size - 1) // block_size
    for i in range(n_blocks):
        chunk = udif_bytes[i * block_size:(i + 1) * block_size]
        chunk = chunk + b"\x00" * (block_size - len(chunk))
        iv = hm.new(hmac_key, st.pack(">I", i), hashlib.sha1).digest()[:16]
        enc = Cipher(algorithms.AES(aes_key), modes.CBC(iv)).encryptor()
        out += enc.update(chunk) + enc.finalize()
    return bytes(out)


class TestKeyParsing(unittest.TestCase):
    def test_cbc_key_lengths(self):
        for hexlen, nbytes in ((32, 16), (48, 24), (64, 32)):
            kind, key = decrypt.parse_key("ab" * (hexlen // 2))
            self.assertEqual(kind, "cbc")
            self.assertEqual(len(key), nbytes)

    def test_supplied_brief_key_is_vfdecrypt_format(self):
        self.assertEqual(len(BRIEF_KEY_HEX), 72)
        kind, key = decrypt.parse_key(BRIEF_KEY_HEX)
        self.assertEqual(kind, "vfdecrypt")
        self.assertEqual(len(key), 36)

    def test_non_hex_rejected(self):
        with self.assertRaises(InvalidKeyError):
            decrypt.parse_key("zz" * 32)

    def test_bad_length_rejected(self):
        with self.assertRaises(KeyLengthError):
            decrypt.parse_key("ab" * 40)  # 80 hex chars: neither format

    def test_iv_defaults_to_zero(self):
        self.assertEqual(decrypt.parse_iv(None), bytes(16))
        self.assertEqual(decrypt.parse_iv("22" * 16), bytes.fromhex("22" * 16))

    def test_bad_iv_length(self):
        with self.assertRaises(InvalidKeyError):
            decrypt.parse_iv("22" * 8)


class TestEncrcdsa(unittest.TestCase):
    def setUp(self):
        self.plaintext = fixtures.build_udif(fixtures.build_partition())
        self.container = _build_encrcdsa(self.plaintext, VF_KEY36)
        fd, self.enc_path = tempfile.mkstemp(suffix=".dmg.encrcdsa")
        os.write(fd, self.container)
        os.close(fd)
        self.out = self.enc_path + ".dec"

    def tearDown(self):
        for p in (self.enc_path, self.out):
            if os.path.exists(p):
                os.unlink(p)

    def test_header_parsed(self):
        h = decrypt.read_encrcdsa_header(self.enc_path)
        self.assertEqual(h["version"], 2)
        self.assertEqual(h["block_size"], 512)
        self.assertEqual(h["data_length"], len(self.plaintext))
        self.assertEqual(h["data_offset"], 0x100)

    def test_sniffed_as_encrcdsa(self):
        self.assertEqual(decrypt.sniff_image(self.enc_path), "encrcdsa")

    def test_quick_check_roundtrip(self):
        checks = decrypt.quick_check_encrcdsa(self.enc_path, VF_KEY36)
        self.assertTrue(checks["koly_trailer"])
        self.assertTrue(checks["ok"])

    def test_wrong_key_rejected(self):
        wrong = bytes(range(36))
        with self.assertRaises(DecryptionValidationError):
            decrypt.quick_check_encrcdsa(self.enc_path, wrong)

    def test_full_roundtrip(self):
        report = decrypt.decrypt_file_encrcdsa(self.enc_path, self.out, VF_KEY36,
                                               progress=False)
        self.assertEqual(report["decrypted_bytes"], len(self.plaintext))
        with open(self.out, "rb") as f:
            self.assertEqual(f.read(), self.plaintext)

    def test_truncated_container_detected(self):
        fd, path = tempfile.mkstemp(suffix=".dmg.encrcdsa")
        os.write(fd, self.container[:-4096])
        os.close(fd)
        try:
            with self.assertRaises(DmgFormatError):
                decrypt.decrypt_file_encrcdsa(path, self.out, VF_KEY36,
                                              progress=False)
        finally:
            os.unlink(path)


class TestRawCbc(unittest.TestCase):
    def setUp(self):
        self.plaintext = fixtures.build_udif(fixtures.build_partition())
        self.ciphertext = fixtures.encrypt_aes(self.plaintext)
        fd, self.enc_path = tempfile.mkstemp(suffix=".dmg.enc")
        os.write(fd, self.ciphertext)
        os.close(fd)
        self.out = self.enc_path + ".dec"

    def tearDown(self):
        for p in (self.enc_path, self.out):
            if os.path.exists(p):
                os.unlink(p)

    def test_sniffed_as_raw(self):
        self.assertEqual(decrypt.sniff_image(self.enc_path), "raw")

    def test_quick_check_correct_key(self):
        checks = decrypt.quick_check(self.enc_path, fixtures.TEST_KEY,
                                     fixtures.TEST_IV)
        self.assertTrue(checks["koly_trailer"])
        self.assertTrue(checks["ok"])

    def test_full_roundtrip(self):
        report = decrypt.decrypt_file(self.enc_path, self.out,
                                      fixtures.TEST_KEY, fixtures.TEST_IV)
        self.assertEqual(report["decrypted_bytes"], len(self.plaintext))
        with open(self.out, "rb") as f:
            self.assertEqual(f.read(), self.plaintext)

    def test_full_decrypt_wrong_key_removes_output(self):
        wrong = bytes(range(32))
        with self.assertRaises(DecryptionValidationError):
            decrypt.decrypt_file(self.enc_path, self.out, wrong, fixtures.TEST_IV)
        self.assertFalse(os.path.exists(self.out))

    def test_unaligned_size_rejected(self):
        with open(self.enc_path, "ab") as f:
            f.write(b"\x01")
        with self.assertRaises(DecryptionValidationError):
            decrypt.quick_check(self.enc_path, fixtures.TEST_KEY, fixtures.TEST_IV)


class TestRangeDecrypt(unittest.TestCase):
    def test_middle_range_exact(self):
        plaintext = fixtures.build_udif(fixtures.build_partition())
        ct = fixtures.encrypt_aes(plaintext)
        fd, path = tempfile.mkstemp(suffix=".dmg.enc")
        os.write(fd, ct)
        os.close(fd)
        try:
            n = len(ct)
            mid = decrypt.decrypt_range(path, fixtures.TEST_KEY, fixtures.TEST_IV,
                                        4096, 8192)
            self.assertEqual(mid, plaintext[4096:8192])
            tail_start = ((n - 512) // 16) * 16
            tail = decrypt.decrypt_range(path, fixtures.TEST_KEY, fixtures.TEST_IV,
                                         tail_start, (n // 16) * 16)
            self.assertEqual(tail[-512:], plaintext[-512:])
        finally:
            os.unlink(path)


if __name__ == "__main__":
    unittest.main()
