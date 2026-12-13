# iDroid Legacy

Native ARM64 iOS **7.1.2** compatibility environment for ARM64 Android — a fork
of [tiann/iDroid](https://github.com/tiann/iDroid) retargeted from iOS 27
(iPhone 14) to the historical target **iPhone6,1 (iPhone 5s GSM), build 11D257**.

Target configuration: ARM64/AArch64 · HFS+ root filesystem · xnu-2422 lineage ·
OpenGL ES 2.0/3.0 · Android Surface. The original Apple XNU kernel is *not*
ported; `ikernel` (forked from upstream iDroid's seccomp-based userspace
kernel) provides Darwin interfaces over Android's Linux kernel.

**Status:** Milestones 1–2 (firmware preparation; HFS+/decmpfs reader, Mach-O
loader core, dyld + shared-cache reader, syscall-number recovery) are
**IMPLEMENTED / TESTED / VERIFIED** against the real firmware. Milestones 3–4
(the ikernel core: BSD syscall layer, signals, thread contract, Mach IPC and
the dyld contract) are **IMPLEMENTED and TESTED under `qemu-aarch64`**.
Milestones 5–6: the kernel boots **real iOS 7.1.2 apps through the real
dyld-210 and the real shared cache** (`mount` full link-edit + initializers,
`launchctl` 37-image cache-resident graph), and the **psynch pthread
synchronization family is implemented** (mutex handoff, condition variables,
rw locks) with a contended two-thread guest test passing. The **graphics
milestones** (Framebuffer and Basic Graphics; EAGL Compatibility) are
**IMPLEMENTED and TESTED** as the portable `gfx/` module — framebuffer
(formats/stride/rotation/swap), a GLES 2.0 software subset with a GLSL ES
1.00 interpreter, and the EAGL context/drawable/present model — 942-check
host suite and a 67-check static-aarch64 suite under qemu-aarch64, all
green. The Android Surface bridge (`gfx/gfx_android.cpp`) and the
presentation path (`eglSwapBuffers`) **PASS on the Android emulator**
(Android 10 x86 image, software CPU and software GL: all 14 checks of the
audit APK). They are **NOT TESTED on a physical device** — none was
available. See
[docs/ARCHITECTURE-MILESTONE-5-6.md](docs/ARCHITECTURE-MILESTONE-5-6.md),
[docs/TEST-REPORT-MILESTONE-5-6.md](docs/TEST-REPORT-MILESTONE-5-6.md),
[docs/TEST-REPORT-GRAPHICS.md](docs/TEST-REPORT-GRAPHICS.md) and
[docs/COMPATIBILITY-MATRIX.md](docs/COMPATIBILITY-MATRIX.md). **Milestone 7**
(IOSurface subset + CoreAnimation compositing — the repository defines no
official M7 text, so the COMPATIBILITY-MATRIX order is used) is
**IMPLEMENTED and TESTED** with a 100-check suite plus aarch64 coverage;
see [docs/TEST-REPORT-MILESTONE-7.md](docs/TEST-REPORT-MILESTONE-7.md).
**Milestone 8** (touch input translation, again by the COMPATIBILITY-MATRIX
order) is **IMPLEMENTED and TESTED** with a 340-check host suite, 21
qemu-aarch64 checks and a PASS of the audit APK's touch items on the
Android emulator; it is NOT TESTED on a physical device. See
[docs/TEST-REPORT-MILESTONE-8.md](docs/TEST-REPORT-MILESTONE-8.md).

## What is proven so far (all against the real 11D257 IPSW)

1. **Download** of `iPhone6,1_7.1.2_11D257_Restore.ipsw` (1,541,699,106 B) from
   Apple's official CDN with sha256/sha1/md5 verified against ipsw.me metadata.
2. **Identification** of the root filesystem from the BuildManifest
   (`Manifest.OS` → `058-4438-009.dmg`, 1,465,254,400 B) — the brief's candidate
   DMG confirmed against the archive, plus kernel cache and ramdisks.
3. **Decryption**: the root filesystem is an Apple `encrcdsa` v2 container
   (AES-128-CBC, 512-byte chunks, IV = HMAC-SHA1 per chunk). The 72-hex key
   quoted in the project brief is the 36-byte AES-128+HMAC-SHA1 keypair and is
   **empirically VERIFIED** against the real image (UDIF `koly` trailer
   validates at the expected offset). Full 1,465,131,618-byte decrypt succeeds.
4. **Extraction** of the Apple_HFSX partition (4,268,432 sectors, 8,340 chunks)
   → a valid HFSX volume (HX, v5, 4096-byte blocks, **49,142 files / 21,702
   folders**, journaled).

5. **The rootfs is decmpfs-compressed**: 41,947 of 49,142 files (86 %) are
   compressed — 37,816 inline (type 3) and 4,131 with a 64 KiB block table in
   the resource fork (type 4). The reader expands **all 41,947 to exactly the
   size in their `com.apple.decmpfs` header** (0 mismatches), which is what made
   the Milestone 2 measurements possible.
6. **Mach-O inventory**: 780 images (461 FAT armv7+arm64, 319 thin arm64),
   303 executables (all `LC_MAIN`), one `dyld` (`LC_UNIXTHREAD`), 0 encrypted,
   780 code-signed. Evidence: [docs/MACHO-SURVEY-11D257.md](docs/MACHO-SURVEY-11D257.md).
7. **The shared cache is where the system libraries live**: 702 images, 3
   mappings, base 0x120000000. `libsystem_kernel.dylib` (131,072 B) was
   extracted from it and scanned: 400 `svc #0x80` sites, 399 resolved, 337 BSD
   numbers (plain 1…455, **not** the x86_64-style 0x2000000+n) and 42 negative
   mach traps. Evidence: [docs/SYSCALLS-11D257.md](docs/SYSCALLS-11D257.md).

Evidence with reproduction commands:
[docs/TEST-REPORT-MILESTONE-1.md](docs/TEST-REPORT-MILESTONE-1.md) and
[docs/TEST-REPORT-MILESTONE-2.md](docs/TEST-REPORT-MILESTONE-2.md).
Architecture: [docs/ARCHITECTURE-MILESTONE-2.md](docs/ARCHITECTURE-MILESTONE-2.md).

## Repository layout

```
fwprep/    Milestone 1+2 utility (Python): download → identify → decrypt → extract,
           plus HFS+/decmpfs reading, Mach-O survey, syscall recovery
macho/     Milestone 2 loader core (C++17): parse/validate/map/entry + CLI + tests
ikernel/   Milestones 3–6 kernel (ARM64 musl): BSD layer, signals, Mach IPC,
           dyld/shared-cache boot, psynch; guest test programs
gfx/       Graphics milestones: framebuffer, GLES 2.0 software subset,
           EAGL compatibility, Android bridge (PASS on emulator) and touch
           input translation + tests; gfx/android holds the audit APK
scripts/   evidence generators (docs tables come from the JSON reports)
docs/      architecture docs, survey and syscall tables, test reports, matrix,
           JSON evidence under docs/reports/
```

Upstream architecture is preserved conceptually (`ikernel` = seccomp trap layer
+ Mach IPC + BSD layer); no upstream code has been vendored yet — that is a
Milestone 2 decision (see [docs/ARM64-EXECUTION-ARCHITECTURE.md](docs/ARM64-EXECUTION-ARCHITECTURE.md) §5).

## Quick start

```sh
pip install -r fwprep/requirements.txt

# lookup + download (resumable, checksum-verified) + identify
python -m fwprep.cli lookup
python -m fwprep.cli download --cache-dir ./cache
python -m fwprep.cli identify --cache-dir ./cache

# decrypt (validated; wrong keys fail loudly) + extract the HFS+ volume
python -m fwprep.cli decrypt --cache-dir ./cache \
    --key ff95d392a307dfd6bb4f6d9ad4ef5db2ab50e015cee5366b5195090a1b4f4c84a86f30f5 \
    --out rootfs-decrypted.dmg
python -m fwprep.cli extract --dmg rootfs-decrypted.dmg --out rootfs-hfs.img

# tests (65 unit tests, synthetic fixtures only, no Apple firmware needed)
cd fwprep && python -m unittest discover -s tests -t .

# Milestone 2: whole-volume validation, Mach-O survey, syscall recovery
python3 -m fwprep.cli hfs-verify --img rootfs-hfs.img
python3 -m fwprep.cli macho-survey --img rootfs-hfs.img --report survey.json
python3 -m fwprep.cli syscalls --img rootfs-hfs.img \
    --master xnu-2422.115.4/bsd/kern/syscalls.master --report syscalls.json

# Milestone 2: loader core, built and tested against real iOS 7.1.2 binaries
./macho/fetch-fixtures.sh rootfs-hfs.img      # extracts 3 real binaries (not committed)
make -C macho test && ./macho/macho_test macho/fixtures
./macho/macho_tool map macho/fixtures/SpringBoard
```

## Reference projects (all inspected, records in docs/REPOSITORY-INSPECTION.md)

- [tiann/iDroid](https://github.com/tiann/iDroid) — primary codebase (GPL-3.0)
- [blake-lucas/LightTouch](https://github.com/blake-lucas/LightTouch) — legacy iOS on QEMU; source of the vfdecrypt/encrcdsa algorithm reference (GPL-2.0+)
- [klugklugtg/qemu-ios](https://github.com/klugklugtg/qemu-ios) — UDIF/DMG parser reference (qemu block/dmg.c)
- [KlugKlugTG/Un1box](https://github.com/KlugKlugTG/Un1box), [KlugKlugTG/HyperHLE-Reborn](https://github.com/KlugKlugTG/HyperHLE-Reborn) — additional references
- [darlinghq/darling](https://github.com/darlinghq/darling), [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) (tag `xnu-2422.115.4` — note: **no xnu-2423.\* is publicly distributed**; verified via `git ls-remote`)

## License

To be decided by the repository owner (recommendation: GPL-3.0 to match
upstream iDroid; see docs/ARM64-EXECUTION-ARCHITECTURE.md §5). This
repository contains no Apple firmware and no Apple code; firmware is
downloaded from Apple's own servers by the user's explicit action.
