#ifndef BLOOM_NONEUCLID_H
#define BLOOM_NONEUCLID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Deterministic Pure-C17 Non-Euclidean Geometry Core (S^3 3-Sphere & H^3 Hyperbolic)
 * plus Metal 3 Raymarching Shader Host (`bloom_noneuclid_export_mp4_mac`).
 *
 * Freestanding wasm32-safe in C17 core (0 heap allocations, stack <= 8192 B,
 * zero external coupling).
 */

typedef enum {
    BLOOM_NE_MODE_S3 = 0u,
    BLOOM_NE_MODE_H3 = 1u,
    BLOOM_NE_MODE_SHOWCASE = 2u
} BloomNonEuclidMode;

/** 16-byte aligned uniform block shared verbatim with `shaders/bloom_noneuclid.metal`. */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t mode;      /**< BloomNonEuclidMode. */
    float    time_sec;
    float    morph;     /**< 0.0 = S^3, 1.0 = H^3 (used in SHOWCASE crossfade). */
    float    rot_xy;    /**< SO(4) planar angle in XY. */
    float    rot_zw;    /**< SO(4) planar angle in ZW. */
    float    exposure;
    float    cam_pos[4];
    float    cam_right[4];
    float    cam_up[4];
    float    cam_fwd[4];
} BloomNonEuclidUniforms;

/** S^3 geodesic step along unit 3-sphere in R^4: cos(t)*p + sin(t)*v. */
void bloom_s3_geodesic_step(const float p[4], const float v[4], float t,
                            float out_p[4], float out_v[4]);

/** Geodesic distance on unit S^3 in radians [0, pi]. */
float bloom_s3_distance(const float a[4], const float b[4]);

/** Double SO(4) rotation in orthogonal planes (X,Y) and (Z,W). */
void bloom_so4_double_rotate(const float p[4], float theta_xy, float theta_zw,
                             float out[4]);

/** Minkowski bilinear form in R^{3,1}: a0*b0 + a1*b1 + a2*b2 - a3*b3. */
float bloom_h3_minkowski_dot(const float a[4], const float b[4]);

/** H^3 geodesic step on hyperboloid model: cosh(t)*p + sinh(t)*v. */
void bloom_h3_geodesic_step(const float p[4], const float v[4], float t,
                            float out_p[4], float out_v[4]);

/** Lorentz boost along spatial axis `axis` (0=X, 1=Y, 2=Z) by rapidity. */
void bloom_h3_lorentz_boost(const float p[4], uint32_t axis, float rapidity,
                            float out[4]);

/** Fold a hyperboloid point into the fundamental {4,3,5} honeycomb cell. Returns fold count. */
uint32_t bloom_h3_fold_honeycomb(float p[4], uint32_t max_iters);

/** Build animated geodesic camera & SO(4) uniforms for frame at `time_sec`. */
bool bloom_noneuclid_make_frame_uniforms(uint32_t width, uint32_t height,
                                         uint32_t mode, float time_sec,
                                         BloomNonEuclidUniforms *out);

#ifndef BLOOM_WASM_FREESTANDING
/** Render a Non-Euclidean GPU Metal 3 animation and encode to MP4 via ffmpeg. */
bool bloom_noneuclid_export_mp4_mac(uint32_t mode, uint32_t width, uint32_t height,
                                   uint32_t frames, uint32_t fps, const char *out_mp4);
#endif

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_NONEUCLID_H */
