# Compatibility Matrix

Statuses: NOT STARTED · IN PROGRESS · IMPLEMENTED · COMPILED · TESTED ·
VERIFIED · BLOCKED. "VERIFIED" requires evidence against the real target
(iPhone6,1 / iOS 7.1.2 / 11D257) — compiling is never sufficient. Test evidence
lives in `docs/TEST-REPORT-MILESTONE-1.md`.

| Feature | Implemented | Tested | Status |
| --- | --- | --- | --- |
| IPSW lookup (exact build 11D257) | Yes | Yes, real API | **VERIFIED** |
| IPSW download (resume + progress) | Yes | Yes (full download; resume vs local server) | **VERIFIED** (resume vs Apple CDN: pending) |
| Download checksum verification (sha256/sha1/md5) | Yes | Yes, real download | **VERIFIED** |
| BuildManifest parsing (iOS 7 `Manifest` schema) | Yes | Yes, real IPSW | **VERIFIED** |
| Root filesystem identification (`058-4438-009.dmg`) | Yes | Yes, real IPSW | **VERIFIED** |
| Kernel cache / ramdisk identification | Yes | Yes, real IPSW | **VERIFIED** |
| encrcdsa container parsing | Yes | Yes, real image + unit | **VERIFIED** |
| RootFS decryption (36-byte key, per-chunk HMAC IV) | Yes | Yes, real image | **VERIFIED** (key from brief proven empirically) |
| Wrong-key detection / no-garbage policy | Yes | Yes (unit + design) | **TESTED** |
| UDIF koly parse | Yes | Yes, real image | **VERIFIED** |
| blkx parse (resource-fork + XML-plist variants) | Yes | Yes, real image (XML variant) + unit (resource-fork variant) | **VERIFIED** |
| HFS+ partition extraction (ZLIB/RAW/ZERO/IGNORE) | Yes | Yes, real image (8,340 chunks, 2,185,437,184 B) | **VERIFIED** |
| LZFSE/LZMA/ADC block types | Detection only | Reported | **BLOCKED** (not present in target image; decode deferred) |
| HFS+/HFSX volume header verification | Yes | Yes, real extracted volume | **VERIFIED** |
| HFS+ read/mount tooling (catalog, files) | No | No | NOT STARTED |
| Ramdisk decryption | No | No | **BLOCKED** (needs ramdisk keys; wiki down) |
| theiphonewiki key lookup | Yes | No (wiki 504 all session) | IMPLEMENTED, NOT VERIFIED |
| Mach-O parsing (iOS 7 arm64) | No | No | NOT STARTED (Milestone 2) |
| dyld (iOS 7) loading | No | No | NOT STARTED (Milestone 2) |
| dyld shared cache (iOS 7 format) handling | No | No | NOT STARTED |
| BSD syscall layer (Darwin semantics) | No | No | NOT STARTED (upstream design exists; iOS 7 ABI pinning pending) |
| Mach traps / Mach IPC | No | No | NOT STARTED (upstream ipc.cpp reusable as design base) |
| Signals (Darwin↔Linux translation) | No | No | NOT STARTED |
| Process/thread model for iOS 7 userspace | No | No | NOT STARTED |
| IOKit compatibility (iOS 7 registry) | No | No | NOT STARTED |
| Framebuffer / SurfaceFlinger bridge | No | No | NOT STARTED |
| EAGL / OpenGL ES bridge | No | No | NOT STARTED |
| IOSurface | No | No | NOT STARTED |
| CoreAnimation compositing | No | No | NOT STARTED |
| Touch input translation | No | No | NOT STARTED |
| SpringBoard to Home Screen | No | No | NOT STARTED |

## Test environment record

| Item | Value |
| --- | --- |
| Host OS | Linux x86_64 sandbox (fwprep is a host utility; Android-specific components untested by design) |
| Python | 3.12.16 |
| cryptography | 44.0.3 |
| git | 2.47.3 |
| Build config | Pure Python, no compilation step |
| Device | N/A (host) — **no ARM64 Android hardware was available this session; nothing is marked VERIFIED on device grounds** |
| Permissions | N/A |
| Logs | download.log preserved; JSON artifacts in `docs/reports/` |

## Regression rule

Any change to `fwprep/` must re-run `python -m unittest discover -s tests -t .`
(30 tests) and, when touching identification/decryption/extraction, re-run the
real-firmware pipeline commands in `docs/TEST-REPORT-MILESTONE-1.md` §1.
