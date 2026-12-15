#include "bloom_aoi.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AOI_PI_F         3.14159265358979323846f
#define AOI_TWO_PI_F     6.28318530717958647692f
#define AOI_DEFAULT_SEED 0x9E3779B9u

/* ============================================================================
 * Internal Freestanding Helpers (zero malloc, NSW-safe unsigned indexing)
 * ============================================================================ */

static inline float aoi_clampf(float v, float lo, float hi) {
    if (!(v >= lo)) return lo;
    if (v > hi) return hi;
    return v;
}

static inline float aoi_minf(float a, float b) {
    return (a < b) ? a : b;
}

static inline float aoi_maxf(float a, float b) {
    return (a > b) ? a : b;
}

static inline uint32_t aoi_xorshift32(uint32_t *state) {
    uint32_t x = *state;
    if (x == 0u) x = AOI_DEFAULT_SEED;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *state = x;
    return x;
}

static bool aoi_valid_dims(uint32_t w, uint32_t h) {
    return (w > 0u && h > 0u && w <= BLOOM_AOI_MAX_DIM && h <= BLOOM_AOI_MAX_DIM);
}

static float aoi_sample_bilinear(const uint8_t *img, uint32_t w, uint32_t h, float x, float y) {
    float max_x = (float)(w - 1u);
    float max_y = (float)(h - 1u);
    float cx = aoi_clampf(x, 0.0f, max_x);
    float cy = aoi_clampf(y, 0.0f, max_y);

    uint32_t x0 = (uint32_t)cx;
    uint32_t y0 = (uint32_t)cy;
    if (x0 >= w) x0 = w - 1u;
    if (y0 >= h) y0 = h - 1u;
    uint32_t x1 = (x0 + 1u < w) ? (x0 + 1u) : x0;
    uint32_t y1 = (y0 + 1u < h) ? (y0 + 1u) : y0;

    float fx = cx - (float)x0;
    float fy = cy - (float)y0;
    float ix = 1.0f - fx;
    float iy = 1.0f - fy;

    size_t row0 = (size_t)y0 * (size_t)w;
    size_t row1 = (size_t)y1 * (size_t)w;
    float v00 = (float)img[row0 + (size_t)x0];
    float v10 = (float)img[row0 + (size_t)x1];
    float v01 = (float)img[row1 + (size_t)x0];
    float v11 = (float)img[row1 + (size_t)x1];

    return (v00 * ix + v10 * fx) * iy + (v01 * ix + v11 * fx) * fy;
}

static void aoi_downsample_2x(const uint8_t *src, uint32_t sw, uint32_t sh,
                              uint8_t *dst, uint32_t *out_dw, uint32_t *out_dh) {
    uint32_t dw = sw / 2u;
    uint32_t dh = sh / 2u;
    if (dw == 0u) dw = 1u;
    if (dh == 0u) dh = 1u;
    for (uint32_t y = 0u; y < dh; ++y) {
        uint32_t sy0 = y * 2u;
        uint32_t sy1 = (sy0 + 1u < sh) ? (sy0 + 1u) : sy0;
        size_t r0 = (size_t)sy0 * (size_t)sw;
        size_t r1 = (size_t)sy1 * (size_t)sw;
        size_t dr = (size_t)y * (size_t)dw;
        for (uint32_t x = 0u; x < dw; ++x) {
            uint32_t sx0 = x * 2u;
            uint32_t sx1 = (sx0 + 1u < sw) ? (sx0 + 1u) : sx0;
            uint32_t sum = (uint32_t)src[r0 + (size_t)sx0] +
                           (uint32_t)src[r0 + (size_t)sx1] +
                           (uint32_t)src[r1 + (size_t)sx0] +
                           (uint32_t)src[r1 + (size_t)sx1] + 2u;
            dst[dr + (size_t)x] = (uint8_t)(sum >> 2u);
        }
    }
    *out_dw = dw;
    *out_dh = dh;
}

static void aoi_downsample_box(const uint8_t *src, uint32_t sw, uint32_t sh,
                               uint32_t factor, uint8_t *dst,
                               uint32_t *out_dw, uint32_t *out_dh) {
    if (factor <= 1u) {
        memcpy(dst, src, (size_t)sw * (size_t)sh);
        *out_dw = sw;
        *out_dh = sh;
        return;
    }
    if (factor == 2u) {
        aoi_downsample_2x(src, sw, sh, dst, out_dw, out_dh);
        return;
    }
    uint32_t dw = sw / factor;
    uint32_t dh = sh / factor;
    if (dw == 0u) dw = 1u;
    if (dh == 0u) dh = 1u;
    uint32_t area = factor * factor;
    for (uint32_t y = 0u; y < dh; ++y) {
        uint32_t y0 = y * factor;
        size_t dr = (size_t)y * (size_t)dw;
        for (uint32_t x = 0u; x < dw; ++x) {
            uint32_t x0 = x * factor;
            uint32_t sum = 0u;
            for (uint32_t dy = 0u; dy < factor; ++dy) {
                uint32_t sy = (y0 + dy < sh) ? (y0 + dy) : (sh - 1u);
                size_t sr = (size_t)sy * (size_t)sw;
                for (uint32_t dx = 0u; dx < factor; ++dx) {
                    uint32_t sx = (x0 + dx < sw) ? (x0 + dx) : (sw - 1u);
                    sum += (uint32_t)src[sr + (size_t)sx];
                }
            }
            dst[dr + (size_t)x] = (uint8_t)((sum + (area >> 1u)) / area);
        }
    }
    *out_dw = dw;
    *out_dh = dh;
}

/* Solve small N x N linear system (N <= 4) in double via partial pivoting. */
static bool aoi_solve_linear_4(uint32_t n, double a[4][4], double b[4], double x[4]) {
    if (n == 0u || n > 4u) return false;
    double m[4][5];
    for (uint32_t i = 0u; i < n; ++i) {
        for (uint32_t j = 0u; j < n; ++j) {
            m[i][j] = a[i][j];
        }
        m[i][n] = b[i];
    }

    for (uint32_t col = 0u; col < n; ++col) {
        uint32_t piv = col;
        double best_v = fabs(m[col][col]);
        for (uint32_t r = col + 1u; r < n; ++r) {
            double v = fabs(m[r][col]);
            if (v > best_v) {
                best_v = v;
                piv = r;
            }
        }
        if (best_v < 1e-12) return false;
        if (piv != col) {
            for (uint32_t c = col; c <= n; ++c) {
                double tmp = m[col][c];
                m[col][c] = m[piv][c];
                m[piv][c] = tmp;
            }
        }
        double diag = m[col][col];
        for (uint32_t r = col + 1u; r < n; ++r) {
            double f = m[r][col] / diag;
            if (f == 0.0) continue;
            for (uint32_t c = col; c <= n; ++c) {
                m[r][c] -= f * m[col][c];
            }
        }
    }

    for (uint32_t ii = n; ii > 0u; --ii) {
        uint32_t i = ii - 1u;
        double s = m[i][n];
        for (uint32_t j = i + 1u; j < n; ++j) {
            s -= m[i][j] * x[j];
        }
        if (fabs(m[i][i]) < 1e-12) return false;
        x[i] = s / m[i][i];
        if (!isfinite(x[i])) return false;
    }
    return true;
}

/* ============================================================================
 * 1. Sub-Pixel 1D/2D Caliper Edge Detector
 * ============================================================================ */

bool bloom_aoi_rgba8_to_gray(const uint8_t *rgba, uint32_t width, uint32_t height,
                             uint8_t *out_gray) {
    if (!rgba || !out_gray || !aoi_valid_dims(width, height)) return false;
    size_t n = (size_t)width * (size_t)height;
    for (size_t i = 0u; i < n; ++i) {
        size_t p = i * 4u;
        uint32_t r = (uint32_t)rgba[p + 0u];
        uint32_t g = (uint32_t)rgba[p + 1u];
        uint32_t b = (uint32_t)rgba[p + 2u];
        out_gray[i] = (uint8_t)((77u * r + 150u * g + 29u * b + 128u) >> 8u);
    }
    return true;
}

bool bloom_aoi_caliper_edges(const uint8_t *gray, uint32_t width, uint32_t height,
                             const BloomAoiCaliperSpec *spec,
                             BloomAoiCaliperScratch *scratch,
                             BloomAoiEdge *out_edges, uint32_t max_edges,
                             uint32_t *out_count) {
    if (out_count) *out_count = 0u;
    if (!gray || !spec || !scratch || !out_edges || max_edges == 0u) return false;
    if (!aoi_valid_dims(width, height)) return false;
    if (!isfinite((double)spec->x0) || !isfinite((double)spec->y0) ||
        !isfinite((double)spec->x1) || !isfinite((double)spec->y1)) {
        return false;
    }

    float dx = spec->x1 - spec->x0;
    float dy = spec->y1 - spec->y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 3.0f) return false;

    float ux = dx / len;
    float uy = dy / len;
    float nx = -uy;
    float ny = ux;

    float step = (spec->sample_step_px > 0.0f) ? aoi_clampf(spec->sample_step_px, 0.25f, 2.0f) : 1.0f;
    uint32_t num_samples = (uint32_t)floorf(len / step) + 1u;
    if (num_samples > BLOOM_AOI_MAX_CALIPER_SAMPLES) {
        num_samples = BLOOM_AOI_MAX_CALIPER_SAMPLES;
        step = len / (float)(num_samples - 1u);
    }
    if (num_samples < 5u) return false;

    float rake_w = (spec->rake_width > 1.0f) ? aoi_clampf(spec->rake_width, 1.0f, 256.0f) : 1.0f;
    uint32_t rake_lines = (rake_w > 1.0f) ? (uint32_t)lroundf(rake_w) : 1u;
    if (rake_lines < 1u) rake_lines = 1u;
    if (rake_lines > 257u) rake_lines = 257u;

    /* 1. Sample 1D intensity profile (with optional 2D perpendicular rake averaging). */
    float half_rake = 0.5f * (float)(rake_lines - 1u);
    float inv_rake = 1.0f / (float)rake_lines;
    for (uint32_t i = 0u; i < num_samples; ++i) {
        float s = (float)i * step;
        float bx = spec->x0 + ux * s;
        float by = spec->y0 + uy * s;
        if (rake_lines == 1u) {
            scratch->profile[i] = aoi_sample_bilinear(gray, width, height, bx, by);
        } else {
            float acc = 0.0f;
            for (uint32_t r = 0u; r < rake_lines; ++r) {
                float off = (float)r - half_rake;
                acc += aoi_sample_bilinear(gray, width, height, bx + nx * off, by + ny * off);
            }
            scratch->profile[i] = acc * inv_rake;
        }
    }

    /* 2. Build normalized Gaussian derivative weights w[u] ~ u * exp(-u^2 / (2*sigma^2)). */
    float sigma_px = (spec->sigma > 0.0f) ? aoi_clampf(spec->sigma, 0.6f, 4.0f) : 1.2f;
    float sigma_samp = sigma_px / step;
    if (sigma_samp < 0.6f) sigma_samp = 0.6f;
    uint32_t rad = (uint32_t)ceilf(3.0f * sigma_samp);
    if (rad < 2u) rad = 2u;
    if (rad > 24u) rad = 24u;

    float sum_w = 0.0f;
    float inv_two_sig2 = 1.0f / (2.0f * sigma_samp * sigma_samp);
    for (uint32_t u = 1u; u <= rad; ++u) {
        float fu = (float)u;
        float w = fu * expf(-(fu * fu) * inv_two_sig2);
        scratch->kernel[u] = w;
        sum_w += w;
    }
    if (sum_w <= 1e-9f) return false;
    for (uint32_t u = 1u; u <= rad; ++u) {
        scratch->kernel[u] /= sum_w;
    }

    /* 3. Antisymmetric Gaussian derivative convolution. */
    for (uint32_t i = 0u; i < num_samples; ++i) {
        float resp = 0.0f;
        for (uint32_t u = 1u; u <= rad; ++u) {
            uint32_t ip = (i + u < num_samples) ? (i + u) : (num_samples - 1u);
            uint32_t im = (i >= u) ? (i - u) : 0u;
            resp += scratch->kernel[u] * (scratch->profile[ip] - scratch->profile[im]);
        }
        scratch->response[i] = resp;
    }

    /* 4. Non-maximum peak detection + 3-point parabolic sub-pixel interpolation. */
    float min_contrast = (spec->min_contrast > 0.0f) ? spec->min_contrast : 10.0f;
    float min_sep = (spec->min_separation_px > 0.0f) ? spec->min_separation_px : 2.0f;

    uint32_t cnt = 0u;
    for (uint32_t i = 1u; i + 1u < num_samples; ++i) {
        float r0 = scratch->response[i - 1u];
        float r1 = scratch->response[i];
        float r2 = scratch->response[i + 1u];
        float ar1 = fabsf(r1);
        if (ar1 < min_contrast) continue;

        bool is_rising = (r1 > 0.0f);
        if (spec->polarity == BLOOM_AOI_POLARITY_RISING && !is_rising) continue;
        if (spec->polarity == BLOOM_AOI_POLARITY_FALLING && is_rising) continue;

        bool is_peak = false;
        if (is_rising) {
            is_peak = (r1 > r0 && r1 >= r2);
        } else {
            is_peak = ((-r1) > (-r0) && (-r1) >= (-r2));
        }
        if (!is_peak) continue;

        float a0 = fabsf(r0);
        float a1 = ar1;
        float a2 = fabsf(r2);
        float denom = a0 - 2.0f * a1 + a2;
        float delta = 0.0f;
        if (fabsf(denom) > 1e-6f) {
            delta = 0.5f * (a0 - a2) / denom;
            delta = aoi_clampf(delta, -0.5f, 0.5f);
        }

        float s_px = ((float)i + delta) * step;
        if (s_px < 0.0f) s_px = 0.0f;
        if (s_px > len) s_px = len;

        BloomAoiEdge edge;
        edge.s_px = s_px;
        edge.x = spec->x0 + ux * s_px;
        edge.y = spec->y0 + uy * s_px;
        edge.strength = r1;
        edge.polarity = is_rising ? BLOOM_AOI_POLARITY_RISING : BLOOM_AOI_POLARITY_FALLING;

        if (cnt > 0u && (edge.s_px - out_edges[cnt - 1u].s_px) < min_sep) {
            if (fabsf(edge.strength) > fabsf(out_edges[cnt - 1u].strength)) {
                out_edges[cnt - 1u] = edge;
            }
            continue;
        }

        if (cnt < max_edges) {
            out_edges[cnt++] = edge;
        } else {
            break;
        }
    }

    if (out_count) *out_count = cnt;
    return true;
}

bool bloom_aoi_caliper_rake(const uint8_t *gray, uint32_t width, uint32_t height,
                            const BloomAoiCaliperSpec *spec,
                            float rake_span_px, uint32_t num_lines,
                            BloomAoiCaliperScratch *scratch,
                            BloomAoiPoint2f *out_points, uint32_t max_points,
                            uint32_t *out_count) {
    if (out_count) *out_count = 0u;
    if (!gray || !spec || !scratch || !out_points || max_points == 0u || num_lines == 0u) {
        return false;
    }
    if (!aoi_valid_dims(width, height)) return false;

    float dx = spec->x1 - spec->x0;
    float dy = spec->y1 - spec->y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 3.0f) return false;

    float nx = -dy / len;
    float ny = dx / len;
    float half_span = 0.5f * aoi_maxf(rake_span_px, 0.0f);

    BloomAoiEdge line_edges[8];
    uint32_t pt_cnt = 0u;

    for (uint32_t l = 0u; l < num_lines && pt_cnt < max_points; ++l) {
        float t = (num_lines == 1u) ? 0.0f : ((float)l / (float)(num_lines - 1u) - 0.5f) * 2.0f;
        float off = t * half_span;

        BloomAoiCaliperSpec line_spec = *spec;
        line_spec.x0 = spec->x0 + nx * off;
        line_spec.y0 = spec->y0 + ny * off;
        line_spec.x1 = spec->x1 + nx * off;
        line_spec.y1 = spec->y1 + ny * off;

        uint32_t ecnt = 0u;
        if (!bloom_aoi_caliper_edges(gray, width, height, &line_spec, scratch,
                                     line_edges, 8u, &ecnt) || ecnt == 0u) {
            continue;
        }
        uint32_t best = 0u;
        for (uint32_t e = 1u; e < ecnt; ++e) {
            if (fabsf(line_edges[e].strength) > fabsf(line_edges[best].strength)) {
                best = e;
            }
        }
        out_points[pt_cnt].x = line_edges[best].x;
        out_points[pt_cnt].y = line_edges[best].y;
        pt_cnt++;
    }

    if (out_count) *out_count = pt_cnt;
    return pt_cnt > 0u;
}

bool bloom_aoi_caliper_radial(const uint8_t *gray, uint32_t width, uint32_t height,
                              float cx, float cy, float r_inner, float r_outer,
                              float angle_start_rad, float angle_end_rad,
                              uint32_t num_spokes,
                              const BloomAoiCaliperSpec *base_spec,
                              BloomAoiCaliperScratch *scratch,
                              BloomAoiPoint2f *out_points, uint32_t max_points,
                              uint32_t *out_count) {
    if (out_count) *out_count = 0u;
    if (!gray || !scratch || !out_points || max_points == 0u || num_spokes == 0u) {
        return false;
    }
    if (!aoi_valid_dims(width, height)) return false;
    if (!isfinite((double)cx) || !isfinite((double)cy) ||
        !isfinite((double)r_inner) || !isfinite((double)r_outer)) {
        return false;
    }
    if (r_inner < 0.0f || r_outer - r_inner < 3.0f) return false;

    BloomAoiCaliperSpec spec_tmpl;
    if (base_spec) {
        spec_tmpl = *base_spec;
    } else {
        memset(&spec_tmpl, 0, sizeof(spec_tmpl));
        spec_tmpl.sigma = 1.2f;
        spec_tmpl.min_contrast = 10.0f;
        spec_tmpl.rake_width = 1.0f;
        spec_tmpl.sample_step_px = 1.0f;
    }

    float ang_span = angle_end_rad - angle_start_rad;
    if (fabsf(ang_span) < 1e-6f) ang_span = AOI_TWO_PI_F;
    bool full_circle = fabsf(fabsf(ang_span) - AOI_TWO_PI_F) < 1e-3f;

    BloomAoiEdge spoke_edges[8];
    uint32_t pt_cnt = 0u;

    for (uint32_t s = 0u; s < num_spokes && pt_cnt < max_points; ++s) {
        float frac = (num_spokes == 1u)
                         ? 0.0f
                         : (full_circle ? ((float)s / (float)num_spokes)
                                        : ((float)s / (float)(num_spokes - 1u)));
        float th = angle_start_rad + frac * ang_span;
        float ct = cosf(th);
        float st = sinf(th);

        BloomAoiCaliperSpec sp = spec_tmpl;
        sp.x0 = cx + r_inner * ct;
        sp.y0 = cy + r_inner * st;
        sp.x1 = cx + r_outer * ct;
        sp.y1 = cy + r_outer * st;

        uint32_t ecnt = 0u;
        if (!bloom_aoi_caliper_edges(gray, width, height, &sp, scratch,
                                     spoke_edges, 8u, &ecnt) || ecnt == 0u) {
            continue;
        }
        uint32_t best = 0u;
        for (uint32_t e = 1u; e < ecnt; ++e) {
            if (fabsf(spoke_edges[e].strength) > fabsf(spoke_edges[best].strength)) {
                best = e;
            }
        }
        out_points[pt_cnt].x = spoke_edges[best].x;
        out_points[pt_cnt].y = spoke_edges[best].y;
        pt_cnt++;
    }

    if (out_count) *out_count = pt_cnt;
    return pt_cnt > 0u;
}

/* ============================================================================
 * 2. Deterministic RANSAC Sub-Pixel Line & Circle Metrology Fitting
 * ============================================================================ */

static float aoi_canonical_line_angle(float tx, float ty) {
    if (tx < 0.0f || (tx == 0.0f && ty < 0.0f)) {
        tx = -tx;
        ty = -ty;
    }
    return atan2f(ty, tx);
}

static bool aoi_tls_line(const BloomAoiPoint2f *pts, uint32_t n,
                         float a_in, float b_in, float c_in, float thresh,
                         bool use_all,
                         double *out_a, double *out_b, double *out_c,
                         double *out_mx, double *out_my, uint32_t *out_cnt) {
    double sx = 0.0, sy = 0.0;
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        if (!use_all) {
            float d = fabsf(a_in * pts[i].x + b_in * pts[i].y + c_in);
            if (d > thresh) continue;
        }
        sx += (double)pts[i].x;
        sy += (double)pts[i].y;
        cnt++;
    }
    if (cnt < 2u) return false;

    double mx = sx / (double)cnt;
    double my = sy / (double)cnt;
    double sxx = 0.0, syy = 0.0, sxy = 0.0;
    for (uint32_t i = 0u; i < n; ++i) {
        if (!use_all) {
            float d = fabsf(a_in * pts[i].x + b_in * pts[i].y + c_in);
            if (d > thresh) continue;
        }
        double dx = (double)pts[i].x - mx;
        double dy = (double)pts[i].y - my;
        sxx += dx * dx;
        syy += dy * dy;
        sxy += dx * dy;
    }

    double diff = sxx - syy;
    double disc = sqrt(diff * diff + 4.0 * sxy * sxy);
    double vx, vy;
    if (diff >= 0.0) {
        vx = diff + disc;
        vy = 2.0 * sxy;
    } else {
        vx = 2.0 * sxy;
        vy = -diff + disc;
    }
    double vlen = sqrt(vx * vx + vy * vy);
    if (vlen < 1e-12) {
        vx = 1.0;
        vy = 0.0;
    } else {
        vx /= vlen;
        vy /= vlen;
    }
    /* Normal perpendicular to major eigenvector (vx, vy). */
    double na = -vy;
    double nb = vx;
    if (na < 0.0 || (na == 0.0 && nb < 0.0)) {
        na = -na;
        nb = -nb;
    }
    double nc = -(na * mx + nb * my);

    *out_a = na;
    *out_b = nb;
    *out_c = nc;
    *out_mx = mx;
    *out_my = my;
    *out_cnt = cnt;
    return true;
}

static inline uint32_t aoi_rand_index(uint32_t *rng, uint32_t bound) {
    uint32_t r = aoi_xorshift32(rng);
    return (uint32_t)(((uint64_t)r * (uint64_t)bound) >> 32u);
}

static bool aoi_ransac_line_core(const BloomAoiPoint2f *points, uint32_t num_points,
                                 uint32_t max_iters, float thresh, uint32_t rng,
                                 float *out_a, float *out_b, float *out_c,
                                 uint32_t *out_inliers) {
    if (num_points < 3u || num_points > 1000000u) return false;
    uint32_t np = num_points;

    float best_a = 0.0f, best_b = 1.0f, best_c = 0.0f;
    uint32_t best_inliers = 0u;
    double best_msac = 1e30;
    double t2 = (double)thresh * (double)thresh;

    for (uint32_t it = 0u; it < max_iters; ++it) {
        uint32_t i0 = aoi_rand_index(&rng, np);
        uint32_t i1 = aoi_rand_index(&rng, np);
        for (uint32_t tries = 0u; tries < 4u && i1 == i0; ++tries) {
            i1 = aoi_rand_index(&rng, np);
        }
        if (i1 == i0) i1 = (i0 + 1u < np) ? (i0 + 1u) : 0u;

        float dx = points[i1].x - points[i0].x;
        float dy = points[i1].y - points[i0].y;
        float len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-5f) continue;

        float a = -dy / len;
        float b = dx / len;
        float c = -(a * points[i0].x + b * points[i0].y);

        uint32_t inl = 0u;
        double msac = 0.0;
        for (uint32_t k = 0u; k < np; ++k) {
            float d = fabsf(a * points[k].x + b * points[k].y + c);
            if (d <= thresh) {
                inl++;
                msac += (double)d * (double)d;
            } else {
                msac += t2;
            }
        }

        if (inl > best_inliers || (inl == best_inliers && msac < best_msac)) {
            best_inliers = inl;
            best_msac = msac;
            best_a = a;
            best_b = b;
            best_c = c;
        }
    }

    *out_a = best_a;
    *out_b = best_b;
    *out_c = best_c;
    *out_inliers = best_inliers;
    return best_inliers >= 2u;
}

bool bloom_aoi_fit_line(const BloomAoiPoint2f *points, uint32_t num_points,
                        const BloomAoiLineFitOpts *opts,
                        BloomAoiRansacScratch *scratch,
                        BloomAoiLineFitResult *out_res) {
    if (!out_res) return false;
    memset(out_res, 0, sizeof(*out_res));
    out_res->total_points = num_points;
    out_res->fail_flags = BLOOM_AOI_TOL_FAIL_FIT;
    if (!points || num_points < 2u || num_points > 1000000u) return false;

    uint32_t max_iters = (opts && opts->max_iters > 0u) ? opts->max_iters : 200u;
    if (max_iters > 5000u) max_iters = 5000u;
    float thresh = (opts && opts->inlier_thresh_px > 0.0f) ? opts->inlier_thresh_px : 0.75f;
    uint32_t rng = (opts && opts->seed != 0u) ? opts->seed : AOI_DEFAULT_SEED;

    float best_a = 0.0f, best_b = 1.0f, best_c = 0.0f;
    uint32_t best_inliers = 0u;

    if (num_points == 2u) {
        double da = 0.0, db = 1.0, dc = 0.0, mx = 0.0, my = 0.0;
        uint32_t cnt = 0u;
        if (!aoi_tls_line(points, num_points, 0.0f, 1.0f, 0.0f, thresh, true,
                          &da, &db, &dc, &mx, &my, &cnt)) {
            return false;
        }
        best_a = (float)da;
        best_b = (float)db;
        best_c = (float)dc;
        best_inliers = cnt;
    } else {
        if (!aoi_ransac_line_core(points, num_points, max_iters, thresh, rng,
                                  &best_a, &best_b, &best_c, &best_inliers)) {
            return false;
        }
    }

    if (best_inliers < 2u) return false;

    double ra = (double)best_a, rb = (double)best_b, rc = (double)best_c;
    double rmx = 0.0, rmy = 0.0;
    uint32_t ref_cnt = 0u;
    for (uint32_t pass = 0u; pass < 2u; ++pass) {
        if (!aoi_tls_line(points, num_points, (float)ra, (float)rb, (float)rc, thresh, false,
                          &ra, &rb, &rc, &rmx, &rmy, &ref_cnt)) {
            return false;
        }
    }

    float fa = (float)ra;
    float fb = (float)rb;
    float fc = (float)rc;
    float tx = fb;
    float ty = -fa;

    double sum_sq = 0.0;
    float max_err = 0.0f;
    float min_proj = 1e30f;
    float max_proj = -1e30f;
    uint32_t final_inliers = 0u;

    if (scratch) {
        uint32_t mlim = (num_points < BLOOM_AOI_RANSAC_MAX_INLIER_MASK)
                            ? num_points
                            : BLOOM_AOI_RANSAC_MAX_INLIER_MASK;
        memset(scratch->inlier_mask, 0, (size_t)mlim);
    }

    for (uint32_t i = 0u; i < num_points; ++i) {
        float d = fabsf(fa * points[i].x + fb * points[i].y + fc);
        if (d <= thresh) {
            final_inliers++;
            sum_sq += (double)d * (double)d;
            if (d > max_err) max_err = d;
            float proj = (points[i].x - (float)rmx) * tx + (points[i].y - (float)rmy) * ty;
            if (proj < min_proj) min_proj = proj;
            if (proj > max_proj) max_proj = proj;
            if (scratch && i < BLOOM_AOI_RANSAC_MAX_INLIER_MASK) {
                scratch->inlier_mask[i] = 1u;
            }
        }
    }

    if (final_inliers < 2u) return false;

    out_res->valid = true;
    out_res->a = fa;
    out_res->b = fb;
    out_res->c = fc;
    out_res->cx = (float)rmx;
    out_res->cy = (float)rmy;
    out_res->x0 = (float)rmx + tx * min_proj;
    out_res->y0 = (float)rmy + ty * min_proj;
    out_res->x1 = (float)rmx + tx * max_proj;
    out_res->y1 = (float)rmy + ty * max_proj;
    out_res->angle_rad = aoi_canonical_line_angle(tx, ty);
    out_res->rms_err_px = (float)sqrt(sum_sq / (double)final_inliers);
    out_res->max_err_px = max_err;
    out_res->inlier_count = final_inliers;
    out_res->inlier_ratio = (float)final_inliers / (float)num_points;

    uint32_t fails = BLOOM_AOI_TOL_OK;
    if (opts) {
        const BloomAoiLineTol *tol = &opts->tol;
        if (tol->max_rms_err_px > 0.0f && out_res->rms_err_px > tol->max_rms_err_px) {
            fails |= BLOOM_AOI_TOL_FAIL_RMS;
        }
        if (tol->max_point_err_px > 0.0f && out_res->max_err_px > tol->max_point_err_px) {
            fails |= BLOOM_AOI_TOL_FAIL_MAX_ERR;
        }
        if (tol->min_inlier_count > 0u && out_res->inlier_count < tol->min_inlier_count) {
            fails |= BLOOM_AOI_TOL_FAIL_INLIERS;
        }
        if (tol->min_inlier_ratio > 0.0f && out_res->inlier_ratio < tol->min_inlier_ratio) {
            fails |= BLOOM_AOI_TOL_FAIL_INLIERS;
        }
        if (tol->check_angle) {
            float d_ang = fmodf(fabsf(out_res->angle_rad - tol->nominal_angle_rad), AOI_PI_F);
            if (d_ang > 0.5f * AOI_PI_F) d_ang = AOI_PI_F - d_ang;
            if (d_ang > tol->angle_tol_rad) {
                fails |= BLOOM_AOI_TOL_FAIL_ANGLE;
            }
        }
        if (tol->check_offset) {
            float off = fabsf(fa * tol->ref_x + fb * tol->ref_y + fc);
            if (fabsf(off - tol->nominal_offset_px) > tol->offset_tol_px) {
                fails |= BLOOM_AOI_TOL_FAIL_OFFSET;
            }
        }
    }

    out_res->fail_flags = fails;
    out_res->passed = (fails == BLOOM_AOI_TOL_OK);
    return true;
}

static bool aoi_refine_circle_gn(const BloomAoiPoint2f *pts, uint32_t n,
                                 float init_cx, float init_cy, float init_r,
                                 float thresh,
                                 double *out_cx, double *out_cy, double *out_r) {
    /* Centered algebraic Kasa fit on inliers first, then 8-step geometric Gauss-Newton. */
    double sx = 0.0, sy = 0.0;
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        float dx = pts[i].x - init_cx;
        float dy = pts[i].y - init_cy;
        float d = fabsf(sqrtf(dx * dx + dy * dy) - init_r);
        if (d <= thresh) {
            sx += (double)pts[i].x;
            sy += (double)pts[i].y;
            cnt++;
        }
    }
    if (cnt < 3u) return false;

    double mx = sx / (double)cnt;
    double my = sy / (double)cnt;

    double suu = 0.0, svv = 0.0, suv = 0.0, suuu = 0.0, svvv = 0.0, suvv = 0.0, svuu = 0.0;
    for (uint32_t i = 0u; i < n; ++i) {
        float dx = pts[i].x - init_cx;
        float dy = pts[i].y - init_cy;
        float d = fabsf(sqrtf(dx * dx + dy * dy) - init_r);
        if (d > thresh) continue;
        double u = (double)pts[i].x - mx;
        double v = (double)pts[i].y - my;
        double u2 = u * u;
        double v2 = v * v;
        suu += u2;
        svv += v2;
        suv += u * v;
        suuu += u2 * u;
        svvv += v2 * v;
        suvv += u * v2;
        svuu += v * u2;
    }

    double a2[4][4] = {0};
    double b2[4] = {0};
    double sol2[4] = {0};
    a2[0][0] = suu;
    a2[0][1] = suv;
    a2[1][0] = suv;
    a2[1][1] = svv;
    b2[0] = 0.5 * (suuu + suvv);
    b2[1] = 0.5 * (svvv + svuu);

    double cx = (double)init_cx;
    double cy = (double)init_cy;
    double r = (double)init_r;
    if (aoi_solve_linear_4(2u, a2, b2, sol2)) {
        cx = mx + sol2[0];
        cy = my + sol2[1];
        r = sqrt(sol2[0] * sol2[0] + sol2[1] * sol2[1] + (suu + svv) / (double)cnt);
    }

    /* Geometric Gauss-Newton minimizing sum (dist(p, c) - r)^2. */
    for (uint32_t iter = 0u; iter < 8u; ++iter) {
        double h[4][4] = {0};
        double g[4] = {0};
        double dp[4] = {0};
        for (uint32_t i = 0u; i < n; ++i) {
            float idx = pts[i].x - init_cx;
            float idy = pts[i].y - init_cy;
            float id = fabsf(sqrtf(idx * idx + idy * idy) - init_r);
            if (id > thresh) continue;

            double dx = (double)pts[i].x - cx;
            double dy = (double)pts[i].y - cy;
            double di = sqrt(dx * dx + dy * dy);
            if (di < 1e-9) continue;

            double j0 = -dx / di;
            double j1 = -dy / di;
            double j2 = -1.0;
            double err = di - r;

            h[0][0] += j0 * j0;
            h[0][1] += j0 * j1;
            h[0][2] += j0 * j2;
            h[1][1] += j1 * j1;
            h[1][2] += j1 * j2;
            h[2][2] += 1.0;

            g[0] -= j0 * err;
            g[1] -= j1 * err;
            g[2] -= j2 * err;
        }
        h[1][0] = h[0][1];
        h[2][0] = h[0][2];
        h[2][1] = h[1][2];

        /* Mild Levenberg-Marquardt damping for arc stability. */
        h[0][0] += 1e-6;
        h[1][1] += 1e-6;
        h[2][2] += 1e-6;

        if (!aoi_solve_linear_4(3u, h, g, dp)) break;
        cx += dp[0];
        cy += dp[1];
        r += dp[2];
        if ((dp[0] * dp[0] + dp[1] * dp[1] + dp[2] * dp[2]) < 1e-12) break;
    }

    if (!isfinite(cx) || !isfinite(cy) || !isfinite(r) || r <= 0.0) return false;
    *out_cx = cx;
    *out_cy = cy;
    *out_r = r;
    return true;
}

static bool aoi_ransac_circle_core(const BloomAoiPoint2f *points, uint32_t num_points,
                                   uint32_t max_iters, float thresh,
                                   float min_r, float max_r, uint32_t rng,
                                   float *out_cx, float *out_cy, float *out_r,
                                   uint32_t *out_inliers) {
    if (num_points < 3u || num_points > 1000000u) return false;
    uint32_t np = num_points;

    float best_cx = 0.0f, best_cy = 0.0f, best_r = 0.0f;
    uint32_t best_inliers = 0u;
    double best_msac = 1e30;
    double t2 = (double)thresh * (double)thresh;

    for (uint32_t it = 0u; it < max_iters; ++it) {
        uint32_t i0 = aoi_rand_index(&rng, np);
        uint32_t i1 = aoi_rand_index(&rng, np);
        for (uint32_t tries = 0u; tries < 4u && i1 == i0; ++tries) {
            i1 = aoi_rand_index(&rng, np);
        }
        if (i1 == i0) i1 = (i0 + 1u < np) ? (i0 + 1u) : 0u;
        uint32_t i2 = aoi_rand_index(&rng, np);
        for (uint32_t tries = 0u; tries < 6u && (i2 == i0 || i2 == i1); ++tries) {
            i2 = aoi_rand_index(&rng, np);
        }
        if (i2 == i0 || i2 == i1) {
            i2 = (i1 + 1u < np) ? (i1 + 1u) : 0u;
            if (i2 == i0) i2 = (i2 + 1u < np) ? (i2 + 1u) : 0u;
        }

        float ax = points[i1].x - points[i0].x;
        float ay = points[i1].y - points[i0].y;
        float bx = points[i2].x - points[i0].x;
        float by = points[i2].y - points[i0].y;
        float denom = 2.0f * (ax * by - ay * bx);
        if (fabsf(denom) < 1e-4f) continue;

        float a2 = ax * ax + ay * ay;
        float b2 = bx * bx + by * by;
        float ux = (by * a2 - ay * b2) / denom;
        float uy = (ax * b2 - bx * a2) / denom;
        float r = sqrtf(ux * ux + uy * uy);
        if (r < min_r || r > max_r || !isfinite((double)r)) continue;

        float cx = points[i0].x + ux;
        float cy = points[i0].y + uy;

        uint32_t inl = 0u;
        double msac = 0.0;
        for (uint32_t k = 0u; k < np; ++k) {
            float dx = points[k].x - cx;
            float dy = points[k].y - cy;
            float d = fabsf(sqrtf(dx * dx + dy * dy) - r);
            if (d <= thresh) {
                inl++;
                msac += (double)d * (double)d;
            } else {
                msac += t2;
            }
        }

        if (inl > best_inliers || (inl == best_inliers && msac < best_msac)) {
            best_inliers = inl;
            best_msac = msac;
            best_cx = cx;
            best_cy = cy;
            best_r = r;
        }
    }

    *out_cx = best_cx;
    *out_cy = best_cy;
    *out_r = best_r;
    *out_inliers = best_inliers;
    return best_inliers >= 3u;
}

bool bloom_aoi_fit_circle(const BloomAoiPoint2f *points, uint32_t num_points,
                          const BloomAoiCircleFitOpts *opts,
                          BloomAoiRansacScratch *scratch,
                          BloomAoiCircleFitResult *out_res) {
    if (!out_res) return false;
    memset(out_res, 0, sizeof(*out_res));
    out_res->total_points = num_points;
    out_res->fail_flags = BLOOM_AOI_TOL_FAIL_FIT;
    if (!points || num_points < 3u || num_points > 1000000u) return false;

    uint32_t max_iters = (opts && opts->max_iters > 0u) ? opts->max_iters : 300u;
    if (max_iters > 5000u) max_iters = 5000u;
    float thresh = (opts && opts->inlier_thresh_px > 0.0f) ? opts->inlier_thresh_px : 0.75f;
    float min_r = (opts && opts->min_radius_px > 0.0f) ? opts->min_radius_px : 1.0f;
    float max_r = (opts && opts->max_radius_px > 0.0f) ? opts->max_radius_px : 1e6f;
    uint32_t rng = (opts && opts->seed != 0u) ? opts->seed : AOI_DEFAULT_SEED;

    float best_cx = 0.0f, best_cy = 0.0f, best_r = 0.0f;
    uint32_t best_inliers = 0u;
    if (!aoi_ransac_circle_core(points, num_points, max_iters, thresh, min_r, max_r, rng,
                                &best_cx, &best_cy, &best_r, &best_inliers)) {
        return false;
    }

    double rcx = (double)best_cx, rcy = (double)best_cy, rr = (double)best_r;
    if (!aoi_refine_circle_gn(points, num_points, best_cx, best_cy, best_r, thresh,
                              &rcx, &rcy, &rr)) {
        return false;
    }
    if (rr < (double)min_r || rr > (double)max_r) return false;

    /* One re-inlier refinement pass after GN stabilization. */
    double rcx2 = rcx, rcy2 = rcy, rr2 = rr;
    if (aoi_refine_circle_gn(points, num_points, (float)rcx, (float)rcy, (float)rr, thresh,
                             &rcx2, &rcy2, &rr2) &&
        rr2 >= (double)min_r && rr2 <= (double)max_r) {
        rcx = rcx2;
        rcy = rcy2;
        rr = rr2;
    }

    float fcx = (float)rcx;
    float fcy = (float)rcy;
    float fr = (float)rr;

    if (scratch) {
        uint32_t mlim = (num_points < BLOOM_AOI_RANSAC_MAX_INLIER_MASK)
                            ? num_points
                            : BLOOM_AOI_RANSAC_MAX_INLIER_MASK;
        memset(scratch->inlier_mask, 0, (size_t)mlim);
    }

    double sum_sq = 0.0;
    float max_err = 0.0f;
    uint32_t final_inliers = 0u;
    for (uint32_t i = 0u; i < num_points; ++i) {
        float dx = points[i].x - fcx;
        float dy = points[i].y - fcy;
        float d = fabsf(sqrtf(dx * dx + dy * dy) - fr);
        if (d <= thresh) {
            final_inliers++;
            sum_sq += (double)d * (double)d;
            if (d > max_err) max_err = d;
            if (scratch && i < BLOOM_AOI_RANSAC_MAX_INLIER_MASK) {
                scratch->inlier_mask[i] = 1u;
            }
        }
    }

    if (final_inliers < 3u) return false;

    out_res->valid = true;
    out_res->cx = fcx;
    out_res->cy = fcy;
    out_res->radius = fr;
    out_res->rms_err_px = (float)sqrt(sum_sq / (double)final_inliers);
    out_res->max_err_px = max_err;
    out_res->inlier_count = final_inliers;
    out_res->inlier_ratio = (float)final_inliers / (float)num_points;

    uint32_t fails = BLOOM_AOI_TOL_OK;
    if (opts) {
        const BloomAoiCircleTol *tol = &opts->tol;
        if (tol->max_rms_err_px > 0.0f && out_res->rms_err_px > tol->max_rms_err_px) {
            fails |= BLOOM_AOI_TOL_FAIL_RMS;
        }
        if (tol->max_point_err_px > 0.0f && out_res->max_err_px > tol->max_point_err_px) {
            fails |= BLOOM_AOI_TOL_FAIL_MAX_ERR;
        }
        if (tol->min_inlier_count > 0u && out_res->inlier_count < tol->min_inlier_count) {
            fails |= BLOOM_AOI_TOL_FAIL_INLIERS;
        }
        if (tol->min_inlier_ratio > 0.0f && out_res->inlier_ratio < tol->min_inlier_ratio) {
            fails |= BLOOM_AOI_TOL_FAIL_INLIERS;
        }
        if (tol->radius_tol_px > 0.0f &&
            fabsf(out_res->radius - tol->nominal_radius_px) > tol->radius_tol_px) {
            fails |= BLOOM_AOI_TOL_FAIL_RADIUS;
        }
        if (tol->center_tol_px > 0.0f) {
            float cdx = out_res->cx - tol->nominal_cx;
            float cdy = out_res->cy - tol->nominal_cy;
            if (sqrtf(cdx * cdx + cdy * cdy) > tol->center_tol_px) {
                fails |= BLOOM_AOI_TOL_FAIL_CENTER;
            }
        }
    }

    out_res->fail_flags = fails;
    out_res->passed = (fails == BLOOM_AOI_TOL_OK);
    return true;
}

/* ============================================================================
 * 3. Coarse-to-Fine Pyramid Gradient-Orientation / ZNCC Template Matching
 * ============================================================================ */

typedef struct {
    const uint8_t *buf;
    uint32_t       w;
    uint32_t       h;
    uint32_t       scale;
} AoiPyrPlane;

typedef struct {
    float cx;
    float cy;
    float angle;
    float score;
    float grad_score;
    float ncc_score;
} AoiMatchCand;

static uint32_t aoi_extract_tmpl_edges(const uint8_t *tbuf, uint32_t tw, uint32_t th,
                                       float grad_thresh,
                                       BloomAoiGradSample *out_edges, uint32_t cap) {
    if (tw < 3u || th < 3u || cap == 0u) return 0u;
    float cx = 0.5f * (float)(tw - 1u);
    float cy = 0.5f * (float)(th - 1u);

    float max_mag = 0.0f;
    uint32_t above_cnt = 0u;
    for (uint32_t y = 1u; y + 1u < th; ++y) {
        size_t row = (size_t)y * (size_t)tw;
        size_t row_u = (size_t)(y - 1u) * (size_t)tw;
        size_t row_d = (size_t)(y + 1u) * (size_t)tw;
        for (uint32_t x = 1u; x + 1u < tw; ++x) {
            float gx = 0.5f * ((float)tbuf[row + (size_t)(x + 1u)] - (float)tbuf[row + (size_t)(x - 1u)]);
            float gy = 0.5f * ((float)tbuf[row_d + (size_t)x] - (float)tbuf[row_u + (size_t)x]);
            float mag = sqrtf(gx * gx + gy * gy);
            if (mag > max_mag) max_mag = mag;
            if (mag >= grad_thresh) above_cnt++;
        }
    }

    float eff_thresh = grad_thresh;
    if (above_cnt < 12u && max_mag > 2.0f) {
        eff_thresh = aoi_maxf(2.0f, max_mag * 0.25f);
        above_cnt = 0u;
        for (uint32_t y = 1u; y + 1u < th; ++y) {
            size_t row = (size_t)y * (size_t)tw;
            size_t row_u = (size_t)(y - 1u) * (size_t)tw;
            size_t row_d = (size_t)(y + 1u) * (size_t)tw;
            for (uint32_t x = 1u; x + 1u < tw; ++x) {
                float gx = 0.5f * ((float)tbuf[row + (size_t)(x + 1u)] - (float)tbuf[row + (size_t)(x - 1u)]);
                float gy = 0.5f * ((float)tbuf[row_d + (size_t)x] - (float)tbuf[row_u + (size_t)x]);
                if (sqrtf(gx * gx + gy * gy) >= eff_thresh) above_cnt++;
            }
        }
    }
    if (above_cnt == 0u) return 0u;

    uint32_t stride = (above_cnt > cap) ? ((above_cnt + cap - 1u) / cap) : 1u;
    uint32_t seen = 0u;
    uint32_t out_n = 0u;
    for (uint32_t y = 1u; y + 1u < th && out_n < cap; ++y) {
        size_t row = (size_t)y * (size_t)tw;
        size_t row_u = (size_t)(y - 1u) * (size_t)tw;
        size_t row_d = (size_t)(y + 1u) * (size_t)tw;
        for (uint32_t x = 1u; x + 1u < tw && out_n < cap; ++x) {
            float gx = 0.5f * ((float)tbuf[row + (size_t)(x + 1u)] - (float)tbuf[row + (size_t)(x - 1u)]);
            float gy = 0.5f * ((float)tbuf[row_d + (size_t)x] - (float)tbuf[row_u + (size_t)x]);
            float mag = sqrtf(gx * gx + gy * gy);
            if (mag < eff_thresh) continue;
            if ((seen % stride) == 0u) {
                out_edges[out_n].dx = (float)x - cx;
                out_edges[out_n].dy = (float)y - cy;
                out_edges[out_n].gx_u = gx / mag;
                out_edges[out_n].gy_u = gy / mag;
                out_n++;
            }
            seen++;
        }
    }
    return out_n;
}

static void aoi_precompute_img_grad_unit(const uint8_t *img, uint32_t w, uint32_t h,
                                         float *out_gx, float *out_gy) {
    size_t n = (size_t)w * (size_t)h;
    memset(out_gx, 0, n * sizeof(float));
    memset(out_gy, 0, n * sizeof(float));
    for (uint32_t y = 1u; y + 1u < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        size_t row_u = (size_t)(y - 1u) * (size_t)w;
        size_t row_d = (size_t)(y + 1u) * (size_t)w;
        for (uint32_t x = 1u; x + 1u < w; ++x) {
            float gx = 0.5f * ((float)img[row + (size_t)(x + 1u)] - (float)img[row + (size_t)(x - 1u)]);
            float gy = 0.5f * ((float)img[row_d + (size_t)x] - (float)img[row_u + (size_t)x]);
            float mag = sqrtf(gx * gx + gy * gy);
            if (mag >= 2.0f) {
                out_gx[row + (size_t)x] = gx / mag;
                out_gy[row + (size_t)x] = gy / mag;
            }
        }
    }
}

static void aoi_rotate_edges(const BloomAoiGradSample *src, uint32_t n, float angle,
                             BloomAoiGradSample *dst) {
    float ca = cosf(angle);
    float sa = sinf(angle);
    for (uint32_t i = 0u; i < n; ++i) {
        dst[i].dx = src[i].dx * ca - src[i].dy * sa;
        dst[i].dy = src[i].dx * sa + src[i].dy * ca;
        dst[i].gx_u = src[i].gx_u * ca - src[i].gy_u * sa;
        dst[i].gy_u = src[i].gx_u * sa + src[i].gy_u * ca;
    }
}

static float aoi_eval_grad_fast(const float *gx_map, const float *gy_map, uint32_t iw, uint32_t ih,
                                float cx, float cy, const BloomAoiGradSample *rot_edges,
                                uint32_t n_edges, bool polarity_inv) {
    if (n_edges == 0u) return 0.0f;
    float sum = 0.0f;
    float max_x = (float)(iw - 1u);
    float max_y = (float)(ih - 1u);
    for (uint32_t i = 0u; i < n_edges; ++i) {
        float px = cx + rot_edges[i].dx;
        float py = cy + rot_edges[i].dy;
        if (px < 0.0f || py < 0.0f || px > max_x || py > max_y) continue;
        uint32_t ix = (uint32_t)lroundf(px);
        uint32_t iy = (uint32_t)lroundf(py);
        if (ix >= iw) ix = iw - 1u;
        if (iy >= ih) iy = ih - 1u;
        size_t idx = (size_t)iy * (size_t)iw + (size_t)ix;
        float dot = rot_edges[i].gx_u * gx_map[idx] + rot_edges[i].gy_u * gy_map[idx];
        sum += polarity_inv ? fabsf(dot) : dot;
    }
    return sum / (float)n_edges;
}

static float aoi_eval_grad_bilinear(const uint8_t *img, uint32_t iw, uint32_t ih,
                                    float cx, float cy, const BloomAoiGradSample *rot_edges,
                                    uint32_t n_edges, bool polarity_inv) {
    if (n_edges == 0u) return 0.0f;
    float sum = 0.0f;
    float max_x = (float)(iw - 2u);
    float max_y = (float)(ih - 2u);
    for (uint32_t i = 0u; i < n_edges; ++i) {
        float px = cx + rot_edges[i].dx;
        float py = cy + rot_edges[i].dy;
        if (px < 1.0f || py < 1.0f || px > max_x || py > max_y) continue;
        float gx = 0.5f * (aoi_sample_bilinear(img, iw, ih, px + 1.0f, py) -
                           aoi_sample_bilinear(img, iw, ih, px - 1.0f, py));
        float gy = 0.5f * (aoi_sample_bilinear(img, iw, ih, px, py + 1.0f) -
                           aoi_sample_bilinear(img, iw, ih, px, py - 1.0f));
        float mag = sqrtf(gx * gx + gy * gy);
        if (mag < 2.0f) continue;
        float dot = (rot_edges[i].gx_u * gx + rot_edges[i].gy_u * gy) / mag;
        sum += polarity_inv ? fabsf(dot) : dot;
    }
    return sum / (float)n_edges;
}

static float aoi_eval_zncc(const uint8_t *img, uint32_t iw, uint32_t ih,
                           const uint8_t *tmpl, uint32_t tw, uint32_t th,
                           float cx, float cy, float angle, bool subpixel) {
    uint32_t step = (tw * th > 4096u) ? 2u : 1u;
    float tcx = 0.5f * (float)(tw - 1u);
    float tcy = 0.5f * (float)(th - 1u);
    float ca = cosf(angle);
    float sa = sinf(angle);
    bool rot_zero = (fabsf(angle) < 1e-6f);

    double sum_t = 0.0, sum_i = 0.0;
    double sum_tt = 0.0, sum_ii = 0.0, sum_ti = 0.0;
    uint32_t cnt = 0u;
    float max_x = (float)(iw - 1u);
    float max_y = (float)(ih - 1u);

    for (uint32_t y = 0u; y < th; y += step) {
        float dy = (float)y - tcy;
        size_t trow = (size_t)y * (size_t)tw;
        for (uint32_t x = 0u; x < tw; x += step) {
            float dx = (float)x - tcx;
            float px = rot_zero ? (cx + dx) : (cx + dx * ca - dy * sa);
            float py = rot_zero ? (cy + dy) : (cy + dx * sa + dy * ca);
            if (px < 0.0f || py < 0.0f || px > max_x || py > max_y) continue;

            float iv;
            if (subpixel) {
                iv = aoi_sample_bilinear(img, iw, ih, px, py);
            } else {
                uint32_t ix = (uint32_t)lroundf(px);
                uint32_t iy = (uint32_t)lroundf(py);
                if (ix >= iw) ix = iw - 1u;
                if (iy >= ih) iy = ih - 1u;
                iv = (float)img[(size_t)iy * (size_t)iw + (size_t)ix];
            }
            float tv = (float)tmpl[trow + (size_t)x];
            sum_t += (double)tv;
            sum_i += (double)iv;
            sum_tt += (double)tv * (double)tv;
            sum_ii += (double)iv * (double)iv;
            sum_ti += (double)tv * (double)iv;
            cnt++;
        }
    }
    if (cnt < 9u) return 0.0f;

    double inv_n = 1.0 / (double)cnt;
    double var_t = sum_tt - sum_t * sum_t * inv_n;
    double var_i = sum_ii - sum_i * sum_i * inv_n;
    if (var_t <= 1e-6 || var_i <= 1e-6) return 0.0f;
    double num = sum_ti - sum_t * sum_i * inv_n;
    return (float)(num / sqrt(var_t * var_i));
}

static void aoi_eval_score_at(BloomAoiMatchMode mode, bool polarity_inv,
                              const AoiPyrPlane *ip, const AoiPyrPlane *tp,
                              const BloomAoiGradSample *rot_edges, uint32_t n_edges,
                              const float *opt_gx, const float *opt_gy,
                              float cx, float cy, float angle, bool subpixel,
                              float *out_score, float *out_grad, float *out_ncc) {
    float g = 0.0f, z = 0.0f;
    if (mode != BLOOM_AOI_MATCH_ZNCC && n_edges > 0u) {
        if (opt_gx && opt_gy && !subpixel) {
            g = aoi_eval_grad_fast(opt_gx, opt_gy, ip->w, ip->h, cx, cy, rot_edges, n_edges,
                                   polarity_inv);
        } else {
            g = aoi_eval_grad_bilinear(ip->buf, ip->w, ip->h, cx, cy, rot_edges, n_edges,
                                       polarity_inv);
        }
    }
    if (mode != BLOOM_AOI_MATCH_GRAD_ORIENT) {
        z = aoi_eval_zncc(ip->buf, ip->w, ip->h, tp->buf, tp->w, tp->h, cx, cy, angle, subpixel);
    }

    float sc;
    if (mode == BLOOM_AOI_MATCH_GRAD_ORIENT || n_edges == 0u) {
        sc = (n_edges > 0u) ? g : z;
    } else if (mode == BLOOM_AOI_MATCH_ZNCC) {
        sc = z;
    } else {
        sc = 0.5f * g + 0.5f * z;
    }

    *out_score = sc;
    *out_grad = g;
    *out_ncc = z;
}

static void aoi_insert_cand(AoiMatchCand *cands, uint32_t *cnt, uint32_t cap,
                            const AoiMatchCand *item, float min_sep) {
    for (uint32_t i = 0u; i < *cnt; ++i) {
        float dx = cands[i].cx - item->cx;
        float dy = cands[i].cy - item->cy;
        if ((dx * dx + dy * dy) < (min_sep * min_sep)) {
            if (item->score > cands[i].score) {
                cands[i] = *item;
            }
            return;
        }
    }
    if (*cnt < cap) {
        cands[(*cnt)++] = *item;
    } else {
        uint32_t worst = 0u;
        for (uint32_t i = 1u; i < *cnt; ++i) {
            if (cands[i].score < cands[worst].score) worst = i;
        }
        if (item->score > cands[worst].score) {
            cands[worst] = *item;
        }
    }
}

bool bloom_aoi_match_template(const uint8_t *image, uint32_t img_w, uint32_t img_h,
                              const uint8_t *templ, uint32_t tmpl_w, uint32_t tmpl_h,
                              const BloomAoiMatchOpts *opts,
                              BloomAoiMatchScratch *scratch,
                              BloomAoiMatchResult *out_result) {
    if (!image || !templ || !scratch || !out_result) return false;
    memset(out_result, 0, sizeof(*out_result));
    if (!aoi_valid_dims(img_w, img_h)) return false;
    if (tmpl_w < 3u || tmpl_h < 3u || tmpl_w > img_w || tmpl_h > img_h) return false;
    if (tmpl_w > BLOOM_AOI_MATCH_MAX_TMPL_DIM || tmpl_h > BLOOM_AOI_MATCH_MAX_TMPL_DIM) {
        return false;
    }

    BloomAoiMatchMode mode = opts ? opts->mode : BLOOM_AOI_MATCH_HYBRID;
    float min_score = (opts && opts->min_score > 0.0f) ? opts->min_score : 0.55f;
    float grad_thresh = (opts && opts->grad_thresh > 0.0f) ? opts->grad_thresh : 12.0f;
    uint32_t req_levels = (opts && opts->num_levels > 0u) ? opts->num_levels : 4u;
    if (req_levels > 4u) req_levels = 4u;
    uint32_t max_matches = (opts && opts->max_matches > 0u) ? opts->max_matches : 1u;
    if (max_matches > BLOOM_AOI_MAX_MATCHES) max_matches = BLOOM_AOI_MAX_MATCHES;
    bool pol_inv = opts ? opts->polarity_invariant : false;

    float ang_min = opts ? opts->angle_min_rad : 0.0f;
    float ang_max = opts ? opts->angle_max_rad : 0.0f;
    bool use_rot = (ang_max > ang_min + 1e-5f);
    if (!use_rot) {
        ang_min = 0.0f;
        ang_max = 0.0f;
    }

    /* Build Level 0..3 pyramids within fixed scratch bounds. */
    AoiPyrPlane ipyr[4];
    AoiPyrPlane tpyr[4];
    memset(ipyr, 0, sizeof(ipyr));
    memset(tpyr, 0, sizeof(tpyr));

    memcpy(scratch->tmpl_l0, templ, (size_t)tmpl_w * (size_t)tmpl_h);
    ipyr[0] = (AoiPyrPlane){image, img_w, img_h, 1u};
    tpyr[0] = (AoiPyrPlane){scratch->tmpl_l0, tmpl_w, tmpl_h, 1u};

    uint32_t levels = 1u;
    uint32_t s1 = 2u;
    while ((size_t)(img_w / s1) * (size_t)(img_h / s1) > BLOOM_AOI_MATCH_PYR_L1_MAX_PIX && s1 < 16u) {
        s1 *= 2u;
    }

    uint8_t *img_bufs[4] = {NULL, scratch->img_l1, scratch->img_l2, scratch->img_l3};
    uint8_t *tmpl_bufs[4] = {scratch->tmpl_l0, scratch->tmpl_l1, scratch->tmpl_l2, scratch->tmpl_l3};
    size_t img_caps[4] = {0u, BLOOM_AOI_MATCH_PYR_L1_MAX_PIX, BLOOM_AOI_MATCH_PYR_L2_MAX_PIX,
                          BLOOM_AOI_MATCH_PYR_L3_MAX_PIX};

    for (uint32_t lv = 1u; lv < req_levels; ++lv) {
        uint32_t factor = (lv == 1u) ? s1 : 2u;
        uint32_t next_iw = ipyr[lv - 1u].w / factor;
        uint32_t next_ih = ipyr[lv - 1u].h / factor;
        uint32_t next_tw = tpyr[lv - 1u].w / factor;
        uint32_t next_th = tpyr[lv - 1u].h / factor;
        if (next_tw < 5u || next_th < 5u || next_iw < next_tw || next_ih < next_th) break;
        if ((size_t)next_iw * (size_t)next_ih > img_caps[lv]) break;

        aoi_downsample_box(ipyr[lv - 1u].buf, ipyr[lv - 1u].w, ipyr[lv - 1u].h,
                           factor, img_bufs[lv], &ipyr[lv].w, &ipyr[lv].h);
        ipyr[lv].buf = img_bufs[lv];
        ipyr[lv].scale = ipyr[lv - 1u].scale * factor;

        aoi_downsample_box(tpyr[lv - 1u].buf, tpyr[lv - 1u].w, tpyr[lv - 1u].h,
                           factor, tmpl_bufs[lv], &tpyr[lv].w, &tpyr[lv].h);
        tpyr[lv].buf = tmpl_bufs[lv];
        tpyr[lv].scale = tpyr[lv - 1u].scale * factor;
        levels++;
    }

    for (uint32_t lv = 0u; lv < levels; ++lv) {
        scratch->tmpl_edge_cnt[lv] = aoi_extract_tmpl_edges(
            tpyr[lv].buf, tpyr[lv].w, tpyr[lv].h, grad_thresh,
            scratch->tmpl_edges[lv], BLOOM_AOI_MATCH_MAX_TMPL_EDGES);
    }

    /* Stage 1: Coarse exhaustive search at top pyramid level. */
    uint32_t c_lv = levels - 1u;
    const AoiPyrPlane *cip = &ipyr[c_lv];
    const AoiPyrPlane *ctp = &tpyr[c_lv];

    const float *cgx = NULL;
    const float *cgy = NULL;
    if ((size_t)cip->w * (size_t)cip->h <= BLOOM_AOI_MATCH_PYR_L2_MAX_PIX &&
        mode != BLOOM_AOI_MATCH_ZNCC) {
        aoi_precompute_img_grad_unit(cip->buf, cip->w, cip->h, scratch->coarse_gx, scratch->coarse_gy);
        cgx = scratch->coarse_gx;
        cgy = scratch->coarse_gy;
    }

    float c_rad = 0.5f * sqrtf((float)ctp->w * (float)ctp->w + (float)ctp->h * (float)ctp->h);
    float dtheta = 0.0f;
    uint32_t n_angles = 1u;
    if (use_rot) {
        if (opts && opts->angle_step_rad > 0.0f) {
            dtheta = opts->angle_step_rad;
        } else {
            dtheta = 1.25f / aoi_maxf(c_rad, 6.0f);
            dtheta = aoi_clampf(dtheta, 0.02f, 0.20f);
        }
        n_angles = (uint32_t)ceilf((ang_max - ang_min) / dtheta) + 1u;
        if (n_angles > 181u) {
            n_angles = 181u;
            dtheta = (ang_max - ang_min) / (float)(n_angles - 1u);
        }
    }

    uint32_t half_tw = ctp->w / 2u;
    uint32_t half_th = ctp->h / 2u;
    uint32_t x_lo = (half_tw > 1u) ? (half_tw - 1u) : 0u;
    uint32_t y_lo = (half_th > 1u) ? (half_th - 1u) : 0u;
    uint32_t x_hi = (cip->w > half_tw) ? (cip->w - half_tw) : (cip->w - 1u);
    uint32_t y_hi = (cip->h > half_th) ? (cip->h - half_th) : (cip->h - 1u);
    if (x_hi < x_lo) x_hi = x_lo;
    if (y_hi < y_lo) y_hi = y_lo;

    AoiMatchCand cands[BLOOM_AOI_MAX_MATCHES * 2u];
    uint32_t cand_cnt = 0u;
    uint32_t cand_cap = max_matches * 2u;
    if (cand_cap > BLOOM_AOI_MAX_MATCHES * 2u) cand_cap = BLOOM_AOI_MAX_MATCHES * 2u;
    float c_min_sep = aoi_maxf(3.0f, 0.4f * aoi_minf((float)ctp->w, (float)ctp->h));

    for (uint32_t ai = 0u; ai < n_angles; ++ai) {
        float ang = use_rot ? (ang_min + (float)ai * dtheta) : 0.0f;
        if (use_rot && ang > ang_max) ang = ang_max;
        if (scratch->tmpl_edge_cnt[c_lv] > 0u) {
            aoi_rotate_edges(scratch->tmpl_edges[c_lv], scratch->tmpl_edge_cnt[c_lv],
                             ang, scratch->rot_edges);
        }
        for (uint32_t y = y_lo; y <= y_hi; ++y) {
            for (uint32_t x = x_lo; x <= x_hi; ++x) {
                float sc = 0.0f, gs = 0.0f, zs = 0.0f;
                aoi_eval_score_at(mode, pol_inv, cip, ctp,
                                  scratch->rot_edges, scratch->tmpl_edge_cnt[c_lv],
                                  cgx, cgy, (float)x, (float)y, ang, false, &sc, &gs, &zs);
                AoiMatchCand item = {(float)x, (float)y, ang, sc, gs, zs};
                aoi_insert_cand(cands, &cand_cnt, cand_cap, &item, c_min_sep);
            }
        }
    }

    if (cand_cnt == 0u) return false;

    /* Stage 2: Coarse-to-fine local refinement down to Level 0. */
    float cur_dtheta = dtheta;
    for (uint32_t step_lv = 1u; step_lv < levels; ++step_lv) {
        uint32_t lv = (levels - 1u) - step_lv;
        const AoiPyrPlane *ip = &ipyr[lv];
        const AoiPyrPlane *tp = &tpyr[lv];
        uint32_t ratio = ipyr[lv + 1u].scale / ip->scale;
        if (ratio == 0u) ratio = 2u;

        const float *lgx = NULL;
        const float *lgy = NULL;
        if ((size_t)ip->w * (size_t)ip->h <= BLOOM_AOI_MATCH_PYR_L2_MAX_PIX &&
            mode != BLOOM_AOI_MATCH_ZNCC) {
            aoi_precompute_img_grad_unit(ip->buf, ip->w, ip->h,
                                         scratch->coarse_gx, scratch->coarse_gy);
            lgx = scratch->coarse_gx;
            lgy = scratch->coarse_gy;
        }

        uint32_t win = ratio + 2u;
        if (use_rot) cur_dtheta *= 0.5f;

        for (uint32_t ci = 0u; ci < cand_cnt; ++ci) {
            float base_x = cands[ci].cx * (float)ratio;
            float base_y = cands[ci].cy * (float)ratio;
            float base_a = cands[ci].angle;

            uint32_t bx = (uint32_t)lroundf(aoi_clampf(base_x, 0.0f, (float)(ip->w - 1u)));
            uint32_t by = (uint32_t)lroundf(aoi_clampf(base_y, 0.0f, (float)(ip->h - 1u)));
            uint32_t xs = (bx >= win) ? (bx - win) : 0u;
            uint32_t ys = (by >= win) ? (by - win) : 0u;
            uint32_t xe = (bx + win < ip->w) ? (bx + win) : (ip->w - 1u);
            uint32_t ye = (by + win < ip->h) ? (by + win) : (ip->h - 1u);

            AoiMatchCand best_loc = cands[ci];
            best_loc.score = -1e9f;

            int32_t a_lo = use_rot ? -2 : 0;
            int32_t a_hi = use_rot ? 2 : 0;
            for (int32_t ai = a_lo; ai <= a_hi; ++ai) {
                float ang = use_rot ? aoi_clampf(base_a + (float)ai * cur_dtheta, ang_min, ang_max) : 0.0f;
                if (scratch->tmpl_edge_cnt[lv] > 0u) {
                    aoi_rotate_edges(scratch->tmpl_edges[lv], scratch->tmpl_edge_cnt[lv],
                                     ang, scratch->rot_edges);
                }
                for (uint32_t y = ys; y <= ye; ++y) {
                    for (uint32_t x = xs; x <= xe; ++x) {
                        float sc = 0.0f, gs = 0.0f, zs = 0.0f;
                        aoi_eval_score_at(mode, pol_inv, ip, tp,
                                          scratch->rot_edges, scratch->tmpl_edge_cnt[lv],
                                          lgx, lgy, (float)x, (float)y, ang, false, &sc, &gs, &zs);
                        if (sc > best_loc.score) {
                            best_loc.cx = (float)x;
                            best_loc.cy = (float)y;
                            best_loc.angle = ang;
                            best_loc.score = sc;
                            best_loc.grad_score = gs;
                            best_loc.ncc_score = zs;
                        }
                    }
                }
            }
            cands[ci] = best_loc;
        }
    }

    /* Stage 3: Sort candidates descending and run sub-pixel parabolic refinement at Level 0. */
    for (uint32_t i = 0u; i < cand_cnt; ++i) {
        for (uint32_t j = i + 1u; j < cand_cnt; ++j) {
            if (cands[j].score > cands[i].score) {
                AoiMatchCand tmp = cands[i];
                cands[i] = cands[j];
                cands[j] = tmp;
            }
        }
    }

    float l0_sep = 0.5f * aoi_minf((float)tmpl_w, (float)tmpl_h);
    uint32_t out_n = 0u;
    for (uint32_t ci = 0u; ci < cand_cnt && out_n < max_matches; ++ci) {
        AoiMatchCand c = cands[ci];
        bool dup = false;
        for (uint32_t k = 0u; k < out_n; ++k) {
            float dx = out_result->matches[k].center_x - c.cx;
            float dy = out_result->matches[k].center_y - c.cy;
            if ((dx * dx + dy * dy) < (l0_sep * l0_sep)) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        /* Sub-pixel 3x3 parabolic refinement on Level 0. */
        if (scratch->tmpl_edge_cnt[0] > 0u) {
            aoi_rotate_edges(scratch->tmpl_edges[0], scratch->tmpl_edge_cnt[0],
                             c.angle, scratch->rot_edges);
        }

        float s_xm = 0.0f, s_xp = 0.0f, s_ym = 0.0f, s_yp = 0.0f, s_c = c.score;
        float gs_c = c.grad_score, zs_c = c.ncc_score, dummy_g = 0.0f, dummy_z = 0.0f;
        aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                          scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                          c.cx, c.cy, c.angle, true, &s_c, &gs_c, &zs_c);
        aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                          scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                          c.cx - 1.0f, c.cy, c.angle, true, &s_xm, &dummy_g, &dummy_z);
        aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                          scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                          c.cx + 1.0f, c.cy, c.angle, true, &s_xp, &dummy_g, &dummy_z);
        aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                          scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                          c.cx, c.cy - 1.0f, c.angle, true, &s_ym, &dummy_g, &dummy_z);
        aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                          scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                          c.cx, c.cy + 1.0f, c.angle, true, &s_yp, &dummy_g, &dummy_z);

        float dx_sub = 0.0f;
        float denom_x = s_xm - 2.0f * s_c + s_xp;
        if (denom_x < -1e-6f) {
            dx_sub = aoi_clampf(0.5f * (s_xm - s_xp) / denom_x, -0.5f, 0.5f);
        }
        float dy_sub = 0.0f;
        float denom_y = s_ym - 2.0f * s_c + s_yp;
        if (denom_y < -1e-6f) {
            dy_sub = aoi_clampf(0.5f * (s_ym - s_yp) / denom_y, -0.5f, 0.5f);
        }
        float sub_x = c.cx + dx_sub;
        float sub_y = c.cy + dy_sub;

        float sub_a = c.angle;
        if (use_rot && cur_dtheta > 1e-5f) {
            float da = aoi_maxf(cur_dtheta * 0.5f, 0.004f);
            float sa_m = 0.0f, sa_p = 0.0f;
            float am = aoi_clampf(c.angle - da, ang_min, ang_max);
            float ap = aoi_clampf(c.angle + da, ang_min, ang_max);
            if (scratch->tmpl_edge_cnt[0] > 0u) {
                aoi_rotate_edges(scratch->tmpl_edges[0], scratch->tmpl_edge_cnt[0],
                                 am, scratch->rot_edges);
            }
            aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                              scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                              sub_x, sub_y, am, true, &sa_m, &dummy_g, &dummy_z);
            if (scratch->tmpl_edge_cnt[0] > 0u) {
                aoi_rotate_edges(scratch->tmpl_edges[0], scratch->tmpl_edge_cnt[0],
                                 ap, scratch->rot_edges);
            }
            aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                              scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                              sub_x, sub_y, ap, true, &sa_p, &dummy_g, &dummy_z);
            float denom_a = sa_m - 2.0f * s_c + sa_p;
            if (denom_a < -1e-6f) {
                float delta_a = aoi_clampf(0.5f * (sa_m - sa_p) / denom_a, -0.5f, 0.5f);
                sub_a = aoi_clampf(c.angle + delta_a * da, ang_min, ang_max);
            }
            if (scratch->tmpl_edge_cnt[0] > 0u) {
                aoi_rotate_edges(scratch->tmpl_edges[0], scratch->tmpl_edge_cnt[0],
                                 sub_a, scratch->rot_edges);
            }
        }

        float final_s = s_c, final_g = gs_c, final_z = zs_c;
        aoi_eval_score_at(mode, pol_inv, &ipyr[0], &tpyr[0],
                          scratch->rot_edges, scratch->tmpl_edge_cnt[0], NULL, NULL,
                          sub_x, sub_y, sub_a, true, &final_s, &final_g, &final_z);

        BloomAoiMatch m;
        m.center_x = sub_x;
        m.center_y = sub_y;
        m.top_left_x = sub_x - 0.5f * (float)(tmpl_w - 1u);
        m.top_left_y = sub_y - 0.5f * (float)(tmpl_h - 1u);
        m.angle_rad = sub_a;
        m.score = final_s;
        m.grad_score = final_g;
        m.ncc_score = final_z;
        out_result->matches[out_n++] = m;
    }

    out_result->levels_used = levels;
    out_result->num_matches = out_n;
    if (out_n > 0u) {
        out_result->best = out_result->matches[0];
        out_result->found = (out_result->best.score >= min_score);
    }
    return true;
}

/* ============================================================================
 * 4. Golden-Reference Alignment + Residual Defect Map & Span-UF Bounding Boxes
 * ============================================================================ */

void bloom_aoi_golden_default_opts(BloomAoiGoldenOpts *opts) {
    if (!opts) return;
    memset(opts, 0, sizeof(*opts));
    opts->enable_alignment = true;
    opts->normalize_illumination = true;
    opts->despeckle = true;
    opts->max_shift_px = 16.0f;
    opts->max_angle_rad = 0.087266f;
    opts->defect_thresh = 25.0f;
    opts->edge_suppress_k = 0.15f;
    opts->use_edge_suppress = true;
    opts->min_defect_pixels = 4u;
    opts->border_ignore_px = 2u;
    opts->max_allowed_defect_pixels = 0u;
}

static void aoi_lk_align_level(const uint8_t *gold, const uint8_t *samp,
                               uint32_t w, uint32_t h, bool solve_bias,
                               float *io_dx, float *io_dy, float *io_ang, float *io_bias) {
    float cx = 0.5f * (float)(w - 1u);
    float cy = 0.5f * (float)(h - 1u);
    uint32_t stride = ((size_t)w * (size_t)h > 131072u) ? 2u : 1u;
    uint32_t margin = (w > 16u && h > 16u) ? 2u : 1u;
    float max_x = (float)(w - 2u);
    float max_y = (float)(h - 2u);
    uint32_t dim = solve_bias ? 4u : 3u;

    for (uint32_t iter = 0u; iter < 8u; ++iter) {
        double hmat[4][4] = {0};
        double gvec[4] = {0};
        double dp[4] = {0};
        float ca = cosf(*io_ang);
        float sa = sinf(*io_ang);
        float dx = *io_dx;
        float dy = *io_dy;
        float bias = *io_bias;
        uint32_t used = 0u;

        for (uint32_t y = margin; y + margin < h; y += stride) {
            float ry = (float)y - cy;
            size_t row = (size_t)y * (size_t)w;
            for (uint32_t x = margin; x + margin < w; x += stride) {
                float rx = (float)x - cx;
                float sx = cx + rx * ca - ry * sa + dx;
                float sy = cy + rx * sa + ry * ca + dy;
                if (sx < 1.0f || sy < 1.0f || sx > max_x || sy > max_y) continue;

                float gx_s = 0.5f * (aoi_sample_bilinear(samp, w, h, sx + 1.0f, sy) -
                                     aoi_sample_bilinear(samp, w, h, sx - 1.0f, sy));
                float gy_s = 0.5f * (aoi_sample_bilinear(samp, w, h, sx, sy + 1.0f) -
                                     aoi_sample_bilinear(samp, w, h, sx, sy - 1.0f));
                if ((gx_s * gx_s + gy_s * gy_s) < 9.0f && !solve_bias) continue;

                float sv = aoi_sample_bilinear(samp, w, h, sx, sy);
                float gv = (float)gold[row + (size_t)x];
                float err = (sv + bias) - gv;

                /* Cauchy robust weight rejects large local defects during registration. */
                double wt = 1.0 / (1.0 + ((double)err * (double)err) / 225.0);
                double j[4];
                j[0] = (double)gx_s;
                j[1] = (double)gy_s;
                j[2] = (double)(gx_s * (-(rx * sa + ry * ca)) + gy_s * (rx * ca - ry * sa));
                j[3] = 1.0;

                for (uint32_t r = 0u; r < dim; ++r) {
                    gvec[r] -= wt * j[r] * (double)err;
                    for (uint32_t c = r; c < dim; ++c) {
                        hmat[r][c] += wt * j[r] * j[c];
                    }
                }
                used++;
            }
        }
        if (used < 16u) break;

        for (uint32_t r = 0u; r < dim; ++r) {
            for (uint32_t c = 0u; c < r; ++c) {
                hmat[r][c] = hmat[c][r];
            }
            hmat[r][r] += 1e-4;
        }
        if (!aoi_solve_linear_4(dim, hmat, gvec, dp)) break;

        *io_dx += (float)aoi_clampf((float)dp[0], -2.0f, 2.0f);
        *io_dy += (float)aoi_clampf((float)dp[1], -2.0f, 2.0f);
        *io_ang += (float)aoi_clampf((float)dp[2], -0.05f, 0.05f);
        if (solve_bias) {
            *io_bias += (float)aoi_clampf((float)dp[3], -15.0f, 15.0f);
        }
        if ((dp[0] * dp[0] + dp[1] * dp[1]) < 1e-5 && (dp[2] * dp[2]) < 1e-8) break;
    }
}

static uint16_t aoi_uf_find(uint16_t *parent, uint16_t x) {
    while (parent[x] != x) {
        parent[x] = parent[parent[x]];
        x = parent[x];
    }
    return x;
}

static uint16_t aoi_uf_union(uint16_t *parent, uint16_t a, uint16_t b) {
    uint16_t ra = aoi_uf_find(parent, a);
    uint16_t rb = aoi_uf_find(parent, b);
    if (ra == rb) return ra;
    if (ra < rb) {
        parent[rb] = ra;
        return ra;
    }
    parent[ra] = rb;
    return rb;
}

static void aoi_process_defect_row(BloomAoiGoldenScratch *sc, uint32_t w, uint32_t h,
                                   uint32_t y_proc, bool despeckle,
                                   const BloomAoiSpan *prev_spans, uint32_t prev_cnt,
                                   BloomAoiSpan *cur_spans, uint32_t *cur_cnt,
                                   uint16_t *next_label, uint32_t *total_defect_px) {
    const uint8_t *r_cur = sc->row_bin[y_proc % 3u];
    const uint8_t *r_up = (y_proc > 0u) ? sc->row_bin[(y_proc - 1u) % 3u] : r_cur;
    const uint8_t *r_dn = (y_proc + 1u < h) ? sc->row_bin[(y_proc + 1u) % 3u] : r_cur;

    uint32_t scnt = 0u;
    uint32_t x = 0u;
    while (x < w) {
        bool on = (r_cur[x] != 0u);
        if (on && despeckle) {
            uint32_t ncnt = 0u;
            uint32_t xl = (x > 0u) ? (x - 1u) : 0u;
            uint32_t xr = (x + 1u < w) ? (x + 1u) : (w - 1u);
            for (uint32_t xx = xl; xx <= xr; ++xx) {
                if (r_up[xx]) ncnt++;
                if (r_cur[xx]) ncnt++;
                if (r_dn[xx]) ncnt++;
            }
            if (ncnt < 2u) on = false;
        }
        if (!on) {
            x++;
            continue;
        }
        uint32_t lx = x;
        uint32_t rx = x;
        x++;
        while (x < w) {
            bool xon = (r_cur[x] != 0u);
            if (xon && despeckle) {
                uint32_t ncnt = 0u;
                uint32_t xl = (x > 0u) ? (x - 1u) : 0u;
                uint32_t xr = (x + 1u < w) ? (x + 1u) : (w - 1u);
                for (uint32_t xx = xl; xx <= xr; ++xx) {
                    if (r_up[xx]) ncnt++;
                    if (r_cur[xx]) ncnt++;
                    if (r_dn[xx]) ncnt++;
                }
                if (ncnt < 2u) xon = false;
            }
            if (!xon) break;
            rx = x;
            x++;
        }

        uint32_t span_len = (rx - lx) + 1u;
        *total_defect_px += span_len;

        uint16_t lbl = 0u;
        for (uint32_t pi = 0u; pi < prev_cnt; ++pi) {
            uint32_t plx = (uint32_t)prev_spans[pi].lx;
            uint32_t prx = (uint32_t)prev_spans[pi].rx;
            if (lx <= prx + 1u && rx + 1u >= plx) {
                uint16_t pl = prev_spans[pi].label;
                if (lbl == 0u) {
                    lbl = aoi_uf_find(sc->uf_parent, pl);
                } else {
                    lbl = aoi_uf_union(sc->uf_parent, lbl, pl);
                }
            }
        }
        if (lbl == 0u) {
            if (*next_label < BLOOM_AOI_MAX_DEFECT_LABELS) {
                lbl = (*next_label)++;
                sc->uf_parent[lbl] = lbl;
                sc->bb_min_x[lbl] = (uint16_t)lx;
                sc->bb_min_y[lbl] = (uint16_t)y_proc;
                sc->bb_max_x[lbl] = (uint16_t)rx;
                sc->bb_max_y[lbl] = (uint16_t)y_proc;
                sc->comp_area[lbl] = 0u;
                sc->comp_sum_sev[lbl] = 0u;
                sc->comp_max_sev[lbl] = 0u;
                sc->comp_sum_x[lbl] = 0u;
                sc->comp_sum_y[lbl] = 0u;
            } else {
                lbl = (uint16_t)(BLOOM_AOI_MAX_DEFECT_LABELS - 1u);
            }
        }

        if (lx < (uint32_t)sc->bb_min_x[lbl]) sc->bb_min_x[lbl] = (uint16_t)lx;
        if (rx > (uint32_t)sc->bb_max_x[lbl]) sc->bb_max_x[lbl] = (uint16_t)rx;
        if (y_proc < (uint32_t)sc->bb_min_y[lbl]) sc->bb_min_y[lbl] = (uint16_t)y_proc;
        if (y_proc > (uint32_t)sc->bb_max_y[lbl]) sc->bb_max_y[lbl] = (uint16_t)y_proc;

        sc->comp_area[lbl] += span_len;
        uint64_t sum_x = ((uint64_t)span_len * ((uint64_t)lx + (uint64_t)rx)) / 2u;
        sc->comp_sum_x[lbl] += sum_x;
        sc->comp_sum_y[lbl] += (uint64_t)span_len * (uint64_t)y_proc;
        for (uint32_t xx = lx; xx <= rx; ++xx) {
            uint8_t sv = sc->row_res[xx];
            sc->comp_sum_sev[lbl] += (uint32_t)sv;
            if (sv > sc->comp_max_sev[lbl]) sc->comp_max_sev[lbl] = sv;
        }

        if (scnt < BLOOM_AOI_MAX_ROW_SPANS) {
            cur_spans[scnt].lx = (uint16_t)lx;
            cur_spans[scnt].rx = (uint16_t)rx;
            cur_spans[scnt].label = lbl;
            cur_spans[scnt]._pad = 0u;
            scnt++;
        }
    }
    *cur_cnt = scnt;
}

bool bloom_aoi_golden_diff(const uint8_t *golden, const uint8_t *sample,
                           uint32_t width, uint32_t height,
                           const BloomAoiGoldenOpts *opts,
                           BloomAoiGoldenScratch *scratch,
                           uint8_t *out_residual,
                           BloomAoiGoldenResult *out_result) {
    if (!golden || !sample || !scratch || !out_result) return false;
    memset(out_result, 0, sizeof(*out_result));
    if (!aoi_valid_dims(width, height)) return false;

    BloomAoiGoldenOpts cfg;
    if (opts) {
        cfg = *opts;
    } else {
        bloom_aoi_golden_default_opts(&cfg);
    }
    float max_shift = (cfg.max_shift_px > 0.0f) ? aoi_clampf(cfg.max_shift_px, 0.0f, 128.0f) : 16.0f;
    float max_ang = (cfg.max_angle_rad >= 0.0f) ? aoi_clampf(cfg.max_angle_rad, 0.0f, 0.5f) : 0.087266f;
    float def_thresh = (cfg.defect_thresh > 0.0f) ? cfg.defect_thresh : 25.0f;
    float edge_k = (cfg.use_edge_suppress && cfg.edge_suppress_k > 0.0f) ? cfg.edge_suppress_k : 0.0f;
    uint32_t min_def_px = (cfg.min_defect_pixels > 0u) ? cfg.min_defect_pixels : 4u;
    uint32_t border_px = cfg.border_ignore_px;
    if (border_px * 2u >= width || border_px * 2u >= height) {
        border_px = 0u;
    }

    float dx = 0.0f, dy = 0.0f, ang = 0.0f;
    float gain = 1.0f, bias = 0.0f;

    /* Stage 1: Coarse-to-Fine Rigid + Illumination-Robust Alignment. */
    if (cfg.enable_alignment && width >= 16u && height >= 16u) {
        AoiPyrPlane gp[4];
        AoiPyrPlane sp[4];
        gp[0] = (AoiPyrPlane){golden, width, height, 1u};
        sp[0] = (AoiPyrPlane){sample, width, height, 1u};

        uint32_t s1 = 2u;
        while ((size_t)(width / s1) * (size_t)(height / s1) > BLOOM_AOI_GOLDEN_PYR_L1_MAX_PIX &&
               s1 < 16u) {
            s1 *= 2u;
        }

        uint8_t *g_bufs[4] = {NULL, scratch->gold_l1, scratch->gold_l2, scratch->gold_l3};
        uint8_t *s_bufs[4] = {NULL, scratch->samp_l1, scratch->samp_l2, scratch->samp_l3};
        size_t caps[4] = {0u, BLOOM_AOI_GOLDEN_PYR_L1_MAX_PIX, BLOOM_AOI_GOLDEN_PYR_L2_MAX_PIX,
                          BLOOM_AOI_GOLDEN_PYR_L3_MAX_PIX};

        uint32_t levels = 1u;
        for (uint32_t lv = 1u; lv < 4u; ++lv) {
            uint32_t f = (lv == 1u) ? s1 : 2u;
            uint32_t nw = gp[lv - 1u].w / f;
            uint32_t nh = gp[lv - 1u].h / f;
            if (nw < 16u || nh < 16u || (size_t)nw * (size_t)nh > caps[lv]) break;
            aoi_downsample_box(gp[lv - 1u].buf, gp[lv - 1u].w, gp[lv - 1u].h, f,
                               g_bufs[lv], &gp[lv].w, &gp[lv].h);
            gp[lv].buf = g_bufs[lv];
            gp[lv].scale = gp[lv - 1u].scale * f;

            aoi_downsample_box(sp[lv - 1u].buf, sp[lv - 1u].w, sp[lv - 1u].h, f,
                               s_bufs[lv], &sp[lv].w, &sp[lv].h);
            sp[lv].buf = s_bufs[lv];
            sp[lv].scale = sp[lv - 1u].scale * f;
            levels++;
        }

        /* Coarse search at top pyramid level. */
        uint32_t clv = levels - 1u;
        const AoiPyrPlane *cg = &gp[clv];
        const AoiPyrPlane *cs = &sp[clv];
        float cscale = (float)cg->scale;
        int32_t s_rng = (int32_t)ceilf(max_shift / cscale);
        if (s_rng > 24) s_rng = 24;

        float mean_g = 0.0f, mean_s = 0.0f;
        if (cfg.normalize_illumination) {
            double sg = 0.0, ss = 0.0;
            size_t cn = (size_t)cg->w * (size_t)cg->h;
            for (size_t i = 0u; i < cn; ++i) {
                sg += (double)cg->buf[i];
                ss += (double)cs->buf[i];
            }
            mean_g = (float)(sg / (double)cn);
            mean_s = (float)(ss / (double)cn);
        }

        float ang_step = 0.025f;
        int32_t a_steps = (max_ang > 1e-4f) ? (int32_t)ceilf(max_ang / ang_step) : 0;
        if (a_steps > 12) a_steps = 12;

        float ccx = 0.5f * (float)(cg->w - 1u);
        float ccy = 0.5f * (float)(cg->h - 1u);
        uint32_t rx0 = cg->w / 6u;
        uint32_t ry0 = cg->h / 6u;
        uint32_t rx1 = cg->w - rx0;
        uint32_t ry1 = cg->h - ry0;
        uint32_t cstep = (cg->w * cg->h > 8192u) ? 2u : 1u;

        float best_err = 1e30f;
        float best_cdx = 0.0f, best_cdy = 0.0f, best_ang = 0.0f;
        float max_cx = (float)(cg->w - 1u);
        float max_cy = (float)(cg->h - 1u);

        for (int32_t ai = -a_steps; ai <= a_steps; ++ai) {
            float ta = (a_steps > 0) ? ((float)ai / (float)a_steps) * max_ang : 0.0f;
            float ca = cosf(ta);
            float sa = sinf(ta);
            for (int32_t dyi = -s_rng; dyi <= s_rng; ++dyi) {
                for (int32_t dxi = -s_rng; dxi <= s_rng; ++dxi) {
                    double err_sum = 0.0;
                    uint32_t ecnt = 0u;
                    for (uint32_t y = ry0; y < ry1; y += cstep) {
                        float ry = (float)y - ccy;
                        size_t row = (size_t)y * (size_t)cg->w;
                        for (uint32_t x = rx0; x < rx1; x += cstep) {
                            float rx = (float)x - ccx;
                            float sx = ccx + rx * ca - ry * sa + (float)dxi;
                            float sy = ccy + rx * sa + ry * ca + (float)dyi;
                            if (sx < 0.0f || sy < 0.0f || sx > max_cx || sy > max_cy) continue;
                            float sv = aoi_sample_bilinear(cs->buf, cs->w, cs->h, sx, sy) - mean_s;
                            float gv = (float)cg->buf[row + (size_t)x] - mean_g;
                            float d = fabsf(sv - gv);
                            if (d > 40.0f) d = 40.0f;
                            err_sum += (double)d;
                            ecnt++;
                        }
                    }
                    if (ecnt >= 16u) {
                        float avg = (float)(err_sum / (double)ecnt);
                        if (avg < best_err) {
                            best_err = avg;
                            best_cdx = (float)dxi;
                            best_cdy = (float)dyi;
                            best_ang = ta;
                        }
                    }
                }
            }
        }

        dx = best_cdx;
        dy = best_cdy;
        ang = best_ang;
        bias = cfg.normalize_illumination ? (mean_g - mean_s) : 0.0f;

        /* Coarse-to-fine Cauchy-weighted Lucas-Kanade refinement down to Level 0. */
        for (uint32_t slv = 0u; slv < levels; ++slv) {
            uint32_t lv = (levels - 1u) - slv;
            aoi_lk_align_level(gp[lv].buf, sp[lv].buf, gp[lv].w, gp[lv].h,
                               cfg.normalize_illumination, &dx, &dy, &ang, &bias);
            if (lv > 0u) {
                uint32_t ratio = gp[lv].scale / gp[lv - 1u].scale;
                dx *= (float)ratio;
                dy *= (float)ratio;
            }
        }

        /* Robust linear illumination (gain, bias) on aligned inliers. */
        if (cfg.normalize_illumination) {
            float ca = cosf(ang);
            float sa = sinf(ang);
            float icx = 0.5f * (float)(width - 1u);
            float icy = 0.5f * (float)(height - 1u);
            float max_x = (float)(width - 1u);
            float max_y = (float)(height - 1u);
            uint32_t rstride = ((size_t)width * (size_t)height > 65536u) ? 4u : 1u;

            double n_in = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
            for (uint32_t y = border_px; y + border_px < height; y += rstride) {
                float ry = (float)y - icy;
                size_t row = (size_t)y * (size_t)width;
                for (uint32_t x = border_px; x + border_px < width; x += rstride) {
                    float rx = (float)x - icx;
                    float psx = icx + rx * ca - ry * sa + dx;
                    float psy = icy + rx * sa + ry * ca + dy;
                    if (psx < 0.5f || psy < 0.5f || psx > max_x - 0.5f || psy > max_y - 0.5f) {
                        continue;
                    }
                    float sv = aoi_sample_bilinear(sample, width, height, psx, psy);
                    float gv = (float)golden[row + (size_t)x];
                    if (fabsf((sv + bias) - gv) > 35.0f) continue;
                    n_in += 1.0;
                    sx += (double)sv;
                    sy += (double)gv;
                    sxx += (double)sv * (double)sv;
                    sxy += (double)sv * (double)gv;
                }
            }
            if (n_in >= 32.0) {
                double denom = n_in * sxx - sx * sx;
                if (fabs(denom) > 1e-6) {
                    double fgain = (n_in * sxy - sx * sy) / denom;
                    if (fgain >= 0.5 && fgain <= 2.0) {
                        gain = (float)fgain;
                        bias = (float)((sy - fgain * sx) / n_in);
                    }
                }
            }
        }
    }

    /* Stage 2: Streaming Row-by-Row Residual Map + Span Union-Find Defect Extraction. */
    float ca = cosf(ang);
    float sa = sinf(ang);
    float icx = 0.5f * (float)(width - 1u);
    float icy = 0.5f * (float)(height - 1u);
    float max_x = (float)(width - 1u);
    float max_y = (float)(height - 1u);

    uint16_t next_label = 1u;
    uint32_t total_def_px = 0u;
    uint32_t prev_cnt = 0u;
    uint32_t cur_cnt = 0u;
    BloomAoiSpan *prev_spans = scratch->spans_a;
    BloomAoiSpan *cur_spans = scratch->spans_b;

    double res_sum = 0.0;
    uint64_t res_cnt = 0u;
    float max_res = 0.0f;

    memset(scratch->row_bin, 0, sizeof(scratch->row_bin));

    for (uint32_t y = 0u; y < height; ++y) {
        uint8_t *rbin = scratch->row_bin[y % 3u];
        float ry = (float)y - icy;
        size_t row = (size_t)y * (size_t)width;
        bool y_in_bounds = (y >= border_px && y + border_px < height);

        for (uint32_t x = 0u; x < width; ++x) {
            uint8_t res_u8 = 0u;
            uint8_t bin_u8 = 0u;
            if (y_in_bounds && x >= border_px && x + border_px < width) {
                float rx = (float)x - icx;
                float psx = icx + rx * ca - ry * sa + dx;
                float psy = icy + rx * sa + ry * ca + dy;
                if (psx >= 0.5f && psy >= 0.5f && psx <= max_x - 0.5f && psy <= max_y - 0.5f) {
                    float sv = aoi_clampf(
                        gain * aoi_sample_bilinear(sample, width, height, psx, psy) + bias,
                        0.0f, 255.0f);
                    float diff = fabsf(sv - (float)golden[row + (size_t)x]);
                    if (edge_k > 0.0f && x > 0u && x + 1u < width && y > 0u && y + 1u < height) {
                        float gx = 0.5f * fabsf((float)golden[row + (size_t)(x + 1u)] -
                                                (float)golden[row + (size_t)(x - 1u)]);
                        float gy = 0.5f * fabsf((float)golden[(size_t)(y + 1u) * (size_t)width + (size_t)x] -
                                                (float)golden[(size_t)(y - 1u) * (size_t)width + (size_t)x]);
                        diff -= edge_k * (gx + gy);
                        if (diff < 0.0f) diff = 0.0f;
                    }
                    if (diff > max_res) max_res = diff;
                    res_sum += (double)diff;
                    res_cnt++;

                    float clamped = (diff > 255.0f) ? 255.0f : diff;
                    res_u8 = (uint8_t)lroundf(clamped);
                    if (diff >= def_thresh) bin_u8 = 1u;
                }
            }
            scratch->row_res[x] = res_u8;
            rbin[x] = bin_u8;
            if (out_residual) out_residual[row + (size_t)x] = res_u8;
        }

        if (y > 0u) {
            aoi_process_defect_row(scratch, width, height, y - 1u, cfg.despeckle,
                                   prev_spans, prev_cnt, cur_spans, &cur_cnt,
                                   &next_label, &total_def_px);
            BloomAoiSpan *tmp = prev_spans;
            prev_spans = cur_spans;
            cur_spans = tmp;
            prev_cnt = cur_cnt;
        }
    }

    aoi_process_defect_row(scratch, width, height, height - 1u, cfg.despeckle,
                           prev_spans, prev_cnt, cur_spans, &cur_cnt,
                           &next_label, &total_def_px);

    /* Stage 3: Merge Union-Find root stats & sort defect boxes. */
    for (uint16_t l = 1u; l < next_label; ++l) {
        uint16_t root = aoi_uf_find(scratch->uf_parent, l);
        if (root == l) continue;
        if (scratch->bb_min_x[l] < scratch->bb_min_x[root]) scratch->bb_min_x[root] = scratch->bb_min_x[l];
        if (scratch->bb_min_y[l] < scratch->bb_min_y[root]) scratch->bb_min_y[root] = scratch->bb_min_y[l];
        if (scratch->bb_max_x[l] > scratch->bb_max_x[root]) scratch->bb_max_x[root] = scratch->bb_max_x[l];
        if (scratch->bb_max_y[l] > scratch->bb_max_y[root]) scratch->bb_max_y[root] = scratch->bb_max_y[l];
        scratch->comp_area[root] += scratch->comp_area[l];
        scratch->comp_sum_sev[root] += scratch->comp_sum_sev[l];
        scratch->comp_sum_x[root] += scratch->comp_sum_x[l];
        scratch->comp_sum_y[root] += scratch->comp_sum_y[l];
        if (scratch->comp_max_sev[l] > scratch->comp_max_sev[root]) {
            scratch->comp_max_sev[root] = scratch->comp_max_sev[l];
        }
        scratch->comp_area[l] = 0u;
    }

    uint32_t out_def_cnt = 0u;
    uint32_t filtered_def_px = 0u;
    for (uint16_t l = 1u; l < next_label; ++l) {
        if (scratch->uf_parent[l] != l) continue;
        uint32_t area = scratch->comp_area[l];
        if (area < min_def_px) continue;
        filtered_def_px += area;

        BloomAoiDefectBox box;
        box.x = (uint32_t)scratch->bb_min_x[l];
        box.y = (uint32_t)scratch->bb_min_y[l];
        box.width = ((uint32_t)scratch->bb_max_x[l] - box.x) + 1u;
        box.height = ((uint32_t)scratch->bb_max_y[l] - box.y) + 1u;
        box.area_px = area;
        box.cx = (float)scratch->comp_sum_x[l] / (float)area;
        box.cy = (float)scratch->comp_sum_y[l] / (float)area;
        box.mean_severity = (float)scratch->comp_sum_sev[l] / (float)area;
        box.max_severity = (float)scratch->comp_max_sev[l];

        if (out_def_cnt < BLOOM_AOI_MAX_DEFECTS) {
            out_result->defects[out_def_cnt++] = box;
        } else {
            uint32_t worst = 0u;
            for (uint32_t k = 1u; k < BLOOM_AOI_MAX_DEFECTS; ++k) {
                if (out_result->defects[k].area_px < out_result->defects[worst].area_px) worst = k;
            }
            if (box.area_px > out_result->defects[worst].area_px) {
                out_result->defects[worst] = box;
            }
        }
    }

    for (uint32_t i = 0u; i < out_def_cnt; ++i) {
        for (uint32_t j = i + 1u; j < out_def_cnt; ++j) {
            if (out_result->defects[j].area_px > out_result->defects[i].area_px) {
                BloomAoiDefectBox tmp = out_result->defects[i];
                out_result->defects[i] = out_result->defects[j];
                out_result->defects[j] = tmp;
            }
        }
    }

    out_result->valid = true;
    out_result->align_dx = dx;
    out_result->align_dy = dy;
    out_result->align_angle_rad = ang;
    out_result->illum_gain = gain;
    out_result->illum_bias = bias;
    out_result->mean_residual = (res_cnt > 0u) ? (float)(res_sum / (double)res_cnt) : 0.0f;
    out_result->max_residual = max_res;
    out_result->total_defect_pixels = filtered_def_px;
    out_result->num_defects = out_def_cnt;
    out_result->passed = (out_def_cnt == 0u && filtered_def_px <= cfg.max_allowed_defect_pixels);
    return true;
}
