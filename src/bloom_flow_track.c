#include "bloom_flow_track.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BLOOM_FT_PI 3.14159265358979323846f

static inline float ft_minf(float a, float b) {
    return (a < b) ? a : b;
}

static inline float ft_maxf(float a, float b) {
    return (a > b) ? a : b;
}

static inline float ft_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline uint8_t ft_rgba_luma(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t y = (77u * (uint32_t)r + 150u * (uint32_t)g + 29u * (uint32_t)b + 128u) >> 8u;
    return (uint8_t)((y > 255u) ? 255u : y);
}

static inline uint8_t ft_clamp_u8_f(float v) {
    if (!(v > 0.0f)) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)(v + 0.5f);
}

static float ft_sample_bilinear_u8(const uint8_t *img, uint32_t w, uint32_t h,
                                   float fx, float fy) {
    if (!img || w == 0u || h == 0u || w > BLOOM_FLOW_MAX_DIM || h > BLOOM_FLOW_MAX_DIM) {
        return 0.0f;
    }
    if (!isfinite((double)fx) || !isfinite((double)fy)) {
        return 0.0f;
    }
    float max_x = (float)(w - 1u);
    float max_y = (float)(h - 1u);
    float cx = ft_clampf(fx, 0.0f, max_x);
    float cy = ft_clampf(fy, 0.0f, max_y);

    uint32_t x0 = (uint32_t)cx;
    uint32_t y0 = (uint32_t)cy;
    if (x0 >= w) x0 = w - 1u;
    if (y0 >= h) y0 = h - 1u;
    uint32_t x1 = (x0 + 1u < w) ? (x0 + 1u) : x0;
    uint32_t y1 = (y0 + 1u < h) ? (y0 + 1u) : y0;

    float tx = cx - (float)x0;
    float ty = cy - (float)y0;
    float itx = 1.0f - tx;
    float ity = 1.0f - ty;

    size_t row0 = (size_t)y0 * (size_t)w;
    size_t row1 = (size_t)y1 * (size_t)w;
    float p00 = (float)img[row0 + (size_t)x0];
    float p10 = (float)img[row0 + (size_t)x1];
    float p01 = (float)img[row1 + (size_t)x0];
    float p11 = (float)img[row1 + (size_t)x1];

    return (p00 * itx + p10 * tx) * ity + (p01 * itx + p11 * tx) * ty;
}

static float ft_sample_bilinear_rgba_luma(const uint8_t *rgba, uint32_t w, uint32_t h,
                                          float fx, float fy) {
    if (!rgba || w == 0u || h == 0u || w > BLOOM_FLOW_MAX_DIM || h > BLOOM_FLOW_MAX_DIM) {
        return 0.0f;
    }
    if (!isfinite((double)fx) || !isfinite((double)fy)) {
        return 0.0f;
    }
    float max_x = (float)(w - 1u);
    float max_y = (float)(h - 1u);
    float cx = ft_clampf(fx, 0.0f, max_x);
    float cy = ft_clampf(fy, 0.0f, max_y);

    uint32_t x0 = (uint32_t)cx;
    uint32_t y0 = (uint32_t)cy;
    if (x0 >= w) x0 = w - 1u;
    if (y0 >= h) y0 = h - 1u;
    uint32_t x1 = (x0 + 1u < w) ? (x0 + 1u) : x0;
    uint32_t y1 = (y0 + 1u < h) ? (y0 + 1u) : y0;

    float tx = cx - (float)x0;
    float ty = cy - (float)y0;
    float itx = 1.0f - tx;
    float ity = 1.0f - ty;

    size_t i00 = ((size_t)y0 * (size_t)w + (size_t)x0) * 4u;
    size_t i10 = ((size_t)y0 * (size_t)w + (size_t)x1) * 4u;
    size_t i01 = ((size_t)y1 * (size_t)w + (size_t)x0) * 4u;
    size_t i11 = ((size_t)y1 * (size_t)w + (size_t)x1) * 4u;

    float p00 = (float)ft_rgba_luma(rgba[i00], rgba[i00 + 1u], rgba[i00 + 2u]);
    float p10 = (float)ft_rgba_luma(rgba[i10], rgba[i10 + 1u], rgba[i10 + 2u]);
    float p01 = (float)ft_rgba_luma(rgba[i01], rgba[i01 + 1u], rgba[i01 + 2u]);
    float p11 = (float)ft_rgba_luma(rgba[i11], rgba[i11 + 1u], rgba[i11 + 2u]);

    return (p00 * itx + p10 * tx) * ity + (p01 * itx + p11 * tx) * ty;
}

/* ============================================================================
 * 1. Shi-Tomasi / FAST Corner Selector + 3-Level Pyramidal Lucas-Kanade
 * ============================================================================ */

static void klt_default_config(BloomKltConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->corner_mode = BLOOM_KLT_CORNER_FAST_SHITOMASI;
    cfg->max_corners = 96u;
    cfg->win_half = 3u;
    cfg->max_iters = 10u;
    cfg->min_dist = 12.0f;
    cfg->min_eig_thresh = 12.0f;
    cfg->fast_thresh = 18.0f;
    cfg->err_thresh = 32.0f;
    cfg->fb_err_thresh = 1.5f;
}

static void klt_sanitize_config(BloomKltConfig *cfg) {
    if (cfg->max_corners == 0u || cfg->max_corners > BLOOM_KLT_MAX_CORNERS) {
        cfg->max_corners = BLOOM_KLT_MAX_CORNERS;
    }
    if (cfg->win_half < 1u) cfg->win_half = 1u;
    if (cfg->win_half > 6u) cfg->win_half = 6u;
    if (cfg->max_iters == 0u) cfg->max_iters = 10u;
    if (cfg->max_iters > 32u) cfg->max_iters = 32u;
    if (!(cfg->min_dist >= 2.0f)) cfg->min_dist = 12.0f;
    if (!(cfg->min_eig_thresh >= 0.1f)) cfg->min_eig_thresh = 12.0f;
    if (!(cfg->fast_thresh >= 1.0f)) cfg->fast_thresh = 18.0f;
    if (!(cfg->err_thresh >= 1.0f)) cfg->err_thresh = 32.0f;
    if (cfg->fb_err_thresh < 0.0f) cfg->fb_err_thresh = 0.0f;
}

void bloom_klt_init(BloomKltState *st, const BloomKltConfig *cfg) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (cfg) {
        st->cfg = *cfg;
        klt_sanitize_config(&st->cfg);
    } else {
        klt_default_config(&st->cfg);
    }
    st->next_corner_id = 1u;
}

void bloom_klt_reset(BloomKltState *st) {
    if (!st) return;
    BloomKltConfig saved = st->cfg;
    bloom_klt_init(st, &saved);
}

static void klt_compute_work_dims(BloomKltState *st, uint32_t width, uint32_t height) {
    uint32_t ww = width;
    uint32_t wh = height;
    if (ww > BLOOM_FLOW_WORK_MAX_W || wh > BLOOM_FLOW_WORK_MAX_H) {
        float sx = (float)BLOOM_FLOW_WORK_MAX_W / (float)width;
        float sy = (float)BLOOM_FLOW_WORK_MAX_H / (float)height;
        float s = (sx < sy) ? sx : sy;
        ww = (uint32_t)lroundf((float)width * s);
        wh = (uint32_t)lroundf((float)height * s);
        if (ww < 16u) ww = 16u;
        if (wh < 16u) wh = 16u;
        if (ww > BLOOM_FLOW_WORK_MAX_W) ww = BLOOM_FLOW_WORK_MAX_W;
        if (wh > BLOOM_FLOW_WORK_MAX_H) wh = BLOOM_FLOW_WORK_MAX_H;
    }
    st->width = width;
    st->height = height;
    st->work_w = ww;
    st->work_h = wh;
    st->l1_w = (ww >= 2u) ? (ww / 2u) : 1u;
    st->l1_h = (wh >= 2u) ? (wh / 2u) : 1u;
    st->l2_w = (st->l1_w >= 2u) ? (st->l1_w / 2u) : 1u;
    st->l2_h = (st->l1_h >= 2u) ? (st->l1_h / 2u) : 1u;
    st->scale_x = (float)width / (float)ww;
    st->scale_y = (float)height / (float)wh;
}

static void klt_ingest_gray8(BloomKltState *st, const uint8_t *gray,
                             uint32_t width, uint32_t height) {
    uint32_t ww = st->work_w;
    uint32_t wh = st->work_h;
    if (ww == width && wh == height) {
        memcpy(st->curr_l0, gray, (size_t)ww * (size_t)wh);
        return;
    }
    float sx = (float)width / (float)ww;
    float sy = (float)height / (float)wh;
    for (uint32_t y = 0u; y < wh; ++y) {
        float fy = ((float)y + 0.5f) * sy - 0.5f;
        for (uint32_t x = 0u; x < ww; ++x) {
            float fx = ((float)x + 0.5f) * sx - 0.5f;
            float v = ft_sample_bilinear_u8(gray, width, height, fx, fy);
            st->curr_l0[(size_t)y * (size_t)ww + (size_t)x] = ft_clamp_u8_f(v);
        }
    }
}

static void klt_ingest_rgba8(BloomKltState *st, const uint8_t *rgba,
                             uint32_t width, uint32_t height) {
    uint32_t ww = st->work_w;
    uint32_t wh = st->work_h;
    if (ww == width && wh == height) {
        size_t n = (size_t)ww * (size_t)wh;
        for (size_t i = 0u; i < n; ++i) {
            size_t p = i * 4u;
            st->curr_l0[i] = ft_rgba_luma(rgba[p], rgba[p + 1u], rgba[p + 2u]);
        }
        return;
    }
    float sx = (float)width / (float)ww;
    float sy = (float)height / (float)wh;
    for (uint32_t y = 0u; y < wh; ++y) {
        float fy = ((float)y + 0.5f) * sy - 0.5f;
        for (uint32_t x = 0u; x < ww; ++x) {
            float fx = ((float)x + 0.5f) * sx - 0.5f;
            float v = ft_sample_bilinear_rgba_luma(rgba, width, height, fx, fy);
            st->curr_l0[(size_t)y * (size_t)ww + (size_t)x] = ft_clamp_u8_f(v);
        }
    }
}

static void klt_downsample_2x(const uint8_t *src, uint32_t sw, uint32_t sh,
                              uint8_t *dst, uint32_t dw, uint32_t dh) {
    for (uint32_t dy = 0u; dy < dh; ++dy) {
        uint32_t sy = dy * 2u;
        uint32_t sy_m = (sy > 0u) ? (sy - 1u) : 0u;
        uint32_t sy_p = (sy + 1u < sh) ? (sy + 1u) : (sh - 1u);
        for (uint32_t dx = 0u; dx < dw; ++dx) {
            uint32_t sx = dx * 2u;
            uint32_t sx_m = (sx > 0u) ? (sx - 1u) : 0u;
            uint32_t sx_p = (sx + 1u < sw) ? (sx + 1u) : (sw - 1u);

            uint32_t sum = 0u;
            sum += 1u * (uint32_t)src[(size_t)sy_m * sw + sx_m];
            sum += 2u * (uint32_t)src[(size_t)sy_m * sw + sx];
            sum += 1u * (uint32_t)src[(size_t)sy_m * sw + sx_p];
            sum += 2u * (uint32_t)src[(size_t)sy * sw + sx_m];
            sum += 4u * (uint32_t)src[(size_t)sy * sw + sx];
            sum += 2u * (uint32_t)src[(size_t)sy * sw + sx_p];
            sum += 1u * (uint32_t)src[(size_t)sy_p * sw + sx_m];
            sum += 2u * (uint32_t)src[(size_t)sy_p * sw + sx];
            sum += 1u * (uint32_t)src[(size_t)sy_p * sw + sx_p];
            dst[(size_t)dy * dw + dx] = (uint8_t)((sum + 8u) >> 4u);
        }
    }
}

static void klt_build_curr_pyramid(BloomKltState *st) {
    klt_downsample_2x(st->curr_l0, st->work_w, st->work_h,
                      st->curr_l1, st->l1_w, st->l1_h);
    klt_downsample_2x(st->curr_l1, st->l1_w, st->l1_h,
                      st->curr_l2, st->l2_w, st->l2_h);
}

static void klt_swap_curr_to_prev(BloomKltState *st) {
    memcpy(st->prev_l0, st->curr_l0, (size_t)st->work_w * (size_t)st->work_h);
    memcpy(st->prev_l1, st->curr_l1, (size_t)st->l1_w * (size_t)st->l1_h);
    memcpy(st->prev_l2, st->curr_l2, (size_t)st->l2_w * (size_t)st->l2_h);
    st->has_prev = true;
}

static const int32_t kFastDx[16] = {
    0, 1, 2, 3, 3, 3, 2, 1, 0, -1, -2, -3, -3, -3, -2, -1
};
static const int32_t kFastDy[16] = {
    -3, -3, -2, -1, 0, 1, 2, 3, 3, 3, 2, 1, 0, -1, -2, -3
};

static float klt_fast9_score(const uint8_t *img, uint32_t w, uint32_t h,
                             uint32_t x, uint32_t y, float thresh) {
    if (!img || w > BLOOM_FLOW_WORK_MAX_W || h > BLOOM_FLOW_WORK_MAX_H ||
        x < 3u || y < 3u || x + 3u >= w || y + 3u >= h ||
        !(thresh >= 1.0f && thresh <= 255.0f)) {
        return 0.0f;
    }
    float center = (float)img[(size_t)y * (size_t)w + (size_t)x];
    float hi = center + thresh;
    float lo = center - thresh;

    /* Quick 4-compass precheck (indices 0, 4, 8, 12) */
    uint32_t c_hi = 0u;
    uint32_t c_lo = 0u;
    for (uint32_t q = 0u; q < 16u; q += 4u) {
        int32_t dx = kFastDx[q];
        int32_t dy = kFastDy[q];
        uint32_t nx = (dx >= 0) ? (x + (uint32_t)dx) : (x - (uint32_t)(-dx));
        uint32_t ny = (dy >= 0) ? (y + (uint32_t)dy) : (y - (uint32_t)(-dy));
        float v = (float)img[(size_t)ny * (size_t)w + (size_t)nx];
        if (v > hi) c_hi++;
        if (v < lo) c_lo++;
    }
    if (c_hi < 2u && c_lo < 2u) return 0.0f;

    uint8_t is_hi[16];
    uint8_t is_lo[16];
    float abs_diff[16];
    for (uint32_t k = 0u; k < 16u; ++k) {
        int32_t dx = kFastDx[k];
        int32_t dy = kFastDy[k];
        uint32_t nx = (dx >= 0) ? (x + (uint32_t)dx) : (x - (uint32_t)(-dx));
        uint32_t ny = (dy >= 0) ? (y + (uint32_t)dy) : (y - (uint32_t)(-dy));
        float v = (float)img[(size_t)ny * (size_t)w + (size_t)nx];
        is_hi[k] = (v > hi) ? 1u : 0u;
        is_lo[k] = (v < lo) ? 1u : 0u;
        abs_diff[k] = fabsf(v - center);
    }

    uint32_t run_hi = 0u;
    uint32_t run_lo = 0u;
    bool ok_hi = false;
    bool ok_lo = false;
    for (uint32_t k = 0u; k < 32u; ++k) {
        uint32_t idx = k & 15u;
        run_hi = is_hi[idx] ? (run_hi + 1u) : 0u;
        run_lo = is_lo[idx] ? (run_lo + 1u) : 0u;
        if (run_hi >= 9u) ok_hi = true;
        if (run_lo >= 9u) ok_lo = true;
    }
    if (!ok_hi && !ok_lo) return 0.0f;

    float sum = 0.0f;
    for (uint32_t k = 0u; k < 16u; ++k) {
        if (abs_diff[k] > thresh) sum += (abs_diff[k] - thresh);
    }
    return sum;
}

static float klt_shitomasi_min_eig(const uint8_t *img, uint32_t w, uint32_t x, uint32_t y) {
    float sxx = 0.0f;
    float syy = 0.0f;
    float sxy = 0.0f;
    for (int32_t dy = -1; dy <= 1; ++dy) {
        uint32_t py = (uint32_t)((int32_t)y + dy);
        size_t row = (size_t)py * (size_t)w;
        size_t row_m = (size_t)(py - 1u) * (size_t)w;
        size_t row_p = (size_t)(py + 1u) * (size_t)w;
        for (int32_t dx = -1; dx <= 1; ++dx) {
            uint32_t px = (uint32_t)((int32_t)x + dx);
            float ix = 0.5f * ((float)img[row + px + 1u] - (float)img[row + px - 1u]);
            float iy = 0.5f * ((float)img[row_p + px] - (float)img[row_m + px]);
            sxx += ix * ix;
            syy += iy * iy;
            sxy += ix * iy;
        }
    }
    /* Normalize per pixel in 3x3 window */
    sxx *= (1.0f / 9.0f);
    syy *= (1.0f / 9.0f);
    sxy *= (1.0f / 9.0f);
    float tr = sxx + syy;
    float df = sxx - syy;
    float disc = sqrtf(df * df + 4.0f * sxy * sxy);
    return 0.5f * (tr - disc);
}

static void klt_score_corners_l0(BloomKltState *st) {
    uint32_t w = st->work_w;
    uint32_t h = st->work_h;
    memset(st->score_map, 0, (size_t)w * (size_t)h * sizeof(float));
    if (w < 10u || h < 10u) return;

    float fthresh = ft_clampf(st->cfg.fast_thresh, 1.0f, 255.0f);
    uint32_t margin = 4u;
    if (st->cfg.win_half + 1u > margin) margin = st->cfg.win_half + 1u;
    if (w <= margin * 2u || h <= margin * 2u) return;

    for (uint32_t y = margin; y + margin < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        for (uint32_t x = margin; x + margin < w; ++x) {
            float sc = 0.0f;
            if (st->cfg.corner_mode == BLOOM_KLT_CORNER_FAST) {
                sc = klt_fast9_score(st->curr_l0, w, h, x, y, fthresh);
            } else if (st->cfg.corner_mode == BLOOM_KLT_CORNER_SHITOMASI) {
                sc = klt_shitomasi_min_eig(st->curr_l0, w, x, y);
                if (sc < st->cfg.min_eig_thresh) sc = 0.0f;
            } else {
                float fsc = klt_fast9_score(st->curr_l0, w, h, x, y, fthresh);
                if (fsc > 0.0f) {
                    sc = klt_shitomasi_min_eig(st->curr_l0, w, x, y);
                    if (sc < st->cfg.min_eig_thresh) sc = 0.0f;
                }
            }
            st->score_map[row + (size_t)x] = sc;
        }
    }
}

static uint32_t klt_select_corners_from_scores(BloomKltState *st, bool replenish,
                                               BloomKltCorner *out_buf, uint32_t max_out) {
    uint32_t w = st->work_w;
    uint32_t h = st->work_h;
    if (w < 10u || h < 10u) return replenish ? st->num_corners : 0u;

    uint32_t margin = 4u;
    if (st->cfg.win_half + 1u > margin) margin = st->cfg.win_half + 1u;
    if (w <= margin * 2u || h <= margin * 2u) return replenish ? st->num_corners : 0u;

    uint32_t cap = max_out;
    if (cap > BLOOM_KLT_MAX_CORNERS) cap = BLOOM_KLT_MAX_CORNERS;
    float min_d2 = st->cfg.min_dist * st->cfg.min_dist;

    /* Collect 3x3 local maxima into candidate list bounded by working pixels */
    uint32_t count = replenish ? st->num_corners : 0u;
    if (count > cap) count = cap;

    /* Greedy iterative top-K selection over NMS peaks? Avoid O(N^2) over whole image:
     * Divide image into cells of size ~min_dist or keep a sorted top-K list of NMS peaks!
     * Maintaining a small insertion-sorted top list of 256 NMS peaks in score_map?
     * Even simpler: 3x3 NMS pass finds peak pixels; insert into a fixed 256-slot heap/list,
     * wait - 256 * sizeof(struct {uint16_t x,y; float sc;}) = 2048 B on stack! */
    typedef struct {
        float    sc;
        uint16_t x;
        uint16_t y;
    } KltCand;

    KltCand cands[256];
    uint32_t n_cands = 0u;
    float min_cand_sc = 0.0f;
    uint32_t min_cand_idx = 0u;

    for (uint32_t y = margin; y + margin < h; ++y) {
        size_t r0 = (size_t)(y - 1u) * (size_t)w;
        size_t r1 = (size_t)y * (size_t)w;
        size_t r2 = (size_t)(y + 1u) * (size_t)w;
        for (uint32_t x = margin; x + margin < w; ++x) {
            float sc = st->score_map[r1 + x];
            if (!(sc > 0.0f)) continue;
            if (sc < st->score_map[r0 + x - 1u] || sc < st->score_map[r0 + x] ||
                sc < st->score_map[r0 + x + 1u] || sc < st->score_map[r1 + x - 1u] ||
                sc <= st->score_map[r1 + x + 1u] || sc <= st->score_map[r2 + x - 1u] ||
                sc <= st->score_map[r2 + x] || sc <= st->score_map[r2 + x + 1u]) {
                continue;
            }
            if (n_cands < 256u) {
                cands[n_cands].sc = sc;
                cands[n_cands].x = (uint16_t)x;
                cands[n_cands].y = (uint16_t)y;
                if (n_cands == 0u || sc < min_cand_sc) {
                    min_cand_sc = sc;
                    min_cand_idx = n_cands;
                }
                n_cands++;
            } else if (sc > min_cand_sc) {
                cands[min_cand_idx].sc = sc;
                cands[min_cand_idx].x = (uint16_t)x;
                cands[min_cand_idx].y = (uint16_t)y;
                min_cand_sc = cands[0].sc;
                min_cand_idx = 0u;
                for (uint32_t k = 1u; k < 256u; ++k) {
                    if (cands[k].sc < min_cand_sc) {
                        min_cand_sc = cands[k].sc;
                        min_cand_idx = k;
                    }
                }
            }
        }
    }

    /* Sort candidates descending by score (insertion sort on <= 256 items) */
    for (uint32_t i = 1u; i < n_cands; ++i) {
        KltCand key = cands[i];
        uint32_t j = i;
        while (j > 0u && cands[j - 1u].sc < key.sc) {
            cands[j] = cands[j - 1u];
            j--;
        }
        cands[j] = key;
    }

    for (uint32_t i = 0u; i < n_cands && count < cap; ++i) {
        float wx = (float)cands[i].x;
        float wy = (float)cands[i].y;
        float fx = wx * st->scale_x;
        float fy = wy * st->scale_y;
        bool too_close = false;
        for (uint32_t k = 0u; k < count; ++k) {
            float kwx = out_buf[k].x / st->scale_x;
            float kwy = out_buf[k].y / st->scale_y;
            float ddx = wx - kwx;
            float ddy = wy - kwy;
            if (ddx * ddx + ddy * ddy < min_d2) {
                too_close = true;
                break;
            }
        }
        if (too_close) continue;

        BloomKltCorner *c = &out_buf[count++];
        c->x = fx;
        c->y = fy;
        c->prev_x = fx;
        c->prev_y = fy;
        c->dx = 0.0f;
        c->dy = 0.0f;
        c->score = cands[i].sc;
        c->error = 0.0f;
        c->id = st->next_corner_id++;
        if (st->next_corner_id == 0u) st->next_corner_id = 1u;
        c->status = (uint8_t)BLOOM_KLT_STATUS_NEW;
    }

    return count;
}

static bool klt_track_single_level(const uint8_t *prev_img, const uint8_t *curr_img,
                                   uint32_t lw, uint32_t lh,
                                   uint32_t win_half, uint32_t max_iters,
                                   float ux, float uy, float *io_gx, float *io_gy,
                                   float *out_err) {
    if (!prev_img || !curr_img || lw < 8u || lh < 8u ||
        lw > BLOOM_FLOW_WORK_MAX_W || lh > BLOOM_FLOW_WORK_MAX_H ||
        win_half < 1u || win_half > 6u || max_iters == 0u || max_iters > 32u) {
        return false;
    }
    float margin = (float)win_half + 1.5f;
    if (ux < margin || uy < margin ||
        ux > (float)lw - 1.0f - margin || uy > (float)lh - 1.0f - margin) {
        return false;
    }

    /* Cache prev patch & spatial derivatives: max win_half=6 => max 13x13 = 169 entries */
    float patch_i[169];
    float patch_ix[169];
    float patch_iy[169];
    float gxx = 0.0f;
    float gyy = 0.0f;
    float gxy = 0.0f;
    uint32_t n_pts = 0u;
    uint32_t wsize = win_half * 2u + 1u;
    float fwh = (float)win_half;

    for (uint32_t wy = 0u; wy < wsize; ++wy) {
        float sy = uy + ((float)wy - fwh);
        for (uint32_t wx = 0u; wx < wsize; ++wx) {
            float sx = ux + ((float)wx - fwh);
            float iv = ft_sample_bilinear_u8(prev_img, lw, lh, sx, sy);
            float ix = 0.5f * (ft_sample_bilinear_u8(prev_img, lw, lh, sx + 1.0f, sy) -
                               ft_sample_bilinear_u8(prev_img, lw, lh, sx - 1.0f, sy));
            float iy = 0.5f * (ft_sample_bilinear_u8(prev_img, lw, lh, sx, sy + 1.0f) -
                               ft_sample_bilinear_u8(prev_img, lw, lh, sx, sy - 1.0f));
            patch_i[n_pts] = iv;
            patch_ix[n_pts] = ix;
            patch_iy[n_pts] = iy;
            gxx += ix * ix;
            gyy += iy * iy;
            gxy += ix * iy;
            n_pts++;
        }
    }

    float det = gxx * gyy - gxy * gxy;
    float tr = gxx + gyy;
    if (!(det > 1e-3f) || !(tr > 1e-2f)) {
        return false;
    }
    float inv_det = 1.0f / det;

    float gx = *io_gx;
    float gy = *io_gy;
    float mean_abs = 0.0f;

    for (uint32_t it = 0u; it < max_iters; ++it) {
        float cx = ux + gx;
        float cy = uy + gy;
        if (!isfinite((double)cx) || !isfinite((double)cy) ||
            cx < 1.0f || cy < 1.0f || cx > (float)lw - 2.0f || cy > (float)lh - 2.0f) {
            return false;
        }

        float bx = 0.0f;
        float by = 0.0f;
        float abs_sum = 0.0f;
        uint32_t idx = 0u;
        for (uint32_t wy = 0u; wy < wsize; ++wy) {
            float sy = cy + ((float)wy - fwh);
            for (uint32_t wx = 0u; wx < wsize; ++wx) {
                float sx = cx + ((float)wx - fwh);
                float jv = ft_sample_bilinear_u8(curr_img, lw, lh, sx, sy);
                float diff = patch_i[idx] - jv;
                bx += patch_ix[idx] * diff;
                by += patch_iy[idx] * diff;
                abs_sum += fabsf(diff);
                idx++;
            }
        }
        mean_abs = abs_sum / (float)n_pts;

        float dgx = (gyy * bx - gxy * by) * inv_det;
        float dgy = (gxx * by - gxy * bx) * inv_det;
        if (!isfinite((double)dgx) || !isfinite((double)dgy)) {
            return false;
        }
        gx += dgx;
        gy += dgy;
        if (dgx * dgx + dgy * dgy < 1e-4f) {
            break;
        }
    }

    /* Final residual check after last update */
    float fcx = ux + gx;
    float fcy = uy + gy;
    if (!isfinite((double)fcx) || !isfinite((double)fcy) ||
        fcx < 1.0f || fcy < 1.0f || fcx > (float)lw - 2.0f || fcy > (float)lh - 2.0f) {
        return false;
    }

    float final_abs = 0.0f;
    uint32_t idx = 0u;
    for (uint32_t wy = 0u; wy < wsize; ++wy) {
        float sy = fcy + ((float)wy - fwh);
        for (uint32_t wx = 0u; wx < wsize; ++wx) {
            float sx = fcx + ((float)wx - fwh);
            float jv = ft_sample_bilinear_u8(curr_img, lw, lh, sx, sy);
            final_abs += fabsf(patch_i[idx] - jv);
            idx++;
        }
    }
    mean_abs = final_abs / (float)n_pts;
    *io_gx = gx;
    *io_gy = gy;
    if (out_err) *out_err = mean_abs;
    return true;
}

static uint32_t klt_run_step(BloomKltState *st) {
    klt_build_curr_pyramid(st);

    uint32_t tracked_cnt = 0u;
    if (st->has_prev && st->num_corners > 0u) {
        uint32_t n = st->num_corners;
        if (n > BLOOM_KLT_MAX_CORNERS) n = BLOOM_KLT_MAX_CORNERS;
        uint32_t write_idx = 0u;

        const uint8_t *prev_lvls[BLOOM_KLT_PYR_LEVELS] = {
            st->prev_l0, st->prev_l1, st->prev_l2
        };
        const uint8_t *curr_lvls[BLOOM_KLT_PYR_LEVELS] = {
            st->curr_l0, st->curr_l1, st->curr_l2
        };
        const uint32_t lvl_w[BLOOM_KLT_PYR_LEVELS] = {
            st->work_w, st->l1_w, st->l2_w
        };
        const uint32_t lvl_h[BLOOM_KLT_PYR_LEVELS] = {
            st->work_h, st->l1_h, st->l2_h
        };
        const float lvl_scale[BLOOM_KLT_PYR_LEVELS] = {1.0f, 0.5f, 0.25f};

        for (uint32_t i = 0u; i < n; ++i) {
            BloomKltCorner c = st->corners[i];
            if (c.status == (uint8_t)BLOOM_KLT_STATUS_LOST) continue;

            float wx = c.x / st->scale_x;
            float wy = c.y / st->scale_y;
            float gx = 0.0f;
            float gy = 0.0f;
            float err = 0.0f;
            bool ok = true;

            for (int32_t lvl = (int32_t)BLOOM_KLT_PYR_LEVELS - 1; lvl >= 0; --lvl) {
                uint32_t ul = (uint32_t)lvl;
                float ux = wx * lvl_scale[ul];
                float uy = wy * lvl_scale[ul];
                if (!klt_track_single_level(prev_lvls[ul], curr_lvls[ul],
                                            lvl_w[ul], lvl_h[ul],
                                            st->cfg.win_half, st->cfg.max_iters,
                                            ux, uy, &gx, &gy, &err)) {
                    ok = false;
                    break;
                }
                if (lvl > 0) {
                    gx *= 2.0f;
                    gy *= 2.0f;
                }
            }

            if (ok && err > st->cfg.err_thresh) {
                ok = false;
            }

            if (ok && st->cfg.fb_err_thresh > 0.0f) {
                float b_gx = -gx;
                float b_gy = -gy;
                float b_err = 0.0f;
                if (!klt_track_single_level(curr_lvls[0], prev_lvls[0],
                                            lvl_w[0], lvl_h[0],
                                            st->cfg.win_half, st->cfg.max_iters,
                                            wx + gx, wy + gy, &b_gx, &b_gy, &b_err)) {
                    ok = false;
                } else {
                    float fbx = gx + b_gx;
                    float fby = gy + b_gy;
                    float fb_d = sqrtf(fbx * fbx + fby * fby);
                    if (fb_d > st->cfg.fb_err_thresh) {
                        ok = false;
                    }
                    err = ft_maxf(err, fb_d);
                }
            }

            if (ok) {
                float nx = (wx + gx) * st->scale_x;
                float ny = (wy + gy) * st->scale_y;
                if (nx >= 0.0f && ny >= 0.0f &&
                    nx <= (float)(st->width - 1u) && ny <= (float)(st->height - 1u)) {
                    c.prev_x = c.x;
                    c.prev_y = c.y;
                    c.x = nx;
                    c.y = ny;
                    c.dx = c.x - c.prev_x;
                    c.dy = c.y - c.prev_y;
                    c.error = err;
                    c.status = (uint8_t)BLOOM_KLT_STATUS_TRACKED;
                    st->corners[write_idx++] = c;
                    tracked_cnt++;
                }
            }
        }
        st->num_corners = write_idx;
    } else {
        st->num_corners = 0u;
    }

    st->num_tracked = tracked_cnt;
    if (st->num_corners < st->cfg.max_corners) {
        klt_score_corners_l0(st);
        st->num_corners = klt_select_corners_from_scores(
            st, true, st->corners, st->cfg.max_corners);
    }

    klt_swap_curr_to_prev(st);
    st->frame_idx++;
    return tracked_cnt;
}

uint32_t bloom_klt_step_gray8(BloomKltState *st, const uint8_t *gray,
                              uint32_t width, uint32_t height) {
    if (!st || !gray || width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return 0u;
    }
    klt_compute_work_dims(st, width, height);
    klt_ingest_gray8(st, gray, width, height);
    return klt_run_step(st);
}

uint32_t bloom_klt_step_rgba8(BloomKltState *st, const uint8_t *rgba,
                              uint32_t width, uint32_t height) {
    if (!st || !rgba || width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return 0u;
    }
    klt_compute_work_dims(st, width, height);
    klt_ingest_rgba8(st, rgba, width, height);
    return klt_run_step(st);
}

uint32_t bloom_klt_detect_corners_gray8(BloomKltState *st, const uint8_t *gray,
                                        uint32_t width, uint32_t height,
                                        BloomKltCorner *out_corners, uint32_t max_out) {
    if (!st || !gray || !out_corners || max_out == 0u ||
        width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return 0u;
    }
    klt_compute_work_dims(st, width, height);
    klt_ingest_gray8(st, gray, width, height);
    klt_score_corners_l0(st);
    return klt_select_corners_from_scores(st, false, out_corners, max_out);
}

/* ============================================================================
 * 2. 2D Rigid/Similarity RANSAC Camera Motion + Electronic Image Stabilization
 * ============================================================================ */

static void eis_default_config(BloomEisConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->model = BLOOM_EIS_MODEL_RIGID;
    cfg->ransac_iters = 64u;
    cfg->inlier_thresh = 2.0f;
    cfg->min_scale = 0.75f;
    cfg->max_scale = 1.35f;
    cfg->smooth_alpha = 0.15f;
    cfg->max_shift_px = 96.0f;
    cfg->max_rot_rad = 0.25f;
    cfg->damping = 0.02f;
}

static void eis_sanitize_config(BloomEisConfig *cfg) {
    if (cfg->ransac_iters == 0u) cfg->ransac_iters = 64u;
    if (cfg->ransac_iters > 512u) cfg->ransac_iters = 512u;
    if (!(cfg->inlier_thresh > 0.05f)) cfg->inlier_thresh = 2.0f;
    if (!(cfg->min_scale > 0.1f)) cfg->min_scale = 0.75f;
    if (!(cfg->max_scale > cfg->min_scale)) cfg->max_scale = 1.35f;
    if (!(cfg->smooth_alpha > 0.0f && cfg->smooth_alpha <= 1.0f)) cfg->smooth_alpha = 0.15f;
    if (!(cfg->max_shift_px >= 1.0f)) cfg->max_shift_px = 96.0f;
    if (!(cfg->max_rot_rad >= 0.01f)) cfg->max_rot_rad = 0.25f;
    if (!(cfg->damping >= 0.0f && cfg->damping < 0.5f)) cfg->damping = 0.02f;
}

static void eis_identity_affine(float m[6]) {
    m[0] = 1.0f; m[1] = 0.0f; m[2] = 0.0f;
    m[3] = 0.0f; m[4] = 1.0f; m[5] = 0.0f;
}

void bloom_eis_init(BloomEisState *st, const BloomEisConfig *cfg) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (cfg) {
        st->cfg = *cfg;
        eis_sanitize_config(&st->cfg);
    } else {
        eis_default_config(&st->cfg);
    }
    eis_identity_affine(st->last_stab_inv);
}

void bloom_eis_reset(BloomEisState *st) {
    if (!st) return;
    BloomEisConfig saved = st->cfg;
    bloom_eis_init(st, &saved);
}

static uint32_t eis_xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *state = x;
    return x;
}

static bool eis_fit_pair(BloomEisModelType model,
                         float p1x, float p1y, float q1x, float q1y,
                         float p2x, float p2y, float q2x, float q2y,
                         float min_scale, float max_scale,
                         float out_m[6]) {
    if (model == BLOOM_EIS_MODEL_TRANSLATION) {
        out_m[0] = 1.0f; out_m[1] = 0.0f; out_m[2] = q1x - p1x;
        out_m[3] = 0.0f; out_m[4] = 1.0f; out_m[5] = q1y - p1y;
        return true;
    }
    float dpx = p2x - p1x;
    float dpy = p2y - p1y;
    float dqx = q2x - q1x;
    float dqy = q2y - q1y;
    float dp2 = dpx * dpx + dpy * dpy;
    if (!(dp2 >= 4.0f)) return false;

    float a = (dpx * dqx + dpy * dqy) / dp2;
    float b = (dpx * dqy - dpy * dqx) / dp2;
    float sc = sqrtf(a * a + b * b);
    if (!isfinite((double)sc) || sc < min_scale || sc > max_scale) {
        return false;
    }
    if (model == BLOOM_EIS_MODEL_RIGID) {
        a /= sc;
        b /= sc;
    }
    float tx1 = q1x - (a * p1x - b * p1y);
    float ty1 = q1y - (b * p1x + a * p1y);
    float tx2 = q2x - (a * p2x - b * p2y);
    float ty2 = q2y - (b * p2x + a * p2y);
    out_m[0] = a;
    out_m[1] = -b;
    out_m[2] = 0.5f * (tx1 + tx2);
    out_m[3] = b;
    out_m[4] = a;
    out_m[5] = 0.5f * (ty1 + ty2);
    return true;
}

bool bloom_eis_estimate_motion(const BloomKltCorner *corners, uint32_t num_corners,
                               const BloomEisConfig *cfg_in, BloomEisMotion *out_motion) {
    if (!out_motion) return false;
    memset(out_motion, 0, sizeof(*out_motion));
    eis_identity_affine(out_motion->affine_2x3);
    eis_identity_affine(out_motion->stab_inv_2x3);
    out_motion->scale = 1.0f;
    if (!corners || num_corners == 0u) return false;

    BloomEisConfig cfg;
    if (cfg_in) {
        cfg = *cfg_in;
        eis_sanitize_config(&cfg);
    } else {
        eis_default_config(&cfg);
    }

    uint16_t tidx[BLOOM_KLT_MAX_CORNERS];
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < num_corners && n < BLOOM_KLT_MAX_CORNERS; ++i) {
        if (corners[i].status == (uint8_t)BLOOM_KLT_STATUS_TRACKED &&
            isfinite((double)corners[i].x) && isfinite((double)corners[i].y) &&
            isfinite((double)corners[i].prev_x) && isfinite((double)corners[i].prev_y)) {
            tidx[n++] = (uint16_t)i;
        }
    }
    out_motion->total_pairs = n;
    uint32_t min_pts = (cfg.model == BLOOM_EIS_MODEL_TRANSLATION) ? 1u : 2u;
    if (n < min_pts) return false;

    float best_m[6];
    eis_identity_affine(best_m);
    uint32_t best_inliers = 0u;
    float best_err_sum = 1e30f;
    float thr2 = cfg.inlier_thresh * cfg.inlier_thresh;
    uint32_t rng = 0x9E3779B9u ^ (n * 2654435761u);
    if (rng == 0u) rng = 1u;

    uint32_t trials = cfg.ransac_iters;
    if (cfg.model == BLOOM_EIS_MODEL_TRANSLATION && n < trials) {
        trials = n;
    }

    for (uint32_t it = 0u; it < trials; ++it) {
        float cand[6];
        if (cfg.model == BLOOM_EIS_MODEL_TRANSLATION) {
            uint32_t i0 = (n <= trials) ? it : (eis_xorshift32(&rng) % n);
            const BloomKltCorner *c0 = &corners[tidx[i0]];
            if (!eis_fit_pair(cfg.model, c0->prev_x, c0->prev_y, c0->x, c0->y,
                              0.0f, 0.0f, 0.0f, 0.0f,
                              cfg.min_scale, cfg.max_scale, cand)) {
                continue;
            }
        } else {
            uint32_t i0 = eis_xorshift32(&rng) % n;
            uint32_t i1 = eis_xorshift32(&rng) % n;
            if (i0 == i1) i1 = (i0 + 1u) % n;
            const BloomKltCorner *c0 = &corners[tidx[i0]];
            const BloomKltCorner *c1 = &corners[tidx[i1]];
            if (!eis_fit_pair(cfg.model,
                              c0->prev_x, c0->prev_y, c0->x, c0->y,
                              c1->prev_x, c1->prev_y, c1->x, c1->y,
                              cfg.min_scale, cfg.max_scale, cand)) {
                continue;
            }
        }

        uint32_t inl = 0u;
        float err_sum = 0.0f;
        for (uint32_t k = 0u; k < n; ++k) {
            const BloomKltCorner *c = &corners[tidx[k]];
            float px = cand[0] * c->prev_x + cand[1] * c->prev_y + cand[2];
            float py = cand[3] * c->prev_x + cand[4] * c->prev_y + cand[5];
            float ex = px - c->x;
            float ey = py - c->y;
            float e2 = ex * ex + ey * ey;
            if (e2 <= thr2) {
                inl++;
                err_sum += e2;
            }
        }

        if (inl > best_inliers || (inl == best_inliers && err_sum < best_err_sum)) {
            best_inliers = inl;
            best_err_sum = err_sum;
            memcpy(best_m, cand, sizeof(best_m));
        }
    }

    if (best_inliers < min_pts) return false;

    /* Procrustes / least-squares refit over all consensus inliers */
    double mp_x = 0.0, mp_y = 0.0, mq_x = 0.0, mq_y = 0.0;
    uint32_t inl_cnt = 0u;
    for (uint32_t k = 0u; k < n; ++k) {
        const BloomKltCorner *c = &corners[tidx[k]];
        float px = best_m[0] * c->prev_x + best_m[1] * c->prev_y + best_m[2];
        float py = best_m[3] * c->prev_x + best_m[4] * c->prev_y + best_m[5];
        float ex = px - c->x;
        float ey = py - c->y;
        if (ex * ex + ey * ey <= thr2) {
            mp_x += (double)c->prev_x;
            mp_y += (double)c->prev_y;
            mq_x += (double)c->x;
            mq_y += (double)c->y;
            inl_cnt++;
        }
    }
    if (inl_cnt < min_pts) return false;

    mp_x /= (double)inl_cnt;
    mp_y /= (double)inl_cnt;
    mq_x /= (double)inl_cnt;
    mq_y /= (double)inl_cnt;

    float refit[6];
    if (cfg.model == BLOOM_EIS_MODEL_TRANSLATION) {
        refit[0] = 1.0f; refit[1] = 0.0f; refit[2] = (float)(mq_x - mp_x);
        refit[3] = 0.0f; refit[4] = 1.0f; refit[5] = (float)(mq_y - mp_y);
    } else {
        double c_sum = 0.0, s_sum = 0.0, d_sum = 0.0;
        for (uint32_t k = 0u; k < n; ++k) {
            const BloomKltCorner *c = &corners[tidx[k]];
            float px = best_m[0] * c->prev_x + best_m[1] * c->prev_y + best_m[2];
            float py = best_m[3] * c->prev_x + best_m[4] * c->prev_y + best_m[5];
            float ex = px - c->x;
            float ey = py - c->y;
            if (ex * ex + ey * ey <= thr2) {
                double ux = (double)c->prev_x - mp_x;
                double uy = (double)c->prev_y - mp_y;
                double vx = (double)c->x - mq_x;
                double vy = (double)c->y - mq_y;
                c_sum += ux * vx + uy * vy;
                s_sum += ux * vy - uy * vx;
                d_sum += ux * ux + uy * uy;
            }
        }
        double a = 1.0, b = 0.0;
        if (cfg.model == BLOOM_EIS_MODEL_RIGID) {
            double r = sqrt(c_sum * c_sum + s_sum * s_sum);
            if (r > 1e-9) {
                a = c_sum / r;
                b = s_sum / r;
            }
        } else {
            if (d_sum > 1e-9) {
                a = c_sum / d_sum;
                b = s_sum / d_sum;
                float sc = sqrtf((float)(a * a + b * b));
                if (sc < cfg.min_scale || sc > cfg.max_scale) {
                    a = best_m[0];
                    b = best_m[3];
                }
            }
        }
        double tx = mq_x - (a * mp_x - b * mp_y);
        double ty = mq_y - (b * mp_x + a * mp_y);
        refit[0] = (float)a;
        refit[1] = (float)(-b);
        refit[2] = (float)tx;
        refit[3] = (float)b;
        refit[4] = (float)a;
        refit[5] = (float)ty;
    }

    /* Final RMS & inlier count on refit */
    double final_err2 = 0.0;
    uint32_t final_inl = 0u;
    for (uint32_t k = 0u; k < n; ++k) {
        const BloomKltCorner *c = &corners[tidx[k]];
        float px = refit[0] * c->prev_x + refit[1] * c->prev_y + refit[2];
        float py = refit[3] * c->prev_x + refit[4] * c->prev_y + refit[5];
        float ex = px - c->x;
        float ey = py - c->y;
        float e2 = ex * ex + ey * ey;
        if (e2 <= thr2) {
            final_inl++;
            final_err2 += (double)e2;
        }
    }

    memcpy(out_motion->affine_2x3, refit, sizeof(refit));
    out_motion->valid = true;
    out_motion->inliers = final_inl;
    out_motion->dx = refit[2];
    out_motion->dy = refit[5];
    out_motion->dtheta_rad = atan2f(refit[3], refit[0]);
    out_motion->scale = sqrtf(refit[0] * refit[0] + refit[3] * refit[3]);
    out_motion->rms_err_px = (final_inl > 0u) ? sqrtf((float)(final_err2 / (double)final_inl)) : 0.0f;
    return true;
}

bool bloom_eis_invert_affine(const float m[6], float out_inv[6]) {
    if (!m || !out_inv) return false;
    float det = m[0] * m[4] - m[1] * m[3];
    if (!isfinite((double)det) || fabsf(det) < 1e-8f) return false;
    float inv_det = 1.0f / det;
    float i0 = m[4] * inv_det;
    float i1 = -m[1] * inv_det;
    float i3 = -m[3] * inv_det;
    float i4 = m[0] * inv_det;
    float i2 = -(i0 * m[2] + i1 * m[5]);
    float i5 = -(i3 * m[2] + i4 * m[5]);
    out_inv[0] = i0;
    out_inv[1] = i1;
    out_inv[2] = i2;
    out_inv[3] = i3;
    out_inv[4] = i4;
    out_inv[5] = i5;
    return true;
}

bool bloom_eis_step(BloomEisState *st, const BloomKltCorner *corners, uint32_t num_corners,
                    uint32_t width, uint32_t height, BloomEisMotion *out_motion) {
    if (!st || width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return false;
    }

    BloomEisMotion mot;
    bool ok = bloom_eis_estimate_motion(corners, num_corners, &st->cfg, &mot);

    float cx = 0.5f * (float)width;
    float cy = 0.5f * (float)height;

    if (ok) {
        /* Decompose prev -> curr centered around image center (cx, cy) */
        float c_dx = (mot.affine_2x3[0] * cx + mot.affine_2x3[1] * cy + mot.affine_2x3[2]) - cx;
        float c_dy = (mot.affine_2x3[3] * cx + mot.affine_2x3[4] * cy + mot.affine_2x3[5]) - cy;

        st->acc_x += c_dx;
        st->acc_y += c_dy;
        st->acc_theta += mot.dtheta_rad;
        if (st->cfg.model == BLOOM_EIS_MODEL_SIMILARITY && mot.scale > 0.1f) {
            /* Approximate log(scale) without logf (uses series around 1.0) */
            float s = ft_clampf(mot.scale, 0.5f, 2.0f);
            float u = (s - 1.0f) / (s + 1.0f);
            float u2 = u * u;
            float ls = 2.0f * u * (1.0f + u2 * (1.0f / 3.0f + u2 * (1.0f / 5.0f)));
            st->acc_log_scale += ls;
        }
    }

    /* Leaky smoothed trajectory (tracks intentional pans, cancels high-freq jitter) */
    float a = st->cfg.smooth_alpha;
    float keep = 1.0f - st->cfg.damping;
    st->acc_x *= keep;
    st->acc_y *= keep;
    st->acc_theta *= keep;
    st->acc_log_scale *= keep;

    st->smooth_x = (1.0f - a) * st->smooth_x + a * st->acc_x;
    st->smooth_y = (1.0f - a) * st->smooth_y + a * st->acc_y;
    st->smooth_theta = (1.0f - a) * st->smooth_theta + a * st->acc_theta;
    st->smooth_log_scale = (1.0f - a) * st->smooth_log_scale + a * st->acc_log_scale;

    /* src = acc - smooth around center (cx, cy) */
    float corr_x = ft_clampf(st->acc_x - st->smooth_x, -st->cfg.max_shift_px, st->cfg.max_shift_px);
    float corr_y = ft_clampf(st->acc_y - st->smooth_y, -st->cfg.max_shift_px, st->cfg.max_shift_px);
    float corr_th = ft_clampf(st->acc_theta - st->smooth_theta, -st->cfg.max_rot_rad, st->cfg.max_rot_rad);
    float corr_sc = expf(ft_clampf(st->acc_log_scale - st->smooth_log_scale, -0.25f, 0.25f));

    float cs = cosf(corr_th) * corr_sc;
    float sn = sinf(corr_th) * corr_sc;

    /* Map stabilized dst (x,y) -> raw src (sx, sy) centered at (cx, cy) */
    st->last_stab_inv[0] = cs;
    st->last_stab_inv[1] = -sn;
    st->last_stab_inv[2] = cx + corr_x - (cs * cx - sn * cy);
    st->last_stab_inv[3] = sn;
    st->last_stab_inv[4] = cs;
    st->last_stab_inv[5] = cy + corr_y - (sn * cx + cs * cy);

    st->frame_idx++;
    if (out_motion) {
        *out_motion = mot;
        memcpy(out_motion->stab_inv_2x3, st->last_stab_inv, sizeof(st->last_stab_inv));
    }
    return ok;
}

bool bloom_eis_warp_rgba8(const uint8_t *src_rgba, uint8_t *dst_rgba,
                          uint32_t width, uint32_t height,
                          const float inv_affine_2x3[6], BloomEisBorderMode border_mode) {
    if (!src_rgba || !dst_rgba || !inv_affine_2x3 || src_rgba == dst_rgba ||
        width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return false;
    }
    float m0 = inv_affine_2x3[0];
    float m1 = inv_affine_2x3[1];
    float m2 = inv_affine_2x3[2];
    float m3 = inv_affine_2x3[3];
    float m4 = inv_affine_2x3[4];
    float m5 = inv_affine_2x3[5];
    if (!isfinite((double)m0) || !isfinite((double)m1) || !isfinite((double)m2) ||
        !isfinite((double)m3) || !isfinite((double)m4) || !isfinite((double)m5)) {
        return false;
    }

    float max_x = (float)(width - 1u);
    float max_y = (float)(height - 1u);

    for (uint32_t y = 0u; y < height; ++y) {
        float fy_base = m4 * (float)y + m5;
        float fx_base = m1 * (float)y + m2;
        for (uint32_t x = 0u; x < width; ++x) {
            float sx = m0 * (float)x + fx_base;
            float sy = m3 * (float)x + fy_base;
            size_t di = ((size_t)y * (size_t)width + (size_t)x) * 4u;

            if (border_mode == BLOOM_EIS_BORDER_ZERO &&
                (sx < 0.0f || sy < 0.0f || sx > max_x || sy > max_y)) {
                dst_rgba[di + 0u] = 0u;
                dst_rgba[di + 1u] = 0u;
                dst_rgba[di + 2u] = 0u;
                dst_rgba[di + 3u] = 0u;
                continue;
            }

            float cx = ft_clampf(sx, 0.0f, max_x);
            float cy = ft_clampf(sy, 0.0f, max_y);
            uint32_t x0 = (uint32_t)cx;
            uint32_t y0 = (uint32_t)cy;
            if (x0 >= width) x0 = width - 1u;
            if (y0 >= height) y0 = height - 1u;
            uint32_t x1 = (x0 + 1u < width) ? (x0 + 1u) : x0;
            uint32_t y1 = (y0 + 1u < height) ? (y0 + 1u) : y0;

            float tx = cx - (float)x0;
            float ty = cy - (float)y0;
            float w00 = (1.0f - tx) * (1.0f - ty);
            float w10 = tx * (1.0f - ty);
            float w01 = (1.0f - tx) * ty;
            float w11 = tx * ty;

            size_t i00 = ((size_t)y0 * (size_t)width + (size_t)x0) * 4u;
            size_t i10 = ((size_t)y0 * (size_t)width + (size_t)x1) * 4u;
            size_t i01 = ((size_t)y1 * (size_t)width + (size_t)x0) * 4u;
            size_t i11 = ((size_t)y1 * (size_t)width + (size_t)x1) * 4u;

            for (uint32_t c = 0u; c < 4u; ++c) {
                float val = w00 * (float)src_rgba[i00 + c] +
                            w10 * (float)src_rgba[i10 + c] +
                            w01 * (float)src_rgba[i01 + c] +
                            w11 * (float)src_rgba[i11 + c];
                dst_rgba[di + c] = ft_clamp_u8_f(val);
            }
        }
    }
    return true;
}

bool bloom_eis_warp_gray8(const uint8_t *src_gray, uint8_t *dst_gray,
                          uint32_t width, uint32_t height,
                          const float inv_affine_2x3[6], BloomEisBorderMode border_mode) {
    if (!src_gray || !dst_gray || !inv_affine_2x3 || src_gray == dst_gray ||
        width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return false;
    }
    float m0 = inv_affine_2x3[0];
    float m1 = inv_affine_2x3[1];
    float m2 = inv_affine_2x3[2];
    float m3 = inv_affine_2x3[3];
    float m4 = inv_affine_2x3[4];
    float m5 = inv_affine_2x3[5];
    if (!isfinite((double)m0) || !isfinite((double)m1) || !isfinite((double)m2) ||
        !isfinite((double)m3) || !isfinite((double)m4) || !isfinite((double)m5)) {
        return false;
    }

    float max_x = (float)(width - 1u);
    float max_y = (float)(height - 1u);

    for (uint32_t y = 0u; y < height; ++y) {
        float fx_base = m1 * (float)y + m2;
        float fy_base = m4 * (float)y + m5;
        for (uint32_t x = 0u; x < width; ++x) {
            float sx = m0 * (float)x + fx_base;
            float sy = m3 * (float)x + fy_base;
            size_t di = (size_t)y * (size_t)width + (size_t)x;

            if (border_mode == BLOOM_EIS_BORDER_ZERO &&
                (sx < 0.0f || sy < 0.0f || sx > max_x || sy > max_y)) {
                dst_gray[di] = 0u;
                continue;
            }
            float val = ft_sample_bilinear_u8(src_gray, width, height, sx, sy);
            dst_gray[di] = ft_clamp_u8_f(val);
        }
    }
    return true;
}

/* ============================================================================
 * 3. MOSSE 64x64 2D Radix-2 FFT Single-Target Gimbal Tracker
 * ============================================================================ */

static void mosse_default_config(BloomMosseConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->learning_rate = 0.125f;
    cfg->reg_lambda = 1e-3f;
    cfg->sigma = 2.0f;
    cfg->psr_thresh = 4.5f;
    cfg->search_pad = 1.8f;
}

static void mosse_sanitize_config(BloomMosseConfig *cfg) {
    if (!(cfg->learning_rate > 0.0f && cfg->learning_rate <= 1.0f)) cfg->learning_rate = 0.125f;
    if (!(cfg->reg_lambda >= 1e-6f)) cfg->reg_lambda = 1e-3f;
    if (!(cfg->sigma >= 0.5f && cfg->sigma <= 12.0f)) cfg->sigma = 2.0f;
    if (!(cfg->psr_thresh >= 1.5f)) cfg->psr_thresh = 4.5f;
    if (!(cfg->search_pad >= 1.0f && cfg->search_pad <= 4.0f)) cfg->search_pad = 1.8f;
}

static void mosse_fft1d_64(const float cos_tab[64], const float sin_tab[64],
                           float re[64], float im[64], bool inverse) {
    for (uint32_t i = 0u; i < 64u; ++i) {
        uint32_t j = 0u;
        uint32_t v = i;
        for (uint32_t b = 0u; b < 6u; ++b) {
            j = (j << 1u) | (v & 1u);
            v >>= 1u;
        }
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    float sign = inverse ? 1.0f : -1.0f;
    for (uint32_t len = 2u; len <= 64u; len <<= 1u) {
        uint32_t half = len >> 1u;
        uint32_t step = 64u / len;
        for (uint32_t start = 0u; start < 64u; start += len) {
            for (uint32_t k = 0u; k < half; ++k) {
                uint32_t tw = k * step;
                float wr = cos_tab[tw];
                float wi = sign * sin_tab[tw];
                uint32_t i0 = start + k;
                uint32_t i1 = i0 + half;
                float tr = wr * re[i1] - wi * im[i1];
                float ti = wr * im[i1] + wi * re[i1];
                re[i1] = re[i0] - tr;
                im[i1] = im[i0] - ti;
                re[i0] = re[i0] + tr;
                im[i0] = im[i0] + ti;
            }
        }
    }
    if (inverse) {
        const float inv_n = 1.0f / 64.0f;
        for (uint32_t i = 0u; i < 64u; ++i) {
            re[i] *= inv_n;
            im[i] *= inv_n;
        }
    }
}

static void mosse_fft2d_64(const BloomMosseState *st,
                           float re[BLOOM_MOSSE_FFT_PIX],
                           float im[BLOOM_MOSSE_FFT_PIX],
                           bool inverse) {
    float col_re[BLOOM_MOSSE_FFT_SIZE];
    float col_im[BLOOM_MOSSE_FFT_SIZE];

    for (uint32_t y = 0u; y < BLOOM_MOSSE_FFT_SIZE; ++y) {
        uint32_t row = y * BLOOM_MOSSE_FFT_SIZE;
        mosse_fft1d_64(st->cos_tab, st->sin_tab, &re[row], &im[row], inverse);
    }
    for (uint32_t x = 0u; x < BLOOM_MOSSE_FFT_SIZE; ++x) {
        for (uint32_t y = 0u; y < BLOOM_MOSSE_FFT_SIZE; ++y) {
            uint32_t idx = y * BLOOM_MOSSE_FFT_SIZE + x;
            col_re[y] = re[idx];
            col_im[y] = im[idx];
        }
        mosse_fft1d_64(st->cos_tab, st->sin_tab, col_re, col_im, inverse);
        for (uint32_t y = 0u; y < BLOOM_MOSSE_FFT_SIZE; ++y) {
            uint32_t idx = y * BLOOM_MOSSE_FFT_SIZE + x;
            re[idx] = col_re[y];
            im[idx] = col_im[y];
        }
    }
}

void bloom_mosse_init(BloomMosseState *st, const BloomMosseConfig *cfg) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (cfg) {
        st->cfg = *cfg;
        mosse_sanitize_config(&st->cfg);
    } else {
        mosse_default_config(&st->cfg);
    }

    for (uint32_t k = 0u; k < BLOOM_MOSSE_FFT_SIZE; ++k) {
        float ang = (2.0f * BLOOM_FT_PI * (float)k) / (float)BLOOM_MOSSE_FFT_SIZE;
        st->cos_tab[k] = cosf(ang);
        st->sin_tab[k] = sinf(ang);
    }

    float inv_2s2 = 1.0f / (2.0f * st->cfg.sigma * st->cfg.sigma);
    for (uint32_t y = 0u; y < BLOOM_MOSSE_FFT_SIZE; ++y) {
        float hy = 0.5f * (1.0f - cosf((2.0f * BLOOM_FT_PI * (float)y) / 63.0f));
        uint32_t dy_u = (y <= 32u) ? y : (BLOOM_MOSSE_FFT_SIZE - y);
        float dy = (float)dy_u;
        for (uint32_t x = 0u; x < BLOOM_MOSSE_FFT_SIZE; ++x) {
            float hx = 0.5f * (1.0f - cosf((2.0f * BLOOM_FT_PI * (float)x) / 63.0f));
            uint32_t dx_u = (x <= 32u) ? x : (BLOOM_MOSSE_FFT_SIZE - x);
            float dx = (float)dx_u;
            uint32_t idx = y * BLOOM_MOSSE_FFT_SIZE + x;
            st->hann2d[idx] = hx * hy;
            st->gauss_re[idx] = expf(-(dx * dx + dy * dy) * inv_2s2);
            st->gauss_im[idx] = 0.0f;
        }
    }
    mosse_fft2d_64(st, st->gauss_re, st->gauss_im, false);
}

static void mosse_extract_patch(BloomMosseState *st, const uint8_t *img, bool is_rgba,
                                uint32_t width, uint32_t height,
                                float cx, float cy, float patch_w, float patch_h,
                                float cos_r, float sin_r) {
    double sum = 0.0;
    for (uint32_t py = 0u; py < BLOOM_MOSSE_FFT_SIZE; ++py) {
        float v = (((float)py + 0.5f) / (float)BLOOM_MOSSE_FFT_SIZE - 0.5f) * patch_h;
        for (uint32_t px = 0u; px < BLOOM_MOSSE_FFT_SIZE; ++px) {
            float u = (((float)px + 0.5f) / (float)BLOOM_MOSSE_FFT_SIZE - 0.5f) * patch_w;
            float sx = cx + (u * cos_r - v * sin_r);
            float sy = cy + (u * sin_r + v * cos_r);
            float raw = is_rgba ? ft_sample_bilinear_rgba_luma(img, width, height, sx, sy)
                                : ft_sample_bilinear_u8(img, width, height, sx, sy);
            float val = sqrtf(raw + 1.0f);
            uint32_t idx = py * BLOOM_MOSSE_FFT_SIZE + px;
            st->work_re[idx] = val;
            st->work_im[idx] = 0.0f;
            sum += (double)val;
        }
    }

    float mean = (float)(sum / (double)BLOOM_MOSSE_FFT_PIX);
    double sq_sum = 0.0;
    for (uint32_t i = 0u; i < BLOOM_MOSSE_FFT_PIX; ++i) {
        float d = st->work_re[i] - mean;
        st->work_re[i] = d;
        sq_sum += (double)d * (double)d;
    }
    float norm = sqrtf((float)sq_sum) + 1e-5f;
    float inv_norm = 1.0f / norm;
    for (uint32_t i = 0u; i < BLOOM_MOSSE_FFT_PIX; ++i) {
        st->work_re[i] = (st->work_re[i] * inv_norm) * st->hann2d[i];
    }
}

static bool mosse_init_target_impl(BloomMosseState *st, const uint8_t *img, bool is_rgba,
                                   uint32_t width, uint32_t height,
                                   float cx, float cy, float w, float h) {
    if (!st || !img || width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM ||
        !isfinite((double)cx) || !isfinite((double)cy) ||
        !isfinite((double)w) || !isfinite((double)h) ||
        w < 4.0f || h < 4.0f) {
        return false;
    }

    st->cx = ft_clampf(cx, 0.0f, (float)(width - 1u));
    st->cy = ft_clampf(cy, 0.0f, (float)(height - 1u));
    st->w = ft_clampf(w, 4.0f, (float)width);
    st->h = ft_clampf(h, 4.0f, (float)height);
    st->vx = 0.0f;
    st->vy = 0.0f;
    st->frame_idx = 0u;

    float base_pw = ft_maxf(st->w * st->cfg.search_pad, 16.0f);
    float base_ph = ft_maxf(st->h * st->cfg.search_pad, 16.0f);

    memset(st->num_re, 0, sizeof(st->num_re));
    memset(st->num_im, 0, sizeof(st->num_im));
    memset(st->den, 0, sizeof(st->den));

    /* 5 deterministic small geometric perturbations for robust filter init */
    const float sc_jit[5] = {1.0f, 0.97f, 1.03f, 1.0f, 1.0f};
    const float ang_jit[5] = {0.0f, 0.0f, 0.0f, -0.035f, 0.035f};

    for (uint32_t k = 0u; k < 5u; ++k) {
        mosse_extract_patch(st, img, is_rgba, width, height,
                            st->cx, st->cy,
                            base_pw * sc_jit[k], base_ph * sc_jit[k],
                            cosf(ang_jit[k]), sinf(ang_jit[k]));
        mosse_fft2d_64(st, st->work_re, st->work_im, false);
        for (uint32_t i = 0u; i < BLOOM_MOSSE_FFT_PIX; ++i) {
            float fr = st->work_re[i];
            float fi = st->work_im[i];
            float gr = st->gauss_re[i];
            float gi = st->gauss_im[i];
            /* G * conj(F) */
            st->num_re[i] += gr * fr + gi * fi;
            st->num_im[i] += gi * fr - gr * fi;
            st->den[i] += fr * fr + fi * fi;
        }
    }
    const float inv_k = 1.0f / 5.0f;
    for (uint32_t i = 0u; i < BLOOM_MOSSE_FFT_PIX; ++i) {
        st->num_re[i] *= inv_k;
        st->num_im[i] *= inv_k;
        st->den[i] *= inv_k;
    }

    st->initialized = true;
    st->locked = true;
    st->last_psr = 10.0f;
    st->last_peak = 1.0f;
    return true;
}

static bool mosse_step_impl(BloomMosseState *st, const uint8_t *img, bool is_rgba,
                            uint32_t width, uint32_t height,
                            BloomMosseResult *out_res) {
    if (!st || !img || !st->initialized || width == 0u || height == 0u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return false;
    }

    float patch_w = ft_maxf(st->w * st->cfg.search_pad, 16.0f);
    float patch_h = ft_maxf(st->h * st->cfg.search_pad, 16.0f);

    mosse_extract_patch(st, img, is_rgba, width, height,
                        st->cx, st->cy, patch_w, patch_h, 1.0f, 0.0f);
    mosse_fft2d_64(st, st->work_re, st->work_im, false);

    float lam = st->cfg.reg_lambda;
    for (uint32_t i = 0u; i < BLOOM_MOSSE_FFT_PIX; ++i) {
        float fr = st->work_re[i];
        float fi = st->work_im[i];
        float inv_d = 1.0f / (st->den[i] + lam);
        float hr = st->num_re[i] * inv_d;
        float hi = st->num_im[i] * inv_d;
        st->work_re[i] = hr * fr - hi * fi;
        st->work_im[i] = hr * fi + hi * fr;
    }
    mosse_fft2d_64(st, st->work_re, st->work_im, true);

    /* Find correlation peak */
    uint32_t best_px = 0u;
    uint32_t best_py = 0u;
    float best_val = st->work_re[0];
    for (uint32_t y = 0u; y < BLOOM_MOSSE_FFT_SIZE; ++y) {
        uint32_t row = y * BLOOM_MOSSE_FFT_SIZE;
        for (uint32_t x = 0u; x < BLOOM_MOSSE_FFT_SIZE; ++x) {
            float v = st->work_re[row + x];
            st->resp[row + x] = v;
            if (v > best_val) {
                best_val = v;
                best_px = x;
                best_py = y;
            }
        }
    }

    /* Peak-to-Sidelobe Ratio excluding 9x9 neighborhood around peak (wrap mod 64) */
    double sl_sum = 0.0;
    double sl_sq = 0.0;
    uint32_t sl_cnt = 0u;
    for (uint32_t y = 0u; y < BLOOM_MOSSE_FFT_SIZE; ++y) {
        uint32_t dy = (y >= best_py) ? (y - best_py) : (best_py - y);
        if (dy > 32u) dy = 64u - dy;
        uint32_t row = y * BLOOM_MOSSE_FFT_SIZE;
        for (uint32_t x = 0u; x < BLOOM_MOSSE_FFT_SIZE; ++x) {
            uint32_t dx = (x >= best_px) ? (x - best_px) : (best_px - x);
            if (dx > 32u) dx = 64u - dx;
            if (dx <= 4u && dy <= 4u) continue;
            float v = st->resp[row + x];
            sl_sum += (double)v;
            sl_sq += (double)v * (double)v;
            sl_cnt++;
        }
    }
    float sl_mean = (sl_cnt > 0u) ? (float)(sl_sum / (double)sl_cnt) : 0.0f;
    float sl_var = (sl_cnt > 0u)
                       ? (float)(sl_sq / (double)sl_cnt - (double)sl_mean * (double)sl_mean)
                       : 0.0f;
    if (sl_var < 0.0f) sl_var = 0.0f;
    float sl_std = sqrtf(sl_var) + 1e-6f;
    float psr = (best_val - sl_mean) / sl_std;

    /* 3-point sub-pixel parabolic refinement around peak */
    uint32_t xm = (best_px + 63u) & 63u;
    uint32_t xp = (best_px + 1u) & 63u;
    uint32_t ym = (best_py + 63u) & 63u;
    uint32_t yp = (best_py + 1u) & 63u;

    float rxm = st->resp[best_py * 64u + xm];
    float rxp = st->resp[best_py * 64u + xp];
    float denom_x = 2.0f * (rxm - 2.0f * best_val + rxp);
    float sub_x = (denom_x < -1e-7f) ? ft_clampf((rxm - rxp) / denom_x, -0.5f, 0.5f) : 0.0f;

    float rym = st->resp[ym * 64u + best_px];
    float ryp = st->resp[yp * 64u + best_px];
    float denom_y = 2.0f * (rym - 2.0f * best_val + ryp);
    float sub_y = (denom_y < -1e-7f) ? ft_clampf((rym - ryp) / denom_y, -0.5f, 0.5f) : 0.0f;

    float dx_patch = ((best_px <= 32u) ? (float)best_px : (float)best_px - 64.0f) + sub_x;
    float dy_patch = ((best_py <= 32u) ? (float)best_py : (float)best_py - 64.0f) + sub_y;

    bool locked = (psr >= st->cfg.psr_thresh) && isfinite((double)psr);
    if (locked) {
        float dx_px = dx_patch * (patch_w / (float)BLOOM_MOSSE_FFT_SIZE);
        float dy_px = dy_patch * (patch_h / (float)BLOOM_MOSSE_FFT_SIZE);
        st->vx = dx_px;
        st->vy = dy_px;
        st->cx = ft_clampf(st->cx + dx_px, 0.0f, (float)(width - 1u));
        st->cy = ft_clampf(st->cy + dy_px, 0.0f, (float)(height - 1u));

        /* Online MOSSE filter update at refined target center */
        mosse_extract_patch(st, img, is_rgba, width, height,
                            st->cx, st->cy, patch_w, patch_h, 1.0f, 0.0f);
        mosse_fft2d_64(st, st->work_re, st->work_im, false);

        float eta = st->cfg.learning_rate;
        float keep = 1.0f - eta;
        for (uint32_t i = 0u; i < BLOOM_MOSSE_FFT_PIX; ++i) {
            float fr = st->work_re[i];
            float fi = st->work_im[i];
            float gr = st->gauss_re[i];
            float gi = st->gauss_im[i];
            float n_re = gr * fr + gi * fi;
            float n_im = gi * fr - gr * fi;
            float d_val = fr * fr + fi * fi;
            st->num_re[i] = keep * st->num_re[i] + eta * n_re;
            st->num_im[i] = keep * st->num_im[i] + eta * n_im;
            st->den[i] = keep * st->den[i] + eta * d_val;
        }
    }

    st->locked = locked;
    st->last_psr = psr;
    st->last_peak = best_val;
    st->frame_idx++;

    if (out_res) {
        out_res->locked = locked;
        out_res->cx = st->cx;
        out_res->cy = st->cy;
        out_res->w = st->w;
        out_res->h = st->h;
        out_res->vx = st->vx;
        out_res->vy = st->vy;
        out_res->gimbal_err_x = (st->cx - 0.5f * (float)width) / (0.5f * (float)width);
        out_res->gimbal_err_y = (st->cy - 0.5f * (float)height) / (0.5f * (float)height);
        out_res->psr = psr;
        out_res->peak_val = best_val;
    }
    return locked;
}

bool bloom_mosse_init_target_gray8(BloomMosseState *st, const uint8_t *gray,
                                   uint32_t width, uint32_t height,
                                   float cx, float cy, float w, float h) {
    return mosse_init_target_impl(st, gray, false, width, height, cx, cy, w, h);
}

bool bloom_mosse_init_target_rgba8(BloomMosseState *st, const uint8_t *rgba,
                                   uint32_t width, uint32_t height,
                                   float cx, float cy, float w, float h) {
    return mosse_init_target_impl(st, rgba, true, width, height, cx, cy, w, h);
}

bool bloom_mosse_step_gray8(BloomMosseState *st, const uint8_t *gray,
                            uint32_t width, uint32_t height,
                            BloomMosseResult *out_res) {
    return mosse_step_impl(st, gray, false, width, height, out_res);
}

bool bloom_mosse_step_rgba8(BloomMosseState *st, const uint8_t *rgba,
                            uint32_t width, uint32_t height,
                            BloomMosseResult *out_res) {
    return mosse_step_impl(st, rgba, true, width, height, out_res);
}

/* ============================================================================
 * 4. Camera Tamper / Defocus / Occlusion Health Monitor
 * ============================================================================ */

static void cam_health_default_config(BloomCamHealthConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->warmup_frames = 4u;
    cfg->ref_alpha = 0.005f;
    cfg->edge_grad_thresh = 24.0f;
    cfg->defocus_lap_ratio = 0.35f;
    cfg->occlusion_edge_ratio = 0.25f;
    cfg->min_luma_std = 10.0f;
    cfg->hist_shift_thresh = 0.45f;
    cfg->luma_shift_thresh = 45.0f;
    cfg->dark_luma_thresh = 14.0f;
    cfg->bright_luma_thresh = 242.0f;
}

static void cam_health_sanitize_config(BloomCamHealthConfig *cfg) {
    if (cfg->warmup_frames == 0u) cfg->warmup_frames = 4u;
    if (!(cfg->ref_alpha >= 0.0f && cfg->ref_alpha <= 0.5f)) cfg->ref_alpha = 0.005f;
    if (!(cfg->edge_grad_thresh >= 1.0f)) cfg->edge_grad_thresh = 24.0f;
    if (!(cfg->defocus_lap_ratio > 0.0f && cfg->defocus_lap_ratio <= 1.0f)) {
        cfg->defocus_lap_ratio = 0.35f;
    }
    if (!(cfg->occlusion_edge_ratio > 0.0f && cfg->occlusion_edge_ratio <= 1.0f)) {
        cfg->occlusion_edge_ratio = 0.25f;
    }
    if (!(cfg->min_luma_std >= 0.5f)) cfg->min_luma_std = 10.0f;
    if (!(cfg->hist_shift_thresh > 0.0f && cfg->hist_shift_thresh <= 1.0f)) {
        cfg->hist_shift_thresh = 0.45f;
    }
    if (!(cfg->luma_shift_thresh >= 1.0f)) cfg->luma_shift_thresh = 45.0f;
    if (!(cfg->dark_luma_thresh >= 0.0f)) cfg->dark_luma_thresh = 14.0f;
    if (!(cfg->bright_luma_thresh <= 255.0f && cfg->bright_luma_thresh > cfg->dark_luma_thresh)) {
        cfg->bright_luma_thresh = 242.0f;
    }
}

void bloom_cam_health_init(BloomCamHealthState *st, const BloomCamHealthConfig *cfg) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (cfg) {
        st->cfg = *cfg;
        cam_health_sanitize_config(&st->cfg);
    } else {
        cam_health_default_config(&st->cfg);
    }
}

void bloom_cam_health_reset_baseline(BloomCamHealthState *st) {
    if (!st) return;
    BloomCamHealthConfig saved = st->cfg;
    bloom_cam_health_init(st, &saved);
}

static inline uint8_t cam_read_luma(const uint8_t *buf, bool is_rgba,
                                    uint32_t width, uint32_t x, uint32_t y) {
    size_t idx = (size_t)y * (size_t)width + (size_t)x;
    if (!is_rgba) return buf[idx];
    size_t p = idx * 4u;
    return ft_rgba_luma(buf[p], buf[p + 1u], buf[p + 2u]);
}

static uint32_t cam_health_step_impl(BloomCamHealthState *st, const uint8_t *buf, bool is_rgba,
                                     uint32_t width, uint32_t height,
                                     BloomCamHealthReport *out_report) {
    if (!st || !buf || width < 3u || height < 3u ||
        width > BLOOM_FLOW_MAX_DIM || height > BLOOM_FLOW_MAX_DIM) {
        return 0u;
    }

    memset(st->cur_hist, 0, sizeof(st->cur_hist));

    uint32_t max_dim = (width > height) ? width : height;
    uint32_t stride = (max_dim <= 640u) ? 1u : ((max_dim + 639u) / 640u);

    double sum_y = 0.0;
    double sum_y2 = 0.0;
    double sum_lap = 0.0;
    double sum_lap2 = 0.0;
    double sum_edge = 0.0;
    uint32_t edge_hits = 0u;
    uint32_t cnt = 0u;

    for (uint32_t y = 1u; y + 1u < height; y += stride) {
        for (uint32_t x = 1u; x + 1u < width; x += stride) {
            int32_t p00 = (int32_t)cam_read_luma(buf, is_rgba, width, x - 1u, y - 1u);
            int32_t p10 = (int32_t)cam_read_luma(buf, is_rgba, width, x, y - 1u);
            int32_t p20 = (int32_t)cam_read_luma(buf, is_rgba, width, x + 1u, y - 1u);
            int32_t p01 = (int32_t)cam_read_luma(buf, is_rgba, width, x - 1u, y);
            int32_t p11 = (int32_t)cam_read_luma(buf, is_rgba, width, x, y);
            int32_t p21 = (int32_t)cam_read_luma(buf, is_rgba, width, x + 1u, y);
            int32_t p02 = (int32_t)cam_read_luma(buf, is_rgba, width, x - 1u, y + 1u);
            int32_t p12 = (int32_t)cam_read_luma(buf, is_rgba, width, x, y + 1u);
            int32_t p22 = (int32_t)cam_read_luma(buf, is_rgba, width, x + 1u, y + 1u);

            uint32_t bin = (uint32_t)p11 >> 3u;
            if (bin >= BLOOM_CAM_HEALTH_BINS) bin = BLOOM_CAM_HEALTH_BINS - 1u;
            st->cur_hist[bin]++;

            double fy = (double)p11;
            sum_y += fy;
            sum_y2 += fy * fy;

            int32_t lap = 4 * p11 - p10 - p12 - p01 - p21;
            double flap = (double)lap;
            sum_lap += flap;
            sum_lap2 += flap * flap;

            int32_t gx = (p20 + 2 * p21 + p22) - (p00 + 2 * p01 + p02);
            int32_t gy = (p02 + 2 * p12 + p22) - (p00 + 2 * p10 + p20);
            float grad = 0.25f * sqrtf((float)(gx * gx + gy * gy));
            sum_edge += (double)grad;
            if (grad >= st->cfg.edge_grad_thresh) {
                edge_hits++;
            }
            cnt++;
        }
    }

    if (cnt == 0u) return 0u;
    double inv_cnt = 1.0 / (double)cnt;
    float mean_luma = (float)(sum_y * inv_cnt);
    double var_luma = sum_y2 * inv_cnt - (double)mean_luma * (double)mean_luma;
    if (var_luma < 0.0) var_luma = 0.0;
    float luma_std = sqrtf((float)var_luma);

    double mean_lap = sum_lap * inv_cnt;
    double var_lap = sum_lap2 * inv_cnt - mean_lap * mean_lap;
    if (var_lap < 0.0) var_lap = 0.0;
    float lap_var = (float)var_lap;

    float mean_edge = (float)(sum_edge * inv_cnt);
    float edge_density = (float)((double)edge_hits * inv_cnt);

    float cur_norm_hist[BLOOM_CAM_HEALTH_BINS];
    for (uint32_t b = 0u; b < BLOOM_CAM_HEALTH_BINS; ++b) {
        cur_norm_hist[b] = (float)((double)st->cur_hist[b] * inv_cnt);
    }

    uint32_t flags = BLOOM_CAM_HEALTH_OK;
    float sharpness_ratio = 1.0f;
    float edge_ratio = 1.0f;
    float hist_shift = 0.0f;
    float luma_shift = 0.0f;

    if (st->frame_idx < st->cfg.warmup_frames) {
        float n_w = (float)(st->frame_idx + 1u);
        float w_new = 1.0f / n_w;
        float w_old = 1.0f - w_new;
        st->ref_lap_var = w_old * st->ref_lap_var + w_new * lap_var;
        st->ref_edge_density = w_old * st->ref_edge_density + w_new * edge_density;
        st->ref_mean_luma = w_old * st->ref_mean_luma + w_new * mean_luma;
        for (uint32_t b = 0u; b < BLOOM_CAM_HEALTH_BINS; ++b) {
            st->ref_hist[b] = w_old * st->ref_hist[b] + w_new * cur_norm_hist[b];
        }
        if (st->frame_idx + 1u == st->cfg.warmup_frames) {
            st->baseline_ready = true;
        }
    } else {
        st->baseline_ready = true;
        sharpness_ratio = (st->ref_lap_var > 1e-3f) ? (lap_var / st->ref_lap_var) : 1.0f;
        edge_ratio = (st->ref_edge_density > 1e-4f) ? (edge_density / st->ref_edge_density) : 1.0f;
        luma_shift = fabsf(mean_luma - st->ref_mean_luma);

        float l1 = 0.0f;
        for (uint32_t b = 0u; b < BLOOM_CAM_HEALTH_BINS; ++b) {
            l1 += fabsf(cur_norm_hist[b] - st->ref_hist[b]);
        }
        hist_shift = 0.5f * l1;

        if (mean_luma < st->cfg.dark_luma_thresh) {
            flags |= BLOOM_CAM_HEALTH_DARK;
        }
        if (mean_luma > st->cfg.bright_luma_thresh) {
            flags |= BLOOM_CAM_HEALTH_OVEREXPOSED;
        }
        if (st->ref_lap_var > 5.0f && sharpness_ratio < st->cfg.defocus_lap_ratio) {
            flags |= BLOOM_CAM_HEALTH_DEFOCUS;
        }
        if ((st->ref_edge_density > 0.005f && edge_ratio < st->cfg.occlusion_edge_ratio) ||
            luma_std < st->cfg.min_luma_std) {
            flags |= BLOOM_CAM_HEALTH_OCCLUSION;
        }
        if (hist_shift > st->cfg.hist_shift_thresh || luma_shift > st->cfg.luma_shift_thresh) {
            flags |= BLOOM_CAM_HEALTH_TAMPER;
        }

        if (flags == BLOOM_CAM_HEALTH_OK && st->cfg.ref_alpha > 0.0f) {
            float ra = st->cfg.ref_alpha;
            float rk = 1.0f - ra;
            st->ref_lap_var = rk * st->ref_lap_var + ra * lap_var;
            st->ref_edge_density = rk * st->ref_edge_density + ra * edge_density;
            st->ref_mean_luma = rk * st->ref_mean_luma + ra * mean_luma;
            for (uint32_t b = 0u; b < BLOOM_CAM_HEALTH_BINS; ++b) {
                st->ref_hist[b] = rk * st->ref_hist[b] + ra * cur_norm_hist[b];
            }
        }
    }

    float health_score = 1.0f;
    if (st->baseline_ready) {
        float s_sharp = ft_clampf(sharpness_ratio, 0.0f, 1.0f);
        float s_edge = ft_clampf(edge_ratio, 0.0f, 1.0f);
        float s_hist = ft_clampf(1.0f - hist_shift, 0.0f, 1.0f);
        health_score = 0.40f * s_sharp + 0.35f * s_edge + 0.25f * s_hist;
        if (flags != BLOOM_CAM_HEALTH_OK) {
            health_score = ft_minf(health_score, 0.65f);
        }
    }

    st->frame_idx++;
    if (out_report) {
        out_report->flags = flags;
        out_report->lap_var = lap_var;
        out_report->edge_density = edge_density;
        out_report->mean_edge = mean_edge;
        out_report->mean_luma = mean_luma;
        out_report->luma_std = luma_std;
        out_report->sharpness_ratio = sharpness_ratio;
        out_report->edge_ratio = edge_ratio;
        out_report->hist_shift = hist_shift;
        out_report->luma_shift = luma_shift;
        out_report->health_score = health_score;
    }
    return flags;
}

uint32_t bloom_cam_health_step_gray8(BloomCamHealthState *st, const uint8_t *gray,
                                     uint32_t width, uint32_t height,
                                     BloomCamHealthReport *out_report) {
    return cam_health_step_impl(st, gray, false, width, height, out_report);
}

uint32_t bloom_cam_health_step_rgba8(BloomCamHealthState *st, const uint8_t *rgba,
                                     uint32_t width, uint32_t height,
                                     BloomCamHealthReport *out_report) {
    return cam_health_step_impl(st, rgba, true, width, height, out_report);
}
