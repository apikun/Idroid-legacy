// macho_tool.cpp — CLI over the loader core: inspect and map a Mach-O image.
//
//   macho_tool info <file>...        header, segments, entry, deps
//   macho_tool map  <file>           map the arm64 slice at its vmaddr values
//                                   and verify entry bytes against the file
//   macho_tool symbols <file>        print the classic symbol table
//
// License: GPL-3.0.

#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "macho.h"

using namespace idroid::macho;

namespace {

bool read_file(const char* path, std::vector<uint8_t>* out) {
    FILE* f = std::fopen(path, "rb");
    if (!f) { std::perror(path); return false; }
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n < 0) { std::fclose(f); return false; }
    out->resize(static_cast<size_t>(n));
    size_t got = std::fread(out->data(), 1, out->size(), f);
    std::fclose(f);
    return got == out->size();
}

int cmd_info(const std::string& path) {
    std::vector<uint8_t> file;
    if (!read_file(path.c_str(), &file)) return 1;
    std::vector<int32_t> cpus;
    std::vector<uint64_t> offs, sizes;
    if (file.size() >= 4) {
        uint32_t magic;
        std::memcpy(&magic, file.data(), 4);
        if (magic == FAT_MAGIC) {
            Error e = parse_fat(file.data(), file.size(), &cpus, &offs, &sizes);
            if (!e.ok()) { std::fprintf(stderr, "%s: %s\n", path.c_str(), e.message.c_str()); return 1; }
            std::printf("fat image with %zu slices:", cpus.size());
            for (size_t i = 0; i < cpus.size(); ++i) {
                std::printf(" cpu=0x%x offset=%llu size=%llu", cpus[i],
                            (unsigned long long)offs[i], (unsigned long long)sizes[i]);
            }
            std::printf("\n");
        }
    }
    const uint8_t* p = nullptr;
    size_t psize = 0;
    std::vector<uint8_t> slice;
    Error e = select_arm64_slice(file.data(), file.size(), &slice, &p, &psize);
    if (!e.ok()) { std::fprintf(stderr, "%s: %s\n", path.c_str(), e.message.c_str()); return 1; }
    Image img;
    e = parse_image(p, psize, &img);
    if (!e.ok()) { std::fprintf(stderr, "%s: %s\n", path.c_str(), e.message.c_str()); return 1; }
    std::printf("%s: %s", path.c_str(), describe(img).c_str());
    if (!img.dylibs.empty()) {
        std::printf("  dependencies:\n");
        for (const auto& d : img.dylibs) {
            std::printf("    %-22s %s\n", d.kind.c_str(), d.name.c_str());
        }
    }
    if (!img.dylinkers.empty()) {
        std::printf("  dylinkers:\n");
        for (const auto& d : img.dylinkers) std::printf("    %s\n", d.c_str());
    }
    if (img.codesig.present) {
        std::printf("  code signature: offset=%u size=%u\n", img.codesig.dataoff,
                    img.codesig.datasize);
        const uint8_t* blob = img.bytes + img.codesig.dataoff;
        uint32_t magic;
        std::memcpy(&magic, blob, 4);
        std::printf("  blob magic: 0x%x (%s)\n", magic,
                    magic == 0xFADE0CC0 ? "SuperBlob" : "unknown");
    }
    return 0;
}

int cmd_map(const std::string& path) {
    std::vector<uint8_t> file, slice;
    if (!read_file(path.c_str(), &file)) return 1;
    const uint8_t* p = nullptr;
    size_t psize = 0;
    Error e = select_arm64_slice(file.data(), file.size(), &slice, &p, &psize);
    if (!e.ok()) { std::fprintf(stderr, "%s\n", e.message.c_str()); return 1; }
    Image img;
    e = parse_image(p, psize, &img);
    if (!e.ok()) { std::fprintf(stderr, "%s\n", e.message.c_str()); return 1; }
    if (!img.entry.valid) { std::fprintf(stderr, "no entry point\n"); return 1; }
    int rc = 0;
    std::vector<std::pair<void*, size_t>> mapped;
    for (const auto& seg : img.segments) {
        if (seg.map_size == 0) continue;
        if (seg.vmaddr == 0) {
            // __PAGEZERO is a 4 GiB guard region at address 0; a process cannot
            // map page 0 on Linux (mmap_min_addr), so the loader treats it as a
            // reserved region, not a file mapping.
            std::printf("reserved %-16s at 0x0 size 0x%llx (guard, not mapped)\n",
                        seg.name.c_str(), (unsigned long long)seg.map_size);
            continue;
        }
        void* want = reinterpret_cast<void*>(seg.vmaddr);
        void* got = mmap(want, seg.map_size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (got == MAP_FAILED) {
            std::perror(("mmap " + seg.name).c_str());
            rc = 1;
            break;
        }
        mapped.push_back({got, seg.map_size});
        if (seg.filesize) std::memcpy(got, img.bytes + seg.map_offset, seg.map_size);
        std::printf("mapped %-16s at %p size 0x%llx\n", seg.name.c_str(), got,
                    (unsigned long long)seg.map_size);
    }
    if (rc == 0) {
        uint64_t off = img.entry.pc - img.text_base();
        bool same = std::memcmp(reinterpret_cast<void*>(img.entry.pc), img.bytes + off, 8) == 0;
        std::printf("entry pc=0x%llx (__TEXT+0x%llx) bytes %s\n",
                    (unsigned long long)img.entry.pc, (unsigned long long)off,
                    same ? "match the file" : "DO NOT match the file");
        if (!same) rc = 1;
    }
    for (auto& m : mapped) munmap(m.first, m.second);
    return rc;
}

int cmd_symbols(const std::string& path) {
    std::vector<uint8_t> file, slice;
    if (!read_file(path.c_str(), &file)) return 1;
    const uint8_t* p = nullptr;
    size_t psize = 0;
    Error e = select_arm64_slice(file.data(), file.size(), &slice, &p, &psize);
    if (!e.ok()) { std::fprintf(stderr, "%s\n", e.message.c_str()); return 1; }
    Image img;
    e = parse_image(p, psize, &img);
    if (!e.ok()) { std::fprintf(stderr, "%s\n", e.message.c_str()); return 1; }
    std::vector<std::string> names;
    std::vector<uint64_t> values;
    e = parse_symbols(img.bytes, img.size, img, &names, &values);
    if (!e.ok()) { std::fprintf(stderr, "%s\n", e.message.c_str()); return 1; }
    for (size_t i = 0; i < names.size(); ++i) {
        if (!names[i].empty()) {
            std::printf("0x%016llx %s\n", (unsigned long long)values[i], names[i].c_str());
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: %s info|map|symbols <file>...\n"
                     "  info    parse and describe (fat-aware, arm64 slice)\n"
                     "  map     map segments at their vmaddr and verify the entry\n"
                     "  symbols dump the classic symbol table\n",
                     argv[0]);
        return 2;
    }
    std::string cmd = argv[1];
    if (cmd == "info") {
        int rc = 0;
        for (int i = 2; i < argc; ++i) rc |= cmd_info(argv[i]);
        return rc;
    }
    if (cmd == "map") return cmd_map(argv[2]);
    if (cmd == "symbols") return cmd_symbols(argv[2]);
    std::fprintf(stderr, "unknown command: %s\n", cmd.c_str());
    return 2;
}
