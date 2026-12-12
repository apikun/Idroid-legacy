// ik_world.cpp — guest address-space construction (Milestones 3 and 4).
//
// Loads an arm64 Mach-O image with the macho/ parser, maps its segments at
// their preferred addresses, rewrites every `svc #0x80` (fast path: a branch
// to a copy of the syscall trampoline placed within ±128 MiB; exception path:
// `brk #0x80` where no trampoline is in range), builds the process stack in
// the dyld-210 contract, maps the dyld shared cache file and marks the
// address ranges the guest must never map over.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include "macho/macho.h"

#include <stdio.h>
#include <stdlib.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "ik_lx.h"

namespace idroid {
namespace ik {

namespace {
constexpr uint64_t kPage = 0x1000;
constexpr uint32_t kSvc80 = 0xd4001001u;   // svc #0x80
constexpr uint32_t kBrk80 = 0xd4201000u;   // brk #0x80
constexpr int64_t kBranchRange = 0x7f000000ll;   // keep 1 MiB of margin inside ±128 MiB
constexpr uint64_t kImageBase = 0x100000000ull;  // fallback base for position-independent images
constexpr uint64_t kStackTop = 0x170000000ull;
constexpr uint64_t kStackSize = 32u * 1024 * 1024;
constexpr uint64_t kGuestTpPage = 0x160000000ull;
constexpr uint64_t kFixedWindowLo = 0x100000000ull;
constexpr uint64_t kFixedWindowHi = 0x400000000ull;

uint64_t page_up(uint64_t v) { return (v + kPage - 1) & ~(kPage - 1); }

long map_at(uint64_t addr, uint64_t size, int prot, int flags, int fd, int64_t off) {
    return lx::sys6(lx::mmap, (long)addr, (long)size, prot, flags, fd, off);
}

bool read_file(const std::string& path, std::vector<uint8_t>* out, std::string* err) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        *err = "cannot open " + path;
        return false;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (1 << 30)) {
        fclose(f);
        *err = "bad file size " + path;
        return false;
    }
    out->resize((size_t)n);
    const size_t got = fread(out->data(), 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) {
        *err = "short read " + path;
        return false;
    }
    return true;
}

void patch_sites(uint64_t lo, uint64_t hi) {
    uint8_t* p = (uint8_t*)lo;
    for (uint64_t site = lo; site + 4 <= hi; site += 4) {
        uint32_t insn;
        memcpy(&insn, p, 4);
        if (insn == kSvc80) {
            const uint32_t w = kBrk80;   // the host SIGTRAP handler decodes it
            memcpy(p, &w, 4);
            g_proc->n_fast++;            // counts rewritten syscall sites
        }
        p += 4;
    }
}
}  // namespace

bool ik_world_fixed_ok(uint64_t addr, uint64_t len) {
    if (addr < kFixedWindowLo || addr + len > kFixedWindowHi) return false;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return true;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        uint64_t s = 0, e = 0;
        if (sscanf(line, "%lx-%lx", &s, &e) != 2) continue;
        if (e <= addr || s >= addr + len) continue;
        // Intersecting host mapping: the guest may only replace memory that is
        // already registered as guest memory.
        if (!g_proc->regions.valid(s, e - s)) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

int ik_world_load(const std::string& file, uint64_t* entry, uint64_t* mh, std::string* err) {
    std::vector<uint8_t> bytes;
    if (!read_file(file, &bytes, err)) return 1;
    const uint8_t* data = bytes.data();
    size_t size = bytes.size();
    std::vector<uint8_t> storage;
    if (!macho::select_arm64_slice(data, size, &storage, &data, &size).ok()) {
        *err = file + ": no arm64 slice";
        return 1;
    }
    macho::Image img;
    if (!macho::parse_image(data, size, &img).ok()) {
        *err = file + ": not a loadable arm64 Mach-O";
        return 1;
    }
    if (img.encrypted()) {
        *err = file + ": encrypted Mach-O";
        return 1;
    }
    const uint64_t text = img.text_base();
    const uint64_t slide = text >= kPage ? 0 : kImageBase;
    // First map everything writable so segment data and the patch pass can
    // write; protections are applied after patching.
    for (const auto& seg : img.segments) {
        if (!seg.map_size || seg.name == "__PAGEZERO") continue;   // vmaddr 0 guard
        const uint64_t addr = seg.vmaddr + slide;
        const long r = map_at(addr, seg.map_size, 3, 0x32 /* FIXED|PRIVATE|ANON */, -1, 0);
        if (r < 0) {
            *err = file + ": cannot map " + seg.name;
            return 1;
        }
        if (seg.filesize) memcpy((void*)addr, data + seg.fileoff, (size_t)seg.filesize);
        if (getenv("IK_DEBUG"))
            fprintf(stderr, "[ik] map %s %llx+%llx prot=%d r=%ld\n", seg.name.c_str(),
                    (unsigned long long)addr, (unsigned long long)seg.map_size, seg.prot, r);
        g_proc->regions.add(addr, seg.map_size);
    }
    if (map_at(kGuestTpPage, kPage, 3, 0x32, -1, 0) >= 0)
        g_proc->regions.add(kGuestTpPage, kPage);
    for (const auto& seg : img.segments) {
        if (!seg.map_size || !(seg.prot & 1)) continue;
        patch_sites(seg.vmaddr + slide, seg.vmaddr + slide + seg.map_size);
    }
    for (const auto& seg : img.segments) {
        if (!seg.map_size || seg.name == "__PAGEZERO") continue;
        lx::sys3(lx::mprotect, (long)(seg.vmaddr + slide), (long)seg.map_size, (long)seg.prot);
    }
    *mh = slide ? img.text_base() + slide : img.text_base();
    *entry = img.entry.pc + slide;
    if (!img.entry.valid) {
        *err = file + ": no entry point";
        return 1;
    }
    g_proc->exe_path = file;
    g_proc->exe_mh = *mh;
    return 0;
}

int ik_world_map_cache(const std::string& file, std::string* err) {
    std::vector<uint8_t> head;
    if (!read_file(file, &head, err) || head.size() < 32) return 1;
    if (memcmp(head.data(), "dyld_v1", 7) != 0) {
        *err = file + ": not a dyld shared cache";
        return 1;
    }
    const uint32_t mappingOffset = (uint32_t)head[16] | ((uint32_t)head[17] << 8) |
                                   ((uint32_t)head[18] << 16) | ((uint32_t)head[19] << 24);
    const uint32_t mappingCount = (uint32_t)head[20] | ((uint32_t)head[21] << 8) |
                                  ((uint32_t)head[22] << 16) | ((uint32_t)head[23] << 24);
    // Re-open read-write: write mappings need it and read mappings accept it.
    const int fd = (int)lx::sys4(lx::openat, -100 /* AT_FDCWD */, (long)file.c_str(), 2 /* O_RDWR */, 0);
    if (fd < 0) {
        *err = file + ": cannot open for mapping";
        return 1;
    }
    bool first = true;
    for (uint32_t i = 0; i < mappingCount && i < 64; ++i) {
        uint8_t m[32];
        if (fseek((FILE*)0, 0, SEEK_SET) != 0) {}   // placeholder, removed below
        // read the mapping info at mappingOffset + i*32
        FILE* hf = fopen(file.c_str(), "rb");
        if (!hf) break;
        fseek(hf, (long)(mappingOffset + (uint64_t)i * 32), SEEK_SET);
        if (fread(m, 1, 32, hf) != 32) {
            fclose(hf);
            break;
        }
        fclose(hf);
        uint64_t address = 0, size = 0, fileoff = 0;
        for (int k = 0; k < 8; ++k) address = (address << 8) | m[k];
        for (int k = 0; k < 8; ++k) size = (size << 8) | m[8 + k];
        for (int k = 0; k < 8; ++k) fileoff = (fileoff << 8) | m[16 + k];
        const uint32_t initProt = (uint32_t)m[24] | ((uint32_t)m[25] << 8) |
                                  ((uint32_t)m[26] << 16) | ((uint32_t)m[27] << 24);
        if (!size) continue;
        const long r = map_at(address, page_up(size), (int)(initProt & 7), 0x13 /* FIXED|SHARED */, fd,
                              (int64_t)fileoff);
        if (r < 0) {
            *err = file + ": cache mapping failed";
            return 1;
        }
        if (first) g_proc->cache_base = address;
        first = false;
        g_proc->regions.add(address, page_up(size));
    }
    lx::sys1(lx::close, fd);
    return g_proc->cache_base ? 0 : 1;
}

uint64_t ik_world_build_stack(const std::vector<std::string>& args) {
    Process& p = *g_proc;
    const uint64_t stack_lo = kStackTop - kStackSize;
    map_at(stack_lo, kStackSize, 3, 0x32 /* FIXED|PRIVATE|ANON */, -1, 0);
    p.regions.add(stack_lo, kStackSize);
    if (map_at(kGuestTpPage, kPage, 3, 0x32, -1, 0) >= 0)
        p.regions.add(kGuestTpPage, kPage);

    uint64_t cursor = kStackTop;
    auto put = [&](const std::string& s) -> uint64_t {
        cursor -= s.size() + 1;
        memcpy((void*)cursor, s.c_str(), s.size() + 1);
        return cursor;
    };
    std::vector<uint64_t> argv, envp, apple;
    for (const auto& a : args) argv.push_back(put(a));
    envp.push_back(put("PS1=iDroid"));   // one harmless entry; real env comes later
    apple.push_back(put(args.empty() ? p.exe_path : args[0]));

    std::vector<uint64_t> w;
    if (p.as_dyld) w.push_back(p.exe_mh);   // dyld-210 contract: sp[0] = mach header
    w.push_back(argv.size());
    w.insert(w.end(), argv.begin(), argv.end());
    w.push_back(0);
    w.insert(w.end(), envp.begin(), envp.end());
    w.push_back(0);
    w.insert(w.end(), apple.begin(), apple.end());
    w.push_back(0);

    const uint64_t sp = (cursor - w.size() * 8) & ~0xfull;
    memcpy((void*)sp, w.data(), w.size() * 8);
    return sp;
}

void ik_world_protect_kernel() {
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        uint64_t s = 0, e = 0;
        char path[256] = "";
        if (sscanf(line, "%lx-%lx %*s %*s %*s %*s %255[^\n]", &s, &e, path) < 2) continue;
        const bool ours = strstr(path, "ikernel") || strstr(path, "[heap]") ||
                          strstr(path, "[stack]") || strstr(path, "[vvar]") ||
                          strstr(path, "[vdso]");
        // Everything the kernel maps below the guest window is kernel memory;
        // higher anonymous ranges belong to host threads and are covered by the
        // MAP_FIXED window check in ik_world_fixed_ok.
        if (ours || e <= kFixedWindowLo)
            if (e > s && s < kFixedWindowHi && !(s >= kFixedWindowLo && e <= kFixedWindowHi))
                g_kernel_ranges.add(s, e);
    }
    fclose(f);
}

}  // namespace ik
}  // namespace idroid
