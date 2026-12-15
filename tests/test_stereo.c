#include "bloom_stereo.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ASSERT_TRUE(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            return 1;                                                                   \
        }                                                                               \
    } while (0)

static BloomStereoState g_stereo;
static BloomStereoGrid  g_grid;

static float ideal_grid_intensity(float u, float v) {
    float bg = 30.0f;
    float d_u = fabsf(fmodf(u + 20.0f, 40.0f) - 20.0f);
    float d_v = fabsf(fmodf(v + 20.0f, 40.0f) - 20.0f);
    float d = (d_u < d_v) ? d_u : d_v;
    float line = expf(-0.5f * d * d / (1.2f * 1.2f));
    return bg + 210.0f * line;
}

static void synth_distorted_grid(uint8_t *rgba, uint32_t w, uint32_t h,
                                 const BloomCamIntrinsics *cam) {
    for (uint32_t v = 0u; v < h; ++v) {
        for (uint32_t u = 0u; u < w; ++u) {
            float xd = ((float)u - cam->cx) / cam->fx;
            float yd = ((float)v - cam->cy) / cam->fy;
            float xu = xd;
            float yu = yd;
            for (int iter = 0; iter < 12; ++iter) {
                float r2 = xu * xu + yu * yu;
                float r4 = r2 * r2;
                float r6 = r4 * r2;
                float radial = 1.0f + cam->k1 * r2 + cam->k2 * r4 + cam->k3 * r6;
                float dx = 2.0f * cam->p1 * xu * yu + cam->p2 * (r2 + 2.0f * xu * xu);
                float dy = cam->p1 * (r2 + 2.0f * yu * yu) + 2.0f * cam->p2 * xu * yu;
                xu = (xd - dx) / radial;
                yu = (yd - dy) / radial;
            }
            float uu = xu * cam->fx + cam->cx;
            float vv = yu * cam->fy + cam->cy;
            float val = ideal_grid_intensity(uu, vv);
            if (val < 0.0f) val = 0.0f;
            if (val > 255.0f) val = 255.0f;
            uint8_t q = (uint8_t)lroundf(val);
            size_t p = ((size_t)v * (size_t)w + (size_t)u) * 4u;
            rgba[p + 0u] = q;
            rgba[p + 1u] = q;
            rgba[p + 2u] = q;
            rgba[p + 3u] = 255u;
        }
    }
}

static uint8_t sample_tex(float x, float y, uint32_t seed) {
    float v = 128.0f
        + 42.0f * sinf(0.37f * x + 0.19f * y + 0.3f * (float)seed)
        + 32.0f * cosf(0.71f * x - 0.53f * y + 1.1f * (float)seed)
        + 24.0f * sinf(1.13f * x + 0.89f * y + 2.2f * (float)seed)
        + 18.0f * cosf(0.19f * x + 1.31f * y);
    if (v < 0.0f) v = 0.0f;
    if (v > 255.0f) v = 255.0f;
    return (uint8_t)lroundf(v);
}

static void set_rgba_gray(uint8_t *rgba, uint32_t w, uint32_t x, uint32_t y, uint8_t g) {
    size_t p = ((size_t)y * (size_t)w + (size_t)x) * 4u;
    rgba[p + 0u] = g;
    rgba[p + 1u] = g;
    rgba[p + 2u] = g;
    rgba[p + 3u] = 255u;
}

static int test_validation_guards(void) {
    uint8_t buf[64 * 4];
    float depth[64];
    BloomCamIntrinsics cam = {200.0f, 200.0f, 4.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    memset(buf, 0, sizeof(buf));
    memset(depth, 0, sizeof(depth));

    ASSERT_TRUE(!bloom_cam_undistort_rgba8(NULL, buf, 8u, 8u, &cam, NULL));
    ASSERT_TRUE(!bloom_cam_undistort_rgba8(buf, buf, 8u, 8u, &cam, NULL));
    ASSERT_TRUE(!bloom_cam_undistort_rgba8(buf, buf + 4, 0u, 8u, &cam, NULL));
    ASSERT_TRUE(!bloom_cam_undistort_rgba8(buf, buf + 4, 8193u, 8u, &cam, NULL));

    bloom_stereo_init(&g_stereo, NULL);
    ASSERT_TRUE(!bloom_stereo_sgm_step(NULL, buf, buf, 8u, 8u));
    ASSERT_TRUE(!bloom_stereo_sgm_step(&g_stereo, NULL, buf, 8u, 8u));
    ASSERT_TRUE(!bloom_stereo_sgm_step(&g_stereo, buf, buf, 8u, 0u));
    ASSERT_TRUE(!bloom_stereo_sgm_step(&g_stereo, buf, buf, 8u, 8193u));

    bloom_stereo_grid_init(&g_grid, NULL);
    ASSERT_TRUE(!bloom_stereo_occupancy_grid(NULL, depth, 8u, 8u, NULL));
    ASSERT_TRUE(!bloom_stereo_occupancy_grid(&g_grid, NULL, 8u, 8u, NULL));
    ASSERT_TRUE(!bloom_stereo_occupancy_grid(&g_grid, depth, 0u, 8u, NULL));
    ASSERT_TRUE(!bloom_stereo_occupancy_grid(&g_grid, depth, 8193u, 8u, NULL));
    return 0;
}

static int test_undistort_brown_conrady(void) {
    const uint32_t W = 320u, H = 240u;
    const size_t bytes = (size_t)W * (size_t)H * 4u;
    uint8_t *src = (uint8_t *)malloc(bytes);
    uint8_t *dst = (uint8_t *)malloc(bytes);
    ASSERT_TRUE(src != NULL && dst != NULL);

    /* 1. Zero distortion -> exact identity copy */
    BloomCamIntrinsics cam_id = {240.0f, 240.0f, 160.0f, 120.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            set_rgba_gray(src, W, x, y, sample_tex((float)x, (float)y, 1u));
        }
    }
    ASSERT_TRUE(bloom_cam_undistort_rgba8(src, dst, W, H, &cam_id, NULL));
    ASSERT_TRUE(memcmp(src, dst, bytes) == 0);

    /* 2. Strong radial + tangential distortion -> recovers straight grid lines */
    BloomCamIntrinsics cam_dist = {
        220.0f, 220.0f, 160.0f, 120.0f,
        -0.28f, 0.08f, -0.01f, 0.008f, -0.006f
    };
    synth_distorted_grid(src, W, H, &cam_dist);
    ASSERT_TRUE(bloom_cam_undistort_rgba8(src, dst, W, H, &cam_dist, NULL));

    double err_dist = 0.0, err_undist = 0.0;
    uint32_t cnt = 0u;
    for (uint32_t v = 35u; v <= 205u; ++v) {
        for (uint32_t u = 45u; u <= 275u; ++u) {
            float ideal = ideal_grid_intensity((float)u, (float)v);
            size_t p = ((size_t)v * (size_t)W + (size_t)u) * 4u;
            err_dist += fabs((double)src[p] - (double)ideal);
            err_undist += fabs((double)dst[p] - (double)ideal);
            cnt++;
        }
    }
    double mae_dist = err_dist / (double)cnt;
    double mae_undist = err_undist / (double)cnt;
    printf("[test_stereo] undistort: distorted MAE=%.2f, undistorted MAE=%.2f\n",
           mae_dist, mae_undist);
    ASSERT_TRUE(mae_dist > 15.0);
    ASSERT_TRUE(mae_undist < 4.5);

    free(src);
    free(dst);
    return 0;
}

static int test_sgm_subpixel_and_occlusion(void) {
    const uint32_t W = 160u, H = 120u;
    const size_t bytes = (size_t)W * (size_t)H * 4u;
    uint8_t *left = (uint8_t *)malloc(bytes);
    uint8_t *right = (uint8_t *)malloc(bytes);
    ASSERT_TRUE(left != NULL && right != NULL);

    /* 1. Fractional disparity plane d_true = 14.35 px */
    const float d_true = 14.35f;
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            set_rgba_gray(left, W, x, y, sample_tex((float)x, (float)y, 2u));
            set_rgba_gray(right, W, x, y, sample_tex((float)x + d_true, (float)y, 2u));
        }
    }

    BloomStereoConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fx = 160.0f;
    cfg.fy = 160.0f;
    cfg.baseline_m = 0.12f;
    cfg.max_disparity = 40u;
    cfg.sgm_p1 = 8u;
    cfg.sgm_p2 = 32u;
    cfg.lr_max_diff = 1.5f;
    cfg.min_disparity = 0.5f;
    cfg.subpixel_enable = true;

    bloom_stereo_init(&g_stereo, &cfg);
    ASSERT_TRUE(bloom_stereo_sgm_step(&g_stereo, left, right, W, H));

    double sum_d = 0.0, sum_err = 0.0, sum_z = 0.0;
    uint32_t roi_total = 0u, roi_valid = 0u;
    for (uint32_t y = 10u; y < H - 10u; ++y) {
        for (uint32_t x = 22u; x < W - 10u; ++x) {
            float d = g_stereo.disp_map[y * W + x];
            roi_total++;
            if (d >= 0.0f) {
                sum_d += (double)d;
                sum_err += fabs((double)d - (double)d_true);
                sum_z += (double)g_stereo.depth_m[y * W + x];
                roi_valid++;
            }
        }
    }
    double mean_d = sum_d / (double)roi_valid;
    double mean_err = sum_err / (double)roi_valid;
    double roi_mean_z = sum_z / (double)roi_valid;
    double z_true = (160.0 * 0.12) / (double)d_true;
    printf("[test_stereo] sgm_subpixel: valid=%u/%u mean_d=%.3f (true=%.2f) mae=%.3f px roi_z=%.3f m (true=%.3f)\n",
           roi_valid, roi_total, mean_d, d_true, mean_err, roi_mean_z, z_true);
    ASSERT_TRUE(roi_valid * 100u >= roi_total * 95u);
    ASSERT_TRUE(mean_err < 0.35);
    ASSERT_TRUE(fabs(roi_mean_z - z_true) < 0.04);

    /* 2. Foreground box (d=22) in front of background (d=6) + LR occlusion zone */
    const float d_bg = 6.0f;
    const float d_fg = 22.0f;
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            bool in_fg_l = (x >= 60u && x < 110u && y >= 30u && y < 90u);
            set_rgba_gray(left, W, x, y,
                          in_fg_l ? sample_tex((float)x, (float)y, 7u)
                                  : sample_tex((float)x, (float)y, 3u));
            bool in_fg_r = (x >= 38u && x < 88u && y >= 30u && y < 90u);
            set_rgba_gray(right, W, x, y,
                          in_fg_r ? sample_tex((float)x + d_fg, (float)y, 7u)
                                  : sample_tex((float)x + d_bg, (float)y, 3u));
        }
    }
    ASSERT_TRUE(bloom_stereo_sgm_step(&g_stereo, left, right, W, H));

    double fg_sum = 0.0, bg_sum = 0.0;
    uint32_t fg_cnt = 0u, bg_cnt = 0u, occ_tot = 0u, occ_inv = 0u;
    for (uint32_t y = 38u; y < 82u; ++y) {
        for (uint32_t x = 68u; x < 102u; ++x) {
            float d = g_stereo.disp_map[y * W + x];
            if (d >= 0.0f) { fg_sum += (double)d; fg_cnt++; }
        }
        for (uint32_t x = 118u; x < 150u; ++x) {
            float d = g_stereo.disp_map[y * W + x];
            if (d >= 0.0f) { bg_sum += (double)d; bg_cnt++; }
        }
        for (uint32_t x = 46u; x < 56u; ++x) {
            occ_tot++;
            if (g_stereo.disp_map[y * W + x] < 0.0f) occ_inv++;
        }
    }
    double fg_mean = fg_sum / (double)fg_cnt;
    double bg_mean = bg_sum / (double)bg_cnt;
    printf("[test_stereo] sgm_scene: fg=%.2f (true 22.0) bg=%.2f (true 6.0) occ_rejected=%u/%u\n",
           fg_mean, bg_mean, occ_inv, occ_tot);
    ASSERT_TRUE(fg_cnt > 800u && fabs(fg_mean - 22.0) < 0.5);
    ASSERT_TRUE(bg_cnt > 800u && fabs(bg_mean - 6.0) < 0.5);
    ASSERT_TRUE(occ_inv * 100u >= occ_tot * 75u);

    free(left);
    free(right);

    /* 3. Downsampling path for 640x480 input */
    const uint32_t W_HD = 640u, H_HD = 480u;
    const size_t bytes_hd = (size_t)W_HD * (size_t)H_HD * 4u;
    uint8_t *l_hd = (uint8_t *)malloc(bytes_hd);
    uint8_t *r_hd = (uint8_t *)malloc(bytes_hd);
    ASSERT_TRUE(l_hd != NULL && r_hd != NULL);
    for (uint32_t y = 0u; y < H_HD; ++y) {
        for (uint32_t x = 0u; x < W_HD; ++x) {
            set_rgba_gray(l_hd, W_HD, x, y, sample_tex((float)x * 0.5f, (float)y * 0.5f, 4u));
            set_rgba_gray(r_hd, W_HD, x, y, sample_tex(((float)x + 24.0f) * 0.5f, (float)y * 0.5f, 4u));
        }
    }
    cfg.fx = 520.0f;
    cfg.fy = 520.0f;
    cfg.baseline_m = 0.12f;
    cfg.max_disparity = 32u;
    bloom_stereo_init(&g_stereo, &cfg);
    ASSERT_TRUE(bloom_stereo_sgm_step(&g_stereo, l_hd, r_hd, W_HD, H_HD));
    ASSERT_TRUE(g_stereo.work_w == 480u && g_stereo.work_h == 360u);
    double hd_z_true = (520.0 * 0.12) / 24.0;
    printf("[test_stereo] sgm_hd_downsample: mean_z=%.3f (true=%.3f) valid=%u\n",
           (double)g_stereo.mean_depth_m, hd_z_true, g_stereo.valid_pixels);
    ASSERT_TRUE(g_stereo.valid_pixels > 120000u);
    ASSERT_TRUE(fabs((double)g_stereo.mean_depth_m - hd_z_true) < 0.12);

    free(l_hd);
    free(r_hd);
    return 0;
}

static int check_plane_disparity(uint32_t w, uint32_t h, float d_true,
                                 uint32_t max_disp, uint32_t seed) {
    const size_t bytes = (size_t)w * (size_t)h * 4u;
    uint8_t *left = (uint8_t *)malloc(bytes);
    uint8_t *right = (uint8_t *)malloc(bytes);
    ASSERT_TRUE(left != NULL && right != NULL);

    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            set_rgba_gray(left, w, x, y, sample_tex((float)x, (float)y, seed));
            set_rgba_gray(right, w, x, y, sample_tex((float)x + d_true, (float)y, seed));
        }
    }

    BloomStereoConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fx = 360.0f;
    cfg.fy = 360.0f;
    cfg.baseline_m = 0.12f;
    cfg.max_disparity = max_disp;
    cfg.sgm_p1 = 8u;
    cfg.sgm_p2 = 32u;
    cfg.lr_max_diff = 1.5f;
    cfg.min_disparity = 0.5f;
    cfg.subpixel_enable = true;

    bloom_stereo_init(&g_stereo, &cfg);
    ASSERT_TRUE(bloom_stereo_sgm_step(&g_stereo, left, right, w, h));
    ASSERT_TRUE(g_stereo.work_w == w && g_stereo.work_h == h);
    ASSERT_TRUE(g_stereo.valid_pixels + g_stereo.invalid_pixels == w * h);

    double sum_err = 0.0;
    uint32_t roi_tot = 0u, roi_val = 0u;
    const uint32_t x_start = (uint32_t)ceilf(d_true) + 8u;
    for (uint32_t y = 8u; y + 8u < h; ++y) {
        for (uint32_t x = x_start; x + 8u < w; ++x) {
            const size_t p = (size_t)y * (size_t)w + (size_t)x;
            float d = g_stereo.disp_map[p];
            roi_tot++;
            if (d >= 0.0f) {
                ASSERT_TRUE(g_stereo.depth_m[p] > 0.0f);
                sum_err += fabs((double)d - (double)d_true);
                roi_val++;
            } else {
                ASSERT_TRUE(g_stereo.depth_m[p] == 0.0f);
            }
        }
    }
    double mae = sum_err / (double)roi_val;
    printf("[test_stereo] native %ux%u (d=%.2f, dmax=%u): valid=%u/%u mae=%.3f px\n",
           w, h, (double)d_true, max_disp, roi_val, roi_tot, mae);
    ASSERT_TRUE(roi_val * 100u >= roi_tot * 95u);
    ASSERT_TRUE(mae < 0.35);

    free(left);
    free(right);
    return 0;
}

static int test_native_middlebury_resolutions(void) {
    /* Tsukuba native (384x288), Cones native (450x375), and max native (480x384). */
    if (check_plane_disparity(384u, 288u, 15.25f, 32u, 11u) != 0) return 1;
    if (check_plane_disparity(450u, 375u, 38.40f, 64u, 13u) != 0) return 1;
    if (check_plane_disparity(BLOOM_STEREO_MAX_W, BLOOM_STEREO_MAX_H, 42.15f, 64u, 15u) != 0) {
        return 1;
    }
    return 0;
}

static int test_8path_diagonal_aggregation(void) {
    const uint32_t W = 240u, H = 180u;
    const size_t bytes = (size_t)W * (size_t)H * 4u;
    uint8_t *left = (uint8_t *)malloc(bytes);
    uint8_t *right = (uint8_t *)malloc(bytes);
    ASSERT_TRUE(left != NULL && right != NULL);

    /* 45-degree diagonal foreground band (d=18) over background (d=6). */
    const float d_bg = 6.0f;
    const float d_fg = 18.0f;
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            int32_t diag_l = (int32_t)x - (int32_t)y;
            bool in_fg_l = (y >= 24u && y < 156u && diag_l >= -10 && diag_l <= 30);
            set_rgba_gray(left, W, x, y,
                          in_fg_l ? sample_tex((float)x, (float)y, 17u)
                                  : sample_tex((float)x, (float)y, 19u));

            int32_t xr_fg = (int32_t)x + 18;
            int32_t diag_r = xr_fg - (int32_t)y;
            bool in_fg_r = (y >= 24u && y < 156u && diag_r >= -10 && diag_r <= 30);
            set_rgba_gray(right, W, x, y,
                          in_fg_r ? sample_tex((float)x + d_fg, (float)y, 17u)
                                  : sample_tex((float)x + d_bg, (float)y, 19u));
        }
    }

    BloomStereoConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fx = 220.0f;
    cfg.fy = 220.0f;
    cfg.baseline_m = 0.12f;
    cfg.max_disparity = 32u;
    cfg.sgm_p1 = 8u;
    cfg.sgm_p2 = 32u;
    cfg.lr_max_diff = 1.5f;
    cfg.min_disparity = 0.5f;
    cfg.subpixel_enable = true;

    bloom_stereo_init(&g_stereo, &cfg);
    ASSERT_TRUE(bloom_stereo_sgm_step(&g_stereo, left, right, W, H));

    double fg_err = 0.0, bg_err = 0.0;
    uint32_t fg_tot = 0u, fg_val = 0u, bg_tot = 0u, bg_val = 0u;
    for (uint32_t y = 32u; y < 148u; ++y) {
        for (uint32_t x = 26u; x < W - 8u; ++x) {
            int32_t diag = (int32_t)x - (int32_t)y;
            float d = g_stereo.disp_map[(size_t)y * (size_t)W + (size_t)x];
            if (diag >= -4 && diag <= 24) {
                fg_tot++;
                if (d >= 0.0f) {
                    fg_err += fabs((double)d - (double)d_fg);
                    fg_val++;
                }
            } else if (diag >= 38) {
                bg_tot++;
                if (d >= 0.0f) {
                    bg_err += fabs((double)d - (double)d_bg);
                    bg_val++;
                }
            }
        }
    }
    double fg_mae = fg_err / (double)fg_val;
    double bg_mae = bg_err / (double)bg_val;
    printf("[test_stereo] 8path_diag: fg_val=%u/%u mae=%.3f bg_val=%u/%u mae=%.3f\n",
           fg_val, fg_tot, fg_mae, bg_val, bg_tot, bg_mae);
    ASSERT_TRUE(fg_val * 100u >= fg_tot * 90u);
    ASSERT_TRUE(bg_val * 100u >= bg_tot * 90u);
    ASSERT_TRUE(fg_mae < 0.35);
    ASSERT_TRUE(bg_mae < 0.35);

    free(left);
    free(right);
    return 0;
}

static int test_3x3_median_speckle_filter(void) {
    const uint32_t W = 160u, H = 120u;
    const size_t bytes = (size_t)W * (size_t)H * 4u;
    uint8_t *left = (uint8_t *)malloc(bytes);
    uint8_t *right = (uint8_t *)malloc(bytes);
    ASSERT_TRUE(left != NULL && right != NULL);

    const float d_true = 12.0f;
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            set_rgba_gray(left, W, x, y, sample_tex((float)x, (float)y, 23u));
            set_rgba_gray(right, W, x, y, sample_tex((float)x + d_true, (float)y, 23u));
        }
    }

    /* Inject isolated single-pixel sensor impulse speckles in left view. */
    uint32_t speckle_cnt = 0u;
    for (uint32_t sy = 24u; sy <= 96u; sy += 16u) {
        for (uint32_t sx = 32u; sx <= 128u; sx += 16u) {
            uint8_t impulse = ((speckle_cnt & 1u) == 0u) ? 255u : 0u;
            set_rgba_gray(left, W, sx, sy, impulse);
            speckle_cnt++;
        }
    }

    BloomStereoConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fx = 180.0f;
    cfg.fy = 180.0f;
    cfg.baseline_m = 0.12f;
    cfg.max_disparity = 32u;
    cfg.sgm_p1 = 8u;
    cfg.sgm_p2 = 32u;
    cfg.lr_max_diff = 1.5f;
    cfg.min_disparity = 0.5f;
    cfg.subpixel_enable = true;

    bloom_stereo_init(&g_stereo, &cfg);
    ASSERT_TRUE(bloom_stereo_sgm_step(&g_stereo, left, right, W, H));

    uint32_t healed = 0u;
    double max_speckle_err = 0.0;
    for (uint32_t sy = 24u; sy <= 96u; sy += 16u) {
        for (uint32_t sx = 32u; sx <= 128u; sx += 16u) {
            const size_t p = (size_t)sy * (size_t)W + (size_t)sx;
            float d = g_stereo.disp_map[p];
            if (d >= 0.0f) {
                double err = fabs((double)d - (double)d_true);
                if (err > max_speckle_err) max_speckle_err = err;
                if (err < 0.6) healed++;
                ASSERT_TRUE(g_stereo.depth_m[p] > 0.0f);
            }
        }
    }
    printf("[test_stereo] median_speckle: healed=%u/%u max_err=%.3f px\n",
           healed, speckle_cnt, max_speckle_err);
    ASSERT_TRUE(healed == speckle_cnt);

    free(left);
    free(right);
    return 0;
}

static void fill_ground_depth(float *depth, uint32_t w, uint32_t h,
                              float fx, float fy, float cx, float cy, float cam_h) {
    (void)fx;
    (void)cx;
    for (uint32_t v = 0u; v < h; ++v) {
        float dy = (float)v - cy;
        float z = (dy > 2.0f) ? ((cam_h * fy) / dy) : 0.0f;
        if (z > 6.2f) z = 0.0f;
        for (uint32_t u = 0u; u < w; ++u) {
            depth[(size_t)v * (size_t)w + (size_t)u] = z;
        }
    }
}

static int test_occupancy_grid_and_nav(void) {
    const uint32_t W = 160u, H = 120u;
    float depth[160u * 120u];
    const float fx = 140.0f, fy = 140.0f, cx = 80.0f, cy = 60.0f, cam_h = 0.5f;

    BloomStereoGridConfig gcfg;
    memset(&gcfg, 0, sizeof(gcfg));
    gcfg.fx = fx;
    gcfg.fy = fy;
    gcfg.cx = cx;
    gcfg.cy = cy;
    gcfg.cam_height_m = cam_h;
    gcfg.cell_size_m = 0.1f;
    gcfg.min_range_m = 0.2f;
    gcfg.max_range_m = 6.4f;
    gcfg.obstacle_min_height_m = 0.15f;
    gcfg.obstacle_max_height_m = 2.2f;
    gcfg.robot_radius_m = 0.35f;
    gcfg.max_steer_rad = 0.785398f;
    gcfg.stop_dist_m = 0.8f;
    gcfg.min_cell_hits = 2u;

    /* 1. Clear floor -> no obstacles, steers straight */
    fill_ground_depth(depth, W, H, fx, fy, cx, cy, cam_h);
    bloom_stereo_grid_init(&g_grid, &gcfg);
    BloomStereoNavOutput nav;
    ASSERT_TRUE(bloom_stereo_occupancy_grid(&g_grid, depth, W, H, &nav));
    printf("[test_stereo] grid_clear: occ=%u free=%u steer=%.3f clear=%.2f m\n",
           nav.occupied_cells, nav.free_cells, (double)nav.steer_angle_rad,
           (double)nav.corridor_clear_m);
    ASSERT_TRUE(!nav.has_obstacle);
    ASSERT_TRUE(nav.occupied_cells == 0u);
    ASSERT_TRUE(nav.free_cells > 50u);
    ASSERT_TRUE(!nav.corridor_blocked);
    ASSERT_TRUE(fabsf(nav.steer_angle_rad) < 0.05f);

    /* 2. Tall obstacle blocking center-left (X in [-0.45, +0.20] m at Z = 1.60 m) -> steer RIGHT */
    for (uint32_t v = 0u; v < H; ++v) {
        for (uint32_t u = 0u; u < W; ++u) {
            float x_m = ((float)u - cx) * 1.60f / fx;
            float y_m = ((float)v - cy) * 1.60f / fy;
            float h_gnd = cam_h - y_m;
            if (x_m >= -0.45f && x_m <= 0.20f && h_gnd >= 0.05f && h_gnd <= 1.20f) {
                depth[(size_t)v * (size_t)W + (size_t)u] = 1.60f;
            }
        }
    }
    ASSERT_TRUE(bloom_stereo_occupancy_grid(&g_grid, depth, W, H, &nav));
    printf("[test_stereo] grid_obs_left: occ=%u nearest=%.2f m (x=%.2f,z=%.2f) steer=%.3f rad clear=%.2f m\n",
           nav.occupied_cells, (double)nav.nearest_obstacle_m,
           (double)nav.nearest_obstacle_x_m, (double)nav.nearest_obstacle_z_m,
           (double)nav.steer_angle_rad, (double)nav.corridor_clear_m);
    ASSERT_TRUE(nav.has_obstacle);
    ASSERT_TRUE(nav.occupied_cells > 0u);
    ASSERT_TRUE(fabsf(nav.nearest_obstacle_m - 1.60f) < 0.25f);
    ASSERT_TRUE(nav.steer_angle_rad > 0.15f);
    ASSERT_TRUE(nav.corridor_clear_m > 3.5f);

    /* 3. End-to-end Stereo SGM -> 2.5D Occupancy Grid with obstacle at Z=1.5m */
    const size_t bytes = (size_t)W * (size_t)H * 4u;
    uint8_t *left = (uint8_t *)malloc(bytes);
    uint8_t *right = (uint8_t *)malloc(bytes);
    ASSERT_TRUE(left != NULL && right != NULL);
    /* Baseline=0.12, fx=150 -> Z=1.5m corresponds to d = 150*0.12/1.5 = 12.0 px; bg d=4.0 px (4.5m) */
    const float d_obs = 12.0f;
    const float d_bg = 4.0f;
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            bool obs_l = (x >= 55u && x < 105u && y >= 20u && y < 100u);
            set_rgba_gray(left, W, x, y,
                          obs_l ? sample_tex((float)x, (float)y, 9u)
                                : sample_tex((float)x, (float)y, 5u));
            bool obs_r = (x >= 43u && x < 93u && y >= 20u && y < 100u);
            set_rgba_gray(right, W, x, y,
                          obs_r ? sample_tex((float)x + d_obs, (float)y, 9u)
                                : sample_tex((float)x + d_bg, (float)y, 5u));
        }
    }
    BloomStereoConfig scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.fx = 150.0f;
    scfg.fy = 150.0f;
    scfg.baseline_m = 0.12f;
    scfg.max_disparity = 32u;
    scfg.sgm_p1 = 8u;
    scfg.sgm_p2 = 32u;
    scfg.lr_max_diff = 1.5f;
    scfg.min_disparity = 0.5f;
    scfg.subpixel_enable = true;
    bloom_stereo_init(&g_stereo, &scfg);
    ASSERT_TRUE(bloom_stereo_sgm_step(&g_stereo, left, right, W, H));

    gcfg.fx = g_stereo.work_fx;
    gcfg.fy = g_stereo.work_fy;
    gcfg.cx = g_stereo.work_cx;
    gcfg.cy = g_stereo.work_cy;
    bloom_stereo_grid_init(&g_grid, &gcfg);
    ASSERT_TRUE(bloom_stereo_occupancy_grid(&g_grid, g_stereo.depth_m,
                                            g_stereo.work_w, g_stereo.work_h, &nav));
    printf("[test_stereo] e2e_sgm_grid: occ=%u nearest=%.2f m (true 1.50 m) steer=%.3f rad\n",
           nav.occupied_cells, (double)nav.nearest_obstacle_m, (double)nav.steer_angle_rad);
    ASSERT_TRUE(nav.has_obstacle);
    ASSERT_TRUE(fabsf(nav.nearest_obstacle_m - 1.50f) < 0.25f);

    free(left);
    free(right);
    return 0;
}

int main(void) {
    if (test_validation_guards() != 0) return 1;
    if (test_undistort_brown_conrady() != 0) return 1;
    if (test_sgm_subpixel_and_occlusion() != 0) return 1;
    if (test_native_middlebury_resolutions() != 0) return 1;
    if (test_8path_diagonal_aggregation() != 0) return 1;
    if (test_3x3_median_speckle_filter() != 0) return 1;
    if (test_occupancy_grid_and_nav() != 0) return 1;
    printf("ALL STEREO TESTS PASSED!\n");
    return 0;
}
