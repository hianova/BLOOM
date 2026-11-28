#include "bloom_gpu.h"
#include "bloom_host.h"
#include "bloom_mesh_builder.h"
#include "bloom_scene.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

static constexpr float kPi = 3.14159265359f;
static constexpr float kTwoPi = 6.28318530718f;
static constexpr uint32_t kTexDim = 512u;

static inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

static inline float smoothstepf(float e0, float e1, float x) {
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static inline uint8_t to_u8(float v) {
    int q = (int)lroundf(clampf(v, 0.0f, 1.0f) * 255.0f);
    return (uint8_t)clampf((float)q, 0.0f, 255.0f);
}

static inline uint32_t hash2(int x, int y, uint32_t seed) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

static inline float vnoise2_periodic(float x, float y, int period_x, int period_y, uint32_t seed) {
    float fx = floorf(x);
    float fy = floorf(y);
    float tx = x - fx;
    float ty = y - fy;
    float ux = tx * tx * (3.0f - 2.0f * tx);
    float uy = ty * ty * (3.0f - 2.0f * ty);
    int ix0 = ((int)fx % period_x + period_x) % period_x;
    int iy0 = ((int)fy % period_y + period_y) % period_y;
    int ix1 = (ix0 + 1) % period_x;
    int iy1 = (iy0 + 1) % period_y;
    auto rnd = [&](int gx, int gy) -> float {
        return (float)(hash2(gx, gy, seed) & 0xFFFFu) / 65535.0f;
    };
    float a = rnd(ix0, iy0);
    float b = rnd(ix1, iy0);
    float c = rnd(ix0, iy1);
    float d = rnd(ix1, iy1);
    return lerpf(lerpf(a, b, ux), lerpf(c, d, ux), uy);
}

static float fbm_periodic(float u, float v, float base_freq, int octaves, uint32_t seed) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    float freq = base_freq;
    for (int o = 0; o < octaves; ++o) {
        int per = std::max(1, (int)lroundf(freq));
        sum += amp * vnoise2_periodic(u * freq, v * freq, per, per, seed + (uint32_t)o * 97u);
        norm += amp;
        amp *= 0.5f;
        freq *= 2.0f;
    }
    return sum / std::max(norm, 1e-5f);
}

static float vnoise2_open(float x, float y, uint32_t seed) {
    float fx = floorf(x);
    float fy = floorf(y);
    float tx = x - fx;
    float ty = y - fy;
    float ux = tx * tx * (3.0f - 2.0f * tx);
    float uy = ty * ty * (3.0f - 2.0f * ty);
    int ix0 = (int)fx;
    int iy0 = (int)fy;
    auto rnd = [&](int gx, int gy) -> float {
        return (float)(hash2(gx, gy, seed) & 0xFFFFu) / 65535.0f;
    };
    float a = rnd(ix0, iy0);
    float b = rnd(ix0 + 1, iy0);
    float c = rnd(ix0, iy0 + 1);
    float d = rnd(ix0 + 1, iy0 + 1);
    return lerpf(lerpf(a, b, ux), lerpf(c, d, ux), uy);
}

static float fbm_open(float x, float y, int octaves, uint32_t seed) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    float freq = 1.0f;
    for (int o = 0; o < octaves; ++o) {
        sum += amp * vnoise2_open(x * freq, y * freq, seed + (uint32_t)o * 131u);
        norm += amp;
        amp *= 0.5f;
        freq *= 2.05f;
    }
    return sum / std::max(norm, 1e-5f);
}

static void euler_yxz_to_quat(float yaw, float pitch, float roll, float q[4]) {
    float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f);
    float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
    float cr = cosf(roll * 0.5f), sr = sinf(roll * 0.5f);
    q[0] = cy * sp * cr + sy * cp * sr;
    q[1] = sy * cp * cr - cy * sp * sr;
    q[2] = cy * cp * sr - sy * sp * cr;
    q[3] = cy * cp * cr + sy * sp * sr;
}

/* ============================================================================
 * Procedural 512x512 RGBA8 Textures
 * ============================================================================ */

static std::vector<uint8_t> gen_sky_emissive_tex() {
    std::vector<uint8_t> px((size_t)kTexDim * kTexDim * 4u, 255u);
    /* u in [0..1] left->right, v in [0..1] bottom->top */
    for (uint32_t y = 0u; y < kTexDim; ++y) {
        float v = (float)y / (float)(kTexDim - 1u);
        for (uint32_t x = 0u; x < kTexDim; ++x) {
            float u = (float)x / (float)(kTexDim - 1u);

            /* Multi-scale domain-warped storm cloud billows */
            float wx = fbm_open(u * 5.8f + 1.3f, v * 7.2f, 4, 11u);
            float wy = fbm_open(u * 6.4f + 7.1f, v * 5.8f + 2.7f, 4, 29u);
            float cld_macro = fbm_open(u * 7.2f + wx * 1.75f, v * 10.5f + wy * 1.25f, 5, 47u);
            float cld_detail = fbm_open(u * 17.0f - wy * 1.3f, v * 25.0f + wx * 1.0f, 4, 83u);
            float clouds = clampf(cld_macro * 0.64f + cld_detail * 0.36f, 0.0f, 1.0f);

            /* Vertical light break directly above the sea cleft (u ~ 0.555) */
            float meander = (wx - 0.5f) * 0.048f + (cld_detail - 0.5f) * 0.016f - (v - 0.45f) * 0.022f;
            float shaft_cx = 0.555f + meander;
            float dx = fabsf(u - shaft_cx);
            float core_w = lerpf(0.018f, 0.044f, smoothstepf(0.18f, 0.72f, v));
            float beam = expf(-(dx * dx) / (2.0f * core_w * core_w));
            float inner_halo = expf(-(dx * dx) / (2.0f * 0.068f * 0.068f));
            float outer_halo = expf(-(dx * dx) / (2.0f * 0.160f * 0.160f));

            /* Dramatic vertical break peaking in mid-upper sky + atmospheric mist at cleft horizon */
            float vert_break = smoothstepf(0.16f, 0.46f, v) * (1.0f - smoothstepf(0.68f, 0.90f, v));
            float upper_lip = expf(-((v - 0.54f) * (v - 0.54f)) / (2.0f * 0.15f * 0.15f));
            float cleft_mist = expf(-((v - 0.27f) * (v - 0.27f)) / (2.0f * 0.075f * 0.075f)) *
                               expf(-((u - 0.552f) * (u - 0.552f)) / (2.0f * 0.075f * 0.075f));
            float horizon_band = expf(-((v - 0.25f) * (v - 0.25f)) / (2.0f * 0.07f * 0.07f)) *
                                 expf(-((u - 0.54f) * (u - 0.54f)) / (2.0f * 0.30f * 0.30f));

            float cloud_occlusion = smoothstepf(0.36f, 0.75f, clouds) * (1.0f - beam * 0.72f);
            float shaft = beam * (0.58f + 0.42f * (1.0f - cloud_occlusion)) * (0.25f + 0.75f * vert_break);
            float halo = (inner_halo * 0.42f + outer_halo * 0.18f) * (1.0f - cloud_occlusion * 0.78f) *
                         (0.22f + 0.78f * upper_lip);

            float cloud_ridges = smoothstepf(0.24f, 0.74f, 1.0f - clouds) *
                                 (0.015f + 0.24f * outer_halo) * (1.0f - smoothstepf(0.60f, 0.88f, v));
            float side_vignette = smoothstepf(0.06f, 0.36f, u) * smoothstepf(0.94f, 0.64f, u);
            float top_vignette = 1.0f - smoothstepf(0.64f, 0.92f, v);

            float lum = (0.008f + cloud_ridges + horizon_band * 0.10f) * (0.20f + 0.80f * side_vignette) * top_vignette
                      + halo
                      + shaft * 0.98f
                      + cleft_mist * 0.36f;

            float warm_t = clampf(shaft * 1.15f + inner_halo * 0.45f + cleft_mist * 0.6f, 0.0f, 1.0f);
            float r = lum * lerpf(0.88f, 1.00f, warm_t);
            float g = lum * lerpf(0.81f, 0.93f, warm_t);
            float b = lum * lerpf(0.68f, 0.76f, warm_t);

            size_t idx = ((size_t)y * kTexDim + x) * 4u;
            px[idx + 0u] = to_u8(r);
            px[idx + 1u] = to_u8(g);
            px[idx + 2u] = to_u8(b);
            px[idx + 3u] = 255u;
        }
    }
    return px;
}

static void gen_basalt_textures(std::vector<uint8_t> &alb, std::vector<uint8_t> &nrm, std::vector<uint8_t> &mr) {
    alb.assign((size_t)kTexDim * kTexDim * 4u, 255u);
    nrm.assign((size_t)kTexDim * kTexDim * 4u, 255u);
    mr.assign((size_t)kTexDim * kTexDim * 4u, 255u);
    std::vector<float> hmap((size_t)kTexDim * kTexDim, 0.0f);

    for (uint32_t y = 0u; y < kTexDim; ++y) {
        float v = (float)y / (float)kTexDim;
        for (uint32_t x = 0u; x < kTexDim; ++x) {
            float u = (float)x / (float)kTexDim;
            float col_f = fbm_periodic(u, v * 0.25f, 14.0f, 4, 101u);
            float micro = fbm_periodic(u, v, 18.0f, 4, 211u);
            float strata = sinf(v * kTwoPi * 8.0f + col_f * 2.8f) * 0.5f + 0.5f;
            float crack = fabsf(fbm_periodic(u, v, 9.0f, 3, 307u) - 0.5f);
            float h = col_f * 0.52f + micro * 0.30f + strata * 0.10f + smoothstepf(0.02f, 0.18f, crack) * 0.08f;
            hmap[(size_t)y * kTexDim + x] = h;

            float base = 0.036f + h * 0.068f;
            size_t idx = ((size_t)y * kTexDim + x) * 4u;
            alb[idx + 0u] = to_u8(base * 1.06f);
            alb[idx + 1u] = to_u8(base * 0.98f);
            alb[idx + 2u] = to_u8(base * 0.88f);
            alb[idx + 3u] = 255u;

            mr[idx + 0u] = 255u;
            mr[idx + 1u] = to_u8(clampf(0.42f + (1.0f - h) * 0.38f, 0.32f, 0.85f));
            mr[idx + 2u] = to_u8(0.05f);
            mr[idx + 3u] = 255u;
        }
    }

    const float strength = 5.0f;
    for (uint32_t y = 0u; y < kTexDim; ++y) {
        uint32_t ym = (y + kTexDim - 1u) % kTexDim;
        uint32_t yp = (y + 1u) % kTexDim;
        for (uint32_t x = 0u; x < kTexDim; ++x) {
            uint32_t xm = (x + kTexDim - 1u) % kTexDim;
            uint32_t xp = (x + 1u) % kTexDim;
            float dhdx = (hmap[(size_t)y * kTexDim + xp] - hmap[(size_t)y * kTexDim + xm]) * strength;
            float dhdy = (hmap[(size_t)yp * kTexDim + x] - hmap[(size_t)ym * kTexDim + x]) * strength;
            float nx = -dhdx, ny = -dhdy, nz = 1.0f;
            float inv = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);
            size_t idx = ((size_t)y * kTexDim + x) * 4u;
            nrm[idx + 0u] = to_u8(nx * inv * 0.5f + 0.5f);
            nrm[idx + 1u] = to_u8(ny * inv * 0.5f + 0.5f);
            nrm[idx + 2u] = to_u8(nz * inv * 0.5f + 0.5f);
            nrm[idx + 3u] = 255u;
        }
    }
}

static void gen_ocean_textures(std::vector<uint8_t> &nrm, std::vector<uint8_t> &mr) {
    nrm.assign((size_t)kTexDim * kTexDim * 4u, 255u);
    mr.assign((size_t)kTexDim * kTexDim * 4u, 255u);

    struct WaveOct {
        float kx, ky, amp, phase;
    };
    /* Balanced multi-band choppy wave harmonics so foreground & midground both break into crisp glints */
    const WaveOct waves[] = {
        { 3.0f,  4.0f, 0.045f, 0.4f},
        {-4.0f,  5.0f, 0.042f, 1.7f},
        { 5.0f, -4.0f, 0.038f, 2.9f},
        {-6.0f,  7.0f, 0.035f, 0.8f},
        { 7.0f,  8.0f, 0.032f, 3.5f},
        {-8.0f,  6.0f, 0.029f, 1.1f},
        { 9.0f, -8.0f, 0.026f, 4.2f},
        {-11.0f, 12.0f, 0.024f, 2.3f},
        {13.0f, 10.0f, 0.021f, 5.1f},
        {-14.0f, -11.0f, 0.018f, 0.2f},
        {16.0f, 15.0f, 0.016f, 3.8f},
        {-19.0f, 16.0f, 0.013f, 1.9f},
        {22.0f, -19.0f, 0.011f, 4.7f},
        {-25.0f, 21.0f, 0.009f, 2.6f},
        {29.0f, 26.0f, 0.008f, 0.9f},
        {-34.0f, 30.0f, 0.006f, 3.1f}
    };

    for (uint32_t y = 0u; y < kTexDim; ++y) {
        float v = (float)y / (float)kTexDim;
        for (uint32_t x = 0u; x < kTexDim; ++x) {
            float u = (float)x / (float)kTexDim;
            float dhdu = 0.0f;
            float dhdv = 0.0f;
            float crest = 0.0f;
            for (const WaveOct &w : waves) {
                float arg = kTwoPi * (w.kx * u + w.ky * v) + w.phase;
                float s = sinf(arg);
                float c = cosf(arg);
                float steep = 1.0f + 0.45f * s;
                dhdu += w.amp * w.kx * c * steep;
                dhdv += w.amp * w.ky * c * steep;
                crest += w.amp * s;
            }
            float micro = (fbm_periodic(u, v, 40.0f, 2, 701u) - 0.5f) * 0.24f;
            float nx = -dhdu * 0.165f + micro * 0.14f;
            float ny = -dhdv * 0.165f - micro * 0.12f;
            float nz = 1.0f;
            float inv = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);

            size_t idx = ((size_t)y * kTexDim + x) * 4u;
            nrm[idx + 0u] = to_u8(nx * inv * 0.5f + 0.5f);
            nrm[idx + 1u] = to_u8(ny * inv * 0.5f + 0.5f);
            nrm[idx + 2u] = to_u8(nz * inv * 0.5f + 0.5f);
            nrm[idx + 3u] = 255u;

            float r_mod = clampf(0.46f + crest * 0.45f + fabsf(micro) * 0.45f, 0.26f, 0.80f);
            mr[idx + 0u] = 255u;
            mr[idx + 1u] = to_u8(r_mod);
            mr[idx + 2u] = to_u8(0.03f);
            mr[idx + 3u] = 255u;
        }
    }
}

static void gen_wood_textures(std::vector<uint8_t> &alb, std::vector<uint8_t> &nrm) {
    alb.assign((size_t)kTexDim * kTexDim * 4u, 255u);
    nrm.assign((size_t)kTexDim * kTexDim * 4u, 255u);
    std::vector<float> hmap((size_t)kTexDim * kTexDim, 0.0f);

    for (uint32_t y = 0u; y < kTexDim; ++y) {
        float v = (float)y / (float)kTexDim;
        for (uint32_t x = 0u; x < kTexDim; ++x) {
            float u = (float)x / (float)kTexDim;
            float plank_coord = v * 10.0f;
            float plank_frac = plank_coord - floorf(plank_coord);
            float seam = 1.0f - smoothstepf(0.0f, 0.06f, plank_frac) * smoothstepf(1.0f, 0.94f, plank_frac);
            float grain = sinf((v * 52.0f + fbm_periodic(u, v, 6.0f, 3, 503u) * 5.0f) * kTwoPi) * 0.5f + 0.5f;
            float var = fbm_periodic(u, v, 8.0f, 3, 607u);
            float h = grain * 0.32f + var * 0.45f - seam * 0.78f;
            hmap[(size_t)y * kTexDim + x] = h;

            float shade = (0.28f + 0.44f * var + 0.18f * grain) * (1.0f - seam * 0.72f);
            size_t idx = ((size_t)y * kTexDim + x) * 4u;
            alb[idx + 0u] = to_u8(0.11f * shade);
            alb[idx + 1u] = to_u8(0.08f * shade);
            alb[idx + 2u] = to_u8(0.06f * shade);
            alb[idx + 3u] = 255u;
        }
    }

    for (uint32_t y = 0u; y < kTexDim; ++y) {
        uint32_t ym = (y + kTexDim - 1u) % kTexDim;
        uint32_t yp = (y + 1u) % kTexDim;
        for (uint32_t x = 0u; x < kTexDim; ++x) {
            uint32_t xm = (x + kTexDim - 1u) % kTexDim;
            uint32_t xp = (x + 1u) % kTexDim;
            float dhdx = (hmap[(size_t)y * kTexDim + xp] - hmap[(size_t)y * kTexDim + xm]) * 2.4f;
            float dhdy = (hmap[(size_t)yp * kTexDim + x] - hmap[(size_t)ym * kTexDim + x]) * 2.4f;
            float nx = -dhdx, ny = -dhdy, nz = 1.0f;
            float inv = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);
            size_t idx = ((size_t)y * kTexDim + x) * 4u;
            nrm[idx + 0u] = to_u8(nx * inv * 0.5f + 0.5f);
            nrm[idx + 1u] = to_u8(ny * inv * 0.5f + 0.5f);
            nrm[idx + 2u] = to_u8(nz * inv * 0.5f + 0.5f);
            nrm[idx + 3u] = 255u;
        }
    }
}

/* ============================================================================
 * Grid Normal Helper + Procedural Scene Geometry Templates (via BloomMeshBuilder)
 * ============================================================================ */

static void compute_grid_normals(uint32_t nu, uint32_t nv,
                                 const std::vector<float> &pos,
                                 const float scale[3],
                                 std::vector<float> &out_nrm) {
    out_nrm.resize((size_t)nu * nv * 3u);
    for (uint32_t j = 0u; j < nv; ++j) {
        uint32_t jm = (j > 0u) ? (j - 1u) : 0u;
        uint32_t jp = (j + 1u < nv) ? (j + 1u) : (nv - 1u);
        for (uint32_t i = 0u; i < nu; ++i) {
            uint32_t im = (i > 0u) ? (i - 1u) : 0u;
            uint32_t ip = (i + 1u < nu) ? (i + 1u) : (nu - 1u);
            size_t l = (size_t)j * nu + im;
            size_t r = (size_t)j * nu + ip;
            size_t d = (size_t)jm * nu + i;
            size_t u = (size_t)jp * nu + i;

            float dux = (pos[r * 3u + 0u] - pos[l * 3u + 0u]) * scale[0];
            float duy = (pos[r * 3u + 1u] - pos[l * 3u + 1u]) * scale[1];
            float duz = (pos[r * 3u + 2u] - pos[l * 3u + 2u]) * scale[2];
            float dvx = (pos[u * 3u + 0u] - pos[d * 3u + 0u]) * scale[0];
            float dvy = (pos[u * 3u + 1u] - pos[d * 3u + 1u]) * scale[1];
            float dvz = (pos[u * 3u + 2u] - pos[d * 3u + 2u]) * scale[2];

            /* World-space normal (bloom_mb_commit_template_bounds handles scale compensation) */
            float wx = dvy * duz - dvz * duy;
            float wy = dvz * dux - dvx * duz;
            float wz = dvx * duy - dvy * dux;
            float len = sqrtf(wx * wx + wy * wy + wz * wz);
            if (len < 1e-6f) { wx = 0.0f; wy = 1.0f; wz = 0.0f; len = 1.0f; }
            size_t idx = (size_t)j * nu + i;
            out_nrm[idx * 3u + 0u] = wx / len;
            out_nrm[idx * 3u + 1u] = wy / len;
            out_nrm[idx * 3u + 2u] = wz / len;
        }
    }
}

static void add_grid_to_builder(BloomMeshBuilder *mb, uint32_t nu, uint32_t nv,
                                const std::vector<float> &pos,
                                const std::vector<float> &nrm,
                                const std::vector<float> &uv,
                                const float scale[3], bool flip_normal, uint8_t mat_id) {
    uint32_t base = mb->vtx_cnt;
    for (uint32_t j = 0u; j < nv; ++j) {
        for (uint32_t i = 0u; i < nu; ++i) {
            size_t idx = (size_t)j * nu + i;
            float wp[3] = {pos[idx * 3u + 0u] * scale[0],
                           pos[idx * 3u + 1u] * scale[1],
                           pos[idx * 3u + 2u] * scale[2]};
            float wn[3] = {flip_normal ? -nrm[idx * 3u + 0u] : nrm[idx * 3u + 0u],
                           flip_normal ? -nrm[idx * 3u + 1u] : nrm[idx * 3u + 1u],
                           flip_normal ? -nrm[idx * 3u + 2u] : nrm[idx * 3u + 2u]};
            bloom_mb_add_vertex(mb, wp, wn, &uv[idx * 2u], 0u, mat_id);
        }
    }
    for (uint32_t j = 0u; j + 1u < nv; ++j) {
        for (uint32_t i = 0u; i + 1u < nu; ++i) {
            uint32_t i0 = base + j * nu + i;
            uint32_t i1 = i0 + 1u;
            uint32_t i2 = i0 + nu;
            uint32_t i3 = i2 + 1u;
            bloom_mb_add_quad(mb, i0, i2, i3, i1);
        }
    }
}

static uint16_t build_sky_template(BloomScene *sc) {
    const uint32_t nu = 43u, nv = 25u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm((size_t)nu * nv * 3u);
    std::vector<float> uv((size_t)nu * nv * 2u);
    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float az = (tu - 0.5f) * 2.55f;
            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = sinf(az) * 1.48f;
            pos[idx * 3u + 1u] = lerpf(-1.10f, 1.48f, tv);
            pos[idx * 3u + 2u] = (1.0f - cosf(az)) * -1.15f + 0.95f;
            nrm[idx * 3u + 0u] = -sinf(az);
            nrm[idx * 3u + 1u] = 0.0f;
            nrm[idx * 3u + 2u] = -cosf(az);
            uv[idx * 2u + 0u] = tu;
            uv[idx * 2u + 1u] = tv;
        }
    }
    const float one[3] = {1.0f, 1.0f, 1.0f};
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    BloomMeshBuilder mb;
    bloom_mb_init(&mb);
    add_grid_to_builder(&mb, nu, nv, pos, nrm, uv, one, false, 0u);
    uint16_t tid = bloom_mb_commit_template_bounds(&mb, sc, "sky_cyclorama", zero, one);
    bloom_mb_free(&mb);
    return tid;
}

static uint16_t build_ocean_template(BloomScene *sc, const char *name,
                                     uint32_t segs, const float scale[3]) {
    const float span = 3.0f * scale[0];
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    BloomMeshBuilder mb;
    bloom_mb_init(&mb);
    bloom_mb_add_plane_grid(&mb, span, span, segs, segs, 0u);
    uint16_t tid = bloom_mb_commit_template_bounds(&mb, sc, name, zero, scale);
    bloom_mb_free(&mb);
    return tid;
}

static uint16_t build_cliff_template(BloomScene *sc, const char *name, bool is_left,
                                     const float scale[3]) {
    const uint32_t nu = 43u, nv = 25u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm;
    std::vector<float> uv((size_t)nu * nv * 2u);

    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float lx = (tu - 0.5f) * 3.0f;
            float s = is_left ? tu : (1.0f - tu);
            float ridge_h = 0.0f;
            if (is_left) {
                float sweep = powf(smoothstepf(0.03f, 0.90f, s), 1.45f);
                float crags = (fbm_open(tu * 8.5f + 2.1f, tv * 3.0f, 4, 401u) - 0.5f) * 0.22f;
                float gate_drop = 1.0f - smoothstepf(0.91f, 0.99f, s);
                ridge_h = (0.03f + 1.18f * sweep + crags * (0.25f + 0.75f * sweep)) * gate_drop;
            } else {
                float gate_drop = 1.0f - smoothstepf(0.90f, 0.99f, s);
                float outer_taper = smoothstepf(0.0f, 0.14f, s);
                float tiers = 0.78f + 0.20f * sinf(s * 7.8f + 0.4f) + 0.16f * cosf(s * 15.0f);
                float crags = (fbm_open(tu * 11.0f + 11.3f, tv * 3.5f, 4, 419u) - 0.5f) * 0.34f;
                ridge_h = gate_drop * (0.28f + 0.72f * outer_taper) * clampf(tiers + crags, 0.35f, 1.24f);
            }

            float front_profile = smoothstepf(0.04f, 0.32f, tv);
            float back_drop = 1.0f - smoothstepf(0.84f, 1.0f, tv) * 0.65f;
            float col_flute = (fbm_open(tu * 30.0f, tv * 3.2f, 3, is_left ? 433u : 449u) - 0.5f) * 0.28f;
            float ly = lerpf(-1.45f, -1.45f + ridge_h * 2.02f, front_profile * back_drop)
                     + col_flute * smoothstepf(0.14f, 0.78f, tv) * 0.16f;
            float gate_depth = smoothstepf(0.84f, 0.99f, s) * 0.85f;
            float lz = lerpf(-1.30f, 0.48f, tv) + col_flute * 0.36f + gate_depth;

            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = lx;
            pos[idx * 3u + 1u] = clampf(ly, -1.48f, 1.48f);
            pos[idx * 3u + 2u] = clampf(lz, -1.48f, 1.48f);
            uv[idx * 2u + 0u] = tu;
            uv[idx * 2u + 1u] = tv;
        }
    }
    compute_grid_normals(nu, nv, pos, scale, nrm);
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    BloomMeshBuilder mb;
    bloom_mb_init(&mb);
    add_grid_to_builder(&mb, nu, nv, pos, nrm, uv, scale, false, 0u);
    uint16_t tid = bloom_mb_commit_template_bounds(&mb, sc, name, zero, scale);
    bloom_mb_free(&mb);
    return tid;
}

static void add_transformed_box(BloomMeshBuilder *mb, float sx, float sy, float sz,
                                const float offset[3], float yaw, uint8_t mat_id) {
    uint32_t v0 = mb->vtx_cnt;
    bloom_mb_add_box(mb, sx, sy, sz, mat_id);
    float cy = cosf(yaw), sy_a = sinf(yaw);
    for (uint32_t i = v0; i < mb->vtx_cnt; ++i) {
        float px = mb->verts[i].pos[0];
        float py = mb->verts[i].pos[1];
        float pz = mb->verts[i].pos[2];
        mb->verts[i].pos[0] = px * cy + pz * sy_a + offset[0];
        mb->verts[i].pos[1] = py + offset[1];
        mb->verts[i].pos[2] = -px * sy_a + pz * cy + offset[2];
        float nx = mb->verts[i].norm[0];
        float nz = mb->verts[i].norm[2];
        mb->verts[i].norm[0] = nx * cy + nz * sy_a;
        mb->verts[i].norm[2] = -nx * sy_a + nz * cy;
    }
}

static uint16_t build_unified_boat_template(BloomScene *sc, uint8_t mat_hull,
                                            uint8_t mat_trim, uint8_t mat_lantern) {
    const uint32_t nu = 29u, nv = 13u;
    const float one[3] = {1.0f, 1.0f, 1.0f};
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm;
    std::vector<float> uv((size_t)nu * nv * 2u);

    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        float lz = (tv - 0.5f) * 2.90f;
        float beam = sinf(powf(tv, 0.72f) * kPi * 0.93f + 0.18f);
        if (tv > 0.90f) beam *= (1.0f - smoothstepf(0.90f, 1.0f, tv) * 0.92f);
        float sheer = 0.12f * powf(tv - 0.44f, 2.0f) + 0.24f * smoothstepf(0.66f, 1.0f, tv);
        float keel_y = -0.34f + 0.16f * powf(tv - 0.45f, 2.0f) + 0.25f * smoothstepf(0.75f, 1.0f, tv);
        float gunwale_y = 0.13f + sheer;

        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float lx = 0.0f, ly = 0.0f;
            if (tu <= 0.5f) {
                float s = (tu * 2.0f - 0.5f) * 2.0f;
                lx = s * (0.64f * beam);
                ly = lerpf(keel_y, gunwale_y, powf(fabsf(s), 1.55f));
            } else {
                float s = (1.5f - tu * 2.0f) * 2.0f;
                lx = s * (0.56f * beam);
                ly = lerpf(keel_y + 0.05f, gunwale_y - 0.015f, powf(fabsf(s), 1.55f));
            }
            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = clampf(lx, -1.48f, 1.48f);
            pos[idx * 3u + 1u] = clampf(ly, -1.48f, 1.48f);
            pos[idx * 3u + 2u] = clampf(lz, -1.48f, 1.48f);
            uv[idx * 2u + 0u] = tv;
            uv[idx * 2u + 1u] = (tu <= 0.5f) ? (tu * 2.0f) : ((1.0f - tu) * 2.0f);
        }
    }
    compute_grid_normals(nu, nv, pos, one, nrm);

    BloomMeshBuilder mb;
    bloom_mb_init(&mb);
    /* Single unified multi-material boat: hull + 3 thwarts + oar + bracket + glowing lantern */
    add_grid_to_builder(&mb, nu, nv, pos, nrm, uv, one, true, mat_hull);

    const float thw_z[3] = {-0.75f, 0.05f, 0.72f};
    const float thw_w[3] = {0.62f, 0.78f, 0.52f};
    for (int i = 0; i < 3; ++i) {
        float tp[3] = {0.0f, 0.03f, thw_z[i]};
        add_transformed_box(&mb, thw_w[i], 0.045f, 0.17f, tp, 0.0f, mat_trim);
    }
    float oar_p[3] = {0.18f, 0.14f, -0.08f};
    add_transformed_box(&mb, 0.05f, 0.04f, 1.95f, oar_p, 0.28f, mat_trim);
    float post_p[3] = {0.22f, 0.20f, 0.58f};
    add_transformed_box(&mb, 0.035f, 0.20f, 0.035f, post_p, 0.0f, mat_trim);

    uint32_t lv0 = mb.vtx_cnt;
    bloom_mb_add_sphere(&mb, 0.042f, 10u, 6u, false, mat_lantern);
    for (uint32_t i = lv0; i < mb.vtx_cnt; ++i) {
        mb.verts[i].pos[0] += 0.22f;
        mb.verts[i].pos[1] += 0.33f;
        mb.verts[i].pos[2] += 0.58f;
    }

    const float zero[3] = {0.0f, 0.0f, 0.0f};
    uint16_t tid = bloom_mb_commit_template_bounds(&mb, sc, "boat_unified", zero, one);
    bloom_mb_free(&mb);
    return tid;
}

/* ============================================================================
 * Demo State & Setup
 * ============================================================================ */

struct DeepSeaApp {
    BloomScene *scene = nullptr;
    BloomGpu *gpu = nullptr;

    std::vector<BloomHandle> ocean_tiles;
    BloomHandle boat_root = BLOOM_HANDLE_NULL;
    uint32_t lantern_light_idx = UINT32_MAX;

    BloomHandle hud_panel = BLOOM_HANDLE_NULL;
    BloomHandle hud_stats = BLOOM_HANDLE_NULL;

    bool show_hud = true;
    bool paused = false;
    bool dragging = false;
    float last_mx = 0.0f;
    float last_my = 0.0f;
    bool keys[256]{};

    double elapsed = 0.0;
    uint32_t frames = 0u;

    float cam_pos[3] = {0.0f, 1.48f, 0.0f};
    float cam_yaw = 0.028f;
    float cam_pitch = -0.052f;
    float cam_focal = 1.65f;
};

static void atlas_measure_cb(void *userdata, const char *utf8, float font_px,
                             float max_width, float *out_w, float *out_h) {
    BloomAtlas *atlas = static_cast<BloomAtlas *>(userdata);
    bloom_atlas_measure_text(atlas, utf8, font_px, max_width, out_w, out_h);
}

static void reset_camera(DeepSeaApp *app) {
    app->cam_pos[0] = 0.0f;
    app->cam_pos[1] = 1.48f;
    app->cam_pos[2] = 0.0f;
    app->cam_yaw = 0.028f;
    app->cam_pitch = -0.052f;
    app->cam_focal = 1.65f;
}

static void apply_camera(DeepSeaApp *app, double t) {
    float sway_x = sinf((float)t * 0.42f) * 0.045f;
    float sway_y = cosf((float)t * 0.63f) * 0.025f;
    BloomCamera cam{};
    cam.pos[0] = app->cam_pos[0] + sway_x;
    cam.pos[1] = app->cam_pos[1] + sway_y;
    cam.pos[2] = app->cam_pos[2];
    cam.yaw = app->cam_yaw;
    cam.pitch = app->cam_pitch;
    cam.focal = app->cam_focal;
    cam.near_z = 0.5f;
    cam.far_z = 320.0f;
    bloom_scene_set_camera(app->scene, &cam);
}

static void build_hud(DeepSeaApp *app) {
    bloom_scene_clear_ui(app->scene);
    if (!app->show_hud) {
        app->hud_panel = BLOOM_HANDLE_NULL;
        app->hud_stats = BLOOM_HANDLE_NULL;
        return;
    }

    BloomUiNodeDesc panel{};
    panel.id = "deep_sea_hud";
    panel.kind = BLOOM_UI_PANEL;
    panel.flex_dir = BLOOM_FLEX_COL;
    panel.x = 24.0f;
    panel.y = 24.0f;
    panel.w = 530.0f;
    panel.h = 104.0f;
    panel.pad = 12.0f;
    panel.gap = 6.0f;
    panel.fill_rgba8 = BLOOM_RGBA(0x0B, 0x0C, 0x10, 0xCC);
    panel.border_rgba8 = BLOOM_RGBA(0x78, 0x6A, 0x52, 0xAA);
    panel.radius_px = 10.0f;
    panel.border_px = 1.0f;
    panel.shadow_blur_px = 14.0f;
    panel.shadow_rgba8 = BLOOM_RGBA(0x00, 0x00, 0x00, 0xA0);
    panel.label = "DEEP-SEA CROSSING  //  BLOOM vNext + HDR PostFX";
    app->hud_panel = bloom_scene_add_ui(app->scene, &panel);

    BloomUiNodeDesc stats{};
    stats.id = "hud_telemetry";
    stats.parent = app->hud_panel;
    stats.kind = BLOOM_UI_TEXT;
    stats.h = 22.0f;
    stats.fill_rgba8 = 0u;
    stats.font_px = 13.0f;
    stats.text_rgba8 = BLOOM_RGBA(0xEA, 0xDF, 0xC8, 0xFF);
    stats.label = "GPU -- ms | CPU -- us | Mesh --/-- | WC -- KB";
    app->hud_stats = bloom_scene_add_ui(app->scene, &stats);

    BloomUiNodeDesc hint{};
    hint.id = "hud_hint";
    hint.parent = app->hud_panel;
    hint.kind = BLOOM_UI_TEXT;
    hint.h = 18.0f;
    hint.fill_rgba8 = 0u;
    hint.font_px = 11.5f;
    hint.text_rgba8 = BLOOM_RGBA(0x98, 0x92, 0x84, 0xFF);
    hint.label = "[Drag] Look  [WASD] Drift  [H] HUD  [Space] Pause  [R] Reset";
    bloom_scene_add_ui(app->scene, &hint);
}

static BloomLight32 make_lantern_light(float lx, float ly, float lz) {
    BloomLight32 lantern{};
    lantern.pos_or_dir[0] = lx;
    lantern.pos_or_dir[1] = ly;
    lantern.pos_or_dir[2] = lz;
    lantern.range = 5.5f;
    lantern.rgba8_color = BLOOM_RGBA(0xFF, 0x96, 0x3C, 0xFF);
    lantern.intensity = 2.2f;
    lantern.kind = BLOOM_LIGHT_POINT;
    return lantern;
}

static void setup_lights(DeepSeaApp *app, float lx, float ly, float lz) {
    bloom_scene_clear_lights(app->scene);

    BloomLight32 sun{};
    sun.pos_or_dir[0] = -0.105f;
    sun.pos_or_dir[1] = -0.145f;
    sun.pos_or_dir[2] = -0.984f;
    sun.rgba8_color = BLOOM_RGBA(0xFF, 0xF1, 0xD6, 0xFF);
    sun.intensity = 12.5f;
    sun.kind = BLOOM_LIGHT_DIR;
    bloom_scene_add_light(app->scene, &sun);

    BloomLight32 sky_fill{};
    sky_fill.pos_or_dir[0] = -0.16f;
    sky_fill.pos_or_dir[1] = -0.52f;
    sky_fill.pos_or_dir[2] = -0.84f;
    sky_fill.rgba8_color = BLOOM_RGBA(0xC8, 0xB8, 0x9C, 0xFF);
    sky_fill.intensity = 1.65f;
    sky_fill.kind = BLOOM_LIGHT_DIR;
    bloom_scene_add_light(app->scene, &sky_fill);

    BloomLight32 front_bounce{};
    front_bounce.pos_or_dir[0] = 0.25f;
    front_bounce.pos_or_dir[1] = -0.65f;
    front_bounce.pos_or_dir[2] = 0.72f;
    front_bounce.rgba8_color = BLOOM_RGBA(0x64, 0x62, 0x5A, 0xFF);
    front_bounce.intensity = 0.28f;
    front_bounce.kind = BLOOM_LIGHT_DIR;
    bloom_scene_add_light(app->scene, &front_bounce);

    BloomLight32 gate{};
    gate.pos_or_dir[0] = 10.5f;
    gate.pos_or_dir[1] = 8.0f;
    gate.pos_or_dir[2] = 95.0f;
    gate.range = 54.0f;
    gate.rgba8_color = BLOOM_RGBA(0xFF, 0xE6, 0xBA, 0xFF);
    gate.intensity = 34.0f;
    gate.kind = BLOOM_LIGHT_POINT;
    bloom_scene_add_light(app->scene, &gate);

    BloomLight32 lnt = make_lantern_light(lx, ly, lz);
    app->lantern_light_idx = bloom_scene_add_light(app->scene, &lnt);
}

static void populate_scene(DeepSeaApp *app) {
    BloomScene *sc = app->scene;
    BloomGpu *gpu = app->gpu;

    bloom_scene_set_text_measurer(sc, atlas_measure_cb, bloom_gpu_get_atlas(gpu));

    /* Native BloomEnvironment: pitch-black clearColor, dark storm IBL, subtle sea-gate FogExp2 */
    BloomEnvironment env = bloom_environment_default();
    env.clear_rgba[0] = 0.008f; env.clear_rgba[1] = 0.009f; env.clear_rgba[2] = 0.011f;
    env.sky_zenith[0] = 0.055f; env.sky_zenith[1] = 0.056f; env.sky_zenith[2] = 0.062f;
    env.sky_ground[0] = 0.006f; env.sky_ground[1] = 0.006f; env.sky_ground[2] = 0.008f;
    env.fog_color[0]  = 0.032f; env.fog_color[1]  = 0.031f; env.fog_color[2]  = 0.030f;
    env.fog_density   = 0.0038f;
    env.env_intensity = 0.25f;
    env.exposure      = 1.05f;
    bloom_scene_set_environment(sc, &env);

    /* Opt-in RGBA16Float HDR Bloom + Vignette Post-Processing */
    BloomPostFxConfig pf = bloom_postfx_default_config();
    pf.enabled         = true;
    pf.bloom_threshold = 0.72f;
    pf.bloom_intensity = 0.42f;
    pf.vignette        = 0.28f;
    bloom_gpu_set_postfx(gpu, &pf);

    std::vector<uint8_t> sky_px = gen_sky_emissive_tex();
    uint16_t s_sky = bloom_gpu_upload_texture_rgba8(gpu, sky_px.data(), kTexDim, kTexDim, true);

    std::vector<uint8_t> bas_alb, bas_nrm, bas_mr;
    gen_basalt_textures(bas_alb, bas_nrm, bas_mr);
    uint16_t s_bas_alb = bloom_gpu_upload_texture_rgba8(gpu, bas_alb.data(), kTexDim, kTexDim, true);
    uint16_t s_bas_nrm = bloom_gpu_upload_texture_rgba8(gpu, bas_nrm.data(), kTexDim, kTexDim, true);
    uint16_t s_bas_mr  = bloom_gpu_upload_texture_rgba8(gpu, bas_mr.data(), kTexDim, kTexDim, true);

    std::vector<uint8_t> ocn_nrm, ocn_mr;
    gen_ocean_textures(ocn_nrm, ocn_mr);
    uint16_t s_ocn_nrm = bloom_gpu_upload_texture_rgba8(gpu, ocn_nrm.data(), kTexDim, kTexDim, true);
    uint16_t s_ocn_mr  = bloom_gpu_upload_texture_rgba8(gpu, ocn_mr.data(), kTexDim, kTexDim, true);

    std::vector<uint8_t> wd_alb, wd_nrm;
    gen_wood_textures(wd_alb, wd_nrm);
    uint16_t s_wd_alb = bloom_gpu_upload_texture_rgba8(gpu, wd_alb.data(), kTexDim, kTexDim, true);
    uint16_t s_wd_nrm = bloom_gpu_upload_texture_rgba8(gpu, wd_nrm.data(), kTexDim, kTexDim, true);

    BloomMaterial32 m_sky{};
    m_sky.base_rgba8 = BLOOM_RGBA(0, 0, 0, 255);
    m_sky.emissive_rgba8 = BLOOM_RGBA(255, 255, 255, 255);
    m_sky.ao_f16 = bloom_f32_to_f16(0.0f);
    m_sky.emissive_tex = s_sky;
    m_sky.flags = BLOOM_MAT_FLAG_PBR | BLOOM_MAT_FLAG_DOUBLE_SIDED |
                  BLOOM_MAT_FLAG_UNLIT | BLOOM_MAT_FLAG_NO_FOG;
    uint16_t mat_sky = bloom_scene_add_material(sc, &m_sky);

    BloomMaterial32 m_cliff{};
    m_cliff.base_rgba8 = BLOOM_RGBA(210, 200, 185, 255);
    m_cliff.metallic_f16 = bloom_f32_to_f16(0.05f);
    m_cliff.roughness_f16 = bloom_f32_to_f16(0.68f);
    m_cliff.ao_f16 = bloom_f32_to_f16(0.025f);
    m_cliff.normal_scale_f16 = bloom_f32_to_f16(1.65f);
    m_cliff.albedo_tex = s_bas_alb;
    m_cliff.normal_tex = s_bas_nrm;
    m_cliff.mr_tex = s_bas_mr;
    m_cliff.uv_tile_q8[0] = bloom_uv_tile_q8(4.0f);
    m_cliff.uv_tile_q8[1] = bloom_uv_tile_q8(3.0f);
    m_cliff.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_cliff = bloom_scene_add_material(sc, &m_cliff);

    BloomMaterial32 m_ocean{};
    m_ocean.base_rgba8 = BLOOM_RGBA(4, 5, 7, 255);
    m_ocean.metallic_f16 = bloom_f32_to_f16(0.04f);
    m_ocean.roughness_f16 = bloom_f32_to_f16(0.18f);
    m_ocean.ao_f16 = bloom_f32_to_f16(0.012f);
    m_ocean.normal_scale_f16 = bloom_f32_to_f16(1.90f);
    m_ocean.normal_tex = s_ocn_nrm;
    m_ocean.mr_tex = s_ocn_mr;
    m_ocean.uv_tile_q8[0] = bloom_uv_tile_q8(2.0f);
    m_ocean.uv_tile_q8[1] = bloom_uv_tile_q8(2.0f);
    m_ocean.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_ocean = bloom_scene_add_material(sc, &m_ocean);

    BloomMaterial32 m_hull{};
    m_hull.base_rgba8 = BLOOM_RGBA(80, 70, 60, 255);
    m_hull.metallic_f16 = bloom_f32_to_f16(0.03f);
    m_hull.roughness_f16 = bloom_f32_to_f16(0.46f);
    m_hull.ao_f16 = bloom_f32_to_f16(0.03f);
    m_hull.normal_scale_f16 = bloom_f32_to_f16(1.3f);
    m_hull.albedo_tex = s_wd_alb;
    m_hull.normal_tex = s_wd_nrm;
    m_hull.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_hull = bloom_scene_add_material(sc, &m_hull);

    BloomMaterial32 m_trim{};
    m_trim.base_rgba8 = BLOOM_RGBA(105, 90, 76, 255);
    m_trim.metallic_f16 = bloom_f32_to_f16(0.03f);
    m_trim.roughness_f16 = bloom_f32_to_f16(0.52f);
    m_trim.ao_f16 = bloom_f32_to_f16(0.04f);
    m_trim.normal_scale_f16 = bloom_f32_to_f16(1.1f);
    m_trim.albedo_tex = s_wd_alb;
    m_trim.normal_tex = s_wd_nrm;
    m_trim.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_trim = bloom_scene_add_material(sc, &m_trim);

    BloomMaterial32 m_lantern{};
    m_lantern.base_rgba8 = BLOOM_RGBA(255, 200, 120, 255);
    m_lantern.emissive_rgba8 = BLOOM_RGBA(255, 168, 72, 255);
    m_lantern.ao_f16 = bloom_f32_to_f16(1.0f);
    m_lantern.flags = BLOOM_MAT_FLAG_PBR | BLOOM_MAT_FLAG_UNLIT;
    uint16_t mat_lantern = bloom_scene_add_material(sc, &m_lantern);

    /* 1. Oversized Sky Cyclorama */
    uint16_t tpl_sky = build_sky_template(sc);
    float sky_pos[3] = {4.0f, 36.0f, 118.0f};
    float sky_sc[3] = {155.0f, 82.0f, 46.0f};
    BloomHandle h_sky = bloom_scene_spawn_object(sc, "sky_backdrop", tpl_sky, sky_pos, nullptr, sky_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, h_sky, mat_sky);

    /* 2. Basalt Cliffs flanking the Sea Gate */
    float lc_sc[3] = {44.0f, 11.5f, 14.0f};
    uint16_t tpl_lc = build_cliff_template(sc, "cliff_left_tpl", true, lc_sc);
    float lc_pos[3] = {-58.0f, 12.0f, 102.0f};
    BloomHandle h_lc = bloom_scene_spawn_object(sc, "cliff_left", tpl_lc, lc_pos, nullptr, lc_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, h_lc, mat_cliff);

    float rc_sc[3] = {44.0f, 10.6f, 14.0f};
    uint16_t tpl_rc = build_cliff_template(sc, "cliff_right_tpl", false, rc_sc);
    float rc_pos[3] = {80.0f, 10.8f, 104.0f};
    BloomHandle h_rc = bloom_scene_spawn_object(sc, "cliff_right", tpl_rc, rc_pos, nullptr, rc_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, h_rc, mat_cliff);

    /* 3. Continuous Gerstner Wave Ocean Grid (seamless across tiles in world space) */
    float ocn_sc[3] = {4.1875f, 1.0f, 4.1875f};
    float true_sx = bloom_quantize_scale_f16(ocn_sc[0]);
    const float tile_span = 3.0f * true_sx;
    uint16_t tpl_ocn_near = build_ocean_template(sc, "ocean_near_tpl", 26u, ocn_sc);
    uint16_t tpl_ocn_far  = build_ocean_template(sc, "ocean_far_tpl", 14u, ocn_sc);
    app->ocean_tiles.clear();
    for (int rz = 0; rz < 11; ++rz) {
        float tz = 1.0f + ((float)rz + 0.5f) * tile_span;
        uint16_t tpl = (rz < 3) ? tpl_ocn_near : tpl_ocn_far;
        for (int cx = -6; cx <= 5; ++cx) {
            float tx = ((float)cx + 0.5f) * tile_span;
            char oid[32];
            snprintf(oid, sizeof(oid), "ocean_%d_%d", rz, cx + 6);
            float p[3] = {tx, 0.0f, tz};
            BloomHandle ho = bloom_scene_spawn_object(sc, oid, tpl, p, nullptr, ocn_sc, 0xFFFFFFFFu, nullptr);
            bloom_scene_set_object_material(sc, ho, mat_ocean);
            bloom_scene_set_object_wave(sc, ho, true, 0.24f, 0.52f);
            app->ocean_tiles.push_back(ho);
        }
    }

    /* 4. Single Unified Multi-Material Boat via BLOOM_OBJ_FLAG_VTX_MAT */
    float one_sc[3] = {1.0f, 1.0f, 1.0f};
    uint16_t tpl_boat = build_unified_boat_template(sc, (uint8_t)mat_hull, (uint8_t)mat_trim, (uint8_t)mat_lantern);
    float boat_pos[3] = {-0.95f, 0.14f, 7.6f};
    float boat_q[4];
    euler_yxz_to_quat(0.45f, 0.0f, 0.0f, boat_q);
    app->boat_root = bloom_scene_spawn_object(sc, "boat_root", tpl_boat, boat_pos, boat_q, one_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, app->boat_root, mat_hull);
    bloom_scene_set_object_vtx_mat(sc, app->boat_root, true);

    setup_lights(app, -0.95f + 0.22f, 0.46f, 7.6f + 0.58f);
    apply_camera(app, 0.0);
    build_hud(app);
}

static void step_scene(DeepSeaApp *app, double dt) {
    if (!app->paused) {
        app->elapsed += dt;
    }

    float move_f = (app->keys[13] || app->keys[126] ? 1.0f : 0.0f) - (app->keys[1] || app->keys[125] ? 1.0f : 0.0f);
    float move_r = (app->keys[2] || app->keys[124] ? 1.0f : 0.0f) - (app->keys[0] || app->keys[123] ? 1.0f : 0.0f);
    if (move_f != 0.0f || move_r != 0.0f) {
        float spd = 8.0f * (float)dt;
        float sy = sinf(app->cam_yaw), cy = cosf(app->cam_yaw);
        app->cam_pos[0] += (sy * move_f + cy * move_r) * spd;
        app->cam_pos[2] += (cy * move_f - sy * move_r) * spd;
    }

    float t = (float)app->elapsed;
    for (BloomHandle h : app->ocean_tiles) {
        bloom_scene_set_object_dof(app->scene, h, 0u, t);
    }

    float drift_x = -0.95f + sinf(t * 0.35f) * 0.12f;
    float drift_z = 7.6f + cosf(t * 0.28f) * 0.10f;
    float wnx = 0.0f, wny = 1.0f, wnz = 0.0f;
    float wy = bloom_eval_gerstner_wave(drift_x, drift_z, t, 0.24f, 0.52f, &wnx, &wny, &wnz);
    float heave = 0.06f + wy * 0.85f;
    float b_pitch = -wnz * 0.65f + sinf(t * 1.1f) * 0.02f;
    float b_roll = wnx * 0.72f + cosf(t * 1.4f) * 0.02f;
    float b_yaw = 0.45f + sinf(t * 0.45f) * 0.03f;

    float bpos[3] = {drift_x, heave, drift_z};
    float bquat[4];
    euler_yxz_to_quat(b_yaw, b_pitch, b_roll, bquat);
    bloom_scene_set_object_trs(app->scene, app->boat_root, bpos, bquat, nullptr);

    float cy = cosf(b_yaw), sy = sinf(b_yaw);
    float lx = drift_x + 0.22f * cy + 0.58f * sy;
    float lz = drift_z - 0.22f * sy + 0.58f * cy;
    BloomLight32 lnt = make_lantern_light(lx, heave + 0.34f, lz);
    bloom_scene_update_light(app->scene, app->lantern_light_idx, &lnt);

    apply_camera(app, app->elapsed);
}

static void update_hud_text(DeepSeaApp *app) {
    if (!app->show_hud || app->hud_stats == BLOOM_HANDLE_NULL) return;
    BloomGpuStats st = bloom_gpu_get_stats(app->gpu);
    char msg[128];
    snprintf(msg, sizeof(msg), "GPU %.3f ms | CPU %.1f us | Mesh %u/%u | WC %.1f KB",
             st.last_gpu_ms, st.last_cpu_pack_us,
             st.surviving_meshlets, st.total_meshlets,
             (double)st.last_wc_bytes / 1024.0);
    bloom_scene_set_ui_label(app->scene, app->hud_stats, msg);
}

static void cb_init(void *ud, void *layer, uint32_t vp_w, uint32_t vp_h) {
    (void)vp_w; (void)vp_h;
    DeepSeaApp *app = static_cast<DeepSeaApp *>(ud);
    app->gpu = bloom_gpu_create(layer, "shaders/bloom_core.metal");
    app->scene = bloom_scene_create();
    populate_scene(app);
}

static void cb_frame(void *ud, double dt, uint32_t vp_w, uint32_t vp_h) {
    DeepSeaApp *app = static_cast<DeepSeaApp *>(ud);
    step_scene(app, dt);
    if ((app->frames % 10u) == 0u) {
        update_hud_text(app);
    }
    bloom_gpu_render_drawable(app->gpu, app->scene, vp_w, vp_h, false);
    app->frames++;
}

static void cb_input(void *ud, const BloomInputEvent *ev) {
    DeepSeaApp *app = static_cast<DeepSeaApp *>(ud);
    if (!app || !app->scene || !ev) return;

    if (bloom_scene_handle_input(app->scene, ev)) return;

    if (ev->type == BLOOM_EVENT_POINTER_DOWN) {
        app->dragging = true;
        app->last_mx = ev->x;
        app->last_my = ev->y;
    } else if (ev->type == BLOOM_EVENT_POINTER_UP) {
        app->dragging = false;
    } else if (ev->type == BLOOM_EVENT_POINTER_MOVE && app->dragging) {
        float dx = ev->x - app->last_mx;
        float dy = ev->y - app->last_my;
        app->last_mx = ev->x;
        app->last_my = ev->y;
        app->cam_yaw = clampf(app->cam_yaw + dx * 0.0025f, -0.95f, 0.95f);
        app->cam_pitch = clampf(app->cam_pitch + dy * 0.0020f, -0.55f, 0.35f);
        bloom_scene_mark_dirty(app->scene);
    } else if (ev->type == BLOOM_EVENT_SCROLL) {
        app->cam_focal = clampf(app->cam_focal + ev->dy * 0.015f, 1.05f, 3.00f);
        bloom_scene_mark_dirty(app->scene);
    } else if (ev->type == BLOOM_EVENT_KEY_DOWN) {
        if (ev->key_code < 256u) app->keys[ev->key_code] = true;
        if (ev->key_code == 4u) {
            app->show_hud = !app->show_hud;
            build_hud(app);
            update_hud_text(app);
        } else if (ev->key_code == 49u) {
            app->paused = !app->paused;
        } else if (ev->key_code == 15u) {
            reset_camera(app);
            bloom_scene_mark_dirty(app->scene);
        }
    } else if (ev->type == BLOOM_EVENT_KEY_UP) {
        if (ev->key_code < 256u) app->keys[ev->key_code] = false;
    }
}

static void cb_shutdown(void *ud) {
    DeepSeaApp *app = static_cast<DeepSeaApp *>(ud);
    bloom_scene_destroy(app->scene);
    bloom_gpu_destroy(app->gpu);
}

} /* namespace */

int main(int argc, char **argv) {
    uint32_t hl_frames = 0u;
    uint32_t w = 1920u, h = 1080u;
    double dt = 0.016;
    const char *ppm = nullptr;
    bool clean_hud = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--headless-frames") == 0 && i + 1 < argc) hl_frames = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--w") == 0 && i + 1 < argc) w = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--h") == 0 && i + 1 < argc) h = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--dt") == 0 && i + 1 < argc) dt = atof(argv[++i]);
        else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) ppm = argv[++i];
        else if (strcmp(argv[i], "--clean") == 0) clean_hud = true;
    }

    DeepSeaApp app{};
    app.show_hud = !clean_hud;

    if (hl_frames > 0u) {
        app.gpu = bloom_gpu_create(nullptr, "shaders/bloom_core.metal");
        app.scene = bloom_scene_create();
        populate_scene(&app);

        for (uint32_t f = 0u; f < hl_frames; ++f) {
            if (f > 0u) step_scene(&app, dt);
            update_hud_text(&app);
            bloom_gpu_render_headless(app.gpu, app.scene, w, h, true);
        }

        BloomGpuStats st = bloom_gpu_get_stats(app.gpu);
        uint32_t chk = bloom_gpu_headless_checksum(app.gpu);
        printf("[bloom_deep_sea_demo] Headless %ux%u x%u frames (clean=%d): "
               "GPU=%.3f ms | CPU pack=%.1f us | Mesh=%u/%u | WC=%.1f KB | chk=0x%08X\n",
               w, h, hl_frames, clean_hud ? 1 : 0,
               st.last_gpu_ms, st.last_cpu_pack_us,
               st.surviving_meshlets, st.total_meshlets,
               (double)st.last_wc_bytes / 1024.0, chk);

        if (ppm && bloom_gpu_save_headless_ppm(app.gpu, ppm)) {
            printf("[bloom_deep_sea_demo] Saved PPM snapshot -> %s\n", ppm);
        }
        bloom_scene_destroy(app.scene);
        bloom_gpu_destroy(app.gpu);
        return (chk != 0u) ? 0 : 1;
    }

    BloomHostCallbacks cbs{cb_init, cb_frame, cb_input, cb_shutdown, &app};
    return bloom_host_run_cocoa("Deep-Sea Crossing — BLOOM Metal 3", 1280u, 720u, &cbs);
}
