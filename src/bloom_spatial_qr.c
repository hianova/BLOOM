#include "bloom_spatial_qr.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ============================================================================
 * Constants & Static Freestanding Scratch (zero malloc/free, stack <= 4 KB)
 * ============================================================================ */

#define SQR_WORK_MAX_W    640u
#define SQR_WORK_MAX_H    480u
#define SQR_WORK_PIX      (SQR_WORK_MAX_W * SQR_WORK_MAX_H)
#define SQR_SPAN_CAP      16384u
#define SQR_MAX_BLOBS     128u
#define SQR_MAX_RINGS     48u
#define SQR_PI_F          3.14159265358979323846f

typedef struct {
    float    cx;
    float    cy;
    uint32_t area;
    uint32_t min_x;
    uint32_t min_y;
    uint32_t max_x;
    uint32_t max_y;
    bool     has_hole;
    float    hole_cx;
    float    hole_cy;
    uint32_t hole_area;
} SqrBlob;

typedef struct {
    uint16_t y;
    uint16_t lx;
    uint16_t rx;
} SqrSpan;

static uint8_t  s_gray[SQR_WORK_PIX];
static uint8_t  s_bin[SQR_WORK_PIX];
static uint32_t s_integ[(SQR_WORK_MAX_W + 1u) * (SQR_WORK_MAX_H + 1u)];
static SqrSpan  s_spans[SQR_SPAN_CAP];
static SqrBlob  s_blobs[SQR_MAX_BLOBS];

/* GF(256) with primitive polynomial 0x11D (x^8 + x^4 + x^3 + x^2 + 1) */
static const uint8_t kGfExp[512] = {
    0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x1Du, 0x3Au, 0x74u, 0xE8u, 0xCDu, 0x87u, 0x13u, 0x26u,
    0x4Cu, 0x98u, 0x2Du, 0x5Au, 0xB4u, 0x75u, 0xEAu, 0xC9u, 0x8Fu, 0x03u, 0x06u, 0x0Cu, 0x18u, 0x30u, 0x60u, 0xC0u,
    0x9Du, 0x27u, 0x4Eu, 0x9Cu, 0x25u, 0x4Au, 0x94u, 0x35u, 0x6Au, 0xD4u, 0xB5u, 0x77u, 0xEEu, 0xC1u, 0x9Fu, 0x23u,
    0x46u, 0x8Cu, 0x05u, 0x0Au, 0x14u, 0x28u, 0x50u, 0xA0u, 0x5Du, 0xBAu, 0x69u, 0xD2u, 0xB9u, 0x6Fu, 0xDEu, 0xA1u,
    0x5Fu, 0xBEu, 0x61u, 0xC2u, 0x99u, 0x2Fu, 0x5Eu, 0xBCu, 0x65u, 0xCAu, 0x89u, 0x0Fu, 0x1Eu, 0x3Cu, 0x78u, 0xF0u,
    0xFDu, 0xE7u, 0xD3u, 0xBBu, 0x6Bu, 0xD6u, 0xB1u, 0x7Fu, 0xFEu, 0xE1u, 0xDFu, 0xA3u, 0x5Bu, 0xB6u, 0x71u, 0xE2u,
    0xD9u, 0xAFu, 0x43u, 0x86u, 0x11u, 0x22u, 0x44u, 0x88u, 0x0Du, 0x1Au, 0x34u, 0x68u, 0xD0u, 0xBDu, 0x67u, 0xCEu,
    0x81u, 0x1Fu, 0x3Eu, 0x7Cu, 0xF8u, 0xEDu, 0xC7u, 0x93u, 0x3Bu, 0x76u, 0xECu, 0xC5u, 0x97u, 0x33u, 0x66u, 0xCCu,
    0x85u, 0x17u, 0x2Eu, 0x5Cu, 0xB8u, 0x6Du, 0xDAu, 0xA9u, 0x4Fu, 0x9Eu, 0x21u, 0x42u, 0x84u, 0x15u, 0x2Au, 0x54u,
    0xA8u, 0x4Du, 0x9Au, 0x29u, 0x52u, 0xA4u, 0x55u, 0xAAu, 0x49u, 0x92u, 0x39u, 0x72u, 0xE4u, 0xD5u, 0xB7u, 0x73u,
    0xE6u, 0xD1u, 0xBFu, 0x63u, 0xC6u, 0x91u, 0x3Fu, 0x7Eu, 0xFCu, 0xE5u, 0xD7u, 0xB3u, 0x7Bu, 0xF6u, 0xF1u, 0xFFu,
    0xE3u, 0xDBu, 0xABu, 0x4Bu, 0x96u, 0x31u, 0x62u, 0xC4u, 0x95u, 0x37u, 0x6Eu, 0xDCu, 0xA5u, 0x57u, 0xAEu, 0x41u,
    0x82u, 0x19u, 0x32u, 0x64u, 0xC8u, 0x8Du, 0x07u, 0x0Eu, 0x1Cu, 0x38u, 0x70u, 0xE0u, 0xDDu, 0xA7u, 0x53u, 0xA6u,
    0x51u, 0xA2u, 0x59u, 0xB2u, 0x79u, 0xF2u, 0xF9u, 0xEFu, 0xC3u, 0x9Bu, 0x2Bu, 0x56u, 0xACu, 0x45u, 0x8Au, 0x09u,
    0x12u, 0x24u, 0x48u, 0x90u, 0x3Du, 0x7Au, 0xF4u, 0xF5u, 0xF7u, 0xF3u, 0xFBu, 0xEBu, 0xCBu, 0x8Bu, 0x0Bu, 0x16u,
    0x2Cu, 0x58u, 0xB0u, 0x7Du, 0xFAu, 0xE9u, 0xCFu, 0x83u, 0x1Bu, 0x36u, 0x6Cu, 0xD8u, 0xADu, 0x47u, 0x8Eu, 0x01u,
    0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x1Du, 0x3Au, 0x74u, 0xE8u, 0xCDu, 0x87u, 0x13u, 0x26u, 0x4Cu,
    0x98u, 0x2Du, 0x5Au, 0xB4u, 0x75u, 0xEAu, 0xC9u, 0x8Fu, 0x03u, 0x06u, 0x0Cu, 0x18u, 0x30u, 0x60u, 0xC0u, 0x9Du,
    0x27u, 0x4Eu, 0x9Cu, 0x25u, 0x4Au, 0x94u, 0x35u, 0x6Au, 0xD4u, 0xB5u, 0x77u, 0xEEu, 0xC1u, 0x9Fu, 0x23u, 0x46u,
    0x8Cu, 0x05u, 0x0Au, 0x14u, 0x28u, 0x50u, 0xA0u, 0x5Du, 0xBAu, 0x69u, 0xD2u, 0xB9u, 0x6Fu, 0xDEu, 0xA1u, 0x5Fu,
    0xBEu, 0x61u, 0xC2u, 0x99u, 0x2Fu, 0x5Eu, 0xBCu, 0x65u, 0xCAu, 0x89u, 0x0Fu, 0x1Eu, 0x3Cu, 0x78u, 0xF0u, 0xFDu,
    0xE7u, 0xD3u, 0xBBu, 0x6Bu, 0xD6u, 0xB1u, 0x7Fu, 0xFEu, 0xE1u, 0xDFu, 0xA3u, 0x5Bu, 0xB6u, 0x71u, 0xE2u, 0xD9u,
    0xAFu, 0x43u, 0x86u, 0x11u, 0x22u, 0x44u, 0x88u, 0x0Du, 0x1Au, 0x34u, 0x68u, 0xD0u, 0xBDu, 0x67u, 0xCEu, 0x81u,
    0x1Fu, 0x3Eu, 0x7Cu, 0xF8u, 0xEDu, 0xC7u, 0x93u, 0x3Bu, 0x76u, 0xECu, 0xC5u, 0x97u, 0x33u, 0x66u, 0xCCu, 0x85u,
    0x17u, 0x2Eu, 0x5Cu, 0xB8u, 0x6Du, 0xDAu, 0xA9u, 0x4Fu, 0x9Eu, 0x21u, 0x42u, 0x84u, 0x15u, 0x2Au, 0x54u, 0xA8u,
    0x4Du, 0x9Au, 0x29u, 0x52u, 0xA4u, 0x55u, 0xAAu, 0x49u, 0x92u, 0x39u, 0x72u, 0xE4u, 0xD5u, 0xB7u, 0x73u, 0xE6u,
    0xD1u, 0xBFu, 0x63u, 0xC6u, 0x91u, 0x3Fu, 0x7Eu, 0xFCu, 0xE5u, 0xD7u, 0xB3u, 0x7Bu, 0xF6u, 0xF1u, 0xFFu, 0xE3u,
    0xDBu, 0xABu, 0x4Bu, 0x96u, 0x31u, 0x62u, 0xC4u, 0x95u, 0x37u, 0x6Eu, 0xDCu, 0xA5u, 0x57u, 0xAEu, 0x41u, 0x82u,
    0x19u, 0x32u, 0x64u, 0xC8u, 0x8Du, 0x07u, 0x0Eu, 0x1Cu, 0x38u, 0x70u, 0xE0u, 0xDDu, 0xA7u, 0x53u, 0xA6u, 0x51u,
    0xA2u, 0x59u, 0xB2u, 0x79u, 0xF2u, 0xF9u, 0xEFu, 0xC3u, 0x9Bu, 0x2Bu, 0x56u, 0xACu, 0x45u, 0x8Au, 0x09u, 0x12u,
    0x24u, 0x48u, 0x90u, 0x3Du, 0x7Au, 0xF4u, 0xF5u, 0xF7u, 0xF3u, 0xFBu, 0xEBu, 0xCBu, 0x8Bu, 0x0Bu, 0x16u, 0x2Cu,
    0x58u, 0xB0u, 0x7Du, 0xFAu, 0xE9u, 0xCFu, 0x83u, 0x1Bu, 0x36u, 0x6Cu, 0xD8u, 0xADu, 0x47u, 0x8Eu, 0x01u, 0x02u
};

static const uint8_t kGfLog[256] = {
    0x00u, 0x00u, 0x01u, 0x19u, 0x02u, 0x32u, 0x1Au, 0xC6u, 0x03u, 0xDFu, 0x33u, 0xEEu, 0x1Bu, 0x68u, 0xC7u, 0x4Bu,
    0x04u, 0x64u, 0xE0u, 0x0Eu, 0x34u, 0x8Du, 0xEFu, 0x81u, 0x1Cu, 0xC1u, 0x69u, 0xF8u, 0xC8u, 0x08u, 0x4Cu, 0x71u,
    0x05u, 0x8Au, 0x65u, 0x2Fu, 0xE1u, 0x24u, 0x0Fu, 0x21u, 0x35u, 0x93u, 0x8Eu, 0xDAu, 0xF0u, 0x12u, 0x82u, 0x45u,
    0x1Du, 0xB5u, 0xC2u, 0x7Du, 0x6Au, 0x27u, 0xF9u, 0xB9u, 0xC9u, 0x9Au, 0x09u, 0x78u, 0x4Du, 0xE4u, 0x72u, 0xA6u,
    0x06u, 0xBFu, 0x8Bu, 0x62u, 0x66u, 0xDDu, 0x30u, 0xFDu, 0xE2u, 0x98u, 0x25u, 0xB3u, 0x10u, 0x91u, 0x22u, 0x88u,
    0x36u, 0xD0u, 0x94u, 0xCEu, 0x8Fu, 0x96u, 0xDBu, 0xBDu, 0xF1u, 0xD2u, 0x13u, 0x5Cu, 0x83u, 0x38u, 0x46u, 0x40u,
    0x1Eu, 0x42u, 0xB6u, 0xA3u, 0xC3u, 0x48u, 0x7Eu, 0x6Eu, 0x6Bu, 0x3Au, 0x28u, 0x54u, 0xFAu, 0x85u, 0xBAu, 0x3Du,
    0xCAu, 0x5Eu, 0x9Bu, 0x9Fu, 0x0Au, 0x15u, 0x79u, 0x2Bu, 0x4Eu, 0xD4u, 0xE5u, 0xACu, 0x73u, 0xF3u, 0xA7u, 0x57u,
    0x07u, 0x70u, 0xC0u, 0xF7u, 0x8Cu, 0x80u, 0x63u, 0x0Du, 0x67u, 0x4Au, 0xDEu, 0xEDu, 0x31u, 0xC5u, 0xFEu, 0x18u,
    0xE3u, 0xA5u, 0x99u, 0x77u, 0x26u, 0xB8u, 0xB4u, 0x7Cu, 0x11u, 0x44u, 0x92u, 0xD9u, 0x23u, 0x20u, 0x89u, 0x2Eu,
    0x37u, 0x3Fu, 0xD1u, 0x5Bu, 0x95u, 0xBCu, 0xCFu, 0xCDu, 0x90u, 0x87u, 0x97u, 0xB2u, 0xDCu, 0xFCu, 0xBEu, 0x61u,
    0xF2u, 0x56u, 0xD3u, 0xABu, 0x14u, 0x2Au, 0x5Du, 0x9Eu, 0x84u, 0x3Cu, 0x39u, 0x53u, 0x47u, 0x6Du, 0x41u, 0xA2u,
    0x1Fu, 0x2Du, 0x43u, 0xD8u, 0xB7u, 0x7Bu, 0xA4u, 0x76u, 0xC4u, 0x17u, 0x49u, 0xECu, 0x7Fu, 0x0Cu, 0x6Fu, 0xF6u,
    0x6Cu, 0xA1u, 0x3Bu, 0x52u, 0x29u, 0x9Du, 0x55u, 0xAAu, 0xFBu, 0x60u, 0x86u, 0xB1u, 0xBBu, 0xCCu, 0x3Eu, 0x5Au,
    0xCBu, 0x59u, 0x5Fu, 0xB0u, 0x9Cu, 0xA9u, 0xA0u, 0x51u, 0x0Bu, 0xF5u, 0x16u, 0xEBu, 0x7Au, 0x75u, 0x2Cu, 0xD7u,
    0x4Fu, 0xAEu, 0xD5u, 0xE9u, 0xE6u, 0xE7u, 0xADu, 0xE8u, 0x74u, 0xD6u, 0xF4u, 0xEAu, 0xA8u, 0x50u, 0x58u, 0xAFu
};

/* RS(24,16) generator polynomial prod_{i=0..7}(x - alpha^i) */
static const uint8_t kRsGen[9] = {
    1u, 255u, 11u, 81u, 54u, 239u, 173u, 200u, 24u
};

/* ============================================================================
 * CRC-16 & GF(256) Reed-Solomon RS(24,16)
 * ============================================================================ */

uint16_t bloom_sqr_crc16(const uint8_t *data, size_t len) {
    if (!data && len > 0u) return 0u;
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= (uint16_t)data[i] << 8u;
        for (uint32_t b = 0u; b < 8u; ++b) {
            if ((crc & 0x8000u) != 0u) {
                crc = (uint16_t)((crc << 1u) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1u);
            }
        }
    }
    return crc;
}

static inline uint8_t gf_mul(uint8_t a, uint8_t b) {
    if (a == 0u || b == 0u) return 0u;
    return kGfExp[(uint32_t)kGfLog[a] + (uint32_t)kGfLog[b]];
}

static inline uint8_t gf_inv(uint8_t a) {
    if (a == 0u) return 0u;
    return kGfExp[255u - (uint32_t)kGfLog[a]];
}

static void rs_encode_24_16(const uint8_t msg[BLOOM_SQR_RS_K], uint8_t cw[BLOOM_SQR_RS_N]) {
    uint8_t rem[BLOOM_SQR_RS_PARITY];
    memset(rem, 0, sizeof(rem));
    for (uint32_t i = 0u; i < BLOOM_SQR_RS_K; ++i) {
        cw[i] = msg[i];
        uint8_t fb = (uint8_t)(msg[i] ^ rem[0]);
        for (uint32_t j = 0u; j < BLOOM_SQR_RS_PARITY - 1u; ++j) {
            rem[j] = (uint8_t)(rem[j + 1u] ^ gf_mul(fb, kRsGen[j + 1u]));
        }
        rem[BLOOM_SQR_RS_PARITY - 1u] = gf_mul(fb, kRsGen[BLOOM_SQR_RS_PARITY]);
    }
    for (uint32_t j = 0u; j < BLOOM_SQR_RS_PARITY; ++j) {
        cw[BLOOM_SQR_RS_K + j] = rem[j];
    }
}

static void rs_syndromes(const uint8_t cw[BLOOM_SQR_RS_N], uint8_t syn[BLOOM_SQR_RS_PARITY]) {
    for (uint32_t j = 0u; j < BLOOM_SQR_RS_PARITY; ++j) {
        uint8_t s = 0u;
        uint8_t r = kGfExp[j];
        for (uint32_t i = 0u; i < BLOOM_SQR_RS_N; ++i) {
            s = (uint8_t)(gf_mul(s, r) ^ cw[i]);
        }
        syn[j] = s;
    }
}

static int32_t rs_decode_24_16(uint8_t cw[BLOOM_SQR_RS_N]) {
    uint8_t syn[BLOOM_SQR_RS_PARITY];
    rs_syndromes(cw, syn);

    uint8_t nonzero = 0u;
    for (uint32_t j = 0u; j < BLOOM_SQR_RS_PARITY; ++j) {
        nonzero |= syn[j];
    }
    if (nonzero == 0u) return 0;

    /* Berlekamp-Massey for 2t = 8 syndromes (corrects up to 4 byte errors). */
    uint8_t C[9] = {1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    uint8_t B[9] = {1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    uint32_t L = 0u;
    uint32_t m = 1u;
    uint8_t b = 1u;

    for (uint32_t n = 0u; n < BLOOM_SQR_RS_PARITY; ++n) {
        uint8_t d = syn[n];
        for (uint32_t i = 1u; i <= L; ++i) {
            d ^= gf_mul(C[i], syn[n - i]);
        }
        if (d == 0u) {
            m += 1u;
        } else {
            uint8_t T[9];
            memcpy(T, C, sizeof(T));
            uint8_t coef = gf_mul(d, gf_inv(b));
            for (uint32_t i = 0u; i + m < 9u; ++i) {
                C[i + m] ^= gf_mul(coef, B[i]);
            }
            if (2u * L <= n) {
                L = (n + 1u) - L;
                memcpy(B, T, sizeof(B));
                b = d;
                m = 1u;
            } else {
                m += 1u;
            }
        }
    }

    if (L == 0u || L > 4u) return -1;

    /* Chien search for roots X_k^{-1} = alpha^{-(23 - i)}. */
    uint32_t err_pos[4] = {0u, 0u, 0u, 0u};
    uint8_t err_x[4] = {0u, 0u, 0u, 0u};
    uint8_t err_xinv[4] = {0u, 0u, 0u, 0u};
    uint32_t err_cnt = 0u;

    for (uint32_t i = 0u; i < BLOOM_SQR_RS_N; ++i) {
        uint32_t p = (BLOOM_SQR_RS_N - 1u) - i;
        uint8_t x_inv = (p == 0u) ? 1u : kGfExp[255u - p];
        uint8_t eval = C[0];
        uint8_t xpow = 1u;
        for (uint32_t j = 1u; j <= L; ++j) {
            xpow = gf_mul(xpow, x_inv);
            eval ^= gf_mul(C[j], xpow);
        }
        if (eval == 0u) {
            if (err_cnt >= 4u) return -1;
            err_pos[err_cnt] = i;
            err_x[err_cnt] = kGfExp[p];
            err_xinv[err_cnt] = x_inv;
            err_cnt += 1u;
        }
    }

    if (err_cnt != L) return -1;

    /* Forney error magnitude evaluation. */
    uint8_t omega[BLOOM_SQR_RS_PARITY];
    for (uint32_t i = 0u; i < BLOOM_SQR_RS_PARITY; ++i) {
        uint8_t w = 0u;
        for (uint32_t j = 0u; j <= i && j <= L; ++j) {
            w ^= gf_mul(syn[i - j], C[j]);
        }
        omega[i] = w;
    }

    for (uint32_t e = 0u; e < err_cnt; ++e) {
        uint8_t xinv = err_xinv[e];
        uint8_t num = 0u;
        uint8_t xpow = 1u;
        for (uint32_t j = 0u; j < BLOOM_SQR_RS_PARITY; ++j) {
            num ^= gf_mul(omega[j], xpow);
            xpow = gf_mul(xpow, xinv);
        }

        uint8_t xinv2 = gf_mul(xinv, xinv);
        uint8_t den = 0u;
        xpow = 1u;
        for (uint32_t j = 1u; j <= L; j += 2u) {
            den ^= gf_mul(C[j], xpow);
            xpow = gf_mul(xpow, xinv2);
        }
        if (den == 0u) return -1;

        uint8_t mag = gf_mul(err_x[e], gf_mul(num, gf_inv(den)));
        cw[err_pos[e]] ^= mag;
    }

    /* Fail-closed re-verification of all syndromes. */
    rs_syndromes(cw, syn);
    for (uint32_t j = 0u; j < BLOOM_SQR_RS_PARITY; ++j) {
        if (syn[j] != 0u) return -1;
    }
    return (int32_t)err_cnt;
}

/* ============================================================================
 * SQR1 16x16 Matrix Layout, Encode & Render
 * ============================================================================ */

static bool is_reserved_cell(uint32_t r, uint32_t c) {
    if (r <= 3u && c <= 3u) return true;   /* TL 3x3 ring + 1-cell white separator */
    if (r <= 3u && c >= 12u) return true;  /* TR 3x3 ring + 1-cell white separator */
    if (r >= 12u && c <= 3u) return true;  /* BL 3x3 ring + 1-cell white separator */
    if (r >= 13u && c >= 13u) return true; /* BR 2x2 solid + 1-cell white separator */
    return false;
}

static uint8_t finder_ring_cell(uint32_t lr, uint32_t lc) {
    if (lr == 1u && lc == 1u) return 0u;
    return 1u;
}

static void write_payload_le(const BloomSpatialQrPayload *p, uint8_t out16[16]) {
    out16[0] = p->magic_ver;
    out16[1] = p->env_policy;
    out16[2] = (uint8_t)(p->tag_id & 0xFFu);
    out16[3] = (uint8_t)((p->tag_id >> 8u) & 0xFFu);
    out16[4] = (uint8_t)(p->phys_size_mm & 0xFFu);
    out16[5] = (uint8_t)((p->phys_size_mm >> 8u) & 0xFFu);
    out16[6] = (uint8_t)(p->affordance_flags & 0xFFu);
    out16[7] = (uint8_t)((p->affordance_flags >> 8u) & 0xFFu);
    for (uint32_t i = 0u; i < 3u; ++i) {
        out16[8u + i * 2u] = (uint8_t)(p->bbox_half_mm[i] & 0xFFu);
        out16[9u + i * 2u] = (uint8_t)((p->bbox_half_mm[i] >> 8u) & 0xFFu);
    }
    out16[14] = (uint8_t)(p->crc16 & 0xFFu);
    out16[15] = (uint8_t)((p->crc16 >> 8u) & 0xFFu);
}

static void read_payload_le(const uint8_t in16[16], BloomSpatialQrPayload *out_p) {
    out_p->magic_ver = in16[0];
    out_p->env_policy = in16[1];
    out_p->tag_id = (uint16_t)((uint16_t)in16[2] | ((uint16_t)in16[3] << 8u));
    out_p->phys_size_mm = (uint16_t)((uint16_t)in16[4] | ((uint16_t)in16[5] << 8u));
    out_p->affordance_flags = (uint16_t)((uint16_t)in16[6] | ((uint16_t)in16[7] << 8u));
    for (uint32_t i = 0u; i < 3u; ++i) {
        out_p->bbox_half_mm[i] =
            (uint16_t)((uint16_t)in16[8u + i * 2u] | ((uint16_t)in16[9u + i * 2u] << 8u));
    }
    out_p->crc16 = (uint16_t)((uint16_t)in16[14] | ((uint16_t)in16[15] << 8u));
}

bool bloom_sqr_encode(const BloomSpatialQrPayload *p, uint8_t out_matrix[256]) {
    if (!p || !out_matrix) return false;

    BloomSpatialQrPayload tmp = *p;
    if (tmp.magic_ver == 0u) tmp.magic_ver = BLOOM_SQR_MAGIC_VER;
    if (tmp.magic_ver != BLOOM_SQR_MAGIC_VER) return false;

    uint8_t msg[16];
    write_payload_le(&tmp, msg);
    tmp.crc16 = bloom_sqr_crc16(msg, 14u);
    msg[14] = (uint8_t)(tmp.crc16 & 0xFFu);
    msg[15] = (uint8_t)((tmp.crc16 >> 8u) & 0xFFu);

    uint8_t cw[BLOOM_SQR_RS_N];
    rs_encode_24_16(msg, cw);

    memset(out_matrix, 0, BLOOM_SQR_MATRIX_CELLS);

    /* Place TL, TR, BL 3x3 finder rings and BR 2x2 orientation block. */
    for (uint32_t lr = 0u; lr < 3u; ++lr) {
        for (uint32_t lc = 0u; lc < 3u; ++lc) {
            uint8_t v = finder_ring_cell(lr, lc);
            out_matrix[lr * 16u + lc] = v;
            out_matrix[lr * 16u + (13u + lc)] = v;
            out_matrix[(13u + lr) * 16u + lc] = v;
        }
    }
    out_matrix[14u * 16u + 14u] = 1u;
    out_matrix[14u * 16u + 15u] = 1u;
    out_matrix[15u * 16u + 14u] = 1u;
    out_matrix[15u * 16u + 15u] = 1u;

    /* Fill remaining 199 cells: 192 RS codeword bits (checkerboard masked) + 7 sync bits. */
    uint32_t bit_idx = 0u;
    for (uint32_t r = 0u; r < 16u; ++r) {
        for (uint32_t c = 0u; c < 16u; ++c) {
            if (is_reserved_cell(r, c)) continue;
            uint8_t bit = 0u;
            if (bit_idx < 192u) {
                uint32_t byte_i = bit_idx >> 3u;
                uint32_t bit_in_byte = 7u - (bit_idx & 7u);
                uint8_t raw = (uint8_t)((cw[byte_i] >> bit_in_byte) & 1u);
                uint8_t mask = (uint8_t)((r + c) & 1u);
                bit = (uint8_t)(raw ^ mask);
            } else {
                bit = (uint8_t)((bit_idx - 192u + 1u) & 1u);
            }
            out_matrix[r * 16u + c] = bit;
            bit_idx += 1u;
        }
    }
    return true;
}

void bloom_sqr_render_rgba8(const uint8_t matrix[256], uint32_t module_px,
                            uint8_t *out_rgba, uint32_t out_stride_px) {
    if (!matrix || !out_rgba || module_px == 0u) return;
    uint32_t dim_px = BLOOM_SQR_RENDER_DIM * module_px;
    uint32_t stride_px = (out_stride_px >= dim_px) ? out_stride_px : dim_px;

    for (uint32_t y = 0u; y < dim_px; ++y) {
        uint8_t *row = out_rgba + ((size_t)y * (size_t)stride_px * 4u);
        uint32_t mr = y / module_px;
        for (uint32_t x = 0u; x < dim_px; ++x) {
            uint32_t mc = x / module_px;
            uint8_t val = 255u;
            if (mr >= BLOOM_SQR_QUIET_DIM && mr < (BLOOM_SQR_QUIET_DIM + BLOOM_SQR_MATRIX_DIM) &&
                mc >= BLOOM_SQR_QUIET_DIM && mc < (BLOOM_SQR_QUIET_DIM + BLOOM_SQR_MATRIX_DIM)) {
                uint32_t r = mr - BLOOM_SQR_QUIET_DIM;
                uint32_t c = mc - BLOOM_SQR_QUIET_DIM;
                if (matrix[r * 16u + c] != 0u) val = 0u;
            }
            size_t off = (size_t)x * 4u;
            row[off + 0u] = val;
            row[off + 1u] = val;
            row[off + 2u] = val;
            row[off + 3u] = 255u;
        }
    }
}

/* ============================================================================
 * Linear Algebra, Homography (DLT) & 6-DoF Planar PnP
 * ============================================================================ */

static float clampf_local(float x, float lo, float hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static bool solve_linear_system(float *A, float *b, uint32_t n) {
    if (!A || !b || n == 0u || n > 16u) return false;
    size_t nn = (size_t)n;
    for (uint32_t col = 0u; col < n; ++col) {
        uint32_t piv = col;
        float best = fabsf(A[(size_t)col * nn + (size_t)col]);
        for (uint32_t r = col + 1u; r < n; ++r) {
            float v = fabsf(A[(size_t)r * nn + (size_t)col]);
            if (v > best) {
                best = v;
                piv = r;
            }
        }
        if (best < 1e-11f) return false;
        if (piv != col) {
            for (uint32_t c = col; c < n; ++c) {
                float tmp = A[(size_t)col * nn + (size_t)c];
                A[(size_t)col * nn + (size_t)c] = A[(size_t)piv * nn + (size_t)c];
                A[(size_t)piv * nn + (size_t)c] = tmp;
            }
            float bt = b[col];
            b[col] = b[piv];
            b[piv] = bt;
        }
        float inv_diag = 1.0f / A[(size_t)col * nn + (size_t)col];
        for (uint32_t c = col; c < n; ++c) {
            A[(size_t)col * nn + (size_t)c] *= inv_diag;
        }
        b[col] *= inv_diag;

        for (uint32_t r = 0u; r < n; ++r) {
            if (r == col) continue;
            float f = A[(size_t)r * nn + (size_t)col];
            if (fabsf(f) < 1e-14f) continue;
            for (uint32_t c = col; c < n; ++c) {
                A[(size_t)r * nn + (size_t)c] -= f * A[(size_t)col * nn + (size_t)c];
            }
            b[r] -= f * b[col];
        }
    }
    return true;
}

static bool compute_homography_4pt(const float src_xy[8], const float dst_xy[8], float H[9]) {
    /* Normalize source & destination points for numerical conditioning. */
    float smx = 0.0f, smy = 0.0f, dmx = 0.0f, dmy = 0.0f;
    for (uint32_t i = 0u; i < 4u; ++i) {
        smx += src_xy[i * 2u + 0u];
        smy += src_xy[i * 2u + 1u];
        dmx += dst_xy[i * 2u + 0u];
        dmy += dst_xy[i * 2u + 1u];
    }
    smx *= 0.25f;
    smy *= 0.25f;
    dmx *= 0.25f;
    dmy *= 0.25f;

    float s_dist = 0.0f, d_dist = 0.0f;
    for (uint32_t i = 0u; i < 4u; ++i) {
        float sx = src_xy[i * 2u + 0u] - smx;
        float sy = src_xy[i * 2u + 1u] - smy;
        float dx = dst_xy[i * 2u + 0u] - dmx;
        float dy = dst_xy[i * 2u + 1u] - dmy;
        s_dist += sqrtf(sx * sx + sy * sy);
        d_dist += sqrtf(dx * dx + dy * dy);
    }
    if (s_dist < 1e-6f || d_dist < 1e-6f) return false;
    float ss = (4.0f * 1.41421356f) / s_dist;
    float ds = (4.0f * 1.41421356f) / d_dist;

    float A[64];
    float rhs[8];
    memset(A, 0, sizeof(A));
    for (uint32_t i = 0u; i < 4u; ++i) {
        float x = (src_xy[i * 2u + 0u] - smx) * ss;
        float y = (src_xy[i * 2u + 1u] - smy) * ss;
        float u = (dst_xy[i * 2u + 0u] - dmx) * ds;
        float v = (dst_xy[i * 2u + 1u] - dmy) * ds;

        uint32_t r0 = i * 2u;
        uint32_t r1 = r0 + 1u;
        A[r0 * 8u + 0u] = x;
        A[r0 * 8u + 1u] = y;
        A[r0 * 8u + 2u] = 1.0f;
        A[r0 * 8u + 6u] = -u * x;
        A[r0 * 8u + 7u] = -u * y;
        rhs[r0] = u;

        A[r1 * 8u + 3u] = x;
        A[r1 * 8u + 4u] = y;
        A[r1 * 8u + 5u] = 1.0f;
        A[r1 * 8u + 6u] = -v * x;
        A[r1 * 8u + 7u] = -v * y;
        rhs[r1] = v;
    }

    if (!solve_linear_system(A, rhs, 8u)) return false;

    float Hn[9] = {rhs[0], rhs[1], rhs[2], rhs[3], rhs[4], rhs[5], rhs[6], rhs[7], 1.0f};
    /* Denormalize: H = Td^{-1} * Hn * Ts */
    float T[9];
    for (uint32_t r = 0u; r < 3u; ++r) {
        float row0 = Hn[r * 3u + 0u] * ss;
        float row1 = Hn[r * 3u + 1u] * ss;
        float row2 = Hn[r * 3u + 2u] - row0 * smx - row1 * smy;
        T[r * 3u + 0u] = row0;
        T[r * 3u + 1u] = row1;
        T[r * 3u + 2u] = row2;
    }
    float inv_ds = 1.0f / ds;
    H[0] = T[0] * inv_ds + dmx * T[6];
    H[1] = T[1] * inv_ds + dmx * T[7];
    H[2] = T[2] * inv_ds + dmx * T[8];
    H[3] = T[3] * inv_ds + dmy * T[6];
    H[4] = T[4] * inv_ds + dmy * T[7];
    H[5] = T[5] * inv_ds + dmy * T[8];
    H[6] = T[6];
    H[7] = T[7];
    H[8] = T[8];
    return true;
}

static bool apply_homography(const float H[9], float x, float y, float *out_u, float *out_v) {
    float w = H[6] * x + H[7] * y + H[8];
    if (fabsf(w) < 1e-7f) return false;
    float inv_w = 1.0f / w;
    *out_u = (H[0] * x + H[1] * y + H[2]) * inv_w;
    *out_v = (H[3] * x + H[4] * y + H[5]) * inv_w;
    return true;
}

static void mat3_mul(const float A[9], const float B[9], float out[9]) {
    float C[9];
    for (uint32_t r = 0u; r < 3u; ++r) {
        for (uint32_t c = 0u; c < 3u; ++c) {
            C[r * 3u + c] = A[r * 3u + 0u] * B[0u * 3u + c] +
                            A[r * 3u + 1u] * B[1u * 3u + c] +
                            A[r * 3u + 2u] * B[2u * 3u + c];
        }
    }
    memcpy(out, C, sizeof(C));
}

static bool mat3_inv(const float M[9], float out[9]) {
    float c00 = M[4] * M[8] - M[5] * M[7];
    float c01 = -(M[3] * M[8] - M[5] * M[6]);
    float c02 = M[3] * M[7] - M[4] * M[6];
    float det = M[0] * c00 + M[1] * c01 + M[2] * c02;
    if (fabsf(det) < 1e-10f) return false;
    float inv_det = 1.0f / det;
    out[0] = c00 * inv_det;
    out[1] = (M[2] * M[7] - M[1] * M[8]) * inv_det;
    out[2] = (M[1] * M[5] - M[2] * M[4]) * inv_det;
    out[3] = c01 * inv_det;
    out[4] = (M[0] * M[8] - M[2] * M[6]) * inv_det;
    out[5] = (M[2] * M[3] - M[0] * M[5]) * inv_det;
    out[6] = c02 * inv_det;
    out[7] = (M[1] * M[6] - M[0] * M[7]) * inv_det;
    out[8] = (M[0] * M[4] - M[1] * M[3]) * inv_det;
    return true;
}

static void polar_orthogonalize_so3(float R[9]) {
    /* Ensure positive determinant first via cross product of columns 0, 1. */
    float r1[3] = {R[0], R[3], R[6]};
    float r2[3] = {R[1], R[4], R[7]};
    float r3[3] = {
        r1[1] * r2[2] - r1[2] * r2[1],
        r1[2] * r2[0] - r1[0] * r2[2],
        r1[0] * r2[1] - r1[1] * r2[0]
    };
    R[2] = r3[0];
    R[5] = r3[1];
    R[8] = r3[2];

    for (uint32_t iter = 0u; iter < 6u; ++iter) {
        float invT[9];
        float invR[9];
        if (!mat3_inv(R, invR)) break;
        for (uint32_t r = 0u; r < 3u; ++r) {
            for (uint32_t c = 0u; c < 3u; ++c) {
                invT[r * 3u + c] = invR[c * 3u + r];
            }
        }
        for (uint32_t i = 0u; i < 9u; ++i) {
            R[i] = 0.5f * (R[i] + invT[i]);
        }
    }
}

static void rodrigues_exp(const float w[3], float R[9]) {
    float theta2 = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
    float theta = sqrtf(theta2);
    if (theta < 1e-6f) {
        R[0] = 1.0f;  R[1] = -w[2]; R[2] = w[1];
        R[3] = w[2];  R[4] = 1.0f;  R[5] = -w[0];
        R[6] = -w[1]; R[7] = w[0];  R[8] = 1.0f;
        polar_orthogonalize_so3(R);
        return;
    }
    float inv_t = 1.0f / theta;
    float kx = w[0] * inv_t, ky = w[1] * inv_t, kz = w[2] * inv_t;
    float s = sinf(theta);
    float c = cosf(theta);
    float v = 1.0f - c;
    R[0] = c + kx * kx * v;      R[1] = kx * ky * v - kz * s; R[2] = kx * kz * v + ky * s;
    R[3] = ky * kx * v + kz * s; R[4] = c + ky * ky * v;      R[5] = ky * kz * v - kx * s;
    R[6] = kz * kx * v - ky * s; R[7] = kz * ky * v + kx * s; R[8] = c + kz * kz * v;
}

static void rot_to_quat_and_ypr(const float R[9], float quat[4], float ypr[3]) {
    float tr = R[0] + R[4] + R[8];
    float qx, qy, qz, qw;
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f) * 2.0f;
        qw = 0.25f * s;
        qx = (R[7] - R[5]) / s;
        qy = (R[2] - R[6]) / s;
        qz = (R[3] - R[1]) / s;
    } else if (R[0] > R[4] && R[0] > R[8]) {
        float s = sqrtf(1.0f + R[0] - R[4] - R[8]) * 2.0f;
        qw = (R[7] - R[5]) / s;
        qx = 0.25f * s;
        qy = (R[1] + R[3]) / s;
        qz = (R[2] + R[6]) / s;
    } else if (R[4] > R[8]) {
        float s = sqrtf(1.0f + R[4] - R[0] - R[8]) * 2.0f;
        qw = (R[2] - R[6]) / s;
        qx = (R[1] + R[3]) / s;
        qy = 0.25f * s;
        qz = (R[5] + R[7]) / s;
    } else {
        float s = sqrtf(1.0f + R[8] - R[0] - R[4]) * 2.0f;
        qw = (R[3] - R[1]) / s;
        qx = (R[2] + R[6]) / s;
        qy = (R[5] + R[7]) / s;
        qz = 0.25f * s;
    }
    float nrm = sqrtf(qx * qx + qy * qy + qz * qz + qw * qw);
    if (nrm > 1e-8f) {
        float inv = 1.0f / nrm;
        if (qw < 0.0f) inv = -inv;
        qx *= inv; qy *= inv; qz *= inv; qw *= inv;
    } else {
        qx = 0.0f; qy = 0.0f; qz = 0.0f; qw = 1.0f;
    }
    quat[0] = qx; quat[1] = qy; quat[2] = qz; quat[3] = qw;

    /* Intrinsic ZYX Tait-Bryan: yaw (Z), pitch (Y), roll (X). */
    float sp = clampf_local(-R[6], -1.0f, 1.0f);
    float pitch = asinf(sp);
    float yaw, roll;
    if (fabsf(R[6]) < 0.9999f) {
        yaw = atan2f(R[3], R[0]);
        roll = atan2f(R[7], R[8]);
    } else {
        yaw = atan2f(-R[1], R[4]);
        roll = 0.0f;
    }
    ypr[0] = yaw;
    ypr[1] = pitch;
    ypr[2] = roll;
}

static void quat_to_rot(const float q[4], float R[9]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float n = sqrtf(x * x + y * y + z * z + w * w);
    if (n > 1e-8f) {
        float inv = 1.0f / n;
        x *= inv; y *= inv; z *= inv; w *= inv;
    } else {
        x = 0.0f; y = 0.0f; z = 0.0f; w = 1.0f;
    }
    float xx = x * x, yy = y * y, zz = z * z;
    float xy = x * y, xz = x * z, yz = y * z;
    float wx = w * x, wy = w * y, wz = w * z;
    R[0] = 1.0f - 2.0f * (yy + zz); R[1] = 2.0f * (xy - wz);        R[2] = 2.0f * (xz + wy);
    R[3] = 2.0f * (xy + wz);        R[4] = 1.0f - 2.0f * (xx + zz); R[5] = 2.0f * (yz - wx);
    R[6] = 2.0f * (xz - wy);        R[7] = 2.0f * (yz + wx);        R[8] = 1.0f - 2.0f * (xx + yy);
}

static float compute_reproj_err(const float R[9], const float t[3], const float obj[4][3],
                                const float corners_px[8], float fx, float fy, float cx, float cy) {
    float sum = 0.0f;
    for (uint32_t i = 0u; i < 4u; ++i) {
        float px = R[0] * obj[i][0] + R[1] * obj[i][1] + R[2] * obj[i][2] + t[0];
        float py = R[3] * obj[i][0] + R[4] * obj[i][1] + R[5] * obj[i][2] + t[1];
        float pz = R[6] * obj[i][0] + R[7] * obj[i][1] + R[8] * obj[i][2] + t[2];
        if (pz <= 1e-4f) return 1e6f;
        float u = fx * (px / pz) + cx;
        float v = fy * (py / pz) + cy;
        float du = u - corners_px[i * 2u + 0u];
        float dv = v - corners_px[i * 2u + 1u];
        sum += sqrtf(du * du + dv * dv);
    }
    return sum * 0.25f;
}

static float refine_pnp_lm(float R[9], float t[3], const float obj[4][3],
                           const float corners_px[8], float fx, float fy, float cx, float cy) {
    float lambda = 1e-3f;
    float cur_err2 = 0.0f;
    for (uint32_t i = 0u; i < 4u; ++i) {
        float px = R[0] * obj[i][0] + R[1] * obj[i][1] + t[0];
        float py = R[3] * obj[i][0] + R[4] * obj[i][1] + t[1];
        float pz = R[6] * obj[i][0] + R[7] * obj[i][1] + t[2];
        if (pz <= 1e-4f) return 1e6f;
        float du = (fx * (px / pz) + cx) - corners_px[i * 2u + 0u];
        float dv = (fy * (py / pz) + cy) - corners_px[i * 2u + 1u];
        cur_err2 += du * du + dv * dv;
    }

    for (uint32_t iter = 0u; iter < 12u; ++iter) {
        float JtJ[36];
        float Jtr[6];
        memset(JtJ, 0, sizeof(JtJ));
        memset(Jtr, 0, sizeof(Jtr));

        for (uint32_t i = 0u; i < 4u; ++i) {
            /* Camera-frame rotated point q = R * P_i and translated p = q + t. */
            float qx = R[0] * obj[i][0] + R[1] * obj[i][1];
            float qy = R[3] * obj[i][0] + R[4] * obj[i][1];
            float qz = R[6] * obj[i][0] + R[7] * obj[i][1];
            float px = qx + t[0];
            float py = qy + t[1];
            float pz = qz + t[2];
            if (pz <= 1e-4f) break;

            float inv_z = 1.0f / pz;
            float inv_z2 = inv_z * inv_z;
            float ru = (fx * px * inv_z + cx) - corners_px[i * 2u + 0u];
            float rv = (fy * py * inv_z + cy) - corners_px[i * 2u + 1u];

            /* Left-perturbation p' = exp([dw]x) * q + t + dt: dp = -[q]x * dw + dt. */
            float ju[6] = {
                -fx * px * qy * inv_z2,
                fx * (qz * inv_z + px * qx * inv_z2),
                -fx * qy * inv_z,
                fx * inv_z,
                0.0f,
                -fx * px * inv_z2
            };
            float jv[6] = {
                -fy * (qz * inv_z + py * qy * inv_z2),
                fy * py * qx * inv_z2,
                fy * qx * inv_z,
                0.0f,
                fy * inv_z,
                -fy * py * inv_z2
            };

            for (uint32_t a = 0u; a < 6u; ++a) {
                Jtr[a] -= (ju[a] * ru + jv[a] * rv);
                for (uint32_t b = 0u; b < 6u; ++b) {
                    JtJ[a * 6u + b] += ju[a] * ju[b] + jv[a] * jv[b];
                }
            }
        }

        for (uint32_t a = 0u; a < 6u; ++a) {
            JtJ[a * 6u + a] += lambda * (JtJ[a * 6u + a] + 1e-4f);
        }

        float delta[6];
        memcpy(delta, Jtr, sizeof(delta));
        if (!solve_linear_system(JtJ, delta, 6u)) {
            lambda *= 10.0f;
            continue;
        }

        float dR[9];
        float candR[9];
        float candt[3] = {t[0] + delta[3], t[1] + delta[4], t[2] + delta[5]};
        rodrigues_exp(delta, dR);
        mat3_mul(dR, R, candR);

        float cand_err2 = 0.0f;
        bool valid = true;
        for (uint32_t i = 0u; i < 4u; ++i) {
            float px = candR[0] * obj[i][0] + candR[1] * obj[i][1] + candt[0];
            float py = candR[3] * obj[i][0] + candR[4] * obj[i][1] + candt[1];
            float pz = candR[6] * obj[i][0] + candR[7] * obj[i][1] + candt[2];
            if (pz <= 1e-4f) {
                valid = false;
                break;
            }
            float du = (fx * (px / pz) + cx) - corners_px[i * 2u + 0u];
            float dv = (fy * (py / pz) + cy) - corners_px[i * 2u + 1u];
            cand_err2 += du * du + dv * dv;
        }

        if (valid && cand_err2 <= cur_err2) {
            memcpy(R, candR, sizeof(candR));
            memcpy(t, candt, sizeof(candt));
            float step = fabsf(cur_err2 - cand_err2);
            cur_err2 = cand_err2;
            lambda *= 0.3f;
            if (lambda < 1e-7f) lambda = 1e-7f;
            if (step < 1e-6f) break;
        } else {
            lambda *= 10.0f;
            if (lambda > 1e6f) break;
        }
    }
    return compute_reproj_err(R, t, obj, corners_px, fx, fy, cx, cy);
}

static void resolve_intrinsics(uint32_t w, uint32_t h, const BloomSpatialQrDetectOpts *opts,
                               float *fx, float *fy, float *cx, float *cy) {
    float max_wh = (float)((w > h) ? w : h);
    *fx = (opts && opts->fx > 0.0f) ? opts->fx : max_wh;
    *fy = (opts && opts->fy > 0.0f) ? opts->fy : *fx;
    *cx = (opts && opts->cx > 0.0f) ? opts->cx : ((float)w * 0.5f);
    *cy = (opts && opts->cy > 0.0f) ? opts->cy : ((float)h * 0.5f);
}

static bool estimate_planar_pose(const float corners_px[8], uint16_t phys_size_mm,
                                 uint32_t width, uint32_t height,
                                 const BloomSpatialQrDetectOpts *opts,
                                 float out_pos[3], float out_quat[4],
                                 float out_ypr[3], float *out_reproj) {
    if (phys_size_mm == 0u) return false;
    float fx, fy, cx, cy;
    resolve_intrinsics(width, height, opts, &fx, &fy, &cx, &cy);

    float h = (float)phys_size_mm * 0.0005f;
    float obj_xy[8] = {-h, -h, +h, -h, +h, +h, -h, +h};
    float norm_xy[8];
    for (uint32_t i = 0u; i < 4u; ++i) {
        norm_xy[i * 2u + 0u] = (corners_px[i * 2u + 0u] - cx) / fx;
        norm_xy[i * 2u + 1u] = (corners_px[i * 2u + 1u] - cy) / fy;
    }

    float Hn[9];
    if (!compute_homography_4pt(obj_xy, norm_xy, Hn)) return false;

    if (Hn[8] < 0.0f) {
        for (uint32_t i = 0u; i < 9u; ++i) Hn[i] = -Hn[i];
    }

    float n1 = sqrtf(Hn[0] * Hn[0] + Hn[3] * Hn[3] + Hn[6] * Hn[6]);
    float n2 = sqrtf(Hn[1] * Hn[1] + Hn[4] * Hn[4] + Hn[7] * Hn[7]);
    if (n1 < 1e-6f || n2 < 1e-6f) return false;

    float scale = 2.0f / (n1 + n2);
    float R[9] = {
        Hn[0] / n1, Hn[1] / n2, 0.0f,
        Hn[3] / n1, Hn[4] / n2, 0.0f,
        Hn[6] / n1, Hn[7] / n2, 0.0f
    };
    polar_orthogonalize_so3(R);
    float t[3] = {Hn[2] * scale, Hn[5] * scale, Hn[8] * scale};
    if (t[2] <= 1e-4f) return false;

    float obj3[4][3] = {
        {-h, -h, 0.0f}, {+h, -h, 0.0f}, {+h, +h, 0.0f}, {-h, +h, 0.0f}
    };
    float err = refine_pnp_lm(R, t, obj3, corners_px, fx, fy, cx, cy);

    /* Test reflected planar normal candidate (IPPE second branch) in case of steep tilt flip. */
    float R_alt[9] = {
        R[0], R[1], -R[2],
        R[3], R[4], -R[5],
        -R[6], -R[7], R[8]
    };
    polar_orthogonalize_so3(R_alt);
    float t_alt[3] = {t[0], t[1], t[2]};
    float err_alt = refine_pnp_lm(R_alt, t_alt, obj3, corners_px, fx, fy, cx, cy);
    if (err_alt < err && t_alt[2] > 1e-4f) {
        memcpy(R, R_alt, sizeof(R));
        memcpy(t, t_alt, sizeof(t));
        err = err_alt;
    }

    out_pos[0] = t[0];
    out_pos[1] = t[1];
    out_pos[2] = t[2];
    rot_to_quat_and_ypr(R, out_quat, out_ypr);
    *out_reproj = err;
    return true;
}

/* ============================================================================
 * Image Luminance, Adaptive Binarization & Blob Finder
 * ============================================================================ */

static float sample_rgba_luma_bilinear(const uint8_t *rgba, uint32_t w, uint32_t h,
                                       float fx, float fy) {
    if (fx < 0.0f) fx = 0.0f;
    if (fy < 0.0f) fy = 0.0f;
    float max_x = (float)(w - 1u);
    float max_y = (float)(h - 1u);
    if (fx > max_x) fx = max_x;
    if (fy > max_y) fy = max_y;

    uint32_t x0 = (uint32_t)fx;
    uint32_t y0 = (uint32_t)fy;
    uint32_t x1 = (x0 + 1u < w) ? (x0 + 1u) : x0;
    uint32_t y1 = (y0 + 1u < h) ? (y0 + 1u) : y0;
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;

    const uint8_t *p00 = rgba + (((size_t)y0 * (size_t)w + (size_t)x0) * 4u);
    const uint8_t *p10 = rgba + (((size_t)y0 * (size_t)w + (size_t)x1) * 4u);
    const uint8_t *p01 = rgba + (((size_t)y1 * (size_t)w + (size_t)x0) * 4u);
    const uint8_t *p11 = rgba + (((size_t)y1 * (size_t)w + (size_t)x1) * 4u);

    float l00 = 0.299f * (float)p00[0] + 0.587f * (float)p00[1] + 0.114f * (float)p00[2];
    float l10 = 0.299f * (float)p10[0] + 0.587f * (float)p10[1] + 0.114f * (float)p10[2];
    float l01 = 0.299f * (float)p01[0] + 0.587f * (float)p01[1] + 0.114f * (float)p01[2];
    float l11 = 0.299f * (float)p11[0] + 0.587f * (float)p11[1] + 0.114f * (float)p11[2];

    float l0 = l00 + tx * (l10 - l00);
    float l1 = l01 + tx * (l11 - l01);
    return l0 + ty * (l1 - l0);
}

static void build_work_binary(const uint8_t *rgba, uint32_t w, uint32_t h,
                              uint32_t *out_gw, uint32_t *out_gh,
                              float *out_sx, float *out_sy) {
    uint32_t gw = w;
    uint32_t gh = h;
    if (gw > SQR_WORK_MAX_W || gh > SQR_WORK_MAX_H) {
        float rx = (float)SQR_WORK_MAX_W / (float)w;
        float ry = (float)SQR_WORK_MAX_H / (float)h;
        float r = (rx < ry) ? rx : ry;
        gw = (uint32_t)(r * (float)w + 0.5f);
        gh = (uint32_t)(r * (float)h + 0.5f);
        if (gw < 16u) gw = 16u;
        if (gh < 16u) gh = 16u;
        if (gw > SQR_WORK_MAX_W) gw = SQR_WORK_MAX_W;
        if (gh > SQR_WORK_MAX_H) gh = SQR_WORK_MAX_H;
    }
    *out_gw = gw;
    *out_gh = gh;
    *out_sx = (float)w / (float)gw;
    *out_sy = (float)h / (float)gh;

    uint32_t hist[256];
    memset(hist, 0, sizeof(hist));

    if (gw == w && gh == h) {
        for (uint32_t y = 0u; y < gh; ++y) {
            const uint8_t *src = rgba + ((size_t)y * (size_t)w * 4u);
            uint8_t *dst = s_gray + ((size_t)y * (size_t)gw);
            for (uint32_t x = 0u; x < gw; ++x) {
                uint32_t p = (uint32_t)src[x * 4u + 0u] * 77u +
                             (uint32_t)src[x * 4u + 1u] * 150u +
                             (uint32_t)src[x * 4u + 2u] * 29u;
                uint8_t lv = (uint8_t)(p >> 8u);
                dst[x] = lv;
                hist[lv] += 1u;
            }
        }
    } else {
        for (uint32_t y = 0u; y < gh; ++y) {
            float fy = ((float)y + 0.5f) * (*out_sy) - 0.5f;
            uint8_t *dst = s_gray + ((size_t)y * (size_t)gw);
            for (uint32_t x = 0u; x < gw; ++x) {
                float fx = ((float)x + 0.5f) * (*out_sx) - 0.5f;
                float lv_f = sample_rgba_luma_bilinear(rgba, w, h, fx, fy);
                uint8_t lv = (uint8_t)clampf_local(lv_f + 0.5f, 0.0f, 255.0f);
                dst[x] = lv;
                hist[lv] += 1u;
            }
        }
    }

    /* Compute global Otsu threshold as safeguard inside solid large blocks. */
    uint32_t total_px = gw * gh;
    uint64_t sum_all = 0u;
    for (uint32_t i = 0u; i < 256u; ++i) {
        sum_all += (uint64_t)i * (uint64_t)hist[i];
    }
    uint64_t sum_bg = 0u;
    uint32_t w_bg = 0u;
    double best_var = -1.0;
    uint32_t otsu_t = 128u;
    for (uint32_t t = 0u; t < 256u; ++t) {
        w_bg += hist[t];
        if (w_bg == 0u) continue;
        uint32_t w_fg = total_px - w_bg;
        if (w_fg == 0u) break;
        sum_bg += (uint64_t)t * (uint64_t)hist[t];
        double m_bg = (double)sum_bg / (double)w_bg;
        double m_fg = (double)(sum_all - sum_bg) / (double)w_fg;
        double diff = m_bg - m_fg;
        double var_between = (double)w_bg * (double)w_fg * diff * diff;
        if (var_between > best_var) {
            best_var = var_between;
            otsu_t = t;
        }
    }

    /* Integral image over s_gray: stride = gw + 1. */
    uint32_t iw = gw + 1u;
    memset(s_integ, 0, (size_t)iw * sizeof(uint32_t));
    for (uint32_t y = 0u; y < gh; ++y) {
        uint32_t row_sum = 0u;
        const uint8_t *g_row = s_gray + ((size_t)y * (size_t)gw);
        uint32_t *i_prev = s_integ + ((size_t)y * (size_t)iw);
        uint32_t *i_cur = s_integ + ((size_t)(y + 1u) * (size_t)iw);
        i_cur[0] = 0u;
        for (uint32_t x = 0u; x < gw; ++x) {
            row_sum += (uint32_t)g_row[x];
            i_cur[x + 1u] = i_prev[x + 1u] + row_sum;
        }
    }

    uint32_t min_dim = (gw < gh) ? gw : gh;
    uint32_t rad = min_dim / 10u;
    if (rad < 8u) rad = 8u;
    if (rad > 40u) rad = 40u;

    for (uint32_t y = 0u; y < gh; ++y) {
        uint32_t y0 = (y > rad) ? (y - rad) : 0u;
        uint32_t y1 = (y + rad + 1u < gh) ? (y + rad + 1u) : gh;
        const uint32_t *r0 = s_integ + ((size_t)y0 * (size_t)iw);
        const uint32_t *r1 = s_integ + ((size_t)y1 * (size_t)iw);
        const uint8_t *g_row = s_gray + ((size_t)y * (size_t)gw);
        uint8_t *b_row = s_bin + ((size_t)y * (size_t)gw);

        for (uint32_t x = 0u; x < gw; ++x) {
            uint32_t x0 = (x > rad) ? (x - rad) : 0u;
            uint32_t x1 = (x + rad + 1u < gw) ? (x + rad + 1u) : gw;
            uint32_t cnt = (x1 - x0) * (y1 - y0);
            uint32_t sum = r1[x1] - r1[x0] - r0[x1] + r0[x0];
            uint32_t mean = sum / cnt;
            uint32_t gv = (uint32_t)g_row[x];
            uint32_t local_thr = (mean * 88u) / 100u;
            if (mean < (otsu_t / 2u) && local_thr < otsu_t) {
                local_thr = (local_thr + otsu_t) / 2u;
            }
            b_row[x] = (gv < local_thr && gv < otsu_t + 24u) ? 1u : 0u;
        }
    }
}

static bool scanline_flood(uint32_t gw, uint32_t gh, uint32_t sx, uint32_t sy,
                           uint8_t target_val, uint8_t mark_val,
                           uint32_t bx0, uint32_t by0, uint32_t bx1, uint32_t by1,
                           uint32_t *out_area, float *out_cx, float *out_cy,
                           uint32_t *out_min_x, uint32_t *out_min_y,
                           uint32_t *out_max_x, uint32_t *out_max_y,
                           bool *out_touched_border) {
    if (bx1 >= gw || by1 >= gh) return false;
    if (sx < bx0 || sx > bx1 || sy < by0 || sy > by1) return false;
    if (s_bin[(size_t)sy * (size_t)gw + (size_t)sx] != target_val) return false;

    uint32_t sp = 0u;
    s_spans[sp++] = (SqrSpan){(uint16_t)sy, (uint16_t)sx, (uint16_t)sx};

    uint32_t area = 0u;
    double sum_x = 0.0, sum_y = 0.0;
    uint32_t min_x = sx, max_x = sx, min_y = sy, max_y = sy;
    bool touched = false;

    while (sp > 0u) {
        SqrSpan cur = s_spans[--sp];
        uint32_t y = (uint32_t)cur.y;
        uint32_t lx = (uint32_t)cur.lx;
        uint32_t rx = (uint32_t)cur.rx;
        uint8_t *row = s_bin + ((size_t)y * (size_t)gw);

        /* Expand left and right along row y. */
        while (lx > bx0 && row[lx - 1u] == target_val) lx -= 1u;
        while (rx < bx1 && row[rx + 1u] == target_val) rx += 1u;

        if (lx == bx0 || rx == bx1 || y == by0 || y == by1) touched = true;
        if (lx < min_x) min_x = lx;
        if (rx > max_x) max_x = rx;
        if (y < min_y) min_y = y;
        if (y > max_y) max_y = y;

        for (uint32_t x = lx; x <= rx; ++x) {
            if (row[x] == target_val) {
                row[x] = mark_val;
                area += 1u;
                sum_x += (double)x + 0.5;
                sum_y += (double)y + 0.5;
            }
        }

        /* Queue adjacent runs on y - 1 and y + 1. */
        for (int32_t dir = -1; dir <= 1; dir += 2) {
            if (dir < 0 && y <= by0) continue;
            if (dir > 0 && y >= by1) continue;
            uint32_t ny = (dir < 0) ? (y - 1u) : (y + 1u);
            const uint8_t *nrow = s_bin + ((size_t)ny * (size_t)gw);
            uint32_t x = lx;
            while (x <= rx) {
                while (x <= rx && nrow[x] != target_val) x += 1u;
                if (x > rx) break;
                uint32_t run_l = x;
                while (x <= rx && nrow[x] == target_val) x += 1u;
                uint32_t run_r = x - 1u;
                if (sp < SQR_SPAN_CAP) {
                    s_spans[sp++] = (SqrSpan){(uint16_t)ny, (uint16_t)run_l, (uint16_t)run_r};
                }
            }
        }
    }

    if (area == 0u) return false;
    *out_area = area;
    *out_cx = (float)(sum_x / (double)area);
    *out_cy = (float)(sum_y / (double)area);
    *out_min_x = min_x;
    *out_min_y = min_y;
    *out_max_x = max_x;
    *out_max_y = max_y;
    *out_touched_border = touched;
    return true;
}

static uint32_t extract_candidate_blobs(uint32_t gw, uint32_t gh) {
    uint32_t blob_cnt = 0u;
    uint32_t max_area = (gw * gh) / 4u;

    for (uint32_t y = 0u; y < gh; ++y) {
        for (uint32_t x = 0u; x < gw; ++x) {
            if (s_bin[(size_t)y * (size_t)gw + (size_t)x] != 1u) continue;
            uint32_t area = 0u, bx0 = 0u, by0 = 0u, bx1 = 0u, by1 = 0u;
            float cx = 0.0f, cy = 0.0f;
            bool dummy_touch = false;
            if (!scanline_flood(gw, gh, x, y, 1u, 2u, 0u, 0u, gw - 1u, gh - 1u,
                                &area, &cx, &cy, &bx0, &by0, &bx1, &by1, &dummy_touch)) {
                continue;
            }
            if (area < 9u || area > max_area) continue;
            uint32_t bw = (bx1 - bx0) + 1u;
            uint32_t bh = (by1 - by0) + 1u;
            if (bw < 3u || bh < 3u) continue;
            float aspect = (float)bw / (float)bh;
            if (aspect < 0.25f || aspect > 4.0f) continue;
            float fill = (float)area / (float)(bw * bh);
            if (fill < 0.20f) continue;

            /* Check for enclosed white hole inside [bx0..bx1] x [by0..by1]. */
            bool has_hole = false;
            float hole_cx = 0.0f, hole_cy = 0.0f;
            uint32_t hole_area = 0u;
            for (uint32_t hy = by0 + 1u; hy < by1 && !has_hole; ++hy) {
                for (uint32_t hx = bx0 + 1u; hx < bx1; ++hx) {
                    if (s_bin[(size_t)hy * (size_t)gw + (size_t)hx] != 0u) continue;
                    uint32_t ha = 0u, h0 = 0u, h1 = 0u, h2 = 0u, h3 = 0u;
                    float hcx = 0.0f, hcy = 0.0f;
                    bool touched = false;
                    if (scanline_flood(gw, gh, hx, hy, 0u, 3u, bx0, by0, bx1, by1,
                                       &ha, &hcx, &hcy, &h0, &h1, &h2, &h3, &touched)) {
                        if (!touched && ha >= 1u && ha <= area) {
                            float dx = hcx - cx;
                            float dy = hcy - cy;
                            float dist = sqrtf(dx * dx + dy * dy);
                            float rad_lim = 0.4f * (float)((bw > bh) ? bw : bh);
                            if (dist <= rad_lim) {
                                has_hole = true;
                                hole_cx = hcx;
                                hole_cy = hcy;
                                hole_area = ha;
                                break;
                            }
                        }
                    }
                }
            }

            if (blob_cnt < SQR_MAX_BLOBS) {
                s_blobs[blob_cnt++] = (SqrBlob){
                    cx, cy, area, bx0, by0, bx1, by1, has_hole, hole_cx, hole_cy, hole_area
                };
            }
        }
    }
    return blob_cnt;
}

/* ============================================================================
 * Subpixel Edge Refinement & Module Sampling / Decoding
 * ============================================================================ */

static bool fit_line_tls(const float *pts_x, const float *pts_y, const float *weights,
                         uint32_t n, float *out_a, float *out_b, float *out_c) {
    if (n < 2u) return false;
    float wsum = 0.0f, mx = 0.0f, my = 0.0f;
    for (uint32_t i = 0u; i < n; ++i) {
        wsum += weights[i];
        mx += weights[i] * pts_x[i];
        my += weights[i] * pts_y[i];
    }
    if (wsum < 1e-6f) return false;
    mx /= wsum;
    my /= wsum;

    float sxx = 0.0f, syy = 0.0f, sxy = 0.0f;
    for (uint32_t i = 0u; i < n; ++i) {
        float dx = pts_x[i] - mx;
        float dy = pts_y[i] - my;
        sxx += weights[i] * dx * dx;
        syy += weights[i] * dy * dy;
        sxy += weights[i] * dx * dy;
    }

    /* Smallest eigenvector of 2x2 covariance [[sxx, sxy], [sxy, syy]]. */
    float theta = 0.5f * atan2f(2.0f * sxy, sxx - syy);
    float nx = -sinf(theta);
    float ny = cosf(theta);
    *out_a = nx;
    *out_b = ny;
    *out_c = -(nx * mx + ny * my);
    return true;
}

static bool intersect_lines(float a1, float b1, float c1,
                            float a2, float b2, float c2,
                            float *out_x, float *out_y) {
    float det = a1 * b2 - a2 * b1;
    if (fabsf(det) < 1e-6f) return false;
    *out_x = (b1 * c2 - b2 * c1) / det;
    *out_y = (c1 * a2 - c2 * a1) / det;
    return true;
}

static void refine_outer_corners(const uint8_t *rgba, uint32_t w, uint32_t h,
                                 const float H_init[9], float out_corners[8]) {
    /* 4 outer lines: 0=top (r=0), 1=right (c=16), 2=bottom (r=16), 3=left (c=0). */
    static const float kTopC[8]    = {0.4f, 1.0f, 1.8f, 2.5f, 13.5f, 14.2f, 15.0f, 15.6f};
    static const float kBotC[8]    = {0.4f, 1.0f, 1.8f, 2.5f, 14.2f, 14.7f, 15.2f, 15.7f};
    float line_a[4] = {0}, line_b[4] = {0}, line_c[4] = {0};
    bool line_ok[4] = {false, false, false, false};

    for (uint32_t e = 0u; e < 4u; ++e) {
        float px[8], py[8], pw[8];
        uint32_t cnt = 0u;

        for (uint32_t s = 0u; s < 8u; ++s) {
            float u_edge = 0.0f, v_edge = 0.0f;
            float u_out = 0.0f, v_out = 0.0f;
            float u_in = 0.0f, v_in = 0.0f;
            if (e == 0u) {
                u_edge = kTopC[s]; v_edge = 0.0f;
                u_out = u_edge; v_out = -0.7f;
                u_in = u_edge;  v_in = 0.7f;
            } else if (e == 1u) {
                u_edge = 16.0f; v_edge = kBotC[s];
                u_out = 16.7f;  v_out = v_edge;
                u_in = 15.3f;   v_in = v_edge;
            } else if (e == 2u) {
                u_edge = kBotC[s]; v_edge = 16.0f;
                u_out = u_edge; v_out = 16.7f;
                u_in = u_edge;  v_in = 15.3f;
            } else {
                u_edge = 0.0f; v_edge = kTopC[s];
                u_out = -0.7f; v_out = v_edge;
                u_in = 0.7f;   v_in = v_edge;
            }

            float ox, oy, ix, iy;
            if (!apply_homography(H_init, u_out, v_out, &ox, &oy)) continue;
            if (!apply_homography(H_init, u_in, v_in, &ix, &iy)) continue;
            (void)u_edge;
            (void)v_edge;

            float lum_out = sample_rgba_luma_bilinear(rgba, w, h, ox, oy);
            float lum_in = sample_rgba_luma_bilinear(rgba, w, h, ix, iy);
            if (lum_out - lum_in < 18.0f) continue;

            float mid = 0.5f * (lum_out + lum_in);
            float prof[15];
            for (uint32_t k = 0u; k < 15u; ++k) {
                float t = (float)k / 14.0f;
                float sx = ox + t * (ix - ox);
                float sy = oy + t * (iy - oy);
                prof[k] = sample_rgba_luma_bilinear(rgba, w, h, sx, sy);
            }

            /* Find strongest crossing around mid. */
            float best_t = -1.0f;
            float best_grad = 0.0f;
            for (uint32_t k = 0u; k < 14u; ++k) {
                float g = prof[k] - prof[k + 1u];
                if (prof[k] >= mid && prof[k + 1u] <= mid && g > best_grad) {
                    float frac = (prof[k] - mid) / (g + 1e-5f);
                    best_t = ((float)k + frac) / 14.0f;
                    best_grad = g;
                }
            }
            if (best_t >= 0.0f) {
                px[cnt] = ox + best_t * (ix - ox);
                py[cnt] = oy + best_t * (iy - oy);
                pw[cnt] = 1.0f;
                cnt += 1u;
            }
        }

        if (cnt >= 4u && fit_line_tls(px, py, pw, cnt, &line_a[e], &line_b[e], &line_c[e])) {
            /* One IRLS re-weighting pass to reject outlier edge hits. */
            for (uint32_t i = 0u; i < cnt; ++i) {
                float dist = fabsf(line_a[e] * px[i] + line_b[e] * py[i] + line_c[e]);
                pw[i] = 1.0f / (1.0f + dist * dist);
            }
            line_ok[e] = fit_line_tls(px, py, pw, cnt, &line_a[e], &line_b[e], &line_c[e]);
        }
    }

    float fallback[8];
    const float mod_c[8] = {0.0f, 0.0f, 16.0f, 0.0f, 16.0f, 16.0f, 0.0f, 16.0f};
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (!apply_homography(H_init, mod_c[i * 2u], mod_c[i * 2u + 1u],
                              &fallback[i * 2u], &fallback[i * 2u + 1u])) {
            return;
        }
    }
    memcpy(out_corners, fallback, sizeof(fallback));

    if (line_ok[0] && line_ok[1] && line_ok[2] && line_ok[3]) {
        float cand[8];
        if (intersect_lines(line_a[3], line_b[3], line_c[3], line_a[0], line_b[0], line_c[0], &cand[0], &cand[1]) &&
            intersect_lines(line_a[0], line_b[0], line_c[0], line_a[1], line_b[1], line_c[1], &cand[2], &cand[3]) &&
            intersect_lines(line_a[1], line_b[1], line_c[1], line_a[2], line_b[2], line_c[2], &cand[4], &cand[5]) &&
            intersect_lines(line_a[2], line_b[2], line_c[2], line_a[3], line_b[3], line_c[3], &cand[6], &cand[7])) {
            float dx = fallback[2] - fallback[0];
            float dy = fallback[3] - fallback[1];
            float mod_px = sqrtf(dx * dx + dy * dy) / 16.0f;
            float max_shift = (mod_px > 2.0f) ? (1.8f * mod_px) : 3.6f;
            bool ok = true;
            for (uint32_t i = 0u; i < 4u; ++i) {
                float sx = cand[i * 2u + 0u] - fallback[i * 2u + 0u];
                float sy = cand[i * 2u + 1u] - fallback[i * 2u + 1u];
                if (sqrtf(sx * sx + sy * sy) > max_shift) {
                    ok = false;
                    break;
                }
            }
            if (ok) memcpy(out_corners, cand, sizeof(cand));
        }
    }
}

static bool sample_and_decode_grid(const uint8_t *rgba, uint32_t w, uint32_t h,
                                   const float corners_px[8],
                                   BloomSpatialQrPayload *out_payload,
                                   uint8_t *out_ecc_errors,
                                   float out_ordered_corners[8]) {
    static const float kQuadMod[8] = {0.0f, 0.0f, 16.0f, 0.0f, 16.0f, 16.0f, 0.0f, 16.0f};
    float H[9];
    if (!compute_homography_4pt(kQuadMod, corners_px, H)) return false;

    float luma[256];
    for (uint32_t r = 0u; r < 16u; ++r) {
        for (uint32_t c = 0u; c < 16u; ++c) {
            float acc = 0.0f;
            for (int32_t dy = -1; dy <= 1; ++dy) {
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    float px, py;
                    float mc = (float)c + 0.5f + (float)dx * 0.18f;
                    float mr = (float)r + 0.5f + (float)dy * 0.18f;
                    if (!apply_homography(H, mc, mr, &px, &py)) return false;
                    acc += sample_rgba_luma_bilinear(rgba, w, h, px, py);
                }
            }
            luma[r * 16u + c] = acc / 9.0f;
        }
    }

    /* Try all 4 cyclic corner rotations (rot=0 is primary). */
    for (uint32_t rot = 0u; rot < 4u; ++rot) {
        float rot_luma[256];
        for (uint32_t r = 0u; r < 16u; ++r) {
            for (uint32_t c = 0u; c < 16u; ++c) {
                uint32_t sr = r, sc = c;
                if (rot == 1u)      { sr = 15u - c; sc = r; }
                else if (rot == 2u) { sr = 15u - r; sc = 15u - c; }
                else if (rot == 3u) { sr = c;       sc = 15u - r; }
                rot_luma[r * 16u + c] = luma[sr * 16u + sc];
            }
        }

        /* Estimate quadrant black & white levels from the 4 corner markers. */
        float b_tl = (rot_luma[0] + rot_luma[2] + rot_luma[32] + rot_luma[34]) * 0.25f;
        float w_tl = (rot_luma[17] + rot_luma[3u * 16u + 1u] + rot_luma[1u * 16u + 3u]) / 3.0f;

        float b_tr = (rot_luma[13] + rot_luma[15] + rot_luma[45] + rot_luma[47]) * 0.25f;
        float w_tr = (rot_luma[30] + rot_luma[3u * 16u + 14u] + rot_luma[1u * 16u + 12u]) / 3.0f;

        float b_bl = (rot_luma[208] + rot_luma[210] + rot_luma[240] + rot_luma[242]) * 0.25f;
        float w_bl = (rot_luma[225] + rot_luma[12u * 16u + 1u] + rot_luma[14u * 16u + 3u]) / 3.0f;

        float b_br = (rot_luma[238] + rot_luma[239] + rot_luma[254] + rot_luma[255]) * 0.25f;
        float w_br = (rot_luma[13u * 16u + 14u] + rot_luma[14u * 16u + 13u] + rot_luma[13u * 16u + 13u]) / 3.0f;

        if (w_tl - b_tl < 15.0f || w_tr - b_tr < 15.0f ||
            w_bl - b_bl < 15.0f || w_br - b_br < 15.0f) {
            continue;
        }

        float t_tl = 0.5f * (b_tl + w_tl);
        float t_tr = 0.5f * (b_tr + w_tr);
        float t_bl = 0.5f * (b_bl + w_bl);
        float t_br = 0.5f * (b_br + w_br);

        uint8_t bits[256];
        for (uint32_t r = 0u; r < 16u; ++r) {
            float ty = (float)r / 15.0f;
            for (uint32_t c = 0u; c < 16u; ++c) {
                float tx = (float)c / 15.0f;
                float t0 = t_tl + tx * (t_tr - t_tl);
                float t1 = t_bl + tx * (t_br - t_bl);
                float thr = t0 + ty * (t1 - t0);
                bits[r * 16u + c] = (rot_luma[r * 16u + c] < thr) ? 1u : 0u;
            }
        }

        /* Quick sanity check on the 3 finder ring centers + BR block. */
        if (bits[1u * 16u + 1u] != 0u || bits[1u * 16u + 14u] != 0u ||
            bits[14u * 16u + 1u] != 0u || bits[15u * 16u + 15u] != 1u) {
            continue;
        }

        uint8_t cw[BLOOM_SQR_RS_N];
        memset(cw, 0, sizeof(cw));
        uint32_t bit_idx = 0u;
        for (uint32_t r = 0u; r < 16u; ++r) {
            for (uint32_t c = 0u; c < 16u; ++c) {
                if (is_reserved_cell(r, c)) continue;
                if (bit_idx < 192u) {
                    uint8_t mask = (uint8_t)((r + c) & 1u);
                    uint8_t raw = (uint8_t)(bits[r * 16u + c] ^ mask);
                    uint32_t byte_i = bit_idx >> 3u;
                    uint32_t bit_in_byte = 7u - (bit_idx & 7u);
                    cw[byte_i] |= (uint8_t)(raw << bit_in_byte);
                }
                bit_idx += 1u;
            }
        }

        int32_t ecc = rs_decode_24_16(cw);
        if (ecc < 0) continue;

        BloomSpatialQrPayload pl;
        read_payload_le(cw, &pl);
        if (pl.magic_ver != BLOOM_SQR_MAGIC_VER) continue;
        if (pl.phys_size_mm == 0u) continue;
        if (bloom_sqr_crc16(cw, 14u) != pl.crc16) continue;

        *out_payload = pl;
        *out_ecc_errors = (uint8_t)ecc;
        /* Un-rotate corners_px so TL, TR, BR, BL match canonical orientation. */
        uint32_t shift = (4u - rot) & 3u;
        for (uint32_t i = 0u; i < 4u; ++i) {
            uint32_t src_i = (i + shift) & 3u;
            out_ordered_corners[i * 2u + 0u] = corners_px[src_i * 2u + 0u];
            out_ordered_corners[i * 2u + 1u] = corners_px[src_i * 2u + 1u];
        }
        return true;
    }

    return false;
}

static bool try_candidate_quad(const uint8_t *rgba, uint32_t w, uint32_t h,
                               float sx, float sy,
                               const float m_tl[2], const float m_tr[2],
                               const float m_bl[2], const float m_br[2],
                               const BloomSpatialQrDetectOpts *opts,
                               BloomSpatialQrDetection *out_det) {
    static const float kMarkerMod[8] = {
        1.5f, 1.5f, 14.5f, 1.5f, 15.0f, 15.0f, 1.5f, 14.5f
    };
    float marker_img[8] = {
        m_tl[0] * sx, m_tl[1] * sy,
        m_tr[0] * sx, m_tr[1] * sy,
        m_br[0] * sx, m_br[1] * sy,
        m_bl[0] * sx, m_bl[1] * sy
    };

    float H_init[9];
    if (!compute_homography_4pt(kMarkerMod, marker_img, H_init)) return false;

    float corners_px[8];
    const float kOuterMod[8] = {0.0f, 0.0f, 16.0f, 0.0f, 16.0f, 16.0f, 0.0f, 16.0f};
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (!apply_homography(H_init, kOuterMod[i * 2u], kOuterMod[i * 2u + 1u],
                              &corners_px[i * 2u], &corners_px[i * 2u + 1u])) {
            return false;
        }
    }

    refine_outer_corners(rgba, w, h, H_init, corners_px);

    BloomSpatialQrPayload payload;
    uint8_t ecc = 0u;
    float ordered_corners[8];
    if (!sample_and_decode_grid(rgba, w, h, corners_px, &payload, &ecc, ordered_corners)) {
        return false;
    }

    float pos_m[3], quat[4], ypr[3], reproj = 0.0f;
    if (!estimate_planar_pose(ordered_corners, payload.phys_size_mm, w, h, opts,
                              pos_m, quat, ypr, &reproj)) {
        return false;
    }

    memset(out_det, 0, sizeof(*out_det));
    out_det->found = true;
    out_det->ecc_errors_corrected = ecc;
    out_det->payload = payload;
    memcpy(out_det->pos_m, pos_m, sizeof(pos_m));
    memcpy(out_det->quat, quat, sizeof(quat));
    memcpy(out_det->euler_ypr, ypr, sizeof(ypr));
    memcpy(out_det->corners_px, ordered_corners, sizeof(ordered_corners));
    out_det->reproj_err_px = reproj;
    return true;
}

static bool is_duplicate_detection(const BloomSpatialQrDetection *dets, uint32_t cnt,
                                   const BloomSpatialQrDetection *cand) {
    float cx = 0.25f * (cand->corners_px[0] + cand->corners_px[2] +
                        cand->corners_px[4] + cand->corners_px[6]);
    float cy = 0.25f * (cand->corners_px[1] + cand->corners_px[3] +
                        cand->corners_px[5] + cand->corners_px[7]);
    float dx_e = cand->corners_px[2] - cand->corners_px[0];
    float dy_e = cand->corners_px[3] - cand->corners_px[1];
    float span = sqrtf(dx_e * dx_e + dy_e * dy_e);

    for (uint32_t i = 0u; i < cnt; ++i) {
        if (dets[i].payload.tag_id != cand->payload.tag_id) continue;
        float ox = 0.25f * (dets[i].corners_px[0] + dets[i].corners_px[2] +
                            dets[i].corners_px[4] + dets[i].corners_px[6]);
        float oy = 0.25f * (dets[i].corners_px[1] + dets[i].corners_px[3] +
                            dets[i].corners_px[5] + dets[i].corners_px[7]);
        float dist = sqrtf((cx - ox) * (cx - ox) + (cy - oy) * (cy - oy));
        if (dist < 0.5f * span) return true;
    }
    return false;
}

bool bloom_sqr_detect_and_decode(const uint8_t *rgba, uint32_t width, uint32_t height,
                                 const BloomSpatialQrDetectOpts *opts,
                                 BloomSpatialQrDetection *out_det, uint32_t max_det,
                                 uint32_t *out_count) {
    if (out_count) *out_count = 0u;
    if (!rgba || !out_det || max_det == 0u || width < 16u || height < 16u) return false;
    if (width > 16384u || height > 16384u) return false;

    uint32_t cap = max_det;
    if (opts && opts->max_detections > 0u && opts->max_detections < cap) {
        cap = opts->max_detections;
    }
    if (cap > BLOOM_SQR_MAX_DETECTIONS) cap = BLOOM_SQR_MAX_DETECTIONS;

    uint32_t gw = 0u, gh = 0u;
    float sx = 1.0f, sy = 1.0f;
    build_work_binary(rgba, width, height, &gw, &gh, &sx, &sy);

    uint32_t blob_cnt = extract_candidate_blobs(gw, gh);
    if (blob_cnt < 3u) return false;

    /* Prioritize hole-bearing 3x3 finder rings first; allow fallback to solid blobs if needed. */
    uint32_t ring_idx[SQR_MAX_RINGS];
    uint32_t ring_cnt = 0u;
    for (uint32_t i = 0u; i < blob_cnt && ring_cnt < SQR_MAX_RINGS; ++i) {
        if (s_blobs[i].has_hole) ring_idx[ring_cnt++] = i;
    }
    if (ring_cnt < 3u) {
        for (uint32_t i = 0u; i < blob_cnt && ring_cnt < SQR_MAX_RINGS; ++i) {
            if (!s_blobs[i].has_hole) ring_idx[ring_cnt++] = i;
        }
    }

    uint32_t found_cnt = 0u;
    for (uint32_t a = 0u; a < ring_cnt && found_cnt < cap; ++a) {
        const SqrBlob *b_tl = &s_blobs[ring_idx[a]];
        float tl_pt[2] = {
            b_tl->has_hole ? b_tl->hole_cx : b_tl->cx,
            b_tl->has_hole ? b_tl->hole_cy : b_tl->cy
        };

        for (uint32_t b = 0u; b < ring_cnt && found_cnt < cap; ++b) {
            if (b == a) continue;
            const SqrBlob *b1 = &s_blobs[ring_idx[b]];
            float p1[2] = {b1->has_hole ? b1->hole_cx : b1->cx, b1->has_hole ? b1->hole_cy : b1->cy};
            float v1x = p1[0] - tl_pt[0], v1y = p1[1] - tl_pt[1];
            float len1 = sqrtf(v1x * v1x + v1y * v1y);
            if (len1 < 10.0f) continue;

            for (uint32_t c = b + 1u; c < ring_cnt && found_cnt < cap; ++c) {
                if (c == a) continue;
                const SqrBlob *b2 = &s_blobs[ring_idx[c]];
                float p2[2] = {b2->has_hole ? b2->hole_cx : b2->cx, b2->has_hole ? b2->hole_cy : b2->cy};
                float v2x = p2[0] - tl_pt[0], v2y = p2[1] - tl_pt[1];
                float len2 = sqrtf(v2x * v2x + v2y * v2y);
                if (len2 < 10.0f) continue;

                float ratio = len1 / len2;
                if (ratio < 0.35f || ratio > 2.85f) continue;

                float dot = (v1x * v2x + v1y * v2y) / (len1 * len2);
                if (fabsf(dot) > 0.78f) continue;

                float mod_est = sqrtf((float)b_tl->area / 8.0f);
                float avg_len = 0.5f * (len1 + len2);
                if (avg_len < mod_est * 5.0f || avg_len > mod_est * 32.0f) continue;

                float cross = v1x * v2y - v1y * v2x;
                float tr_pt[2], bl_pt[2];
                if (cross >= 0.0f) {
                    tr_pt[0] = p1[0]; tr_pt[1] = p1[1];
                    bl_pt[0] = p2[0]; bl_pt[1] = p2[1];
                } else {
                    tr_pt[0] = p2[0]; tr_pt[1] = p2[1];
                    bl_pt[0] = p1[0]; bl_pt[1] = p1[1];
                }

                float scale_br = 13.5f / 13.0f;
                float br_est[2] = {
                    tl_pt[0] + (tr_pt[0] - tl_pt[0]) * scale_br + (bl_pt[0] - tl_pt[0]) * scale_br,
                    tl_pt[1] + (tr_pt[1] - tl_pt[1]) * scale_br + (bl_pt[1] - tl_pt[1]) * scale_br
                };

                float best_br[2] = {br_est[0], br_est[1]};
                float best_d2 = (0.40f * avg_len) * (0.40f * avg_len);
                bool found_br_blob = false;
                float avg_area = ((float)b_tl->area + (float)b1->area + (float)b2->area) / 3.0f;

                for (uint32_t d = 0u; d < blob_cnt; ++d) {
                    if (d == ring_idx[a] || d == ring_idx[b] || d == ring_idx[c]) continue;
                    const SqrBlob *bd = &s_blobs[d];
                    if ((float)bd->area < 0.12f * avg_area || (float)bd->area > 1.45f * avg_area) continue;
                    float dx = bd->cx - br_est[0];
                    float dy = bd->cy - br_est[1];
                    float d2 = dx * dx + dy * dy;
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        best_br[0] = bd->cx;
                        best_br[1] = bd->cy;
                        found_br_blob = true;
                    }
                }

                BloomSpatialQrDetection det;
                bool ok = false;
                if (found_br_blob) {
                    ok = try_candidate_quad(rgba, width, height, sx, sy,
                                            tl_pt, tr_pt, bl_pt, best_br, opts, &det);
                }
                if (!ok) {
                    ok = try_candidate_quad(rgba, width, height, sx, sy,
                                            tl_pt, tr_pt, bl_pt, br_est, opts, &det);
                }
                if (ok && !is_duplicate_detection(out_det, found_cnt, &det)) {
                    out_det[found_cnt++] = det;
                }
            }
        }
    }

    if (out_count) *out_count = found_cnt;
    return found_cnt > 0u;
}

/* ============================================================================
 * AR 3D Wireframe Box & RGB Pose Axes Overlay
 * ============================================================================ */

static void draw_pixel_blend(uint8_t *rgba, uint32_t w, uint32_t h,
                             int32_t x, int32_t y, const uint8_t col[4]) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    uint8_t *p = rgba + (((size_t)(uint32_t)y * (size_t)w + (size_t)(uint32_t)x) * 4u);
    p[0] = col[0];
    p[1] = col[1];
    p[2] = col[2];
    p[3] = 255u;
}

static void draw_line_thick(uint8_t *rgba, uint32_t w, uint32_t h,
                            float x0f, float y0f, float x1f, float y1f,
                            const uint8_t col[4], int32_t radius) {
    float dx = x1f - x0f;
    float dy = y1f - y0f;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f) {
        int32_t px = (int32_t)lroundf(x0f);
        int32_t py = (int32_t)lroundf(y0f);
        for (int32_t oy = -radius; oy <= radius; ++oy) {
            for (int32_t ox = -radius; ox <= radius; ++ox) {
                draw_pixel_blend(rgba, w, h, px + ox, py + oy, col);
            }
        }
        return;
    }
    uint32_t steps = (uint32_t)ceilf(len);
    if (steps > 4096u) steps = 4096u;
    float inv_s = 1.0f / (float)steps;
    for (uint32_t i = 0u; i <= steps; ++i) {
        float t = (float)i * inv_s;
        int32_t px = (int32_t)lroundf(x0f + t * dx);
        int32_t py = (int32_t)lroundf(y0f + t * dy);
        for (int32_t oy = -radius; oy <= radius; ++oy) {
            for (int32_t ox = -radius; ox <= radius; ++ox) {
                draw_pixel_blend(rgba, w, h, px + ox, py + oy, col);
            }
        }
    }
}

static bool project_tag_point(const float R[9], const float t[3],
                              float fx, float fy, float cx, float cy,
                              float lx, float ly, float lz,
                              float *out_u, float *out_v) {
    float px = R[0] * lx + R[1] * ly + R[2] * lz + t[0];
    float py = R[3] * lx + R[4] * ly + R[5] * lz + t[1];
    float pz = R[6] * lx + R[7] * ly + R[8] * lz + t[2];
    if (pz <= 0.02f) return false;
    *out_u = fx * (px / pz) + cx;
    *out_v = fy * (py / pz) + cy;
    return true;
}

void bloom_sqr_draw_ar_overlay_rgba8(uint8_t *rgba, uint32_t width, uint32_t height,
                                     const BloomSpatialQrDetectOpts *opts,
                                     const BloomSpatialQrDetection *det) {
    if (!rgba || !det || !det->found || width == 0u || height == 0u) return;

    float fx, fy, cx, cy;
    resolve_intrinsics(width, height, opts, &fx, &fy, &cx, &cy);

    float R[9];
    quat_to_rot(det->quat, R);

    float base_h = (det->payload.phys_size_mm > 0u)
                       ? ((float)det->payload.phys_size_mm * 0.0005f)
                       : 0.05f;
    float hx = (det->payload.bbox_half_mm[0] > 0u)
                   ? ((float)det->payload.bbox_half_mm[0] * 0.001f)
                   : base_h;
    float hy = (det->payload.bbox_half_mm[1] > 0u)
                   ? ((float)det->payload.bbox_half_mm[1] * 0.001f)
                   : base_h;
    float hz = (det->payload.bbox_half_mm[2] > 0u)
                   ? ((float)det->payload.bbox_half_mm[2] * 0.001f)
                   : base_h;

    const float corners[8][3] = {
        {-hx, -hy, +hz}, {+hx, -hy, +hz}, {+hx, +hy, +hz}, {-hx, +hy, +hz},
        {-hx, -hy, -hz}, {+hx, -hy, -hz}, {+hx, +hy, -hz}, {-hx, +hy, -hz}
    };
    float proj[8][2];
    bool vis[8];
    for (uint32_t i = 0u; i < 8u; ++i) {
        vis[i] = project_tag_point(R, det->pos_m, fx, fy, cx, cy,
                                   corners[i][0], corners[i][1], corners[i][2],
                                   &proj[i][0], &proj[i][1]);
    }

    static const uint32_t kEdges[12][2] = {
        {0u, 1u}, {1u, 2u}, {2u, 3u}, {3u, 0u}, /* back face */
        {4u, 5u}, {5u, 6u}, {6u, 7u}, {7u, 4u}, /* front face (toward viewer) */
        {0u, 4u}, {1u, 5u}, {2u, 6u}, {3u, 7u}  /* pillars */
    };
    static const uint8_t kColBack[4]  = {48u, 180u, 235u, 255u};
    static const uint8_t kColFront[4] = {120u, 245u, 255u, 255u};

    for (uint32_t e = 0u; e < 12u; ++e) {
        uint32_t i0 = kEdges[e][0];
        uint32_t i1 = kEdges[e][1];
        if (!vis[i0] || !vis[i1]) continue;
        const uint8_t *col = (e >= 4u && e < 8u) ? kColFront : kColBack;
        draw_line_thick(rgba, width, height,
                        proj[i0][0], proj[i0][1], proj[i1][0], proj[i1][1],
                        col, 1);
    }

    /* Draw RGB XYZ pose axes anchored at tag origin (blue shows outward surface normal -Z). */
    float axis_len = base_h * 1.4f;
    if (axis_len < 0.03f) axis_len = 0.03f;
    float ox = 0.0f, oy = 0.0f;
    if (project_tag_point(R, det->pos_m, fx, fy, cx, cy, 0.0f, 0.0f, 0.0f, &ox, &oy)) {
        const float axes[3][3] = {
            {axis_len, 0.0f, 0.0f},
            {0.0f, axis_len, 0.0f},
            {0.0f, 0.0f, -axis_len}
        };
        static const uint8_t kAxisCols[3][4] = {
            {255u, 64u, 64u, 255u},
            {64u, 255u, 64u, 255u},
            {64u, 160u, 255u, 255u}
        };
        for (uint32_t a = 0u; a < 3u; ++a) {
            float ax = 0.0f, ay = 0.0f;
            if (project_tag_point(R, det->pos_m, fx, fy, cx, cy,
                                  axes[a][0], axes[a][1], axes[a][2], &ax, &ay)) {
                draw_line_thick(rgba, width, height, ox, oy, ax, ay, kAxisCols[a], 1);
            }
        }
    }
}

/* ============================================================================
 * Temporal SE(3) Smoothing, B4_BOT Occlusion Coasting & Multi-Tag Rigidity
 * ============================================================================ */

static void sqr_quat_slerp_short(const float qa[4], const float qb[4], float alpha, float out[4]) {
    float b[4] = {qb[0], qb[1], qb[2], qb[3]};
    float dot = qa[0] * b[0] + qa[1] * b[1] + qa[2] * b[2] + qa[3] * b[3];
    if (dot < 0.0f) {
        dot = -dot;
        b[0] = -b[0];
        b[1] = -b[1];
        b[2] = -b[2];
        b[3] = -b[3];
    }
    if (dot > 0.9995f) {
        for (uint32_t i = 0u; i < 4u; ++i) out[i] = qa[i] + alpha * (b[i] - qa[i]);
    } else {
        float theta = acosf(dot);
        float s = sinf(theta);
        float w0 = sinf((1.0f - alpha) * theta) / s;
        float w1 = sinf(alpha * theta) / s;
        for (uint32_t i = 0u; i < 4u; ++i) out[i] = w0 * qa[i] + w1 * b[i];
    }
    float n = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
    if (n > 1e-8f) {
        float inv_n = 1.0f / n;
        for (uint32_t i = 0u; i < 4u; ++i) out[i] *= inv_n;
    } else {
        out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
    }
}

static void sqr_quat_to_euler_ypr(const float q[4], float out_ypr[3]) {
    float R[9];
    quat_to_rot(q, R);
    float sy = -R[6];
    if (sy > 1.0f) sy = 1.0f;
    if (sy < -1.0f) sy = -1.0f;
    float pitch = asinf(sy);
    float roll = atan2f(R[7], R[8]);
    float yaw = atan2f(R[3], R[0]);
    out_ypr[0] = yaw;
    out_ypr[1] = pitch;
    out_ypr[2] = roll;
}

void bloom_sqr_tracker_init(BloomSqrTracker *tr, float pos_alpha, float rot_alpha,
                            uint32_t max_coast_frames) {
    if (!tr) return;
    memset(tr, 0, sizeof(*tr));
    tr->pos_alpha = (pos_alpha > 0.0f && pos_alpha <= 1.0f) ? pos_alpha : 0.45f;
    tr->rot_alpha = (rot_alpha > 0.0f && rot_alpha <= 1.0f) ? rot_alpha : 0.40f;
    tr->max_coast_frames = (max_coast_frames > 0u) ? max_coast_frames : 8u;
}

uint32_t bloom_sqr_tracker_update(BloomSqrTracker *tr, const BloomSpatialQrDetection *raw_dets,
                                  uint32_t raw_count, BloomSpatialQrDetection *out_dets,
                                  uint32_t max_out) {
    if (!tr) return 0u;
    if (raw_count > BLOOM_SQR_MAX_DETECTIONS) raw_count = BLOOM_SQR_MAX_DETECTIONS;

    bool slot_matched[BLOOM_SQR_MAX_DETECTIONS];
    bool raw_matched[BLOOM_SQR_MAX_DETECTIONS];
    memset(slot_matched, 0, sizeof(slot_matched));
    memset(raw_matched, 0, sizeof(raw_matched));

    /* 1. Match existing tracks by tag_id. */
    if (raw_dets) {
        for (uint32_t s = 0u; s < BLOOM_SQR_MAX_DETECTIONS; ++s) {
            if (!tr->slots[s].active) continue;
            for (uint32_t r = 0u; r < raw_count; ++r) {
                if (raw_matched[r] || !raw_dets[r].found) continue;
                if (raw_dets[r].payload.tag_id != tr->slots[s].tag_id) continue;

                slot_matched[s] = true;
                raw_matched[r] = true;
                BloomSqrTrackSlot *sl = &tr->slots[s];
                const BloomSpatialQrDetection *rd = &raw_dets[r];

                sl->occluded = false;
                sl->missed_frames = 0u;
                sl->hits++;
                sl->det.found = true;
                sl->det.ecc_errors_corrected = rd->ecc_errors_corrected;
                sl->det.payload = rd->payload;
                sl->det.reproj_err_px = rd->reproj_err_px;
                memcpy(sl->det.corners_px, rd->corners_px, sizeof(rd->corners_px));

                for (uint32_t k = 0u; k < 3u; ++k) {
                    sl->det.pos_m[k] += tr->pos_alpha * (rd->pos_m[k] - sl->det.pos_m[k]);
                }
                float q_sm[4];
                sqr_quat_slerp_short(sl->det.quat, rd->quat, tr->rot_alpha, q_sm);
                memcpy(sl->det.quat, q_sm, sizeof(q_sm));
                sqr_quat_to_euler_ypr(sl->det.quat, sl->det.euler_ypr);
                break;
            }
        }
    }

    /* 2. B4_BOT occlusion coasting on missed tracks. */
    for (uint32_t s = 0u; s < BLOOM_SQR_MAX_DETECTIONS; ++s) {
        if (!tr->slots[s].active || slot_matched[s]) continue;
        tr->slots[s].missed_frames++;
        tr->slots[s].occluded = true;
        if (tr->slots[s].missed_frames > tr->max_coast_frames) {
            tr->slots[s].active = false;
            tr->slots[s].occluded = false;
        }
    }

    /* 3. Spawn new track slots for newly observed tags. */
    if (raw_dets) {
        for (uint32_t r = 0u; r < raw_count; ++r) {
            if (raw_matched[r] || !raw_dets[r].found) continue;
            for (uint32_t s = 0u; s < BLOOM_SQR_MAX_DETECTIONS; ++s) {
                if (!tr->slots[s].active) {
                    BloomSqrTrackSlot *sl = &tr->slots[s];
                    memset(sl, 0, sizeof(*sl));
                    sl->active = true;
                    sl->occluded = false;
                    sl->tag_id = raw_dets[r].payload.tag_id;
                    sl->hits = 1u;
                    sl->det = raw_dets[r];
                    break;
                }
            }
        }
    }

    /* 4. Multi-tag pairwise 3D metric rigidity check (detect physical tag displacement/tamper). */
    tr->rigidity_tamper = false;
    tr->tamper_tag_a = 0u;
    tr->tamper_tag_b = 0u;
    tr->tamper_delta_m = 0.0f;

    if (raw_dets) {
        for (uint32_t i = 0u; i < raw_count; ++i) {
            if (!raw_dets[i].found) continue;
            for (uint32_t j = i + 1u; j < raw_count; ++j) {
                if (!raw_dets[j].found) continue;
                uint32_t a = raw_dets[i].payload.tag_id;
                uint32_t b = raw_dets[j].payload.tag_id;
                if (a == b) continue;
                if (a > b) {
                    uint32_t tmp = a;
                    a = b;
                    b = tmp;
                }
                float dx = raw_dets[i].pos_m[0] - raw_dets[j].pos_m[0];
                float dy = raw_dets[i].pos_m[1] - raw_dets[j].pos_m[1];
                float dz = raw_dets[i].pos_m[2] - raw_dets[j].pos_m[2];
                float dist = sqrtf(dx * dx + dy * dy + dz * dz);

                int32_t found_p = -1;
                int32_t free_p = -1;
                for (uint32_t p = 0u; p < BLOOM_SQR_MAX_RIGID_PAIRS; ++p) {
                    if (tr->rigid_pairs[p].used) {
                        if (tr->rigid_pairs[p].tag_a == a && tr->rigid_pairs[p].tag_b == b) {
                            found_p = (int32_t)p;
                            break;
                        }
                    } else if (free_p < 0) {
                        free_p = (int32_t)p;
                    }
                }
                if (found_p >= 0) {
                    float ref = tr->rigid_pairs[(uint32_t)found_p].ref_dist_m;
                    float delta = fabsf(dist - ref);
                    float tol = 0.15f * ref;
                    if (tol < 0.05f) tol = 0.05f;
                    if (delta > tol) {
                        tr->rigidity_tamper = true;
                        tr->tamper_tag_a = a;
                        tr->tamper_tag_b = b;
                        tr->tamper_delta_m = delta;
                    }
                } else if (free_p >= 0) {
                    tr->rigid_pairs[(uint32_t)free_p].used = true;
                    tr->rigid_pairs[(uint32_t)free_p].tag_a = a;
                    tr->rigid_pairs[(uint32_t)free_p].tag_b = b;
                    tr->rigid_pairs[(uint32_t)free_p].ref_dist_m = dist;
                }
            }
        }
    }

    /* 5. Emit active smoothed/coasting detections. */
    uint32_t out_n = 0u;
    uint32_t total_active = 0u;
    for (uint32_t s = 0u; s < BLOOM_SQR_MAX_DETECTIONS; ++s) {
        if (!tr->slots[s].active) continue;
        total_active++;
        if (out_dets && out_n < max_out) {
            out_dets[out_n++] = tr->slots[s].det;
        }
    }
    tr->active_count = total_active;
    return total_active;
}

float bloom_sqr_calibrate_focal(const BloomSpatialQrDetection *det, float known_dist_m) {
    if (!det || !det->found || known_dist_m <= 0.01f || det->payload.phys_size_mm == 0u) {
        return 0.0f;
    }
    const float *c = det->corners_px;
    float s0 = sqrtf((c[2] - c[0]) * (c[2] - c[0]) + (c[3] - c[1]) * (c[3] - c[1]));
    float s1 = sqrtf((c[4] - c[2]) * (c[4] - c[2]) + (c[5] - c[3]) * (c[5] - c[3]));
    float s2 = sqrtf((c[6] - c[4]) * (c[6] - c[4]) + (c[7] - c[5]) * (c[7] - c[5]));
    float s3 = sqrtf((c[0] - c[6]) * (c[0] - c[6]) + (c[1] - c[7]) * (c[1] - c[7]));
    float avg_px = 0.25f * (s0 + s1 + s2 + s3);
    float phys_m = (float)det->payload.phys_size_mm * 0.001f;
    return (avg_px * known_dist_m) / phys_m;
}
