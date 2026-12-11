# iDroid Legacy

Native ARM64 iOS **7.1.2** compatibility environment for ARM64 Android — a fork
of [tiann/iDroid](https://github.com/tiann/iDroid) retargeted from iOS 27
(iPhone 14) to the historical target **iPhone6,1 (iPhone 5s GSM), build 11D257**.

Target configuration: ARM64/AArch64 · HFS+ root filesystem · xnu-2422 lineage ·
OpenGL ES 2.0/3.0 · Android Surface. The original Apple XNU kernel is *not*
ported; `ikernel` (forked from upstream iDroid's seccomp-based userspace
kernel) provides Darwin interfaces over Android's Linux kernel.

**Status:** Milestone 1 (firmware preparation) is **IMPLEMENTED / TESTED /
VERIFIED** against the real firmware. Everything else is not started.
Honest statuses: [docs/COMPATIBILITY-MATRIX.md](docs/COMPATIBILITY-MATRIX.md).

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

Evidence with reproduction commands: [docs/TEST-REPORT-MILESTONE-1.md](docs/TEST-REPORT-MILESTONE-1.md).

## Repository layout

```
fwprep/    Milestone 1 utility (Python): download → identify → decrypt → extract → verify
docs/      inspection records, architecture comparison, ARM64 architecture draft,
           milestone report, test report, compatibility matrix, JSON evidence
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

# tests (synthetic fixtures only, no Apple firmware needed)
cd fwprep && python -m unittest discover -s tests -t .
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
