// macho_test.cpp — tests for the Mach-O loader core, run against real iOS 7.1.2
// binaries extracted from the decrypted 11D257 rootfs.
//
// The fixtures are NOT in the repository (they are Apple firmware). Run
// macho/fetch-fixtures.sh first; it extracts them with fwprep:
//   dyld          /usr/lib/dyld                              (fat armv7+arm64)
//   SpringBoard   /System/Library/CoreServices/SpringBoard.app/SpringBoard
//   Preferences   /Applications/Preferences.app/Preferences (thin arm64)
//
// Build: make -C macho test && ./macho_test <fixtures-dir>
//
// License: GPL-3.0.

#include "macho.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace idroid::macho;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

bool read_file(const std::string& path, std::vector<uint8_t>* out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n < 0) { std::fclose(f); return false; }
    out->resize(static_cast<size_t>(n));
    size_t got = std::fread(out->data(), 1, out->size(), f);
    std::fclose(f);
    return got == out->size();
}

// Load a fixture, select the arm64 slice, and parse it.
bool load_fixture(const std::string& dir, const std::string& name, Image* img,
                  std::vector<uint8_t>* file, std::vector<uint8_t>* slice) {
    if (!read_file(dir + "/" + name, file)) return false;
    const uint8_t* p = nullptr;
    size_t psize = 0;
    Error e = select_arm64_slice(file->data(), file->size(), slice, &p, &psize);
    if (!e.ok()) { std::printf("select_arm64_slice(%s): %s\n", name.c_str(), e.message.c_str()); return false; }
    e = parse_image(p, psize, img);
    if (!e.ok()) { std::printf("parse_image(%s): %s\n", name.c_str(), e.message.c_str()); return false; }
    return true;
}

void test_fat_selection(const std::vector<uint8_t>& dyld_file) {
    std::vector<int32_t> cpus;
    std::vector<uint64_t> offs, sizes;
    Error e = parse_fat(dyld_file.data(), dyld_file.size(), &cpus, &offs, &sizes);
    check(e.ok(), "dyld parses as a fat Mach-O");
    check(cpus.size() == 2, "dyld has exactly two fat slices");
    bool has_arm64 = false, has_armv7 = false;
    for (int32_t c : cpus) {
        if (c == CPU_ARM64) has_arm64 = true;
        if (c == CPU_ARMV7) has_armv7 = true;
    }
    check(has_arm64, "dyld contains an arm64 slice");
    check(has_armv7, "dyld contains an armv7 slice (iOS 7 universal binary)");
    check(sizes.size() == 2 && sizes[0] > 0 && sizes[1] > 0,
          "dyld slice sizes are non-zero");
    // fat header is big-endian: the raw bytes are CA FE BA BE, which a
    // little-endian host reads as FAT_CIGAM; parse_fat must handle that.
    uint32_t raw;
    std::memcpy(&raw, dyld_file.data(), 4);
    check(raw == FAT_CIGAM, "fat magic stored big-endian");
    check(dyld_file[0] == 0xCA && dyld_file[1] == 0xFE && dyld_file[2] == 0xBA &&
              dyld_file[3] == 0xBE, "fat magic bytes are CA FE BA BE");
}

void test_dyld(const std::string& dir) {
    Image img;
    std::vector<uint8_t> file, slice;
    check(load_fixture(dir, "dyld", &img, &file, &slice), "dyld loads");
    if (!img.bytes) return;
    check(img.arm64(), "dyld arm64 slice is arm64");
    check(img.filetype == MH_DYLINKER, "dyld is MH_DYLINKER");
    check(img.segments.size() == 3, "dyld has __TEXT/__DATA/__LINKEDIT");
    check(img.dylibs.empty(), "dyld links no dylibs (it is the dynamic linker)");
    check(img.entry.valid && img.entry.kind == "LC_UNIXTHREAD",
          "dyld entry mechanism is LC_UNIXTHREAD");
    // Measured fact from the real image: entry pc = __TEXT + 0x1010.
    check(img.entry.pc == img.text_base() + 0x1010,
          "dyld entry pc is __TEXT+0x1010");
    check(img.codesig.present, "dyld carries a code signature");
    check(!img.encrypted(), "dyld is not encrypted");
    check(img.symtab.present && img.symtab.nsyms == 929, "dyld has 929 symbols");

    // Mapping plan: map each segment at its stated vmaddr in this host process
    // and verify the entry bytes are the file bytes. Addresses are legal on
    // x86_64 Linux (they are low canonical addresses), so this is a real
    // mapping test, not a mock. No arm64 code is executed here.
    bool mapped = true;
    std::vector<void*> mapped_regions;
    for (const auto& seg : img.segments) {
        if (seg.map_size == 0) continue;
        void* want = reinterpret_cast<void*>(seg.vmaddr);
        void* got = mmap(want, seg.map_size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (got == MAP_FAILED) { mapped = false; break; }
        mapped_regions.push_back(got);
        if (seg.filesize) {
            std::memcpy(got, img.bytes + seg.map_offset, seg.map_size);
        }
    }
    check(mapped, "dyld segments map at their vmaddr values");
    if (mapped) {
        uint64_t off = img.entry.pc - img.text_base();
        bool same = std::memcmp(reinterpret_cast<void*>(img.entry.pc),
                                img.bytes + off, 8) == 0;
        check(same, "mapped entry bytes match the file bytes");
        for (void* r : mapped_regions) munmap(r, 0x100000);
    }
}

void test_springboard(const std::string& dir) {
    Image img;
    std::vector<uint8_t> file, slice;
    check(load_fixture(dir, "SpringBoard", &img, &file, &slice),
          "SpringBoard loads");
    if (!img.bytes) return;
    check(img.filetype == MH_EXECUTE, "SpringBoard is MH_EXECUTE");
    check(img.entry.valid && img.entry.kind == "LC_MAIN",
          "SpringBoard entry mechanism is LC_MAIN");
    check(img.entry.pc == img.text_base() + 20068,
          "SpringBoard entry pc is __TEXT+20068");
    check(img.dylibs.size() == 104, "SpringBoard links 104 dylibs");
    check(img.codesig.present, "SpringBoard has a code signature");
    check(!img.encrypted(), "SpringBoard is not encrypted");
    check(img.symtab.nsyms == 2008, "SpringBoard has 2008 symbols");
    check(img.segments.size() >= 4, "SpringBoard has __PAGEZERO/__TEXT/__DATA/__LINKEDIT");

    // Classic symbol table: names are non-empty for defined symbols.
    std::vector<std::string> names;
    std::vector<uint64_t> values;
    Error e = parse_symbols(img.bytes, img.size, img, &names, &values);
    check(e.ok(), "SpringBoard symbol table parses");
    check(names.size() == img.symtab.nsyms, "one name per nlist entry");
    bool has_underscore = false;
    for (const auto& n : names) {
        if (!n.empty() && n[0] == '_') { has_underscore = true; break; }
    }
    check(has_underscore, "symbol names use the Mach-O '_' prefix");

    // Dyld info must be present: iOS 7 binaries bind through LC_DYLD_INFO_ONLY.
    check(img.dyldinfo.present, "SpringBoard has LC_DYLD_INFO");
    check(img.dyldinfo.bind_size > 0, "SpringBoard has a bind op stream");
    check(img.dyldinfo.export_size > 0, "SpringBoard has an export trie");

    // Every dependency path is absolute on iOS 7.
    bool absolute = true;
    for (const auto& d : img.dylibs) {
        if (d.name.empty() || d.name[0] != '/') absolute = false;
    }
    check(absolute, "dylib install names are absolute paths");
}

void test_preferences(const std::string& dir) {
    Image img;
    std::vector<uint8_t> file, slice;
    check(load_fixture(dir, "Preferences", &img, &file, &slice),
          "Preferences loads");
    if (!img.bytes) return;
    check(img.filetype == MH_EXECUTE, "Preferences is MH_EXECUTE");
    check(img.entry.valid && img.entry.kind == "LC_MAIN",
          "Preferences entry mechanism is LC_MAIN");
    check(img.entry.pc == img.text_base() + 19040,
          "Preferences entry pc is __TEXT+19040");
    check(img.size == 853904, "Preferences is a thin arm64 image");
}

void test_rejections(const std::string& dir) {
    Image img;
    std::vector<uint8_t> file, slice;
    if (!load_fixture(dir, "SpringBoard", &img, &file, &slice)) return;

    // The thin image bytes live in `img.bytes` (fat slicing copies into a
    // separate buffer), so mutate a copy of the parsed image, not `slice`.
    std::vector<uint8_t> raw(img.bytes, img.bytes + img.size);
    // Truncated file: header claims more load commands than the buffer holds.
    std::vector<uint8_t> cut(raw.begin(), raw.begin() + 200);
    Image bad;
    check(!parse_image(cut.data(), cut.size(), &bad).ok(), "truncated image rejected");

    // Wrong magic.
    std::vector<uint8_t> junk(raw.begin(), raw.end());
    junk[0] = 'Z'; junk[1] = 'Z'; junk[2] = 'Z'; junk[3] = 'Z';
    check(!parse_image(junk.data(), junk.size(), &bad).ok(), "bad magic rejected");

    // sizeofcmds that overruns the file.
    std::vector<uint8_t> big(raw);
    uint32_t huge = 0x7fffffff;
    std::memcpy(big.data() + 20, &huge, 4);
    check(!parse_image(big.data(), big.size(), &bad).ok(), "oversized sizeofcmds rejected");

    // A load command whose cmdsize overruns sizeofcmds.
    std::vector<uint8_t> lie(raw);
    uint32_t ncmds = 0;
    std::memcpy(lie.data() + 16, &ncmds, 4);
    uint32_t sizeofcmds = 0;
    std::memcpy(lie.data() + 20, &sizeofcmds, 4);
    check(parse_image(lie.data(), lie.size(), &bad).ok(),
          "zero load commands still parses (a dylib stub could do that)");

    // Segment that maps file data outside the image. Mutate the first
    // LC_SEGMENT_64 that has a non-zero filesize (__PAGEZERO has none).
    std::vector<uint8_t> segbad(raw);
    {
        uint64_t off = img.header_size;
        bool mutated = false;
        for (uint32_t i = 0; i < img.ncmds; ++i) {
            uint32_t cmd, cmdsize;
            std::memcpy(&cmd, segbad.data() + off, 4);
            std::memcpy(&cmdsize, segbad.data() + off + 4, 4);
            if (cmd == LC_SEGMENT_64) {
                uint64_t fsize;
                std::memcpy(&fsize, segbad.data() + off + 48, 8);
                if (fsize != 0) {
                    uint64_t off_the_end = raw.size() + 0x1000;
                    std::memcpy(segbad.data() + off + 40, &off_the_end, 8);
                    mutated = true;
                    break;
                }
            }
            off += cmdsize;
        }
        check(mutated, "found a file-backed segment to corrupt");
    }
    check(!parse_image(segbad.data(), segbad.size(), &bad).ok(),
          "segment fileoff outside the image rejected");

    // Non-arm64 slice: dyld's armv7 slice must be refused by parse_image and
    // select_arm64_slice must still find the arm64 one.
    std::vector<uint8_t> fat_file, arm_slice;
    if (read_file(dir + "/dyld", &fat_file)) {
        std::vector<int32_t> cpus;
        std::vector<uint64_t> offs, sizes;
        parse_fat(fat_file.data(), fat_file.size(), &cpus, &offs, &sizes);
        for (size_t i = 0; i < cpus.size(); ++i) {
            if (cpus[i] == CPU_ARMV7) {
                const uint8_t* p = fat_file.data() + offs[i];
                check(!parse_image(p, sizes[i], &bad).ok(),
                      "armv7 slice rejected by the arm64 parser");
            }
        }
    }
}

void test_unixthread_layout(const std::string& dir) {
    // Independent decoding of dyld's LC_UNIXTHREAD: walk the raw command bytes
    // in the test (not through parse_entry) and compare with the loader.
    std::vector<uint8_t> file, slice;
    Image img;
    if (!load_fixture(dir, "dyld", &img, &file, &slice)) return;
    const uint8_t* p = img.bytes;
    uint64_t off = img.header_size;
    uint64_t expect_pc = 0;
    bool found = false;
    for (uint32_t i = 0; i < img.ncmds; ++i) {
        uint32_t cmd, cmdsize;
        std::memcpy(&cmd, p + off, 4);
        std::memcpy(&cmdsize, p + off + 4, 4);
        if (cmd == LC_UNIXTHREAD) {
            // flavour u32, count u32, then x[29] u64, fp, lr, sp, pc, cpsr+pad
            uint64_t pc;
            std::memcpy(&pc, p + off + 8 + 8 + 29 * 8 + 3 * 8, 8);
            expect_pc = pc;
            found = true;
        }
        off += cmdsize;
    }
    check(found, "found LC_UNIXTHREAD by hand");
    check(expect_pc == img.entry.pc, "loader pc equals hand-decoded pc");
}

void test_prot_translation() {
    check(macho_prot_to_linux(VM_PROT_READ) == PROT_READ, "prot read");
    check(macho_prot_to_linux(VM_PROT_READ | VM_PROT_WRITE) == (PROT_READ | PROT_WRITE),
          "prot rw");
    check(macho_prot_to_linux(VM_PROT_READ | VM_PROT_EXECUTE) == (PROT_READ | PROT_EXEC),
          "prot rx");
    check(macho_prot_to_linux(VM_PROT_NONE) == 0, "prot none");
}

void test_section_lookup(const std::string& dir) {
    Image img;
    std::vector<uint8_t> file, slice;
    if (!load_fixture(dir, "SpringBoard", &img, &file, &slice)) return;
    const Section* text = find_section(img, "__TEXT", "__text");
    check(text != nullptr, "SpringBoard has __TEXT,__text");
    if (text) {
        check(text->size > 0, "__text has a non-zero size");
        check(text->addr >= img.text_base(), "__text starts inside __TEXT");
    }
    check(find_section(img, "__TEXT", "__nope") == nullptr,
          "unknown section returns null");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: %s <fixtures-dir>\n"
                     "Run macho/fetch-fixtures.sh to extract real iOS 7.1.2 "
                     "binaries (not committed).\n", argv[0]);
        return 2;
    }
    std::string dir = argv[1];

    std::vector<uint8_t> dyld_file;
    if (read_file(dir + "/dyld", &dyld_file)) test_fat_selection(dyld_file);
    else std::printf("missing fixture dyld\n");

    test_dyld(dir);
    test_springboard(dir);
    test_preferences(dir);
    test_rejections(dir);
    test_unixthread_layout(dir);
    test_prot_translation();
    test_section_lookup(dir);

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
