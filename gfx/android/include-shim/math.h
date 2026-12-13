#ifndef GFX_SHIM_MATH_H
#define GFX_SHIM_MATH_H
#ifdef __cplusplus
extern "C" {
#endif
/* macros come from the compiler so they work in C and C++ alike */
#define isfinite(x) __builtin_isfinite(x)
#define fabsf(x) __builtin_fabsf(x)
#define fabs(x) __builtin_fabs(x)
#ifdef __cplusplus
}
#endif
#endif
