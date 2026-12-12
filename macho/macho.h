// macho.h — Mach-O loader core for iDroid Legacy (iOS 7.1.2 arm64).
//
// This is a *parser and mapping planner*, not a CPU emulator and not dyld.
// It answers, for a given Mach-O image: what is it, where are its segments,
// what does it depend on, and where do we start executing. Every field comes
// from the file and every length is bounds-checked before use.
//
// ABI reference: <mach-o/loader.h>, <mach-o/fat.h>, <mach-o/arm64/thread_status.h>
// from apple-oss-distributions/xnu (tag xnu-2422.115.4) — the ABI that iOS
// 7.1.2's dyld 210 consumed. Do not replace it with a modern macOS SDK header
// set: the target is iOS 7, not Darwin 24.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).

#ifndef IDROID_MACHO_MACHO_H
#define IDROID_MACHO_MACHO_H

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace idroid {
namespace macho {

// ---- constants (mach-o/loader.h) ----------------------------------------
constexpr uint32_t MH_MAGIC      = 0xFEEDFACE;
constexpr uint32_t MH_MAGIC_64   = 0xFEEDFACF;
constexpr uint32_t FAT_MAGIC     = 0xCAFEBABE;   // big-endian on disk
constexpr uint32_t FAT_CIGAM     = 0xBEBAFECA;

constexpr int32_t  CPU_ARM64     = 0x0100000C;
constexpr int32_t  CPU_ARM64E    = 0x0200000C;
constexpr int32_t  CPU_ARMV7     = 0x0C;
constexpr int32_t  CPU_ARMV7S    = 0x0E;

constexpr uint32_t MH_OBJECT     = 0x1;
constexpr uint32_t MH_EXECUTE    = 0x2;
constexpr uint32_t MH_DYLIB      = 0x6;
constexpr uint32_t MH_DYLINKER   = 0x7;
constexpr uint32_t MH_BUNDLE     = 0x8;

constexpr uint32_t LC_REQ_DYLD   = 0x80000000;
constexpr uint32_t LC_SEGMENT_64 = 0x19;
constexpr uint32_t LC_SYMTAB     = 0x2;
constexpr uint32_t LC_UNIXTHREAD = 0x5;
constexpr uint32_t LC_LOAD_DYLIB = 0xC;
constexpr uint32_t LC_LOAD_WEAK_DYLIB = LC_REQ_DYLD | 0x18;
constexpr uint32_t LC_REEXPORT_DYLIB  = LC_REQ_DYLD | 0x1F;
constexpr uint32_t LC_LOAD_UPWARD_DYLIB = LC_REQ_DYLD | 0x23;
constexpr uint32_t LC_MAIN      = LC_REQ_DYLD | 0x28;
constexpr uint32_t LC_CODE_SIGNATURE = 0x1D;
constexpr uint32_t LC_ENCRYPTION_INFO = 0x21;
constexpr uint32_t LC_ENCRYPTION_INFO_64 = 0x2C;
constexpr uint32_t LC_DYLD_INFO = 0x22;
constexpr uint32_t LC_DYLD_INFO_ONLY = LC_REQ_DYLD | 0x22;
constexpr uint32_t LC_ID_DYLINKER = 0xF;
constexpr uint32_t LC_LOAD_DYLINKER = 0xE;
constexpr uint32_t LC_UUID      = 0x1B;
constexpr uint32_t LC_VERSION_MIN_IPHONEOS = 0x25;

constexpr uint32_t ARM_THREAD_STATE64 = 6;      // arm64 LC_UNIXTHREAD flavour
constexpr uint32_t ARM_THREAD_STATE_COUNT = 68; // u32 words in the state

constexpr uint32_t VM_PROT_NONE  = 0x0;
constexpr uint32_t VM_PROT_READ  = 0x1;
constexpr uint32_t VM_PROT_WRITE = 0x2;
constexpr uint32_t VM_PROT_EXECUTE = 0x4;

// ---- error handling ------------------------------------------------------
// Every failure is reported through `Error`; no partial object is returned and
// no garbage is silently accepted (a wrong parse must never look like success).
struct Error {
    std::string message;
    Error() = default;
    Error(const char* m) : message(m) {}
    Error(std::string m) : message(std::move(m)) {}
    bool ok() const { return message.empty(); }
};

// ---- parsed structures ---------------------------------------------------
struct Section {
    std::string sectname;
    std::string segname;
    uint64_t addr = 0;
    uint64_t size = 0;
    uint32_t offset = 0;     // 0 => section occupies no file bytes
    uint32_t align = 0;
    uint32_t reloff = 0;
    uint32_t nreloc = 0;
    uint32_t flags = 0;
};

struct Segment {
    std::string name;
    uint64_t vmaddr = 0;
    uint64_t vmsize = 0;
    uint64_t fileoff = 0;
    uint64_t filesize = 0;
    uint32_t maxprot = 0;
    uint32_t initprot = 0;
    uint32_t flags = 0;
    std::vector<Section> sections;

    // Derived mapping plan: the guest mapping the loader must create. The
    // linker page-aligns these values, but the loader verifies rather than
    // assumes: it records exactly what it will map.
    uint64_t map_offset = 0;
    uint64_t map_size = 0;
    uint32_t prot = 0;        // PROT_* translation of initprot
};

struct Dylib {
    std::string name;
    uint32_t timestamp = 0;
    uint32_t current_version = 0;
    uint32_t compat_version = 0;
    uint32_t cmd = 0;
    std::string kind;        // "LC_LOAD_DYLIB", ...
};

struct Entry {
    std::string kind;         // "LC_MAIN" | "LC_UNIXTHREAD" | "none"
    uint64_t pc = 0;          // virtual address of the entry point
    uint64_t sp = 0;          // initial stack pointer (LC_UNIXTHREAD), else 0
    uint64_t stacksize = 0;   // LC_MAIN's stack hint
    bool valid = false;
};

struct SymbolTable {
    uint32_t symoff = 0;
    uint32_t nsyms = 0;
    uint32_t stroff = 0;
    uint32_t strsize = 0;
    bool present = false;
};

struct CodeSignature {
    uint32_t dataoff = 0;
    uint32_t datasize = 0;
    bool present = false;
};

struct DyldInfo {
    uint32_t rebase_off = 0, rebase_size = 0;
    uint32_t bind_off = 0, bind_size = 0;
    uint32_t weak_off = 0, weak_size = 0;
    uint32_t lazy_off = 0, lazy_size = 0;
    uint32_t export_off = 0, export_size = 0;
    bool present = false;
};

struct Image {
    uint32_t magic = 0;
    bool is64 = false;
    int32_t cputype = 0;
    uint32_t cpusubtype = 0;
    uint32_t filetype = 0;
    uint32_t ncmds = 0;
    uint32_t sizeofcmds = 0;
    uint32_t flags = 0;
    uint32_t header_size = 0;

    std::vector<Segment> segments;
    std::vector<Dylib> dylibs;
    std::vector<std::string> dylinkers;   // LC_LOAD_DYLINKER / LC_ID_DYLINKER
    Entry entry;
    SymbolTable symtab;
    CodeSignature codesig;
    DyldInfo dyldinfo;
    uint32_t version_min = 0;
    uint32_t encryption_cmd = 0;  // 0 => not encrypted

    const uint8_t* bytes = nullptr;  // points into the caller's buffer
    size_t size = 0;

    bool encrypted() const { return encryption_cmd != 0; }
    bool arm64() const { return cputype == CPU_ARM64; }
    uint64_t text_base() const {
        for (const auto& s : segments) if (s.name == "__TEXT") return s.vmaddr;
        return segments.empty() ? 0 : segments[0].vmaddr;
    }
};

// ---- parsing API --------------------------------------------------------
// All functions take a thin image unless stated otherwise. `parse_fat` and
// `select_arm64_slice` handle universal (fat) files; iOS 7.1.2 system binaries
// are fat (armv7 + arm64) and apps are thin arm64 — both must work.

Error parse_fat(const uint8_t* data, size_t size,
                std::vector<int32_t>* out_cputypes = nullptr,
                std::vector<uint64_t>* out_offsets = nullptr,
                std::vector<uint64_t>* out_sizes = nullptr);

// Returns the arm64 slice of a fat image, or the whole buffer when it is thin.
// `Error` is set when a fat image exists but has no arm64 slice.
Error select_arm64_slice(const uint8_t* data, size_t size,
                         std::vector<uint8_t>* storage,
                         const uint8_t** slice, size_t* slice_size);

// Parses a thin Mach-O image. On success fills `out` and keeps `out->bytes`
// pointing at `data` (no copy). Rejects: wrong magic, non-arm64 CPU, load
// commands that overrun the file, segments whose file data lies outside the
// image, and an entry point outside __TEXT.
Error parse_image(const uint8_t* data, size_t size, Image* out);

// Entry point resolution, kept separate so it can be unit-tested on both
// LC_MAIN and LC_UNIXTHREAD images (the iOS 7.1.2 volume uses both).
Error parse_entry(const uint8_t* data, size_t size, const Image& img, Entry* out);

// Classic symbol table (nlist_64). Returns the symbol names in file order.
Error parse_symbols(const uint8_t* data, size_t size, const Image& img,
                    std::vector<std::string>* names,
                    std::vector<uint64_t>* values = nullptr);

// Section lookup helper (used by the syscall-recovery tool and the loader).
const Section* find_section(const Image& img, const std::string& segname,
                            const std::string& sectname);

// Translates Mach-O protection bits to Linux PROT_* bits.
uint32_t macho_prot_to_linux(uint32_t machprot);

// Human-readable summary, used by the CLI and by tests for diagnostics.
std::string describe(const Image& img);

}  // namespace macho
}  // namespace idroid

#endif  // IDROID_MACHO_MACHO_H
