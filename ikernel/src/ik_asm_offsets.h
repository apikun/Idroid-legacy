// ik_asm_offsets.h — Thread field offsets shared by the C++ kernel and
// arch_aarch64.S. Only preprocessor macros: included from both worlds.
#ifndef IK_ASM_OFFSETS_H
#define IK_ASM_OFFSETS_H

#define IK_THREAD_MAGIC 0
#define IK_THREAD_KTP 8
#define IK_THREAD_FRAME 16
#define IK_THREAD_ERR 24
#define IK_THREAD_RESTORE 28
#define IK_THREAD_IN_KERNEL 29
#define IK_THREAD_GUEST_TP 32
#define IK_THREAD_MAGIC_VALUE 0x494b544852444e31ull   // "IKTHRDN1"

#endif
