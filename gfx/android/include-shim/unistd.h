#ifndef GFX_SHIM_UNISTD_H
#define GFX_SHIM_UNISTD_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
typedef long ssize_t;
int open(const char *path, int oflags, ...);
ssize_t read(int fd, void *buf, size_t n);
int close(int fd);
#ifdef __cplusplus
}
#endif
#endif
