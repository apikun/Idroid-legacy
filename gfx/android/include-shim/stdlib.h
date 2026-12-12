#ifndef GFX_SHIM_STDLIB_H
#define GFX_SHIM_STDLIB_H
#include <stddef.h>
void *malloc(size_t);
void free(void *);
int abs(int);
long strtol(const char *nptr, char **endptr, int base);
#endif
