#include "bloom_spacetime4d.h"

#include <math.h>
#include <string.h>

static inline float st4_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline uint8_t st4_u8(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)(v + 0.5f);
}

static inline void st4_blend_px(uint8_t *rgba, uint32_t w, uint32_t h,
                                int32_t x, int32_t y,
                                uint8_t r, uint8_t g, uint8_t b, float alpha) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    if (alpha <= 0.0f) return;
    if (alpha > 1.0f) alpha = 1.0f;
    size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 4u;
    float inv = 1.0f - alpha;
    rgba[idx + 0u] = st4_u8((float)rgba[idx + 0u] * inv + (float)r * alpha);
    rgba[idx + 1u] = st4_u8((float)rgba[idx + 1u] * inv + (float)g * alpha);
    rgba[idx + 2u] = st4_u8((float)rgba[idx + 2u] * inv + (float)b * alpha);
    rgba[idx + 3u] = 255u;
}

static inline void st4_add_px(uint8_t *rgba, uint32_t w, uint32_t h,
                              int32_t x, int32_t y,
                              float r, float g, float b, float gain) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    if (gain <= 0.0f) return;
    size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 4u;
    rgba[idx + 0u] = st4_u8((float)rgba[idx + 0u] + r * gain);
    rgba[idx + 1u] = st4_u8((float)rgba[idx + 1u] + g * gain);
    rgba[idx + 2u] = st4_u8((float)rgba[idx + 2u] + b * gain);
    rgba[idx + 3u] = 255u;
}

static void st4_draw_add_line(uint8_t *rgba, uint32_t w, uint32_t h,
                              float x0, float y0, float x1, float y1,
                              float r, float g, float b, float gain) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    int32_t steps = (int32_t)ceilf(len * 1.15f);
    if (steps < 1) steps = 1;
    if (steps > 2048) steps = 2048;
    for (int32_t s = 0; s <= steps; ++s) {
        float u = (float)s / (float)steps;
        int32_t px = (int32_t)(x0 + dx * u + 0.5f);
        int32_t py = (int32_t)(y0 + dy * u + 0.5f);
        st4_add_px(rgba, w, h, px, py, r, g, b, gain);
        st4_add_px(rgba, w, h, px + 1, py, r, g, b, gain * 0.35f);
        st4_add_px(rgba, w, h, px, py + 1, r, g, b, gain * 0.35f);
    }
}

static void st4_draw_disc(uint8_t *rgba, uint32_t w, uint32_t h,
                          float cx, float cy, float rad,
                          uint8_t r, uint8_t g, uint8_t b, float alpha) {
    int32_t ir = (int32_t)ceilf(rad + 1.0f);
    int32_t x0 = (int32_t)floorf(cx) - ir;
    int32_t x1 = (int32_t)floorf(cx) + ir;
    int32_t y0 = (int32_t)floorf(cy) - ir;
    int32_t y1 = (int32_t)floorf(cy) + ir;
    for (int32_t y = y0; y <= y1; ++y) {
        if (y < 0 || (uint32_t)y >= h) continue;
        for (int32_t x = x0; x <= x1; ++x) {
            if (x < 0 || (uint32_t)x >= w) continue;
            float dx = (float)x + 0.5f - cx;
            float dy = (float)y + 0.5f - cy;
            float d = sqrtf(dx * dx + dy * dy);
            if (d <= rad + 0.8f) {
                float a = alpha * st4_clampf((rad + 0.8f - d) / 1.1f, 0.0f, 1.0f);
                st4_blend_px(rgba, w, h, x, y, r, g, b, a);
            }
        }
    }
}

static void st4_draw_line(uint8_t *rgba, uint32_t w, uint32_t h,
                          float x0, float y0, float x1, float y1,
                          float thick,
                          uint8_t r, uint8_t g, uint8_t b, float alpha) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    int32_t steps = (int32_t)ceilf(len * 1.4f);
    if (steps < 1) steps = 1;
    if (steps > 4096) steps = 4096;
    float hr = thick * 0.5f;
    for (int32_t s = 0; s <= steps; ++s) {
        float u = (float)s / (float)steps;
        float px = x0 + dx * u;
        float py = y0 + dy * u;
        if (hr <= 0.65f) {
            st4_blend_px(rgba, w, h, (int32_t)px, (int32_t)py, r, g, b, alpha);
        } else {
            st4_draw_disc(rgba, w, h, px, py, hr, r, g, b, alpha);
        }
    }
}

void bloom_st4_init(BloomSt4Volume *vol) {
    if (!vol) return;
    memset(vol, 0, sizeof(*vol));
}

void bloom_st4_set_overlay(BloomSt4Volume *vol,
                           bool has_zone, float zx0, float zy0, float zx1, float zy1,
                           bool has_trip, float tx0, float ty0, float tx1, float ty1) {
    if (!vol) return;
    vol->has_zone = has_zone;
    vol->zone_x0 = zx0;
    vol->zone_y0 = zy0;
    vol->zone_x1 = zx1;
    vol->zone_y1 = zy1;
    vol->has_tripwire = has_trip;
    vol->trip_x0 = tx0;
    vol->trip_y0 = ty0;
    vol->trip_x1 = tx1;
    vol->trip_y1 = ty1;
}

float bloom_st4_estimate_z(float box_w, float box_h) {
    float scale = sqrtf(st4_clampf(box_w * box_h, 0.0002f, 0.5f));
    /* Larger apparent area -> closer (smaller z), clamped nicely into [0.05..0.95]. */
    return st4_clampf(1.0f - (scale * 2.15f), 0.05f, 0.95f);
}

uint32_t bloom_st4_push_surv_frame(BloomSt4Volume *vol, const BloomSurvState *surv,
                                   float t_norm) {
    if (!vol || !surv) return 0u;
    uint32_t added = 0u;
    for (uint32_t i = 0u; i < BLOOM_SURV_MAX_TRACKS; ++i) {
        const BloomSurvTrack *tr = &surv->tracks[i];
        if (!tr->active || !tr->confirmed) continue;
        if (vol->num_samples >= BLOOM_ST4_MAX_SAMPLES) break;
        BloomSt4Sample *s = &vol->samples[vol->num_samples++];
        s->x = st4_clampf(tr->cx, 0.0f, 1.0f);
        s->y = st4_clampf(tr->cy, 0.0f, 1.0f);
        s->z = bloom_st4_estimate_z(tr->w, tr->h);
        s->z_m = 0.0f;
        s->t = st4_clampf(t_norm, 0.0f, 1.0f);
        s->track_id = tr->track_id;
        s->alert_mask = tr->alert_mask;
        s->occluded = tr->occluded ? 1u : 0u;
        added++;
    }
    return added;
}

uint32_t bloom_st4_push_surv_stereo_frame(BloomSt4Volume *vol,
                                          const BloomSurvState *surv,
                                          const BloomStereoState *sgm,
                                          float max_depth_m, float t_norm) {
    if (!vol || !surv) return 0u;
    if (!sgm || sgm->work_w == 0u || sgm->work_h == 0u ||
        sgm->work_w > BLOOM_STEREO_MAX_W || sgm->work_h > BLOOM_STEREO_MAX_H) {
        return bloom_st4_push_surv_frame(vol, surv, t_norm);
    }
    float max_d = (max_depth_m > 0.25f) ? max_depth_m : 6.4f;
    const uint32_t sw = sgm->work_w;
    const uint32_t sh = sgm->work_h;
    uint32_t added = 0u;

    for (uint32_t i = 0u; i < BLOOM_SURV_MAX_TRACKS; ++i) {
        const BloomSurvTrack *tr = &surv->tracks[i];
        if (!tr->active || !tr->confirmed) continue;
        if (vol->num_samples >= BLOOM_ST4_MAX_SAMPLES) break;

        float x0f = st4_clampf(tr->cx - 0.30f * tr->w, 0.0f, 1.0f);
        float x1f = st4_clampf(tr->cx + 0.30f * tr->w, x0f, 1.0f);
        float y0f = st4_clampf(tr->cy - 0.30f * tr->h, 0.0f, 1.0f);
        float y1f = st4_clampf(tr->cy + 0.30f * tr->h, y0f, 1.0f);

        float zbuf[64];
        uint32_t zcnt = 0u;
        for (uint32_t sy_i = 0u; sy_i < 8u; ++sy_i) {
            float fy = y0f + ((float)sy_i + 0.5f) * (y1f - y0f) / 8.0f;
            uint32_t py = (uint32_t)(fy * (float)(sh - 1u) + 0.5f);
            if (py >= sh) py = sh - 1u;
            for (uint32_t sx_i = 0u; sx_i < 8u; ++sx_i) {
                float fx = x0f + ((float)sx_i + 0.5f) * (x1f - x0f) / 8.0f;
                uint32_t px = (uint32_t)(fx * (float)(sw - 1u) + 0.5f);
                if (px >= sw) px = sw - 1u;
                size_t idx = (size_t)py * (size_t)sw + (size_t)px;
                if (idx < BLOOM_STEREO_MAX_PIX) {
                    float dm = sgm->depth_m[idx];
                    if (dm > 0.05f && dm <= max_d * 2.0f && zcnt < 64u) {
                        zbuf[zcnt++] = dm;
                    }
                }
            }
        }

        BloomSt4Sample *s = &vol->samples[vol->num_samples++];
        s->x = st4_clampf(tr->cx, 0.0f, 1.0f);
        s->y = st4_clampf(tr->cy, 0.0f, 1.0f);
        if (zcnt > 0u) {
            for (uint32_t a = 1u; a < zcnt; ++a) {
                float key = zbuf[a];
                uint32_t b = a;
                while (b > 0u && zbuf[b - 1u] > key) {
                    zbuf[b] = zbuf[b - 1u];
                    --b;
                }
                zbuf[b] = key;
            }
            float med_z = zbuf[zcnt >> 1u];
            s->z_m = med_z;
            s->z = st4_clampf(med_z / max_d, 0.05f, 0.95f);
        } else {
            s->z_m = 0.0f;
            s->z = bloom_st4_estimate_z(tr->w, tr->h);
        }
        s->t = st4_clampf(t_norm, 0.0f, 1.0f);
        s->track_id = tr->track_id;
        s->alert_mask = tr->alert_mask;
        s->occluded = tr->occluded ? 1u : 0u;
        added++;
    }
    return added;
}

uint32_t bloom_st4_push_klt_frame(BloomSt4Volume *vol, const BloomKltState *klt,
                                  const uint8_t *rgba, uint32_t width, uint32_t height,
                                  float t_norm) {
    if (!vol || !klt || width == 0u || height == 0u ||
        width > 8192u || height > 8192u) {
        return 0u;
    }
    float tn = st4_clampf(t_norm, 0.0f, 1.0f);
    float inv_w = 1.0f / (float)width;
    float inv_h = 1.0f / (float)height;
    uint32_t added = 0u;

    for (uint32_t i = 0u; i < klt->num_corners && i < BLOOM_KLT_MAX_CORNERS; ++i) {
        const BloomKltCorner *c = &klt->corners[i];
        if (c->status != BLOOM_KLT_STATUS_TRACKED && c->status != BLOOM_KLT_STATUS_NEW) {
            continue;
        }
        if (vol->num_fibers >= BLOOM_ST4_MAX_FIBERS) break;
        BloomSt4FiberNode *fn = &vol->fibers[vol->num_fibers++];
        fn->x = st4_clampf(c->x * inv_w, 0.0f, 1.0f);
        fn->y = st4_clampf(c->y * inv_h, 0.0f, 1.0f);
        fn->t = tn;
        float sp = sqrtf(c->dx * c->dx + c->dy * c->dy) * inv_w;
        fn->speed = st4_clampf(sp, 0.0f, 1.0f);
        fn->fiber_id = c->id;
        if (rgba) {
            int32_t ix = (int32_t)(c->x + 0.5f);
            int32_t iy = (int32_t)(c->y + 0.5f);
            if (ix < 0) ix = 0;
            if (iy < 0) iy = 0;
            uint32_t ux = (uint32_t)ix;
            uint32_t uy = (uint32_t)iy;
            if (ux >= width) ux = width - 1u;
            if (uy >= height) uy = height - 1u;
            const uint8_t *p = rgba + ((size_t)uy * (size_t)width * 4u) + ((size_t)ux * 4u);
            uint32_t yv = (77u * (uint32_t)p[0] + 150u * (uint32_t)p[1] + 29u * (uint32_t)p[2]) >> 8u;
            fn->luma = (uint8_t)(yv > 255u ? 255u : yv);
        } else {
            fn->luma = 180u;
        }
        added++;
    }
    return added;
}

static inline uint32_t st4_px_luma(const uint8_t *row, uint32_t x) {
    const uint8_t *p = row + ((size_t)x * 4u);
    return (77u * (uint32_t)p[0] + 150u * (uint32_t)p[1] + 29u * (uint32_t)p[2]) >> 8u;
}

bool bloom_st4_push_foliation_slice(BloomSt4Volume *vol, const uint8_t *rgba,
                                    uint32_t width, uint32_t height, float t_norm) {
    if (!vol || !rgba || width == 0u || height == 0u ||
        width > 8192u || height > 8192u) {
        return false;
    }
    if (vol->num_slices >= BLOOM_ST4_MAX_SLICES) return false;
    BloomSt4FoliationSlice *sl = &vol->slices[vol->num_slices++];
    sl->t = st4_clampf(t_norm, 0.0f, 1.0f);

    const uint32_t dim = BLOOM_ST4_SLICE_DIM;
    for (uint32_t gy = 0u; gy < dim; ++gy) {
        uint32_t sy = (gy * height) / dim;
        if (sy >= height) sy = height - 1u;
        uint32_t sy_u = (sy > 0u) ? (sy - 1u) : 0u;
        uint32_t sy_d = (sy + 1u < height) ? (sy + 1u) : (height - 1u);
        const uint8_t *row_c = rgba + ((size_t)sy * (size_t)width * 4u);
        const uint8_t *row_u = rgba + ((size_t)sy_u * (size_t)width * 4u);
        const uint8_t *row_d = rgba + ((size_t)sy_d * (size_t)width * 4u);
        for (uint32_t gx = 0u; gx < dim; ++gx) {
            uint32_t sx = (gx * width) / dim;
            if (sx >= width) sx = width - 1u;
            uint32_t sx_l = (sx > 0u) ? (sx - 1u) : 0u;
            uint32_t sx_r = (sx + 1u < width) ? (sx + 1u) : (width - 1u);
            int32_t gx_v = (int32_t)st4_px_luma(row_c, sx_r) - (int32_t)st4_px_luma(row_c, sx_l);
            int32_t gy_v = (int32_t)st4_px_luma(row_d, sx) - (int32_t)st4_px_luma(row_u, sx);
            int32_t mag = (gx_v < 0 ? -gx_v : gx_v) + (gy_v < 0 ? -gy_v : gy_v);
            uint32_t val = (uint32_t)mag;
            if (val > 255u) val = 255u;
            sl->edge[gy * dim + gx] = (uint8_t)val;
        }
    }
    return true;
}

void bloom_st4_make_oblique_slice(float tilt_x, float tilt_y, float t_center,
                                  BloomSt4Hyperplane *out_hp) {
    if (!out_hp) return;
    float nx = tilt_x;
    float ny = tilt_y;
    float nz = 0.0f;
    float nt = 1.0f;
    float len = sqrtf(nx * nx + ny * ny + nz * nz + nt * nt);
    if (len < 1e-6f) len = 1.0f;
    out_hp->n[0] = nx / len;
    out_hp->n[1] = ny / len;
    out_hp->n[2] = nz / len;
    out_hp->n[3] = nt / len;
    /* Pass right through (0.5, 0.5, 0.5, t_center). */
    out_hp->d = out_hp->n[0] * 0.5f + out_hp->n[1] * 0.5f +
                out_hp->n[2] * 0.5f + out_hp->n[3] * t_center;
}

static inline float st4_hp_eval(const BloomSt4Hyperplane *hp, const BloomSt4Sample *s) {
    return hp->n[0] * s->x + hp->n[1] * s->y + hp->n[2] * s->z + hp->n[3] * s->t - hp->d;
}

uint32_t bloom_st4_slice_intersections(const BloomSt4Volume *vol,
                                       const BloomSt4Hyperplane *hp,
                                       BloomSt4Sample *out_hits,
                                       uint32_t max_hits) {
    if (!vol || !hp || !out_hits || max_hits == 0u) return 0u;
    uint32_t cnt = 0u;

    /* For each sample, pair it with the immediate prior sample sharing the same track_id. */
    for (uint32_t i = 1u; i < vol->num_samples && cnt < max_hits; ++i) {
        const BloomSt4Sample *b = &vol->samples[i];
        int32_t prev_idx = -1;
        for (int32_t j = (int32_t)i - 1; j >= 0 && (int32_t)i - j <= 48; --j) {
            if (vol->samples[j].track_id == b->track_id) {
                prev_idx = j;
                break;
            }
        }
        if (prev_idx < 0) continue;
        const BloomSt4Sample *a = &vol->samples[(uint32_t)prev_idx];
        float fa = st4_hp_eval(hp, a);
        float fb = st4_hp_eval(hp, b);

        if ((fa <= 0.0f && fb >= 0.0f) || (fa >= 0.0f && fb <= 0.0f)) {
            float denom = fa - fb;
            float u = (fabsf(denom) > 1e-6f) ? st4_clampf(fa / denom, 0.0f, 1.0f) : 0.5f;
            BloomSt4Sample *hit = &out_hits[cnt++];
            hit->x = a->x + u * (b->x - a->x);
            hit->y = a->y + u * (b->y - a->y);
            hit->z = a->z + u * (b->z - a->z);
            hit->t = a->t + u * (b->t - a->t);
            hit->track_id = b->track_id;
            hit->alert_mask = a->alert_mask | b->alert_mask;
            hit->occluded = (a->occluded && b->occluded) ? 1u : 0u;
        }
    }
    return cnt;
}

uint32_t bloom_st4_detect_cpa(BloomSt4Volume *vol, float dist_thresh, float time_window) {
    if (!vol || dist_thresh <= 0.0f || time_window <= 0.0f) return 0u;
    vol->num_cpa = 0u;
    uint32_t n = vol->num_samples;

    for (uint32_t i = 0u; i < n && vol->num_cpa < BLOOM_ST4_MAX_CPA; ++i) {
        const BloomSt4Sample *a = &vol->samples[i];
        for (uint32_t j = i + 1u; j < n && vol->num_cpa < BLOOM_ST4_MAX_CPA; ++j) {
            const BloomSt4Sample *b = &vol->samples[j];
            if (a->track_id == b->track_id) continue;
            float dt = fabsf(a->t - b->t);
            if (dt > time_window) continue;
            float dx = a->x - b->x;
            float dy = a->y - b->y;
            float dz = (a->z - b->z) * 0.45f;
            float d = sqrtf(dx * dx + dy * dy + dz * dz + dt * dt);
            if (d <= dist_thresh) {
                float mx = 0.5f * (a->x + b->x);
                float my = 0.5f * (a->y + b->y);
                float mz = 0.5f * (a->z + b->z);
                float mt = 0.5f * (a->t + b->t);

                bool dup = false;
                for (uint32_t k = 0u; k < vol->num_cpa; ++k) {
                    const BloomSt4CpaEvent *ev = &vol->cpa[k];
                    if ((ev->track_a == a->track_id && ev->track_b == b->track_id) ||
                        (ev->track_a == b->track_id && ev->track_b == a->track_id)) {
                        if (fabsf(ev->t - mt) < time_window * 2.0f) {
                            dup = true;
                            break;
                        }
                    }
                }
                if (!dup) {
                    BloomSt4CpaEvent *ev = &vol->cpa[vol->num_cpa++];
                    ev->x = mx;
                    ev->y = my;
                    ev->z = mz;
                    ev->t = mt;
                    ev->dist4 = d;
                    ev->track_a = a->track_id;
                    ev->track_b = b->track_id;
                }
            }
        }
    }
    return vol->num_cpa;
}

typedef struct {
    float cy, sy;
    float cp, sp;
    float cx, cy_scr, scale;
} St4Proj;

static inline bool st4_project(const St4Proj *pr, float x, float y, float z, float t,
                               float *sx, float *sy, float *depth_out) {
    /* Lift 4D (x,y,z,t) into rotated 3D manifold plot:
     *   wx = normalized X, wy = inverted Y + subtle depth cue, wt = Time + Z shift */
    float wx = (x - 0.5f) * 2.0f;
    float wy = (0.5f - y) * 1.45f + (z - 0.5f) * 0.25f;
    float wz = (t - 0.5f) * 2.35f;

    float rx =  pr->cy * wx + pr->sy * wz;
    float rz = -pr->sy * wx + pr->cy * wz;
    float ry =  pr->cp * wy - pr->sp * rz;
    float fz =  pr->sp * wy + pr->cp * rz + 3.85f;
    if (fz < 0.25f) return false;
    float persp = pr->scale / fz;
    *sx = pr->cx + rx * persp;
    *sy = pr->cy_scr - ry * persp;
    if (depth_out) *depth_out = fz;
    return true;
}

static void st4_track_color(uint32_t track_id, uint32_t alert_mask,
                            uint8_t *r, uint8_t *g, uint8_t *b) {
    if (alert_mask != 0u) {
        *r = 255u; *g = 84u; *b = 92u;
        return;
    }
    static const uint8_t kPalette[6][3] = {
        { 56u, 224u, 255u},
        { 72u, 240u, 152u},
        {255u, 196u,  64u},
        {164u, 132u, 255u},
        {255u, 136u,  72u},
        {110u, 200u, 255u}
    };
    uint32_t idx = track_id % 6u;
    *r = kPalette[idx][0];
    *g = kPalette[idx][1];
    *b = kPalette[idx][2];
}

static void st4_draw_wire_box(const St4Proj *pr, uint8_t *rgba, uint32_t w, uint32_t h,
                              float x0, float y0, float t0,
                              float x1, float y1, float t1,
                              uint8_t r, uint8_t g, uint8_t b, float alpha, float thick) {
    static const uint32_t edges[12][2] = {
        {0,1},{1,2},{2,3},{3,0},
        {4,5},{5,6},{6,7},{7,4},
        {0,4},{1,5},{2,6},{3,7}
    };
    float vx[8], vy[8], vt[8];
    vx[0]=x0; vy[0]=y0; vt[0]=t0;
    vx[1]=x1; vy[1]=y0; vt[1]=t0;
    vx[2]=x1; vy[2]=y1; vt[2]=t0;
    vx[3]=x0; vy[3]=y1; vt[3]=t0;
    vx[4]=x0; vy[4]=y0; vt[4]=t1;
    vx[5]=x1; vy[5]=y0; vt[5]=t1;
    vx[6]=x1; vy[6]=y1; vt[6]=t1;
    vx[7]=x0; vy[7]=y1; vt[7]=t1;

    for (uint32_t e = 0u; e < 12u; ++e) {
        uint32_t a = edges[e][0], c = edges[e][1];
        float ax, ay, cx2, cy2;
        if (st4_project(pr, vx[a], vy[a], 0.5f, vt[a], &ax, &ay, NULL) &&
            st4_project(pr, vx[c], vy[c], 0.5f, vt[c], &cx2, &cy2, NULL)) {
            st4_draw_line(rgba, w, h, ax, ay, cx2, cy2, thick, r, g, b, alpha);
        }
    }
}

bool bloom_st4_render_rgba8(const BloomSt4Volume *vol,
                            const BloomSt4Hyperplane *hp,
                            float cam_yaw, float cam_pitch,
                            float current_t,
                            const uint8_t *pip_rgba, uint32_t pip_w, uint32_t pip_h,
                            uint8_t *out_rgba, uint32_t width, uint32_t height) {
    if (!vol || !out_rgba || width == 0u || height == 0u ||
        width > 8192u || height > 8192u) {
        return false;
    }
    if (pip_rgba && (pip_w == 0u || pip_h == 0u || pip_w > 8192u || pip_h > 8192u)) {
        return false;
    }

    /* 1. Deep Interstellar obsidian-indigo gradient backdrop */
    for (uint32_t y = 0u; y < height; ++y) {
        float fy = (float)y / (float)height;
        uint8_t bg_r = st4_u8(6.0f + 9.0f * (1.0f - fy));
        uint8_t bg_g = st4_u8(8.0f + 11.0f * (1.0f - fy));
        uint8_t bg_b = st4_u8(16.0f + 20.0f * (1.0f - fy));
        uint8_t *row = out_rgba + ((size_t)y * (size_t)width * 4u);
        for (uint32_t x = 0u; x < width; ++x) {
            row[x * 4u + 0u] = bg_r;
            row[x * 4u + 1u] = bg_g;
            row[x * 4u + 2u] = bg_b;
            row[x * 4u + 3u] = 255u;
        }
    }

    St4Proj pr;
    pr.cy = cosf(cam_yaw);
    pr.sy = sinf(cam_yaw);
    pr.cp = cosf(cam_pitch);
    pr.sp = sinf(cam_pitch);
    pr.cx = (float)width * 0.60f;
    pr.cy_scr = (float)height * 0.50f;
    pr.scale = (float)height * 1.18f;

    /* 2. Outer [0,1]^3 Tesseract bookshelf corridor + golden-amber X-T floor grid */
    st4_draw_wire_box(&pr, out_rgba, width, height, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f,
                      210u, 150u, 65u, 0.42f, 1.3f);
    for (uint32_t g = 0u; g <= 5u; ++g) {
        float f = (float)g * 0.20f;
        float ax, ay, bx, by;
        if (st4_project(&pr, f, 1.0f, 0.5f, 0.0f, &ax, &ay, NULL) &&
            st4_project(&pr, f, 1.0f, 0.5f, 1.0f, &bx, &by, NULL)) {
            st4_draw_line(out_rgba, width, height, ax, ay, bx, by, 1.0f, 150u, 108u, 48u, 0.25f);
        }
        if (st4_project(&pr, 0.0f, 1.0f, 0.5f, f, &ax, &ay, NULL) &&
            st4_project(&pr, 1.0f, 1.0f, 0.5f, f, &bx, &by, NULL)) {
            st4_draw_line(out_rgba, width, height, ax, ay, bx, by, 1.0f, 150u, 108u, 48u, 0.25f);
        }
    }

    /* 2b. Stacked translucent Edge-Foliation time-slices along corridor */
    for (uint32_t s = 0u; s < vol->num_slices && s < BLOOM_ST4_MAX_SLICES; ++s) {
        const BloomSt4FoliationSlice *sl = &vol->slices[s];
        float dt_slice = fabsf(sl->t - current_t);
        float near_boost = 0.25f + 0.75f * expf(-dt_slice * 4.5f);
        float c[4][2];
        bool okc[4];
        const float cx_q[4] = {0.0f, 1.0f, 1.0f, 0.0f};
        const float cy_q[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        for (uint32_t k = 0u; k < 4u; ++k) {
            okc[k] = st4_project(&pr, cx_q[k], cy_q[k], 0.5f, sl->t, &c[k][0], &c[k][1], NULL);
        }
        for (uint32_t k = 0u; k < 4u; ++k) {
            uint32_t nk = (k + 1u) & 3u;
            if (okc[k] && okc[nk]) {
                st4_draw_line(out_rgba, width, height, c[k][0], c[k][1], c[nk][0], c[nk][1],
                              1.0f, 235u, 168u, 72u, 0.28f * near_boost);
            }
        }
        const uint32_t dim = BLOOM_ST4_SLICE_DIM;
        for (uint32_t sy = 0u; sy < dim; ++sy) {
            float fy = ((float)sy + 0.5f) / (float)dim;
            for (uint32_t sx = 0u; sx < dim; ++sx) {
                uint8_t ev = sl->edge[sy * dim + sx];
                if (ev < 30u) continue;
                float fx = ((float)sx + 0.5f) / (float)dim;
                float px, py;
                if (st4_project(&pr, fx, fy, 0.5f, sl->t, &px, &py, NULL)) {
                    float g = ((float)ev / 255.0f) * 0.55f * near_boost;
                    int32_t ipx = (int32_t)(px + 0.5f), ipy = (int32_t)(py + 0.5f);
                    st4_add_px(out_rgba, width, height, ipx, ipy, 255.0f, 185.0f, 82.0f, g);
                    st4_add_px(out_rgba, width, height, ipx + 1, ipy, 255.0f, 185.0f, 82.0f, g * 0.45f);
                }
            }
        }
    }

    /* 2c. Dense KLT Worldline Fiber Bundle + Gravitational Metric-Pluck Wave */
    if (vol->num_fibers > 0u) {
        int32_t last_idx[256];
        for (uint32_t k = 0u; k < 256u; ++k) last_idx[k] = -1;

        for (uint32_t i = 0u; i < vol->num_fibers && i < BLOOM_ST4_MAX_FIBERS; ++i) {
            const BloomSt4FiberNode *b = &vol->fibers[i];
            uint32_t slot = b->fiber_id & 255u;
            int32_t prev = last_idx[slot];
            last_idx[slot] = (int32_t)i;

            if (prev < 0) continue;
            const BloomSt4FiberNode *a = &vol->fibers[(uint32_t)prev];
            if (a->fiber_id != b->fiber_id || fabsf(b->t - a->t) > 0.08f) continue;

            float dt_a = fabsf(a->t - current_t);
            float dt_b = fabsf(b->t - current_t);
            float env_a = expf(-dt_a * 8.0f);
            float env_b = expf(-dt_b * 8.0f);
            float sp_raw = 0.5f * (a->speed + b->speed) * 45.0f - 0.18f;
            float sp_mix = st4_clampf(sp_raw, 0.0f, 1.0f);

            float amp_a = env_a * (0.012f + 0.042f * sp_mix) *
                          sinf(dt_a * 42.0f - current_t * 15.0f + (float)(b->fiber_id & 7u));
            float amp_b = env_b * (0.012f + 0.042f * sp_mix) *
                          sinf(dt_b * 42.0f - current_t * 15.0f + (float)(b->fiber_id & 7u));

            float ax, ay, bx, by;
            if (st4_project(&pr, a->x + amp_a, a->y + 0.5f * amp_a, 0.5f, a->t, &ax, &ay, NULL) &&
                st4_project(&pr, b->x + amp_b, b->y + 0.5f * amp_b, 0.5f, b->t, &bx, &by, NULL)) {
                float r_c = 250.0f * (1.0f - sp_mix) + 95.0f * sp_mix + 120.0f * env_b;
                float g_c = 175.0f * (1.0f - sp_mix) + 235.0f * sp_mix + 65.0f * env_b;
                float b_c =  62.0f * (1.0f - sp_mix) + 255.0f * sp_mix + 45.0f * env_b;
                float gain = 0.24f + 0.34f * sp_mix + 0.42f * env_b;
                st4_draw_add_line(out_rgba, width, height, ax, ay, bx, by, r_c, g_c, b_c, gain);
            }
        }
    }

    /* 3. Extruded restricted perimeter zone & tripwire ribbon across time [0..1] */
    if (vol->has_zone) {
        st4_draw_wire_box(&pr, out_rgba, width, height,
                          vol->zone_x0, vol->zone_y0, 0.0f,
                          vol->zone_x1, vol->zone_y1, 1.0f,
                          255u, 85u, 64u, 0.45f, 1.5f);
    }
    if (vol->has_tripwire) {
        for (uint32_t s = 0u; s <= 4u; ++s) {
            float ts = (float)s * 0.25f;
            float ax, ay, bx, by;
            if (st4_project(&pr, vol->trip_x0, vol->trip_y0, 0.5f, ts, &ax, &ay, NULL) &&
                st4_project(&pr, vol->trip_x1, vol->trip_y1, 0.5f, ts, &bx, &by, NULL)) {
                st4_draw_line(out_rgba, width, height, ax, ay, bx, by, 1.4f, 64u, 225u, 255u, 0.35f);
            }
        }
    }

    /* 4. Sweeping Oblique Hyperplane Slice quad outline & hatched diagonals */
    if (hp && fabsf(hp->n[3]) > 1e-3f) {
        const float cx_arr[4] = {0.0f, 1.0f, 1.0f, 0.0f};
        const float cy_arr[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        float sx[4], sy[4];
        bool ok[4];
        for (uint32_t k = 0u; k < 4u; ++k) {
            float ts = (hp->d - hp->n[0] * cx_arr[k] - hp->n[1] * cy_arr[k] - hp->n[2] * 0.5f) / hp->n[3];
            ts = st4_clampf(ts, 0.0f, 1.0f);
            ok[k] = st4_project(&pr, cx_arr[k], cy_arr[k], 0.5f, ts, &sx[k], &sy[k], NULL);
        }
        for (uint32_t k = 0u; k < 4u; ++k) {
            uint32_t nk = (k + 1u) & 3u;
            if (ok[k] && ok[nk]) {
                st4_draw_line(out_rgba, width, height, sx[k], sy[k], sx[nk], sy[nk],
                              2.6f, 110u, 245u, 255u, 0.85f);
            }
        }
        for (uint32_t hline = 1u; hline < 6u; ++hline) {
            float f = (float)hline / 6.0f;
            float t_top = (hp->d - hp->n[0] * f - hp->n[1] * 0.0f - hp->n[2] * 0.5f) / hp->n[3];
            float t_bot = (hp->d - hp->n[0] * f - hp->n[1] * 1.0f - hp->n[2] * 0.5f) / hp->n[3];
            float ax, ay, bx, by;
            if (st4_project(&pr, f, 0.0f, 0.5f, st4_clampf(t_top, 0.0f, 1.0f), &ax, &ay, NULL) &&
                st4_project(&pr, f, 1.0f, 0.5f, st4_clampf(t_bot, 0.0f, 1.0f), &bx, &by, NULL)) {
                st4_draw_line(out_rgba, width, height, ax, ay, bx, by, 1.1f, 90u, 220u, 255u, 0.25f);
            }
        }
    }

    /* 5. World-Tubes (history trails + ground shadow + glowing current-time heads) */
    for (uint32_t i = 0u; i < vol->num_samples; ++i) {
        const BloomSt4Sample *b = &vol->samples[i];
        int32_t prev_idx = -1;
        for (int32_t j = (int32_t)i - 1; j >= 0 && (int32_t)i - j <= 48; --j) {
            if (vol->samples[j].track_id == b->track_id) {
                prev_idx = j;
                break;
            }
        }
        uint8_t cr, cg, cb;
        st4_track_color(b->track_id, b->alert_mask, &cr, &cg, &cb);
        bool future = (b->t > current_t + 0.015f);
        float alpha = future ? 0.28f : 0.92f;
        float thick = future ? 1.8f : (3.4f - 1.2f * b->z);

        float bx, by;
        if (!st4_project(&pr, b->x, b->y, b->z, b->t, &bx, &by, NULL)) continue;

        /* Ground X-T shadow track on bottom floor y=1.0 */
        if (prev_idx >= 0) {
            const BloomSt4Sample *a = &vol->samples[(uint32_t)prev_idx];
            float ax, ay;
            if (st4_project(&pr, a->x, a->y, a->z, a->t, &ax, &ay, NULL)) {
                st4_draw_line(out_rgba, width, height, ax, ay, bx, by, thick, cr, cg, cb, alpha);
            }
            float sax, say, sbx, sby;
            if (st4_project(&pr, a->x, 1.0f, 0.5f, a->t, &sax, &say, NULL) &&
                st4_project(&pr, b->x, 1.0f, 0.5f, b->t, &sbx, &sby, NULL)) {
                st4_draw_line(out_rgba, width, height, sax, say, sbx, sby, 1.2f, cr, cg, cb, alpha * 0.28f);
            }
        }

        if (fabsf(b->t - current_t) < 0.014f) {
            st4_draw_disc(out_rgba, width, height, bx, by, 5.2f, 255u, 255u, 255u, 0.95f);
            st4_draw_disc(out_rgba, width, height, bx, by, 7.5f, cr, cg, cb, 0.45f);
        }
    }

    /* 6. Oblique Hyperplane Slice Intersections */
    if (hp) {
        BloomSt4Sample hits[BLOOM_ST4_MAX_HITS];
        uint32_t n_hits = bloom_st4_slice_intersections(vol, hp, hits, BLOOM_ST4_MAX_HITS);
        for (uint32_t k = 0u; k < n_hits; ++k) {
            float hx, hy;
            if (st4_project(&pr, hits[k].x, hits[k].y, hits[k].z, hits[k].t, &hx, &hy, NULL)) {
                st4_draw_disc(out_rgba, width, height, hx, hy, 8.0f, 120u, 245u, 255u, 0.42f);
                st4_draw_disc(out_rgba, width, height, hx, hy, 3.6f, 255u, 255u, 255u, 0.98f);
            }
        }
    }

    /* 7. Spatiotemporal CPA Beacons */
    for (uint32_t k = 0u; k < vol->num_cpa; ++k) {
        const BloomSt4CpaEvent *ev = &vol->cpa[k];
        float cx, cy;
        if (st4_project(&pr, ev->x, ev->y, ev->z, ev->t, &cx, &cy, NULL)) {
            st4_draw_disc(out_rgba, width, height, cx, cy, 9.5f, 255u, 70u, 210u, 0.36f);
            st4_draw_line(out_rgba, width, height, cx - 7.0f, cy, cx + 7.0f, cy, 1.8f, 255u, 240u, 110u, 0.95f);
            st4_draw_line(out_rgba, width, height, cx, cy - 7.0f, cx, cy + 7.0f, 1.8f, 255u, 240u, 110u, 0.95f);
        }
    }

    /* 8. Top-left Picture-in-Picture (PiP) live video + tactical HUD frame */
    if (pip_rgba && pip_w > 0u && pip_h > 0u) {
        uint32_t box_w = (width >= 960u) ? 320u : (width / 3u);
        uint32_t box_h = (box_w * pip_h) / pip_w;
        if (box_h > height / 2u) {
            box_h = height / 2u;
            box_w = (box_h * pip_w) / pip_h;
        }
        uint32_t ox = 24u, oy = 24u;
        if (ox + box_w + 4u < width && oy + box_h + 4u < height) {
            for (uint32_t py = 0u; py < box_h; ++py) {
                uint32_t sy = (py * pip_h) / box_h;
                if (sy >= pip_h) sy = pip_h - 1u;
                const uint8_t *srow = pip_rgba + ((size_t)sy * (size_t)pip_w * 4u);
                uint8_t *drow = out_rgba + (((size_t)oy + (size_t)py) * (size_t)width + ox) * 4u;
                for (uint32_t px = 0u; px < box_w; ++px) {
                    uint32_t sx = (px * pip_w) / box_w;
                    if (sx >= pip_w) sx = pip_w - 1u;
                    const uint8_t *sp = srow + ((size_t)sx * 4u);
                    uint8_t *dp = drow + ((size_t)px * 4u);
                    dp[0] = sp[0];
                    dp[1] = sp[1];
                    dp[2] = sp[2];
                    dp[3] = 255u;
                }
            }
            /* Crisp cyan frame border around PiP */
            float fx0 = (float)ox, fy0 = (float)oy;
            float fx1 = (float)(ox + box_w), fy1 = (float)(oy + box_h);
            st4_draw_line(out_rgba, width, height, fx0, fy0, fx1, fy0, 2.0f, 64u, 225u, 255u, 0.95f);
            st4_draw_line(out_rgba, width, height, fx1, fy0, fx1, fy1, 2.0f, 64u, 225u, 255u, 0.95f);
            st4_draw_line(out_rgba, width, height, fx1, fy1, fx0, fy1, 2.0f, 64u, 225u, 255u, 0.95f);
            st4_draw_line(out_rgba, width, height, fx0, fy1, fx0, fy0, 2.0f, 64u, 225u, 255u, 0.95f);
        }
    }

    /* 9. Bottom timeline progress bar */
    float bar_x0 = 28.0f, bar_x1 = (float)width - 28.0f;
    float bar_y = (float)height - 26.0f;
    st4_draw_line(out_rgba, width, height, bar_x0, bar_y, bar_x1, bar_y, 3.0f, 48u, 72u, 108u, 0.8f);
    float knob_x = bar_x0 + st4_clampf(current_t, 0.0f, 1.0f) * (bar_x1 - bar_x0);
    st4_draw_line(out_rgba, width, height, bar_x0, bar_y, knob_x, bar_y, 3.5f, 64u, 225u, 255u, 0.95f);
    st4_draw_disc(out_rgba, width, height, knob_x, bar_y, 6.0f, 255u, 255u, 255u, 0.98f);

    return true;
}
