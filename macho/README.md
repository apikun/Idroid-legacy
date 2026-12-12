# macho — Mach-O loader core for iDroid Legacy

Parses, validates and maps **iOS 7.1.2 arm64 Mach-O images** as data, and
resolves their entry points. This is the Milestone 2 loader core that will be
compiled into `ikernel`; it is deliberately host-buildable so its behaviour can
be tested against real firmware on any little-endian machine.

It is **not** dyld, **not** a rebase/binder and **not** a CPU emulator.

## What it does

| Function | Purpose |
| --- | --- |
| `parse_fat` | validates a universal (FAT) wrapper and its slices |
| `select_arm64_slice` | picks the arm64 slice of a FAT image (dyld is FAT armv7+arm64) |
| `parse_image` | parses a thin Mach-O: header, segments, sections, dylibs, symtab, code signature, dyld info, entry |
| `parse_entry` | resolves `LC_MAIN` (file offset → pc) or `LC_UNIXTHREAD` (`ARM_THREAD_STATE64`, pc at body offset 264) |
| `parse_symbols` | reads the classic `nlist_64` symbol table |
| `macho_prot_to_linux` | translates Mach-O protection bits to `PROT_*` |
| `describe` | human-readable summary |

Every length is bounds-checked against the file; a failed parse returns an
`Error` and never a partially filled object. Rejections that are tested:
truncated image, wrong magic, non-arm64 CPU, oversized `sizeofcmds`, a load
command overrunning `sizeofcmds`, segment/section file data outside the image,
symbol/string table outside the image, code-signature blob outside the image,
entry point outside `__TEXT`, `LC_UNIXTHREAD` with a foreign flavour or word
count.

## Building and testing

```sh
make -C macho test
./macho/macho_test macho/fixtures
```

The tests need three real iOS 7.1.2 binaries, which are **Apple firmware and
are never committed**. Extract them from a locally decrypted rootfs:

```sh
./macho/fetch-fixtures.sh /path/to/rootfs-hfs.img
```

That requires the Milestone 1 artefact (`fwprep decrypt` + `extract`). The
script refuses to run without it; there is no synthetic fallback, because the
point of these tests is the real ABI.

## CLI

```sh
./macho/macho_tool info  macho/fixtures/dyld macho/fixtures/SpringBoard
./macho/macho_tool map   macho/fixtures/SpringBoard
./macho/macho_tool symbols macho/fixtures/SpringBoard
```

`map` mmaps each segment at its stated `vmaddr` in the host process and checks
that the entry bytes equal the file bytes. `__PAGEZERO` (a 4 GiB guard region at
address 0) is reserved as a guard and not mapped — Linux refuses to map page 0,
and Android will too. No arm64 code is executed by this tool.

## Measured facts this loader is built on

* 780 Mach-O images on the 11D257 rootfs: 461 FAT, 319 thin arm64.
* Entry mechanisms: 303 `LC_MAIN`, 1 `LC_UNIXTHREAD` (dyld), 476 none.
* 0 images are encrypted; 780 carry a code signature.
* `dyld`: FAT, MH_DYLINKER, `LC_UNIXTHREAD` → pc `__TEXT+0x1010`, 929 symbols.
* Inside the shared cache, segment/section file offsets refer to the *original
  file layout*; use `section.addr - image.address` instead.

See `docs/ARCHITECTURE-MILESTONE-2.md` §2 and `docs/MACHO-SURVEY-11D257.md`.

## Status

IMPLEMENTED / TESTED on host (57 checks, 0 failures) against real 11D257
binaries. Not VERIFIED: nothing has been executed on an ARM64 Android device.

## Licence

GPL-3.0, to match upstream [tiann/iDroid](https://github.com/tiann/iDroid).
