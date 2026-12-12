// ik_bsd.cpp — BSD syscall front end: identity, memory, the shared-region
// protocol dyld uses, and routing to the file and thread/signal halves.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include <cstring>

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
    case 0: {  // indirect syscall: syscall(nr, arg...) — xnu-2422 syscalls.master:0.
               // The real dyld reaches shared_region_check_np(294) and
               // shared_region_map_and_slide_np(438) through libc's syscall().
        const long real = (long)(int32_t)a0;
        if (real <= 0) return ik_fail(kt, D_EINVAL);
        return ik_bsd(kt, real, a1, a2, a3, a4, a5, 0);
    }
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
    case 74:   // mprotect — returns inline: the tail below is only for mmap
        r = lx::sys3(lx::mprotect, (long)a0, (long)a1, (long)(a2 & 7));
        if (r < 0) return ik_fail(kt, to_errno(r));
        return (uint64_t)r;
    case 75: {  // madvise: NORMAL..DONTNEED keep their numbers
        int advice = (int)a2;
        if (advice > 4) advice = 0;
        r = lx::sys3(lx::madvise, (long)a0, (long)a1, advice);
        if (r < 0) return ik_fail(kt, to_errno(r));
        return (uint64_t)r;
    }
    case 65:   // msync
    case 405:
        if ((a2 & 2) && !(a2 & D_MS_SYNC)) return ik_fail(kt, D_EINVAL);
        r = lx::sys3(lx::msync, (long)a0, (long)a1, (a2 & D_MS_SYNC) ? 4 : 1);
        if (r < 0) return ik_fail(kt, to_errno(r));
        return (uint64_t)r;
    case 202: {  // __sysctl(name, namelen, old, oldlenp, new, newlen)
        // Constants from xnu-2422.115.4 bsd/sys/sysctl.h. libpthread's
        // __pthread_init reads {CTL_KERN, KERN_USRSTACK64} (pthread.c:1571)
        // for the main-thread stack address; dyld reads kern.safeboot and
        // kern.boottime (dyld.cpp:2969/2976). Unimplemented mibs return the
        // ENOSYS the previous milestone answered, which every caller so far
        // treats as "unsupported, use defaults".
        int32_t mib[4] = {0, 0, 0, 0};
        const uint64_t n = a1 < 4 ? a1 : 4;
        if (!n || !ik_read(a0, mib, (size_t)n * 4)) return ik_fail(kt, D_EFAULT);
        const char* str = nullptr;
        uint64_t num64 = 0;
        uint32_t num32 = 0;
        uint32_t len = 0;
        enum { K_STR, K_64, K_32 } kind = K_32;
        if (mib[0] == 1) {   // CTL_KERN
            switch (mib[1]) {
            case 1:  str = "Darwin"; kind = K_STR; break;                       // KERN_OSTYPE
            case 2:  str = "13.4.0"; kind = K_STR; break;                       // KERN_OSRELEASE
            case 4:  str = "Darwin Kernel Version 13.4.0: root:xnu-2422.115.4~1/RELEASE_ARM64_S5L8960X (ikernel)"; kind = K_STR; break;  // KERN_VERSION
            case 21: num64 = 0; len = 8; kind = K_64; break;                    // KERN_BOOTTIME: synthetic {0,0}
            case 59: num64 = 0x170000000ull; len = 8; kind = K_64; break;       // KERN_USRSTACK64 = kStackTop (ik_world.cpp)
            case 66: num32 = 0; len = 4; break;                                 // KERN_SAFEBOOT
            default: return ik_fail(kt, 78 /* ENOSYS, tolerated by callers */);
            }
        } else if (mib[0] == 6) {   // CTL_HW
            switch (mib[1]) {
            case 1:  str = "iPhone6,1"; kind = K_STR; break;                    // HW_MACHINE
            case 3:  num32 = 1; len = 4; break;                                 // HW_NCPU (matches host_info max_cpus)
            case 4:  num32 = 1234; len = 4; break;                              // HW_BYTEORDER
            case 7:  num32 = 4096; len = 4; break;                              // HW_PAGESIZE
            case 24: num64 = 0x40000000ull; len = 8; kind = K_64; break;        // HW_MEMSIZE (matches host_info)
            default: return ik_fail(kt, 78);
            }
        } else {
            return ik_fail(kt, 78);
        }
        if (kind == K_STR) {
            static char buf[160];
            size_t i = 0;
            for (; str[i] && i < sizeof(buf) - 1; ++i) buf[i] = str[i];
            buf[i] = 0;
            len = (uint32_t)(i + 1);
            if (a2 && !ik_write(a2, buf, len)) return ik_fail(kt, D_EFAULT);
        } else if (kind == K_64) {
            if (a2 && !ik_write(a2, &num64, 8)) return ik_fail(kt, D_EFAULT);
        } else {
            if (a2 && !ik_write(a2, &num32, 4)) return ik_fail(kt, D_EFAULT);
        }
        if (a3 && !ik_write(a3, &len, 4)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 0x80000000: {  // arm64 thread_set_tsd_base(ptr): the hidden syscall
        // the real libsystem_kernel stub issues with `mov w16, #0x80000000;
        // svc #0x80` (libsystem_pthread calls it from _pthread_set_self).
        // xnu writes tpidrro_el0; ikernel keeps the guest self pointer in
        // tpidr_el0 (patch_sites redirects the reads) and ik_host_signal_entry
        // reloads kt->guest_tp into tpidr_el0 on every resume, so the new
        // base takes effect when the guest continues.
        kt->guest_tp = a0;
        return 0;
    }
    case 294: {  // shared_region_check_np(uintptr_t *addr)
        const uint64_t base = p.cache_base;
        if (a0 && !ik_write(a0, &base, 8)) return ik_fail(kt, D_EFAULT);
        return 0;
    }
    case 347: {  // getfsstat64(buf, bufsize, flags)
        // One record: the real root mount of the 11D257 volume. Every number
        // comes from the measured HFS+ volume header (fwprep extract report:
        // 4096-byte blocks, 533554 blocks, 49142 files, journaled). The
        // struct layout follows xnu-2422.115.4 bsd/sys/mount.h
        // __DARWIN_STRUCT_STATFS64 (2168 bytes); the flags are MNT_LOCAL |
        // MNT_ROOTFS | MNT_JOURNALED from the same header.
        struct DarwinStatfs64 {
            uint32_t f_bsize;
            int32_t f_iosize;
            uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
            uint32_t f_fsid[2];
            uint32_t f_owner;
            uint32_t f_type;
            uint32_t f_flags;
            uint32_t f_fssubtype;
            char f_fstypename[16];
            char f_mntonname[1024];
            char f_mntfromname[1024];
            uint32_t f_reserved[8];
        };
        static_assert(sizeof(DarwinStatfs64) == 2168, "statfs64 layout");
        if (!a0) return 1;   // xnu: NULL buf asks for the mount count
        if (a1 < sizeof(DarwinStatfs64)) return 0;   // nothing fits
        DarwinStatfs64 s{};
        s.f_bsize = 4096;
        s.f_iosize = 4096;
        s.f_blocks = 533554;
        s.f_bfree = 0;
        s.f_bavail = 0;
        s.f_files = 49142;
        s.f_ffree = 0;
        s.f_fsid[0] = 0;
        s.f_fsid[1] = 0;
        s.f_owner = 0;
        s.f_type = 0;
        s.f_flags = 0x00805000;   // MNT_LOCAL | MNT_ROOTFS | MNT_JOURNALED
        s.f_fssubtype = 0;
        memcpy(s.f_fstypename, "hfs", 4);
        memcpy(s.f_mntonname, "/", 2);
        memcpy(s.f_mntfromname, "/dev/disk0s1s1", 15);
        if (!ik_write(a0, &s, sizeof(s))) return ik_fail(kt, D_EFAULT);
        return 1;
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
