#include "bloom_stereo.h"

#include <math.h>
#include <string.h>

static float stereo_clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t stereo_min_u32(uint32_t a, uint32_t b) {
    return (a < b) ? a : b;
}

static uint32_t stereo_popcnt32(uint32_t x) {
    x = x - ((x >> 1u) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2u) & 0x33333333u);
    x = (x + (x >> 4u)) & 0x0F0F0F0Fu;
    return (x * 0x01010101u) >> 24u;
}

static uint8_t stereo_clamp_u8_f(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)lroundf(v);
}

bool bloom_cam_undistort_rgba8(const uint8_t *src_rgba, uint8_t *dst_rgba,
                               uint32_t width, uint32_t height,
                               const BloomCamIntrinsics *src_cam,
                               const BloomCamIntrinsics *dst_cam) {
    if (!src_rgba || !dst_rgba || !src_cam || src_rgba == dst_rgba ||
        width == 0u || height == 0u || width > 8192u || height > 8192u) {
        return false;
    }
    if (!(src_cam->fx > 1e-6f && src_cam->fy > 1e-6f)) {
        return false;
    }

    const BloomCamIntrinsics *out_cam = dst_cam ? dst_cam : src_cam;
    if (!(out_cam->fx > 1e-6f && out_cam->fy > 1e-6f)) {
        return false;
    }

    const float inv_fx = 1.0f / out_cam->fx;
    const float inv_fy = 1.0f / out_cam->fy;
    const float max_u = (float)(width - 1u);
    const float max_v = (float)(height - 1u);

    const float k1 = src_cam->k1;
    const float k2 = src_cam->k2;
    const float k3 = src_cam->k3;
    const float p1 = src_cam->p1;
    const float p2 = src_cam->p2;

    for (uint32_t v = 0u; v < height; ++v) {
        const float y = ((float)v - out_cam->cy) * inv_fy;
        const float y2 = y * y;
        uint8_t *dst_row = dst_rgba + ((size_t)v * (size_t)width * 4u);

        for (uint32_t u = 0u; u < width; ++u) {
            const float x = ((float)u - out_cam->cx) * inv_fx;
            const float x2 = x * x;
            const float r2 = x2 + y2;
            const float r4 = r2 * r2;
            const float r6 = r4 * r2;
            const float radial = 1.0f + k1 * r2 + k2 * r4 + k3 * r6;
            const float xy2 = 2.0f * x * y;

            const float xd = x * radial + p1 * xy2 + p2 * (r2 + 2.0f * x2);
            const float yd = y * radial + p1 * (r2 + 2.0f * y2) + p2 * xy2;

            const float su_raw = xd * src_cam->fx + src_cam->cx;
            const float sv_raw = yd * src_cam->fy + src_cam->cy;

            uint8_t *dp = dst_row + ((size_t)u * 4u);
            if (!(su_raw >= -1e-3f && su_raw <= max_u + 1e-3f &&
                  sv_raw >= -1e-3f && sv_raw <= max_v + 1e-3f)) {
                dp[0] = 0u;
                dp[1] = 0u;
                dp[2] = 0u;
                dp[3] = 255u;
                continue;
            }
            const float su = stereo_clamp_f(su_raw, 0.0f, max_u);
            const float sv = stereo_clamp_f(sv_raw, 0.0f, max_v);

            uint32_t x0 = (uint32_t)floorf(su);
            uint32_t y0 = (uint32_t)floorf(sv);
            if (x0 >= width) x0 = width - 1u;
            if (y0 >= height) y0 = height - 1u;
            const uint32_t x1 = (x0 + 1u < width) ? (x0 + 1u) : x0;
            const uint32_t y1 = (y0 + 1u < height) ? (y0 + 1u) : y0;

            const float fx = su - (float)x0;
            const float fy = sv - (float)y0;
            const float w00 = (1.0f - fx) * (1.0f - fy);
            const float w10 = fx * (1.0f - fy);
            const float w01 = (1.0f - fx) * fy;
            const float w11 = fx * fy;

            const uint8_t *p00 = src_rgba + (((size_t)y0 * (size_t)width + (size_t)x0) * 4u);
            const uint8_t *p10 = src_rgba + (((size_t)y0 * (size_t)width + (size_t)x1) * 4u);
            const uint8_t *p01 = src_rgba + (((size_t)y1 * (size_t)width + (size_t)x0) * 4u);
            const uint8_t *p11 = src_rgba + (((size_t)y1 * (size_t)width + (size_t)x1) * 4u);

            for (uint32_t c = 0u; c < 4u; ++c) {
                float val = w00 * (float)p00[c] + w10 * (float)p10[c] +
                            w01 * (float)p01[c] + w11 * (float)p11[c];
                dp[c] = stereo_clamp_u8_f(val);
            }
        }
    }
    return true;
}

static void stereo_default_config(BloomStereoConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->fx = 260.0f;
    cfg->fy = 260.0f;
    cfg->cx = 0.0f;
    cfg->cy = 0.0f;
    cfg->baseline_m = 0.12f;
    cfg->max_disparity = 48u;
    cfg->sgm_p1 = 8u;
    cfg->sgm_p2 = 32u;
    cfg->lr_max_diff = 1.5f;
    cfg->min_disparity = 0.5f;
    cfg->subpixel_enable = true;
}

static void stereo_sanitize_config(BloomStereoConfig *cfg) {
    if (!(cfg->fx > 1e-3f)) cfg->fx = 260.0f;
    if (!(cfg->fy > 1e-3f)) cfg->fy = cfg->fx;
    if (!(cfg->baseline_m > 1e-5f)) cfg->baseline_m = 0.12f;
    if (cfg->max_disparity < 4u) cfg->max_disparity = 4u;
    if (cfg->max_disparity > BLOOM_STEREO_MAX_DISP) cfg->max_disparity = BLOOM_STEREO_MAX_DISP;
    if (cfg->sgm_p1 == 0u) cfg->sgm_p1 = 8u;
    if (cfg->sgm_p1 > 128u) cfg->sgm_p1 = 128u;
    if (cfg->sgm_p2 < cfg->sgm_p1) cfg->sgm_p2 = cfg->sgm_p1 * 4u;
    if (cfg->sgm_p2 > 512u) cfg->sgm_p2 = 512u;
    if (!(cfg->lr_max_diff >= 0.0f && cfg->lr_max_diff <= 16.0f)) cfg->lr_max_diff = 1.5f;
    if (!(cfg->min_disparity >= 0.0f && cfg->min_disparity <= (float)cfg->max_disparity)) {
        cfg->min_disparity = 0.5f;
    }
}

void bloom_stereo_init(BloomStereoState *st, const BloomStereoConfig *cfg) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (cfg) {
        st->cfg = *cfg;
    } else {
        stereo_default_config(&st->cfg);
    }
    stereo_sanitize_config(&st->cfg);
}

static void stereo_rgba_to_gray(const uint8_t *rgba, uint8_t *gray,
                                 uint32_t src_w, uint32_t src_h,
                                 uint32_t dst_w, uint32_t dst_h) {
    if (src_w == dst_w && src_h == dst_h) {
        const size_t n = (size_t)dst_w * (size_t)dst_h;
        for (size_t i = 0u; i < n; ++i) {
            const uint8_t *px = rgba + (i * 4u);
            uint32_t yval = (77u * (uint32_t)px[0] + 150u * (uint32_t)px[1] +
                             29u * (uint32_t)px[2]) >> 8u;
            gray[i] = (uint8_t)yval;
        }
        return;
    }

    for (uint32_t y = 0u; y < dst_h; ++y) {
        uint32_t sy = (y * src_h + (src_h >> 1u)) / dst_h;
        if (sy >= src_h) sy = src_h - 1u;
        const uint8_t *row = rgba + ((size_t)sy * (size_t)src_w * 4u);
        uint8_t *dst_row = gray + ((size_t)y * (size_t)dst_w);
        for (uint32_t x = 0u; x < dst_w; ++x) {
            uint32_t sx = (x * src_w + (src_w >> 1u)) / dst_w;
            if (sx >= src_w) sx = src_w - 1u;
            const uint8_t *px = row + ((size_t)sx * 4u);
            uint32_t yval = (77u * (uint32_t)px[0] + 150u * (uint32_t)px[1] +
                             29u * (uint32_t)px[2]) >> 8u;
            dst_row[x] = (uint8_t)yval;
        }
    }
}

static void stereo_census_5x5(const uint8_t *gray, uint32_t *census,
                              uint32_t w, uint32_t h) {
    if (!gray || !census || w == 0u || h == 0u ||
        w > BLOOM_STEREO_MAX_W || h > BLOOM_STEREO_MAX_H) {
        return;
    }
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            const uint8_t center = gray[(size_t)y * (size_t)w + (size_t)x];
            uint32_t code = 0u;
            uint32_t bit = 0u;
            for (uint32_t ky = 0u; ky < 5u; ++ky) {
                uint32_t ny = (y + ky >= 2u) ? (y + ky - 2u) : 0u;
                if (ny >= h) ny = h - 1u;
                const uint8_t *nrow = gray + ((size_t)ny * (size_t)w);
                for (uint32_t kx = 0u; kx < 5u; ++kx) {
                    if (ky == 2u && kx == 2u) continue;
                    uint32_t nx = (x + kx >= 2u) ? (x + kx - 2u) : 0u;
                    if (nx >= w) nx = w - 1u;
                    if (nrow[nx] > center) {
                        code |= (1u << bit);
                    }
                    bit++;
                }
            }
            census[(size_t)y * (size_t)w + (size_t)x] = code;
        }
    }
}

static void stereo_compute_hamming_cost(BloomStereoState *st,
                                        uint32_t w, uint32_t h, uint32_t dmax) {
    if (!st || w == 0u || h == 0u || w > BLOOM_STEREO_MAX_W || h > BLOOM_STEREO_MAX_H ||
        dmax == 0u || dmax > BLOOM_STEREO_MAX_DISP) {
        return;
    }
    for (uint32_t y = 0u; y < h; ++y) {
        const size_t row_pix = (size_t)y * (size_t)w;
        for (uint32_t x = 0u; x < w; ++x) {
            const uint32_t cl = st->census_l[row_pix + (size_t)x];
            uint8_t *cdst = st->cost + ((row_pix + (size_t)x) * (size_t)dmax);
            for (uint32_t d = 0u; d < dmax; ++d) {
                if (x >= d) {
                    const uint32_t cr = st->census_r[row_pix + (size_t)(x - d)];
                    cdst[d] = (uint8_t)stereo_popcnt32(cl ^ cr);
                } else {
                    cdst[d] = 24u;
                }
            }
        }
    }
}

static uint32_t stereo_sgm_adaptive_p2(uint8_t g_cur, uint8_t g_prev,
                                       uint32_t p1, uint32_t p2) {
    uint32_t diff = (g_cur >= g_prev) ? (uint32_t)(g_cur - g_prev) : (uint32_t)(g_prev - g_cur);
    if (diff > 20u) {
        return p1 + ((p2 - p1) >> 2u);
    }
    return p2;
}

static void stereo_sgm_step_dp(const uint8_t *c_ptr, const uint16_t *dp_prev,
                               uint16_t min_prev, uint32_t p1, uint32_t p2_eff,
                               uint32_t dmax, uint16_t *dp_curr, uint16_t *agg_ptr) {
    const uint32_t base_p2 = (uint32_t)min_prev + p2_eff;
    for (uint32_t d = 0u; d < dmax; ++d) {
        uint32_t best = (uint32_t)dp_prev[d];
        if (d > 0u) {
            uint32_t c1 = (uint32_t)dp_prev[d - 1u] + p1;
            best = stereo_min_u32(best, c1);
        }
        if (d + 1u < dmax) {
            uint32_t c2 = (uint32_t)dp_prev[d + 1u] + p1;
            best = stereo_min_u32(best, c2);
        }
        best = stereo_min_u32(best, base_p2);
        uint32_t val = (uint32_t)c_ptr[d] + best - (uint32_t)min_prev;
        dp_curr[d] = (uint16_t)val;
        agg_ptr[d] = (uint16_t)((uint32_t)agg_ptr[d] + val);
    }
}

static void stereo_sgm_pass_lr(BloomStereoState *st, uint32_t w, uint32_t h,
                               uint32_t dmax, uint32_t p1, uint32_t p2) {
    if (!st || w == 0u || h == 0u || w > BLOOM_STEREO_MAX_W || h > BLOOM_STEREO_MAX_H ||
        dmax == 0u || dmax > BLOOM_STEREO_MAX_DISP) {
        return;
    }
    uint16_t dp_prev[BLOOM_STEREO_MAX_DISP];
    uint16_t dp_curr[BLOOM_STEREO_MAX_DISP];

    for (uint32_t y = 0u; y < h; ++y) {
        const size_t row_pix = (size_t)y * (size_t)w;
        uint16_t min_prev = 0xFFFFu;
        const uint8_t *c0 = st->cost + (row_pix * (size_t)dmax);
        uint16_t *a0 = st->agg + (row_pix * (size_t)dmax);
        for (uint32_t d = 0u; d < dmax; ++d) {
            uint16_t v = (uint16_t)c0[d];
            dp_prev[d] = v;
            a0[d] = (uint16_t)((uint32_t)a0[d] + (uint32_t)v);
            if (v < min_prev) min_prev = v;
        }
        for (uint32_t x = 1u; x < w; ++x) {
            const size_t p = row_pix + (size_t)x;
            uint32_t p2_eff = stereo_sgm_adaptive_p2(st->gray_l[p], st->gray_l[p - 1u], p1, p2);
            stereo_sgm_step_dp(st->cost + p * (size_t)dmax, dp_prev, min_prev,
                               p1, p2_eff, dmax, dp_curr, st->agg + p * (size_t)dmax);
            uint16_t next_min = 0xFFFFu;
            for (uint32_t d = 0u; d < dmax; ++d) {
                dp_prev[d] = dp_curr[d];
                if (dp_curr[d] < next_min) next_min = dp_curr[d];
            }
            min_prev = next_min;
        }
    }
}

static void stereo_sgm_pass_rl(BloomStereoState *st, uint32_t w, uint32_t h,
                               uint32_t dmax, uint32_t p1, uint32_t p2) {
    if (!st || w == 0u || h == 0u || w > BLOOM_STEREO_MAX_W || h > BLOOM_STEREO_MAX_H ||
        dmax == 0u || dmax > BLOOM_STEREO_MAX_DISP) {
        return;
    }
    uint16_t dp_prev[BLOOM_STEREO_MAX_DISP];
    uint16_t dp_curr[BLOOM_STEREO_MAX_DISP];

    for (uint32_t y = 0u; y < h; ++y) {
        const size_t row_pix = (size_t)y * (size_t)w;
        const uint32_t x_last = w - 1u;
        const size_t p_last = row_pix + (size_t)x_last;
        uint16_t min_prev = 0xFFFFu;
        const uint8_t *c_last = st->cost + (p_last * (size_t)dmax);
        uint16_t *a_last = st->agg + (p_last * (size_t)dmax);
        for (uint32_t d = 0u; d < dmax; ++d) {
            uint16_t v = (uint16_t)c_last[d];
            dp_prev[d] = v;
            a_last[d] = (uint16_t)((uint32_t)a_last[d] + (uint32_t)v);
            if (v < min_prev) min_prev = v;
        }
        for (uint32_t x = x_last; x > 0u; --x) {
            const size_t p = row_pix + (size_t)(x - 1u);
            uint32_t p2_eff = stereo_sgm_adaptive_p2(st->gray_l[p], st->gray_l[p + 1u], p1, p2);
            stereo_sgm_step_dp(st->cost + p * (size_t)dmax, dp_prev, min_prev,
                               p1, p2_eff, dmax, dp_curr, st->agg + p * (size_t)dmax);
            uint16_t next_min = 0xFFFFu;
            for (uint32_t d = 0u; d < dmax; ++d) {
                dp_prev[d] = dp_curr[d];
                if (dp_curr[d] < next_min) next_min = dp_curr[d];
            }
            min_prev = next_min;
        }
    }
}

static void stereo_sgm_seed_px(BloomStereoState *st, uint32_t w, uint32_t dmax,
                               uint32_t y, uint32_t x) {
    const size_t p = (size_t)y * (size_t)w + (size_t)x;
    const uint8_t *c0 = st->cost + (p * (size_t)dmax);
    uint16_t *a0 = st->agg + (p * (size_t)dmax);
    uint16_t *dp0 = st->dp_row + ((size_t)x * (size_t)dmax);
    for (uint32_t d = 0u; d < dmax; ++d) {
        uint16_t v = (uint16_t)c0[d];
        dp0[d] = v;
        a0[d] = (uint16_t)((uint32_t)a0[d] + (uint32_t)v);
    }
}

static void stereo_sgm_advance_px(BloomStereoState *st, uint32_t dmax,
                                  uint32_t p1, uint32_t p2,
                                  size_t p, size_t p_prev,
                                  uint32_t x_cur, uint32_t x_prev,
                                  uint16_t *dp_curr) {
    uint16_t *dp_prev = st->dp_row + ((size_t)x_prev * (size_t)dmax);
    uint16_t min_prev = 0xFFFFu;
    for (uint32_t d = 0u; d < dmax; ++d) {
        if (dp_prev[d] < min_prev) min_prev = dp_prev[d];
    }
    uint32_t p2_eff = stereo_sgm_adaptive_p2(st->gray_l[p], st->gray_l[p_prev], p1, p2);
    stereo_sgm_step_dp(st->cost + p * (size_t)dmax, dp_prev, min_prev,
                       p1, p2_eff, dmax, dp_curr, st->agg + p * (size_t)dmax);
    uint16_t *dp_dst = st->dp_row + ((size_t)x_cur * (size_t)dmax);
    for (uint32_t d = 0u; d < dmax; ++d) {
        dp_dst[d] = dp_curr[d];
    }
}

/* Row-sweeping 2D SGM pass using st->dp_row for vertical (dx=0) and diagonal (dx=+/-1) passes. */
static void stereo_sgm_pass_2d(BloomStereoState *st, uint32_t p1, uint32_t p2,
                               int32_t dx, int32_t dy) {
    if (!st) return;
    const uint32_t w = st->work_w;
    const uint32_t h = st->work_h;
    const uint32_t dmax = st->active_disp;
    if (w == 0u || h == 0u || w > BLOOM_STEREO_MAX_W || h > BLOOM_STEREO_MAX_H ||
        dmax == 0u || dmax > BLOOM_STEREO_MAX_DISP) {
        return;
    }
    uint16_t dp_curr[BLOOM_STEREO_MAX_DISP];
    uint32_t y_prev = (dy > 0) ? 0u : (h - 1u);

    for (uint32_t x = 0u; x < w; ++x) {
        stereo_sgm_seed_px(st, w, dmax, y_prev, x);
    }

    for (uint32_t step = 1u; step < h; ++step) {
        if (dy <= 0 && y_prev == 0u) break;
        const uint32_t y_cur = (dy > 0) ? (y_prev + 1u) : (y_prev - 1u);
        if (y_cur >= h) break;
        const size_t row_pix = (size_t)y_cur * (size_t)w;
        const size_t prev_row_pix = (size_t)y_prev * (size_t)w;
        if (dx == 0) {
            for (uint32_t x = 0u; x < w; ++x) {
                stereo_sgm_advance_px(st, dmax, p1, p2,
                                      row_pix + (size_t)x, prev_row_pix + (size_t)x,
                                      x, x, dp_curr);
            }
        } else if (dx > 0) {
            for (uint32_t xi = w; xi > 1u; --xi) {
                const uint32_t x = xi - 1u;
                stereo_sgm_advance_px(st, dmax, p1, p2,
                                      row_pix + (size_t)x, prev_row_pix + (size_t)(x - 1u),
                                      x, x - 1u, dp_curr);
            }
            stereo_sgm_seed_px(st, w, dmax, y_cur, 0u);
        } else {
            for (uint32_t x = 0u; x + 1u < w; ++x) {
                stereo_sgm_advance_px(st, dmax, p1, p2,
                                      row_pix + (size_t)x, prev_row_pix + (size_t)(x + 1u),
                                      x, x + 1u, dp_curr);
            }
            stereo_sgm_seed_px(st, w, dmax, y_cur, w - 1u);
        }
        y_prev = y_cur;
    }
}

/* 3x3 valid-neighbor median filter: fills isolated speckle holes and prunes isolated outliers. */
static void stereo_median_filter_3x3(BloomStereoState *st, uint32_t w, uint32_t h) {
    if (!st || w == 0u || h == 0u || w > BLOOM_STEREO_MAX_W || h > BLOOM_STEREO_MAX_H) {
        return;
    }
    for (uint32_t y = 0u; y < h; ++y) {
        const uint32_t y0 = (y > 0u) ? (y - 1u) : 0u;
        const uint32_t y1 = (y + 1u < h) ? (y + 1u) : (h - 1u);
        const size_t row_pix = (size_t)y * (size_t)w;
        for (uint32_t x = 0u; x < w; ++x) {
            const uint32_t x0 = (x > 0u) ? (x - 1u) : 0u;
            const uint32_t x1 = (x + 1u < w) ? (x + 1u) : (w - 1u);
            float vals[9];
            uint32_t cnt = 0u;
            for (uint32_t ny = y0; ny <= y1; ++ny) {
                const size_t nrow = (size_t)ny * (size_t)w;
                for (uint32_t nx = x0; nx <= x1; ++nx) {
                    const float v = st->disp_map[nrow + (size_t)nx];
                    if (v >= 0.0f && cnt < 9u) {
                        vals[cnt++] = v;
                    }
                }
            }
            const size_t p = row_pix + (size_t)x;
            const float center = st->disp_map[p];
            if (cnt == 0u || (center < 0.0f && cnt < 5u) || (center >= 0.0f && cnt <= 2u)) {
                st->disp_r[p] = -1.0f;
                continue;
            }
            for (uint32_t i = 1u; i < cnt; ++i) {
                const float key = vals[i];
                uint32_t j = i;
                while (j > 0u && vals[j - 1u] > key) {
                    vals[j] = vals[j - 1u];
                    --j;
                }
                vals[j] = key;
            }
            const uint32_t mid = cnt >> 1u;
            float med = vals[mid];
            if ((cnt & 1u) == 0u && mid > 0u) {
                med = 0.5f * (vals[mid - 1u] + vals[mid]);
            }
            st->disp_r[p] = med;
        }
    }
    memcpy(st->disp_map, st->disp_r, (size_t)w * (size_t)h * sizeof(float));
}

static float stereo_quadratic_subpixel(uint32_t d_best, float c_m, float c_0, float c_p) {
    const float denom = 2.0f * (c_m - 2.0f * c_0 + c_p);
    if (denom <= 1e-6f) return (float)d_best;
    const float delta = stereo_clamp_f((c_m - c_p) / denom, -0.5f, 0.5f);
    return (float)d_best + delta;
}

bool bloom_stereo_sgm_step(BloomStereoState *st,
                           const uint8_t *left_rgba, const uint8_t *right_rgba,
                           uint32_t width, uint32_t height) {
    if (!st || !left_rgba || !right_rgba ||
        width == 0u || height == 0u || width > 8192u || height > 8192u) {
        return false;
    }

    stereo_sanitize_config(&st->cfg);

    uint32_t work_w = width;
    uint32_t work_h = height;
    if (work_w > BLOOM_STEREO_MAX_W || work_h > BLOOM_STEREO_MAX_H) {
        /* Fit inside BLOOM_STEREO_MAX_W x BLOOM_STEREO_MAX_H while preserving aspect. */
        float sx = (float)BLOOM_STEREO_MAX_W / (float)width;
        float sy = (float)BLOOM_STEREO_MAX_H / (float)height;
        float s = (sx < sy) ? sx : sy;
        work_w = (uint32_t)lroundf((float)width * s);
        work_h = (uint32_t)lroundf((float)height * s);
        if (work_w < 8u) work_w = stereo_min_u32(width, BLOOM_STEREO_MAX_W);
        if (work_h < 8u) work_h = stereo_min_u32(height, BLOOM_STEREO_MAX_H);
        if (work_w > BLOOM_STEREO_MAX_W) work_w = BLOOM_STEREO_MAX_W;
        if (work_h > BLOOM_STEREO_MAX_H) work_h = BLOOM_STEREO_MAX_H;
    }
    if (work_w == 0u || work_h == 0u ||
        work_w > BLOOM_STEREO_MAX_W || work_h > BLOOM_STEREO_MAX_H) {
        return false;
    }

    const float scale_x = (float)work_w / (float)width;
    const float scale_y = (float)work_h / (float)height;
    const float inv_scale_x = (float)width / (float)work_w;

    uint32_t dmax = st->cfg.max_disparity;
    if (dmax > work_w) dmax = work_w;
    if (dmax < 2u) dmax = 2u;

    st->work_w = work_w;
    st->work_h = work_h;
    st->active_disp = dmax;
    st->work_fx = st->cfg.fx * scale_x;
    st->work_fy = st->cfg.fy * scale_y;
    st->work_cx = (st->cfg.cx > 0.0f) ? (st->cfg.cx * scale_x) : (0.5f * (float)work_w);
    st->work_cy = (st->cfg.cy > 0.0f) ? (st->cfg.cy * scale_y) : (0.5f * (float)work_h);

    /* 1. Grayscale conversion (+ optional downsample). */
    stereo_rgba_to_gray(left_rgba, st->gray_l, width, height, work_w, work_h);
    stereo_rgba_to_gray(right_rgba, st->gray_r, width, height, work_w, work_h);

    /* 2. 5x5 Census Transform on both views. */
    stereo_census_5x5(st->gray_l, st->census_l, work_w, work_h);
    stereo_census_5x5(st->gray_r, st->census_r, work_w, work_h);

    /* 3. Hamming matching cost volume. */
    stereo_compute_hamming_cost(st, work_w, work_h, dmax);

    /* 4. 8-path Semi-Global Matching (4 cardinal + 4 diagonal passes). */
    const size_t vol_elems = (size_t)work_w * (size_t)work_h * (size_t)dmax;
    memset(st->agg, 0, vol_elems * sizeof(uint16_t));
    stereo_sgm_pass_lr(st, work_w, work_h, dmax, st->cfg.sgm_p1, st->cfg.sgm_p2);
    stereo_sgm_pass_rl(st, work_w, work_h, dmax, st->cfg.sgm_p1, st->cfg.sgm_p2);
    stereo_sgm_pass_2d(st, st->cfg.sgm_p1, st->cfg.sgm_p2,  0,  1);
    stereo_sgm_pass_2d(st, st->cfg.sgm_p1, st->cfg.sgm_p2,  0, -1);
    stereo_sgm_pass_2d(st, st->cfg.sgm_p1, st->cfg.sgm_p2,  1,  1);
    stereo_sgm_pass_2d(st, st->cfg.sgm_p1, st->cfg.sgm_p2, -1,  1);
    stereo_sgm_pass_2d(st, st->cfg.sgm_p1, st->cfg.sgm_p2,  1, -1);
    stereo_sgm_pass_2d(st, st->cfg.sgm_p1, st->cfg.sgm_p2, -1, -1);

    /* 5. Left & Right Winner-Take-All + quadratic sub-pixel refinement. */
    for (uint32_t y = 0u; y < work_h; ++y) {
        const size_t row_pix = (size_t)y * (size_t)work_w;
        for (uint32_t x = 0u; x < work_w; ++x) {
            const size_t p = row_pix + (size_t)x;
            const uint16_t *ap = st->agg + (p * (size_t)dmax);
            uint32_t best_d = 0u;
            uint16_t best_c = ap[0];
            for (uint32_t d = 1u; d < dmax; ++d) {
                if (ap[d] < best_c) {
                    best_c = ap[d];
                    best_d = d;
                }
            }
            float d_sub = (float)best_d;
            if (st->cfg.subpixel_enable && best_d > 0u && best_d + 1u < dmax) {
                d_sub = stereo_quadratic_subpixel(best_d,
                                                  (float)ap[best_d - 1u],
                                                  (float)ap[best_d],
                                                  (float)ap[best_d + 1u]);
            }
            st->disp_map[p] = d_sub;
        }

        for (uint32_t xr = 0u; xr < work_w; ++xr) {
            uint32_t best_d = 0u;
            uint16_t best_c = 0xFFFFu;
            const uint32_t max_d_here = stereo_min_u32(dmax, work_w - xr);
            for (uint32_t d = 0u; d < max_d_here; ++d) {
                const size_t pl = row_pix + (size_t)(xr + d);
                const uint16_t c = st->agg[pl * (size_t)dmax + (size_t)d];
                if (c < best_c) {
                    best_c = c;
                    best_d = d;
                }
            }
            float dr_sub = (float)best_d;
            if (st->cfg.subpixel_enable && best_d > 0u && best_d + 1u < max_d_here) {
                const float cm = (float)st->agg[(row_pix + (size_t)(xr + best_d - 1u)) * (size_t)dmax + (size_t)(best_d - 1u)];
                const float c0 = (float)best_c;
                const float cp = (float)st->agg[(row_pix + (size_t)(xr + best_d + 1u)) * (size_t)dmax + (size_t)(best_d + 1u)];
                dr_sub = stereo_quadratic_subpixel(best_d, cm, c0, cp);
            }
            st->disp_r[row_pix + (size_t)xr] = dr_sub;
        }
    }

    /* 6. Left-Right consistency check. */
    const float fb = st->work_fx * st->cfg.baseline_m;
    const float lr_tol = st->cfg.lr_max_diff;
    const float min_d_work = st->cfg.min_disparity * scale_x;

    for (uint32_t y = 0u; y < work_h; ++y) {
        const size_t row_pix = (size_t)y * (size_t)work_w;
        for (uint32_t x = 0u; x < work_w; ++x) {
            const size_t p = row_pix + (size_t)x;
            const float dl = st->disp_map[p];
            if (dl < min_d_work) {
                st->disp_map[p] = -1.0f;
                continue;
            }
            const float xr_f = (float)x - dl;
            if (xr_f < 0.0f || xr_f > (float)(work_w - 1u)) {
                st->disp_map[p] = -1.0f;
                continue;
            }
            uint32_t xr = (uint32_t)lroundf(xr_f);
            if (xr >= work_w) xr = work_w - 1u;
            const float dr = st->disp_r[row_pix + (size_t)xr];
            if (fabsf(dl - dr) > lr_tol) {
                st->disp_map[p] = -1.0f;
                continue;
            }
            st->disp_map[p] = dl * inv_scale_x;
        }
    }

    /* 7. 3x3 valid-neighbor median filter + metric depth projection. */
    stereo_median_filter_3x3(st, work_w, work_h);

    uint32_t valid_cnt = 0u;
    uint32_t invalid_cnt = 0u;
    float min_z = 1e9f;
    double sum_z = 0.0;
    const size_t total_pix = (size_t)work_w * (size_t)work_h;
    for (size_t p = 0u; p < total_pix; ++p) {
        const float d_in = st->disp_map[p];
        const float d_work = d_in * scale_x;
        if (d_in >= 0.0f && d_work > 0.1f) {
            const float z = fb / d_work;
            st->depth_m[p] = z;
            if (z < min_z) min_z = z;
            sum_z += (double)z;
            valid_cnt++;
        } else {
            st->depth_m[p] = 0.0f;
            invalid_cnt++;
        }
    }

    st->valid_pixels = valid_cnt;
    st->invalid_pixels = invalid_cnt;
    st->min_depth_m = (valid_cnt > 0u) ? min_z : 0.0f;
    st->mean_depth_m = (valid_cnt > 0u) ? (float)(sum_z / (double)valid_cnt) : 0.0f;
    return true;
}

static void stereo_grid_default_config(BloomStereoGridConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->fx = 0.0f;
    cfg->fy = 0.0f;
    cfg->cx = 0.0f;
    cfg->cy = 0.0f;
    cfg->cam_height_m = 0.5f;
    cfg->cam_pitch_rad = 0.0f;
    cfg->cell_size_m = 0.1f;
    cfg->min_range_m = 0.2f;
    cfg->max_range_m = 6.4f;
    cfg->obstacle_min_height_m = 0.15f;
    cfg->obstacle_max_height_m = 2.2f;
    cfg->robot_radius_m = 0.35f;
    cfg->max_steer_rad = 0.78539816f;
    cfg->stop_dist_m = 0.8f;
    cfg->min_cell_hits = 2u;
}

static void stereo_grid_sanitize_config(BloomStereoGridConfig *cfg) {
    if (!(cfg->cell_size_m > 0.01f && cfg->cell_size_m <= 2.0f)) cfg->cell_size_m = 0.1f;
    if (!(cfg->min_range_m >= 0.05f && cfg->min_range_m < 20.0f)) cfg->min_range_m = 0.2f;
    if (!(cfg->max_range_m > cfg->min_range_m && cfg->max_range_m <= 50.0f)) {
        cfg->max_range_m = 6.4f;
    }
    if (!(cfg->obstacle_max_height_m > cfg->obstacle_min_height_m)) {
        cfg->obstacle_min_height_m = 0.15f;
        cfg->obstacle_max_height_m = 2.2f;
    }
    if (!(cfg->robot_radius_m >= 0.05f && cfg->robot_radius_m <= 2.0f)) cfg->robot_radius_m = 0.35f;
    if (!(cfg->max_steer_rad >= 0.1f && cfg->max_steer_rad <= 1.57f)) {
        cfg->max_steer_rad = 0.78539816f;
    }
    if (!(cfg->stop_dist_m >= 0.1f)) cfg->stop_dist_m = 0.8f;
    if (cfg->min_cell_hits == 0u) cfg->min_cell_hits = 2u;
}

void bloom_stereo_grid_init(BloomStereoGrid *grid, const BloomStereoGridConfig *cfg) {
    if (!grid) return;
    memset(grid, 0, sizeof(*grid));
    if (cfg) {
        grid->cfg = *cfg;
    } else {
        stereo_grid_default_config(&grid->cfg);
    }
    stereo_grid_sanitize_config(&grid->cfg);
}

static void stereo_carve_free_ray(BloomStereoGrid *grid, uint32_t tx, uint32_t tz) {
    const float cx_cell = 0.5f * (float)BLOOM_STEREO_GRID_W;
    if (tz <= 1u) return;
    const float dx = ((float)tx + 0.5f) - cx_cell;
    const float dz = (float)tz + 0.5f;
    for (uint32_t gz = 0u; gz < tz; ++gz) {
        float t = ((float)gz + 0.5f) / dz;
        float gx_f = cx_cell + dx * t;
        if (gx_f >= 0.0f && gx_f < (float)BLOOM_STEREO_GRID_W) {
            uint32_t gx = (uint32_t)floorf(gx_f);
            if (gx >= BLOOM_STEREO_GRID_W) gx = BLOOM_STEREO_GRID_W - 1u;
            const size_t idx = (size_t)gz * (size_t)BLOOM_STEREO_GRID_W + (size_t)gx;
            if (grid->cells[idx] == (uint8_t)BLOOM_GRID_UNKNOWN) {
                grid->cells[idx] = (uint8_t)BLOOM_GRID_FREE;
            }
        }
    }
}

static float stereo_eval_corridor(const BloomStereoGrid *grid, float theta,
                                  float cell_sz, float half_w_m,
                                  float max_range_m, float robot_r_m) {
    const float sin_t = sinf(theta);
    const float cos_t = cosf(theta);
    const float step_s = 0.5f * cell_sz;
    const float step_lat = 0.5f * cell_sz;
    const float inv_cell = 1.0f / cell_sz;
    float clear_m = max_range_m;

    for (float s = step_s; s <= max_range_m; s += step_s) {
        bool hit = false;
        for (float lat = -robot_r_m; lat <= robot_r_m + 1e-4f; lat += step_lat) {
            const float wx = s * sin_t + lat * cos_t;
            const float wz = s * cos_t - lat * sin_t;
            if (wz < 0.0f || wz >= max_range_m) continue;
            const float gx_f = (wx + half_w_m) * inv_cell;
            const float gz_f = wz * inv_cell;
            if (gx_f >= 0.0f && gx_f < (float)BLOOM_STEREO_GRID_W &&
                gz_f >= 0.0f && gz_f < (float)BLOOM_STEREO_GRID_H) {
                uint32_t gx = (uint32_t)floorf(gx_f);
                uint32_t gz = (uint32_t)floorf(gz_f);
                if (gx >= BLOOM_STEREO_GRID_W) gx = BLOOM_STEREO_GRID_W - 1u;
                if (gz >= BLOOM_STEREO_GRID_H) gz = BLOOM_STEREO_GRID_H - 1u;
                const size_t idx = (size_t)gz * (size_t)BLOOM_STEREO_GRID_W + (size_t)gx;
                if (grid->cells[idx] == (uint8_t)BLOOM_GRID_OCCUPIED) {
                    hit = true;
                    break;
                }
            }
        }
        if (hit) {
            clear_m = (s > step_s) ? (s - step_s) : 0.0f;
            break;
        }
    }
    return clear_m;
}

bool bloom_stereo_occupancy_grid(BloomStereoGrid *grid,
                                 const float *depth_m,
                                 uint32_t width, uint32_t height,
                                 BloomStereoNavOutput *out_nav) {
    if (!grid || !depth_m ||
        width == 0u || height == 0u || width > 8192u || height > 8192u) {
        return false;
    }

    stereo_grid_sanitize_config(&grid->cfg);
    memset(grid->cells, 0, sizeof(grid->cells));
    memset(grid->obs_hits, 0, sizeof(grid->obs_hits));
    memset(grid->gnd_hits, 0, sizeof(grid->gnd_hits));
    for (uint32_t i = 0u; i < BLOOM_STEREO_GRID_PIX; ++i) {
        grid->max_height_m[i] = -100.0f;
    }

    const float fx = (grid->cfg.fx > 1e-3f) ? grid->cfg.fx : (0.85f * (float)width);
    const float fy = (grid->cfg.fy > 1e-3f) ? grid->cfg.fy : fx;
    const float cx = (grid->cfg.cx > 0.0f) ? grid->cfg.cx : (0.5f * (float)width);
    const float cy = (grid->cfg.cy > 0.0f) ? grid->cfg.cy : (0.5f * (float)height);
    const float inv_fx = 1.0f / fx;
    const float inv_fy = 1.0f / fy;

    const float cell_sz = grid->cfg.cell_size_m;
    const float inv_cell = 1.0f / cell_sz;
    const float half_w_m = 0.5f * (float)BLOOM_STEREO_GRID_W * cell_sz;
    const float max_grid_z_m = (float)BLOOM_STEREO_GRID_H * cell_sz;
    const float max_range = (grid->cfg.max_range_m < max_grid_z_m)
                                ? grid->cfg.max_range_m
                                : max_grid_z_m;
    const float cos_p = cosf(grid->cfg.cam_pitch_rad);
    const float sin_p = sinf(grid->cfg.cam_pitch_rad);

    /* 1. Back-project valid depth pixels into 2.5D height-classified grid bins. */
    for (uint32_t v = 0u; v < height; ++v) {
        const float yn_base = ((float)v - cy) * inv_fy;
        const size_t row_off = (size_t)v * (size_t)width;
        for (uint32_t u = 0u; u < width; ++u) {
            const float z = depth_m[row_off + (size_t)u];
            if (!(z >= grid->cfg.min_range_m && z <= max_range)) continue;

            const float x_cam = ((float)u - cx) * inv_fx * z;
            const float y_cam = yn_base * z;
            const float y_world = y_cam * cos_p + z * sin_p;
            const float z_world = z * cos_p - y_cam * sin_p;
            if (z_world < grid->cfg.min_range_m || z_world >= max_range) continue;

            const float height_above_gnd = grid->cfg.cam_height_m - y_world;
            const float gx_f = (x_cam + half_w_m) * inv_cell;
            const float gz_f = z_world * inv_cell;
            if (!(gx_f >= 0.0f && gx_f < (float)BLOOM_STEREO_GRID_W &&
                  gz_f >= 0.0f && gz_f < (float)BLOOM_STEREO_GRID_H)) {
                continue;
            }

            uint32_t gx = (uint32_t)floorf(gx_f);
            uint32_t gz = (uint32_t)floorf(gz_f);
            if (gx >= BLOOM_STEREO_GRID_W) gx = BLOOM_STEREO_GRID_W - 1u;
            if (gz >= BLOOM_STEREO_GRID_H) gz = BLOOM_STEREO_GRID_H - 1u;
            const size_t idx = (size_t)gz * (size_t)BLOOM_STEREO_GRID_W + (size_t)gx;

            if (height_above_gnd > grid->max_height_m[idx]) {
                grid->max_height_m[idx] = height_above_gnd;
            }
            if (height_above_gnd >= grid->cfg.obstacle_min_height_m &&
                height_above_gnd <= grid->cfg.obstacle_max_height_m) {
                if (grid->obs_hits[idx] < 65000u) grid->obs_hits[idx]++;
            } else if (height_above_gnd >= -0.30f &&
                       height_above_gnd < grid->cfg.obstacle_min_height_m) {
                if (grid->gnd_hits[idx] < 65000u) grid->gnd_hits[idx]++;
            }
        }
    }

    /* 2. Classify occupied & ground cells, then ray-carve visible free space. */
    uint32_t occ_cnt = 0u;
    bool has_obs = false;
    float nearest_d = max_range;
    float nearest_x = 0.0f;
    float nearest_z = max_range;

    for (uint32_t gz = 0u; gz < BLOOM_STEREO_GRID_H; ++gz) {
        const float cell_z = ((float)gz + 0.5f) * cell_sz;
        for (uint32_t gx = 0u; gx < BLOOM_STEREO_GRID_W; ++gx) {
            const size_t idx = (size_t)gz * (size_t)BLOOM_STEREO_GRID_W + (size_t)gx;
            if (grid->obs_hits[idx] >= grid->cfg.min_cell_hits) {
                grid->cells[idx] = (uint8_t)BLOOM_GRID_OCCUPIED;
                occ_cnt++;
                const float cell_x = ((float)gx + 0.5f) * cell_sz - half_w_m;
                const float dist = sqrtf(cell_x * cell_x + cell_z * cell_z);
                if (!has_obs || dist < nearest_d) {
                    has_obs = true;
                    nearest_d = dist;
                    nearest_x = cell_x;
                    nearest_z = cell_z;
                }
            } else if (grid->gnd_hits[idx] >= 1u) {
                grid->cells[idx] = (uint8_t)BLOOM_GRID_FREE;
            }
        }
    }

    for (uint32_t gz = 0u; gz < BLOOM_STEREO_GRID_H; ++gz) {
        for (uint32_t gx = 0u; gx < BLOOM_STEREO_GRID_W; ++gx) {
            const size_t idx = (size_t)gz * (size_t)BLOOM_STEREO_GRID_W + (size_t)gx;
            if (grid->cells[idx] != (uint8_t)BLOOM_GRID_UNKNOWN) {
                stereo_carve_free_ray(grid, gx, gz);
            }
        }
    }

    uint32_t free_cnt = 0u;
    for (uint32_t i = 0u; i < BLOOM_STEREO_GRID_PIX; ++i) {
        if (grid->cells[i] == (uint8_t)BLOOM_GRID_FREE) free_cnt++;
    }

    /* 3. Safe-corridor steering sweep across 21 candidate headings. */
    const uint32_t num_cands = 21u;
    float best_theta = 0.0f;
    float best_clear = 0.0f;
    float best_score = -1e9f;

    for (uint32_t i = 0u; i < num_cands; ++i) {
        const float frac = ((float)i / (float)(num_cands - 1u)) * 2.0f - 1.0f;
        const float theta = frac * grid->cfg.max_steer_rad;
        const float clear_m = stereo_eval_corridor(grid, theta, cell_sz, half_w_m,
                                                   max_range, grid->cfg.robot_radius_m);
        const float score = clear_m - 0.08f * max_range * fabsf(theta);
        if (score > best_score) {
            best_score = score;
            best_theta = theta;
            best_clear = clear_m;
        }
    }

    BloomStereoNavOutput nav;
    memset(&nav, 0, sizeof(nav));
    nav.has_obstacle = has_obs;
    nav.corridor_blocked = (best_clear < grid->cfg.stop_dist_m);
    nav.nearest_obstacle_m = nearest_d;
    nav.nearest_obstacle_x_m = nearest_x;
    nav.nearest_obstacle_z_m = nearest_z;
    nav.corridor_clear_m = best_clear;
    nav.steer_angle_rad = best_theta;
    nav.steer_norm = (grid->cfg.max_steer_rad > 1e-5f)
                         ? stereo_clamp_f(best_theta / grid->cfg.max_steer_rad, -1.0f, 1.0f)
                         : 0.0f;
    nav.occupied_cells = occ_cnt;
    nav.free_cells = free_cnt;

    grid->nav = nav;
    if (out_nav) *out_nav = nav;
    return true;
}
