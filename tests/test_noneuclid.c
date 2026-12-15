#include "bloom_noneuclid.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

static float dot4_r(const float a[4], const float b[4]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

int main(void) {
    /* 1. S^3 geodesic periodicity & antipodal check */
    const float p0[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    const float v0[4] = {0.0f, 0.0f, 1.0f, 0.0f};
    float p_half[4], p_anti[4], p_full[4], v_tmp[4];
    bloom_s3_geodesic_step(p0, v0, 1.5707963f, p_half, v_tmp);
    bloom_s3_geodesic_step(p0, v0, 3.1415927f, p_anti, v_tmp);
    bloom_s3_geodesic_step(p0, v0, 6.2831853f, p_full, v_tmp);
    assert(fabsf(sqrtf(dot4_r(p_half, p_half)) - 1.0f) < 1e-5f);
    assert(fabsf(bloom_s3_distance(p0, p_anti) - 3.1415927f) < 1e-3f);
    assert(bloom_s3_distance(p0, p_full) < 1e-3f);

    /* 2. SO(4) double rotation norm & orthogonality invariance */
    float p_rot[4];
    bloom_so4_double_rotate(p_half, 0.9f, -1.3f, p_rot);
    assert(fabsf(sqrtf(dot4_r(p_rot, p_rot)) - 1.0f) < 1e-5f);

    /* 3. H^3 Minkowski hyperboloid invariant & Lorentz boost */
    const float ho[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const float hv[4] = {0.6f, 0.8f, 0.0f, 0.0f};
    float hp[4], hv2[4], hb[4];
    bloom_h3_geodesic_step(ho, hv, 2.2f, hp, hv2);
    assert(fabsf(bloom_h3_minkowski_dot(hp, hp) + 1.0f) < 1e-4f);
    assert(fabsf(bloom_h3_minkowski_dot(hp, hv2)) < 1e-4f);
    assert(fabsf(bloom_h3_minkowski_dot(hv2, hv2) - 1.0f) < 1e-4f);
    bloom_h3_lorentz_boost(hp, 2u, 1.15f, hb);
    assert(fabsf(bloom_h3_minkowski_dot(hb, hb) + 1.0f) < 1e-4f);

    /* 4. Hyperbolic honeycomb reflection folding preserves hyperboloid sheet & idempotence */
    float folded[4] = {hp[0], hp[1], hp[2], hp[3]};
    (void)bloom_h3_fold_honeycomb(folded, 20u);
    assert(fabsf(bloom_h3_minkowski_dot(folded, folded) + 1.0f) < 1e-3f);
    uint32_t second = bloom_h3_fold_honeycomb(folded, 20u);
    assert(second == 0u);

    /* 5. Camera uniform frames across all modes + bounds guard */
    BloomNonEuclidUniforms u;
    assert(!bloom_noneuclid_make_frame_uniforms(0u, 720u, BLOOM_NE_MODE_S3, 1.0f, &u));
    assert(!bloom_noneuclid_make_frame_uniforms(9000u, 720u, BLOOM_NE_MODE_S3, 1.0f, &u));
    assert(bloom_noneuclid_make_frame_uniforms(1280u, 720u, BLOOM_NE_MODE_S3, 1.5f, &u));
    assert(fabsf(sqrtf(dot4_r(u.cam_pos, u.cam_pos)) - 1.0f) < 1e-4f);
    assert(fabsf(dot4_r(u.cam_pos, u.cam_fwd)) < 1e-4f);
    assert(bloom_noneuclid_make_frame_uniforms(1280u, 720u, BLOOM_NE_MODE_H3, 3.0f, &u));
    assert(fabsf(bloom_h3_minkowski_dot(u.cam_pos, u.cam_pos) + 1.0f) < 1e-4f);

    printf("ALL NON-EUCLIDEAN (S3 & H3) TESTS PASSED!\n");
    return 0;
}
