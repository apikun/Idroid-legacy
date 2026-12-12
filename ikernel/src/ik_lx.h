// ik_lx.h — raw Linux syscalls for the aarch64 kernel build.
//
// ikernel runs guest code with the guest's own thread pointer installed, so it
// may not use libc's errno/TLS on that path. These wrappers return the
// negative errno instead. Numbers are the aarch64 generic ones.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#pragma once

#include <stdint.h>

#include "ik.h"

namespace idroid {
namespace ik {
namespace lx {

enum : long {
    getcwd = 17, dup = 23, fcntl = 25, ioctl = 29, mkdirat = 34, unlinkat = 35,
    renameat = 38, statfs = 43, ftruncate = 46, fallocate = 47, faccessat = 48,
    chdir = 49, fchmod = 52, fchown = 55, openat = 56, close = 57, pipe2 = 59,
    lseek = 62, read = 63, write = 64, pread64 = 67, pwrite64 = 68,
    fstat = 80, fsync = 82, fdatasync = 83, utimensat = 88, exit = 93,
    exit_group = 94, clock_gettime = 113, clock_nanosleep = 115, nanosleep = 101,
    futex = 98, sched_yield = 124, kill = 129, tgkill = 131, sigaltstack = 132,
    rt_sigaction = 134, rt_sigprocmask = 135, prctl = 167, getpid = 172,
    getppid = 173, getuid = 174, geteuid = 175, getgid = 176, getegid = 177,
    gettid = 178, fstatat = 79, getdents64 = 217, clone = 220, mmap = 222,
    mprotect = 226, madvise = 233, munmap = 215, msync = 227, readlinkat = 78,
    set_robust_list = 99, set_tid_address = 96, epoll_create1 = 20,
};

inline long sys6(long nr, long a, long b, long c, long d, long e, long f) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory", "cc");
    return x0;
}
inline long sys0(long n) { return sys6(n, 0, 0, 0, 0, 0, 0); }
inline long sys1(long n, long a) { return sys6(n, a, 0, 0, 0, 0, 0); }
inline long sys2(long n, long a, long b) { return sys6(n, a, b, 0, 0, 0, 0); }
inline long sys3(long n, long a, long b, long c) { return sys6(n, a, b, c, 0, 0, 0); }
inline long sys4(long n, long a, long b, long c, long d) { return sys6(n, a, b, c, d, 0, 0); }
inline long sys5(long n, long a, long b, long c, long long d, long e) {
    return sys6(n, a, b, c, d, e, 0);
}

}  // namespace lx
}  // namespace ik
}  // namespace idroid
