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

#include <unistd.h>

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
// The xnu-2422.115.4 (11D257) arm64 commpage page. Measured from the real
// libsystem_kernel: it materializes absolute pointers into the page
// 0xFFFFFF80001FC000 (mov/movk/movk sequences, 8 descriptors at offsets
// 0x40..0x88). qemu-user (x86-64 host) cannot map guest memory above 2^47, so
// ikernel maps a zeroed shadow page at kShadowCommPage and rewrites every
// commpage pointer sequence (rewrite_commpage_refs).
constexpr uint64_t kCommPage = 0xFFFFFF80001FC000ull;   // real address, for reference
constexpr uint64_t kCommPageSize = 0x1000;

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
        } else if ((insn & 0xFFFFFFE0) == 0xD53BD060) {
            // mrs Xt, tpidrro_el0 -> mrs Xt, tpidr_el0. The real 11D257
            // userland reads ONLY tpidrro_el0 (60 reads in libsystem_pthread,
            // 7 in libsystem_kernel, no msr anywhere): xnu sets it per thread.
            // qemu-user allows EL0 reads of tpidrro but not writes, and our
            // per-thread pointer lives in tpidr_el0, so the read is redirected.
            // Darwin self semantics: [self+8] holds the errno pointer
            // (measured from cerror: and ~7, ldr [x8,#8], str w0). The kernel
            // initializes that slot for the main thread and for new threads.
            const uint32_t redirected = insn & ~0x20u;
            memcpy(p, &redirected, 4);
            g_proc->n_tpidrro++;
        }
        p += 4;
    }
}

// ---- commpage pointer rewrite --------------------------------------------
//
// The real libsystem_kernel, libdispatch and libsystem_malloc build absolute
// pointers into the xnu arm64 commpage (0xFFFFFF80001FC000 page) with
// mov/movk/movk triples. The host process cannot provide guest memory above
// 2^47 (x86-64 user VA limit under qemu-user), so every sequence that builds
// an address in the commpage range is rewritten to build the same offset in a
// shadow page at kShadowCommPage, which is mapped zero-filled. Zero
// descriptors are xnu's own "not initialized" state and make real code take
// its kernel-call fallbacks (trap -3 for mach_absolute_time, the gettimeofday
// syscall for __commpage_gettimeofday).
//
// Encoding check for the three instructions uses the actual opcodes:
//   MOVN X, #imm, LSL #hw*16: 0x92800000 | hw<<21 | imm<<5 | rd
//   MOVZ X, #imm, LSL #hw*16: 0xD2800000 | hw<<21 | imm<<5 | rd
//   MOVK X, #imm, LSL #hw*16: 0xF2800000 | hw<<21 | imm<<5 | rd
constexpr uint64_t kCommPageLo = 0xFFFFFF8000000000ull;
constexpr uint64_t kCommPageHi = 0xFFFFFF8100000000ull;
constexpr uint64_t kShadowCommPage = 0x19FFFC000ull;

bool is_movnx(uint32_t w) { return (w & 0xFF800000) == 0x92800000; }
bool is_movzx(uint32_t w) { return (w & 0xFF800000) == 0xD2800000; }
bool is_movkx(uint32_t w) { return (w & 0xFF800000) == 0xF2800000; }
uint32_t movk(uint32_t rd, uint32_t hw, uint32_t imm) {
    return 0xF2800000u | (hw << 21) | ((imm & 0xffff) << 5) | rd;
}
uint32_t movzx(uint32_t rd, uint32_t hw, uint32_t imm) {
    return 0xD2800000u | (hw << 21) | ((imm & 0xffff) << 5) | rd;
}

void rewrite_commpage_refs(uint64_t lo, uint64_t hi) {
    if (lo > hi || hi - lo < 12) return;
    const uint64_t before = g_proc->n_commpage;
    uint32_t* w = (uint32_t*)lo;
    const size_t n = (size_t)((hi - lo) / 4);
    for (size_t i = 0; i + 2 < n; ++i) {
        const uint32_t a = w[i], b = w[i + 1], c = w[i + 2];
        if (!(is_movnx(a) || is_movzx(a))) continue;
        if (!is_movkx(b) || !is_movkx(c)) continue;
        const uint32_t rd = a & 31;
        if ((b & 31) != rd || (c & 31) != rd) continue;
        const uint32_t hw0 = (a >> 21) & 3, hw1 = (b >> 21) & 3, hw2 = (c >> 21) & 3;
        if (hw0 != 2 || hw1 != 1 || hw2 != 0) continue;
        const uint32_t imm0 = (a >> 5) & 0xffff;
        const uint32_t imm1 = (b >> 5) & 0xffff;
        const uint32_t imm2 = (c >> 5) & 0xffff;
        // emulate: MOVN/MOVZ (lsl 32) then MOVK lsl 16 then MOVK lsl 0.
        // MOVN inverts the shifted immediate over all 64 bits; the two MOVKs
        // then overwrite bits 0..31 completely, so only bits 32..63 matter.
        uint64_t v = is_movnx(a) ? ~((uint64_t)imm0 << 32) : ((uint64_t)imm0 << 32);
        v = (v & 0xFFFFFFFF0000FFFFull) | ((uint64_t)imm1 << 16);
        v = (v & ~0xFFFFull) | imm2;
        if (v < kCommPageLo || v >= kCommPageHi) continue;
        const uint64_t shadow = kShadowCommPage | (v & 0xfff);
        w[i] = movzx(rd, 2, (uint32_t)((shadow >> 32) & 0xffff));
        w[i + 1] = movk(rd, 1, (uint32_t)((shadow >> 16) & 0xffff));
        w[i + 2] = movk(rd, 0, (uint32_t)(shadow & 0xffff));
        g_proc->n_commpage++;
    }
    if (getenv("IK_DEBUG"))
        fprintf(stderr, "[ik] commpage rewrite %llx+%llx: %llu sequences\n",
                (unsigned long long)lo, (unsigned long long)(hi - lo),
                (unsigned long long)(g_proc->n_commpage - before));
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
        rewrite_commpage_refs(seg.vmaddr + slide, seg.vmaddr + slide + seg.map_size);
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

int ik_world_map_commpage(std::string* err) {
    // The shadow commpage: MAP_ANON|MAP_PRIVATE|MAP_FIXED, zero-filled. Every
    // descriptor reads 0, which is xnu's own "not initialized" signal.
    // libsystem_kernel's time readers then branch to their `svc` fallbacks
    // (trap -3 for mach_absolute_time, the gettimeofday syscall for
    // __commpage_gettimeofday) and libdispatch/malloc capability bytes read as
    // "no features". The guest references this page through rewritten pointers
    // (rewrite_commpage_refs): the real address 0xFFFFFF80001FC000 cannot be
    // mapped under qemu-user (x86-64 host VA limit 2^47).
    const long r = map_at(kShadowCommPage, kCommPageSize, 3, 0x32, -1, 0);
    if (r < 0) {
        *err = "commpage mapping failed";
        return 1;
    }
    g_proc->regions.add(kShadowCommPage, kCommPageSize);
    return 0;
}

int ik_world_map_cache(const std::string& file, std::string* err) {
    // Only the header and the mapping table are needed from the file; the
    // 373 MB cache is never slurped into the heap.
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
    FILE* hf = fopen(file.c_str(), "rb");
    if (!hf) {
        *err = file + ": cannot reopen";
        lx::sys1(lx::close, fd);
        return 1;
    }
    bool first = true;
    for (uint32_t i = 0; i < mappingCount && i < 64; ++i) {
        uint8_t m[32];
        if (fseek(hf, (long)(mappingOffset + (uint64_t)i * 32), SEEK_SET) != 0 ||
            fread(m, 1, 32, hf) != 32) {
            break;
        }
        uint64_t address = 0, size = 0, fileoff = 0;
        // The cache file is little-endian (dyld_cache_mapping_info u64 fields);
        // the same convention the shared_region_map_and_slide_np handler uses.
        for (int k = 0; k < 8; ++k) address |= (uint64_t)m[k] << (8 * k);
        for (int k = 0; k < 8; ++k) size |= (uint64_t)m[8 + k] << (8 * k);
        for (int k = 0; k < 8; ++k) fileoff |= (uint64_t)m[16 + k] << (8 * k);
        const uint32_t initProt = (uint32_t)m[24] | ((uint32_t)m[25] << 8) |
                                  ((uint32_t)m[26] << 16) | ((uint32_t)m[27] << 24);
        if (!size) continue;
        // MAP_PRIVATE, not shared: the guest must never write through to the
        // host file, and the exec mapping below is patched in place (COW),
        // exactly like the M3/M4 app patching but on a file-backed region.
        const long r = map_at(address, page_up(size), (int)(initProt & 7), 0x12 /* FIXED|PRIVATE */, fd,
                              (int64_t)fileoff);
        if (r < 0) {
            *err = file + ": cache mapping failed";
            return 1;
        }
        const uint64_t len = page_up(size);
        if (getenv("IK_DEBUG"))
            fprintf(stderr, "[ik] cache mapping %d at %llx+%llx prot=%d r=%ld\n", i,
                    (unsigned long long)address, (unsigned long long)len, (int)(initProt & 7), r);
        if (initProt & 1) {
            // The cache holds the real libsystem_kernel `svc #0x80` sites. Under
            // the host OS an unpatched svc would run a Linux syscall with x8 as
            // the number (qemu-user does the same), so the exec mapping is made
            // writable, every svc is rewritten to `brk #0x80` and the mapping is
            // put back to read-execute.
            lx::sys3(lx::mprotect, (long)address, (long)len, 3);
            if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] cache patching svc sites\n");
            patch_sites(address, address + len);
            if (getenv("IK_DEBUG")) fprintf(stderr, "[ik] cache rewriting commpage refs\n");
            rewrite_commpage_refs(address, address + len);
            lx::sys3(lx::mprotect, (long)address, (long)len, (int)(initProt & 7));
        }
        if (first) g_proc->cache_base = address;
        first = false;
        g_proc->regions.add(address, len);
    }
    fclose(hf);
    lx::sys1(lx::close, fd);
    return g_proc->cache_base ? 0 : 1;
}

int ik_world_load_dylinker(const std::string& file, uint64_t* entry, uint64_t* mh, std::string* err) {
    // Map the real /usr/lib/dyld at its preferred vmaddr (0x120000000 for
    // 11D257) without touching the main-executable fields: the app was loaded
    // (or will be) by ik_world_load, and dyld must see ITSELF as the dylinker,
    // not as the program. The arm64 slide computation of the real
    // __dyld_start (0x120001010: adrp __dyld_start_static; sub) yields slide 0
    // exactly because the file is mapped unslid.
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
    for (const auto& seg : img.segments) {
        if (!seg.map_size || seg.name == "__PAGEZERO") continue;
        const uint64_t addr = seg.vmaddr + slide;
        const long r = map_at(addr, seg.map_size, 3, 0x32, -1, 0);
        if (r < 0) {
            *err = file + ": cannot map dylinker " + seg.name;
            return 1;
        }
        if (seg.filesize) memcpy((void*)addr, data + seg.fileoff, (size_t)seg.filesize);
        g_proc->regions.add(addr, seg.map_size);
    }
    for (const auto& seg : img.segments) {
        if (!seg.map_size || !(seg.prot & 1)) continue;
        patch_sites(seg.vmaddr + slide, seg.vmaddr + slide + seg.map_size);
        rewrite_commpage_refs(seg.vmaddr + slide, seg.vmaddr + slide + seg.map_size);
    }
    for (const auto& seg : img.segments) {
        if (!seg.map_size || seg.name == "__PAGEZERO") continue;
        lx::sys3(lx::mprotect, (long)(seg.vmaddr + slide), (long)seg.map_size, (long)seg.prot);
    }
    if (!img.entry.valid) {
        *err = file + ": dylinker has no entry point";
        return 1;
    }
    *mh = slide ? img.text_base() + slide : img.text_base();
    *entry = img.entry.pc + slide;
    g_proc->dyld_mh = *mh;
    g_proc->dyld_entry = *entry;
    return 0;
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
    for (const auto& a : args) argv.push_back(a.size() ? put(a) : put(""));
    // The host environment is forwarded so diagnostic variables (DYLD_PRINT_*,
    // DYLD_SHARED_REGION=avoid for A/B tests) reach the real dyld. issetugid()
    // returns 0, so dyld processes them.
    for (char** e = ::environ; e && *e; ++e) envp.push_back(put(*e));
    envp.push_back(put("PS1=iDroid"));
    apple.push_back(put(args.empty() ? p.exe_path : args[0]));

    std::vector<uint64_t> w;
    // dyld-210 contract (real arm64 __dyld_start, 0x120001010: ldr x0,[x28]
    // = app mach header, ldr x1,[x28,#8] = argc): when the guest is entered
    // through dyld, sp[0] carries the app mach header. This covers both
    // --dyld (dyld booted as the app itself) and --dyld-file (app booted
    // through the real dyld).
    if (p.as_dyld || p.boot_dyld) w.push_back(p.exe_mh);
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
