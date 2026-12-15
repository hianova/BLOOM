#include "bloom_extreme_vision.h"

#include <math.h>
#include <string.h>

static float ext_clamp_f(float v, float lo, float hi) {
    if (!(v > lo)) return lo;
    if (v > hi) return hi;
    return v;
}

static uint8_t ext_clamp_u8_f(float v) {
    if (!(v > 0.0f)) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)lroundf(v);
}

static float ext_rgba_luma_norm(const uint8_t *px) {
    return (0.299f * (float)px[0] + 0.587f * (float)px[1] + 0.114f * (float)px[2]) / 255.0f;
}

static float ext_rgba_luma_255(const uint8_t *px) {
    return 0.299f * (float)px[0] + 0.587f * (float)px[1] + 0.114f * (float)px[2];
}

static void ext_hda_sanitize_cfg(const BloomExtHdaConfig *in,
                                 uint32_t w, uint32_t h,
                                 BloomExtHdaConfig *out) {
    memset(out, 0, sizeof(*out));
    if (in) {
        *out = *in;
    }
    if (out->grid_cols == 0u) out->grid_cols = 8u;
    if (out->grid_cols > BLOOM_EXT_HDA_MAX_GRID) out->grid_cols = BLOOM_EXT_HDA_MAX_GRID;
    if (out->grid_cols > w) out->grid_cols = w;
    if (out->grid_cols == 0u) out->grid_cols = 1u;

    if (out->grid_rows == 0u) out->grid_rows = 8u;
    if (out->grid_rows > BLOOM_EXT_HDA_MAX_GRID) out->grid_rows = BLOOM_EXT_HDA_MAX_GRID;
    if (out->grid_rows > h) out->grid_rows = h;
    if (out->grid_rows == 0u) out->grid_rows = 1u;

    if (!(out->max_safe_slope_deg > 0.0f)) out->max_safe_slope_deg = 12.0f;
    if (!(out->max_safe_roughness_m > 0.0f)) out->max_safe_roughness_m = 0.25f;
    if (!(out->min_solar_score > 0.0f)) out->min_solar_score = 0.25f;
    if (out->min_solar_score > 1.0f) out->min_solar_score = 1.0f;
    if (!(out->min_valid_coverage > 0.0f)) out->min_valid_coverage = 0.60f;
    if (out->min_valid_coverage > 1.0f) out->min_valid_coverage = 1.0f;
    if (!(out->min_depth_m > 0.0f)) out->min_depth_m = 0.20f;
    if (!(out->max_depth_m > out->min_depth_m)) out->max_depth_m = 500.0f;
    if (!(out->solar_weight > 0.0f)) out->solar_weight = 0.35f;
    if (out->solar_weight > 1.0f) out->solar_weight = 1.0f;
}

static void ext_sea_sanitize_cfg(const BloomExtSeaConfig *in, BloomExtSeaConfig *out) {
    memset(out, 0, sizeof(*out));
    if (in) {
        *out = *in;
    }
    if (!(out->veil_strength > 0.0f)) out->veil_strength = 0.85f;
    if (out->veil_strength > 1.0f) out->veil_strength = 1.0f;
    if (!(out->max_gain > 0.0f)) out->max_gain = 4.5f;
    if (out->max_gain > 16.0f) out->max_gain = 16.0f;
    if (!(out->red_boost_max > 0.0f)) out->red_boost_max = 1.5f;
    if (out->red_boost_max > 8.0f) out->red_boost_max = 8.0f;
    if (!(out->blackout_contrast_thresh > 0.0f)) out->blackout_contrast_thresh = 0.06f;
    if (!(out->blackout_luma_thresh > 0.0f)) out->blackout_luma_thresh = 0.05f;
    if (!(out->blackout_health_thresh > 0.0f)) out->blackout_health_thresh = 0.12f;
}

bool bloom_ext_eval_landing_hazards(const float *depth_map,
                                    const uint8_t *rgba8,
                                    uint32_t w, uint32_t h,
                                    float baseline_focal_scale_m_per_px,
                                    const BloomExtHdaConfig *cfg_in,
                                    BloomExtHdaReport *out) {
    if (!depth_map || !rgba8 || !out ||
        w == 0u || h == 0u ||
        w > BLOOM_EXT_MAX_DIM || h > BLOOM_EXT_MAX_DIM ||
        !isfinite((double)baseline_focal_scale_m_per_px) ||
        !(baseline_focal_scale_m_per_px > 1e-6f && baseline_focal_scale_m_per_px <= 1e4f)) {
        return false;
    }

    BloomExtHdaConfig cfg;
    ext_hda_sanitize_cfg(cfg_in, w, h, &cfg);
    memset(out, 0, sizeof(*out));

    const uint32_t cols = cfg.grid_cols;
    const uint32_t rows = cfg.grid_rows;
    const double scale_d = (double)baseline_focal_scale_m_per_px;
    const float kRadToDeg = 57.29577951308232f;

    uint32_t total_valid_pixels = 0u;
    uint32_t valid_fit_tiles = 0u;
    double sum_tile_slope = 0.0;
    double sum_tile_rough = 0.0;
    double sum_tile_solar = 0.0;
    float best_score = -1.0f;

    for (uint32_t r = 0u; r < rows; ++r) {
        const uint32_t ty0 = (uint32_t)(((size_t)r * (size_t)h) / (size_t)rows);
        const uint32_t ty1 = (uint32_t)(((size_t)(r + 1u) * (size_t)h) / (size_t)rows);
        if (ty1 <= ty0 || ty1 > h) continue;

        for (uint32_t c = 0u; c < cols; ++c) {
            const uint32_t tx0 = (uint32_t)(((size_t)c * (size_t)w) / (size_t)cols);
            const uint32_t tx1 = (uint32_t)(((size_t)(c + 1u) * (size_t)w) / (size_t)cols);
            if (tx1 <= tx0 || tx1 > w) continue;

            uint32_t tile_n_total = 0u;
            uint32_t tile_n_valid = 0u;
            double sum_x = 0.0;
            double sum_y = 0.0;
            double sum_z = 0.0;
            double sum_luma = 0.0;

            /* Pass 1: solar illumination & valid depth centroid */
            for (uint32_t y = ty0; y < ty1; ++y) {
                if (y >= h) break;
                for (uint32_t x = tx0; x < tx1; ++x) {
                    if (x >= w) break;
                    const size_t idx = (size_t)y * (size_t)w + (size_t)x;
                    const uint8_t *px = rgba8 + idx * 4u;
                    sum_luma += (double)ext_rgba_luma_norm(px);
                    tile_n_total++;

                    const float d = depth_map[idx];
                    if (isfinite((double)d) && d >= cfg.min_depth_m && d <= cfg.max_depth_m) {
                        sum_x += (double)x;
                        sum_y += (double)y;
                        sum_z += (double)d;
                        tile_n_valid++;
                    }
                }
            }

            if (tile_n_total == 0u) continue;
            total_valid_pixels += tile_n_valid;
            out->total_tiles++;

            const float solar_score = (float)(sum_luma / (double)tile_n_total);
            const float coverage = (float)tile_n_valid / (float)tile_n_total;
            sum_tile_solar += (double)solar_score;

            if (tile_n_valid < 4u) {
                out->fail_tiles++;
                continue;
            }

            const double mean_x = sum_x / (double)tile_n_valid;
            const double mean_y = sum_y / (double)tile_n_valid;
            const double mean_z = sum_z / (double)tile_n_valid;

            /* Pass 2: centered least-squares plane fit z - z0 = a*X + b*Y */
            double sxx = 0.0;
            double syy = 0.0;
            double sxy = 0.0;
            double sxz = 0.0;
            double syz = 0.0;

            for (uint32_t y = ty0; y < ty1; ++y) {
                if (y >= h) break;
                for (uint32_t x = tx0; x < tx1; ++x) {
                    if (x >= w) break;
                    const size_t idx = (size_t)y * (size_t)w + (size_t)x;
                    const float d = depth_map[idx];
                    if (isfinite((double)d) && d >= cfg.min_depth_m && d <= cfg.max_depth_m) {
                        const double dx_m = ((double)x - mean_x) * scale_d;
                        const double dy_m = ((double)y - mean_y) * scale_d;
                        const double dz_m = (double)d - mean_z;
                        sxx += dx_m * dx_m;
                        syy += dy_m * dy_m;
                        sxy += dx_m * dy_m;
                        sxz += dx_m * dz_m;
                        syz += dy_m * dz_m;
                    }
                }
            }

            const double det = sxx * syy - sxy * sxy;
            double plane_a = 0.0;
            double plane_b = 0.0;
            if (det > 1e-12) {
                plane_a = (syy * sxz - sxy * syz) / det;
                plane_b = (sxx * syz - sxy * sxz) / det;
            }

            /* Pass 3: RMS height residual (roughness in meters) */
            double sum_res2 = 0.0;
            for (uint32_t y = ty0; y < ty1; ++y) {
                if (y >= h) break;
                for (uint32_t x = tx0; x < tx1; ++x) {
                    if (x >= w) break;
                    const size_t idx = (size_t)y * (size_t)w + (size_t)x;
                    const float d = depth_map[idx];
                    if (isfinite((double)d) && d >= cfg.min_depth_m && d <= cfg.max_depth_m) {
                        const double dx_m = ((double)x - mean_x) * scale_d;
                        const double dy_m = ((double)y - mean_y) * scale_d;
                        const double dz_m = (double)d - mean_z;
                        const double res = dz_m - (plane_a * dx_m + plane_b * dy_m);
                        sum_res2 += res * res;
                    }
                }
            }

            const float grad_mag = (float)sqrt(plane_a * plane_a + plane_b * plane_b);
            const float slope_deg = atan2f(grad_mag, 1.0f) * kRadToDeg;
            const float roughness_m = (float)sqrt(sum_res2 / (double)tile_n_valid);

            valid_fit_tiles++;
            sum_tile_slope += (double)slope_deg;
            sum_tile_rough += (double)roughness_m;

            const bool tile_safe = (coverage >= cfg.min_valid_coverage) &&
                                   (slope_deg <= cfg.max_safe_slope_deg) &&
                                   (roughness_m <= cfg.max_safe_roughness_m) &&
                                   (solar_score >= cfg.min_solar_score);

            if (tile_safe) {
                out->pass_tiles++;
                const float flat_term = 1.0f - ext_clamp_f(slope_deg / cfg.max_safe_slope_deg, 0.0f, 1.0f);
                const float rough_term = 1.0f - ext_clamp_f(roughness_m / cfg.max_safe_roughness_m, 0.0f, 1.0f);
                const float terrain_term = 0.55f * flat_term + 0.45f * rough_term;
                const float score = ((1.0f - cfg.solar_weight) * terrain_term +
                                     cfg.solar_weight * solar_score) *
                                    (0.5f + 0.5f * coverage);
                if (out->lz_found == 0u || score > best_score) {
                    best_score = score;
                    out->lz_found = 1u;
                    out->best_lz_x_norm = ((float)tx0 + (float)tx1) * 0.5f / (float)w;
                    out->best_lz_y_norm = ((float)ty0 + (float)ty1) * 0.5f / (float)h;
                    out->best_slope_deg = slope_deg;
                    out->best_roughness_m = roughness_m;
                    out->best_solar_score = solar_score;
                }
            } else {
                out->fail_tiles++;
            }
        }
    }

    const size_t total_px = (size_t)w * (size_t)h;
    out->valid_pixel_ratio = (total_px > 0u) ? ((float)total_valid_pixels / (float)total_px) : 0.0f;
    if (out->total_tiles > 0u) {
        out->hazard_ratio = (float)out->fail_tiles / (float)out->total_tiles;
        out->mean_solar_score = (float)(sum_tile_solar / (double)out->total_tiles);
    }
    if (valid_fit_tiles > 0u) {
        out->mean_slope_deg = (float)(sum_tile_slope / (double)valid_fit_tiles);
        out->mean_roughness_m = (float)(sum_tile_rough / (double)valid_fit_tiles);
    }
    return true;
}

static uint32_t ext_hist_percentile(const uint32_t hist[256], uint32_t total_px,
                                    uint32_t pct_num, uint32_t pct_den) {
    if (total_px == 0u || pct_den == 0u) return 0u;
    size_t target = ((size_t)total_px * (size_t)pct_num) / (size_t)pct_den;
    size_t acc = 0u;
    for (uint32_t i = 0u; i < 256u; ++i) {
        acc += (size_t)hist[i];
        if (acc > target) {
            return i;
        }
    }
    return 255u;
}

static float ext_measure_contrast_rgba8(const uint8_t *rgba8, uint32_t w, uint32_t h,
                                        float *out_mean_luma) {
    if (!rgba8 || w == 0u || h == 0u || w > BLOOM_EXT_MAX_DIM || h > BLOOM_EXT_MAX_DIM) {
        if (out_mean_luma) *out_mean_luma = 0.0f;
        return 0.0f;
    }

    double sum_y = 0.0;
    double sum_y2 = 0.0;
    double sum_grad = 0.0;
    size_t grad_cnt = 0u;
    size_t px_cnt = 0u;

    for (uint32_t y = 0u; y < h; ++y) {
        if (y >= h) break;
        for (uint32_t x = 0u; x < w; ++x) {
            if (x >= w) break;
            const size_t idx = (size_t)y * (size_t)w + (size_t)x;
            const float luma = ext_rgba_luma_255(rgba8 + idx * 4u);
            sum_y += (double)luma;
            sum_y2 += (double)luma * (double)luma;
            px_cnt++;

            if (x + 1u < w) {
                const float lx = ext_rgba_luma_255(rgba8 + (idx + 1u) * 4u);
                sum_grad += (double)fabsf(lx - luma);
                grad_cnt++;
            }
            if (y + 1u < h) {
                const float ly = ext_rgba_luma_255(rgba8 + (idx + (size_t)w) * 4u);
                sum_grad += (double)fabsf(ly - luma);
                grad_cnt++;
            }
        }
    }

    if (px_cnt == 0u) {
        if (out_mean_luma) *out_mean_luma = 0.0f;
        return 0.0f;
    }

    const double mean_y = sum_y / (double)px_cnt;
    double var_y = (sum_y2 / (double)px_cnt) - mean_y * mean_y;
    if (var_y < 0.0) var_y = 0.0;
    const float std_y = (float)sqrt(var_y);
    const float mean_grad = (grad_cnt > 0u) ? (float)(sum_grad / (double)grad_cnt) : 0.0f;

    if (out_mean_luma) {
        *out_mean_luma = ext_clamp_f((float)(mean_y / 255.0), 0.0f, 1.0f);
    }
    return ext_clamp_f(0.5f * (std_y / 127.5f) + 0.5f * (mean_grad / 24.0f), 0.0f, 1.0f);
}

bool bloom_ext_deepsea_enhance_rgba8(uint8_t *rgba8_inout,
                                     uint32_t w, uint32_t h,
                                     const BloomExtSeaConfig *cfg_in,
                                     BloomExtSeaReport *out) {
    if (!rgba8_inout || !out ||
        w == 0u || h == 0u ||
        w > BLOOM_EXT_MAX_DIM || h > BLOOM_EXT_MAX_DIM) {
        return false;
    }

    BloomExtSeaConfig cfg;
    ext_sea_sanitize_cfg(cfg_in, &cfg);
    memset(out, 0, sizeof(*out));

    uint32_t hist_r[256];
    uint32_t hist_g[256];
    uint32_t hist_b[256];
    memset(hist_r, 0, sizeof(hist_r));
    memset(hist_g, 0, sizeof(hist_g));
    memset(hist_b, 0, sizeof(hist_b));

    double sum_r = 0.0;
    double sum_g = 0.0;
    double sum_b = 0.0;
    uint32_t total_px = 0u;

    /* Pass 1: gather per-channel histograms and channel means */
    for (uint32_t y = 0u; y < h; ++y) {
        if (y >= h) break;
        for (uint32_t x = 0u; x < w; ++x) {
            if (x >= w) break;
            const size_t idx = (size_t)y * (size_t)w + (size_t)x;
            const uint8_t *px = rgba8_inout + idx * 4u;
            const uint8_t r = px[0];
            const uint8_t g = px[1];
            const uint8_t b = px[2];
            hist_r[r & 255u]++;
            hist_g[g & 255u]++;
            hist_b[b & 255u]++;
            sum_r += (double)r;
            sum_g += (double)g;
            sum_b += (double)b;
            total_px++;
        }
    }

    if (total_px == 0u) return false;

    const float mean_r = (float)(sum_r / (double)total_px);
    const float mean_g = (float)(sum_g / (double)total_px);
    const float mean_b = (float)(sum_b / (double)total_px);

    const uint32_t p05_r = ext_hist_percentile(hist_r, total_px, 5u, 100u);
    const uint32_t p05_g = ext_hist_percentile(hist_g, total_px, 5u, 100u);
    const uint32_t p05_b = ext_hist_percentile(hist_b, total_px, 5u, 100u);

    const uint32_t p95_r = ext_hist_percentile(hist_r, total_px, 95u, 100u);
    const uint32_t p95_g = ext_hist_percentile(hist_g, total_px, 95u, 100u);
    const uint32_t p95_b = ext_hist_percentile(hist_b, total_px, 95u, 100u);

    out->veil_rgb[0] = (float)p05_r / 255.0f;
    out->veil_rgb[1] = (float)p05_g / 255.0f;
    out->veil_rgb[2] = (float)p05_b / 255.0f;
    out->backscatter_veil = ext_clamp_f(
        0.299f * out->veil_rgb[0] + 0.587f * out->veil_rgb[1] + 0.114f * out->veil_rgb[2],
        0.0f, 1.0f);

    const float bg_mean = 0.5f * (mean_g + mean_b);
    if (bg_mean > 1.0f) {
        out->red_atten_ratio = ext_clamp_f(1.0f - (mean_r / bg_mean), 0.0f, 1.0f);
    } else {
        out->red_atten_ratio = 0.0f;
    }

    float mean_luma = 0.0f;
    out->pre_contrast = ext_measure_contrast_rgba8(rgba8_inout, w, h, &mean_luma);
    out->mean_luma = mean_luma;

    const float contrast_score = ext_clamp_f(out->pre_contrast / 0.20f, 0.0f, 1.0f);
    const float luma_score = ext_clamp_f(mean_luma / 0.12f, 0.0f, 1.0f);
    const float veil_penalty = ext_clamp_f(out->backscatter_veil, 0.0f, 1.0f);
    const float atten_penalty = 0.25f * out->red_atten_ratio;
    out->optical_health = ext_clamp_f(
        contrast_score * (0.65f + 0.35f * luma_score) *
        (1.0f - 0.55f * veil_penalty) * (1.0f - atten_penalty),
        0.0f, 1.0f);

    if (out->pre_contrast < cfg.blackout_contrast_thresh ||
        (mean_luma < cfg.blackout_luma_thresh && out->pre_contrast < cfg.blackout_contrast_thresh * 2.0f) ||
        out->optical_health < cfg.blackout_health_thresh) {
        out->blackout_flag = 1u;
    } else {
        out->blackout_flag = 0u;
    }

    /* Compute per-channel backscatter removal and white-balanced stretch gains */
    const float veil_sub[3] = {
        (float)p05_r * cfg.veil_strength,
        (float)p05_g * cfg.veil_strength,
        (float)p05_b * cfg.veil_strength
    };

    float span[3] = {
        (float)p95_r - veil_sub[0],
        (float)p95_g - veil_sub[1],
        (float)p95_b - veil_sub[2]
    };
    float deveiled_mean[3] = {
        mean_r - veil_sub[0],
        mean_g - veil_sub[1],
        mean_b - veil_sub[2]
    };
    for (uint32_t c = 0u; c < 3u; ++c) {
        if (span[c] < 8.0f) span[c] = 8.0f;
        if (deveiled_mean[c] < 1.0f) deveiled_mean[c] = 1.0f;
    }

    const float avg_deveiled = (deveiled_mean[0] + deveiled_mean[1] + deveiled_mean[2]) / 3.0f;
    float gain[3];
    for (uint32_t c = 0u; c < 3u; ++c) {
        const float stretch_g = ext_clamp_f(240.0f / span[c], 0.5f, cfg.max_gain);
        const float max_wb = (c == 0u) ? (1.0f + cfg.red_boost_max) : 1.5f;
        const float wb_g = ext_clamp_f(avg_deveiled / deveiled_mean[c], 0.70f, max_wb);
        float g_comb = ext_clamp_f(stretch_g * (0.65f + 0.35f * wb_g), 0.5f, cfg.max_gain);
        if (out->blackout_flag != 0u) {
            /* Do not amplify noise into false contrast during severe blackout */
            g_comb = 1.0f;
        }
        gain[c] = g_comb;
    }

    /* Pass 2: in-place veil removal, white-balance & stretch, safe [0, 255] clamp */
    for (uint32_t y = 0u; y < h; ++y) {
        if (y >= h) break;
        for (uint32_t x = 0u; x < w; ++x) {
            if (x >= w) break;
            const size_t idx = (size_t)y * (size_t)w + (size_t)x;
            uint8_t *px = rgba8_inout + idx * 4u;
            if (out->blackout_flag == 0u) {
                for (uint32_t c = 0u; c < 3u; ++c) {
                    const float val = ((float)px[c] - veil_sub[c]) * gain[c];
                    px[c] = ext_clamp_u8_f(val);
                }
            }
        }
    }

    /* Pass 3: post-restoration spatial contrast & edge energy */
    float post_luma = 0.0f;
    out->post_contrast = ext_measure_contrast_rgba8(rgba8_inout, w, h, &post_luma);
    return true;
}
