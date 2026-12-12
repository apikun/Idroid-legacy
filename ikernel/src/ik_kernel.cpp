// ik_kernel.cpp — process-wide state, guest memory access, tracing and the
// syscall dispatcher (ARM64 build only).
//
// License: GPL-3.0 (to match upstream tiann/iDroid).
#include "ik_kernel.h"

#include <cstdlib>
#include <cstddef>
#include <cstring>

#include "ik_lx.h"

namespace idroid {
namespace ik {

static_assert(offsetof(Thread, magic) == IK_THREAD_MAGIC, "assembly offset");
static_assert(offsetof(Thread, ktp) == IK_THREAD_KTP, "assembly offset");
static_assert(offsetof(Thread, frame) == IK_THREAD_FRAME, "assembly offset");
static_assert(offsetof(Thread, err) == IK_THREAD_ERR, "assembly offset");
static_assert(offsetof(Thread, restore_all) == IK_THREAD_RESTORE, "assembly offset");
static_assert(offsetof(Thread, in_kernel) == IK_THREAD_IN_KERNEL, "assembly offset");
static_assert(offsetof(Thread, guest_tp) == IK_THREAD_GUEST_TP, "assembly offset");

Process* g_proc = nullptr;
KernelRanges g_kernel_ranges;

// ---- guest memory -------------------------------------------------------

void Regions::add(uint64_t start, uint64_t len) {
    if (len == 0) return;
    const uint64_t end = start + len;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = ranges_.upper_bound(start);
    if (it != ranges_.begin()) {
        auto prev = std::prev(it);
        if (prev->second >= start) it = prev;
    }
    uint64_t lo = start, hi = end;
    while (it != ranges_.end() && it->first <= hi) {
        lo = std::min(lo, it->first);
        hi = std::max(hi, it->second);
        it = ranges_.erase(it);
    }
    ranges_[lo] = hi;
}

void Regions::remove(uint64_t start, uint64_t len) {
    if (len == 0) return;
    const uint64_t end = start + len;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = ranges_.upper_bound(start);
    if (it != ranges_.begin()) {
        auto prev = std::prev(it);
        if (prev->second > start) it = prev;
    }
    while (it != ranges_.end() && it->first < end) {
        const uint64_t rs = it->first, re = it->second;
        it = ranges_.erase(it);
        if (rs < start) ranges_[rs] = start;
        if (re > end) ranges_[end] = re;
    }
}

bool Regions::valid(uint64_t addr, uint64_t len) const {
    if (len == 0) return true;
    if (addr + len < addr) return false;   // wraps
    std::lock_guard<std::mutex> lock(mu_);
    auto it = ranges_.upper_bound(addr);
    if (it == ranges_.begin()) return false;
    --it;
    return it->second >= addr + len;
}

bool ik_read(uint64_t addr, void* dst, size_t n) {
    if (n == 0) return true;
    if (!ik_valid(addr, n)) return false;
    memcpy(dst, (const void*)addr, n);
    return true;
}

bool ik_write(uint64_t addr, const void* src, size_t n) {
    if (n == 0) return true;
    if (!ik_valid(addr, n)) return false;
    memcpy((void*)addr, src, n);
    return true;
}

// ---- tracing ------------------------------------------------------------

namespace {
char* put(char* s, char* end, const char* text) {
    while (*text && s < end) *s++ = *text++;
    return s;
}
char* put_u(char* s, char* end, uint64_t v, bool hex = false, int digits = 0) {
    char tmp[24];
    int n = 0;
    if (hex) {
        do {
            tmp[n++] = "0123456789abcdef"[v & 15];
            v >>= 4;
        } while (v);
        while (n < digits && n < (int)sizeof(tmp)) tmp[n++] = '0';
        if (s < end) *s++ = '0';
        if (s < end) *s++ = 'x';
    } else {
        do {
            tmp[n++] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
    }
    while (n-- > 0 && s < end) *s++ = tmp[n];
    return s;
}
}  // namespace

void ik_trace(Thread* kt, const char* kind, long nr, const uint64_t* args, int nargs,
              uint64_t ret, int err) {
    Process& p = *kt->proc;
    {
        std::lock_guard<std::mutex> lock(p.count_mu);
        p.by_number[nr]++;
    }
    if (p.trace_fd < 0) return;
    char buf[640];
    char* s = buf;
    char* end = buf + sizeof(buf) - 2;
    std::lock_guard<std::mutex> lock(p.trace_mu);
    s = put(s, end, "{\"seq\":");
    s = put_u(s, end, ++p.trace_seq);
    s = put(s, end, ",\"tid\":");
    s = put_u(s, end, kt->tid);
    s = put(s, end, ",\"kind\":\"");
    s = put(s, end, kind);
    s = put(s, end, "\",\"nr\":");
    s = put_u(s, end, (uint64_t)nr);
    s = put(s, end, ",\"name\":\"");
    s = put(s, end, nr < 0 ? mach_trap_name((int)nr) : bsd_syscall_name((int)nr));
    s = put(s, end, "\",\"args\":[");
    for (int i = 0; i < nargs && i < 6; ++i) {
        if (i) s = put(s, end, ",");
        s = put_u(s, end, args[i]);
    }
    s = put(s, end, "],\"ret\":");
    s = put_u(s, end, ret);
    s = put(s, end, ",\"errno\":");
    s = put_u(s, end, (uint64_t)err);
    s = put(s, end, "}\n");
    lx::sys3(lx::write, p.trace_fd, (long)buf, s - buf);
}

void ik_trace_exit(int status, const char* reason) {
    Process& p = *g_proc;
    if (p.trace_fd < 0) return;
    char buf[640];
    char* s = buf;
    char* end = buf + sizeof(buf) - 2;
    std::lock_guard<std::mutex> lock(p.trace_mu);
    s = put(s, end, "{\"kind\":\"summary\",\"status\":");
    s = put_u(s, end, (uint64_t)status);
    s = put(s, end, ",\"reason\":\"");
    s = put(s, end, reason);
    s = put(s, end, "\",\"bsd\":");
    s = put_u(s, end, p.n_bsd);
    s = put(s, end, ",\"traps\":");
    s = put_u(s, end, p.n_traps);
    s = put(s, end, ",\"via_fast\":");
    s = put_u(s, end, p.n_fast);
    s = put(s, end, ",\"via_brk\":");
    s = put_u(s, end, p.n_brk);
    s = put(s, end, ",\"faults\":");
    s = put_u(s, end, p.n_faults);
    s = put(s, end, ",\"signals\":");
    s = put_u(s, end, p.n_signals);
    s = put(s, end, ",\"unimplemented\":");
    s = put_u(s, end, p.n_unimplemented);
    s = put(s, end, ",\"distinct\":[");
    bool first = true;
    for (const auto& kv : p.by_number) {
        if (!first) s = put(s, end, ",");
        first = false;
        s = put(s, end, "{\"nr\":");
        s = put_u(s, end, (uint64_t)kv.first);
        s = put(s, end, ",\"count\":");
        s = put_u(s, end, kv.second);
        s = put(s, end, "}");
        if (s > end - 48) break;
    }
    s = put(s, end, "]}\n");
    lx::sys3(lx::write, p.trace_fd, (long)buf, s - buf);
}

void ik_die(const char* why, long code) {
    if (g_proc) {
        char buf[160];
        char* s = buf;
        const char* w = why;
        *s++ = 'i'; *s++ = 'k'; *s++ = 'e'; *s++ = 'r'; *s++ = 'n'; *s++ = 'e'; *s++ = 'l'; *s++ = ':'; *s++ = ' ';
        while (*w && s < buf + sizeof(buf) - 24) *s++ = *w++;
        *s++ = ' '; *s++ = '(';
        // decimal code
        char tmp[24];
        int n = 0;
        unsigned long v = (unsigned long)code;
        do {
            tmp[n++] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        while (n-- > 0) *s++ = tmp[n];
        *s++ = ')'; *s++ = '\n';
        lx::sys3(lx::write, 2, (long)buf, s - buf);
        ik_trace_exit((int)code, why);
    }
    lx::sys1(lx::exit_group, code);
}

// ---- dispatch -----------------------------------------------------------

uint64_t ik_dispatch(Thread* kt, long nr, uint64_t a0, uint64_t a1, uint64_t a2,
                     uint64_t a3, uint64_t a4, uint64_t a5) {
    Process& p = *kt->proc;
    kt->err = 0;
    kt->restore_all = 0;
    const uint64_t args[6] = {a0, a1, a2, a3, a4, a5};
    const char* kind;
    uint64_t ret;
    if (nr < 0 && nr >= -128) {
        kind = "trap";
        ret = ik_mach(kt, (int)nr, a0, a1, a2, a3, a4, a5);
    } else if (nr >= 0 && nr < 512) {   // 0 = the indirect syscall syscall(nr, ...)
        kind = "bsd";
        ret = ik_bsd(kt, nr, a0, a1, a2, a3, a4, a5);
    } else {
        kind = "unknown";
        p.n_unimplemented++;
        ret = ik_fail(kt, D_ENOSYS);
    }
    ik_trace(kt, kind, nr, args, 6, ret, (int)kt->err);
    return ret;
}

void ik_syscall_from_frame(Thread* kt) {
    GuestFrame* f = kt->frame;
    // The hidden arm64 thread_set_tsd_base syscall: the real libsystem_kernel
    // stub issues `mov w16, #0x80000000; svc #0x80` (measured at
    // libsystem_pthread+0x153c, called from _pthread_set_self). The w16 value
    // must NOT be sign-extended, so it is matched here before the mach-trap
    // normalization below. xnu writes tpidrro_el0; ikernel stores the guest
    // self pointer in kt->guest_tp, which ik_host_signal_entry reloads into
    // tpidr_el0 on every resume.
    if ((uint32_t)f->x[16] == 0x80000000) {
        kt->guest_tp = f->x[0];
        kt->err = 0;
        f->x[0] = 0;
        f->nzcv &= ~(1ull << 29);
        ik_trace(kt, "bsd", 0x80000000, f->x, 6, 0, 0);
        ik_check_signals(kt);
        return;
    }
    // The guest ABI writes the number into w16: negative (Mach trap) numbers
    // must be sign-extended from 32 bits, not zero-extended (the real
    // libsystem_kernel uses mov w16, #-3 for the mach_absolute_time fallback).
    const long nr = (long)(int32_t)f->x[16];
    const uint64_t ret = ik_dispatch(kt, nr, f->x[0], f->x[1], f->x[2], f->x[3], f->x[4], f->x[5]);
    // sigreturn and signal delivery rewrite the frame itself; otherwise the
    // result (or the positive errno) goes to x0 and pending signals run.
    if (!kt->restore_all) {
        f->x[0] = kt->err ? (uint64_t)kt->err : ret;
        // BSD convention: positive errno with the carry flag set on error.
        if (kt->err) f->nzcv |= 1ull << 29;
        else f->nzcv &= ~(1ull << 29);
        ik_check_signals(kt);
    }
}

}  // namespace ik
}  // namespace idroid
