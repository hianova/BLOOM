/* Freestanding C17 libc & math micro-runtime for wasm32 builds of BLOOM Layer 0/1. */
#include <stddef.h>
#include <stdint.h>

#ifdef __wasm__

#include <stdarg.h>
#include "math.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"

extern unsigned char __heap_base;

#define BLOOM_WASM_PAGE_SIZE 65536u
#define BLOOM_WASM_ALIGN     16u

typedef struct WasmBlk {
    uint32_t size;
    uint32_t is_free;
    struct WasmBlk *next;
    struct WasmBlk *prev;
} WasmBlk;

static uintptr_t g_heap_cur = 0u;
static uintptr_t g_heap_end = 0u;
static WasmBlk  *g_head = NULL;
static WasmBlk  *g_tail = NULL;

static FILE g_stderr_dummy = {0};
FILE *stderr = &g_stderr_dummy;

static size_t align_up(size_t n, size_t a) {
    return (n + a - 1u) & ~(a - 1u);
}

static int ensure_heap_space(size_t need_bytes) {
    if (g_heap_cur == 0u) {
        uintptr_t base = (uintptr_t)align_up((size_t)(uintptr_t)&__heap_base, BLOOM_WASM_ALIGN);
        uintptr_t cur_bytes = (uintptr_t)__builtin_wasm_memory_size(0) * BLOOM_WASM_PAGE_SIZE;
        g_heap_cur = base;
        g_heap_end = cur_bytes;
    }
    if (need_bytes > (size_t)0x40000000u) return 0;
    if (g_heap_cur + need_bytes <= g_heap_end) return 1;
    size_t missing = (g_heap_cur + need_bytes) - g_heap_end;
    size_t pages = (missing + BLOOM_WASM_PAGE_SIZE - 1u) / BLOOM_WASM_PAGE_SIZE;
    long prev_pages = __builtin_wasm_memory_grow(0, pages);
    if (prev_pages < 0) return 0;
    g_heap_end = (uintptr_t)__builtin_wasm_memory_size(0) * BLOOM_WASM_PAGE_SIZE;
    return (g_heap_cur + need_bytes <= g_heap_end);
}

void *malloc(size_t size) {
    size_t req = align_up(size ? size : 1u, BLOOM_WASM_ALIGN);
    for (WasmBlk *b = g_head; b != NULL; b = b->next) {
        if (b->is_free && b->size >= req) {
            if (b->size >= req + sizeof(WasmBlk) + BLOOM_WASM_ALIGN) {
                WasmBlk *rest = (WasmBlk *)((uint8_t *)b + sizeof(WasmBlk) + req);
                rest->size = b->size - (uint32_t)req - (uint32_t)sizeof(WasmBlk);
                rest->is_free = 1u;
                rest->next = b->next;
                rest->prev = b;
                if (b->next) b->next->prev = rest;
                else g_tail = rest;
                b->next = rest;
                b->size = (uint32_t)req;
            }
            b->is_free = 0u;
            return (uint8_t *)b + sizeof(WasmBlk);
        }
    }
    size_t total = sizeof(WasmBlk) + req;
    if (!ensure_heap_space(total)) return NULL;
    WasmBlk *nb = (WasmBlk *)(void *)g_heap_cur;
    g_heap_cur += total;
    nb->size = (uint32_t)req;
    nb->is_free = 0u;
    nb->next = NULL;
    nb->prev = g_tail;
    if (g_tail) g_tail->next = nb;
    else g_head = nb;
    g_tail = nb;
    return (uint8_t *)nb + sizeof(WasmBlk);
}

void *calloc(size_t nmemb, size_t size) {
    if (nmemb != 0u && size > ((size_t)0x3FFFFFFFu) / nmemb) return NULL;
    size_t tot = nmemb * size;
    void *p = malloc(tot);
    if (p) memset(p, 0, tot);
    return p;
}

void free(void *ptr) {
    if (!ptr) return;
    WasmBlk *b = (WasmBlk *)((uint8_t *)ptr - sizeof(WasmBlk));
    b->is_free = 1u;
    if (b->next && b->next->is_free) {
        WasmBlk *nx = b->next;
        b->size += (uint32_t)sizeof(WasmBlk) + nx->size;
        b->next = nx->next;
        if (b->next) b->next->prev = b;
        else g_tail = b;
    }
    if (b->prev && b->prev->is_free) {
        WasmBlk *pv = b->prev;
        pv->size += (uint32_t)sizeof(WasmBlk) + b->size;
        pv->next = b->next;
        if (pv->next) pv->next->prev = pv;
        else g_tail = pv;
    }
}

void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0u) { free(ptr); return NULL; }
    WasmBlk *b = (WasmBlk *)((uint8_t *)ptr - sizeof(WasmBlk));
    if (b->size >= size) return ptr;
    void *np = malloc(size);
    if (!np) return NULL;
    memcpy(np, ptr, b->size);
    free(ptr);
    return np;
}

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) d[i] = s[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (size_t i = 0u; i < n; ++i) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0u; --i) d[i - 1u] = s[i - 1u];
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    for (size_t i = 0u; i < n; ++i) d[i] = v;
    return dst;
}

int memcmp(const void *s1, const void *s2, size_t n) {
    const uint8_t *a = (const uint8_t *)s1;
    const uint8_t *b = (const uint8_t *)s2;
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) return (a[i] < b[i]) ? -1 : 1;
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t n = 0u;
    while (s && s[n] != '\0') n++;
    return n;
}

int strcmp(const char *s1, const char *s2) {
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return (int)(uint8_t)*s1 - (int)(uint8_t)*s2;
}

int strncmp(const char *s1, const char *s2, size_t n) {
    for (size_t i = 0u; i < n; ++i) {
        if (s1[i] != s2[i] || s1[i] == '\0') {
            return (int)(uint8_t)s1[i] - (int)(uint8_t)s2[i];
        }
    }
    return 0;
}

char *strchr(const char *s, int c) {
    char ch = (char)c;
    while (*s) {
        if (*s == ch) return (char *)s;
        s++;
    }
    return (ch == '\0') ? (char *)s : NULL;
}

int abs(int j) { return j < 0 ? -j : j; }

unsigned long strtoul(const char *nptr, char **endptr, int base) {
    const char *p = nptr;
    while (*p == ' ' || *p == '\t' || *p == '\n') p++;
    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
        else base = 10;
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }
    unsigned long acc = 0u;
    const char *start = p;
    while (*p) {
        int d = -1;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'z') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'Z') d = *p - 'A' + 10;
        if (d < 0 || d >= base) break;
        acc = acc * (unsigned long)base + (unsigned long)d;
        p++;
    }
    if (endptr) *endptr = (char *)(p == start ? nptr : p);
    return acc;
}

static void swap_bytes(uint8_t *a, uint8_t *b, size_t sz) {
    for (size_t i = 0u; i < sz; ++i) {
        uint8_t t = a[i]; a[i] = b[i]; b[i] = t;
    }
}

void qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *)) {
    if (!base || nmemb < 2u || size == 0u || !compar) return;
    uint8_t *arr = (uint8_t *)base;
    /* Iterative heapsort for guaranteed O(n log n) with zero stack growth */
    for (size_t start = nmemb / 2u; start > 0u; --start) {
        size_t root = start - 1u;
        while (root * 2u + 1u < nmemb) {
            size_t child = root * 2u + 1u;
            if (child + 1u < nmemb && compar(arr + child * size, arr + (child + 1u) * size) < 0) {
                child++;
            }
            if (compar(arr + root * size, arr + child * size) >= 0) break;
            swap_bytes(arr + root * size, arr + child * size, size);
            root = child;
        }
    }
    for (size_t end = nmemb - 1u; end > 0u; --end) {
        swap_bytes(arr, arr + end * size, size);
        size_t root = 0u;
        while (root * 2u + 1u < end) {
            size_t child = root * 2u + 1u;
            if (child + 1u < end && compar(arr + child * size, arr + (child + 1u) * size) < 0) {
                child++;
            }
            if (compar(arr + root * size, arr + child * size) >= 0) break;
            swap_bytes(arr + root * size, arr + child * size, size);
            root = child;
        }
    }
}

typedef struct {
    char  *buf;
    size_t cap;
    size_t pos;
}FmtOut;

static void fmt_putc(FmtOut *o, char c) {
    if (o->buf && o->pos + 1u < o->cap) o->buf[o->pos] = c;
    o->pos++;
}

static void fmt_u64(FmtOut *o, uint64_t v, unsigned base, int upper, int width, char pad) {
    char tmp[32];
    int len = 0;
    const char *digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0u) tmp[len++] = '0';
    while (v > 0u && len < 32) { tmp[len++] = digs[v % base]; v /= base; }
    for (int i = len; i < width; ++i) fmt_putc(o, pad);
    for (int i = len - 1; i >= 0; --i) fmt_putc(o, tmp[i]);
}

int vsnprintf(char *str, size_t size, const char *format, va_list ap) {
    FmtOut o = {str, size, 0u};
    const char *p = format ? format : "";
    while (*p) {
        if (*p != '%') { fmt_putc(&o, *p++); continue; }
        p++;
        char pad = ' ';
        if (*p == '0') { pad = '0'; p++; }
        int width = 0;
        while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); p++; }
        int prec = -1;
        if (*p == '.') {
            p++; prec = 0;
            while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); p++; }
        }
        int longs = 0;
        while (*p == 'l') { longs++; p++; }
        if (*p == 'z') { longs = 1; p++; }
        char sp = *p ? *p++ : '\0';
        if (sp == '%') {
            fmt_putc(&o, '%');
        } else if (sp == 'c') {
            fmt_putc(&o, (char)va_arg(ap, int));
        } else if (sp == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) fmt_putc(&o, *s++);
        } else if (sp == 'd' || sp == 'i') {
            int64_t v = (longs >= 2) ? va_arg(ap, int64_t)
                      : ((longs == 1) ? (int64_t)va_arg(ap, long) : (int64_t)va_arg(ap, int));
            if (v < 0) { fmt_putc(&o, '-'); fmt_u64(&o, (uint64_t)(-v), 10u, 0, width > 0 ? width - 1 : 0, pad); }
            else fmt_u64(&o, (uint64_t)v, 10u, 0, width, pad);
        } else if (sp == 'u' || sp == 'x' || sp == 'X') {
            uint64_t v = (longs >= 2) ? va_arg(ap, uint64_t)
                       : ((longs == 1) ? (uint64_t)va_arg(ap, unsigned long) : (uint64_t)va_arg(ap, unsigned));
            fmt_u64(&o, v, (sp == 'u') ? 10u : 16u, (sp == 'X'), width, pad);
        } else if (sp == 'f' || sp == 'g') {
            double dv = va_arg(ap, double);
            if (dv < 0.0) { fmt_putc(&o, '-'); dv = -dv; }
            int p_use = (prec >= 0 && prec <= 6) ? prec : 2;
            uint64_t mul = 1u;
            for (int i = 0; i < p_use; ++i) mul *= 10u;
            uint64_t iv = (uint64_t)(dv * (double)mul + 0.5);
            fmt_u64(&o, iv / mul, 10u, 0, 0, ' ');
            if (p_use > 0) {
                fmt_putc(&o, '.');
                fmt_u64(&o, iv % mul, 10u, 0, p_use, '0');
            }
        }
    }
    if (str && size > 0u) {
        size_t term = (o.pos < size) ? o.pos : (size - 1u);
        str[term] = '\0';
    }
    return (int)o.pos;
}

int snprintf(char *str, size_t size, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = vsnprintf(str, size, format, ap);
    va_end(ap);
    return r;
}

FILE *fopen(const char *path, const char *mode) { (void)path; (void)mode; return NULL; }
int fclose(FILE *fp) { (void)fp; return 0; }
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *fp) { (void)ptr; (void)size; (void)nmemb; (void)fp; return 0u; }
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp) { (void)ptr; (void)size; (void)nmemb; (void)fp; return 0u; }
int fseek(FILE *fp, long offset, int whence) { (void)fp; (void)offset; (void)whence; return -1; }
long ftell(FILE *fp) { (void)fp; return -1; }
int fprintf(FILE *fp, const char *format, ...) { (void)fp; (void)format; return 0; }

float fabsf(float x) { return __builtin_fabsf(x); }
float sqrtf(float x) { return (x > 0.0f) ? __builtin_sqrtf(x) : 0.0f; }
float floorf(float x) { return __builtin_floorf(x); }
float ceilf(float x) { return __builtin_ceilf(x); }
double fabs(double x) { return __builtin_fabs(x); }
double sqrt(double x) { return (x > 0.0) ? __builtin_sqrt(x) : 0.0; }
double floor(double x) { return __builtin_floor(x); }
float roundf(float x) { return (x >= 0.0f) ? floorf(x + 0.5f) : ceilf(x - 0.5f); }
long lroundf(float x) { return (long)roundf(x); }
long lround(double x) { return (long)((x >= 0.0) ? floor(x + 0.5) : __builtin_ceil(x - 0.5)); }
int isfinite(double x) { return __builtin_isfinite(x); }
int isnan(double x) { return __builtin_isnan(x); }

float fmodf(float x, float y) {
    if (y == 0.0f) return 0.0f;
    float q = x / y;
    float iq = (q >= 0.0f) ? floorf(q) : ceilf(q);
    return x - iq * y;
}

static float trig_reduce_pi(float x, int *quad) {
    const float kHalfPi = 1.5707963267948966f;
    float n = roundf(x * 0.6366197723675814f);
    *quad = ((int)n) & 3;
    return x - n * kHalfPi;
}

static float sin_poly(float r) {
    float r2 = r * r;
    return r * (1.0f + r2 * (-0.16666667f + r2 * (0.0083333310f - r2 * 0.00019840874f)));
}

static float cos_poly(float r) {
    float r2 = r * r;
    return 1.0f + r2 * (-0.5f + r2 * (0.04166664f - r2 * 0.0013888397f));
}

float sinf(float x) {
    int q = 0;
    float r = trig_reduce_pi(x, &q);
    switch (q) {
        case 0: return sin_poly(r);
        case 1: return cos_poly(r);
        case 2: return -sin_poly(r);
        default: return -cos_poly(r);
    }
}

float cosf(float x) {
    int q = 0;
    float r = trig_reduce_pi(x, &q);
    switch (q) {
        case 0: return cos_poly(r);
        case 1: return -sin_poly(r);
        case 2: return -cos_poly(r);
        default: return sin_poly(r);
    }
}

float tanf(float x) {
    float c = cosf(x);
    if (fabsf(c) < 1e-6f) c = (c >= 0.0f) ? 1e-6f : -1e-6f;
    return sinf(x) / c;
}

static float atan_poly_unit(float x) {
    float ax = fabsf(x);
    int inv = (ax > 1.0f);
    float z = inv ? (1.0f / ax) : ax;
    float z2 = z * z;
    /* Degree-7 minimax approximation for atan(z) on [0, 1] */
    float a = z * (0.99997726f + z2 * (-0.33262347f + z2 * (0.19354346f + z2 * (-0.11643287f + z2 * (0.05265332f - 0.01172120f * z2)))));
    if (inv) a = 1.57079632679f - a;
    return (x < 0.0f) ? -a : a;
}

float atan2f(float y, float x) {
    const float kPi = 3.14159265359f;
    const float kHalfPi = 1.57079632679f;
    if (x > 0.0f) return atan_poly_unit(y / x);
    if (x < 0.0f) return atan_poly_unit(y / x) + (y >= 0.0f ? kPi : -kPi);
    if (y > 0.0f) return kHalfPi;
    if (y < 0.0f) return -kHalfPi;
    return 0.0f;
}

float asinf(float x) {
    if (x <= -1.0f) return -1.57079632679f;
    if (x >= 1.0f) return 1.57079632679f;
    return atan2f(x, sqrtf(1.0f - x * x));
}

float acosf(float x) {
    if (x <= -1.0f) return 3.14159265359f;
    if (x >= 1.0f) return 0.0f;
    return atan2f(sqrtf(1.0f - x * x), x);
}

float expf(float x) {
    if (x > 88.0f) x = 88.0f;
    if (x < -88.0f) return 0.0f;
    const float kLn2 = 0.69314718056f;
    int k = (int)roundf(x / kLn2);
    float r = x - (float)k * kLn2;
    float p = 1.0f + r * (1.0f + r * (0.5f + r * (0.16666667f + r * (0.04166667f + r * 0.00833333f))));
    union { float f; uint32_t u; } sc;
    int ek = k + 127;
    if (ek <= 0) return 0.0f;
    if (ek >= 255) ek = 254;
    sc.u = (uint32_t)ek << 23u;
    return p * sc.f;
}

static float logf_pos(float x) {
    if (x <= 0.0f) return -88.0f;
    union { float f; uint32_t u; } v;
    v.f = x;
    int e = (int)((v.u >> 23u) & 0xFFu) - 127;
    v.u = (v.u & 0x007FFFFFu) | (127u << 23u);
    float m = v.f;
    if (m > 1.41421356f) { m *= 0.5f; e += 1; }
    float t = (m - 1.0f) / (m + 1.0f);
    float t2 = t * t;
    float l = 2.0f * t * (1.0f + t2 * (0.33333333f + t2 * (0.2f + t2 * 0.14285714f)));
    return l + (float)e * 0.69314718056f;
}

float powf(float x, float y) {
    if (x <= 0.0f) return (y == 0.0f) ? 1.0f : 0.0f;
    return expf(y * logf_pos(x));
}

float tanhf(float x) {
    if (x > 10.0f) return 1.0f;
    if (x < -10.0f) return -1.0f;
    float e2 = expf(2.0f * x);
    return (e2 - 1.0f) / (e2 + 1.0f);
}

#else

uint32_t bloom_wasm_rt_host_stub(void) { return 1u; }

#endif
