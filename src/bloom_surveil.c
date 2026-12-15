#include "bloom_surveil.h"

#include <math.h>
#include <string.h>

typedef struct {
    float    cx, cy;
    float    x0, y0, x1, y1;
    float    area;
    uint32_t pix_cnt;
    bool     used;
} SurvBlob;

static void surv_default_config(BloomSurvConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->fps = 30.0f;
    cfg->bg_alpha = 0.035f;
    cfg->fg_thresh = 28.0f;
    cfg->loiter_sec = 2.0f;
    cfg->abandon_sec = 3.5f;
    cfg->speed_hazard_thresh = 0.45f;
    cfg->max_coast_frames = 8u;
    cfg->min_blob_pixels = 24u;
    cfg->min_confirm_hits = 3u;
}

void bloom_surv_init(BloomSurvState *st, const BloomSurvConfig *cfg) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (cfg) {
        st->cfg = *cfg;
    } else {
        surv_default_config(&st->cfg);
    }
    if (st->cfg.fps < 1.0f) st->cfg.fps = 30.0f;
    if (st->cfg.bg_alpha <= 0.0f || st->cfg.bg_alpha > 0.5f) st->cfg.bg_alpha = 0.035f;
    if (st->cfg.fg_thresh < 6.0f) st->cfg.fg_thresh = 28.0f;
    if (st->cfg.loiter_sec <= 0.0f) st->cfg.loiter_sec = 2.0f;
    if (st->cfg.abandon_sec <= 0.0f) st->cfg.abandon_sec = 3.5f;
    if (st->cfg.speed_hazard_thresh <= 0.0f) st->cfg.speed_hazard_thresh = 0.45f;
    if (st->cfg.max_coast_frames == 0u) st->cfg.max_coast_frames = 8u;
    if (st->cfg.min_blob_pixels < 4u) st->cfg.min_blob_pixels = 24u;
    if (st->cfg.min_confirm_hits == 0u) st->cfg.min_confirm_hits = 3u;
    if (st->cfg.num_zones > BLOOM_SURV_MAX_ZONES) st->cfg.num_zones = BLOOM_SURV_MAX_ZONES;
    if (st->cfg.num_tripwires > BLOOM_SURV_MAX_TRIPWIRES) {
        st->cfg.num_tripwires = BLOOM_SURV_MAX_TRIPWIRES;
    }
    st->next_track_id = 1u;
    st->rng_state = 0x9E3779B9u;
}

static uint32_t surv_xorshift32(uint32_t *state) {
    uint32_t x = *state;
    if (x == 0u) x = 0x9E3779B9u;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *state = x;
    return x;
}

const char *bloom_surv_alert_str(BloomSurvAlertKind kind) {
    switch (kind) {
    case BLOOM_SURV_ALERT_NONE:              return "none";
    case BLOOM_SURV_ALERT_INTRUSION:         return "intrusion";
    case BLOOM_SURV_ALERT_TRIPWIRE_IN:       return "tripwireIn";
    case BLOOM_SURV_ALERT_TRIPWIRE_OUT:      return "tripwireOut";
    case BLOOM_SURV_ALERT_LOITERING:         return "loitering";
    case BLOOM_SURV_ALERT_ABANDONED_OBJ:     return "abandonedObj";
    case BLOOM_SURV_ALERT_HIGH_SPEED_HAZARD: return "highSpeedHazard";
    case BLOOM_SURV_ALERT_LOOMING_APPROACH:  return "loomingApproach";
    default:                                 return "unknown";
    }
}

static void surv_push_alert(BloomSurvState *st, uint32_t track_id, uint32_t obj_idx,
                            BloomSurvAlertKind kind, float x, float y, float speed) {
    st->total_alerts++;
    uint32_t slot = (st->num_alerts < BLOOM_SURV_MAX_ALERTS)
                        ? st->num_alerts++
                        : (st->total_alerts - 1u) % BLOOM_SURV_MAX_ALERTS;
    BloomSurvAlert *al = &st->alerts[slot];
    al->frame_idx = st->frame_idx;
    al->track_id = track_id;
    al->obj_idx = obj_idx;
    al->kind = kind;
    al->x = x;
    al->y = y;
    al->speed = speed;
}

static void surv_morph_open_close(BloomSurvState *st) {
    const uint32_t w = BLOOM_SURV_GRID_W;
    const uint32_t h = BLOOM_SURV_GRID_H;

    /* 3x3 Erosion: fg_mask -> fg_tmp (clears isolated speckle noise). */
    memset(st->fg_tmp, 0, sizeof(st->fg_tmp));
    for (uint32_t y = 1u; y + 1u < h; ++y) {
        for (uint32_t x = 1u; x + 1u < w; ++x) {
            uint32_t idx = y * w + x;
            if (!st->fg_mask[idx]) continue;
            uint32_t cnt = 0u;
            for (int32_t dy = -1; dy <= 1; ++dy) {
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    cnt += st->fg_mask[(uint32_t)((int32_t)y + dy) * w + (uint32_t)((int32_t)x + dx)]
                               ? 1u
                               : 0u;
                }
            }
            if (cnt >= 5u) st->fg_tmp[idx] = 1u;
        }
    }

    /* 3x3 Dilation: fg_tmp -> fg_mask (re-connects fragmented object bodies). */
    memset(st->fg_mask, 0, sizeof(st->fg_mask));
    for (uint32_t y = 1u; y + 1u < h; ++y) {
        for (uint32_t x = 1u; x + 1u < w; ++x) {
            uint32_t idx = y * w + x;
            uint8_t hit = 0u;
            for (int32_t dy = -1; dy <= 1 && !hit; ++dy) {
                for (int32_t dx = -1; dx <= 1; ++dx) {
                    if (st->fg_tmp[(uint32_t)((int32_t)y + dy) * w + (uint32_t)((int32_t)x + dx)]) {
                        hit = 1u;
                        break;
                    }
                }
            }
            st->fg_mask[idx] = hit;
        }
    }
}

static uint32_t surv_extract_blobs(BloomSurvState *st, SurvBlob out_blobs[BLOOM_SURV_MAX_BLOBS]) {
    const uint32_t w = BLOOM_SURV_GRID_W;
    const uint32_t h = BLOOM_SURV_GRID_H;
    const float inv_w = 1.0f / (float)w;
    const float inv_h = 1.0f / (float)h;
    const float inv_pix = 1.0f / (float)BLOOM_SURV_GRID_PIX;

    memset(st->labels, 0, sizeof(st->labels));
    uint32_t nblobs = 0u;
    uint16_t cur_label = 1u;

    for (uint32_t y = 1u; y + 1u < h; ++y) {
        for (uint32_t x = 1u; x + 1u < w; ++x) {
            uint32_t seed = y * w + x;
            if (!st->fg_mask[seed] || st->labels[seed] != 0u) continue;
            if (nblobs >= BLOOM_SURV_MAX_BLOBS) break;

            uint32_t q_head = 0u;
            uint32_t q_tail = 0u;
            st->labels[seed] = cur_label;
            st->bfs_q[q_tail++] = (uint16_t)seed;

            uint32_t cnt = 0u;
            uint32_t sum_x = 0u;
            uint32_t sum_y = 0u;
            uint32_t min_x = x, max_x = x, min_y = y, max_y = y;

            while (q_head < q_tail) {
                uint32_t u = (uint32_t)st->bfs_q[q_head++];
                uint32_t ux = u % w;
                uint32_t uy = u / w;
                cnt++;
                sum_x += ux;
                sum_y += uy;
                if (ux < min_x) min_x = ux;
                if (ux > max_x) max_x = ux;
                if (uy < min_y) min_y = uy;
                if (uy > max_y) max_y = uy;

                const uint32_t nb[4] = {
                    (ux > 0u) ? (u - 1u) : u,
                    (ux + 1u < w) ? (u + 1u) : u,
                    (uy > 0u) ? (u - w) : u,
                    (uy + 1u < h) ? (u + w) : u
                };
                for (uint32_t k = 0u; k < 4u; ++k) {
                    uint32_t v = nb[k];
                    if (st->fg_mask[v] && st->labels[v] == 0u && q_tail < BLOOM_SURV_GRID_PIX) {
                        st->labels[v] = cur_label;
                        st->bfs_q[q_tail++] = (uint16_t)v;
                    }
                }
            }

            if (cur_label < 65000u) cur_label++;
            if (cnt >= st->cfg.min_blob_pixels) {
                SurvBlob *b = &out_blobs[nblobs++];
                b->cx = ((float)sum_x / (float)cnt + 0.5f) * inv_w;
                b->cy = ((float)sum_y / (float)cnt + 0.5f) * inv_h;
                b->x0 = (float)min_x * inv_w;
                b->y0 = (float)min_y * inv_h;
                b->x1 = (float)(max_x + 1u) * inv_w;
                b->y1 = (float)(max_y + 1u) * inv_h;
                b->area = (float)cnt * inv_pix;
                b->pix_cnt = cnt;
                b->used = false;
            }
        }
    }
    return nblobs;
}

static float surv_box_iou(float ax0, float ay0, float ax1, float ay1,
                          float bx0, float by0, float bx1, float by1) {
    float ix0 = (ax0 > bx0) ? ax0 : bx0;
    float iy0 = (ay0 > by0) ? ay0 : by0;
    float ix1 = (ax1 < bx1) ? ax1 : bx1;
    float iy1 = (ay1 < by1) ? ay1 : by1;
    float iw = (ix1 > ix0) ? (ix1 - ix0) : 0.0f;
    float ih = (iy1 > iy0) ? (iy1 - iy0) : 0.0f;
    float inter = iw * ih;
    float area_a = (ax1 > ax0 && ay1 > ay0) ? ((ax1 - ax0) * (ay1 - ay0)) : 0.0f;
    float area_b = (bx1 > bx0 && by1 > by0) ? ((bx1 - bx0) * (by1 - by0)) : 0.0f;
    float uni = area_a + area_b - inter;
    return (uni > 1e-7f) ? (inter / uni) : 0.0f;
}

static void surv_push_trail(BloomSurvTrack *tr, float x, float y) {
    if (tr->trail_len < BLOOM_SURV_TRAIL_LEN) {
        tr->trail_x[tr->trail_len] = x;
        tr->trail_y[tr->trail_len] = y;
        tr->trail_len++;
    } else {
        for (uint32_t i = 1u; i < BLOOM_SURV_TRAIL_LEN; ++i) {
            tr->trail_x[i - 1u] = tr->trail_x[i];
            tr->trail_y[i - 1u] = tr->trail_y[i];
        }
        tr->trail_x[BLOOM_SURV_TRAIL_LEN - 1u] = x;
        tr->trail_y[BLOOM_SURV_TRAIL_LEN - 1u] = y;
    }
}

static int32_t surv_segment_cross_dir(float px, float py, float cx, float cy,
                                      float wx0, float wy0, float wx1, float wy1) {
    float dx = wx1 - wx0;
    float dy = wy1 - wy0;
    float len2 = dx * dx + dy * dy;
    if (len2 < 1e-8f) return 0;

    float cross_prev = dx * (py - wy0) - dy * (px - wx0);
    float cross_curr = dx * (cy - wy0) - dy * (cx - wx0);
    if ((cross_prev < 0.0f && cross_curr < 0.0f) ||
        (cross_prev > 0.0f && cross_curr > 0.0f)) {
        return 0;
    }
    if (fabsf(cross_curr - cross_prev) < 1e-6f) return 0;

    /* Check intersection projection parameter along wire lies within [0, 1] with slight slack. */
    float den = (cx - px) * dy - (cy - py) * dx;
    if (fabsf(den) < 1e-7f) return 0;
    float u = ((cx - px) * (wy0 - py) - (cy - py) * (wx0 - px)) / (-den);
    /* Recompute clean projection on segment via closest fraction */
    float mid_x = 0.5f * (px + cx);
    float mid_y = 0.5f * (py + cy);
    float t_proj = ((mid_x - wx0) * dx + (mid_y - wy0) * dy) / len2;
    (void)u;
    if (t_proj < -0.05f || t_proj > 1.05f) return 0;
    return (cross_prev <= 0.0f && cross_curr > 0.0f) ? +1 : -1;
}

static void surv_downsample_ycbcr(BloomSurvState *st, const uint8_t *rgba,
                                  uint32_t width, uint32_t height) {
    if (!st || !rgba || width == 0u || height == 0u ||
        width > 8192u || height > 8192u) {
        return;
    }

    const uint32_t gw = BLOOM_SURV_GRID_W;
    const uint32_t gh = BLOOM_SURV_GRID_H;

    /* 2x2 area-averaged downsample to BT.601 full-range YCbCr on 160x120 grid. */
    for (uint32_t gy = 0u; gy < gh; ++gy) {
        if (width == 0u || height == 0u || width > 8192u || height > 8192u) break;
        uint32_t sy0 = (gy * height + (height >> 1u)) / gh;
        if (sy0 >= height) sy0 = height - 1u;
        uint32_t sy1 = (sy0 + 1u < height) ? (sy0 + 1u) : sy0;
        const uint8_t *r0 = rgba + ((size_t)sy0 * (size_t)width * 4u);
        const uint8_t *r1 = rgba + ((size_t)sy1 * (size_t)width * 4u);
        for (uint32_t gx = 0u; gx < gw; ++gx) {
            if (width == 0u || height == 0u || width > 8192u || height > 8192u) break;
            uint32_t sx0 = (gx * width + (width >> 1u)) / gw;
            if (sx0 >= width) sx0 = width - 1u;
            uint32_t sx1 = (sx0 + 1u < width) ? (sx0 + 1u) : sx0;
            const uint8_t *p00 = r0 + ((size_t)sx0 * 4u);
            const uint8_t *p01 = r0 + ((size_t)sx1 * 4u);
            const uint8_t *p10 = r1 + ((size_t)sx0 * 4u);
            const uint8_t *p11 = r1 + ((size_t)sx1 * 4u);

            int32_t r_avg = ((int32_t)p00[0] + (int32_t)p01[0] + (int32_t)p10[0] + (int32_t)p11[0] + 2) >> 2;
            int32_t g_avg = ((int32_t)p00[1] + (int32_t)p01[1] + (int32_t)p10[1] + (int32_t)p11[1] + 2) >> 2;
            int32_t b_avg = ((int32_t)p00[2] + (int32_t)p01[2] + (int32_t)p10[2] + (int32_t)p11[2] + 2) >> 2;

            uint32_t y_u = (uint32_t)(77 * r_avg + 150 * g_avg + 29 * b_avg + 128) >> 8u;
            if (y_u > 255u) y_u = 255u;
            /* Bias by +32768 before >> 8 so numerator stays strictly non-negative. */
            uint32_t cb_u = (uint32_t)(-43 * r_avg - 85 * g_avg + 128 * b_avg + 128 + 32768) >> 8u;
            if (cb_u > 255u) cb_u = 255u;
            uint32_t cr_u = (uint32_t)(128 * r_avg - 107 * g_avg - 21 * b_avg + 128 + 32768) >> 8u;
            if (cr_u > 255u) cr_u = 255u;

            uint32_t gi = gy * gw + gx;
            st->fg_tmp[gi] = (uint8_t)y_u;
            st->cb_tmp[gi] = (uint8_t)cb_u;
            st->cr_tmp[gi] = (uint8_t)cr_u;
        }
    }

    /* 3x3 binomial spatial filter to suppress compression/chroma block noise. */
    for (uint32_t gy = 0u; gy < gh; ++gy) {
        uint32_t ym = (gy > 0u) ? (gy - 1u) : 0u;
        uint32_t yp = (gy + 1u < gh) ? (gy + 1u) : (gh - 1u);
        for (uint32_t gx = 0u; gx < gw; ++gx) {
            uint32_t xm = (gx > 0u) ? (gx - 1u) : 0u;
            uint32_t xp = (gx + 1u < gw) ? (gx + 1u) : (gw - 1u);
            uint32_t i00 = ym * gw + xm, i01 = ym * gw + gx, i02 = ym * gw + xp;
            uint32_t i10 = gy * gw + xm, i11 = gy * gw + gx, i12 = gy * gw + xp;
            uint32_t i20 = yp * gw + xm, i21 = yp * gw + gx, i22 = yp * gw + xp;

            uint32_t ay =
                (uint32_t)st->fg_tmp[i00] + 2u * (uint32_t)st->fg_tmp[i01] + (uint32_t)st->fg_tmp[i02] +
                2u * (uint32_t)st->fg_tmp[i10] + 4u * (uint32_t)st->fg_tmp[i11] + 2u * (uint32_t)st->fg_tmp[i12] +
                (uint32_t)st->fg_tmp[i20] + 2u * (uint32_t)st->fg_tmp[i21] + (uint32_t)st->fg_tmp[i22];
            uint32_t acb =
                (uint32_t)st->cb_tmp[i00] + 2u * (uint32_t)st->cb_tmp[i01] + (uint32_t)st->cb_tmp[i02] +
                2u * (uint32_t)st->cb_tmp[i10] + 4u * (uint32_t)st->cb_tmp[i11] + 2u * (uint32_t)st->cb_tmp[i12] +
                (uint32_t)st->cb_tmp[i20] + 2u * (uint32_t)st->cb_tmp[i21] + (uint32_t)st->cb_tmp[i22];
            uint32_t acr =
                (uint32_t)st->cr_tmp[i00] + 2u * (uint32_t)st->cr_tmp[i01] + (uint32_t)st->cr_tmp[i02] +
                2u * (uint32_t)st->cr_tmp[i10] + 4u * (uint32_t)st->cr_tmp[i11] + 2u * (uint32_t)st->cr_tmp[i12] +
                (uint32_t)st->cr_tmp[i20] + 2u * (uint32_t)st->cr_tmp[i21] + (uint32_t)st->cr_tmp[i22];

            uint8_t ysm = (uint8_t)((ay + 8u) >> 4u);
            uint8_t cbsm = (uint8_t)((acb + 8u) >> 4u);
            uint8_t crsm = (uint8_t)((acr + 8u) >> 4u);

            if (st->frame_idx > 0u) {
                int32_t dy = (int32_t)ysm - (int32_t)st->luma_cur[i11];
                int32_t dcb = (int32_t)cbsm - (int32_t)st->cb_cur[i11];
                int32_t dcr = (int32_t)crsm - (int32_t)st->cr_cur[i11];
                if (dy < 0) dy = -dy;
                if (dcb < 0) dcb = -dcb;
                if (dcr < 0) dcr = -dcr;
                if (dy <= 6 && dcb <= 6 && dcr <= 6) {
                    if (st->fg_static_cnt[i11] < 255u) st->fg_static_cnt[i11]++;
                } else {
                    st->fg_static_cnt[i11] = 0u;
                }
            } else {
                st->fg_static_cnt[i11] = 0u;
            }

            st->luma_cur[i11] = ysm;
            st->cb_cur[i11] = cbsm;
            st->cr_cur[i11] = crsm;
        }
    }
}

static void surv_vibe_init_frame0(BloomSurvState *st) {
    const uint32_t gw = BLOOM_SURV_GRID_W;
    const uint32_t gh = BLOOM_SURV_GRID_H;

    for (uint32_t gy = 0u; gy < gh; ++gy) {
        for (uint32_t gx = 0u; gx < gw; ++gx) {
            uint32_t gi = gy * gw + gx;
            uint8_t *dst = st->bg_samples + ((size_t)gi * BLOOM_SURV_VIBE_K * 3u);
            dst[0] = st->luma_cur[gi];
            dst[1] = st->cb_cur[gi];
            dst[2] = st->cr_cur[gi];

            for (uint32_t k = 1u; k < BLOOM_SURV_VIBE_K; ++k) {
                uint32_t r = surv_xorshift32(&st->rng_state);
                uint32_t rx = r % 5u;
                uint32_t ry = (r >> 4u) % 5u;
                uint32_t nx = (gx + rx >= 2u) ? (gx + rx - 2u) : 0u;
                if (nx >= gw) nx = gw - 1u;
                uint32_t ny = (gy + ry >= 2u) ? (gy + ry - 2u) : 0u;
                if (ny >= gh) ny = gh - 1u;
                uint32_t nbi = ny * gw + nx;
                dst[k * 3u + 0u] = st->luma_cur[nbi];
                dst[k * 3u + 1u] = st->cb_cur[nbi];
                dst[k * 3u + 2u] = st->cr_cur[nbi];
            }
            st->fg_mask[gi] = 0u;
            st->fg_static_cnt[gi] = 0u;
        }
    }
}

static void surv_vibe_seed_pair(BloomSurvState *st, uint32_t gi, uint32_t nbi) {
    uint8_t *dst = st->bg_samples + ((size_t)gi * BLOOM_SURV_VIBE_K * 3u);
    uint32_t r = surv_xorshift32(&st->rng_state);
    uint32_t k0 = r & 7u;
    uint32_t k1 = (r + 3u) & 7u;
    uint32_t k2 = (r + 5u) & 7u;
    uint32_t k3 = (r + 7u) & 7u;
    dst[k0 * 3u + 0u] = st->luma_cur[gi];
    dst[k0 * 3u + 1u] = st->cb_cur[gi];
    dst[k0 * 3u + 2u] = st->cr_cur[gi];
    dst[k1 * 3u + 0u] = st->luma_cur[gi];
    dst[k1 * 3u + 1u] = st->cb_cur[gi];
    dst[k1 * 3u + 2u] = st->cr_cur[gi];
    dst[k2 * 3u + 0u] = st->luma_cur[nbi];
    dst[k2 * 3u + 1u] = st->cb_cur[nbi];
    dst[k2 * 3u + 2u] = st->cr_cur[nbi];
    dst[k3 * 3u + 0u] = st->luma_cur[nbi];
    dst[k3 * 3u + 1u] = st->cb_cur[nbi];
    dst[k3 * 3u + 2u] = st->cr_cur[nbi];
}

static bool surv_vibe_match_neighbor(const BloomSurvState *st, uint32_t gi, uint32_t nbi) {
    if (st->fg_mask[nbi] != 0u) return false;
    int32_t dy = (int32_t)st->luma_cur[gi] - (int32_t)st->luma_cur[nbi];
    int32_t dcb = (int32_t)st->cb_cur[gi] - (int32_t)st->cb_cur[nbi];
    int32_t dcr = (int32_t)st->cr_cur[gi] - (int32_t)st->cr_cur[nbi];
    if (dy < 0) dy = -dy;
    if (dcb < 0) dcb = -dcb;
    if (dcr < 0) dcr = -dcr;
    return (dy <= 8 && dcb <= 6 && dcr <= 6);
}

static void surv_vibe_update_and_shadow(BloomSurvState *st) {
    const uint32_t gw = BLOOM_SURV_GRID_W;
    const uint32_t gh = BLOOM_SURV_GRID_H;

    int32_t r_y = (int32_t)st->cfg.fg_thresh;
    if (r_y < 6) r_y = 28;
    if (r_y > 255) r_y = 255;
    int32_t r_c = (r_y * 65) / 100;
    if (r_c < 16) r_c = 16;

    uint32_t fg_cnt = 0u;
    for (uint32_t i = 0u; i < BLOOM_SURV_GRID_PIX; ++i) {
        const uint8_t *smp = st->bg_samples + ((size_t)i * BLOOM_SURV_VIBE_K * 3u);
        uint8_t yc = st->luma_cur[i];
        uint8_t cbc = st->cb_cur[i];
        uint8_t crc = st->cr_cur[i];

        uint32_t matches = 0u;
        uint32_t sum_y = 0u;
        uint32_t sum_cb = 0u;
        uint32_t sum_cr = 0u;

        for (uint32_t k = 0u; k < BLOOM_SURV_VIBE_K; ++k) {
            uint8_t sy = smp[k * 3u + 0u];
            uint8_t scb = smp[k * 3u + 1u];
            uint8_t scr = smp[k * 3u + 2u];
            sum_y += (uint32_t)sy;
            sum_cb += (uint32_t)scb;
            sum_cr += (uint32_t)scr;

            int32_t dy = (int32_t)yc - (int32_t)sy;
            int32_t dcb = (int32_t)cbc - (int32_t)scb;
            int32_t dcr = (int32_t)crc - (int32_t)scr;
            if (dy < 0) dy = -dy;
            if (dcb < 0) dcb = -dcb;
            if (dcr < 0) dcr = -dcr;
            if (dy <= r_y && dcb <= r_c && dcr <= r_c) {
                matches++;
            }
        }

        if (matches >= 2u) {
            st->fg_mask[i] = 0u;
            st->fg_static_cnt[i] = 0u;
        } else {
            float y_bg = (float)sum_y * 0.125f;
            float cb_bg = (float)sum_cb * 0.125f;
            float cr_bg = (float)sum_cr * 0.125f;
            bool is_shadow = false;
            if (y_bg >= 12.0f) {
                float ratio = (float)yc / y_bg;
                float dcb_f = fabsf((float)cbc - cb_bg);
                float dcr_f = fabsf((float)crc - cr_bg);
                if (ratio >= 0.55f && ratio <= 0.95f && dcb_f <= 12.0f && dcr_f <= 12.0f) {
                    is_shadow = true;
                }
            }
            if (is_shadow) {
                /* 2u marks suppressed cast shadow so it does not pollute bg_samples. */
                st->fg_mask[i] = 2u;
                st->fg_static_cnt[i] = 0u;
            } else {
                st->fg_mask[i] = 1u;
                fg_cnt++;
            }
        }
    }

    /* Global camera pan / illumination jump: re-lock quickly without full-frame alarm. */
    if (st->frame_idx > 2u && fg_cnt > (BLOOM_SURV_GRID_PIX * 55u) / 100u) {
        for (uint32_t i = 0u; i < BLOOM_SURV_GRID_PIX; ++i) {
            uint8_t *smp = st->bg_samples + ((size_t)i * BLOOM_SURV_VIBE_K * 3u);
            uint32_t r = surv_xorshift32(&st->rng_state);
            uint32_t k0 = r & 7u;
            uint32_t k1 = (r >> 3u) & 7u;
            smp[k0 * 3u + 0u] = st->luma_cur[i];
            smp[k0 * 3u + 1u] = st->cb_cur[i];
            smp[k0 * 3u + 2u] = st->cr_cur[i];
            smp[k1 * 3u + 0u] = st->luma_cur[i];
            smp[k1 * 3u + 1u] = st->cb_cur[i];
            smp[k1 * 3u + 2u] = st->cr_cur[i];
            st->fg_mask[i] = 0u;
            st->fg_static_cnt[i] = 0u;
        }
        return;
    }

    /* Warm-up ghost dissipation (frames 1..16): propagate adjacent continuous background. */
    if (st->frame_idx >= 1u && st->frame_idx <= 16u) {
        for (uint32_t pass = 0u; pass < 2u; ++pass) {
            for (uint32_t gy = 0u; gy < gh; ++gy) {
                for (uint32_t gx = 0u; gx < gw; ++gx) {
                    uint32_t gi = gy * gw + gx;
                    if (st->fg_mask[gi] != 1u) continue;
                    uint32_t hit_nb = gi;
                    if (gx > 0u && surv_vibe_match_neighbor(st, gi, gi - 1u)) hit_nb = gi - 1u;
                    else if (gx + 1u < gw && surv_vibe_match_neighbor(st, gi, gi + 1u)) hit_nb = gi + 1u;
                    else if (gy > 0u && surv_vibe_match_neighbor(st, gi, gi - gw)) hit_nb = gi - gw;
                    else if (gy + 1u < gh && surv_vibe_match_neighbor(st, gi, gi + gw)) hit_nb = gi + gw;
                    if (hit_nb != gi) {
                        st->fg_mask[gi] = 0u;
                        if (st->fg_static_cnt[gi] >= 5u) {
                            surv_vibe_seed_pair(st, gi, hit_nb);
                            st->fg_static_cnt[gi] = 0u;
                        }
                    }
                }
            }
            for (uint32_t gy_rev = gh; gy_rev > 0u; --gy_rev) {
                uint32_t gy = gy_rev - 1u;
                for (uint32_t gx_rev = gw; gx_rev > 0u; --gx_rev) {
                    uint32_t gx = gx_rev - 1u;
                    uint32_t gi = gy * gw + gx;
                    if (st->fg_mask[gi] != 1u) continue;
                    uint32_t hit_nb = gi;
                    if (gx + 1u < gw && surv_vibe_match_neighbor(st, gi, gi + 1u)) hit_nb = gi + 1u;
                    else if (gx > 0u && surv_vibe_match_neighbor(st, gi, gi - 1u)) hit_nb = gi - 1u;
                    else if (gy + 1u < gh && surv_vibe_match_neighbor(st, gi, gi + gw)) hit_nb = gi + gw;
                    else if (gy > 0u && surv_vibe_match_neighbor(st, gi, gi - gw)) hit_nb = gi - gw;
                    if (hit_nb != gi) {
                        st->fg_mask[gi] = 0u;
                        if (st->fg_static_cnt[gi] >= 5u) {
                            surv_vibe_seed_pair(st, gi, hit_nb);
                            st->fg_static_cnt[gi] = 0u;
                        }
                    }
                }
            }
        }
    }

    /* Warm-up isolated-color static ghost fallback (frames <= 20). */
    if (st->frame_idx <= 20u) {
        for (uint32_t i = 0u; i < BLOOM_SURV_GRID_PIX; ++i) {
            if (st->fg_mask[i] == 1u && st->fg_static_cnt[i] >= 10u) {
                uint8_t *smp = st->bg_samples + ((size_t)i * BLOOM_SURV_VIBE_K * 3u);
                uint32_t k = surv_xorshift32(&st->rng_state) & 7u;
                smp[k * 3u + 0u] = st->luma_cur[i];
                smp[k * 3u + 1u] = st->cb_cur[i];
                smp[k * 3u + 2u] = st->cr_cur[i];
            }
        }
    }

    /* Conservative stochastic ViBe update (1/16) + 4-neighbor spatial diffusion. */
    const uint32_t sub_mask = 15u;
    for (uint32_t gy = 0u; gy < gh; ++gy) {
        for (uint32_t gx = 0u; gx < gw; ++gx) {
            uint32_t gi = gy * gw + gx;
            if (st->fg_mask[gi] != 0u) continue;

            uint8_t yc = st->luma_cur[gi];
            uint8_t cbc = st->cb_cur[gi];
            uint8_t crc = st->cr_cur[gi];

            uint32_t r = surv_xorshift32(&st->rng_state);
            if ((r & sub_mask) == 0u) {
                uint32_t k = (r >> 4u) & 7u;
                uint8_t *smp = st->bg_samples + ((size_t)gi * BLOOM_SURV_VIBE_K * 3u);
                smp[k * 3u + 0u] = yc;
                smp[k * 3u + 1u] = cbc;
                smp[k * 3u + 2u] = crc;
            }

            uint32_t r2 = surv_xorshift32(&st->rng_state);
            if ((r2 & sub_mask) == 0u) {
                uint32_t dir = (r2 >> 4u) & 3u;
                uint32_t nbx = gx;
                uint32_t nby = gy;
                if (dir == 0u && gx > 0u) nbx = gx - 1u;
                else if (dir == 1u && gx + 1u < gw) nbx = gx + 1u;
                else if (dir == 2u && gy > 0u) nby = gy - 1u;
                else if (dir == 3u && gy + 1u < gh) nby = gy + 1u;
                uint32_t nbi = nby * gw + nbx;
                uint32_t k2 = (r2 >> 6u) & 7u;
                uint8_t *nsmp = st->bg_samples + ((size_t)nbi * BLOOM_SURV_VIBE_K * 3u);
                nsmp[k2 * 3u + 0u] = yc;
                nsmp[k2 * 3u + 1u] = cbc;
                nsmp[k2 * 3u + 2u] = crc;
            }
        }
    }

    for (uint32_t i = 0u; i < BLOOM_SURV_GRID_PIX; ++i) {
        if (st->fg_mask[i] == 2u) st->fg_mask[i] = 0u;
    }
}

uint32_t bloom_surv_step_rgba8(BloomSurvState *st, const uint8_t *rgba,
                               uint32_t width, uint32_t height) {
    if (!st || !rgba || width == 0u || height == 0u ||
        width > 8192u || height > 8192u) {
        return 0u;
    }

    /* 1. 2x2 downsample + 3x3 binomial filter -> YCbCr, then K=8 ViBe + cast-shadow check. */
    surv_downsample_ycbcr(st, rgba, width, height);

    if (st->frame_idx == 0u) {
        surv_vibe_init_frame0(st);
        st->frame_idx = 1u;
        return 0u;
    }

    surv_vibe_update_and_shadow(st);

    /* 2. Morphological open+close & connected-component blob extraction. */
    surv_morph_open_close(st);
    SurvBlob blobs[BLOOM_SURV_MAX_BLOBS];
    uint32_t nblobs = surv_extract_blobs(st, blobs);

    /* 3. Kalman prediction step on all active tracks. */
    for (uint32_t t = 0u; t < BLOOM_SURV_MAX_TRACKS; ++t) {
        BloomSurvTrack *tr = &st->tracks[t];
        if (!tr->active) continue;
        tr->prev_cx = tr->cx;
        tr->prev_cy = tr->cy;
        tr->cx += tr->vx;
        tr->cy += tr->vy;
        if (tr->cx < 0.0f) tr->cx = 0.0f;
        if (tr->cx > 1.0f) tr->cx = 1.0f;
        if (tr->cy < 0.0f) tr->cy = 0.0f;
        if (tr->cy > 1.0f) tr->cy = 1.0f;
        tr->age_frames++;
    }

    /* 4. Optimal greedy association between active tracks & extracted blobs. */
    bool track_matched[BLOOM_SURV_MAX_TRACKS];
    memset(track_matched, 0, sizeof(track_matched));

    while (true) {
        int32_t best_t = -1;
        int32_t best_b = -1;
        float best_cost = 1e9f;

        for (uint32_t t = 0u; t < BLOOM_SURV_MAX_TRACKS; ++t) {
            if (!st->tracks[t].active || track_matched[t]) continue;
            const BloomSurvTrack *tr = &st->tracks[t];
            float tx0 = tr->cx - 0.5f * tr->w;
            float ty0 = tr->cy - 0.5f * tr->h;
            float tx1 = tr->cx + 0.5f * tr->w;
            float ty1 = tr->cy + 0.5f * tr->h;

            for (uint32_t b = 0u; b < nblobs; ++b) {
                if (blobs[b].used) continue;
                float dx = blobs[b].cx - tr->cx;
                float dy = blobs[b].cy - tr->cy;
                float dist = sqrtf(dx * dx + dy * dy);
                float iou = surv_box_iou(tx0, ty0, tx1, ty1,
                                         blobs[b].x0, blobs[b].y0, blobs[b].x1, blobs[b].y1);
                float max_dist = tr->confirmed ? 0.22f : 0.12f;
                if (dist > max_dist && iou < 0.08f) continue;

                /* Prefer high IoU & close predicted centroid; bias toward longer-lived tracks. */
                float cost = dist - 0.35f * iou;
                if (tr->occluded) cost += 0.01f * (float)tr->missed_frames;
                if (cost < best_cost) {
                    best_cost = cost;
                    best_t = (int32_t)t;
                    best_b = (int32_t)b;
                }
            }
        }

        if (best_t < 0 || best_b < 0) break;

        BloomSurvTrack *tr = &st->tracks[(uint32_t)best_t];
        const SurvBlob *bl = &blobs[(uint32_t)best_b];
        track_matched[(uint32_t)best_t] = true;
        blobs[(uint32_t)best_b].used = true;

        float res_x = bl->cx - tr->cx;
        float res_y = bl->cy - tr->cy;
        tr->cx += 0.55f * res_x;
        tr->cy += 0.55f * res_y;
        tr->vx = 0.65f * tr->vx + 0.35f * (bl->cx - tr->prev_cx);
        tr->vy = 0.65f * tr->vy + 0.35f * (bl->cy - tr->prev_cy);
        float bw = bl->x1 - bl->x0;
        float bh = bl->y1 - bl->y0;
        tr->w = 0.55f * tr->w + 0.45f * bw;
        tr->h = 0.55f * tr->h + 0.45f * bh;
        float d_area = bl->area - tr->area;
        tr->area_rate = 0.60f * tr->area_rate + 0.40f * d_area;
        tr->area = 0.60f * tr->area + 0.40f * bl->area;
        tr->hits++;
        tr->missed_frames = 0u;
        tr->occluded = false;
        if (tr->hits >= st->cfg.min_confirm_hits) tr->confirmed = true;
        surv_push_trail(tr, tr->cx, tr->cy);
    }

    /* 5. B4_BOT coasting for unmatched confirmed tracks; immediately drop 1-hit tentative noise. */
    for (uint32_t t = 0u; t < BLOOM_SURV_MAX_TRACKS; ++t) {
        BloomSurvTrack *tr = &st->tracks[t];
        if (!tr->active || track_matched[t]) continue;
        if (!tr->confirmed) {
            tr->active = false;
            tr->occluded = false;
            continue;
        }
        tr->missed_frames++;
        tr->occluded = true;
        /* Slightly damp velocity during blind coasting. */
        tr->vx *= 0.92f;
        tr->vy *= 0.92f;
        if (tr->missed_frames > st->cfg.max_coast_frames) {
            tr->active = false;
            tr->occluded = false;
        }
    }

    /* 6. Spawn tentative tracks for unmatched blobs. */
    for (uint32_t b = 0u; b < nblobs; ++b) {
        if (blobs[b].used) continue;
        int32_t free_slot = -1;
        for (uint32_t t = 0u; t < BLOOM_SURV_MAX_TRACKS; ++t) {
            if (!st->tracks[t].active) {
                free_slot = (int32_t)t;
                break;
            }
        }
        if (free_slot < 0) break;
        BloomSurvTrack *tr = &st->tracks[(uint32_t)free_slot];
        memset(tr, 0, sizeof(*tr));
        tr->active = true;
        tr->occluded = false;
        tr->confirmed = (1u >= st->cfg.min_confirm_hits);
        tr->track_id = st->next_track_id++;
        tr->age_frames = 1u;
        tr->hits = 1u;
        tr->cx = blobs[b].cx;
        tr->cy = blobs[b].cy;
        tr->prev_cx = blobs[b].cx;
        tr->prev_cy = blobs[b].cy;
        tr->w = blobs[b].x1 - blobs[b].x0;
        tr->h = blobs[b].y1 - blobs[b].y0;
        tr->area = blobs[b].area;
        surv_push_trail(tr, tr->cx, tr->cy);
    }

    /* 7. Evaluate tactical perimeter, tripwire, loitering, abandoned & high-speed alerts. */
    uint32_t active_cnt = 0u;
    uint32_t frame_mask = 0u;
    for (uint32_t t = 0u; t < BLOOM_SURV_MAX_TRACKS; ++t) {
        BloomSurvTrack *tr = &st->tracks[t];
        if (!tr->active) continue;
        tr->alert_mask = 0u;
        if (!tr->confirmed) continue;
        active_cnt++;

        float speed_frame = sqrtf(tr->vx * tr->vx + tr->vy * tr->vy);
        float speed_sec = speed_frame * st->cfg.fps;
        if (speed_frame < 0.0035f) {
            tr->low_speed_frames++;
        } else {
            tr->low_speed_frames = 0u;
        }

        if (!tr->occluded) {
            /* Tripwires */
            for (uint32_t tw = 0u; tw < st->cfg.num_tripwires; ++tw) {
                BloomSurvTripwire *wire = &st->cfg.tripwires[tw];
                int32_t dir = surv_segment_cross_dir(tr->prev_cx, tr->prev_cy, tr->cx, tr->cy,
                                                     wire->x0, wire->y0, wire->x1, wire->y1);
                if (dir > 0) {
                    wire->count_in++;
                    st->total_in++;
                    tr->alert_mask |= BLOOM_SURV_ALERT_BIT_TRIPWIRE_IN;
                    surv_push_alert(st, tr->track_id, tw, BLOOM_SURV_ALERT_TRIPWIRE_IN,
                                    tr->cx, tr->cy, speed_sec);
                } else if (dir < 0) {
                    wire->count_out++;
                    st->total_out++;
                    tr->alert_mask |= BLOOM_SURV_ALERT_BIT_TRIPWIRE_OUT;
                    surv_push_alert(st, tr->track_id, tw, BLOOM_SURV_ALERT_TRIPWIRE_OUT,
                                    tr->cx, tr->cy, speed_sec);
                }
            }

            /* Restricted zones: intrusion + loitering + abandoned object */
            bool in_any_zone = false;
            for (uint32_t z = 0u; z < st->cfg.num_zones; ++z) {
                const BloomSurvZone *zn = &st->cfg.zones[z];
                if (tr->cx >= zn->x0 && tr->cx <= zn->x1 &&
                    tr->cy >= zn->y0 && tr->cy <= zn->y1) {
                    in_any_zone = true;
                    tr->dwell_frames++;
                    if ((tr->alert_mask & BLOOM_SURV_ALERT_BIT_INTRUSION) == 0u) {
                        tr->alert_mask |= BLOOM_SURV_ALERT_BIT_INTRUSION;
                        surv_push_alert(st, tr->track_id, z, BLOOM_SURV_ALERT_INTRUSION,
                                        tr->cx, tr->cy, speed_sec);
                    }
                    uint32_t loiter_frames = (uint32_t)(st->cfg.loiter_sec * st->cfg.fps);
                    if (loiter_frames < 4u) loiter_frames = 4u;
                    if (tr->dwell_frames >= loiter_frames) {
                        tr->alert_mask |= BLOOM_SURV_ALERT_BIT_LOITERING;
                        if (tr->dwell_frames == loiter_frames) {
                            surv_push_alert(st, tr->track_id, z, BLOOM_SURV_ALERT_LOITERING,
                                            tr->cx, tr->cy, speed_sec);
                        }
                    }
                    break;
                }
            }
            if (!in_any_zone && tr->dwell_frames > 0u) {
                tr->dwell_frames--;
            }

            uint32_t abandon_frames = (uint32_t)(st->cfg.abandon_sec * st->cfg.fps);
            if (abandon_frames >= 6u && tr->low_speed_frames >= abandon_frames &&
                tr->hits >= abandon_frames) {
                tr->alert_mask |= BLOOM_SURV_ALERT_BIT_ABANDONED;
                if (tr->low_speed_frames == abandon_frames) {
                    surv_push_alert(st, tr->track_id, 0u, BLOOM_SURV_ALERT_ABANDONED_OBJ,
                                    tr->cx, tr->cy, speed_sec);
                }
            }

            if (speed_sec >= st->cfg.speed_hazard_thresh) {
                tr->alert_mask |= BLOOM_SURV_ALERT_BIT_HIGH_SPEED;
                surv_push_alert(st, tr->track_id, 0u, BLOOM_SURV_ALERT_HIGH_SPEED_HAZARD,
                                tr->cx, tr->cy, speed_sec);
            }
            if (tr->area > 0.002f && (tr->area_rate / tr->area) > 0.14f) {
                tr->alert_mask |= BLOOM_SURV_ALERT_BIT_LOOMING;
                surv_push_alert(st, tr->track_id, 0u, BLOOM_SURV_ALERT_LOOMING_APPROACH,
                                tr->cx, tr->cy, speed_sec);
            }
        }
        frame_mask |= tr->alert_mask;
    }

    st->active_tracks = active_cnt;
    st->global_alert_mask |= frame_mask;
    st->frame_idx++;
    return active_cnt;
}

static void surv_blend_px(uint8_t *rgba, uint32_t w, uint32_t h, int32_t x, int32_t y,
                          const uint8_t col[4]) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    uint8_t *p = rgba + (((size_t)(uint32_t)y * (size_t)w + (size_t)(uint32_t)x) * 4u);
    p[0] = col[0];
    p[1] = col[1];
    p[2] = col[2];
    p[3] = 255u;
}

static void surv_draw_line(uint8_t *rgba, uint32_t w, uint32_t h,
                           float x0f, float y0f, float x1f, float y1f,
                           const uint8_t col[4], int32_t radius) {
    float dx = x1f - x0f;
    float dy = y1f - y0f;
    float len = sqrtf(dx * dx + dy * dy);
    uint32_t steps = (len >= 1.0f) ? (uint32_t)ceilf(len) : 1u;
    if (steps > 4096u) steps = 4096u;
    float inv_s = 1.0f / (float)steps;
    for (uint32_t i = 0u; i <= steps; ++i) {
        float t = (float)i * inv_s;
        int32_t px = (int32_t)lroundf(x0f + t * dx);
        int32_t py = (int32_t)lroundf(y0f + t * dy);
        for (int32_t oy = -radius; oy <= radius; ++oy) {
            for (int32_t ox = -radius; ox <= radius; ++ox) {
                surv_blend_px(rgba, w, h, px + ox, py + oy, col);
            }
        }
    }
}

static void surv_draw_rect(uint8_t *rgba, uint32_t w, uint32_t h,
                           float x0f, float y0f, float x1f, float y1f,
                           const uint8_t col[4], int32_t radius) {
    surv_draw_line(rgba, w, h, x0f, y0f, x1f, y0f, col, radius);
    surv_draw_line(rgba, w, h, x1f, y0f, x1f, y1f, col, radius);
    surv_draw_line(rgba, w, h, x1f, y1f, x0f, y1f, col, radius);
    surv_draw_line(rgba, w, h, x0f, y1f, x0f, y0f, col, radius);
}

void bloom_surv_draw_hud_rgba8(const BloomSurvState *st, uint8_t *rgba,
                               uint32_t width, uint32_t height) {
    if (!st || !rgba || width == 0u || height == 0u ||
        width > 8192u || height > 8192u) {
        return;
    }
    const float fw = (float)width;
    const float fh = (float)height;

    static const uint8_t kZoneCol[4]     = {255u, 195u, 40u, 255u};
    static const uint8_t kTripCol[4]     = {64u, 225u, 255u, 255u};
    static const uint8_t kTrackOkCol[4]  = {56u, 235u, 145u, 255u};
    static const uint8_t kCoastCol[4]    = {255u, 175u, 45u, 255u};
    static const uint8_t kAlertCol[4]    = {255u, 64u, 72u, 255u};
    static const uint8_t kTrailCol[4]    = {110u, 200u, 255u, 255u};

    for (uint32_t z = 0u; z < st->cfg.num_zones; ++z) {
        const BloomSurvZone *zn = &st->cfg.zones[z];
        surv_draw_rect(rgba, width, height, zn->x0 * fw, zn->y0 * fh, zn->x1 * fw, zn->y1 * fh,
                       kZoneCol, 1);
    }

    for (uint32_t tw = 0u; tw < st->cfg.num_tripwires; ++tw) {
        const BloomSurvTripwire *wire = &st->cfg.tripwires[tw];
        surv_draw_line(rgba, width, height, wire->x0 * fw, wire->y0 * fh, wire->x1 * fw,
                       wire->y1 * fh, kTripCol, 1);
    }

    for (uint32_t t = 0u; t < BLOOM_SURV_MAX_TRACKS; ++t) {
        const BloomSurvTrack *tr = &st->tracks[t];
        if (!tr->active || !tr->confirmed) continue;

        /* Persistent breadcrumb trajectory */
        for (uint32_t p = 1u; p < tr->trail_len; ++p) {
            surv_draw_line(rgba, width, height, tr->trail_x[p - 1u] * fw,
                           tr->trail_y[p - 1u] * fh, tr->trail_x[p] * fw, tr->trail_y[p] * fh,
                           kTrailCol, 0);
        }

        const uint8_t *bcol = kTrackOkCol;
        if (tr->alert_mask != 0u) {
            bcol = kAlertCol;
        } else if (tr->occluded) {
            bcol = kCoastCol;
        }
        float x0 = (tr->cx - 0.5f * tr->w) * fw;
        float y0 = (tr->cy - 0.5f * tr->h) * fh;
        float x1 = (tr->cx + 0.5f * tr->w) * fw;
        float y1 = (tr->cy + 0.5f * tr->h) * fh;
        surv_draw_rect(rgba, width, height, x0, y0, x1, y1, bcol, 1);

        /* Velocity vector arrow */
        surv_draw_line(rgba, width, height, tr->cx * fw, tr->cy * fh,
                       (tr->cx + tr->vx * 6.0f) * fw, (tr->cy + tr->vy * 6.0f) * fh, bcol, 1);
    }
}
