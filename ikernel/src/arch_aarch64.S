// arch_aarch64.S — the only hand-written instructions in ikernel.
//
// Guest code runs natively with x18 holding the kernel thread pointer (Darwin
// reserves x18 as the platform register, so no iOS user code depends on it).
//
// Syscalls: every guest `svc #0x80` site is rewritten to `brk #0x80` and the
// resulting SIGTRAP is delivered to ik_host_signal_entry, which installs the
// kernel thread pointer before any C runs and resumes the guest through the
// rewritten Linux context. (A branch-to-trampoline fast path was designed and
// shelved: a shared trampoline cannot both preserve the guest's lr and return
// to the instruction after the patched site; see the M3 architecture notes.)
//
// License: GPL-3.0 (to match upstream tiann/iDroid).

#include "ik_asm_offsets.h"

    .text
    .balign 4

// void ik_enter_guest(Thread* kt x0, uint64_t pc x1, uint64_t sp x2, uint64_t tp x3)
    .globl ik_enter_guest
    .type ik_enter_guest, %function
ik_enter_guest:
    mov     x18, x0
    msr     tpidr_el0, x3
    mov     sp, x2
    strb    wzr, [x18, #IK_THREAD_IN_KERNEL]
    br      x1
    .size ik_enter_guest, . - ik_enter_guest

// void ik_enter_thread(Thread* kt x0, uint64_t pc x1, uint64_t sp x2, const uint64_t regs[6] x3)
    .globl ik_enter_thread
    .type ik_enter_thread, %function
ik_enter_thread:
    ldp     x4, x5, [x3]
    ldp     x6, x7, [x3, #16]
    ldp     x8, x9, [x3, #32]
    mov     x11, x1
    mov     x18, x0
    // x4 still holds regs[0] = the new pthread block; the real 11D257
    // libpthread reads the self pointer from the TLS register (tpidrro_el0,
    // redirected to tpidr_el0 by patch_sites), so the child enters with the
    // self pointer already installed.
    msr     tpidr_el0, x4
    mov     sp, x2
    strb    wzr, [x18, #IK_THREAD_IN_KERNEL]
    mov     x0, x4
    mov     x1, x5
    mov     x2, x6
    mov     x3, x7
    mov     x4, x8
    mov     x5, x9
    br      x11
    .size ik_enter_thread, . - ik_enter_thread

// int ik_host_signal_entry(int sig x0, siginfo_t* x1, void* ucontext x2)
// Returns to the Linux restorer, which resumes the (possibly rewritten) context.
    .globl ik_host_signal_entry
    .type ik_host_signal_entry, %function
ik_host_signal_entry:
    sub     sp, sp, #64
    stp     x19, x20, [sp, #0]
    stp     x29, x30, [sp, #16]
    mov     x19, x18                       // kt
    mov     x20, x0                        // sig
    ldr     x10, [x19, #IK_THREAD_KTP]
    mrs     x9, tpidr_el0
    str     x9, [x19, #IK_THREAD_GUEST_TP]
    msr     tpidr_el0, x10
    mov     x3, x2                         // ucontext
    mov     x2, x1                         // siginfo
    mov     x0, x19                        // kt
    mov     x1, x20                        // sig
    bl      ik_host_signal_c_shim
    ldr     x9, [x19, #IK_THREAD_GUEST_TP]
    msr     tpidr_el0, x9
    ldp     x29, x30, [sp, #16]
    ldp     x19, x20, [sp, #0]
    add     sp, sp, #64
    ret
    .size ik_host_signal_entry, . - ik_host_signal_entry

    .section .note.GNU-stack,"",%progbits
