#include "bloom_flow_track.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PI 3.14159265358979323846f

#define ASSERT_TRUE(cond)                                                       \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static BloomKltState g_klt;
static BloomEisState g_eis;
static BloomMosseState g_mosse;
static BloomCamHealthState g_health;

static float eval_rich_scene(float x, float y) {
    /* Smooth band-limited multi-scale optical texture + smooth-edged landmarks */
    float s = 115.0f +
              36.0f * sinf(x * 0.047f + 0.3f) * cosf(y * 0.041f - 0.2f) +
              26.0f * sinf(x * 0.11f + y * 0.07f) +
              22.0f * cosf(x * 0.17f - y * 0.13f);
    /* Smooth-edged checkerboard (no spatial aliasing, crisp 1.5px optical transition) */
    float cx = sinf(x * (TEST_PI / 32.0f));
    float cy = sinf(y * (TEST_PI / 28.0f));
    s += 38.0f * tanhf(5.0f * cx) * tanhf(5.0f * cy);
    /* Distinct non-periodic optical landmarks */
    float lx = fmodf(fabsf(x), 107.0f) - 30.0f;
    float ly = fmodf(fabsf(y), 89.0f) - 27.0f;
    s += 52.0f * expf(-(lx * lx + ly * ly) / 22.0f);
    if (s < 5.0f) s = 5.0f;
    if (s > 250.0f) s = 250.0f;
    return s;
}

static float sample_supersampled(float sx, float sy) {
    float acc = 0.0f;
    for (int32_t oy = -1; oy <= 1; ++oy) {
        for (int32_t ox = -1; ox <= 1; ++ox) {
            acc += eval_rich_scene(sx + (float)ox * 0.33f, sy + (float)oy * 0.33f);
        }
    }
    return acc / 9.0f;
}

static void render_scene_gray8(uint8_t *gray, uint32_t w, uint32_t h,
                               float shift_x, float shift_y, float rot_rad) {
    float cx = 0.5f * (float)w;
    float cy = 0.5f * (float)h;
    float cs = cosf(rot_rad);
    float sn = sinf(rot_rad);
    for (uint32_t y = 0u; y < h; ++y) {
        float dy = (float)y - cy;
        for (uint32_t x = 0u; x < w; ++x) {
            float dx = (float)x - cx;
            float sx = cx + (cs * dx + sn * dy) - shift_x;
            float sy = cy + (-sn * dx + cs * dy) - shift_y;
            float v = sample_supersampled(sx, sy);
            gray[(size_t)y * w + x] = (uint8_t)lroundf(v);
        }
    }
}

static void render_scene_rgba8(uint8_t *rgba, uint32_t w, uint32_t h,
                               float shift_x, float shift_y, float rot_rad) {
    float cx = 0.5f * (float)w;
    float cy = 0.5f * (float)h;
    float cs = cosf(rot_rad);
    float sn = sinf(rot_rad);
    for (uint32_t y = 0u; y < h; ++y) {
        float dy = (float)y - cy;
        for (uint32_t x = 0u; x < w; ++x) {
            float dx = (float)x - cx;
            float sx = cx + (cs * dx + sn * dy) - shift_x;
            float sy = cy + (-sn * dx + cs * dy) - shift_y;
            float v = sample_supersampled(sx, sy);
            uint8_t u = (uint8_t)lroundf(v);
            size_t p = ((size_t)y * w + x) * 4u;
            rgba[p + 0u] = u;
            rgba[p + 1u] = u;
            rgba[p + 2u] = u;
            rgba[p + 3u] = 255u;
        }
    }
}

static int compare_floats(const void *a, const void *b) {
    float fa = *(const float *)a;
    float fb = *(const float *)b;
    return (fa > fb) - (fa < fb);
}

static float median_flow(const BloomKltCorner *c, uint32_t n, bool axis_y) {
    float vals[BLOOM_KLT_MAX_CORNERS];
    uint32_t k = 0u;
    for (uint32_t i = 0u; i < n && k < BLOOM_KLT_MAX_CORNERS; ++i) {
        if (c[i].status == (uint8_t)BLOOM_KLT_STATUS_TRACKED) {
            vals[k++] = axis_y ? c[i].dy : c[i].dx;
        }
    }
    if (k == 0u) return 0.0f;
    qsort(vals, k, sizeof(float), compare_floats);
    return vals[k / 2u];
}

static int test_klt_pyramidal(void) {
    const uint32_t W = 320u, H = 240u;
    uint8_t *g0 = (uint8_t *)malloc((size_t)W * H);
    uint8_t *g1 = (uint8_t *)malloc((size_t)W * H);
    uint8_t *g2 = (uint8_t *)malloc((size_t)W * H);
    uint8_t *rgba0 = (uint8_t *)malloc((size_t)W * H * 4u);
    uint8_t *rgba1 = (uint8_t *)malloc((size_t)W * H * 4u);
    ASSERT_TRUE(g0 && g1 && g2 && rgba0 && rgba1);

    /* Guard fail-closed checks */
    bloom_klt_init(&g_klt, NULL);
    ASSERT_TRUE(bloom_klt_step_gray8(&g_klt, g0, 0u, H) == 0u);
    ASSERT_TRUE(bloom_klt_step_gray8(&g_klt, g0, W, 0u) == 0u);
    ASSERT_TRUE(bloom_klt_step_gray8(&g_klt, g0, 8193u, H) == 0u);
    ASSERT_TRUE(bloom_klt_step_rgba8(&g_klt, NULL, W, H) == 0u);

    /* Sub-pixel + multi-level pyramidal shift */
    render_scene_gray8(g0, W, H, 0.0f, 0.0f, 0.0f);
    render_scene_gray8(g1, W, H, 2.35f, -1.65f, 0.0f);
    render_scene_gray8(g2, W, H, 2.35f + 9.50f, -1.65f + 6.25f, 0.0f);

    /* Standalone FAST detector check */
    BloomKltConfig fast_cfg = {0};
    fast_cfg.corner_mode = BLOOM_KLT_CORNER_FAST;
    fast_cfg.max_corners = 64u;
    fast_cfg.fast_thresh = 10.0f;
    fast_cfg.min_dist = 10.0f;
    bloom_klt_init(&g_klt, &fast_cfg);
    BloomKltCorner fast_pts[64];
    uint32_t nf = bloom_klt_detect_corners_gray8(&g_klt, g0, W, H, fast_pts, 64u);
    ASSERT_TRUE(nf >= 24u);

    /* Shi-Tomasi + 3-level Pyramidal LK */
    BloomKltConfig cfg = {0};
    cfg.corner_mode = BLOOM_KLT_CORNER_FAST_SHITOMASI;
    cfg.max_corners = 96u;
    cfg.win_half = 3u;
    cfg.max_iters = 12u;
    cfg.min_dist = 12.0f;
    cfg.min_eig_thresh = 10.0f;
    cfg.fast_thresh = 10.0f;
    cfg.err_thresh = 28.0f;
    cfg.fb_err_thresh = 1.5f;
    bloom_klt_init(&g_klt, &cfg);

    uint32_t t0 = bloom_klt_step_gray8(&g_klt, g0, W, H);
    ASSERT_TRUE(t0 == 0u);
    ASSERT_TRUE(g_klt.num_corners >= 40u);

    uint32_t t1 = bloom_klt_step_gray8(&g_klt, g1, W, H);
    ASSERT_TRUE(t1 >= 35u);
    float mdx1 = median_flow(g_klt.corners, g_klt.num_corners, false);
    float mdy1 = median_flow(g_klt.corners, g_klt.num_corners, true);
    if (fabsf(mdx1 - 2.35f) >= 0.15f || fabsf(mdy1 - (-1.65f)) >= 0.15f) {
        fprintf(stderr, "KLT debug t1=%u mdx1=%.4f mdy1=%.4f\n", t1, mdx1, mdy1);
        for (uint32_t i = 0u; i < 8u && i < g_klt.num_corners; ++i) {
            fprintf(stderr, "  c[%u] st=%u (%.2f,%.2f)->(%.2f,%.2f) d=(%.3f,%.3f) err=%.2f\n",
                    i, g_klt.corners[i].status, g_klt.corners[i].prev_x, g_klt.corners[i].prev_y,
                    g_klt.corners[i].x, g_klt.corners[i].y, g_klt.corners[i].dx, g_klt.corners[i].dy,
                    g_klt.corners[i].error);
        }
    }
    ASSERT_TRUE(fabsf(mdx1 - 2.35f) < 0.15f);
    ASSERT_TRUE(fabsf(mdy1 - (-1.65f)) < 0.15f);

    /* Large 11.4 px jump testing coarse-to-fine 3-level pyramid */
    uint32_t t2 = bloom_klt_step_gray8(&g_klt, g2, W, H);
    ASSERT_TRUE(t2 >= 30u);
    float mdx2 = median_flow(g_klt.corners, g_klt.num_corners, false);
    float mdy2 = median_flow(g_klt.corners, g_klt.num_corners, true);
    if (fabsf(mdx2 - 9.50f) >= 0.25f || fabsf(mdy2 - 6.25f) >= 0.25f) {
        fprintf(stderr, "KLT jump debug t2=%u mdx2=%.4f mdy2=%.4f\n", t2, mdx2, mdy2);
    }
    ASSERT_TRUE(fabsf(mdx2 - 9.50f) < 0.25f);
    ASSERT_TRUE(fabsf(mdy2 - 6.25f) < 0.25f);

    /* RGBA8 rotation + translation test */
    bloom_klt_reset(&g_klt);
    render_scene_rgba8(rgba0, W, H, 0.0f, 0.0f, 0.0f);
    render_scene_rgba8(rgba1, W, H, 3.0f, -2.0f, 0.04f);
    ASSERT_TRUE(bloom_klt_step_rgba8(&g_klt, rgba0, W, H) == 0u);
    uint32_t tr = bloom_klt_step_rgba8(&g_klt, rgba1, W, H);
    ASSERT_TRUE(tr >= 30u);

    BloomEisMotion mot;
    BloomEisConfig ecfg = {0};
    ecfg.model = BLOOM_EIS_MODEL_RIGID;
    ecfg.ransac_iters = 80u;
    ecfg.inlier_thresh = 1.5f;
    ASSERT_TRUE(bloom_eis_estimate_motion(g_klt.corners, g_klt.num_corners, &ecfg, &mot));
    ASSERT_TRUE(mot.inliers >= 25u);
    ASSERT_TRUE(fabsf(mot.dtheta_rad - (-0.04f)) < 0.006f ||
                fabsf(mot.dtheta_rad - 0.04f) < 0.006f);
    /* Pure Shi-Tomasi corner mode + 800x600 (>640x480) downsampled scaling test */
    BloomKltConfig st_cfg = cfg;
    st_cfg.corner_mode = BLOOM_KLT_CORNER_SHITOMASI;
    bloom_klt_init(&g_klt, &st_cfg);
    uint8_t *big0 = (uint8_t *)malloc(800u * 600u);
    uint8_t *big1 = (uint8_t *)malloc(800u * 600u);
    ASSERT_TRUE(big0 && big1);
    render_scene_gray8(big0, 800u, 600u, 0.0f, 0.0f, 0.0f);
    render_scene_gray8(big1, 800u, 600u, 4.0f, -3.0f, 0.0f);
    ASSERT_TRUE(bloom_klt_step_gray8(&g_klt, big0, 800u, 600u) == 0u);
    uint32_t tb = bloom_klt_step_gray8(&g_klt, big1, 800u, 600u);
    ASSERT_TRUE(tb >= 30u);
    float bdx = median_flow(g_klt.corners, g_klt.num_corners, false);
    float bdy = median_flow(g_klt.corners, g_klt.num_corners, true);
    ASSERT_TRUE(fabsf(bdx - 4.0f) < 0.35f && fabsf(bdy - (-3.0f)) < 0.35f);
    free(big0);
    free(big1);

    printf("[PASS] KLT (FAST + Shi-Tomasi + 3-lvl LK): subpix=(%.2f,%.2f), jump=(%.2f,%.2f), rot_inl=%u/%u\n",
           mdx1, mdy1, mdx2, mdy2, mot.inliers, mot.total_pairs);

    free(g0);
    free(g1);
    free(g2);
    free(rgba0);
    free(rgba1);
    return 0;
}

static int test_eis_ransac_and_stabilization(void) {
    /* 1. Synthetic Rigid RANSAC with 25% wild outliers */
    BloomKltCorner pts[64];
    memset(pts, 0, sizeof(pts));
    const float gt_dx = 6.4f;
    const float gt_dy = -3.8f;
    const float gt_th = 0.052f;
    float cs = cosf(gt_th);
    float sn = sinf(gt_th);

    for (uint32_t i = 0u; i < 64u; ++i) {
        float px = 20.0f + (float)(i % 8u) * 35.0f;
        float py = 20.0f + (float)(i / 8u) * 26.0f;
        pts[i].prev_x = px;
        pts[i].prev_y = py;
        if ((i % 4u) == 0u) {
            /* 25% gross outliers */
            pts[i].x = px + 42.0f;
            pts[i].y = py - 37.0f;
        } else {
            pts[i].x = cs * px - sn * py + gt_dx;
            pts[i].y = sn * px + cs * py + gt_dy;
        }
        pts[i].dx = pts[i].x - pts[i].prev_x;
        pts[i].dy = pts[i].y - pts[i].prev_y;
        pts[i].status = (uint8_t)BLOOM_KLT_STATUS_TRACKED;
    }

    BloomEisConfig cfg = {0};
    cfg.model = BLOOM_EIS_MODEL_RIGID;
    cfg.ransac_iters = 96u;
    cfg.inlier_thresh = 1.0f;
    BloomEisMotion mot;
    ASSERT_TRUE(bloom_eis_estimate_motion(pts, 64u, &cfg, &mot));
    ASSERT_TRUE(mot.inliers == 48u);
    ASSERT_TRUE(fabsf(mot.dx - gt_dx) < 0.05f);
    ASSERT_TRUE(fabsf(mot.dy - gt_dy) < 0.05f);
    ASSERT_TRUE(fabsf(mot.dtheta_rad - gt_th) < 0.002f);
    ASSERT_TRUE(mot.rms_err_px < 0.05f);

    /* 2. Synthetic Similarity RANSAC (scale=1.08) */
    const float gt_sc = 1.08f;
    for (uint32_t i = 0u; i < 64u; ++i) {
        if ((i % 4u) != 0u) {
            float px = pts[i].prev_x;
            float py = pts[i].prev_y;
            pts[i].x = gt_sc * (cs * px - sn * py) + 3.0f;
            pts[i].y = gt_sc * (sn * px + cs * py) - 2.0f;
        }
    }
    cfg.model = BLOOM_EIS_MODEL_SIMILARITY;
    ASSERT_TRUE(bloom_eis_estimate_motion(pts, 64u, &cfg, &mot));
    ASSERT_TRUE(mot.inliers == 48u);
    ASSERT_TRUE(fabsf(mot.scale - gt_sc) < 0.002f);
    float sim_scale_measured = mot.scale;

    /* 3. End-to-end EIS stabilization on jittering RGBA8 video */
    const uint32_t W = 240u, H = 180u;
    uint8_t *raw = (uint8_t *)malloc((size_t)W * H * 4u);
    uint8_t *stab = (uint8_t *)malloc((size_t)W * H * 4u);
    uint8_t *prev_stab = (uint8_t *)malloc((size_t)W * H * 4u);
    ASSERT_TRUE(raw && stab && prev_stab);

    bloom_klt_init(&g_klt, NULL);
    BloomEisConfig eis_cfg = {0};
    eis_cfg.model = BLOOM_EIS_MODEL_RIGID;
    eis_cfg.smooth_alpha = 0.12f;
    eis_cfg.max_shift_px = 40.0f;
    eis_cfg.max_rot_rad = 0.2f;
    bloom_eis_init(&g_eis, &eis_cfg);

    double raw_diff_sum = 0.0;
    double stab_diff_sum = 0.0;
    uint8_t *prev_raw = (uint8_t *)malloc((size_t)W * H * 4u);
    ASSERT_TRUE(prev_raw != NULL);

    for (uint32_t f = 0u; f < 10u; ++f) {
        /* Alternating +/- 5.5 px jitter */
        float jx = (f % 2u == 0u) ? -5.5f : 5.5f;
        float jy = (f % 2u == 0u) ? 4.0f : -4.0f;
        float jr = (f % 2u == 0u) ? -0.025f : 0.025f;
        render_scene_rgba8(raw, W, H, jx, jy, jr);

        bloom_klt_step_rgba8(&g_klt, raw, W, H);
        bloom_eis_step(&g_eis, g_klt.corners, g_klt.num_corners, W, H, &mot);
        ASSERT_TRUE(bloom_eis_warp_rgba8(raw, stab, W, H, mot.stab_inv_2x3,
                                         BLOOM_EIS_BORDER_CLAMP));

        if (f >= 2u) {
            /* Measure interior pixel MAD (40..200 x 30..150) */
            for (uint32_t y = 30u; y < H - 30u; ++y) {
                for (uint32_t x = 40u; x < W - 40u; ++x) {
                    size_t p = ((size_t)y * W + x) * 4u;
                    raw_diff_sum += fabsf((float)raw[p] - (float)prev_raw[p]);
                    stab_diff_sum += fabsf((float)stab[p] - (float)prev_stab[p]);
                }
            }
        }
        memcpy(prev_raw, raw, (size_t)W * H * 4u);
        memcpy(prev_stab, stab, (size_t)W * H * 4u);
    }
    ASSERT_TRUE(stab_diff_sum < raw_diff_sum * 0.45);

    /* Affine inversion check */
    float inv_m[6];
    ASSERT_TRUE(bloom_eis_invert_affine(mot.affine_2x3, inv_m));
    float id00 = mot.affine_2x3[0] * inv_m[0] + mot.affine_2x3[1] * inv_m[3];
    float id01 = mot.affine_2x3[0] * inv_m[1] + mot.affine_2x3[1] * inv_m[4];
    float id02 = mot.affine_2x3[0] * inv_m[2] + mot.affine_2x3[1] * inv_m[5] + mot.affine_2x3[2];
    ASSERT_TRUE(fabsf(id00 - 1.0f) < 1e-4f && fabsf(id01) < 1e-4f && fabsf(id02) < 1e-3f);

    /* Translation RANSAC + Gray8 warp check */
    BloomEisConfig tcfg = cfg;
    tcfg.model = BLOOM_EIS_MODEL_TRANSLATION;
    for (uint32_t i = 0u; i < 64u; ++i) {
        if ((i % 4u) != 0u) {
            pts[i].x = pts[i].prev_x + 4.25f;
            pts[i].y = pts[i].prev_y - 2.75f;
        }
    }
    ASSERT_TRUE(bloom_eis_estimate_motion(pts, 64u, &tcfg, &mot));
    ASSERT_TRUE(mot.inliers == 48u);
    ASSERT_TRUE(fabsf(mot.dx - 4.25f) < 0.05f && fabsf(mot.dy - (-2.75f)) < 0.05f);

    uint8_t *g_src = (uint8_t *)malloc((size_t)W * H);
    uint8_t *g_dst = (uint8_t *)malloc((size_t)W * H);
    ASSERT_TRUE(g_src && g_dst);
    render_scene_gray8(g_src, W, H, 0.0f, 0.0f, 0.0f);
    float id_m[6] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    ASSERT_TRUE(bloom_eis_warp_gray8(g_src, g_dst, W, H, id_m, BLOOM_EIS_BORDER_ZERO));
    ASSERT_TRUE(memcmp(g_src, g_dst, (size_t)W * H) == 0);
    free(g_src);
    free(g_dst);

    printf("[PASS] RANSAC + EIS: rigid_inl=%u rms=%.3f px, sim_scale=%.3f, jitter_MAD_ratio=%.2f\n",
           mot.inliers, mot.rms_err_px, sim_scale_measured, stab_diff_sum / raw_diff_sum);

    free(prev_raw);
    free(raw);
    free(stab);
    free(prev_stab);
    return 0;
}

static void draw_mosse_scene(uint8_t *rgba, uint32_t w, uint32_t h,
                             float tcx, float tcy, float tw, float th, bool occluded) {
    /* Subtle low-contrast textured background */
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            float bg = 72.0f + 10.0f * sinf((float)x * 0.08f) * cosf((float)y * 0.09f);
            uint8_t u = (uint8_t)lroundf(bg);
            size_t p = ((size_t)y * w + x) * 4u;
            rgba[p + 0u] = u;
            rgba[p + 1u] = u;
            rgba[p + 2u] = u;
            rgba[p + 3u] = 255u;
        }
    }
    if (occluded) return;

    float x0 = tcx - 0.5f * tw;
    float x1 = tcx + 0.5f * tw;
    float y0 = tcy - 0.5f * th;
    float y1 = tcy + 0.5f * th;
    int32_t ix0 = (int32_t)floorf(x0);
    int32_t ix1 = (int32_t)ceilf(x1);
    int32_t iy0 = (int32_t)floorf(y0);
    int32_t iy1 = (int32_t)ceilf(y1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 >= (int32_t)w) ix1 = (int32_t)w - 1;
    if (iy1 >= (int32_t)h) iy1 = (int32_t)h - 1;

    for (int32_t y = iy0; y <= iy1; ++y) {
        for (int32_t x = ix0; x <= ix1; ++x) {
            float lx = (float)x - tcx;
            float ly = (float)y - tcy;
            float pat = 140.0f + 85.0f * cosf(lx * 0.38f) * cosf(ly * 0.42f);
            if (fabsf(lx) < 4.0f || fabsf(ly) < 4.0f) pat = 240.0f;
            if (pat < 10.0f) pat = 10.0f;
            if (pat > 250.0f) pat = 250.0f;
            uint8_t u = (uint8_t)lroundf(pat);
            size_t p = ((size_t)(uint32_t)y * w + (uint32_t)x) * 4u;
            rgba[p + 0u] = u;
            rgba[p + 1u] = (uint8_t)(u > 30u ? u - 20u : u);
            rgba[p + 2u] = 40u;
            rgba[p + 3u] = 255u;
        }
    }
}

static int test_mosse_gimbal_tracker(void) {
    const uint32_t W = 240u, H = 180u;
    uint8_t *rgba = (uint8_t *)malloc((size_t)W * H * 4u);
    ASSERT_TRUE(rgba != NULL);

    float gt_x = 70.0f;
    float gt_y = 60.0f;
    const float tw = 36.0f, th = 32.0f;

    bloom_mosse_init(&g_mosse, NULL);
    draw_mosse_scene(rgba, W, H, gt_x, gt_y, tw, th, false);
    ASSERT_TRUE(bloom_mosse_init_target_rgba8(&g_mosse, rgba, W, H, gt_x, gt_y, tw, th));

    BloomMosseResult res;
    float max_err = 0.0f;
    for (uint32_t f = 1u; f <= 14u; ++f) {
        gt_x += 3.25f;
        gt_y += 1.75f;
        draw_mosse_scene(rgba, W, H, gt_x, gt_y, tw, th, false);
        bool locked = bloom_mosse_step_rgba8(&g_mosse, rgba, W, H, &res);
        ASSERT_TRUE(locked);
        ASSERT_TRUE(res.psr >= 4.5f);
        float dx = res.cx - gt_x;
        float dy = res.cy - gt_y;
        float err = sqrtf(dx * dx + dy * dy);
        if (err > max_err) max_err = err;
        ASSERT_TRUE(err < 2.0f);
    }

    /* Verify gimbal error direction matches target position relative to center */
    ASSERT_TRUE(res.gimbal_err_x < 0.0f); /* 70 + 14*3.25 = 115.5 < 120 */
    ASSERT_TRUE(res.gimbal_err_y < 0.0f); /* 60 + 14*1.75 = 84.5 < 90 */

    /* Occlusion dropout -> locked=false, then target reappears -> re-locks */
    draw_mosse_scene(rgba, W, H, gt_x, gt_y, tw, th, true);
    bool occ_lock = bloom_mosse_step_rgba8(&g_mosse, rgba, W, H, &res);
    ASSERT_TRUE(!occ_lock && !res.locked);

    draw_mosse_scene(rgba, W, H, gt_x + 2.0f, gt_y - 1.5f, tw, th, false);
    bool relock = bloom_mosse_step_rgba8(&g_mosse, rgba, W, H, &res);
    ASSERT_TRUE(relock && res.locked);
    float rdx = res.cx - (gt_x + 2.0f);
    float rdy = res.cy - (gt_y - 1.5f);
    ASSERT_TRUE(sqrtf(rdx * rdx + rdy * rdy) < 2.0f);

    /* Gray8 MOSSE init & step check */
    uint8_t *g_mosse_buf = (uint8_t *)malloc((size_t)W * H);
    ASSERT_TRUE(g_mosse_buf != NULL);
    for (size_t i = 0u; i < (size_t)W * H; ++i) g_mosse_buf[i] = rgba[i * 4u];
    bloom_mosse_init(&g_mosse, NULL);
    ASSERT_TRUE(bloom_mosse_init_target_gray8(&g_mosse, g_mosse_buf, W, H,
                                              gt_x + 2.0f, gt_y - 1.5f, tw, th));
    ASSERT_TRUE(bloom_mosse_step_gray8(&g_mosse, g_mosse_buf, W, H, &res));
    ASSERT_TRUE(res.locked && res.psr >= 10.0f);
    free(g_mosse_buf);

    printf("[PASS] MOSSE 64x64 FFT gimbal lock: 14-frame max_err=%.3f px, psr=%.2f, occlusion_relock=OK\n",
           max_err, res.psr);

    free(rgba);
    return 0;
}

static void box_blur_3x3(const uint8_t *src, uint8_t *dst, uint32_t w, uint32_t h) {
    for (uint32_t y = 0u; y < h; ++y) {
        uint32_t ym = (y > 0u) ? (y - 1u) : 0u;
        uint32_t yp = (y + 1u < h) ? (y + 1u) : (h - 1u);
        for (uint32_t x = 0u; x < w; ++x) {
            uint32_t xm = (x > 0u) ? (x - 1u) : 0u;
            uint32_t xp = (x + 1u < w) ? (x + 1u) : (w - 1u);
            uint32_t s = 0u;
            s += src[(size_t)ym * w + xm] + src[(size_t)ym * w + x] + src[(size_t)ym * w + xp];
            s += src[(size_t)y * w + xm] + src[(size_t)y * w + x] + src[(size_t)y * w + xp];
            s += src[(size_t)yp * w + xm] + src[(size_t)yp * w + x] + src[(size_t)yp * w + xp];
            dst[(size_t)y * w + x] = (uint8_t)((s + 4u) / 9u);
        }
    }
}

static int test_cam_health_monitor(void) {
    const uint32_t W = 240u, H = 180u;
    uint8_t *sharp = (uint8_t *)malloc((size_t)W * H);
    uint8_t *blur_a = (uint8_t *)malloc((size_t)W * H);
    uint8_t *blur_b = (uint8_t *)malloc((size_t)W * H);
    uint8_t *rgba = (uint8_t *)malloc((size_t)W * H * 4u);
    ASSERT_TRUE(sharp && blur_a && blur_b && rgba);

    render_scene_gray8(sharp, W, H, 0.0f, 0.0f, 0.0f);
    /* Add crisp fine architectural grid lines for realistic high-frequency sharpness */
    for (uint32_t y = 8u; y + 8u < H; y += 16u) {
        for (uint32_t x = 8u; x + 8u < W; ++x) {
            if ((x % 16u) == 0u || (y % 16u) == 0u) {
                sharp[(size_t)y * W + x] = 240u;
            }
        }
    }
    bloom_cam_health_init(&g_health, NULL);

    BloomCamHealthReport rep;
    /* 4 warmup frames + 1 healthy verification frame */
    for (uint32_t f = 0u; f < 5u; ++f) {
        uint32_t fl = bloom_cam_health_step_gray8(&g_health, sharp, W, H, &rep);
        ASSERT_TRUE(fl == BLOOM_CAM_HEALTH_OK);
    }
    ASSERT_TRUE(rep.health_score > 0.90f);
    ASSERT_TRUE(rep.lap_var > 50.0f);
    float healthy_lap = rep.lap_var;

    /* Defocus test: multi-pass box blur */
    box_blur_3x3(sharp, blur_a, W, H);
    for (uint32_t p = 0u; p < 3u; ++p) {
        box_blur_3x3(blur_a, blur_b, W, H);
        memcpy(blur_a, blur_b, (size_t)W * H);
    }
    uint32_t def_flags = bloom_cam_health_step_gray8(&g_health, blur_a, W, H, &rep);
    ASSERT_TRUE((def_flags & BLOOM_CAM_HEALTH_DEFOCUS) != 0u);
    ASSERT_TRUE(rep.sharpness_ratio < 0.35f);
    float def_ratio_measured = rep.sharpness_ratio;

    /* Dark lens-cap occlusion test */
    memset(blur_a, 5u, (size_t)W * H);
    uint32_t dark_flags = bloom_cam_health_step_gray8(&g_health, blur_a, W, H, &rep);
    ASSERT_TRUE((dark_flags & BLOOM_CAM_HEALTH_DARK) != 0u);
    ASSERT_TRUE((dark_flags & BLOOM_CAM_HEALTH_OCCLUSION) != 0u);
    ASSERT_TRUE((dark_flags & BLOOM_CAM_HEALTH_TAMPER) != 0u);

    /* Overexposed blinding test */
    memset(rgba, 250u, (size_t)W * H * 4u);
    uint32_t bright_flags = bloom_cam_health_step_rgba8(&g_health, rgba, W, H, &rep);
    ASSERT_TRUE((bright_flags & BLOOM_CAM_HEALTH_OVEREXPOSED) != 0u);
    ASSERT_TRUE((bright_flags & BLOOM_CAM_HEALTH_OCCLUSION) != 0u);

    /* Tamper histogram shift (bright high-offset pattern) */
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            uint8_t v = (uint8_t)(210u + ((x ^ y) & 15u));
            blur_a[(size_t)y * W + x] = v;
        }
    }
    uint32_t tamp_flags = bloom_cam_health_step_gray8(&g_health, blur_a, W, H, &rep);
    ASSERT_TRUE((tamp_flags & BLOOM_CAM_HEALTH_TAMPER) != 0u);
    ASSERT_TRUE(rep.hist_shift > 0.45f);
    float tamp_hist_measured = rep.hist_shift;

    /* Reset baseline check */
    bloom_cam_health_reset_baseline(&g_health);
    for (uint32_t f = 0u; f < 5u; ++f) {
        ASSERT_TRUE(bloom_cam_health_step_gray8(&g_health, sharp, W, H, &rep) == BLOOM_CAM_HEALTH_OK);
    }

    printf("[PASS] Camera Health: sharp_lap=%.1f, defocus_ratio=%.2f, tamper_hist_shift=%.2f\n",
           healthy_lap, def_ratio_measured, tamp_hist_measured);

    free(sharp);
    free(blur_a);
    free(blur_b);
    free(rgba);
    return 0;
}

static int test_determinism(void) {
    const uint32_t W = 160u, H = 120u;
    uint8_t *f0 = (uint8_t *)malloc((size_t)W * H);
    uint8_t *f1 = (uint8_t *)malloc((size_t)W * H);
    ASSERT_TRUE(f0 && f1);
    render_scene_gray8(f0, W, H, 0.0f, 0.0f, 0.0f);
    render_scene_gray8(f1, W, H, 2.0f, -1.5f, 0.02f);

    BloomEisMotion m1, m2;
    bloom_klt_init(&g_klt, NULL);
    bloom_eis_init(&g_eis, NULL);
    bloom_klt_step_gray8(&g_klt, f0, W, H);
    bloom_klt_step_gray8(&g_klt, f1, W, H);
    bloom_eis_step(&g_eis, g_klt.corners, g_klt.num_corners, W, H, &m1);

    bloom_klt_init(&g_klt, NULL);
    bloom_eis_init(&g_eis, NULL);
    bloom_klt_step_gray8(&g_klt, f0, W, H);
    bloom_klt_step_gray8(&g_klt, f1, W, H);
    bloom_eis_step(&g_eis, g_klt.corners, g_klt.num_corners, W, H, &m2);

    ASSERT_TRUE(memcmp(&m1, &m2, sizeof(m1)) == 0);
    printf("[PASS] Bit-exact determinism verified\n");

    free(f0);
    free(f1);
    return 0;
}

int main(void) {
    if (test_klt_pyramidal() != 0) return 1;
    if (test_eis_ransac_and_stabilization() != 0) return 1;
    if (test_mosse_gimbal_tracker() != 0) return 1;
    if (test_cam_health_monitor() != 0) return 1;
    if (test_determinism() != 0) return 1;
    printf("ALL FLOW TRACK TESTS PASSED!\n");
    return 0;
}
