#include "bloom_noneuclid.h"

#include <math.h>
#include <string.h>

static inline float ne_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline float ne_sinhf(float x) {
    float ax = fabsf(x);
    if (ax < 1e-3f) {
        return x * (1.0f + (x * x) * (1.0f / 6.0f));
    }
    return 0.5f * (expf(x) - expf(-x));
}

static inline float ne_coshf(float x) {
    return 0.5f * (expf(x) + expf(-x));
}

static float ne_dot4(const float a[4], const float b[4]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

static void ne_norm4(float v[4]) {
    float l2 = ne_dot4(v, v);
    if (l2 > 1e-12f) {
        float inv = 1.0f / sqrtf(l2);
        v[0] *= inv;
        v[1] *= inv;
        v[2] *= inv;
        v[3] *= inv;
    } else {
        v[0] = 0.0f;
        v[1] = 0.0f;
        v[2] = 0.0f;
        v[3] = 1.0f;
    }
}

/* Determinant-cofactor 4D ternary cross product orthogonal to a, b, c. */
static void ne_cross4(const float a[4], const float b[4], const float c[4], float out[4]) {
    float d23 = b[2] * c[3] - b[3] * c[2];
    float d13 = b[1] * c[3] - b[3] * c[1];
    float d12 = b[1] * c[2] - b[2] * c[1];
    float d03 = b[0] * c[3] - b[3] * c[0];
    float d02 = b[0] * c[2] - b[2] * c[0];
    float d01 = b[0] * c[1] - b[1] * c[0];

    out[0] = -(a[1] * d23 - a[2] * d13 + a[3] * d12);
    out[1] =  (a[0] * d23 - a[2] * d03 + a[3] * d02);
    out[2] = -(a[0] * d13 - a[1] * d03 + a[3] * d01);
    out[3] =  (a[0] * d12 - a[1] * d02 + a[2] * d01);
}

void bloom_s3_geodesic_step(const float p[4], const float v[4], float t,
                            float out_p[4], float out_v[4]) {
    if (!p || !v || !out_p) return;
    float ct = cosf(t);
    float st = sinf(t);
    float tp[4], tv[4];
    for (uint32_t i = 0u; i < 4u; ++i) {
        tp[i] = ct * p[i] + st * v[i];
        tv[i] = -st * p[i] + ct * v[i];
    }
    ne_norm4(tp);
    memcpy(out_p, tp, sizeof(tp));
    if (out_v) {
        float proj = ne_dot4(tv, tp);
        for (uint32_t i = 0u; i < 4u; ++i) tv[i] -= proj * tp[i];
        ne_norm4(tv);
        memcpy(out_v, tv, sizeof(tv));
    }
}

float bloom_s3_distance(const float a[4], const float b[4]) {
    if (!a || !b) return 0.0f;
    return acosf(ne_clampf(ne_dot4(a, b), -1.0f, 1.0f));
}

void bloom_so4_double_rotate(const float p[4], float theta_xy, float theta_zw,
                             float out[4]) {
    if (!p || !out) return;
    float c1 = cosf(theta_xy), s1 = sinf(theta_xy);
    float c2 = cosf(theta_zw), s2 = sinf(theta_zw);
    float r[4];
    r[0] = c1 * p[0] - s1 * p[1];
    r[1] = s1 * p[0] + c1 * p[1];
    r[2] = c2 * p[2] - s2 * p[3];
    r[3] = s2 * p[2] + c2 * p[3];
    memcpy(out, r, sizeof(r));
}

float bloom_h3_minkowski_dot(const float a[4], const float b[4]) {
    if (!a || !b) return 0.0f;
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] - a[3] * b[3];
}

static void ne_h3_normalize_point(float p[4]) {
    float n2 = p[0] * p[0] + p[1] * p[1] + p[2] * p[2] - p[3] * p[3];
    if (n2 < -1e-6f) {
        float inv = 1.0f / sqrtf(-n2);
        p[0] *= inv;
        p[1] *= inv;
        p[2] *= inv;
        p[3] *= inv;
    } else {
        float s = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
        p[3] = sqrtf(1.0f + s);
    }
}

static void ne_h3_normalize_tangent(const float p[4], float v[4]) {
    float pv = bloom_h3_minkowski_dot(p, v);
    for (uint32_t i = 0u; i < 4u; ++i) {
        v[i] += pv * p[i];
    }
    float vv = bloom_h3_minkowski_dot(v, v);
    if (vv > 1e-12f) {
        float inv = 1.0f / sqrtf(vv);
        for (uint32_t i = 0u; i < 4u; ++i) v[i] *= inv;
    }
}

void bloom_h3_geodesic_step(const float p[4], const float v[4], float t,
                            float out_p[4], float out_v[4]) {
    if (!p || !v || !out_p) return;
    float cht = ne_coshf(t);
    float sht = ne_sinhf(t);
    float tp[4], tv[4];
    for (uint32_t i = 0u; i < 4u; ++i) {
        tp[i] = cht * p[i] + sht * v[i];
        tv[i] = sht * p[i] + cht * v[i];
    }
    ne_h3_normalize_point(tp);
    memcpy(out_p, tp, sizeof(tp));
    if (out_v) {
        ne_h3_normalize_tangent(tp, tv);
        memcpy(out_v, tv, sizeof(tv));
    }
}

void bloom_h3_lorentz_boost(const float p[4], uint32_t axis, float rapidity,
                            float out[4]) {
    if (!p || !out || axis >= 3u) return;
    float r[4] = {p[0], p[1], p[2], p[3]};
    float c = ne_coshf(rapidity);
    float s = ne_sinhf(rapidity);
    float a = r[axis];
    float w = r[3];
    r[axis] = c * a + s * w;
    r[3]    = s * a + c * w;
    memcpy(out, r, sizeof(r));
}

/* Exact {4,3,5} regular hyperbolic cubic honeycomb face constants:
 * sinh^2(a) = cos(pi/5) = (1 + sqrt(5)) / 4. */
#define NE_H3_COSH_FACE 1.3449970f
#define NE_H3_SINH_FACE 0.8994537f

uint32_t bloom_h3_fold_honeycomb(float p[4], uint32_t max_iters) {
    if (!p || max_iters == 0u) return 0u;
    uint32_t folds = 0u;
    for (uint32_t it = 0u; it < max_iters; ++it) {
        bool changed = false;
        for (uint32_t k = 0u; k < 3u; ++k) {
            if (p[k] < 0.0f) {
                p[k] = -p[k];
                changed = true;
            }
        }
        float d0 = p[0] * NE_H3_COSH_FACE - p[3] * NE_H3_SINH_FACE;
        float d1 = p[1] * NE_H3_COSH_FACE - p[3] * NE_H3_SINH_FACE;
        float d2 = p[2] * NE_H3_COSH_FACE - p[3] * NE_H3_SINH_FACE;

        uint32_t best_k = 3u;
        float best_d = 1e-5f;
        if (d0 > best_d) { best_d = d0; best_k = 0u; }
        if (d1 > best_d) { best_d = d1; best_k = 1u; }
        if (d2 > best_d) { best_d = d2; best_k = 2u; }
        if (best_k < 3u) {
            p[best_k] -= 2.0f * best_d * NE_H3_COSH_FACE;
            p[3]      -= 2.0f * best_d * NE_H3_SINH_FACE;
            changed = true;
            folds++;
        }
        if (!changed) break;
    }
    for (uint32_t k = 0u; k < 3u; ++k) {
        if (p[k] < 0.0f) p[k] = -p[k];
    }
    return folds;
}

static void ne_build_s3_camera(float t, BloomNonEuclidUniforms *out) {
    /* Stay ~0.7 rad away from the Clifford Torus (pi/4 = 0.785) so the whole
     * curved 4D ring, Hopf fibers, and 8-cell lattice ribs remain in view. */
    float alpha = 0.14f + 0.08f * sinf(0.50f * t);
    float beta  = 0.42f * t;
    float gamma = -0.35f * t + 0.4f;

    float ca = cosf(alpha), sa = sinf(alpha);
    float p[4] = {
        ca * cosf(beta),
        ca * sinf(beta),
        sa * cosf(gamma),
        sa * sinf(gamma)
    };
    ne_norm4(p);

    /* Aim toward a point on the Clifford torus sweeping around S^3. */
    float tgt[4] = {
        0.70710678f * cosf(beta + 0.95f),
        0.70710678f * sinf(beta + 0.95f),
        0.70710678f * cosf(gamma + 0.75f),
        0.70710678f * sinf(gamma + 0.75f)
    };
    ne_norm4(tgt);

    float fwd[4];
    float pt = ne_dot4(p, tgt);
    for (uint32_t i = 0u; i < 4u; ++i) fwd[i] = tgt[i] - pt * p[i];
    if (ne_dot4(fwd, fwd) < 1e-4f) {
        fwd[0] = -p[1]; fwd[1] = p[0]; fwd[2] = -p[3]; fwd[3] = p[2];
    }
    ne_norm4(fwd);

    float seed_up[4] = {0.15f * sinf(0.3f * t), 0.15f * cosf(0.3f * t), 1.0f, 0.2f};
    float pf = ne_dot4(p, seed_up);
    float ff = ne_dot4(fwd, seed_up);
    float up[4];
    for (uint32_t i = 0u; i < 4u; ++i) up[i] = seed_up[i] - pf * p[i] - ff * fwd[i];
    if (ne_dot4(up, up) < 1e-4f) {
        float alt[4] = {0.0f, 1.0f, 0.0f, 0.0f};
        float pa = ne_dot4(p, alt), fa = ne_dot4(fwd, alt);
        for (uint32_t i = 0u; i < 4u; ++i) up[i] = alt[i] - pa * p[i] - fa * fwd[i];
    }
    ne_norm4(up);

    float right[4];
    ne_cross4(p, up, fwd, right);
    ne_norm4(right);
    ne_cross4(p, fwd, right, up);
    ne_norm4(up);

    memcpy(out->cam_pos, p, sizeof(p));
    memcpy(out->cam_right, right, sizeof(right));
    memcpy(out->cam_up, up, sizeof(up));
    memcpy(out->cam_fwd, fwd, sizeof(fwd));
    out->rot_xy = 0.40f * t;
    out->rot_zw = -0.27f * t;
}

static void ne_build_h3_camera(float t, BloomNonEuclidUniforms *out) {
    /* Orbit smoothly inside the {4,3,5} chamber while boosting along Z and swaying X/Y. */
    float p[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
    float fwd[4]   = {0.0f, 0.0f, 1.0f, 0.0f};
    float right[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    float up[4]    = {0.0f, 1.0f, 0.0f, 0.0f};

    float yaw = 0.35f * sinf(0.45f * t) + 0.12f * t;
    float pitch = 0.22f * cosf(0.60f * t);
    float cy = cosf(yaw), sy = sinf(yaw);
    float cp = cosf(pitch), sp = sinf(pitch);

    float f0[4] = {cy * sp * 0.0f + sy * cp, sp, cy * cp, 0.0f};
    float r0[4] = {cy, 0.0f, -sy, 0.0f};
    float u0[4] = {-sy * sp, cp, -cy * sp, 0.0f};
    memcpy(fwd, f0, sizeof(f0));
    memcpy(right, r0, sizeof(r0));
    memcpy(up, u0, sizeof(u0));

    float rapid_z = 0.48f * t;
    float rapid_x = 0.24f + 0.08f * sinf(0.75f * t);
    float rapid_y = 0.18f + 0.06f * cosf(0.50f * t);

    bloom_h3_lorentz_boost(p, 2u, rapid_z, p);
    bloom_h3_lorentz_boost(fwd, 2u, rapid_z, fwd);
    bloom_h3_lorentz_boost(right, 2u, rapid_z, right);
    bloom_h3_lorentz_boost(up, 2u, rapid_z, up);

    bloom_h3_lorentz_boost(p, 0u, rapid_x, p);
    bloom_h3_lorentz_boost(fwd, 0u, rapid_x, fwd);
    bloom_h3_lorentz_boost(right, 0u, rapid_x, right);
    bloom_h3_lorentz_boost(up, 0u, rapid_x, up);

    bloom_h3_lorentz_boost(p, 1u, rapid_y, p);
    bloom_h3_lorentz_boost(fwd, 1u, rapid_y, fwd);
    bloom_h3_lorentz_boost(right, 1u, rapid_y, right);
    bloom_h3_lorentz_boost(up, 1u, rapid_y, up);

    ne_h3_normalize_point(p);
    ne_h3_normalize_tangent(p, fwd);
    /* Re-orthogonalize up and right in tangent space using standard Lorentz Gram-Schmidt. */
    ne_h3_normalize_tangent(p, right);
    float rf = bloom_h3_minkowski_dot(right, fwd);
    for (uint32_t i = 0u; i < 4u; ++i) right[i] -= rf * fwd[i];
    ne_h3_normalize_tangent(p, right);

    ne_h3_normalize_tangent(p, up);
    float uf = bloom_h3_minkowski_dot(up, fwd);
    float ur = bloom_h3_minkowski_dot(up, right);
    for (uint32_t i = 0u; i < 4u; ++i) up[i] -= uf * fwd[i] + ur * right[i];
    ne_h3_normalize_tangent(p, up);

    memcpy(out->cam_pos, p, sizeof(p));
    memcpy(out->cam_right, right, sizeof(right));
    memcpy(out->cam_up, up, sizeof(up));
    memcpy(out->cam_fwd, fwd, sizeof(fwd));
    out->rot_xy = 0.50f * t;
    out->rot_zw = 0.0f;
}

bool bloom_noneuclid_make_frame_uniforms(uint32_t width, uint32_t height,
                                         uint32_t mode, float time_sec,
                                         BloomNonEuclidUniforms *out) {
    if (!out || width == 0u || height == 0u || width > 8192u || height > 8192u) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->width = width;
    out->height = height;
    out->mode = mode;
    out->time_sec = time_sec;
    out->exposure = 1.05f;

    if (mode == BLOOM_NE_MODE_S3) {
        out->morph = 0.0f;
        ne_build_s3_camera(time_sec, out);
    } else if (mode == BLOOM_NE_MODE_H3) {
        out->morph = 1.0f;
        ne_build_h3_camera(time_sec, out);
    } else {
        /* SHOWCASE: 0..4.8s = S^3, 4.8..5.4s smooth morph, 5.4..10.0s = H^3. */
        if (time_sec < 4.8f) {
            out->morph = 0.0f;
            ne_build_s3_camera(time_sec, out);
        } else if (time_sec > 5.4f) {
            out->morph = 1.0f;
            ne_build_h3_camera(time_sec - 4.8f, out);
        } else {
            float m = ne_clampf((time_sec - 4.8f) / 0.6f, 0.0f, 1.0f);
            m = m * m * (3.0f - 2.0f * m);
            out->morph = m;
            /* Shader handles blending between S^3 & H^3 passes when 0 < morph < 1. */
            ne_build_h3_camera(time_sec - 4.8f, out);
        }
    }
    return true;
}
