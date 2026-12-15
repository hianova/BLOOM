#ifndef BLOOM_EXTREME_VISION_H
#define BLOOM_EXTREME_VISION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Extreme-Environment Computer Vision Primitives:
 *   1. Alien Planet Hazard Detection & Avoidance (HDA) / Solar Landing Zone Finder
 *   2. Deep-Sea Turbidity/Backscatter Enhancer & Optical Blackout Monitor
 *
 * Pure C17, freestanding wasm32-safe (0 malloc/free, 0 stdio, 0 external coupling,
 * stack <= 8192 B, explicit bounds guards).
 */

#define BLOOM_EXT_MAX_DIM      8192u
#define BLOOM_EXT_HDA_MAX_GRID 16u

typedef struct {
    uint32_t grid_cols;            /**< Horizontal HDA tile count [1..16] (0 => default 8). */
    uint32_t grid_rows;            /**< Vertical HDA tile count [1..16] (0 => default 8). */
    float    max_safe_slope_deg;   /**< Maximum landing slope in degrees (<=0 => default 12.0). */
    float    max_safe_roughness_m; /**< Maximum RMS plane-fit residual in meters (<=0 => default 0.25). */
    float    min_solar_score;      /**< Minimum normalized mean luma [0..1] (<=0 => default 0.25). */
    float    min_valid_coverage;   /**< Minimum valid depth fraction per tile [0..1] (<=0 => default 0.60). */
    float    min_depth_m;          /**< Minimum valid depth in meters (<=0 => default 0.20). */
    float    max_depth_m;          /**< Maximum valid depth in meters (<=0 => default 500.0). */
    float    solar_weight;         /**< Solar illumination weight vs terrain flatness [0..1] (<=0 => default 0.35). */
} BloomExtHdaConfig;

typedef struct {
    uint32_t lz_found;          /**< 1 if at least one safe sunlit landing zone was found, else 0. */
    uint32_t total_tiles;       /**< Total grid tiles evaluated. */
    uint32_t pass_tiles;        /**< Tiles satisfying slope, roughness, solar, and coverage gates. */
    uint32_t fail_tiles;        /**< Hazard/occluded/shadowed tiles failing at least one gate. */
    float    hazard_ratio;      /**< fail_tiles / total_tiles in [0..1]. */
    float    valid_pixel_ratio; /**< Fraction of depth pixels within [min_depth_m, max_depth_m]. */
    float    best_lz_x_norm;    /**< Normalized X center [0..1] of best safe landing zone (0 if none). */
    float    best_lz_y_norm;    /**< Normalized Y center [0..1] of best safe landing zone (0 if none). */
    float    best_slope_deg;    /**< Fitted plane slope (deg) of best landing zone (0 if none). */
    float    best_roughness_m;  /**< RMS height residual (m) of best landing zone (0 if none). */
    float    best_solar_score;  /**< Mean normalized luma [0..1] of best landing zone (0 if none). */
    float    mean_slope_deg;    /**< Mean slope (deg) across tiles with valid plane fits. */
    float    mean_roughness_m;  /**< Mean RMS roughness (m) across tiles with valid plane fits. */
    float    mean_solar_score;  /**< Mean normalized luma [0..1] across all tiles. */
} BloomExtHdaReport;

typedef struct {
    float veil_strength;           /**< Fraction of dark-channel veil to subtract [0..1] (<=0 => default 0.85). */
    float max_gain;                /**< Maximum per-channel stretch/balance gain (<=0 => default 4.5). */
    float red_boost_max;           /**< Maximum red-channel compensation factor (<=0 => default 1.5). */
    float blackout_contrast_thresh;/**< Minimum pre_contrast before blackout triggers (<=0 => default 0.06). */
    float blackout_luma_thresh;    /**< Minimum mean normalized luma before dark blackout (<=0 => default 0.05). */
    float blackout_health_thresh;  /**< Minimum optical_health before blackout triggers (<=0 => default 0.12). */
} BloomExtSeaConfig;

typedef struct {
    uint32_t blackout_flag;    /**< 1 if extreme turbidity/dust/dark blackout destroys signal, else 0. */
    float    backscatter_veil; /**< Estimated luma intensity of backscatter veil in [0..1]. */
    float    veil_rgb[3];      /**< Per-channel dark-channel veil estimate (R, G, B) in [0..1]. */
    float    red_atten_ratio;  /**< Red-channel extinction relative to B/G channels in [0..1]. */
    float    pre_contrast;     /**< Pre-restoration spatial contrast + edge energy in [0..1]. */
    float    post_contrast;    /**< Post-restoration spatial contrast + edge energy in [0..1]. */
    float    optical_health;   /**< Overall optical visibility health score in [0..1]. */
    float    mean_luma;        /**< Pre-restoration mean normalized luma in [0..1]. */
} BloomExtSeaReport;

/**
 * Evaluate Alien Planet Hazard Detection & Avoidance (HDA) grid and select the
 * safest flat, smooth, sunlit landing zone.
 *
 * depth_map: float[w * h] metric depth/elevation map (<=0 or non-finite treated as occluded).
 * rgba8:     uint8_t[w * h * 4] RGBA8 optical image for solar illumination scoring.
 * baseline_focal_scale_m_per_px: horizontal ground sampling scale in meters/pixel (>0).
 * cfg:       optional config (NULL uses safe defaults; 0/negative fields also use defaults).
 * out:       required output report struct.
 *
 * Returns false on invalid pointers, dimensions (0 or >8192), or non-positive scale.
 */
bool bloom_ext_eval_landing_hazards(const float *depth_map,
                                    const uint8_t *rgba8,
                                    uint32_t w, uint32_t h,
                                    float baseline_focal_scale_m_per_px,
                                    const BloomExtHdaConfig *cfg,
                                    BloomExtHdaReport *out);

/**
 * Perform zero-heap in-place deep-sea turbidity/backscatter veil removal,
 * red-channel extinction compensation, and white-balanced contrast stretch on RGBA8,
 * while monitoring optical visibility health and blackout conditions.
 *
 * rgba8_inout: uint8_t[w * h * 4] RGBA8 image modified in place (alpha preserved).
 * cfg:         optional config (NULL uses safe defaults; 0/negative fields also use defaults).
 * out:         required output report struct.
 *
 * Returns false on invalid pointers or dimensions (0 or >8192).
 */
bool bloom_ext_deepsea_enhance_rgba8(uint8_t *rgba8_inout,
                                     uint32_t w, uint32_t h,
                                     const BloomExtSeaConfig *cfg,
                                     BloomExtSeaReport *out);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_EXTREME_VISION_H */
