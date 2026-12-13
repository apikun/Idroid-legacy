#ifndef GFX_SHIM_STDIO_H
#define GFX_SHIM_STDIO_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
#include <stdarg.h>
typedef struct _IO_FILE_FILE FILE;
int snprintf(char *str, size_t size, const char *format, ...);
int sscanf(const char *str, const char *format, ...);
typedef struct _IO_FILE_FILE FILE;
FILE *fopen(const char *path, const char *mode);
char *fgets(char *s, int size, FILE *stream);
int fclose(FILE *stream);
#ifdef __cplusplus
}
#endif
#endif
