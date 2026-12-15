#include "bloom_surveil.h"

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

static BloomSurvState g_st;

static void fill_scene_bg(uint8_t *rgba, uint32_t w, uint32_t h) {
    for (uint32_t y = 0u; y < h; ++y) {
        uint8_t v = (uint8_t)(48u + (y * 30u) / h);
        for (uint32_t x = 0u; x < w; ++x) {
            size_t p = ((size_t)y * (size_t)w + (size_t)x) * 4u;
            rgba[p + 0u] = v;
            rgba[p + 1u] = (uint8_t)(v + 4u);
            rgba[p + 2u] = (uint8_t)(v + 8u);
            rgba[p + 3u] = 255u;
        }
    }
}

static void draw_target_box(uint8_t *rgba, uint32_t w, uint32_t h,
                            float cx_norm, float cy_norm, float half_w_norm, float half_h_norm,
                            uint8_t r, uint8_t g, uint8_t b) {
    int32_t x0 = (int32_t)lroundf((cx_norm - half_w_norm) * (float)w);
    int32_t x1 = (int32_t)lroundf((cx_norm + half_w_norm) * (float)w);
    int32_t y0 = (int32_t)lroundf((cy_norm - half_h_norm) * (float)h);
    int32_t y1 = (int32_t)lroundf((cy_norm + half_h_norm) * (float)h);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)w) x1 = (int32_t)w;
    if (y1 > (int32_t)h) y1 = (int32_t)h;
    for (int32_t y = y0; y < y1; ++y) {
        for (int32_t x = x0; x < x1; ++x) {
            size_t p = ((size_t)(uint32_t)y * (size_t)w + (size_t)(uint32_t)x) * 4u;
            rgba[p + 0u] = r;
            rgba[p + 1u] = g;
            rgba[p + 2u] = b;
            rgba[p + 3u] = 255u;
        }
    }
}

static const BloomSurvTrack *find_track_near(const BloomSurvState *st, float cx, float cy) {
    const BloomSurvTrack *best = NULL;
    float best_d = 1e9f;
    for (uint32_t i = 0u; i < BLOOM_SURV_MAX_TRACKS; ++i) {
        const BloomSurvTrack *tr = &st->tracks[i];
        if (!tr->active) continue;
        float d = hypotf(tr->cx - cx, tr->cy - cy);
        if (d < best_d) {
            best_d = d;
            best = tr;
        }
    }
    return best;
}

int main(void) {
    const uint32_t W = 320u, H = 240u;
    uint8_t *frame = (uint8_t *)malloc((size_t)W * (size_t)H * 4u);
    ASSERT_TRUE(frame != NULL);

    /* Test 1: Two targets crossing + 4-frame full occlusion of target A -> B4_BOT preserves IDs */
    BloomSurvConfig cfg = {0};
    cfg.fps = 20.0f;
    cfg.bg_alpha = 0.02f;
    cfg.fg_thresh = 24.0f;
    cfg.loiter_sec = 0.5f;
    cfg.abandon_sec = 0.8f;
    cfg.speed_hazard_thresh = 1.2f;
    cfg.max_coast_frames = 8u;
    cfg.min_blob_pixels = 8u;
    cfg.num_zones = 1u;
    cfg.zones[0] = (BloomSurvZone){0.62f, 0.55f, 0.92f, 0.90f, 0u, {0}};
    cfg.num_tripwires = 1u;
    cfg.tripwires[0] = (BloomSurvTripwire){0.50f, 0.05f, 0.50f, 0.95f, 0u, 0u};

    bloom_surv_init(&g_st, &cfg);

    /* Frame 0: clean static background */
    fill_scene_bg(frame, W, H);
    ASSERT_TRUE(bloom_surv_step_rgba8(&g_st, frame, W, H) == 0u);

    uint32_t id_a = 0u, id_b = 0u;
    for (uint32_t f = 1u; f <= 30u; ++f) {
        fill_scene_bg(frame, W, H);
        float ax = 0.15f + 0.022f * (float)f; /* moves L -> R across vertical tripwire x=0.50 */
        float ay = 0.30f;
        float bx = 0.85f - 0.020f * (float)f; /* moves R -> L across vertical tripwire x=0.50 */
        float by = 0.70f;
        /* Brief 4-frame total occlusion of target A during frames 11..14 */
        if (f < 11u || f > 14u) {
            draw_target_box(frame, W, H, ax, ay, 0.045f, 0.06f, 230u, 220u, 90u);
        }
        draw_target_box(frame, W, H, bx, by, 0.045f, 0.06f, 90u, 230u, 220u);

        uint32_t cnt = bloom_surv_step_rgba8(&g_st, frame, W, H);
        if (f >= 3u) ASSERT_TRUE(cnt >= 2u);
        if (f == 3u) {
            const BloomSurvTrack *ta = find_track_near(&g_st, ax, ay);
            const BloomSurvTrack *tb = find_track_near(&g_st, bx, by);
            ASSERT_TRUE(ta != NULL && tb != NULL && ta->track_id != tb->track_id);
            id_a = ta->track_id;
            id_b = tb->track_id;
        }
        if (f == 13u) {
            const BloomSurvTrack *ta = find_track_near(&g_st, ax, ay);
            ASSERT_TRUE(ta != NULL && ta->track_id == id_a && ta->occluded);
        }
        if (f == 17u) {
            const BloomSurvTrack *ta = find_track_near(&g_st, ax, ay);
            const BloomSurvTrack *tb = find_track_near(&g_st, bx, by);
            ASSERT_TRUE(ta != NULL && tb != NULL);
            ASSERT_TRUE(ta->track_id == id_a && !ta->occluded);
            ASSERT_TRUE(tb->track_id == id_b);
        }
    }
    ASSERT_TRUE(g_st.total_in >= 1u && g_st.total_out >= 1u);
    printf("[PASS] Multi-object crossing + 4-frame B4_BOT occlusion coasting (idA=%u, idB=%u, in=%u, out=%u)\n",
           id_a, id_b, g_st.total_in, g_st.total_out);

    /* Test 2: Restricted ROI Intrusion + Loitering + Abandoned Object + HUD draw */
    for (uint32_t f = 31u; f <= 52u; ++f) {
        fill_scene_bg(frame, W, H);
        /* Stationary intruder dwelling inside restricted zone [0.62..0.92, 0.55..0.90] */
        draw_target_box(frame, W, H, 0.76f, 0.72f, 0.05f, 0.07f, 240u, 70u, 70u);
        bloom_surv_step_rgba8(&g_st, frame, W, H);
    }
    ASSERT_TRUE((g_st.global_alert_mask & BLOOM_SURV_ALERT_BIT_INTRUSION) != 0u);
    ASSERT_TRUE((g_st.global_alert_mask & BLOOM_SURV_ALERT_BIT_LOITERING) != 0u);
    ASSERT_TRUE((g_st.global_alert_mask & BLOOM_SURV_ALERT_BIT_ABANDONED) != 0u);

    uint32_t before_sum = 0u, after_sum = 0u;
    for (size_t i = 0u; i < (size_t)W * (size_t)H * 4u; i += 17u) before_sum += frame[i];
    bloom_surv_draw_hud_rgba8(&g_st, frame, W, H);
    for (size_t i = 0u; i < (size_t)W * (size_t)H * 4u; i += 17u) after_sum += frame[i];
    ASSERT_TRUE(after_sum != before_sum);
    printf("[PASS] Perimeter Intrusion + Loitering + Abandoned + HUD overlay (alerts=%u mask=0x%02x)\n",
           g_st.total_alerts, g_st.global_alert_mask);

    /* Test 3: High-speed looming approach */
    bloom_surv_init(&g_st, &cfg);
    fill_scene_bg(frame, W, H);
    bloom_surv_step_rgba8(&g_st, frame, W, H);
    for (uint32_t f = 1u; f <= 16u; ++f) {
        fill_scene_bg(frame, W, H);
        float half = 0.03f + 0.0085f * (float)f;
        draw_target_box(frame, W, H, 0.25f + 0.035f * (float)f, 0.45f, half, half, 250u, 110u, 40u);
        bloom_surv_step_rgba8(&g_st, frame, W, H);
    }
    ASSERT_TRUE((g_st.global_alert_mask &
                 (BLOOM_SURV_ALERT_BIT_HIGH_SPEED | BLOOM_SURV_ALERT_BIT_LOOMING)) != 0u);
    printf("[PASS] High-speed & looming approach alerts verified (mask=0x%02x)\n",
           g_st.global_alert_mask);

    /* Test 4: 1-frame speckle/compression noise rejected (0 confirmed tracks, 0 alerts) */
    BloomSurvConfig ncfg = {0};
    ncfg.fps = 30.0f;
    ncfg.fg_thresh = 28.0f;
    ncfg.min_blob_pixels = 24u;
    ncfg.min_confirm_hits = 3u;
    bloom_surv_init(&g_st, &ncfg);
    fill_scene_bg(frame, W, H);
    ASSERT_TRUE(bloom_surv_step_rgba8(&g_st, frame, W, H) == 0u);
    for (uint32_t f = 1u; f <= 8u; ++f) {
        fill_scene_bg(frame, W, H);
        /* Transient 1-frame speckle patches jumping >= 0.35 apart across the scene */
        float nx = ((f & 1u) != 0u) ? 0.15f : 0.85f;
        float ny = ((f & 2u) != 0u) ? 0.20f : 0.80f;
        draw_target_box(frame, W, H, nx, ny, 0.015f, 0.015f, 220u, 220u, 220u);
        uint32_t c_noise = bloom_surv_step_rgba8(&g_st, frame, W, H);
        ASSERT_TRUE(c_noise == 0u);
    }
    ASSERT_TRUE(g_st.total_alerts == 0u);
    printf("[PASS] Transient 1-frame noise rejection verified (confirmed=0 alerts=0)\n");

    /* Test 5a: YCbCr chromaticity cast-shadow suppression */
    BloomSurvConfig scfg = {0};
    scfg.fps = 30.0f;
    scfg.fg_thresh = 28.0f;
    scfg.min_blob_pixels = 16u;
    scfg.min_confirm_hits = 3u;
    bloom_surv_init(&g_st, &scfg);

    /* Bright neutral ground (~183 luma) so 0.70x shadow (~128 luma) exceeds fg_thresh=28. */
    for (size_t i = 0u; i < (size_t)W * (size_t)H; ++i) {
        frame[i * 4u + 0u] = 180u;
        frame[i * 4u + 1u] = 184u;
        frame[i * 4u + 2u] = 188u;
        frame[i * 4u + 3u] = 255u;
    }
    ASSERT_TRUE(bloom_surv_step_rgba8(&g_st, frame, W, H) == 0u);
    for (uint32_t f = 1u; f <= 15u; ++f) {
        for (size_t i = 0u; i < (size_t)W * (size_t)H; ++i) {
            frame[i * 4u + 0u] = 180u;
            frame[i * 4u + 1u] = 184u;
            frame[i * 4u + 2u] = 188u;
            frame[i * 4u + 3u] = 255u;
        }
        draw_target_box(frame, W, H, 0.45f + 0.01f * (float)f, 0.50f, 0.08f, 0.10f,
                        126u, 129u, 132u);
        uint32_t c_shadow = bloom_surv_step_rgba8(&g_st, frame, W, H);
        ASSERT_TRUE(c_shadow == 0u);
    }
    ASSERT_TRUE(g_st.active_tracks == 0u && g_st.total_alerts == 0u);
    printf("[PASS] Cast-shadow suppression verified (0 false tracks on 0.70x chroma-neutral shadow)\n");

    /* Test 5b: Frame-0 moving object ghost dissipation */
    BloomSurvConfig gcfg = {0};
    gcfg.fps = 20.0f;
    gcfg.fg_thresh = 24.0f;
    gcfg.max_coast_frames = 8u;
    gcfg.min_blob_pixels = 8u;
    gcfg.min_confirm_hits = 3u;
    bloom_surv_init(&g_st, &gcfg);

    fill_scene_bg(frame, W, H);
    draw_target_box(frame, W, H, 0.22f, 0.45f, 0.055f, 0.075f, 235u, 95u, 75u);
    ASSERT_TRUE(bloom_surv_step_rgba8(&g_st, frame, W, H) == 0u);

    for (uint32_t f = 1u; f <= 25u; ++f) {
        fill_scene_bg(frame, W, H);
        float mx = 0.22f + 0.025f * (float)f;
        draw_target_box(frame, W, H, mx, 0.45f, 0.055f, 0.075f, 235u, 95u, 75u);
        uint32_t cnt = bloom_surv_step_rgba8(&g_st, frame, W, H);
        if (f >= 6u) {
            ASSERT_TRUE(cnt == 1u);
            const BloomSurvTrack *tm = find_track_near(&g_st, mx, 0.45f);
            ASSERT_TRUE(tm != NULL && fabsf(tm->cx - mx) < 0.06f);
            if (f >= 10u) {
                const BloomSurvTrack *tghost = find_track_near(&g_st, 0.22f, 0.45f);
                ASSERT_TRUE(tghost == tm && hypotf(tghost->cx - 0.22f, tghost->cy - 0.45f) > 0.12f);
            }
        }
    }
    printf("[PASS] Frame-0 moving object ghost dissipation verified (active=1, zero ghost box)\n");

    free(frame);
    return 0;
}
