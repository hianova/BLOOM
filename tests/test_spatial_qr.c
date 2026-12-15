#include "bloom_spatial_qr.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static bool is_reserved_cell_test(uint32_t r, uint32_t c) {
    if (r <= 3u && c <= 3u) return true;
    if (r <= 3u && c >= 12u) return true;
    if (r >= 12u && c <= 3u) return true;
    if (r >= 13u && c >= 13u) return true;
    return false;
}

static void flip_data_byte_in_matrix(uint8_t matrix[256], uint32_t target_byte) {
    uint32_t bit_idx = 0u;
    for (uint32_t r = 0u; r < 16u; ++r) {
        for (uint32_t c = 0u; c < 16u; ++c) {
            if (is_reserved_cell_test(r, c)) continue;
            if ((bit_idx >> 3u) == target_byte && (bit_idx & 7u) < 4u) {
                matrix[r * 16u + c] ^= 1u;
            }
            bit_idx += 1u;
        }
    }
}

static void euler_zyx_to_mat(float yaw, float pitch, float roll, float R[9]) {
    float cy = cosf(yaw),   sy = sinf(yaw);
    float cp = cosf(pitch), sp = sinf(pitch);
    float cr = cosf(roll),  sr = sinf(roll);
    R[0] = cy * cp;  R[1] = cy * sp * sr - sy * cr;  R[2] = cy * sp * cr + sy * sr;
    R[3] = sy * cp;  R[4] = sy * sp * sr + cy * cr;  R[5] = sy * sp * cr - cy * sr;
    R[6] = -sp;      R[7] = cp * sr;                 R[8] = cp * cr;
}

static float rot_angle_deg_from_quat(const float R_gt[9], const float q[4]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float R_est[9];
    float xx = x * x, yy = y * y, zz = z * z;
    float xy = x * y, xz = x * z, yz = y * z;
    float wx = w * x, wy = w * y, wz = w * z;
    R_est[0] = 1.0f - 2.0f * (yy + zz); R_est[1] = 2.0f * (xy - wz);        R_est[2] = 2.0f * (xz + wy);
    R_est[3] = 2.0f * (xy + wz);        R_est[4] = 1.0f - 2.0f * (xx + zz); R_est[5] = 2.0f * (yz - wx);
    R_est[6] = 2.0f * (xz - wy);        R_est[7] = 2.0f * (yz + wx);        R_est[8] = 1.0f - 2.0f * (xx + yy);

    float tr = 0.0f;
    for (uint32_t r = 0u; r < 3u; ++r) {
        for (uint32_t c = 0u; c < 3u; ++c) {
            tr += R_gt[r * 3u + c] * R_est[r * 3u + c];
        }
    }
    float cos_ang = (tr - 1.0f) * 0.5f;
    if (cos_ang > 1.0f) cos_ang = 1.0f;
    if (cos_ang < -1.0f) cos_ang = -1.0f;
    return acosf(cos_ang) * (180.0f / 3.14159265358979323846f);
}

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *state = x;
    return x;
}

static void render_synthetic_perspective_tag(uint8_t *rgba, uint32_t w, uint32_t h,
                                             const BloomSpatialQrDetectOpts *cam,
                                             const uint8_t matrix[256], uint16_t phys_size_mm,
                                             const float R[9], const float t[3],
                                             float noise_amp, uint32_t seed) {
    float side_m = (float)phys_size_mm * 0.001f;
    float half_m = side_m * 0.5f;
    float mod_m = side_m / 16.0f;
    float quiet_half_m = half_m + mod_m; /* 1-cell white quiet zone */

    /* Plane normal in camera frame is R * [0, 0, 1] = col 2 of R. */
    float n[3] = {R[2], R[5], R[8]};
    float d_plane = n[0] * t[0] + n[1] * t[1] + n[2] * t[2];

    for (uint32_t py = 0u; py < h; ++py) {
        for (uint32_t px = 0u; px < w; ++px) {
            float acc = 0.0f;
            int hits = 0;
            /* 2x2 supersampling for crisp anti-aliased synthetic edges. */
            for (int sy = 0; sy < 2; ++sy) {
                for (int sx = 0; sx < 2; ++sx) {
                    float u = (float)px + ((float)sx + 0.5f) * 0.5f;
                    float v = (float)py + ((float)sy + 0.5f) * 0.5f;
                    float ray[3] = {(u - cam->cx) / cam->fx, (v - cam->cy) / cam->fy, 1.0f};
                    float denom = n[0] * ray[0] + n[1] * ray[1] + n[2] * ray[2];
                    if (fabsf(denom) < 1e-6f) continue;
                    float lambda = d_plane / denom;
                    if (lambda <= 0.05f) continue;

                    float p_rel[3] = {
                        lambda * ray[0] - t[0],
                        lambda * ray[1] - t[1],
                        lambda * ray[2] - t[2]
                    };
                    float lx = R[0] * p_rel[0] + R[3] * p_rel[1] + R[6] * p_rel[2];
                    float ly = R[1] * p_rel[0] + R[4] * p_rel[1] + R[7] * p_rel[2];

                    if (fabsf(lx) <= quiet_half_m && fabsf(ly) <= quiet_half_m) {
                        hits += 1;
                        if (fabsf(lx) <= half_m && fabsf(ly) <= half_m) {
                            float mc_f = ((lx + half_m) / side_m) * 16.0f;
                            float mr_f = ((ly + half_m) / side_m) * 16.0f;
                            uint32_t mc = (mc_f >= 15.999f) ? 15u : (uint32_t)mc_f;
                            uint32_t mr = (mr_f >= 15.999f) ? 15u : (uint32_t)mr_f;
                            acc += (matrix[mr * 16u + mc] != 0u) ? 20.0f : 235.0f;
                        } else {
                            acc += 235.0f; /* white quiet zone */
                        }
                    }
                }
            }
            if (hits > 0) {
                float lum = acc / (float)hits;
                /* Smooth illumination gradient across image. */
                lum *= (0.90f + 0.15f * ((float)px / (float)w));
                if (noise_amp > 0.0f) {
                    float rn = ((float)(xorshift32(&seed) & 0xFFFFu) / 32768.0f) - 1.0f;
                    lum += rn * noise_amp;
                }
                if (lum < 0.0f) lum = 0.0f;
                if (lum > 255.0f) lum = 255.0f;
                uint8_t u8 = (uint8_t)(lum + 0.5f);
                size_t off = ((size_t)py * (size_t)w + (size_t)px) * 4u;
                rgba[off + 0u] = u8;
                rgba[off + 1u] = u8;
                rgba[off + 2u] = u8;
                rgba[off + 3u] = 255u;
            }
        }
    }
}

static void fill_background(uint8_t *rgba, uint32_t w, uint32_t h, uint32_t seed) {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            float base = 85.0f + 25.0f * ((float)y / (float)h);
            float rn = ((float)(xorshift32(&seed) & 0xFFu) / 128.0f) - 1.0f;
            uint8_t v = (uint8_t)(base + rn * 4.0f);
            size_t off = ((size_t)y * (size_t)w + (size_t)x) * 4u;
            rgba[off + 0u] = v;
            rgba[off + 1u] = (uint8_t)(v + 6u);
            rgba[off + 2u] = (uint8_t)(v + 12u);
            rgba[off + 3u] = 255u;
        }
    }
}

int main(void) {
    /* 1. Struct layout checks */
    ASSERT_TRUE(sizeof(BloomSpatialQrPayload) == 16u);
    ASSERT_TRUE(sizeof(BloomSpatialQrDetection) == 96u);

    /* 2. Encode + clean render + decode roundtrip */
    BloomSpatialQrPayload pl = {
        .magic_ver = BLOOM_SQR_MAGIC_VER,
        .env_policy = bloom_sqr_pack_env_policy(2u, 3u),
        .tag_id = 42u,
        .phys_size_mm = 120u,
        .affordance_flags = 0x00A5u,
        .bbox_half_mm = {60u, 60u, 45u},
        .crc16 = 0u
    };
    uint8_t matrix[256];
    ASSERT_TRUE(bloom_sqr_encode(&pl, matrix));

    const uint32_t mod_px = 12u;
    const uint32_t ren_dim = BLOOM_SQR_RENDER_DIM * mod_px; /* 216x216 */
    uint8_t *ren_buf = (uint8_t *)calloc((size_t)ren_dim * (size_t)ren_dim * 4u, 1u);
    ASSERT_TRUE(ren_buf != NULL);
    bloom_sqr_render_rgba8(matrix, mod_px, ren_buf, ren_dim);

    BloomSpatialQrDetectOpts ren_opts = {600.0f, 600.0f, (float)ren_dim * 0.5f, (float)ren_dim * 0.5f, 4u};
    BloomSpatialQrDetection dets[4];
    uint32_t det_cnt = 0u;
    ASSERT_TRUE(bloom_sqr_detect_and_decode(ren_buf, ren_dim, ren_dim, &ren_opts, dets, 4u, &det_cnt));
    ASSERT_TRUE(det_cnt == 1u);
    ASSERT_TRUE(dets[0].found);
    ASSERT_TRUE(dets[0].payload.tag_id == 42u);
    ASSERT_TRUE(dets[0].payload.phys_size_mm == 120u);
    ASSERT_TRUE(dets[0].payload.affordance_flags == 0x00A5u);
    ASSERT_TRUE(bloom_sqr_env_kind(&dets[0].payload) == 2u);
    ASSERT_TRUE(bloom_sqr_policy_action(&dets[0].payload) == 3u);
    ASSERT_TRUE(dets[0].ecc_errors_corrected == 0u);
    printf("[PASS] Clean encode/render/decode (tag_id=%u, ecc=%u, reproj=%.3f px)\n",
           dets[0].payload.tag_id, dets[0].ecc_errors_corrected, dets[0].reproj_err_px);
    free(ren_buf);

    /* 3. Tilted 3D perspective camera warp + noise + 2-byte corruption -> decode + 6-DoF check */
    const uint32_t W = 640u, H = 480u;
    uint8_t *frame = (uint8_t *)malloc((size_t)W * (size_t)H * 4u);
    ASSERT_TRUE(frame != NULL);

    BloomSpatialQrDetectOpts cam = {580.0f, 580.0f, 320.0f, 240.0f, 4u};
    uint8_t corrupted_2b[256];
    memcpy(corrupted_2b, matrix, sizeof(matrix));
    flip_data_byte_in_matrix(corrupted_2b, 3u);
    flip_data_byte_in_matrix(corrupted_2b, 17u);

    const float gt_yaw = 0.28f;    /* ~16.0 deg */
    const float gt_pitch = -0.35f; /* ~-20.1 deg */
    const float gt_roll = 0.21f;   /* ~12.0 deg */
    float R_gt[9];
    euler_zyx_to_mat(gt_yaw, gt_pitch, gt_roll, R_gt);
    const float t_gt[3] = {0.06f, -0.04f, 0.42f};

    fill_background(frame, W, H, 1337u);
    render_synthetic_perspective_tag(frame, W, H, &cam, corrupted_2b, pl.phys_size_mm,
                                     R_gt, t_gt, 8.0f, 9991u);

    det_cnt = 0u;
    ASSERT_TRUE(bloom_sqr_detect_and_decode(frame, W, H, &cam, dets, 4u, &det_cnt));
    ASSERT_TRUE(det_cnt == 1u);
    ASSERT_TRUE(dets[0].payload.tag_id == 42u);
    ASSERT_TRUE(dets[0].payload.phys_size_mm == 120u);
    ASSERT_TRUE(dets[0].payload.affordance_flags == 0x00A5u);
    ASSERT_TRUE(dets[0].payload.bbox_half_mm[0] == 60u);
    ASSERT_TRUE(dets[0].payload.bbox_half_mm[1] == 60u);
    ASSERT_TRUE(dets[0].payload.bbox_half_mm[2] == 45u);
    ASSERT_TRUE(dets[0].ecc_errors_corrected == 2u);

    float dx = dets[0].pos_m[0] - t_gt[0];
    float dy = dets[0].pos_m[1] - t_gt[1];
    float dz = dets[0].pos_m[2] - t_gt[2];
    float pos_err = sqrtf(dx * dx + dy * dy + dz * dz);
    float gt_norm = sqrtf(t_gt[0] * t_gt[0] + t_gt[1] * t_gt[1] + t_gt[2] * t_gt[2]);
    float pos_err_pct = (pos_err / gt_norm) * 100.0f;
    float rot_err_deg = rot_angle_deg_from_quat(R_gt, dets[0].quat);

    printf("[PASS] 3D tilted warp + noise + 2B ECC: ecc=%u, pos_err=%.2f%%, rot_err=%.2f deg, reproj=%.3f px\n",
           dets[0].ecc_errors_corrected, pos_err_pct, rot_err_deg, dets[0].reproj_err_px);
    ASSERT_TRUE(pos_err_pct < 5.0f);
    ASSERT_TRUE(rot_err_deg < 5.0f);

    /* Draw AR overlay onto frame and verify it does not crash. */
    bloom_sqr_draw_ar_overlay_rgba8(frame, W, H, &cam, &dets[0]);

    /* 4. RS(24,16) 4-byte correction & 5-byte fail-closed rejection */
    uint8_t corrupted_4b[256];
    memcpy(corrupted_4b, matrix, sizeof(matrix));
    flip_data_byte_in_matrix(corrupted_4b, 0u);
    flip_data_byte_in_matrix(corrupted_4b, 5u);
    flip_data_byte_in_matrix(corrupted_4b, 11u);
    flip_data_byte_in_matrix(corrupted_4b, 22u);

    float R_id[9];
    euler_zyx_to_mat(0.0f, 0.0f, 0.0f, R_id);
    const float t_mid[3] = {0.0f, 0.0f, 0.38f};
    fill_background(frame, W, H, 4242u);
    render_synthetic_perspective_tag(frame, W, H, &cam, corrupted_4b, pl.phys_size_mm,
                                     R_id, t_mid, 0.0f, 1u);
    det_cnt = 0u;
    ASSERT_TRUE(bloom_sqr_detect_and_decode(frame, W, H, &cam, dets, 4u, &det_cnt));
    ASSERT_TRUE(det_cnt == 1u && dets[0].ecc_errors_corrected == 4u && dets[0].payload.tag_id == 42u);
    printf("[PASS] RS(24,16) 4-byte error recovery verified\n");

    uint8_t corrupted_5b[256];
    memcpy(corrupted_5b, corrupted_4b, sizeof(matrix));
    flip_data_byte_in_matrix(corrupted_5b, 15u);
    fill_background(frame, W, H, 5151u);
    render_synthetic_perspective_tag(frame, W, H, &cam, corrupted_5b, pl.phys_size_mm,
                                     R_id, t_mid, 0.0f, 1u);
    det_cnt = 0u;
    ASSERT_TRUE(!bloom_sqr_detect_and_decode(frame, W, H, &cam, dets, 4u, &det_cnt));
    ASSERT_TRUE(det_cnt == 0u);
    printf("[PASS] RS(24,16) 5-byte corruption fail-closed verified\n");

    /* 5. All 4 cyclic yaw rotations (0, 90, 180, 270 deg) + multi-tag detection */
    const float yaws[4] = {0.0f, 1.5707963f, 3.1415926f, -1.5707963f};
    for (uint32_t r = 0u; r < 4u; ++r) {
        float R_rot[9];
        euler_zyx_to_mat(yaws[r], 0.18f, -0.12f, R_rot);
        fill_background(frame, W, H, 700u + r);
        render_synthetic_perspective_tag(frame, W, H, &cam, matrix, pl.phys_size_mm,
                                         R_rot, t_mid, 4.0f, 300u + r);
        det_cnt = 0u;
        ASSERT_TRUE(bloom_sqr_detect_and_decode(frame, W, H, &cam, dets, 4u, &det_cnt));
        ASSERT_TRUE(det_cnt == 1u && dets[0].payload.tag_id == 42u);
        float ang_err = rot_angle_deg_from_quat(R_rot, dets[0].quat);
        ASSERT_TRUE(ang_err < 5.0f);
    }
    printf("[PASS] 4-rotation orientation normalization verified (0/90/180/270 deg)\n");

    /* Multi-tag frame (tag 42 on left, tag 108 on right) */
    BloomSpatialQrPayload pl2 = {
        .magic_ver = BLOOM_SQR_MAGIC_VER,
        .env_policy = bloom_sqr_pack_env_policy(1u, 2u),
        .tag_id = 108u,
        .phys_size_mm = 100u,
        .affordance_flags = 0x0F01u,
        .bbox_half_mm = {50u, 50u, 50u},
        .crc16 = 0u
    };
    uint8_t matrix2[256];
    ASSERT_TRUE(bloom_sqr_encode(&pl2, matrix2));
    float R_left[9], R_right[9];
    euler_zyx_to_mat(0.15f, 0.22f, 0.0f, R_left);
    euler_zyx_to_mat(-0.20f, -0.18f, 0.15f, R_right);
    const float t_left[3] = {-0.14f, 0.0f, 0.48f};
    const float t_right[3] = {0.14f, 0.02f, 0.46f};
    fill_background(frame, W, H, 8888u);
    render_synthetic_perspective_tag(frame, W, H, &cam, matrix, pl.phys_size_mm, R_left, t_left, 3.0f, 11u);
    render_synthetic_perspective_tag(frame, W, H, &cam, matrix2, pl2.phys_size_mm, R_right, t_right, 3.0f, 22u);

    det_cnt = 0u;
    ASSERT_TRUE(bloom_sqr_detect_and_decode(frame, W, H, &cam, dets, 4u, &det_cnt));
    ASSERT_TRUE(det_cnt == 2u);
    bool seen42 = (dets[0].payload.tag_id == 42u || dets[1].payload.tag_id == 42u);
    bool seen108 = (dets[0].payload.tag_id == 108u || dets[1].payload.tag_id == 108u);
    ASSERT_TRUE(seen42 && seen108);
    printf("[PASS] Multi-tag frame verified (decoded tag_id=%u and tag_id=%u)\n",
           dets[0].payload.tag_id, dets[1].payload.tag_id);

    /* 7. Temporal SE(3) smoothing + B4_BOT occlusion coasting */
    BloomSqrTracker tracker;
    bloom_sqr_tracker_init(&tracker, 0.45f, 0.40f, 5u);
    BloomSpatialQrDetection tr_out[4];
    uint32_t tc = bloom_sqr_tracker_update(&tracker, dets, det_cnt, tr_out, 4u);
    ASSERT_TRUE(tc == 2u && !tracker.rigidity_tamper);
    /* Feed 3 fully occluded (empty) frames: both tracks must persist via B4_BOT coasting. */
    for (uint32_t k = 0u; k < 3u; ++k) {
        tc = bloom_sqr_tracker_update(&tracker, NULL, 0u, tr_out, 4u);
        ASSERT_TRUE(tc == 2u);
        ASSERT_TRUE(tracker.slots[0].occluded && tracker.slots[1].occluded);
    }
    /* Re-acquire and verify focal calibration helper against known 0.48m left tag. */
    tc = bloom_sqr_tracker_update(&tracker, dets, det_cnt, tr_out, 4u);
    ASSERT_TRUE(tc == 2u && !tracker.slots[0].occluded);
    float f_cal = bloom_sqr_calibrate_focal(&dets[0], dets[0].pos_m[2]);
    ASSERT_TRUE(fabsf(f_cal - cam.fx) / cam.fx < 0.08f);
    printf("[PASS] Temporal SE(3) + B4_BOT 3-frame occlusion coasting + focal calib (f_est=%.1f vs fx=%.1f)\n",
           (double)f_cal, (double)cam.fx);

    /* 8. Multi-tag Sheaf H^1 rigidity tamper detection when tag 108 moves by 20 cm */
    BloomSpatialQrDetection tampered[2] = {dets[0], dets[1]};
    tampered[1].pos_m[0] += 0.20f;
    tc = bloom_sqr_tracker_update(&tracker, tampered, 2u, tr_out, 4u);
    ASSERT_TRUE(tc == 2u && tracker.rigidity_tamper);
    ASSERT_TRUE(tracker.tamper_delta_m > 0.10f);
    printf("[PASS] Multi-tag rigidity tamper detected (tags %u-%u delta=%.3f m)\n",
           tracker.tamper_tag_a, tracker.tamper_tag_b, (double)tracker.tamper_delta_m);

    free(frame);
    return 0;
}
