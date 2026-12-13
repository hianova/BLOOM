#ifndef BLOOM_WASM_STDLIB_H
#define BLOOM_WASM_STDLIB_H

#include <stddef.h>
#include <stdint.h>

void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void  free(void *ptr);
void  qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *));
int   abs(int j);
unsigned long strtoul(const char *nptr, char **endptr, int base);

#endif
