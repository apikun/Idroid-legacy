// Guest-side syscall stubs for the freestanding test programs (Darwin ABI).
#ifndef GUEST_SYSCALL_H
#define GUEST_SYSCALL_H

// Kernel ABI: number in x16, `svc #0x80`. BSD syscalls return a positive errno
// in x0 with the carry flag set on error (libsystem_kernel's cerror then stores
// errno and returns -1). Mach traps return a raw kern_return_t with no carry.
extern long g_errno;
extern unsigned int g_carry;

static inline long syscall6(long nr, long a, long b, long c, long d, long e, long f) {
    register long x16 __asm__("x16") = nr;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    unsigned long flags;
    __asm__ volatile("svc #0x80\n\tmrs %[f], nzcv"
                     : "+r"(x0), [f] "=r"(flags)
                     : "r"(x16), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    g_carry = (unsigned int)((flags >> 29) & 1);  // NZCV.C
    return x0;
}

// GNU comma-swallowing so TRAP(nr) with no arguments still pads to six.
#define _SIX_G(_, a, b, c, d, e, f, ...) a, b, c, d, e, f
#define _PAD6(...) _SIX_G(, ##__VA_ARGS__, 0, 0, 0, 0, 0, 0)
#define _EIGHT_G(_, a, b, c, d, e, f, g, h, ...) a, b, c, d, e, f, g, h
#define _PAD8(...) _EIGHT_G(, ##__VA_ARGS__, 0, 0, 0, 0, 0, 0, 0, 0)

// BSD syscall: returns -1 and sets g_errno on failure. Up to six arguments.
#define SYS(nr, ...)                                                                       \
    ({                                                                                     \
        long _a[6] = {_PAD6(__VA_ARGS__)};                                                 \
        long _r = syscall6((nr), _a[0], _a[1], _a[2], _a[3], _a[4], _a[5]);               \
        if (g_carry) {                                                                     \
            g_errno = _r;                                                                  \
            _r = -1;                                                                       \
        }                                                                                  \
        _r;                                                                                \
    })

// Mach trap: returns the raw kern_return_t (no carry convention).
#define TRAP(nr, ...) SYS(nr, __VA_ARGS__)

#endif

// Eight-argument form (psynch_cvwait's sec/nsec ride in x6/x7).
static inline long syscall8(long nr, long a, long b, long c, long d, long e, long f, long g, long h) {
    register long x16 __asm__("x16") = nr;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    register long x6 __asm__("x6") = g;
    register long x7 __asm__("x7") = h;
    unsigned long flags;
    __asm__ volatile("svc #0x80\n\tmrs %[f], nzcv"
                     : "+r"(x0), [f] "=r"(flags)
                     : "r"(x16), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x7)
                     : "memory");
    g_carry = (unsigned int)((flags >> 29) & 1);
    return x0;
}

#define SYS8(nr, ...)                                                                       \
    ({                                                                                      \
        long _a[8] = {_PAD8(__VA_ARGS__)};                                                  \
        long _r = syscall8((nr), _a[0], _a[1], _a[2], _a[3], _a[4], _a[5], _a[6], _a[7]);  \
        if (g_carry) {                                                                      \
            g_errno = _r;                                                                   \
            _r = -1;                                                                        \
        }                                                                                   \
        _r;                                                                                 \
    })
