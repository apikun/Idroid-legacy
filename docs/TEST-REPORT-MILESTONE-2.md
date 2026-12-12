# Milestone 2 Test Report — Mach-O loader, dyld and syscall recovery

**Verdict:** the Milestone 2 *host-side* deliverables are **IMPLEMENTED /
TESTED**. Nothing is **VERIFIED**: no ARM64 Android device was available, so no
iOS 7.1.2 instruction has been executed and the seccomp trap path has never run.
Device-dependent items are listed as **BLOCKED** in §6 with the exact commands
that will unblock them.

## 1. Test environment

| Item | Value |
| --- | --- |
| Host OS | Linux x86_64 (sandbox), Debian toolchain |
| Python | 3.12.16 |
| cryptography | 44.0.3 |
| C++ compiler | g++ 14.2.0 (`-std=c++17 -O2 -Wall -Wextra -Werror -fno-exceptions`) |
| git | 2.47.3 |
| Device | **none** — no ARM64 Android hardware, no emulator used |
| Firmware | iPhone6,1 7.1.2 11D257 (sha256/sha1/md5 verified against ipsw.me) |
| Rootfs | `rootfs-hfs.img`, HFSX, 4096-byte blocks, 49,142 files |
| Logs | `docs/reports/logs/*.log`, `docs/reports/*.json` |

## 2. Test suites

### 2.1 Python unit tests (`fwprep/tests/`)

```
$ cd fwprep && python3 -m unittest discover -s tests -t .
Ran 65 tests in 0.550s
OK
```

| Suite | Tests | What it proves |
| --- | --- | --- |
| Milestone 1 (unchanged) | 30 | download/identify/decrypt/extract behaviour with synthetic fixtures |
| `test_milestone2.TestHfsStructures` | 7 | fork, catalog key, B-tree record slicing, empty B-tree |
| `test_milestone2.TestDecmpfs` | 6 | type-3 inline (zlib and 0xFF-raw), type-4 block table (zlib and 0xFF-raw), rejection of a bad table offset and of a non-zlib block |
| `test_milestone2.TestMachoParser` | 14 | header/entry, FAT slicing, no-arm64 fat, endianness, truncated/bad magic/wrong CPU/oversized `sizeofcmds`/segment-outside-file/entry-outside-`__TEXT`, symbols, `LC_DYLD_INFO` bounds |
| `test_milestone2.TestSyscalls` | 8 | `movn`/`movz` (32/64-bit, shift 16), tracker resolution and invalidation, `svc #0x80` encoding, classification |

### 2.2 C++ loader core (`macho/`), against real firmware

```
$ ./macho/fetch-fixtures.sh /home/z/my-project/work/rootfs-hfs.img
wrote macho/fixtures/dyld (482352 bytes) [decmpfs type 4]
wrote macho/fixtures/SpringBoard (5332672 bytes) [decmpfs type 4]
wrote macho/fixtures/Preferences (853904 bytes) [decmpfs type 4]
$ make -C macho test
$ ./macho/macho_test macho/fixtures
57 checks, 0 failures
```

| Test | Checks | Expected | Actual | Result |
| --- | --- | --- | --- | --- |
| FAT selection | 6 | dyld is FAT with armv7+arm64 slices, arm64 slice selected | 236,592 B arm64 slice, armv7 slice refused | PASS |
| dyld header | 9 | MH_DYLINKER, 3 segments, 0 dylibs, `LC_UNIXTHREAD`, pc = `__TEXT+0x1010`, 929 symbols, unencrypted, code signature | all as expected | PASS |
| dyld mapping | 3 | 3 segments mapped at 0x120000000/0x120028000/0x120060000, entry bytes equal file bytes | matches | PASS |
| SpringBoard | 13 | MH_EXECUTE, `LC_MAIN` entry `__TEXT+20068`, 104 dylibs, 2,008 symbols, dyld info, bind + export streams, absolute install names | all as expected | PASS |
| Preferences | 4 | thin arm64 853,904 B, `LC_MAIN` `__TEXT+19040` | as expected | PASS |
| Rejections | 8 | truncated image, bad magic, oversized `sizeofcmds`, segment fileoff outside image, armv7 slice | each rejected with `Error` | PASS |
| `LC_UNIXTHREAD` layout | 2 | hand-decoded pc equals loader pc | 0x120001010 | PASS |
| Protection mapping | 4 | Mach prot → PROT_* | correct | PASS |
| Section lookup | 4 | `__TEXT,__text` found, unknown returns null | as expected | PASS |

### 2.3 Mapping and entry verification (real binaries, host mmap)

```
$ ./macho/macho_tool map macho/fixtures/dyld
mapped __TEXT    at 0x120000000 size 0x28000
mapped __DATA    at 0x120028000 size 0x4000
mapped __LINKEDIT at 0x120060000 size 0xdc30
entry pc=0x120001010 (__TEXT+0x1010) bytes match the file

$ ./macho/macho_tool map macho/fixtures/SpringBoard
reserved __PAGEZERO at 0x0 size 0x100000000 (guard, not mapped)
mapped __TEXT     at 0x100000000 size 0x394000
mapped __DATA     at 0x100394000 size 0x13c000
mapped __LINKEDIT at 0x1004d4000 size 0x45ec0
entry pc=0x100004e64 (__TEXT+0x4e64) bytes match the file

$ ./macho/macho_tool map macho/fixtures/Preferences
reserved __PAGEZERO at 0x0 size 0x100000000 (guard, not mapped)
mapped __TEXT     at 0x100000000 size 0x90000
mapped __DATA     at 0x100090000 size 0x2c000
mapped __LINKEDIT at 0x1000bc000 size 0x14790
entry pc=0x100004a60 (__TEXT+0x4a60) bytes match the file
```

Note what this test does *not* do: it maps and compares bytes; it does not
execute arm64 code, so it says nothing about whether the image would run.

### 2.4 Whole-volume HFS+/decmpfs validation

```
$ python3 -m fwprep.cli hfs-verify --img rootfs-hfs.img --report docs/reports/hfs-verify-11D257.json
files 49142, compressed 41947, types {'3': 37816, '4': 4131}, failures 0
```

* 49,142 files read; 41,947 are decmpfs-compressed (37,816 inline type 3 +
  4,131 block-table type 4).
* **Every one of the 41,947 expands to exactly the size declared in its
  `com.apple.decmpfs` header** — 0 mismatches, 0 exceptions.
* The volume header's file/folder counts (49,142 / 21,702) match the catalog
  index exactly.

This is the acceptance test for the reader: an 86 %-compressed rootfs is read
completely, and a silent decompression bug would show up as a size mismatch.

### 2.5 Mach-O inventory (real volume)

```
$ python3 -m fwprep.cli macho-survey --img rootfs-hfs.img --report docs/reports/macho-survey-11D257.json
```

780 Mach-O images, 0 parse errors, 0 read errors. See
`docs/MACHO-SURVEY-11D257.md` (generated from the JSON).

| Check | Expected | Actual | Result |
| --- | --- | --- | --- |
| every Mach-O image parses | 0 errors | 0 errors | PASS |
| entry mechanisms | both forms present | 303 `LC_MAIN`, 1 `LC_UNIXTHREAD` | PASS |
| encrypted images | none expected (rootfs is decrypted) | 0 | PASS |
| code signatures present | all | 780 / 780 | PASS |

### 2.6 Syscall recovery (real firmware)

```
$ python3 -m fwprep.cli syscalls --img rootfs-hfs.img \
    --master xnu-2422.115.4/bsd/kern/syscalls.master \
    --report docs/reports/syscalls-11D257.json
dylib /usr/lib/system/libsystem_kernel.dylib: 131072 bytes, 400 svc sites, 399 resolved, 1 unresolved
BSD numbers: 337 distinct (max 455)
mach traps: [-89, -62, -61, ...]
```

| Check | Expected | Actual | Result |
| --- | --- | --- | --- |
| `svc #0x80` sites found | >0 | 400 | PASS |
| sites resolved | high | 399 / 400 (1 reported unresolved) | PASS |
| BSD numbers | plain small numbers, no `0x2000000` base | 337 distinct, 1…455 | PASS |
| mach traps | negative | 42 distinct, −3…−89 | PASS |
| names vs public master | partial | 251 named, 86 on `nosys` slots | PASS (corroboration only) |
| the `-3` w16 form | sign-extended trap | recognised | PASS |

## 3. Status after Milestone 2

| Item | State | Evidence |
| --- | --- | --- |
| HFS+ reader (catalog, extents, attributes) | IMPLEMENTED / TESTED | §2.4 |
| decmpfs type 3 and type 4 expansion | IMPLEMENTED / TESTED | §2.4 |
| Mach-O parser (fat + thin, arm64) | IMPLEMENTED / TESTED | §2.2 |
| Segment mapping plan and entry resolution | IMPLEMENTED / TESTED (host) | §2.3 |
| dyld shared-cache reader (702 images) | IMPLEMENTED / TESTED | §2.6, `docs/reports` |
| Syscall/mach-trap number recovery | IMPLEMENTED / TESTED | §2.6 |
| dyld 210 start-up on device | NOT STARTED | — |
| seccomp `RET_TRAP` + `TSYNC` feasibility | **BLOCKED** | no device |
| Mach IPC, signals, threads | NOT STARTED | design only |

## 4. Regression rule

Any change under `fwprep/`, `macho/` or `scripts/` must re-run:

```sh
cd fwprep && python3 -m unittest discover -s tests -t .
make -C macho test && ./macho/macho_test macho/fixtures
python3 -m fwprep.cli hfs-verify --img rootfs-hfs.img
python3 -m fwprep.cli macho-survey --img rootfs-hfs.img --report /tmp/survey.json
python3 -m fwprep.cli syscalls --img rootfs-hfs.img --report /tmp/syscalls.json
```

and, when any of those numbers change, regenerate the docs:

```sh
python3 scripts/gen_milestone2_docs.py docs/reports docs
```

## 5. What each test does not prove

* The loader parses and maps; it does not rebase, bind or slide. A Mach-O
  image has never been started.
* The syscall table is recovered from `libsystem_kernel` only; the kernelcache
  was not decrypted (no kernel keys), so mach traps used only by other dylibs
  are not covered.
* The shared-cache reader extracts images; it does not validate dyld's slide
  info or the cache's code signature.

## 6. BLOCKED items and the commands that will unblock them

| Item | Blocker | Unblocking step |
| --- | --- | --- |
| seccomp trap path | no Android device | compile `tests/probe_seccomp.c` for arm64 Android; require `SECCOMP_SET_MODE_FILTER` + `TSYNC` to succeed and a deliberate `SECCOMP_RET_TRAP` to deliver SIGSYS with `si_errno == SIGSYS` |
| dyld 210 start-up | no device, no trap path | run the loader's plan on device, break at 0x120001010, record dyld's first mmap |
| shared-cache slide | no device | observe dyld's `dyld__start` behaviour with the cache mapped |
| Mach IPC / signals | depends on the trap path | after the trap path, port `kernel/ipc.cpp` design and test with a two-process `mach_msg` round trip |

A device is also required to measure `SECCOMP_RET_TRAP` latency and to decide
between trap-based and user-notification-based interception; the decision is
recorded as open in `docs/ARCHITECTURE-MILESTONE-2.md` §4.2.
