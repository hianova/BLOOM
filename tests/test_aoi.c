#include "bloom_aoi.h"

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

#define ASSERT_NEAR(a, b, tol)                                                          \
    do {                                                                                \
        float _va = (float)(a);                                                         \
        float _vb = (float)(b);                                                         \
        float _err = fabsf(_va - _vb);                                                  \
        if (!(_err <= (tol))) {                                                         \
            fprintf(stderr, "FAIL %s:%d: |%.5f - %.5f| = %.5f > %.5f\n",                \
                    __FILE__, __LINE__, (double)_va, (double)_vb, (double)_err,         \
                    (double)(tol));                                                     \
            return 1;                                                                   \
        }                                                                               \
    } while (0)

static BloomAoiCaliperScratch g_cal_sc;
static BloomAoiRansacScratch  g_ran_sc;
static BloomAoiMatchScratch   g_match_sc;
static BloomAoiGoldenScratch  g_gold_sc;

static uint8_t clamp_u8(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)lroundf(v);
}

static uint32_t test_rng(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *s = x;
    return x;
}

static void render_step_x(uint8_t *img, uint32_t w, uint32_t h,
                          float edge_x, float dark_v, float bright_v) {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            /* Anti-aliased pixel box coverage over [x - 0.5, x + 0.5]. */
            float lo = (float)x - 0.5f;
            float hi = (float)x + 0.5f;
            float cov = 0.0f;
            if (edge_x <= lo) cov = 1.0f;
            else if (edge_x >= hi) cov = 0.0f;
            else cov = hi - edge_x;
            img[(size_t)y * (size_t)w + (size_t)x] = clamp_u8(dark_v + cov * (bright_v - dark_v));
        }
    }
}

static void render_angled_edge(uint8_t *img, uint32_t w, uint32_t h,
                               float nx, float ny, float d0,
                               float low_v, float high_v) {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            float signed_d = nx * (float)x + ny * (float)y - d0;
            float t = 0.5f * (1.0f + tanhf(signed_d / 0.65f));
            img[(size_t)y * (size_t)w + (size_t)x] = clamp_u8(low_v + t * (high_v - low_v));
        }
    }
}

static void render_circle(uint8_t *img, uint32_t w, uint32_t h,
                          float cx, float cy, float rad,
                          float bg_v, float fg_v) {
    for (uint32_t y = 0u; y < h; ++y) {
        for (uint32_t x = 0u; x < w; ++x) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float dist = sqrtf(dx * dx + dy * dy);
            float t = 0.5f * (1.0f + tanhf((rad - dist) / 0.65f));
            img[(size_t)y * (size_t)w + (size_t)x] = clamp_u8(bg_v + t * (fg_v - bg_v));
        }
    }
}

static void render_fiducial_scene(uint8_t *img, uint32_t w, uint32_t h,
                                  float dx, float dy, float ang,
                                  float gain, float bias) {
    float cx = 0.5f * (float)(w - 1u);
    float cy = 0.5f * (float)(h - 1u);
    float ca = cosf(ang);
    float sa = sinf(ang);

    for (uint32_t y = 0u; y < h; ++y) {
        float ry = (float)y - cy;
        for (uint32_t x = 0u; x < w; ++x) {
            float rx = (float)x - cx;
            /* Inverse map sample pixel (x,y) back to golden frame if shifted/rotated. */
            float gx = cx + (rx - dx) * ca + (ry - dy) * sa;
            float gy = cy - (rx - dx) * sa + (ry - dy) * ca;

            float val = 48.0f + 0.08f * gx + 0.04f * gy;
            /* Board traces + rectangular IC pads + alignment crosshair. */
            if (gx > 35.0f && gx < 285.0f && gy > 30.0f && gy < 210.0f) {
                float d_rect = fmaxf(fabsf(gx - 160.0f) - 95.0f, fabsf(gy - 120.0f) - 65.0f);
                float mask = 0.5f * (1.0f - tanhf(d_rect / 0.8f));
                val += mask * 45.0f;
            }
            /* Grid of bright solder pads */
            for (int py = 0; py < 3; ++py) {
                for (int px = 0; px < 4; ++px) {
                    float pcx = 75.0f + (float)px * 56.0f;
                    float pcy = 70.0f + (float)py * 50.0f;
                    float dr = fmaxf(fabsf(gx - pcx) - 10.0f, fabsf(gy - pcy) - 7.0f);
                    val += 0.5f * (1.0f - tanhf(dr / 0.7f)) * 110.0f;
                }
            }
            /* Circular fiducial mark */
            float fdx = gx - 50.0f;
            float fdy = gy - 45.0f;
            float fd = sqrtf(fdx * fdx + fdy * fdy) - 9.0f;
            val += 0.5f * (1.0f - tanhf(fd / 0.7f)) * 130.0f;

            img[(size_t)y * (size_t)w + (size_t)x] = clamp_u8(gain * val + bias);
        }
    }
}

static void render_template_patch(uint8_t *tmpl, uint32_t tw, uint32_t th,
                                  float sub_ox, float sub_oy) {
    float tcx = 0.5f * (float)(tw - 1u) + sub_ox;
    float tcy = 0.5f * (float)(th - 1u) + sub_oy;
    for (uint32_t y = 0u; y < th; ++y) {
        for (uint32_t x = 0u; x < tw; ++x) {
            float dx = (float)x - tcx;
            float dy = (float)y - tcy;
            float val = 36.0f;
            /* Asymmetric L-bracket + inner circle fiducial */
            float b1 = fmaxf(fabsf(dx + 4.0f) - 12.0f, fabsf(dy) - 5.0f);
            float b2 = fmaxf(fabsf(dx + 10.0f) - 5.0f, fabsf(dy - 5.0f) - 10.0f);
            float c1 = sqrtf((dx - 6.0f) * (dx - 6.0f) + (dy + 3.0f) * (dy + 3.0f)) - 5.5f;
            float m1 = 0.5f * (1.0f - tanhf(b1 / 0.7f));
            float m2 = 0.5f * (1.0f - tanhf(b2 / 0.7f));
            float mc = 0.5f * (1.0f - tanhf(c1 / 0.7f));
            float m = fmaxf(fmaxf(m1, m2), mc);
            val += m * 175.0f;
            tmpl[(size_t)y * (size_t)tw + (size_t)x] = clamp_u8(val);
        }
    }
}

static int test_caliper_subpixel(void) {
    const uint32_t W = 256u, H = 64u;
    uint8_t *img = (uint8_t *)malloc((size_t)W * (size_t)H);
    ASSERT_TRUE(img != NULL);

    /* 1. Sub-pixel stepped edge positions (< 0.1 px accuracy requirement). */
    const float targets[5] = {40.37f, 75.83f, 110.12f, 155.50f, 198.91f};
    for (int i = 0; i < 5; ++i) {
        render_step_x(img, W, H, targets[i], 30.0f, 215.0f);
        BloomAoiCaliperSpec spec = {0};
        spec.x0 = 10.0f;
        spec.y0 = 32.0f;
        spec.x1 = 240.0f;
        spec.y1 = 32.0f;
        spec.rake_width = 5.0f;
        spec.sigma = 1.2f;
        spec.min_contrast = 20.0f;
        spec.polarity = BLOOM_AOI_POLARITY_RISING;

        BloomAoiEdge edges[8];
        uint32_t cnt = 0u;
        ASSERT_TRUE(bloom_aoi_caliper_edges(img, W, H, &spec, &g_cal_sc, edges, 8u, &cnt));
        ASSERT_TRUE(cnt == 1u);
        ASSERT_NEAR(edges[0].x, targets[i], 0.05f);
        ASSERT_TRUE(edges[0].polarity == BLOOM_AOI_POLARITY_RISING);
    }

    /* 2. Multi-edge bar measurement (rising + falling) + polarity filter. */
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            float lo = (float)x - 0.5f;
            float hi = (float)x + 0.5f;
            float e0 = 60.28f;
            float e1 = 142.73f;
            float c0 = (e0 <= lo) ? 1.0f : ((e0 >= hi) ? 0.0f : (hi - e0));
            float c1 = (e1 <= lo) ? 0.0f : ((e1 >= hi) ? 1.0f : (e1 - lo));
            float cov = c0 * c1;
            img[(size_t)y * (size_t)W + (size_t)x] = clamp_u8(25.0f + cov * 190.0f);
        }
    }
    BloomAoiCaliperSpec bar_spec = {0};
    bar_spec.x0 = 20.0f;
    bar_spec.y0 = 32.0f;
    bar_spec.x1 = 220.0f;
    bar_spec.y1 = 32.0f;
    bar_spec.rake_width = 7.0f;
    bar_spec.sigma = 1.3f;
    bar_spec.min_contrast = 20.0f;
    bar_spec.polarity = BLOOM_AOI_POLARITY_ANY;

    BloomAoiEdge bar_edges[8];
    uint32_t bar_cnt = 0u;
    ASSERT_TRUE(bloom_aoi_caliper_edges(img, W, H, &bar_spec, &g_cal_sc, bar_edges, 8u, &bar_cnt));
    ASSERT_TRUE(bar_cnt == 2u);
    ASSERT_NEAR(bar_edges[0].x, 60.28f, 0.05f);
    ASSERT_TRUE(bar_edges[0].polarity == BLOOM_AOI_POLARITY_RISING);
    ASSERT_NEAR(bar_edges[1].x, 142.73f, 0.05f);
    ASSERT_TRUE(bar_edges[1].polarity == BLOOM_AOI_POLARITY_FALLING);
    ASSERT_NEAR(bar_edges[1].x - bar_edges[0].x, 142.73f - 60.28f, 0.06f);

    /* 3. 2D Rake + noise suppression (< 0.1 px accuracy). */
    render_step_x(img, W, H, 128.64f, 40.0f, 200.0f);
    uint32_t seed = 0x12345678u;
    for (size_t i = 0u; i < (size_t)W * (size_t)H; ++i) {
        int32_t n = (int32_t)(test_rng(&seed) % 17u) - 8;
        img[i] = clamp_u8((float)((int32_t)img[i] + n));
    }
    bar_spec.rake_width = 15.0f;
    bar_spec.polarity = BLOOM_AOI_POLARITY_RISING;
    ASSERT_TRUE(bloom_aoi_caliper_edges(img, W, H, &bar_spec, &g_cal_sc, bar_edges, 8u, &bar_cnt));
    ASSERT_TRUE(bar_cnt >= 1u);
    ASSERT_NEAR(bar_edges[0].x, 128.64f, 0.08f);

    free(img);
    return 0;
}

static int test_ransac_line_and_circle(void) {
    /* 1. End-to-end 2D rake caliper -> RANSAC angled line metrology + tolerances. */
    const uint32_t W = 256u, H = 256u;
    uint8_t *img = (uint8_t *)malloc((size_t)W * (size_t)H);
    ASSERT_TRUE(img != NULL);

    float true_ang = 0.42f; /* ~24 deg tangent */
    float tx = cosf(true_ang), ty = sinf(true_ang);
    float nx = -ty, ny = tx;
    float d0 = nx * 128.35f + ny * 124.70f;
    render_angled_edge(img, W, H, nx, ny, d0, 35.0f, 210.0f);

    BloomAoiCaliperSpec rake_spec = {0};
    rake_spec.x0 = 128.0f - nx * 40.0f;
    rake_spec.y0 = 124.0f - ny * 40.0f;
    rake_spec.x1 = 128.0f + nx * 40.0f;
    rake_spec.y1 = 124.0f + ny * 40.0f;
    rake_spec.rake_width = 3.0f;
    rake_spec.sigma = 1.2f;
    rake_spec.min_contrast = 20.0f;
    rake_spec.polarity = BLOOM_AOI_POLARITY_RISING;

    BloomAoiPoint2f pts[64];
    uint32_t npts = 0u;
    ASSERT_TRUE(bloom_aoi_caliper_rake(img, W, H, &rake_spec, 110.0f, 24u,
                                       &g_cal_sc, pts, 64u, &npts));
    ASSERT_TRUE(npts >= 20u);

    /* Inject 5 gross outliers to exercise RANSAC rejection. */
    pts[npts++] = (BloomAoiPoint2f){20.0f, 210.0f};
    pts[npts++] = (BloomAoiPoint2f){220.0f, 30.0f};
    pts[npts++] = (BloomAoiPoint2f){50.0f, 40.0f};
    pts[npts++] = (BloomAoiPoint2f){200.0f, 220.0f};
    pts[npts++] = (BloomAoiPoint2f){128.0f, 20.0f};

    BloomAoiLineFitOpts lopts = {0};
    lopts.inlier_thresh_px = 0.5f;
    lopts.tol.max_rms_err_px = 0.12f;
    lopts.tol.min_inlier_count = 18u;
    lopts.tol.check_angle = true;
    lopts.tol.nominal_angle_rad = true_ang;
    lopts.tol.angle_tol_rad = 0.008f;
    lopts.tol.check_offset = true;
    lopts.tol.ref_x = 128.35f;
    lopts.tol.ref_y = 124.70f;
    lopts.tol.nominal_offset_px = 0.0f;
    lopts.tol.offset_tol_px = 0.12f;

    BloomAoiLineFitResult lres;
    ASSERT_TRUE(bloom_aoi_fit_line(pts, npts, &lopts, &g_ran_sc, &lres));
    ASSERT_TRUE(lres.valid && lres.passed);
    ASSERT_TRUE(lres.fail_flags == BLOOM_AOI_TOL_OK);
    ASSERT_NEAR(lres.angle_rad, true_ang, 0.005f);
    ASSERT_TRUE(lres.rms_err_px < 0.08f);

    /* Verify tolerance FAIL detection on tight angle & offset limits. */
    lopts.tol.nominal_angle_rad = true_ang + 0.15f;
    lopts.tol.angle_tol_rad = 0.02f;
    lopts.tol.nominal_offset_px = 5.0f;
    lopts.tol.offset_tol_px = 0.5f;
    ASSERT_TRUE(bloom_aoi_fit_line(pts, npts, &lopts, &g_ran_sc, &lres));
    ASSERT_TRUE(lres.valid && !lres.passed);
    ASSERT_TRUE((lres.fail_flags & BLOOM_AOI_TOL_FAIL_ANGLE) != 0u);
    ASSERT_TRUE((lres.fail_flags & BLOOM_AOI_TOL_FAIL_OFFSET) != 0u);

    /* 2. Vertical line singularity test (x = 123.45). */
    BloomAoiPoint2f vpts[6] = {
        {123.45f, 10.0f}, {123.45f, 30.0f}, {123.45f, 50.0f},
        {123.45f, 70.0f}, {123.45f, 90.0f}, {200.00f, 50.0f}
    };
    ASSERT_TRUE(bloom_aoi_fit_line(vpts, 6u, NULL, NULL, &lres));
    ASSERT_TRUE(lres.valid && lres.inlier_count == 5u);
    ASSERT_NEAR(fabsf(lres.a), 1.0f, 1e-4f);
    ASSERT_NEAR(fabsf(lres.c), 123.45f, 0.02f);

    /* 3. End-to-end Radial Spoke Caliper -> RANSAC + Gauss-Newton Circle Metrology. */
    const float c_cx = 131.42f, c_cy = 119.68f, c_rad = 48.35f;
    render_circle(img, W, H, c_cx, c_cy, c_rad, 30.0f, 215.0f);

    BloomAoiPoint2f cpts[64];
    uint32_t cnpts = 0u;
    /* Partial arc (240 degrees) to ensure geometric GN avoids algebraic arc bias. */
    ASSERT_TRUE(bloom_aoi_caliper_radial(img, W, H, 130.0f, 121.0f, 25.0f, 72.0f,
                                         0.1f, 4.3f, 32u, NULL, &g_cal_sc,
                                         cpts, 64u, &cnpts));
    ASSERT_TRUE(cnpts >= 28u);
    cpts[cnpts++] = (BloomAoiPoint2f){10.0f, 10.0f};
    cpts[cnpts++] = (BloomAoiPoint2f){240.0f, 230.0f};
    cpts[cnpts++] = (BloomAoiPoint2f){130.0f, 120.0f};

    BloomAoiCircleFitOpts copts = {0};
    copts.inlier_thresh_px = 0.5f;
    copts.min_radius_px = 10.0f;
    copts.max_radius_px = 120.0f;
    copts.tol.max_rms_err_px = 0.12f;
    copts.tol.min_inlier_count = 24u;
    copts.tol.nominal_radius_px = c_rad;
    copts.tol.radius_tol_px = 0.15f;
    copts.tol.nominal_cx = c_cx;
    copts.tol.nominal_cy = c_cy;
    copts.tol.center_tol_px = 0.15f;

    BloomAoiCircleFitResult cres, cres2;
    ASSERT_TRUE(bloom_aoi_fit_circle(cpts, cnpts, &copts, &g_ran_sc, &cres));
    ASSERT_TRUE(cres.valid && cres.passed);
    ASSERT_NEAR(cres.cx, c_cx, 0.10f);
    ASSERT_NEAR(cres.cy, c_cy, 0.10f);
    ASSERT_NEAR(cres.radius, c_rad, 0.10f);
    ASSERT_TRUE(cres.rms_err_px < 0.08f);

    /* Determinism check */
    ASSERT_TRUE(bloom_aoi_fit_circle(cpts, cnpts, &copts, &g_ran_sc, &cres2));
    ASSERT_TRUE(memcmp(&cres, &cres2, sizeof(cres)) == 0);

    /* Tolerance FAIL check */
    copts.tol.nominal_radius_px = c_rad + 2.0f;
    copts.tol.radius_tol_px = 0.5f;
    ASSERT_TRUE(bloom_aoi_fit_circle(cpts, cnpts, &copts, NULL, &cres));
    ASSERT_TRUE(cres.valid && !cres.passed);
    ASSERT_TRUE((cres.fail_flags & BLOOM_AOI_TOL_FAIL_RADIUS) != 0u);

    free(img);
    return 0;
}

static int test_pyramid_template_matching(void) {
    const uint32_t IW = 256u, IH = 192u;
    const uint32_t TW = 41u, TH = 41u;
    uint8_t *img = (uint8_t *)malloc((size_t)IW * (size_t)IH);
    uint8_t *tmpl = (uint8_t *)malloc((size_t)TW * (size_t)TH);
    ASSERT_TRUE(img != NULL && tmpl != NULL);

    render_template_patch(tmpl, TW, TH, 0.0f, 0.0f);

    /* 1. Sub-pixel translation + illumination change across HYBRID, GRAD_ORIENT, ZNCC. */
    const float true_cx = 164.36f;
    const float true_cy = 109.72f;
    for (uint32_t y = 0u; y < IH; ++y) {
        for (uint32_t x = 0u; x < IW; ++x) {
            float bg = 55.0f + 0.06f * (float)x;
            float dx = (float)x - true_cx;
            float dy = (float)y - true_cy;
            float b1 = fmaxf(fabsf(dx + 4.0f) - 12.0f, fabsf(dy) - 5.0f);
            float b2 = fmaxf(fabsf(dx + 10.0f) - 5.0f, fabsf(dy - 5.0f) - 10.0f);
            float c1 = sqrtf((dx - 6.0f) * (dx - 6.0f) + (dy + 3.0f) * (dy + 3.0f)) - 5.5f;
            float m1 = 0.5f * (1.0f - tanhf(b1 / 0.7f));
            float m2 = 0.5f * (1.0f - tanhf(b2 / 0.7f));
            float mc = 0.5f * (1.0f - tanhf(c1 / 0.7f));
            float m = fmaxf(fmaxf(m1, m2), mc);
            img[(size_t)y * (size_t)IW + (size_t)x] = clamp_u8(bg + m * 130.0f);
        }
    }

    BloomAoiMatchMode modes[3] = {
        BLOOM_AOI_MATCH_HYBRID,
        BLOOM_AOI_MATCH_GRAD_ORIENT,
        BLOOM_AOI_MATCH_ZNCC
    };
    for (int m = 0; m < 3; ++m) {
        BloomAoiMatchOpts mopts = {0};
        mopts.mode = modes[m];
        mopts.min_score = 0.65f;
        mopts.num_levels = 3u;
        BloomAoiMatchResult mres;
        ASSERT_TRUE(bloom_aoi_match_template(img, IW, IH, tmpl, TW, TH,
                                             &mopts, &g_match_sc, &mres));
        ASSERT_TRUE(mres.found);
        ASSERT_NEAR(mres.best.center_x, true_cx, 0.30f);
        ASSERT_NEAR(mres.best.center_y, true_cy, 0.30f);
        ASSERT_TRUE(mres.best.score >= 0.75f);
    }

    /* 2. Rotated + Multi-instance template matching. */
    const float rcx[2] = {78.0f, 192.0f};
    const float rcy[2] = {64.0f, 134.0f};
    const float rang = 0.18f;
    float ca = cosf(rang), sa = sinf(rang);
    memset(img, 36, (size_t)IW * (size_t)IH);
    for (uint32_t y = 0u; y < IH; ++y) {
        for (uint32_t x = 0u; x < IW; ++x) {
            float m_all = 0.0f;
            for (int k = 0; k < 2; ++k) {
                float ox = (float)x - rcx[k];
                float oy = (float)y - rcy[k];
                /* Rotate image coords back into template local frame */
                float dx = ox * ca + oy * sa;
                float dy = -ox * sa + oy * ca;
                float b1 = fmaxf(fabsf(dx + 4.0f) - 12.0f, fabsf(dy) - 5.0f);
                float b2 = fmaxf(fabsf(dx + 10.0f) - 5.0f, fabsf(dy - 5.0f) - 10.0f);
                float c1 = sqrtf((dx - 6.0f) * (dx - 6.0f) + (dy + 3.0f) * (dy + 3.0f)) - 5.5f;
                float m1 = 0.5f * (1.0f - tanhf(b1 / 0.7f));
                float m2 = 0.5f * (1.0f - tanhf(b2 / 0.7f));
                float mc = 0.5f * (1.0f - tanhf(c1 / 0.7f));
                m_all = fmaxf(m_all, fmaxf(fmaxf(m1, m2), mc));
            }
            img[(size_t)y * (size_t)IW + (size_t)x] = clamp_u8(36.0f + m_all * 175.0f);
        }
    }

    BloomAoiMatchOpts ropts = {0};
    ropts.mode = BLOOM_AOI_MATCH_HYBRID;
    ropts.min_score = 0.65f;
    ropts.angle_min_rad = -0.35f;
    ropts.angle_max_rad = 0.35f;
    ropts.num_levels = 3u;
    ropts.max_matches = 2u;
    BloomAoiMatchResult rres;
    ASSERT_TRUE(bloom_aoi_match_template(img, IW, IH, tmpl, TW, TH,
                                         &ropts, &g_match_sc, &rres));
    ASSERT_TRUE(rres.found && rres.num_matches == 2u);
    for (uint32_t i = 0u; i < rres.num_matches; ++i) {
        ASSERT_NEAR(rres.matches[i].angle_rad, rang, 0.03f);
        float d0 = sqrtf((rres.matches[i].center_x - rcx[0]) * (rres.matches[i].center_x - rcx[0]) +
                         (rres.matches[i].center_y - rcy[0]) * (rres.matches[i].center_y - rcy[0]));
        float d1 = sqrtf((rres.matches[i].center_x - rcx[1]) * (rres.matches[i].center_x - rcx[1]) +
                         (rres.matches[i].center_y - rcy[1]) * (rres.matches[i].center_y - rcy[1]));
        ASSERT_TRUE(fminf(d0, d1) < 0.5f);
    }

    /* 3. Absent template negative check. */
    memset(img, 80, (size_t)IW * (size_t)IH);
    ASSERT_TRUE(bloom_aoi_match_template(img, IW, IH, tmpl, TW, TH,
                                         &ropts, &g_match_sc, &rres));
    ASSERT_TRUE(!rres.found);

    free(tmpl);
    free(img);
    return 0;
}

static int test_golden_reference_inspection(void) {
    const uint32_t W = 320u, H = 240u;
    size_t pix = (size_t)W * (size_t)H;
    uint8_t *golden = (uint8_t *)malloc(pix);
    uint8_t *sample = (uint8_t *)malloc(pix);
    uint8_t *residual = (uint8_t *)malloc(pix);
    ASSERT_TRUE(golden != NULL && sample != NULL && residual != NULL);

    render_fiducial_scene(golden, W, H, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);

    /* 1. Defect-free shifted + rotated + brightness-shifted sample -> PASS. */
    const float sh_x = 4.35f;
    const float sh_y = -3.25f;
    const float rot_a = 0.032f;
    render_fiducial_scene(sample, W, H, sh_x, sh_y, rot_a, 1.12f, -10.0f);

    BloomAoiGoldenOpts gopts;
    bloom_aoi_golden_default_opts(&gopts);
    gopts.defect_thresh = 24.0f;
    gopts.min_defect_pixels = 6u;

    BloomAoiGoldenResult gres;
    ASSERT_TRUE(bloom_aoi_golden_diff(golden, sample, W, H, &gopts,
                                      &g_gold_sc, residual, &gres));
    ASSERT_TRUE(gres.valid);
    ASSERT_NEAR(gres.align_dx, sh_x, 0.20f);
    ASSERT_NEAR(gres.align_dy, sh_y, 0.20f);
    ASSERT_NEAR(gres.align_angle_rad, rot_a, 0.004f);
    ASSERT_TRUE(gres.passed && gres.num_defects == 0u);

    /* 2. Inject two real defects in golden-aligned coordinates onto the shifted/rotated sample:
     *    - Bright solder bridge around (103, 70), ~14x6
     *    - Dark missing pad around (187, 170), ~12x10 */
    float cx = 0.5f * (float)(W - 1u);
    float cy = 0.5f * (float)(H - 1u);
    float ca = cosf(rot_a), sa = sinf(rot_a);
    for (uint32_t y = 0u; y < H; ++y) {
        float ry = (float)y - cy;
        for (uint32_t x = 0u; x < W; ++x) {
            float rx = (float)x - cx;
            float gx = cx + (rx - sh_x) * ca + (ry - sh_y) * sa;
            float gy = cy - (rx - sh_x) * sa + (ry - sh_y) * ca;
            if (gx >= 96.0f && gx <= 110.0f && gy >= 67.0f && gy <= 73.0f) {
                sample[(size_t)y * (size_t)W + (size_t)x] = 245u;
            }
            if (gx >= 181.0f && gx <= 193.0f && gy >= 165.0f && gy <= 175.0f) {
                sample[(size_t)y * (size_t)W + (size_t)x] = 15u;
            }
        }
    }

    ASSERT_TRUE(bloom_aoi_golden_diff(golden, sample, W, H, &gopts,
                                      &g_gold_sc, residual, &gres));
    ASSERT_TRUE(gres.valid && !gres.passed);
    ASSERT_TRUE(gres.num_defects == 2u);

    bool found_bridge = false, found_missing = false;
    for (uint32_t i = 0u; i < gres.num_defects; ++i) {
        const BloomAoiDefectBox *b = &gres.defects[i];
        if (fabsf(b->cx - 103.0f) < 3.0f && fabsf(b->cy - 70.0f) < 3.0f) {
            found_bridge = true;
            ASSERT_TRUE(b->width >= 10u && b->height >= 4u);
        }
        if (fabsf(b->cx - 187.0f) < 3.0f && fabsf(b->cy - 170.0f) < 3.0f) {
            found_missing = true;
            ASSERT_TRUE(b->width >= 8u && b->height >= 6u);
        }
    }
    ASSERT_TRUE(found_bridge && found_missing);

    free(residual);
    free(sample);
    free(golden);
    return 0;
}

static int test_guards_and_rgba(void) {
    uint8_t rgba[16] = {
        255u, 0u, 0u, 255u,
        0u, 255u, 0u, 255u,
        0u, 0u, 255u, 255u,
        255u, 255u, 255u, 255u
    };
    uint8_t gray[4] = {0};
    ASSERT_TRUE(bloom_aoi_rgba8_to_gray(rgba, 2u, 2u, gray));
    ASSERT_TRUE(gray[0] == 77u && gray[1] == 149u && gray[2] == 29u && gray[3] == 255u);

    /* Guard width==0, height==0, > 8192 */
    ASSERT_TRUE(!bloom_aoi_rgba8_to_gray(rgba, 0u, 2u, gray));
    ASSERT_TRUE(!bloom_aoi_rgba8_to_gray(rgba, 2u, 8193u, gray));

    BloomAoiCaliperSpec spec = {0};
    spec.x0 = 0.0f; spec.y0 = 0.0f; spec.x1 = 10.0f; spec.y1 = 0.0f;
    BloomAoiEdge edge;
    uint32_t cnt = 0u;
    ASSERT_TRUE(!bloom_aoi_caliper_edges(gray, 0u, 2u, &spec, &g_cal_sc, &edge, 1u, &cnt));
    ASSERT_TRUE(!bloom_aoi_caliper_edges(gray, 8193u, 2u, &spec, &g_cal_sc, &edge, 1u, &cnt));

    BloomAoiMatchResult mres;
    ASSERT_TRUE(!bloom_aoi_match_template(gray, 8193u, 2u, gray, 3u, 3u, NULL, &g_match_sc, &mres));
    BloomAoiGoldenResult gres;
    ASSERT_TRUE(!bloom_aoi_golden_diff(gray, gray, 0u, 2u, NULL, &g_gold_sc, NULL, &gres));
    ASSERT_TRUE(!bloom_aoi_golden_diff(gray, gray, 2u, 8193u, NULL, &g_gold_sc, NULL, &gres));

    return 0;
}

int main(void) {
    if (test_caliper_subpixel() != 0) return 1;
    if (test_ransac_line_and_circle() != 0) return 1;
    if (test_pyramid_template_matching() != 0) return 1;
    if (test_golden_reference_inspection() != 0) return 1;
    if (test_guards_and_rgba() != 0) return 1;
    printf("PASS: test_aoi (all 5 suites passed)\n");
    return 0;
}
