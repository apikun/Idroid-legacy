# Milestone 1 — fwprep (legacy firmware preparation)

Status: **IMPLEMENTED / TESTED / VERIFIED** against the real firmware.
Full evidence: `docs/TEST-REPORT-MILESTONE-1.md` and `docs/reports/*.json`.

## Scope

Download → identify → decrypt → extract the iOS 7.1.2 (11D257) root filesystem
for iPhone6,1 (iPhone 5s GSM), with strict validation at every step. This is
the brief's first priority and a hard prerequisite for the Mach-O loader work
(Milestone 2).

## Deliverable

`fwprep/` — a standalone Python 3 utility (stdlib + `cryptography`):

```
fwprep/
├── README.md             usage, key/IV policy, format references
├── requirements.txt      cryptography>=42
├── fwprep/
│   ├── download.py       ipsw.me lookup (strict build match) + resumable verified download
│   ├── firmware.py       IPSW zip + BuildManifest parsing (iOS 7 'Manifest.OS' schema)
│   ├── decrypt.py        encrcdsa (vfdecrypt) + raw AES-CBC paths, wrong-key detection
│   ├── dmg.py            UDIF koly + blkx (resource-fork AND XML-plist variants)
│   ├── hfs.py            HFS+/HFSX volume header verification
│   ├── verify.py         JSON verification reports
│   ├── wikikey.py        theiphonewiki lookup (auxiliary; never auto-trusted)
│   └── cli.py            lookup | download | identify | decrypt | extract | verify | all | wiki-key
└── tests/                30 unit tests, synthetic fixtures only
```

## Key design decisions (all evidence-backed)

1. **Root filesystem identification comes from the BuildManifest.** The real
   iPhone6,1 11D257 manifest (verified live) stores components in
   `identity["Manifest"]`; the root filesystem is `Manifest["OS"]["Info"]["Path"]`
   → `058-4438-009.dmg` (1,465,254,400 bytes). The brief's candidate DMG name is
   thereby **verified against the actual archive**, not hardcoded. A
   largest-DMG cross-check refuses contradictory selections; kernel cache
   (`kernelcache.release.n51`) is reported separately and never shares keys
   with the root filesystem.
2. **The root filesystem is an `encrcdsa` v2 container**, not raw AES-CBC —
   established empirically from the real image (magic at offset 0) and the
   algorithm ported from LightTouch's `vfdecrypt.rs` (itself a port of
   imgtools/vfdecrypt.c): 0x100-byte header; block size BE u32 @52 (=512);
   decrypted length BE u64 @56; data offset BE u64 @64 (=122,368);
   **36-byte key = AES-128 key ‖ HMAC-SHA1 key**; chunk IV =
   `HMAC-SHA1(hmac_key, be32(chunk_index))[0:16]`; AES-128-CBC NoPadding.
3. **The 72-hex key in the project brief is exactly this 36-byte format**
   (AES-128 `ff95d392a307dfd6bb4f6d9ad4ef5db2` + HMAC-SHA1
   `ab50e015cee5366b5195090a1b4f4c84a86f30f5`). The brief demanded the key be
   verified, not assumed: `decrypt --quick` validates it against the real image
   and the UDIF `koly` trailer appears at the mathematically expected offset —
   **VERIFIED**. (theiphonewiki was down with HTTP 504 the entire session, so
   the wiki could not corroborate; empirical validation is stronger.)
4. **Wrong keys fail loudly.** Validation requires the strong checks (koly
   trailer magic and/or HFS+ signature at 0x400) plus an entropy advisory;
   failed decryptions delete their output instead of keeping garbage.
5. **UDIF parsing follows qemu's dmg.c offsets** (koly @0x18/0x20/0x28/0x30/0xD8/0xE0/0x1EC;
   blkx chunk table at +204, 40-byte entries, big-endian fields) and supports
   **both** blkx sources — the classic resource fork and the XML plist
   (`resource-fork` → `blkx` array). The real image uses the XML variant with a
   plain koly (`rsrc_fork_length = 0`), which is how the XML path was discovered.
6. **HFS+ verification uses Apple's own definitions** (`xnu-2422.115.4`,
   `bsd/hfs/hfs_format.h`): the extracted volume's header is parsed and
   reported (signature, block size, file/folder counts, journaling).

## Acceptance criteria and results

| # | Criterion (from the brief) | Result |
| --- | --- | --- |
| 1 | Locate exact build 11D257 for iPhone6,1; never substitute | **PASS** — lookup matches build+version+identifier; URL basename checked; mismatches raise `FirmwareMismatchError` |
| 2 | Prefer Apple CDN, HTTPS | **PASS** — URL is `secure-appldnld.apple.com/...` over HTTPS |
| 3 | Progress, resume, interrupted downloads | **PASS** — HTTP Range resume with 206 verification; progress prints; unit-tested against a local server |
| 4 | Verify checksums against trusted metadata | **PASS** — sha256+sha1+md5 from ipsw.me verified on the real download |
| 5 | Detect corrupted downloads | **PASS** — mismatch deletes the file and raises `ChecksumError` |
| 6 | Never silently download another version | **PASS** — lookup refuses builds not matching the request |
| 7 | Verify DMG candidate against the actual IPSW | **PASS** — `058-4438-009.dmg` confirmed via BuildManifest `Manifest.OS` + size cross-check |
| 8 | Identify encryption format | **PASS** — encrcdsa v2 (magic, version, key bytes, block size, offsets) parsed from the real image |
| 9 | Determine correct key/IV | **PASS** — brief's 36-byte key verified empirically; IV is derived per chunk (HMAC), not supplied |
| 10 | Validate decrypted output; detect wrong keys | **PASS** — koly trailer at the expected position; wrong keys rejected in tests and by construction |
| 11 | Extract the HFS+ filesystem | **PASS** — Apple_HFSX partition extracted (4,268,432 sectors, 8,340 chunks); volume header valid |
| 12 | Support user-supplied key/IV | **PASS** — `--key`/`--iv`; 72-hex → vfdecrypt; 32/48/64-hex → raw CBC |
| 13 | Report errors clearly | **PASS** — typed exceptions with actionable messages (see test report) |

## Environment of the verification runs

- Sandbox Linux x86_64, Python 3.12.16, cryptography 44.0.3, git 2.47.3
- Network: ipsw.me API + Apple CDN reachable; theiphonewiki 504 (all routes)
- Disk used by the artifacts: ~5.2 GB (IPSW + decrypted UDIF + extracted volume)
- The extracted volume was **not** mounted (fwprep's scope ends at a validated
  partition image); mounting/patching is Milestone-1.5/Milestone-2 work.

## Known limitations

- `wiki-key` implemented but could not be exercised (wiki 504 all session).
- Raw AES-CBC path is unit-tested only (no raw-CBC legacy image was available
  in-session; encrcdsa is what iOS 7.1.2 actually uses).
- LZFSE/LZMA/ADC blkx block types are detected and reported but not decoded
  (the iOS 7.1.2 rootfs uses ZLIB/RAW/IGNORE only — verified).
- Download is single-stream; Apple CDN throughput was ~35 MB/s in-session
  (full 1.44 GB in ~45 s), so parallel ranges were unnecessary.
