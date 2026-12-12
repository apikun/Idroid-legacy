// ik_bsd.cpp — BSD syscall front end: identity, memory, the shared-region
// protocol dyld uses, and routing to the file and thread/signal halves.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include "ik_lx.h"

namespace idroid {
namespace ik {

uint64_t ik_bsd_files(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3);
uint64_t ik_bsd_thread(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2,
                       uint64_t a3, uint64_t a4, uint64_t a5);

namespace {
int to_errno(long r) {
    if (r <= -1000) return (int)(-r - 1000);
    return linux_to_darwin_errno((int)-r);
}
constexpr uint64_t kPage = 0x1000;

// Maps `len` bytes for the guest and records the range.
long guest_mmap(uint64_t addr, uint64_t len, int prot, int lflags, int fd, uint64_t off) {
    long r = lx::sys6(lx::mmap, (long)addr, (long)len, prot, lflags, fd, (long)off);
    if (r >= 0) g_proc->regions.add((uint64_t)r, len);
    return r;
}

bool load_ld(uint64_t addr, uint8_t* dst, size_t n) { return ik_read(addr, dst, n); }
}  // namespace

uint64_t ik_bsd(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                uint64_t a4, uint64_t a5) {
    Process& p = *kt->proc;
    long r;
    switch (nr) {
    case 20: case 81: return (uint64_t)p.pid;            // getpid, getpgrp
    case 39: return (uint64_t)p.ppid;                    // getppid
    case 24: return p.uid;                               // getuid
    case 25: return p.euid;                              // geteuid
    case 47: return p.gid;                               // getgid
    case 43: return p.egid;                              // getegid
    case 327: return 0;                                  // issetugid
    case 331: case 332: case 333: return 0;              // pthread cancel markers

    case 197: {  // mmap(addr, len, prot, flags, fd, offset)
        const int prot = (int)(a2 & 7);
        const int flags = (int)a3;
        const int fd = (int)(int32_t)a4;
        if (a1 == 0) return ik_fail(kt, D_EINVAL);
        const uint64_t len = (a1 + kPage - 1) & ~(kPage - 1);
        if ((a5 & (kPage - 1)) || ((flags & D_MAP_FIXED) && (a0 & (kPage - 1))))
            return ik_fail(kt, D_EINVAL);
        if (!(flags & D_MAP_ANON) && (fd < 0 || fd >= 4096)) return ik_fail(kt, D_EBADF);
        if ((flags & D_MAP_FIXED) && g_kernel_ranges.overlaps(a0, len))
            return ik_fail(kt, D_ENOMEM);   // never remap the kernel itself
        int lflags = darwin_to_linux_mmap_flags(flags);
        if (flags & D_MAP_ANON) lflags |= 0x20;
        r = guest_mmap((flags & D_MAP_FIXED) ? a0 : 0, len, prot, lflags,
                       (flags & D_MAP_ANON) ? -1 : fd, a5);
        if (r < 0) {
            ik_fail(kt, to_errno(r));
            return (uint64_t)-1;   // MAP_FAILED
        }
        return (uint64_t)r;
    }
    case 73:   // munmap
        if ((a0 & (kPage - 1)) || (a1 & (kPage - 1))) return ik_fail(kt, D_EINVAL);
        if (g_kernel_ranges.overlaps(a0, a1)) return ik_fail(kt, D_EINVAL);
        r = lx::sys2(lx::munmap, (long)a0, (long)a1);
        if (r < 0) return ik_fail(kt, to_errno(r));
        p.regions.remove(a0, a1);
        return 0;
    case 74:   // mprotect
        r = lx::sys3(lx::mprotect, (long)a0, (long)a1, (long)(a2 & 7));
        break;
    case 75: {  // madvise: NORMAL..DONTNEED keep their numbers
        int advice = (int)a2;
        if (advice > 4) advice = 0;
        r = lx::sys3(lx::madvise, (long)a0, (long)a1, advice);
        break;
    }
    case 65:   // msync
    case 405:
        if ((a2 & 2) && !(a2 & D_MS_SYNC)) return ik_fail(kt, D_EINVAL);
        r = lx::sys3(lx::msync, (long)a0, (long)a1, (a2 & D_MS_SYNC) ? 4 : 1);
        break;
    case 294: {  // shared_region_check_np(uintptr_t *addr)
        const uint64_t base = p.cache_base;
        if (a0 && !ik_write(a0, &base, 8)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 438: {  // shared_region_map_and_slide_np(fd, count, mappings, slide, ...)
        if (!p.regions.valid(a2, a1 * 32) || a1 == 0 || a1 > 16) return ik_fail(kt, D_EFAULT);
        for (uint64_t i = 0; i < a1; ++i) {
            uint8_t m[32];
            load_ld(a2 + i * 32, m, 32);
            uint64_t address = 0, size = 0, fileoff = 0, prot = 0;
            for (int b = 0; b < 8; ++b) {
                address |= (uint64_t)m[b] << (8 * b);
                size |= (uint64_t)m[8 + b] << (8 * b);
                fileoff |= (uint64_t)m[16 + b] << (8 * b);
            }
            prot = m[24] | (m[25] << 8) | (m[26] << 16) | ((uint64_t)m[27] << 24);
            const uint64_t at = address + a3;
            r = lx::sys6(lx::mmap, (long)at, (long)size, (long)(prot & 7), 0x11 /* FIXED|SHARED */,
                         (long)(int32_t)a0, (long)fileoff);
            if (r < 0) return ik_fail(kt, to_errno(r));
            p.regions.add(at, size);
        }
        p.cache_base = p.cache_base ? p.cache_base : 1;   // nonzero: a cache is mapped
        return 0;
    }
    default:
        break;
    }
    if (nr != 197) {
        uint64_t v = ik_bsd_files(kt, nr, a0, a1, a2, a3);
        if (v != IK_UNHANDLED) return v;
        v = ik_bsd_thread(kt, nr, a0, a1, a2, a3, a4, a5);
        if (v != IK_UNHANDLED) return v;
        p.n_unimplemented++;
        return ik_fail(kt, D_ENOSYS);
    }
    if (r < 0) return ik_fail(kt, to_errno(r));
    return (uint64_t)r;
}

}  // namespace ik
}  // namespace idroid
