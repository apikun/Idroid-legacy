#ifndef GFX_SHIM_STDLIB_H
#define GFX_SHIM_STDLIB_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
void *malloc(size_t);
void *calloc(size_t nmemb, size_t size);
void free(void *);
int abs(int);
long strtol(const char *nptr, char **endptr, int base);
#ifdef __cplusplus
}
#endif
#endif
