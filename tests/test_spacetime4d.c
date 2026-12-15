#include "bloom_spacetime4d.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void push_synth_point(BloomSurvState *st, float cx, float cy, float bw, float bh,
                             uint32_t track_id, uint32_t alert_mask) {
    memset(st, 0, sizeof(*st));
    st->tracks[0].active = true;
    st->tracks[0].confirmed = true;
    st->tracks[0].track_id = track_id;
    st->tracks[0].cx = cx;
    st->tracks[0].cy = cy;
    st->tracks[0].w = bw;
    st->tracks[0].h = bh;
    st->tracks[0].alert_mask = alert_mask;
}

int main(void) {
    BloomSt4Volume *vol = (BloomSt4Volume *)calloc(1, sizeof(BloomSt4Volume));
    assert(vol != NULL);
    bloom_st4_init(vol);
    bloom_st4_set_overlay(vol, true, 0.25f, 0.65f, 0.75f, 0.98f,
                          true, 0.05f, 0.55f, 0.95f, 0.55f);

    BloomSurvState st;
    /* Track 1 & Track 2 crossing in spacetime near t=0.50, x=0.50, y=0.50 */
    for (uint32_t f = 0u; f <= 20u; ++f) {
        float t = (float)f / 20.0f;
        push_synth_point(&st, 0.2f + 0.6f * t, 0.3f + 0.4f * t, 0.12f, 0.16f, 1u,
                         (f >= 14u) ? BLOOM_SURV_ALERT_BIT_INTRUSION : 0u);
        st.tracks[1].active = true;
        st.tracks[1].confirmed = true;
        st.tracks[1].track_id = 2u;
        st.tracks[1].cx = 0.8f - 0.6f * t;
        st.tracks[1].cy = 0.3f + 0.4f * t;
        st.tracks[1].w = 0.12f;
        st.tracks[1].h = 0.16f;
        st.tracks[1].alert_mask = 0u;

        uint32_t pushed = bloom_st4_push_surv_frame(vol, &st, t);
        assert(pushed == 2u);
    }
    assert(vol->num_samples == 42u);

    /* Oblique hyperplane crossing t=0.5 with X-tilt */
    BloomSt4Hyperplane hp;
    bloom_st4_make_oblique_slice(0.45f, -0.25f, 0.50f, &hp);
    BloomSt4Sample hits[BLOOM_ST4_MAX_HITS];
    uint32_t nh = bloom_st4_slice_intersections(vol, &hp, hits, BLOOM_ST4_MAX_HITS);
    assert(nh >= 2u);

    /* CPA convergence near crossing at (0.5, 0.5, z, 0.5) */
    uint32_t nc = bloom_st4_detect_cpa(vol, 0.10f, 0.08f);
    assert(nc >= 1u);
    assert(fabsf(vol->cpa[0].x - 0.5f) < 0.08f);
    assert(fabsf(vol->cpa[0].t - 0.5f) < 0.08f);

    /* Feed synthetic texture + KLT corners & foliation edge slices */
    BloomKltState *klt = (BloomKltState *)calloc(1u, sizeof(BloomKltState));
    uint8_t *gray = (uint8_t *)calloc(160u * 120u, 1u);
    uint8_t *pip = (uint8_t *)calloc(160u * 120u * 4u, 1u);
    assert(klt && gray && pip);
    bloom_klt_init(klt, NULL);
    for (uint32_t f = 0u; f < 5u; ++f) {
        memset(gray, 24u, 160u * 120u);
        uint32_t bx = 30u + f * 6u;
        for (uint32_t y = 30u; y < 70u; ++y) {
            for (uint32_t x = bx; x < bx + 30u; ++x) {
                gray[y * 160u + x] = (uint8_t)(((x + y) & 8u) ? 235u : 120u);
            }
        }
        for (size_t p = 0; p < 160u * 120u; ++p) {
            pip[p * 4u + 0u] = gray[p];
            pip[p * 4u + 1u] = gray[p];
            pip[p * 4u + 2u] = 220u;
            pip[p * 4u + 3u] = 255u;
        }
        (void)bloom_klt_step_gray8(klt, gray, 160u, 120u);
        (void)bloom_st4_push_klt_frame(vol, klt, pip, 160u, 120u, (float)f / 4.0f);
        if (f == 0u || f == 4u) {
            assert(bloom_st4_push_foliation_slice(vol, pip, 160u, 120u, (float)f / 4.0f));
        }
    }
    assert(vol->num_fibers > 0u);
    assert(vol->num_slices == 2u);

    /* Render 640x360 frame with PiP thumbnail + verify non-zero & bounds guard */
    const uint32_t rw = 640u, rh = 360u;
    uint8_t *frame = (uint8_t *)calloc((size_t)rw * rh * 4u, 1u);
    assert(frame != NULL);

    assert(!bloom_st4_render_rgba8(vol, &hp, 0.4f, 0.3f, 0.5f, pip, 160u, 120u, frame, 0u, rh));
    assert(!bloom_st4_render_rgba8(vol, &hp, 0.4f, 0.3f, 0.5f, pip, 160u, 120u, frame, 9000u, rh));
    assert(bloom_st4_render_rgba8(vol, &hp, 0.45f, 0.35f, 0.5f, pip, 160u, 120u, frame, rw, rh));

    uint64_t lum_sum = 0u;
    for (size_t i = 0; i < (size_t)rw * rh; ++i) {
        lum_sum += frame[i * 4u + 0u] + frame[i * 4u + 1u] + frame[i * 4u + 2u];
    }
    assert(lum_sum > 1000000ull);

    printf("ALL 4D SPACETIME SURVEIL TESTS PASSED! (samples=%u fibers=%u slices=%u hits=%u cpa=%u lum=%llu)\n",
           vol->num_samples, vol->num_fibers, vol->num_slices, nh, nc, (unsigned long long)lum_sum);

    /* Metric Stereo SGM Depth Fusion Test: foreground textured box at d=20 px (fx=150, B=0.20 m -> Z=1.50 m) */
    const uint32_t sw = 160u, sh = 120u;
    uint8_t *left_r = (uint8_t *)calloc((size_t)sw * sh * 4u, 1u);
    uint8_t *right_r = (uint8_t *)calloc((size_t)sw * sh * 4u, 1u);
    BloomStereoState *sgm = (BloomStereoState *)calloc(1u, sizeof(BloomStereoState));
    BloomSurvState *surv_s = (BloomSurvState *)calloc(1u, sizeof(BloomSurvState));
    BloomSt4Volume *vol_s = (BloomSt4Volume *)calloc(1u, sizeof(BloomSt4Volume));
    assert(left_r && right_r && sgm && surv_s && vol_s);

    BloomStereoConfig scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.fx = 150.0f;
    scfg.fy = 150.0f;
    scfg.baseline_m = 0.20f;
    scfg.max_disparity = 48u;
    scfg.sgm_p1 = 8u;
    scfg.sgm_p2 = 32u;
    scfg.lr_max_diff = 1.5f;
    scfg.min_disparity = 1.0f;
    scfg.subpixel_enable = true;
    bloom_stereo_init(sgm, &scfg);

    BloomSurvConfig surv_cfg;
    memset(&surv_cfg, 0, sizeof(surv_cfg));
    surv_cfg.fps = 30.0f;
    surv_cfg.bg_alpha = 0.05f;
    surv_cfg.fg_thresh = 18.0f;
    surv_cfg.max_coast_frames = 4u;
    surv_cfg.min_blob_pixels = 8u;
    bloom_surv_init(surv_s, &surv_cfg);
    bloom_st4_init(vol_s);

    for (uint32_t f = 0u; f < 8u; ++f) {
        /* Dark calm background on bg frames (f < 2), textured foreground block at d=20 for f >= 2 */
        for (uint32_t y = 0u; y < sh; ++y) {
            for (uint32_t x = 0u; x < sw; ++x) {
                uint8_t bg_v = (uint8_t)(28u + (((x * 13u + y * 29u) ^ (x >> 1u)) & 15u));
                size_t lp = ((size_t)y * sw + x) * 4u;
                left_r[lp] = left_r[lp + 1u] = left_r[lp + 2u] = bg_v;
                left_r[lp + 3u] = 255u;
                uint32_t rx = (x >= 7u) ? (x - 7u) : 0u; /* ~4.3m bg */
                uint8_t bg_rv = (uint8_t)(28u + (((rx * 13u + y * 29u) ^ (rx >> 1u)) & 15u));
                right_r[lp] = right_r[lp + 1u] = right_r[lp + 2u] = bg_rv;
                right_r[lp + 3u] = 255u;
            }
        }
        if (f >= 2u) {
            uint32_t bx0 = 56u + (f - 2u) * 5u, bx1 = bx0 + 36u;
            uint32_t by0 = 36u, by1 = 84u;
            for (uint32_t y = by0; y < by1; ++y) {
                for (uint32_t x = bx0; x < bx1; ++x) {
                    uint8_t fg_v = (uint8_t)(165u + ((x * 37u + y * 53u) & 63u));
                    size_t lp = ((size_t)y * sw + x) * 4u;
                    left_r[lp] = left_r[lp + 1u] = left_r[lp + 2u] = fg_v;
                    if (x >= 20u) {
                        size_t rp = ((size_t)y * sw + (x - 20u)) * 4u;
                        right_r[rp] = right_r[rp + 1u] = right_r[rp + 2u] = fg_v;
                        right_r[rp + 3u] = 255u;
                    }
                }
            }
        }
        (void)bloom_surv_step_rgba8(surv_s, left_r, sw, sh);
        if (f == 7u) {
            assert(bloom_stereo_sgm_step(sgm, left_r, right_r, sw, sh));
            uint32_t n_st = bloom_st4_push_surv_stereo_frame(vol_s, surv_s, sgm, 6.0f, 1.0f);
            assert(n_st >= 1u);
            assert(fabsf(vol_s->samples[0].z_m - 1.50f) <= 0.25f);
            printf("[PASS] Stereo SGM Metric 4D Fusion: track_z_m=%.3f m (true=1.500 m)\n",
                   vol_s->samples[0].z_m);
        }
    }

    free(vol_s);
    free(surv_s);
    free(sgm);
    free(right_r);
    free(left_r);
    free(pip);
    free(gray);
    free(klt);
    free(frame);
    free(vol);
    return 0;
}
