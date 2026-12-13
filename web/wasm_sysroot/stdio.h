#ifndef BLOOM_WASM_STDIO_H
#define BLOOM_WASM_STDIO_H

#include <stdarg.h>
#include <stddef.h>

#define SEEK_SET 0
#define SEEK_END 2

typedef struct {
    int unused;
} FILE;

extern FILE *stderr;

int    snprintf(char *str, size_t size, const char *format, ...);
int    vsnprintf(char *str, size_t size, const char *format, va_list ap);
FILE  *fopen(const char *path, const char *mode);
int    fclose(FILE *fp);
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *fp);
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp);
int    fseek(FILE *fp, long offset, int whence);
long   ftell(FILE *fp);
int    fprintf(FILE *fp, const char *format, ...);

#endif
