# Compatibility Test Report — Milestone 1 (fwprep)

**Date:** 2026-12-11 · **Environment:** Linux x86_64 sandbox (host utility —
fwprep runs on the host, not on Android), Python 3.12.16, cryptography 44.0.3.
Per-test fields: name / purpose / input / expected / actual / status / logs /
reproduction.

---

## 1. Real-firmware tests (the ones that matter)

### T1.1 — Firmware lookup (exact build)

- **Purpose:** resolve iPhone6,1 iOS 7.1.2 build 11D257 without substituting anything.
- **Input:** `python -m fwprep.cli lookup` (defaults).
- **Expected:** exact 11D257 entry, Apple CDN URL, published checksums, `signed:false`.
- **Actual:** `https://secure-appldnld.apple.com/iOS7.1/031-4821.20140627.ZhtJx/iPhone6,1_7.1.2_11D257_Restore.ipsw`, 1,541,699,106 B, sha256 `ad508e4e…4cb28eef7`, sha1 `d4b2280d…3b40e31`, md5 `e7cab6c2…f04f161e0`, signed=false.
- **Status:** **PASS (VERIFIED)** · Repro: `python -m fwprep.cli lookup`
- Note: brief's endpoint `ipsw.me/api/v4/...` → 404; tool falls back to `api.ipsw.me/v4/...` (both attempted, first working used).

### T1.2 — Download with checksum verification

- **Purpose:** full download, integrity-verified against trusted metadata.
- **Input:** `python -m fwprep.cli download --cache-dir <dir>`
- **Expected:** 1,541,699,106 bytes; sha256+sha1+md5 all match.
- **Actual:** all three checksums `ok=True`; ~35 MB/s (45 s); progress lines logged to `download.log`.
- **Status:** **PASS (VERIFIED)** · Repro: same command.

### T1.3 — Root filesystem identification

- **Purpose:** establish the rootfs component from the BuildManifest (no hardcoding).
- **Input:** the downloaded IPSW.
- **Expected:** iOS 7 schema (`Manifest.OS`); brief's candidate `058-4438-009.dmg` confirmed or refuted.
- **Actual:** `rootfs_path = 058-4438-009.dmg` (1,465,254,400 B) selected by `Manifest.OS.Info.Path`; kernelcache `kernelcache.release.n51`; ramdisk DMGs `058-4122-010.dmg` (9,388,175 B) and `058-4345-010.dmg` (8,695,951 B) reported separately; largest-DMG cross-check passes.
- **Status:** **PASS (VERIFIED)** · Artifacts: `docs/reports/identify-11D257.json` · Repro: `python -m fwprep.cli identify --ipsw <ipsw>`

### T1.4 — Encryption format identification

- **Purpose:** determine the container/encryption of the rootfs before decrypting.
- **Input:** zip member `058-4438-009.dmg` (extracted to temp, 1,465,254,400 B).
- **Expected:** not assumed — sniffed.
- **Actual:** magic `encrcdsa`, version 2, key_bytes 16, **block size 512** (BE @52), data length 1,465,131,618 (BE @56), data offset 122,368 (BE @64); file size 16-aligned.
- **Status:** **PASS (VERIFIED)**

### T1.5 — Key validation (the brief's `<IMPORTANT>` item)

- **Purpose:** verify the brief's quoted key against the actual firmware; never trust documentation blindly.
- **Input:** key `ff95d392a307dfd6bb4f6d9ad4ef5db2ab50e015cee5366b5195090a1b4f4c84a86f30f5` (72 hex).
- **Expected:** if correct, decrypted tail shows UDIF `koly` trailer at `data_length − 512`; if wrong, hard failure.
- **Actual:** **`koly_trailer = true`** at the mathematically expected offset (`ok=true`). The key is the encrcdsa 36-byte format: AES-128 key `ff95d392a307dfd6bb4f6d9ad4ef5db2` ‖ HMAC-SHA1 key `ab50e015cee5366b5195090a1b4f4c84a86f30f5`. (This session's earlier suspicion that 72 hex was an invalid AES-256 length was wrong — encrcdsa uses AES-128+HMAC, and the empirical test settled it.)
- **Status:** **PASS (VERIFIED)** · Artifacts: `docs/reports/decrypt-quick-11D257.json` · Repro: `python -m fwprep.cli decrypt --ipsw <ipsw> --key <72hex> --quick`
- Negative control: wrong 36-byte keys reject with `DecryptionValidationError` (unit test `test_wrong_key_rejected`).

### T1.6 — Full decryption

- **Purpose:** decrypt the complete root filesystem.
- **Input:** temp-extracted encrypted member + verified key.
- **Expected:** exactly 1,465,131,618 bytes of plaintext; koly validates; wrong-key protection active.
- **Actual:** 1,465,131,618 bytes written (progress logged every ~130 MB); validation passed; output kept.
- **Status:** **PASS (VERIFIED)** · Repro: `python -m fwprep.cli decrypt --ipsw <ipsw> --key <72hex> --out rootfs-decrypted.dmg`

### T1.7 — UDIF structure parse + HFS+ extraction

- **Purpose:** extract the HFS+ system partition from the decrypted UDIF.
- **Input:** `rootfs-decrypted.dmg`.
- **Expected:** parseable koly + blkx; Apple_HFSX partition extracted; volume header valid.
- **Actual:** koly v4, **XML-plist blkx variant** (rsrc fork empty — the XML path was implemented after discovering this); 5 tables (DDM, Apple_Free, Apple_partition_map, **`disk image (Apple_HFSX : 3)` 4,268,432 sectors / 8,340 chunks**, Apple_Free); chunk types `{ZLIB, IGNORE? (1), IGNORE (2)}`; extraction wrote 2,185,437,184 bytes; HFSX volume header: signature `HX`, version 5, block_size 4096, total_blocks 533,554 (= output size exactly), **file_count 49,142, folder_count 21,702**, journaled=true.
- **Status:** **PASS (VERIFIED)** · Repro: `python -m fwprep.cli extract --dmg rootfs-decrypted.dmg --out rootfs-hfs.img`

### Bugs found and fixed by the real-firmware tests (evidence the suite works)

1. Manifest schema: iOS 7 uses `Manifest[...]`, not `Components`/`Info.Path` → fixed, then verified.
2. The rootfs is **encrcdsa**, not raw AES-CBC → vfdecrypt path implemented from the LightTouch port.
3. The 72-hex key format misjudgment (see T1.5) → corrected with empirical proof.
4. This image's UDIF uses the **XML plist blkx** variant → implemented after the resource-fork path returned empty.
5. blkx fields are **big-endian** (our first parser used LE and silently matched only our own fixture) → fixed; real image then parsed (5 tables).
6. Chunk type `0x00000002` ("ignore" region) → zero-fill semantics added (qemu/dmg2img behavior).

## 2. Unit tests (synthetic fixtures, offline)

`python -m unittest discover -s tests -t .` → **30 tests, all PASS (0.55 s)**

| Test class | Covers |
| --- | --- |
| `TestKeyParsing` (6) | CBC key lengths 128/192/256; 72-hex → vfdecrypt 36 B; non-hex rejection; bad-length rejection; IV defaults/zeros; bad IV length |
| `TestEncrcdsa` (6) | Header parse (v2/bs=512/lengths/offsets); sniffing; quick-check round trip; wrong-key rejection; full-decrypt round trip (byte-exact); truncated container detection |
| `TestRawCbc` (5) | Sniffing; quick check with correct key; full round trip; wrong-key output deletion; unaligned-size rejection |
| `TestRangeDecrypt` (1) | Exact middle-range CBC decryption incl. chain IV handling |
| `TestKoly`/`TestExtraction` (5) | koly fields; 4-chunk mish (ZERO/RAW/ZLIB/ZERO); not-a-DMG rejection; byte-exact partition reconstruction; HFS+ header on extracted image |
| `TestIdentify` (4) | Manifest.OS selection; wrong-build rejection; wrong-device rejection + explicit override; not-a-zip rejection |
| `TestDownload` (3) | Local HTTP server: full download + sha256 verify; **resume from 50%**; checksum-mismatch deletion |

Fixture builders (`tests/fixtures.py`) construct a synthetic iOS 7-shaped
BuildManifest IPSW and a synthetic encrcdsa-wrapped UDIF whose expected output
is known byte-for-byte. No Apple firmware is committed to the repo.

## 3. Not yet tested (honest gaps)

- `wiki-key` end-to-end (theiphonewiki 504 all session) — IMPLEMENTED, NOT VERIFIED.
- Download resume against Apple's CDN specifically (resume verified against a
  local server; Apple supports Range per HEAD probe `Accept-Ranges: bytes`).
- Ramdisk decryption (needs kernel-ramdisk keys — distinct from the rootfs key;
  deliberately not attempted to avoid key confusion).
- Anything on Android/ARM64 hardware — this milestone is host-side by design.
