#include "bloom_extreme_vision.h"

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

static void set_rgba(uint8_t *rgba, uint32_t w, uint32_t x, uint32_t y,
                     uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    size_t p = ((size_t)y * (size_t)w + (size_t)x) * 4u;
    rgba[p + 0u] = r;
    rgba[p + 1u] = g;
    rgba[p + 2u] = b;
    rgba[p + 3u] = a;
}

static int test_validation_guards(void) {
    float depth[64];
    uint8_t rgba[64 * 4];
    memset(depth, 0, sizeof(depth));
    memset(rgba, 128, sizeof(rgba));

    BloomExtHdaReport hda_rep;
    BloomExtSeaReport sea_rep;

    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(NULL, rgba, 8u, 8u, 0.2f, NULL, &hda_rep));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, NULL, 8u, 8u, 0.2f, NULL, &hda_rep));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, rgba, 8u, 8u, 0.2f, NULL, NULL));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, rgba, 0u, 8u, 0.2f, NULL, &hda_rep));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, rgba, 8u, 0u, 0.2f, NULL, &hda_rep));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, rgba, 8193u, 8u, 0.2f, NULL, &hda_rep));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, rgba, 8u, 8193u, 0.2f, NULL, &hda_rep));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, rgba, 8u, 8u, 0.0f, NULL, &hda_rep));
    ASSERT_TRUE(!bloom_ext_eval_landing_hazards(depth, rgba, 8u, 8u, -0.5f, NULL, &hda_rep));

    ASSERT_TRUE(!bloom_ext_deepsea_enhance_rgba8(NULL, 8u, 8u, NULL, &sea_rep));
    ASSERT_TRUE(!bloom_ext_deepsea_enhance_rgba8(rgba, 8u, 8u, NULL, NULL));
    ASSERT_TRUE(!bloom_ext_deepsea_enhance_rgba8(rgba, 0u, 8u, NULL, &sea_rep));
    ASSERT_TRUE(!bloom_ext_deepsea_enhance_rgba8(rgba, 8u, 0u, NULL, &sea_rep));
    ASSERT_TRUE(!bloom_ext_deepsea_enhance_rgba8(rgba, 8193u, 8u, NULL, &sea_rep));
    ASSERT_TRUE(!bloom_ext_deepsea_enhance_rgba8(rgba, 8u, 8193u, NULL, &sea_rep));
    return 0;
}

static int test_alien_hda_landing_zone_selection(void) {
    const uint32_t W = 256u;
    const uint32_t H = 256u;
    const float m_per_px = 0.25f;
    float *depth = (float *)malloc((size_t)W * (size_t)H * sizeof(float));
    uint8_t *rgba = (uint8_t *)malloc((size_t)W * (size_t)H * 4u);
    ASSERT_TRUE(depth != NULL && rgba != NULL);

    /*
     * 4-quadrant alien landing survey:
     *   TL (x<128, y<128): Steep ridge (~28 deg slope), sunlit -> unsafe slope
     *   TR (x>=128, y<128): Rocky crater field (+-0.65m roughness), sunlit -> unsafe roughness
     *   BL (x<128, y>=128): Flat shadowed canyon (luma ~0.08) -> unsafe solar score
     *   BR (x>=128, y>=128): Flat sunlit regolith plain (~1.5 deg slope, ~0.015m rough, luma ~0.78) -> SAFE LZ
     */
    const float tan_28 = tanf(28.0f * 3.14159265f / 180.0f);
    const float tan_1p5 = tanf(1.5f * 3.14159265f / 180.0f);

    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            const size_t idx = (size_t)y * (size_t)W + (size_t)x;
            float z = 40.0f;
            uint8_t r = 190u, g = 175u, b = 150u;

            if (x < 128u && y < 128u) {
                /* Steep sunlit slope */
                z = 30.0f + ((float)x * m_per_px) * tan_28;
                r = 210u; g = 195u; b = 170u;
            } else if (x >= 128u && y < 128u) {
                /* Rocky boulder/crater field */
                float rock = 0.65f * sinf(0.45f * (float)x) * cosf(0.45f * (float)y);
                if (((x + y) % 11u) == 0u) rock += 0.50f;
                z = 40.0f + rock;
                r = 185u; g = 170u; b = 155u;
            } else if (x < 128u && y >= 128u) {
                /* Flat shadowed canyon */
                z = 42.0f;
                r = 18u; g = 20u; b = 24u;
            } else {
                /* Safe flat sunlit plain with minor 5% sensor dropouts */
                float micro = 0.015f * sinf(0.2f * (float)x + 0.1f * (float)y);
                z = 40.0f + ((float)(x - 128u) * m_per_px) * tan_1p5 + micro;
                if ((x % 13u) == 0u && (y % 5u) == 0u) {
                    z = -1.0f; /* occluded/invalid depth pixel */
                }
                r = 212u; g = 198u; b = 172u;
            }
            depth[idx] = z;
            set_rgba(rgba, W, x, y, r, g, b, 255u);
        }
    }

    BloomExtHdaConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.grid_cols = 8u;
    cfg.grid_rows = 8u;
    cfg.max_safe_slope_deg = 10.0f;
    cfg.max_safe_roughness_m = 0.20f;
    cfg.min_solar_score = 0.30f;
    cfg.min_valid_coverage = 0.70f;

    BloomExtHdaReport rep;
    ASSERT_TRUE(bloom_ext_eval_landing_hazards(depth, rgba, W, H, m_per_px, &cfg, &rep));

    printf("[test_extreme_vision] alien_hda: lz_found=%u pos=(%.3f,%.3f) slope=%.2f deg rough=%.3f m solar=%.2f pass=%u/%u hazard=%.2f\n",
           rep.lz_found, (double)rep.best_lz_x_norm, (double)rep.best_lz_y_norm,
           (double)rep.best_slope_deg, (double)rep.best_roughness_m, (double)rep.best_solar_score,
           rep.pass_tiles, rep.total_tiles, (double)rep.hazard_ratio);

    ASSERT_TRUE(rep.lz_found == 1u);
    ASSERT_TRUE(rep.total_tiles == 64u);
    ASSERT_TRUE(rep.pass_tiles == 16u);
    ASSERT_TRUE(rep.fail_tiles == 48u);
    ASSERT_TRUE(rep.best_lz_x_norm > 0.5f && rep.best_lz_y_norm > 0.5f);
    ASSERT_TRUE(rep.best_slope_deg < 3.0f);
    ASSERT_TRUE(rep.best_roughness_m < 0.05f);
    ASSERT_TRUE(rep.best_solar_score > 0.70f);
    ASSERT_TRUE(fabsf(rep.hazard_ratio - 0.75f) < 1e-4f);
    ASSERT_TRUE(rep.valid_pixel_ratio > 0.90f && rep.valid_pixel_ratio < 1.0f);

    /* Now make the entire map steep (~26 deg) -> verify lz_found == 0 */
    const float tan_26 = tanf(26.0f * 3.14159265f / 180.0f);
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            depth[(size_t)y * (size_t)W + (size_t)x] = 25.0f + ((float)x * m_per_px) * tan_26;
            set_rgba(rgba, W, x, y, 220u, 210u, 200u, 255u);
        }
    }
    ASSERT_TRUE(bloom_ext_eval_landing_hazards(depth, rgba, W, H, m_per_px, &cfg, &rep));
    printf("[test_extreme_vision] all_steep_reject: lz_found=%u mean_slope=%.2f deg hazard=%.2f\n",
           rep.lz_found, (double)rep.mean_slope_deg, (double)rep.hazard_ratio);
    ASSERT_TRUE(rep.lz_found == 0u);
    ASSERT_TRUE(rep.pass_tiles == 0u);
    ASSERT_TRUE(rep.fail_tiles == rep.total_tiles);
    ASSERT_TRUE(fabsf(rep.hazard_ratio - 1.0f) < 1e-4f);
    ASSERT_TRUE(fabsf(rep.mean_slope_deg - 26.0f) < 0.5f);

    /* All occluded/invalid depth -> lz_found == 0, valid_pixel_ratio == 0 */
    for (size_t i = 0u; i < (size_t)W * (size_t)H; ++i) depth[i] = 0.0f;
    ASSERT_TRUE(bloom_ext_eval_landing_hazards(depth, rgba, W, H, m_per_px, &cfg, &rep));
    ASSERT_TRUE(rep.lz_found == 0u);
    ASSERT_TRUE(rep.valid_pixel_ratio == 0.0f);

    free(depth);
    free(rgba);
    return 0;
}

static uint8_t clamp_u8_test(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)lroundf(v);
}

static int test_deepsea_restoration_and_blackout(void) {
    const uint32_t W = 160u;
    const uint32_t H = 120u;
    const size_t n_px = (size_t)W * (size_t)H;
    uint8_t *img = (uint8_t *)malloc(n_px * 4u);
    ASSERT_TRUE(img != NULL);

    /* 1. Turbid deep-sea scene: red attenuated (t_r=0.25), blue-green veil B=(16, 108, 148) */
    double pre_sum_r = 0.0, pre_sum_g = 0.0, pre_sum_b = 0.0;
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            /* Rich textured seabed & coral targets */
            float pat = 0.5f + 0.5f * sinf(0.18f * (float)x) * cosf(0.16f * (float)y);
            bool in_coral = (x >= 45u && x < 115u && y >= 30u && y < 90u);
            float j_r = in_coral ? (160.0f + 70.0f * pat) : (60.0f + 95.0f * pat);
            float j_g = in_coral ? (95.0f + 50.0f * pat) : (65.0f + 95.0f * pat);
            float j_b = in_coral ? (55.0f + 35.0f * pat) : (60.0f + 95.0f * pat);

            uint8_t r = clamp_u8_test(0.25f * j_r + 0.75f * 16.0f);
            uint8_t g = clamp_u8_test(0.55f * j_g + 0.45f * 108.0f);
            uint8_t b = clamp_u8_test(0.65f * j_b + 0.35f * 148.0f);
            set_rgba(img, W, x, y, r, g, b, 213u);
            pre_sum_r += (double)r;
            pre_sum_g += (double)g;
            pre_sum_b += (double)b;
        }
    }
    double pre_imbalance = (fabs(pre_sum_r - pre_sum_g) + fabs(pre_sum_r - pre_sum_b)) / (double)n_px;

    BloomExtSeaReport sea;
    ASSERT_TRUE(bloom_ext_deepsea_enhance_rgba8(img, W, H, NULL, &sea));

    double post_sum_r = 0.0, post_sum_g = 0.0, post_sum_b = 0.0;
    for (size_t i = 0u; i < n_px; ++i) {
        const uint8_t *px = img + i * 4u;
        ASSERT_TRUE(px[3] == 213u); /* alpha preserved */
        post_sum_r += (double)px[0];
        post_sum_g += (double)px[1];
        post_sum_b += (double)px[2];
    }
    double post_imbalance = (fabs(post_sum_r - post_sum_g) + fabs(post_sum_r - post_sum_b)) / (double)n_px;

    printf("[test_extreme_vision] deepsea_restore: veil=%.3f red_atten=%.3f pre_c=%.3f post_c=%.3f health=%.3f blackout=%u imb(%.1f->%.1f)\n",
           (double)sea.backscatter_veil, (double)sea.red_atten_ratio,
           (double)sea.pre_contrast, (double)sea.post_contrast,
           (double)sea.optical_health, sea.blackout_flag,
           pre_imbalance, post_imbalance);

    ASSERT_TRUE(sea.blackout_flag == 0u);
    ASSERT_TRUE(sea.backscatter_veil > 0.15f);
    ASSERT_TRUE(sea.veil_rgb[2] > sea.veil_rgb[0]);
    ASSERT_TRUE(sea.red_atten_ratio > 0.40f);
    ASSERT_TRUE(sea.post_contrast > sea.pre_contrast * 1.4f);
    ASSERT_TRUE(post_imbalance < pre_imbalance);
    ASSERT_TRUE(sea.optical_health > 0.15f && sea.optical_health <= 1.0f);

    /* 2. Extreme turbidity whiteout/gray-out blackout */
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            int ripple = (int)((x * 7u + y * 13u) % 3u) - 1;
            set_rgba(img, W, x, y,
                     (uint8_t)(42 + ripple),
                     (uint8_t)(118 + ripple),
                     (uint8_t)(132 + ripple),
                     255u);
        }
    }
    ASSERT_TRUE(bloom_ext_deepsea_enhance_rgba8(img, W, H, NULL, &sea));
    printf("[test_extreme_vision] turbidity_blackout: pre_c=%.3f post_c=%.3f health=%.3f blackout=%u\n",
           (double)sea.pre_contrast, (double)sea.post_contrast,
           (double)sea.optical_health, sea.blackout_flag);
    ASSERT_TRUE(sea.blackout_flag == 1u);
    ASSERT_TRUE(sea.optical_health < 0.12f);

    /* 3. Severe dust-storm / pitch-dark blackout */
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            uint8_t n = (uint8_t)((x + y) & 1u);
            set_rgba(img, W, x, y, (uint8_t)(2u + n), (uint8_t)(3u + n), (uint8_t)(2u + n), 255u);
        }
    }
    ASSERT_TRUE(bloom_ext_deepsea_enhance_rgba8(img, W, H, NULL, &sea));
    printf("[test_extreme_vision] dark_blackout: mean_luma=%.3f pre_c=%.3f health=%.3f blackout=%u\n",
           (double)sea.mean_luma, (double)sea.pre_contrast,
           (double)sea.optical_health, sea.blackout_flag);
    ASSERT_TRUE(sea.blackout_flag == 1u);
    ASSERT_TRUE(sea.optical_health < 0.10f);

    free(img);
    return 0;
}

int main(void) {
    if (test_validation_guards() != 0) return 1;
    if (test_alien_hda_landing_zone_selection() != 0) return 1;
    if (test_deepsea_restoration_and_blackout() != 0) return 1;
    printf("ALL EXTREME VISION TESTS PASSED!\n");
    return 0;
}
