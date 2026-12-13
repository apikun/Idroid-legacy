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
| HFS+ read tooling (catalog, extents, attributes) | Yes | Yes, real volume (49,142 files) | **TESTED** |
| decmpfs type 3 (inline) expansion | Yes | Yes, real volume (37,816 files, 0 mismatches) | **TESTED** |
| decmpfs type 4 (64 KiB block table) expansion | Yes | Yes, real volume (4,131 files, 0 mismatches) | **TESTED** |
| Full-volume read validation | Yes | Yes, real volume (0 failures in 6.9 s) | **TESTED** |
| Ramdisk decryption | No | No | **BLOCKED** (needs ramdisk keys; wiki down) |
| theiphonewiki key lookup | Yes | No (wiki 504 all session) | IMPLEMENTED, NOT VERIFIED |
| Mach-O parsing (iOS 7 arm64, FAT + thin) | Yes | Yes, real binaries (57 C++ checks + 14 unit tests) | **TESTED** (host) |
| Segment mapping plan + entry resolution | Yes | Yes, real binaries mapped on host, entry bytes match | **TESTED** (host) |
| Mach-O execution on device | No | No | **BLOCKED** (no ARM64 Android hardware) |
| dyld (iOS 7) analysis (entry, symbols, deps) | Yes | Yes, real `dyld` (LC_UNIXTHREAD, `__TEXT+0x1010`) | **TESTED** (host) |
| dyld 210 start-up | No | No | **BLOCKED** (needs the trap path) |
| dyld shared cache (iOS 7 format) reader | Yes | Yes, 702 images enumerated, `libsystem_kernel` extracted | **TESTED** (host) |
| Syscall number recovery from firmware | Yes | Yes, 399/400 sites, 337 BSD numbers, 42 mach traps | **TESTED** (host) |
| ikernel ARM64 build (static musl, zig cc) | Yes | Yes, `qemu-aarch64` runs it | **TESTED** (qemu; device pending) |
| Syscall interception (svc rewrite → SIGTRAP) | Yes | Yes, guest tests + real dyld | **TESTED** (qemu) |
| BSD syscall layer (files, memory, identity, traps) | Yes | Yes, guest tests + real dyld (open/read/close, issetugid, fstat64, write) | **TESTED** (qemu) |
| Signals (Darwin↔Linux translation, frames, sigreturn) | Yes | Yes, `t_signal` guest test | **TESTED** (qemu) |
| Thread contract (bsdthread_create/register/terminate) | Yes | Yes, `t_thread` guest test (worker runs guest syscalls, join via semaphore) | **TESTED** (qemu) |
| Mach trap numbers | Partial | 42 recovered; -26/-28/-24 exercised by real dyld | **TESTED** (recovery + dyld run; rest unverified) |
| Mach traps / Mach IPC (ports, messages, semaphores, sets) | Yes | Yes, host unit test (19 checks) + `t_mach` guest test | **TESTED** (host + qemu) |
| dyld shared-cache mapping (dyld_v1 3 mappings) | Yes | Yes, kernel maps 0x180000000…; header verified | **TESTED** (qemu) |
| dyld 210 start-up | Yes | Real dyld + real shared cache boot real apps: mount full link-edit + libSystem initializers; launchctl 37-image cache-resident graph | **IN PROGRESS** (dyld cache re-reference + one libSystem-init heap corruption remain) |
| sysctl (202) | Yes | Real libpthread usrstack query + dyld safeboot/boottime through the kernel | **TESTED** (qemu) |
| thread_set_tsd_base (hidden 0x80000000) | Yes | Real libpthread _pthread_set_self through the kernel | **TESTED** (qemu) |
| MIG host_info (both flavors), io_master, clock_service, page_size | Yes | Real libpthread/libSystem RPCs answered (HOST_PRIORITY_INFO from xnu-2422 host.c) | **TESTED** (qemu) |
| task.defs MIG semaphore_create (3418) | Yes | Real libSystem initializer creates its semaphore via MIG | **TESTED** (qemu) |
| psynch mutex (301/302) | Yes | Contended handoff between two real guest threads (t_pthread) | **TESTED** (qemu) |
| psynch cond (303/304/305/312) | Yes | Infinite + timed (ETIMEDOUT) waits, signal wake (t_pthread) | **TESTED** (qemu) |
| psynch rw locks (306/307/308/309) | Yes | Writer + reader passes (t_pthread); generation returns simplified | **TESTED** (qemu, simplified) |
| workq_kernreturn (368) | Stub | Real libdispatch not yet exercised | **IN PROGRESS** |
| launchd-facing Mach messages / bootstrap | No | No | NOT STARTED |
| Mach-O execution on device | No | No | **BLOCKED** (no ARM64 Android hardware) |
| Process/thread model for iOS 7 userspace | No | No | NOT STARTED |
| IOKit compatibility (iOS 7 registry) | No | No | NOT STARTED |
| Framebuffer / SurfaceFlinger bridge | Partial | gfx module: RGBA8888/BGRA8888/RGB565 surfaces, double-buffered framebuffer, stride alignment, bounds-checked pixel ops, pattern, rotation, swap | **TESTED** (host 942-check + aarch64 67-check suites); Android surface path **PASS on the Android emulator**, NOT TESTED on a physical device |
| EAGL / OpenGL ES bridge | Partial | gfx module: EAGL contexts (ES1 refused), sharegroup identity, CAEAGLLayer drawable, renderbufferStorage:fromDrawable, presentRenderbuffer, GLES 2.0 software subset (shaders/rasterizer/textures/FBO/depth/blend) | **TESTED** (host + qemu-aarch64 suites); presentation **PASS on the Android emulator** (`eglSwapBuffers`, 14 of 14 audit checks), NOT TESTED on a physical device |
| IOSurface | Partial | gfx module: create/properties/lock/registry/ID lookup, surface attach (RGBA8888/BGRA8888, 32bpp, one plane) | **TESTED** (host + qemu-aarch64); cross-process transfer NOT STARTED |
| CoreAnimation compositing | Partial | gfx module: layer tree (cycles refused, z-order), anchor-correct 2D transforms, opacity blend, IOSurface contents, compositor into gfx surfaces | **TESTED** (host + qemu-aarch64); render server/animations NOT STARTED |
| Touch input translation | Yes | gfx module: Android touch samples → iOS-style touch events (began/moved/ended/cancelled, up to 16 contacts, tap count, letterboxed coordinate mapping, movement threshold) | **TESTED** (host 340-check + qemu-aarch64 + Android emulator); physical digitizer NOT TESTED |
| SpringBoard to Home Screen | No | No | NOT STARTED |

## Test environment record

| Item | Value |
| --- | --- |
| Host OS | Linux x86_64 sandbox (fwprep is a host utility; Android-specific components untested by design) |
| Python | 3.12.16 |
| cryptography | 44.0.3 |
| git | 2.47.3 |
| Build config | Pure Python, no compilation step |
| Device | N/A (host) — **no ARM64 Android hardware was available; nothing is marked VERIFIED on device grounds** (Milestone 2 host suites: Linux x86_64, g++ 14.2.0) |
| Android emulator | Android emulator 37.3.10.0, `system-images;android-29;default;x86` (Android 10, 32-bit x86), software CPU emulation (no KVM) and SwiftShader GL. Used for the gfx audit APK (graphics and touch). **Emulator evidence only — it is not a device** (see `docs/TEST-REPORT-MILESTONE-8.md`) |
| Permissions | N/A |
| Logs | download.log preserved; JSON artifacts in `docs/reports/` |

## Regression rule

Any change to `fwprep/` must re-run `python -m unittest discover -s tests -t .`
(65 tests), and, when touching identification/decryption/extraction, re-run the
real-firmware pipeline commands in `docs/TEST-REPORT-MILESTONE-1.md` §1.

Any change to `macho/` must re-run `make -C macho test &&
./macho/macho_test macho/fixtures` (57 checks) against real 11D257 fixtures
(`macho/fetch-fixtures.sh`). Numbers quoted in the docs come from
`docs/reports/*.json`; regenerate with `python3 scripts/gen_milestone2_docs.py
docs/reports docs`.
