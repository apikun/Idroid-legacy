// arch_aarch64.S — the only hand-written instructions in ikernel.
//
// ikernel runs guest code natively. Two pieces of assembly make that possible:
//
//   ik_svc_tramp        the fast-path syscall entry. Guest `svc #0x80` sites are
//                       rewritten to `b ik_svc_tramp_copy`, where a copy of
//                       this stub lives within branch range. It saves the whole
//                       register file in a GuestFrame, swaps in the kernel's
//                       thread pointer, calls the C dispatcher and restores.
//
//   ik_host_signal_entry the exception-path entry. Linux delivers the guest's
//                       faults (and the `brk #0x80` that remaining svc sites
//                       were rewritten to) to this shim, which installs the
//                       kernel thread pointer before any C runs.
//
// Frame layout (bytes): x0..x30 at 0..247, sp 248, nzcv 256, guest tp 264,
// v0..v31 at 272..783, fpsr 784, fpcr 788. sizeof(GuestFrame) == 792.
//
// x18 is the kernel thread pointer while guest code runs. Darwin reserves x18
// as the platform register, so no iOS user code depends on it.
//
// License: GPL-3.0 (to match upstream tiann/iDroid).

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

.macro SAVE_Q
    stp     q0, q1, [sp, #272]
    stp     q2, q3, [sp, #304]
    stp     q4, q5, [sp, #336]
    stp     q6, q7, [sp, #368]
    stp     q8, q9, [sp, #400]
    stp     q10, q11, [sp, #432]
    stp     q12, q13, [sp, #464]
    stp     q14, q15, [sp, #496]
    stp     q16, q17, [sp, #528]
    stp     q18, q19, [sp, #560]
    stp     q20, q21, [sp, #592]
    stp     q22, q23, [sp, #624]
    stp     q24, q25, [sp, #656]
    stp     q26, q27, [sp, #688]
    stp     q28, q29, [sp, #720]
    stp     q30, q31, [sp, #752]
    mrs     x9, fpsr
    mrs     x10, fpcr
    stp     w9, w10, [sp, #784]
.endm

.macro LOAD_Q
    ldp     q0, q1, [sp, #272]
    ldp     q2, q3, [sp, #304]
    ldp     q4, q5, [sp, #336]
    ldp     q6, q7, [sp, #368]
    ldp     q8, q9, [sp, #400]
    ldp     q10, q11, [sp, #432]
    ldp     q12, q13, [sp, #464]
    ldp     q14, q15, [sp, #496]
    ldp     q16, q17, [sp, #528]
    ldp     q18, q19, [sp, #560]
    ldp     q20, q21, [sp, #592]
    ldp     q22, q23, [sp, #624]
    ldp     q24, q25, [sp, #656]
    ldp     q26, q27, [sp, #688]
    ldp     q28, q29, [sp, #720]
    ldp     q30, q31, [sp, #752]
    ldp     w9, w10, [sp, #784]
    msr     fpsr, x9
    msr     fpcr, x10
.endm

.macro SAVE_X
    stp     x0, x1, [sp, #0]
    stp     x2, x3, [sp, #16]
    stp     x4, x5, [sp, #32]
    stp     x6, x7, [sp, #48]
    stp     x8, x9, [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x19, x20, [sp, #144]
    stp     x21, x22, [sp, #160]
    stp     x23, x24, [sp, #176]
    stp     x25, x26, [sp, #192]
    stp     x27, x28, [sp, #208]
    stp     x29, x30, [sp, #224]
.endm

.macro LOAD_X
    ldp     x0, x1, [sp, #0]
    ldp     x2, x3, [sp, #16]
    ldp     x4, x5, [sp, #32]
    ldp     x6, x7, [sp, #48]
    ldp     x8, x9, [sp, #64]
    ldp     x10, x11, [sp, #80]
    ldp     x12, x13, [sp, #96]
    ldp     x14, x15, [sp, #112]
    ldp     x16, x17, [sp, #128]
    ldp     x19, x20, [sp, #144]
    ldp     x21, x22, [sp, #160]
    ldp     x23, x24, [sp, #176]
    ldp     x25, x26, [sp, #192]
    ldp     x27, x28, [sp, #208]
    ldp     x29, x30, [sp, #224]
.endm

// Fast-path syscall entry. x16 holds the Darwin syscall/trap number.
    .globl ik_svc_tramp
    .type ik_svc_tramp, %function
ik_svc_tramp:
    sub     sp, sp, #792
    SAVE_X
    add     x9, sp, #792
    str     x9, [sp, #248]                 // guest sp
    mrs     x9, nzcv
    str     x9, [sp, #256]
    mrs     x9, tpidr_el0
    str     x9, [sp, #264]                 // guest thread pointer
    SAVE_Q

    ldr     x9, [x18, #IK_THREAD_KTP]
    msr     tpidr_el0, x9                  // kernel thread pointer
    mov     x9, sp
    str     x9, [x18, #IK_THREAD_FRAME]
    mov     x0, x18
    mov     w1, #1
    strb    w1, [x18, #IK_THREAD_IN_KERNEL]
    bl      ik_syscall_from_frame
    strb    wzr, [x18, #IK_THREAD_IN_KERNEL]

    ldr     x9, [sp, #264]
    msr     tpidr_el0, x9
    ldr     x9, [sp, #256]
    msr     nzcv, x9
    ldrb    w10, [x18, #IK_THREAD_RESTORE]
    cbnz    w10, 2f                        // signal return: sp and pc come from the frame

    ldr     w10, [x18, #IK_THREAD_ERR]
    mrs     x9, nzcv
    cbz     w10, 1f
    orr     x9, x9, #(1 << 29)             // error: carry set, x0 = errno
    b       4f
1:
    bic     x9, x9, #(1 << 29)             // success: carry clear
4:
    msr     nzcv, x9
    LOAD_Q
    LOAD_X
    add     sp, sp, #792
    ret

2:
    msr     nzcv, x9
    LOAD_Q
    LOAD_X
    ldr     x9, [sp, #248]
    mov     sp, x9
    ret
    .globl ik_svc_tramp_end
ik_svc_tramp_end:
    .size ik_svc_tramp, . - ik_svc_tramp

// void ik_enter_thread(Thread* kt x0, uint64_t pc x1, uint64_t sp x2, const uint64_t regs[6] x3)
    .globl ik_enter_thread
    .type ik_enter_thread, %function
ik_enter_thread:
    ldp     x4, x5, [x3]
    ldp     x6, x7, [x3, #16]
    ldp     x8, x9, [x3, #32]
    mov     x11, x1
    mov     x18, x0
    msr     tpidr_el0, xzr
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
    bl      ik_host_signal_c
    ldr     x9, [x19, #IK_THREAD_GUEST_TP]
    msr     tpidr_el0, x9
    ldp     x29, x30, [sp, #16]
    ldp     x19, x20, [sp, #0]
    add     sp, sp, #64
    ret
    .size ik_host_signal_entry, . - ik_host_signal_entry

    .section .note.GNU-stack,"",%progbits
