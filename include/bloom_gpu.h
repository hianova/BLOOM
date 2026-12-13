#ifndef BLOOM_GPU_H
#define BLOOM_GPU_H

#include "bloom_atlas.h"
#include "bloom_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BloomGpu BloomGpu;

typedef struct {
    uint32_t max_tg_cull;
    uint32_t max_tg_checksum;
    uint64_t submitted_cbs;
    uint64_t idle_skipped_frames;
    double   last_gpu_ms;
    double   last_cpu_pack_us;
    uint32_t last_wc_bytes;
    uint32_t atlas_glyph_count;
    uint32_t surviving_meshlets;
    uint32_t total_meshlets;
    bool     memoryless_depth_active;
    bool     private_opt_atlas_active;
    bool     grounding_active;
    uint32_t max_tg_ground;
    double   last_ground_ms;
    bool     pbr_active;
    bool     sprite_active;
    uint32_t uploaded_textures;
    bool     vrs_supported;
    bool     vrs_active;
    uint32_t vrs_phys_w;
    uint32_t vrs_phys_h;
    float    vrs_pixel_ratio;
    bool     postfx_active;
    bool     shadow_active;
    uint32_t shadow_res;
    uint32_t vfx_active_count;
} BloomGpuStats;

/** Opt-in Directional Shadow Map (PCF 3x3) Configuration. Default disabled (0.000 ms overhead). */
typedef struct {
    bool     enabled;
    uint32_t resolution;   /* Shadow map dimension in px (e.g. 1024 or 2048; default 1024) */
    float    ortho_extent; /* Full orthographic box width around focus (default 14.0) */
    float    bias;         /* Constant depth bias (default 0.0020) */
    float    normal_bias;  /* Normal offset bias in world units (default 0.025) */
    float    strength;     /* Shadow darkening [0..1] (default 0.72) */
    float    focus[3];     /* World-space shadow frustum center (default {0, 0, 0}) */
} BloomShadowConfig;

static inline BloomShadowConfig bloom_shadow_default_config(void) {
    BloomShadowConfig cfg = {false, 1024u, 14.0f, 0.0020f, 0.025f, 0.72f, {0.0f, 0.0f, 0.0f}};
    return cfg;
}

/** Burst emission descriptor for opt-in GPU compute + instanced billboard particles. */
typedef struct {
    float    pos[3];
    float    vel[3];
    float    spread;         /* Cone velocity jitter radius */
    float    speed_min;
    float    speed_max;
    float    life_min;
    float    life_max;
    float    size_start;
    float    size_end;
    uint32_t rgba_start;
    uint32_t rgba_end;
    uint32_t count;          /* Particle count clamped to ring capacity */
    float    gravity;        /* Y acceleration (e.g. -6.0f) */
    float    drag;           /* Linear drag (e.g. 1.2f) */
    float    emissive_boost; /* HDR intensity multiplier (e.g. 2.5f) */
    bool     additive;       /* Additive sparks vs alpha-blended smoke/dust */
} BloomVfxBurstDesc;

/**
 * Opt-in HDR + Separable Bloom + Vignette Post-Processing Configuration.
 * Default disabled (zero extra passes); when enabled, renders 3D into RGBA16Float,
 * extracts bright highlights to half-res, applies 9-tap separable Gaussian blur,
 * composites ACES tone-mapped SDR + sharp CoreText HUD directly to the target.
 */
typedef struct {
    bool  enabled;
    float bloom_threshold;
    float bloom_intensity;
    float vignette;
    float exposure_override;
} BloomPostFxConfig;

static inline BloomPostFxConfig bloom_postfx_default_config(void) {
    BloomPostFxConfig cfg = {false, 0.85f, 0.45f, 0.25f, 0.0f};
    return cfg;
}

/**
 * Opt-in Foveated Variable Rate Shading (MTLRasterizationRateMap) configuration.
 * Default disabled; when enabled, shades at 1.0x inside the ~15-deg fovea and
 * reduces shading rate in mid/outer periphery with graceful fallback if unsupported.
 */
typedef struct {
    bool  enabled;
    float gaze_x;         /* Normalized screen-space gaze X [0..1] (default 0.5) */
    float gaze_y;         /* Normalized screen-space gaze Y [0..1] (default 0.5) */
    float fovea_radius;   /* Normalized horizontal foveal half-width at 1.0x (default 0.125 ~= 15-deg @ 60 FOV) */
    float mid_radius;     /* Normalized horizontal mid-periphery half-width (default 0.30) */
    float mid_rate;       /* Mid-periphery rate in [0.25, 1.0] (default 0.50) */
    float periphery_rate; /* Outer periphery rate in [0.25, 1.0] (default 0.25) */
} BloomVrsConfig;

static inline BloomVrsConfig bloom_vrs_default_config(void) {
    BloomVrsConfig cfg = {false, 0.5f, 0.5f, 0.125f, 0.30f, 0.50f, 0.25f};
    return cfg;
}

/**
 * Create Metal 3 Layer 2 GPU backend.
 * Pass NULL for ca_metal_layer in headless test/render mode.
 */
BloomGpu *bloom_gpu_create(void *ca_metal_layer, const char *shader_path);
void bloom_gpu_destroy(BloomGpu *gpu);

/** Access CoreText + RGBA8 Sprite Atlas owned by the GPU backend. */
BloomAtlas *bloom_gpu_get_atlas(BloomGpu *gpu);

/** Upload RGBA8 texture into Private+Opt 2D texture array (returns 1-based slice ID 1..64, 0 on error). */
uint16_t bloom_gpu_upload_texture_rgba8(BloomGpu *gpu, const uint8_t *rgba8,
                                        uint32_t w, uint32_t h, bool generate_mips);

/** Update an existing 1-based PBR texture array slice in-place without consuming another slice. */
bool bloom_gpu_update_texture_rgba8(BloomGpu *gpu, uint16_t tex_id, const uint8_t *rgba8,
                                    uint32_t w, uint32_t h, bool generate_mips);

/** Decode uncompressed KTX2 R8G8B8A8 payload and upload into Private+Opt texture array. */
uint16_t bloom_gpu_upload_ktx2(BloomGpu *gpu, const uint8_t *ktx2_bytes, size_t len);

/** Triple-buffered Single-CB render into CAMetalLayer drawable (skips if idle and !force). */
bool bloom_gpu_render_drawable(BloomGpu *gpu, BloomScene *scene,
                               uint32_t vp_w, uint32_t vp_h, bool force);

/** Synchronous Single-CB offscreen 4K/viewport render into Private+Opt target (skips if idle and !force). */
bool bloom_gpu_render_headless(BloomGpu *gpu, BloomScene *scene,
                               uint32_t vp_w, uint32_t vp_h, bool force);

/** Compute deterministic pixel checksum of last headless frame using k_tex_checksum. */
uint32_t bloom_gpu_headless_checksum(BloomGpu *gpu);

/** Read back headless target strictly for explicit offline PPM inspection/testing. */
bool bloom_gpu_save_headless_ppm(BloomGpu *gpu, const char *ppm_path);

/** Read back headless BGRA8 target into RGBA8 buffer (max_bytes >= w*h*4). */
bool bloom_gpu_readback_headless_rgba8(BloomGpu *gpu, uint8_t *out_rgba8, uint32_t max_bytes,
                                       uint32_t *out_w, uint32_t *out_h);

/**
 * Adaptive Half-Res ID Grounding + Picking (Single CommandBuffer):
 * Runs pure RGB pass followed by adaptive half-res R32Uint ID render + GPU reduction.
 * Normal render calls pay zero ID allocation and 0.000 ms latency overhead.
 */
bool bloom_gpu_render_grounded(BloomGpu *gpu, BloomScene *scene,
                               uint32_t vp_w, uint32_t vp_h,
                               uint32_t pick_x, uint32_t pick_y,
                               BloomGroundedGpu32 *out_stats, uint32_t max_slots,
                               BloomPickGpuResult *out_pick);

/** Return hardware GPU stats for the most recent frame. */
BloomGpuStats bloom_gpu_get_stats(const BloomGpu *gpu);

/** Bind a zero-copy external BGRA8/RGBA8 IOSurfaceRef for sprite tex_id == 1 (NULL unbinds). */
bool bloom_gpu_set_external_iosurface(BloomGpu *gpu, void *iosurface_ref);

/** Query whether the Metal device supports hardware MTLRasterizationRateMap. */
bool bloom_gpu_vrs_supported(const BloomGpu *gpu);

/** Configure opt-in Foveated Variable Rate Shading (graceful fallback if unsupported). */
void bloom_gpu_set_vrs(BloomGpu *gpu, const BloomVrsConfig *cfg);

/** Update normalized [0..1] gaze center for Foveated VRS. */
void bloom_gpu_set_vrs_gaze(BloomGpu *gpu, float gaze_x, float gaze_y);

/** Retrieve current Foveated VRS configuration. */
BloomVrsConfig bloom_gpu_get_vrs(const BloomGpu *gpu);

/** Configure opt-in HDR Bloom + Vignette Post-Processing pass. */
void bloom_gpu_set_postfx(BloomGpu *gpu, const BloomPostFxConfig *cfg);

/** Retrieve current Post-Processing configuration. */
BloomPostFxConfig bloom_gpu_get_postfx(const BloomGpu *gpu);

/** Configure opt-in Directional Shadow Map pass (PCF 3x3). */
void bloom_gpu_set_shadow(BloomGpu *gpu, const BloomShadowConfig *cfg);
BloomShadowConfig bloom_gpu_get_shadow(const BloomGpu *gpu);

/** Opt-in GPU Particle VFX ring (0.000 ms overhead when active count == 0). */
void bloom_gpu_vfx_emit_burst(BloomGpu *gpu, const BloomVfxBurstDesc *desc);
void bloom_gpu_vfx_step(BloomGpu *gpu, float dt_sec);
void bloom_gpu_vfx_clear(BloomGpu *gpu);
uint32_t bloom_gpu_vfx_active_count(const BloomGpu *gpu);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_GPU_H */
