#include "bloom_gpu.h"
#include "bloom_host.h"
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
 * Meshlet Grid Builder (8x7 vertices = 56 vtx, 84 tri per meshlet)
 * ============================================================================ */

struct MeshData {
    std::vector<BloomMeshletHeader32> hdrs;
    std::vector<BloomVtx12> verts;
    std::vector<uint8_t> lidx;
};

static uint16_t register_grid_template(BloomScene *sc, const char *name,
                                       uint32_t patches_u, uint32_t patches_v,
                                       const std::vector<float> &pos_xyz,
                                       const std::vector<float> &nrm_xyz,
                                       const std::vector<float> &uv_st,
                                       const std::vector<uint8_t> &joint_ids,
                                       bool per_patch_uv) {
    uint32_t nu = patches_u * 7u + 1u;
    MeshData md;
    md.hdrs.resize((size_t)patches_u * patches_v);
    md.verts.resize((size_t)patches_u * patches_v * BLOOM_CLUSTER_VTX);
    md.lidx.resize(84u * 3u);

    uint32_t it = 0u;
    for (uint32_t iy = 0u; iy < 6u; ++iy) {
        for (uint32_t ix = 0u; ix < 7u; ++ix) {
            uint8_t i0 = (uint8_t)(iy * 8u + ix);
            uint8_t i1 = (uint8_t)(i0 + 1u);
            uint8_t i2 = (uint8_t)(i0 + 8u);
            uint8_t i3 = (uint8_t)(i2 + 1u);
            md.lidx[it * 3u + 0u] = i0; md.lidx[it * 3u + 1u] = i2; md.lidx[it * 3u + 2u] = i1;
            ++it;
            md.lidx[it * 3u + 0u] = i1; md.lidx[it * 3u + 1u] = i2; md.lidx[it * 3u + 2u] = i3;
            ++it;
        }
    }

    uint32_t m = 0u;
    for (uint32_t qm = 0u; qm < patches_v; ++qm) {
        for (uint32_t pm = 0u; pm < patches_u; ++pm) {
            float cx = 0.0f, cy = 0.0f, cz = 0.0f;
            float px_arr[56], py_arr[56], pz_arr[56];
            for (uint32_t iy = 0u; iy < 7u; ++iy) {
                uint32_t gv = qm * 6u + iy;
                for (uint32_t ix = 0u; ix < 8u; ++ix) {
                    uint32_t gu = pm * 7u + ix;
                    size_t gidx = (size_t)gv * nu + gu;
                    float x = clampf(pos_xyz[gidx * 3u + 0u], -1.5f, 1.5f);
                    float y = clampf(pos_xyz[gidx * 3u + 1u], -1.5f, 1.5f);
                    float z = clampf(pos_xyz[gidx * 3u + 2u], -1.5f, 1.5f);
                    float nx = nrm_xyz[gidx * 3u + 0u];
                    float ny = nrm_xyz[gidx * 3u + 1u];
                    float nz = nrm_xyz[gidx * 3u + 2u];
                    float nlen = sqrtf(nx * nx + ny * ny + nz * nz);
                    if (nlen < 1e-6f) { nx = 0.0f; ny = 1.0f; nz = 0.0f; nlen = 1.0f; }
                    nx /= nlen; ny /= nlen; nz /= nlen;

                    uint32_t lslot = iy * 8u + ix;
                    px_arr[lslot] = x; py_arr[lslot] = y; pz_arr[lslot] = z;
                    cx += x; cy += y; cz += z;

                    BloomVtx12 &v = md.verts[(size_t)m * BLOOM_CLUSTER_VTX + lslot];
                    v.pos_unorm16[0] = bloom_pack_pos_unorm16(x, BLOOM_LOCAL_BOX_LO, BLOOM_LOCAL_BOX_SPAN);
                    v.pos_unorm16[1] = bloom_pack_pos_unorm16(y, BLOOM_LOCAL_BOX_LO, BLOOM_LOCAL_BOX_SPAN);
                    v.pos_unorm16[2] = bloom_pack_pos_unorm16(z, BLOOM_LOCAL_BOX_LO, BLOOM_LOCAL_BOX_SPAN);
                    bloom_oct_encode(nx, ny, nz, v.oct_norm);
                    if (per_patch_uv) {
                        v.uv_u8[0] = to_u8((float)ix / 7.0f);
                        v.uv_u8[1] = to_u8((float)iy / 6.0f);
                    } else {
                        v.uv_u8[0] = to_u8(uv_st[gidx * 2u + 0u]);
                        v.uv_u8[1] = to_u8(uv_st[gidx * 2u + 1u]);
                    }
                    v.joint_id = joint_ids[gidx];
                    v.mat_id = 0u;
                }
            }
            cx /= 56.0f; cy /= 56.0f; cz /= 56.0f;
            float max_r2 = 0.01f;
            for (uint32_t k = 0u; k < 56u; ++k) {
                float dx = px_arr[k] - cx;
                float dy = py_arr[k] - cy;
                float dz = pz_arr[k] - cz;
                float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 > max_r2) max_r2 = d2;
            }
            BloomMeshletHeader32 h{};
            h.vtx_offset = m * BLOOM_CLUSTER_VTX;
            h.idx_offset = 0u;
            h.vtx_cnt = 56u;
            h.tri_cnt = 84u;
            h.bsphere_f16[0] = bloom_f32_to_f16(cx);
            h.bsphere_f16[1] = bloom_f32_to_f16(cy);
            h.bsphere_f16[2] = bloom_f32_to_f16(cz);
            h.bsphere_f16[3] = bloom_f32_to_f16(sqrtf(max_r2) + 0.08f);
            h.cone_axis[2] = 127;
            h.cone_cutoff = 127;
            md.hdrs[m++] = h;
        }
    }
    return bloom_scene_add_template(sc, name, (uint32_t)md.hdrs.size(), md.hdrs.data(),
                                    md.verts.data(), md.lidx.data(), (uint32_t)md.lidx.size());
}

static void compute_grid_normals(uint32_t nu, uint32_t nv,
                                 const std::vector<float> &pos,
                                 const float scale[3],
                                 bool closed_u, bool closed_v,
                                 std::vector<float> &out_nrm) {
    out_nrm.resize((size_t)nu * nv * 3u);
    for (uint32_t j = 0u; j < nv; ++j) {
        uint32_t jm = (j > 0u) ? (j - 1u) : (closed_v ? (nv - 2u) : 0u);
        uint32_t jp = (j + 1u < nv) ? (j + 1u) : (closed_v ? 1u : (nv - 1u));
        for (uint32_t i = 0u; i < nu; ++i) {
            uint32_t im = (i > 0u) ? (i - 1u) : (closed_u ? (nu - 2u) : 0u);
            uint32_t ip = (i + 1u < nu) ? (i + 1u) : (closed_u ? 1u : (nu - 1u));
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

            if (closed_u && (i == 0u || i == nu - 1u)) dux += 3.0f * scale[0];
            if (closed_v && (j == 0u || j == nv - 1u)) dvz += 3.0f * scale[2];

            float wx = dvy * duz - dvz * duy;
            float wy = dvz * dux - dvx * duz;
            float wz = dvx * duy - dvy * dux;
            float lx = wx * scale[0];
            float ly = wy * scale[1];
            float lz = wz * scale[2];
            float len = sqrtf(lx * lx + ly * ly + lz * lz);
            if (len < 1e-6f) { lx = 0.0f; ly = 1.0f; lz = 0.0f; len = 1.0f; }
            size_t idx = (size_t)j * nu + i;
            out_nrm[idx * 3u + 0u] = lx / len;
            out_nrm[idx * 3u + 1u] = ly / len;
            out_nrm[idx * 3u + 2u] = lz / len;
        }
    }
}

/* ============================================================================
 * Procedural Scene Geometry Templates
 * ============================================================================ */

static uint16_t build_sky_template(BloomScene *sc) {
    const uint32_t pu = 6u, pv = 4u;
    const uint32_t nu = pu * 7u + 1u, nv = pv * 6u + 1u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm((size_t)nu * nv * 3u);
    std::vector<float> uv((size_t)nu * nv * 2u);
    std::vector<uint8_t> jid((size_t)nu * nv, 0u);

    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float az = (tu - 0.5f) * 2.55f;
            float px = sinf(az) * 1.48f;
            float pz = (1.0f - cosf(az)) * -1.15f + 0.95f;
            float py = lerpf(-1.10f, 1.48f, tv);
            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = px;
            pos[idx * 3u + 1u] = py;
            pos[idx * 3u + 2u] = pz;
            nrm[idx * 3u + 0u] = -sinf(az);
            nrm[idx * 3u + 1u] = 0.0f;
            nrm[idx * 3u + 2u] = -cosf(az);
            uv[idx * 2u + 0u] = tu;
            uv[idx * 2u + 1u] = tv;
        }
    }
    return register_grid_template(sc, "sky_cyclorama", pu, pv, pos, nrm, uv, jid, false);
}

static uint16_t build_ocean_template(BloomScene *sc, const char *name, uint32_t pu, uint32_t pv,
                                     const float scale[3], bool per_patch_uv) {
    const uint32_t nu = pu * 7u + 1u, nv = pv * 6u + 1u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm;
    std::vector<float> uv((size_t)nu * nv * 2u);
    std::vector<uint8_t> jid((size_t)nu * nv, 0u);

    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float lx = (tu - 0.5f) * 3.0f;
            float lz = (tv - 0.5f) * 3.0f;
            /* Periodic swell across [-1.5, +1.5] tile edges (exactly periodic at sx=kTwoPi) */
            float wx = tu * kTwoPi * 3.0f;
            float wz = tv * kTwoPi * 3.0f;
            float h = 0.24f * sinf(wx * 1.0f + wz * 0.666667f)
                    + 0.16f * cosf(wx * 2.0f - wz * 1.333333f + 0.7f)
                    + 0.10f * sinf(wx * 3.0f + wz * 2.0f + 1.4f);
            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = lx;
            pos[idx * 3u + 1u] = h;
            pos[idx * 3u + 2u] = lz;
            uv[idx * 2u + 0u] = tu;
            uv[idx * 2u + 1u] = tv;

            bool is_edge = (i == 0u || i == nu - 1u || j == 0u || j == nv - 1u);
            jid[idx] = is_edge ? 0u : (uint8_t)((i + j * 2u) % 3u);
        }
    }
    compute_grid_normals(nu, nv, pos, scale, true, true, nrm);
    return register_grid_template(sc, name, pu, pv, pos, nrm, uv, jid, per_patch_uv);
}

static uint16_t build_cliff_template(BloomScene *sc, const char *name, bool is_left, const float scale[3]) {
    const uint32_t pu = 6u, pv = 4u;
    const uint32_t nu = pu * 7u + 1u, nv = pv * 6u + 1u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm;
    std::vector<float> uv((size_t)nu * nv * 2u);
    std::vector<uint8_t> jid((size_t)nu * nv, 0u);

    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float lx = (tu - 0.5f) * 3.0f;

            /* s=0 outer sea flank, s=1 sheer cleft gate edge */
            float s = is_left ? tu : (1.0f - tu);
            float ridge_h = 0.0f;
            if (is_left) {
                /* Sweeping dark headland rising smoothly toward tall peak near the cleft */
                float sweep = powf(smoothstepf(0.03f, 0.90f, s), 1.45f);
                float crags = (fbm_open(tu * 8.5f + 2.1f, tv * 3.0f, 4, 401u) - 0.5f) * 0.22f;
                float gate_drop = 1.0f - smoothstepf(0.91f, 0.99f, s);
                ridge_h = (0.03f + 1.18f * sweep + crags * (0.25f + 0.75f * sweep)) * gate_drop;
            } else {
                /* Craggy stepped basalt towers on right side of sea gate (s=1 at cleft, s=0 outer) */
                float gate_drop = 1.0f - smoothstepf(0.90f, 0.99f, s);
                float outer_taper = smoothstepf(0.0f, 0.14f, s);
                float tiers = 0.78f + 0.20f * sinf(s * 7.8f + 0.4f) + 0.16f * cosf(s * 15.0f);
                float crags = (fbm_open(tu * 11.0f + 11.3f, tv * 3.5f, 4, 419u) - 0.5f) * 0.34f;
                ridge_h = gate_drop * (0.28f + 0.72f * outer_taper) * clampf(tiers + crags, 0.35f, 1.24f);
            }

            /* Vertical profile: submerged toe (-1.45), steep face, craggy crest, tapering back */
            float front_profile = smoothstepf(0.04f, 0.32f, tv);
            float back_drop = 1.0f - smoothstepf(0.84f, 1.0f, tv) * 0.65f;
            float col_flute = (fbm_open(tu * 30.0f, tv * 3.2f, 3, is_left ? 433u : 449u) - 0.5f) * 0.28f;
            float ly = lerpf(-1.45f, -1.45f + ridge_h * 2.02f, front_profile * back_drop)
                     + col_flute * smoothstepf(0.14f, 0.78f, tv) * 0.16f;

            /* Smooth inner cleft wall depth recess applied uniformly across tv so waterline never notches */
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
    compute_grid_normals(nu, nv, pos, scale, false, false, nrm);
    return register_grid_template(sc, name, pu, pv, pos, nrm, uv, jid, true);
}

static uint16_t build_boat_hull_template(BloomScene *sc, const float scale[3]) {
    const uint32_t pu = 4u, pv = 2u;
    const uint32_t nu = pu * 7u + 1u, nv = pv * 6u + 1u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm;
    std::vector<float> uv((size_t)nu * nv * 2u);
    std::vector<uint8_t> jid((size_t)nu * nv, 0u);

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
                float u_abs = fabsf(s);
                lx = s * (0.64f * beam);
                ly = lerpf(keel_y, gunwale_y, powf(u_abs, 1.55f));
            } else {
                float s = (1.5f - tu * 2.0f) * 2.0f;
                float u_abs = fabsf(s);
                lx = s * (0.56f * beam);
                ly = lerpf(keel_y + 0.05f, gunwale_y - 0.015f, powf(u_abs, 1.55f));
            }
            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = clampf(lx, -1.48f, 1.48f);
            pos[idx * 3u + 1u] = clampf(ly, -1.48f, 1.48f);
            pos[idx * 3u + 2u] = clampf(lz, -1.48f, 1.48f);
            uv[idx * 2u + 0u] = tv;
            uv[idx * 2u + 1u] = (tu <= 0.5f) ? (tu * 2.0f) : ((1.0f - tu) * 2.0f);
        }
    }
    compute_grid_normals(nu, nv, pos, scale, true, false, nrm);
    for (float &v : nrm) v = -v;
    return register_grid_template(sc, "boat_hull", pu, pv, pos, nrm, uv, jid, true);
}

static uint16_t build_box_template(BloomScene *sc, const char *name, const float scale[3]) {
    const uint32_t pu = 1u, pv = 1u;
    const uint32_t nu = 8u, nv = 7u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm;
    std::vector<float> uv((size_t)nu * nv * 2u);
    std::vector<uint8_t> jid((size_t)nu * nv, 0u);

    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        float lz = (tv - 0.5f) * 2.4f;
        float cap = (j == 0u || j == nv - 1u) ? 0.15f : 1.0f;
        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float th = tu * kTwoPi;
            float cx = cosf(th), sy = sinf(th);
            float sx = (cx >= 0.0f ? 1.0f : -1.0f) * powf(fabsf(cx), 0.45f) * 1.15f * cap;
            float yy = (sy >= 0.0f ? 1.0f : -1.0f) * powf(fabsf(sy), 0.45f) * 1.15f * cap;
            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = sx;
            pos[idx * 3u + 1u] = yy;
            pos[idx * 3u + 2u] = lz;
            uv[idx * 2u + 0u] = tu;
            uv[idx * 2u + 1u] = tv;
        }
    }
    compute_grid_normals(nu, nv, pos, scale, true, false, nrm);
    for (float &v : nrm) v = -v;
    return register_grid_template(sc, name, pu, pv, pos, nrm, uv, jid, true);
}

static uint16_t build_sphere_template(BloomScene *sc, const char *name, const float scale[3]) {
    const uint32_t pu = 1u, pv = 1u;
    const uint32_t nu = 8u, nv = 7u;
    std::vector<float> pos((size_t)nu * nv * 3u);
    std::vector<float> nrm((size_t)nu * nv * 3u);
    std::vector<float> uv((size_t)nu * nv * 2u);
    std::vector<uint8_t> jid((size_t)nu * nv, 0u);

    for (uint32_t j = 0u; j < nv; ++j) {
        float tv = (float)j / (float)(nv - 1u);
        float phi = (tv - 0.5f) * kPi;
        for (uint32_t i = 0u; i < nu; ++i) {
            float tu = (float)i / (float)(nu - 1u);
            float th = tu * kTwoPi;
            float nx = cosf(phi) * cosf(th);
            float ny = sinf(phi);
            float nz = cosf(phi) * sinf(th);
            size_t idx = (size_t)j * nu + i;
            pos[idx * 3u + 0u] = nx * 1.25f;
            pos[idx * 3u + 1u] = ny * 1.25f;
            pos[idx * 3u + 2u] = nz * 1.25f;
            float lx = nx * scale[0], ly = ny * scale[1], lz = nz * scale[2];
            float l = sqrtf(lx * lx + ly * ly + lz * lz);
            if (l < 1e-6f) l = 1.0f;
            nrm[idx * 3u + 0u] = lx / l;
            nrm[idx * 3u + 1u] = ly / l;
            nrm[idx * 3u + 2u] = lz / l;
            uv[idx * 2u + 0u] = tu;
            uv[idx * 2u + 1u] = tv;
        }
    }
    return register_grid_template(sc, name, pu, pv, pos, nrm, uv, jid, false);
}

/* ============================================================================
 * Demo State & Setup
 * ============================================================================ */

struct DeepSeaApp {
    BloomScene *scene = nullptr;
    BloomGpu *gpu = nullptr;

    std::vector<BloomHandle> ocean_tiles;
    BloomHandle boat_root = BLOOM_HANDLE_NULL;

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
    panel.w = 500.0f;
    panel.h = 104.0f;
    panel.pad = 12.0f;
    panel.gap = 6.0f;
    panel.fill_rgba8 = BLOOM_RGBA(0x0B, 0x0C, 0x10, 0xCC);
    panel.border_rgba8 = BLOOM_RGBA(0x78, 0x6A, 0x52, 0xAA);
    panel.radius_px = 10.0f;
    panel.border_px = 1.0f;
    panel.shadow_blur_px = 14.0f;
    panel.shadow_rgba8 = BLOOM_RGBA(0x00, 0x00, 0x00, 0xA0);
    panel.label = "DEEP-SEA CROSSING  //  BLOOM Metal 3";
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

static void update_lights(DeepSeaApp *app, float lx, float ly, float lz) {
    bloom_scene_clear_lights(app->scene);

    /* 1. Intense warm-ivory cleft light break driving GGX ocean shimmer path + cliff rims */
    BloomLight32 sun{};
    sun.pos_or_dir[0] = -0.105f;
    sun.pos_or_dir[1] = -0.145f;
    sun.pos_or_dir[2] = -0.984f;
    sun.rgba8_color = BLOOM_RGBA(0xFF, 0xF1, 0xD6, 0xFF);
    sun.intensity = 11.5f;
    sun.kind = BLOOM_LIGHT_DIR;
    bloom_scene_add_light(app->scene, &sun);

    /* 2. Upper cloud-break oblique rim light catching cliff crests and foreground wave faces */
    BloomLight32 sky_fill{};
    sky_fill.pos_or_dir[0] = -0.16f;
    sky_fill.pos_or_dir[1] = -0.52f;
    sky_fill.pos_or_dir[2] = -0.84f;
    sky_fill.rgba8_color = BLOOM_RGBA(0xC8, 0xB8, 0x9C, 0xFF);
    sky_fill.intensity = 1.65f;
    sky_fill.kind = BLOOM_LIGHT_DIR;
    bloom_scene_add_light(app->scene, &sky_fill);

    /* 3. Subtle cool-charcoal front sky bounce revealing faint basalt relief on cliff slopes */
    BloomLight32 front_bounce{};
    front_bounce.pos_or_dir[0] = 0.25f;
    front_bounce.pos_or_dir[1] = -0.65f;
    front_bounce.pos_or_dir[2] = 0.72f;
    front_bounce.rgba8_color = BLOOM_RGBA(0x64, 0x62, 0x5A, 0xFF);
    front_bounce.intensity = 0.28f;
    front_bounce.kind = BLOOM_LIGHT_DIR;
    bloom_scene_add_light(app->scene, &front_bounce);

    /* 4. Inner sea-gate point glow illuminating cleft walls & inner channel */
    BloomLight32 gate{};
    gate.pos_or_dir[0] = 10.5f;
    gate.pos_or_dir[1] = 8.0f;
    gate.pos_or_dir[2] = 95.0f;
    gate.range = 54.0f;
    gate.rgba8_color = BLOOM_RGBA(0xFF, 0xE6, 0xBA, 0xFF);
    gate.intensity = 34.0f;
    gate.kind = BLOOM_LIGHT_POINT;
    bloom_scene_add_light(app->scene, &gate);

    /* 5. Intimate dim warm amber boat lantern catching gunwale rim & dark water beside hull */
    BloomLight32 lantern{};
    lantern.pos_or_dir[0] = lx;
    lantern.pos_or_dir[1] = ly;
    lantern.pos_or_dir[2] = lz;
    lantern.range = 5.5f;
    lantern.rgba8_color = BLOOM_RGBA(0xFF, 0x96, 0x3C, 0xFF);
    lantern.intensity = 1.9f;
    lantern.kind = BLOOM_LIGHT_POINT;
    bloom_scene_add_light(app->scene, &lantern);
}

static void populate_scene(DeepSeaApp *app) {
    BloomScene *sc = app->scene;
    BloomGpu *gpu = app->gpu;

    bloom_scene_set_text_measurer(sc, atlas_measure_cb, bloom_gpu_get_atlas(gpu));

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
    m_sky.metallic_f16 = bloom_f32_to_f16(0.0f);
    m_sky.roughness_f16 = bloom_f32_to_f16(1.0f);
    m_sky.ao_f16 = bloom_f32_to_f16(0.0f);
    m_sky.normal_scale_f16 = bloom_f32_to_f16(1.0f);
    m_sky.emissive_tex = s_sky;
    m_sky.flags = BLOOM_MAT_FLAG_PBR | BLOOM_MAT_FLAG_DOUBLE_SIDED;
    uint16_t mat_sky = bloom_scene_add_material(sc, &m_sky);

    BloomMaterial32 m_cliff{};
    m_cliff.base_rgba8 = BLOOM_RGBA(210, 200, 185, 255);
    m_cliff.metallic_f16 = bloom_f32_to_f16(0.05f);
    m_cliff.roughness_f16 = bloom_f32_to_f16(0.68f);
    m_cliff.ao_f16 = bloom_f32_to_f16(0.015f);
    m_cliff.normal_scale_f16 = bloom_f32_to_f16(1.65f);
    m_cliff.albedo_tex = s_bas_alb;
    m_cliff.normal_tex = s_bas_nrm;
    m_cliff.mr_tex = s_bas_mr;
    m_cliff.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_cliff = bloom_scene_add_material(sc, &m_cliff);

    BloomMaterial32 m_ocean{};
    m_ocean.base_rgba8 = BLOOM_RGBA(4, 5, 7, 255);
    m_ocean.metallic_f16 = bloom_f32_to_f16(0.04f);
    m_ocean.roughness_f16 = bloom_f32_to_f16(0.18f);
    m_ocean.ao_f16 = bloom_f32_to_f16(0.005f);
    m_ocean.normal_scale_f16 = bloom_f32_to_f16(1.95f);
    m_ocean.normal_tex = s_ocn_nrm;
    m_ocean.mr_tex = s_ocn_mr;
    m_ocean.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_ocean = bloom_scene_add_material(sc, &m_ocean);

    BloomMaterial32 m_hull{};
    m_hull.base_rgba8 = BLOOM_RGBA(80, 70, 60, 255);
    m_hull.metallic_f16 = bloom_f32_to_f16(0.03f);
    m_hull.roughness_f16 = bloom_f32_to_f16(0.46f);
    m_hull.ao_f16 = bloom_f32_to_f16(0.015f);
    m_hull.normal_scale_f16 = bloom_f32_to_f16(1.3f);
    m_hull.albedo_tex = s_wd_alb;
    m_hull.normal_tex = s_wd_nrm;
    m_hull.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_hull = bloom_scene_add_material(sc, &m_hull);

    BloomMaterial32 m_trim{};
    m_trim.base_rgba8 = BLOOM_RGBA(105, 90, 76, 255);
    m_trim.metallic_f16 = bloom_f32_to_f16(0.03f);
    m_trim.roughness_f16 = bloom_f32_to_f16(0.52f);
    m_trim.ao_f16 = bloom_f32_to_f16(0.018f);
    m_trim.normal_scale_f16 = bloom_f32_to_f16(1.1f);
    m_trim.albedo_tex = s_wd_alb;
    m_trim.normal_tex = s_wd_nrm;
    m_trim.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_trim = bloom_scene_add_material(sc, &m_trim);

    BloomMaterial32 m_lantern{};
    m_lantern.base_rgba8 = BLOOM_RGBA(255, 185, 90, 255);
    m_lantern.emissive_rgba8 = BLOOM_RGBA(255, 150, 55, 255);
    m_lantern.metallic_f16 = bloom_f32_to_f16(0.0f);
    m_lantern.roughness_f16 = bloom_f32_to_f16(0.3f);
    m_lantern.ao_f16 = bloom_f32_to_f16(0.0f);
    m_lantern.normal_scale_f16 = bloom_f32_to_f16(1.0f);
    m_lantern.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t mat_lantern = bloom_scene_add_material(sc, &m_lantern);

    /* 1. Oversized Sky Cyclorama Backdrop */
    uint16_t tpl_sky = build_sky_template(sc);
    float sky_pos[3] = {4.0f, 36.0f, 118.0f};
    float sky_sc[3] = {155.0f, 82.0f, 46.0f};
    BloomHandle h_sky = bloom_scene_spawn_object(sc, "sky_backdrop", tpl_sky, sky_pos, nullptr, sky_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, h_sky, mat_sky);

    /* 2. Towering Basalt Cliffs forming the Sea Gate / Cleft (aligned with sky light break) */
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

    /* 3. Multi-Tile Choppy Pitch-Black Ocean:
          4.1875 = 67/16 is exact in IEEE binary16 AND 3 * 4.1875 = 12.5625 ~= 4*pi (periodic dof!) */
    float ocn_sc[3] = {4.1875f, 0.22f, 4.1875f};
    float true_sx = bloom_f16_to_f32(bloom_f32_to_f16(ocn_sc[0]));
    const float tile_span = 3.0f * true_sx; /* 12.562500m exact */
    uint16_t tpl_ocn_near = build_ocean_template(sc, "ocean_near_tpl", 4u, 4u, ocn_sc, true);
    uint16_t tpl_ocn_far  = build_ocean_template(sc, "ocean_far_tpl", 2u, 2u, ocn_sc, true);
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
            app->ocean_tiles.push_back(ho);
        }
    }

    /* 4. Lone Foreground-Midground Wooden Boat */
    float one_sc[3] = {1.0f, 1.0f, 1.0f};
    uint16_t tpl_hull = build_boat_hull_template(sc, one_sc);
    float box_sc_thwart[3] = {0.36f, 0.025f, 0.09f};
    uint16_t tpl_thwart = build_box_template(sc, "boat_thwart_tpl", box_sc_thwart);
    float box_sc_oar[3] = {0.024f, 0.020f, 1.08f};
    uint16_t tpl_oar = build_box_template(sc, "boat_oar_tpl", box_sc_oar);
    float post_sc[3] = {0.016f, 0.095f, 0.016f};
    uint16_t tpl_post = build_box_template(sc, "boat_post_tpl", post_sc);
    float lnt_sc[3] = {0.032f, 0.044f, 0.032f};
    uint16_t tpl_lnt = build_sphere_template(sc, "boat_lantern_tpl", lnt_sc);

    float boat_pos[3] = {-0.95f, 0.14f, 7.6f};
    float boat_q[4];
    euler_yxz_to_quat(0.45f, 0.0f, 0.0f, boat_q);
    app->boat_root = bloom_scene_spawn_object(sc, "boat_root", tpl_hull, boat_pos, boat_q, one_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, app->boat_root, mat_hull);

    const float thw_z[3] = {-0.75f, 0.05f, 0.72f};
    const float thw_w[3] = {0.28f, 0.36f, 0.24f};
    for (int i = 0; i < 3; ++i) {
        char tid[24];
        snprintf(tid, sizeof(tid), "boat_thwart_%d", i);
        float tp[3] = {0.0f, 0.03f, thw_z[i]};
        float ts[3] = {thw_w[i], 0.022f, 0.085f};
        BloomHandle ht = bloom_scene_spawn_object(sc, tid, tpl_thwart, tp, nullptr, ts, 0xFFFFFFFFu, nullptr);
        bloom_scene_set_object_material(sc, ht, mat_trim);
        bloom_scene_set_parent(sc, ht, app->boat_root);
    }

    float oar_p[3] = {0.18f, 0.14f, -0.08f};
    float oar_q[4];
    euler_yxz_to_quat(0.28f, 0.08f, 0.0f, oar_q);
    BloomHandle h_oar = bloom_scene_spawn_object(sc, "boat_oar", tpl_oar, oar_p, oar_q, box_sc_oar, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, h_oar, mat_trim);
    bloom_scene_set_parent(sc, h_oar, app->boat_root);

    /* Low lantern bracket nestled near starboard bow-thwart */
    float lp_pos[3] = {0.22f, 0.20f, 0.58f};
    BloomHandle h_post = bloom_scene_spawn_object(sc, "boat_lantern_post", tpl_post, lp_pos, nullptr, post_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, h_post, mat_trim);
    bloom_scene_set_parent(sc, h_post, app->boat_root);

    float lg_pos[3] = {0.22f, 0.32f, 0.58f};
    BloomHandle h_lnt = bloom_scene_spawn_object(sc, "boat_lantern_glow", tpl_lnt, lg_pos, nullptr, lnt_sc, 0xFFFFFFFFu, nullptr);
    bloom_scene_set_object_material(sc, h_lnt, mat_lantern);
    bloom_scene_set_parent(sc, h_lnt, app->boat_root);

    update_lights(app, -0.95f + 0.22f, 0.46f, 7.6f + 0.58f);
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
    float d0 = t * 1.45f;
    float d1 = t * 1.72f + 1.15f;
    float d2 = t * 1.28f + 2.35f;

    for (BloomHandle h : app->ocean_tiles) {
        bloom_scene_set_object_dof(app->scene, h, 0u, d0);
        bloom_scene_set_object_dof(app->scene, h, 1u, d1);
        bloom_scene_set_object_dof(app->scene, h, 2u, d2);
    }

    float heave = 0.14f + sinf(t * 1.45f) * 0.075f + cosf(t * 2.05f) * 0.030f;
    float drift_x = -0.95f + sinf(t * 0.35f) * 0.12f;
    float drift_z = 7.6f + cosf(t * 0.28f) * 0.10f;
    float b_pitch = sinf(t * 1.32f + 0.4f) * 0.055f;
    float b_roll = cosf(t * 1.68f) * 0.068f;
    float b_yaw = 0.45f + sinf(t * 0.45f) * 0.03f;

    float bpos[3] = {drift_x, heave, drift_z};
    float bquat[4];
    euler_yxz_to_quat(b_yaw, b_pitch, b_roll, bquat);
    bloom_scene_set_object_trs(app->scene, app->boat_root, bpos, bquat, nullptr);

    float cy = cosf(b_yaw), sy = sinf(b_yaw);
    float lx = drift_x + 0.22f * cy + 0.58f * sy;
    float lz = drift_z - 0.22f * sy + 0.58f * cy;
    update_lights(app, lx, heave + 0.34f, lz);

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
