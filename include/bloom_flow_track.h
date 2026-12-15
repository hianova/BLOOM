#ifndef BLOOM_FLOW_TRACK_H
#define BLOOM_FLOW_TRACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Deterministic Moving-Camera Optical Flow, EIS Stabilization, MOSSE Gimbal
 * Tracker, and Camera Health Monitor.
 *
 * Pure C17, freestanding-safe (0 malloc/free, 0 stdio, 0 external coupling,
 * stack <= 8192 B via caller-supplied state structs):
 *   - Shi-Tomasi / FAST corner selector + 3-level pyramidal Lucas-Kanade (bloom_klt_*)
 *   - 2D rigid/similarity RANSAC camera motion + EIS affine warp (bloom_eis_*)
 *   - MOSSE 64x64 2D radix-2 FFT point-and-track gimbal lock (bloom_mosse_*)
 *   - Laplacian sharpness + edge drop + luma/histogram shift health monitor (bloom_cam_health_*)
 */

#define BLOOM_FLOW_MAX_DIM       8192u
#define BLOOM_FLOW_WORK_MAX_W    640u
#define BLOOM_FLOW_WORK_MAX_H    480u
#define BLOOM_FLOW_L0_PIX        (BLOOM_FLOW_WORK_MAX_W * BLOOM_FLOW_WORK_MAX_H)
#define BLOOM_FLOW_L1_PIX        ((BLOOM_FLOW_WORK_MAX_W / 2u) * (BLOOM_FLOW_WORK_MAX_H / 2u))
#define BLOOM_FLOW_L2_PIX        ((BLOOM_FLOW_WORK_MAX_W / 4u) * (BLOOM_FLOW_WORK_MAX_H / 4u))

#define BLOOM_KLT_MAX_CORNERS    128u
#define BLOOM_KLT_PYR_LEVELS     3u

#define BLOOM_MOSSE_FFT_SIZE     64u
#define BLOOM_MOSSE_FFT_PIX      (BLOOM_MOSSE_FFT_SIZE * BLOOM_MOSSE_FFT_SIZE)

#define BLOOM_CAM_HEALTH_BINS    32u

/* ============================================================================
 * 1. Shi-Tomasi / FAST Corner Selector + 3-Level Pyramidal Lucas-Kanade
 * ============================================================================ */

typedef enum {
    BLOOM_KLT_CORNER_SHITOMASI = 0,
    BLOOM_KLT_CORNER_FAST = 1,
    BLOOM_KLT_CORNER_FAST_SHITOMASI = 2
} BloomKltCornerMode;

typedef enum {
    BLOOM_KLT_STATUS_LOST = 0,
    BLOOM_KLT_STATUS_TRACKED = 1,
    BLOOM_KLT_STATUS_NEW = 2
} BloomKltStatus;

typedef struct {
    float    x;       /**< Current x in input pixel coordinates. */
    float    y;       /**< Current y in input pixel coordinates. */
    float    prev_x;  /**< Previous x in input pixel coordinates. */
    float    prev_y;  /**< Previous y in input pixel coordinates. */
    float    dx;      /**< Frame displacement (x - prev_x). */
    float    dy;      /**< Frame displacement (y - prev_y). */
    float    score;   /**< Cornerness score (Shi-Tomasi min-eig or FAST). */
    float    error;   /**< Mean photometric residual or FB error. */
    uint32_t id;      /**< Persistent corner track ID. */
    uint8_t  status;  /**< BloomKltStatus (0=lost, 1=tracked, 2=newly detected). */
    uint8_t  _pad[3];
} BloomKltCorner;

typedef struct {
    BloomKltCornerMode corner_mode;
    uint32_t           max_corners;       /**< Capped at BLOOM_KLT_MAX_CORNERS (default 96). */
    uint32_t           win_half;          /**< LK half-window in pixels (1..6, default 3 -> 7x7). */
    uint32_t           max_iters;         /**< Max Gauss-Newton iterations per level (default 10). */
    float              min_dist;          /**< Minimum spacing between corners in work px (default 12). */
    float              min_eig_thresh;    /**< Shi-Tomasi min eigenvalue threshold (default 12.0). */
    float              fast_thresh;       /**< FAST-9 intensity delta threshold (default 18.0). */
    float              err_thresh;        /**< Max mean L1 patch residual (default 32.0). */
    float              fb_err_thresh;     /**< Max forward-backward L0 error in px (0=off, default 1.5). */
} BloomKltConfig;

typedef struct {
    BloomKltConfig cfg;
    uint32_t       frame_idx;
    uint32_t       width;
    uint32_t       height;
    uint32_t       work_w;
    uint32_t       work_h;
    uint32_t       l1_w;
    uint32_t       l1_h;
    uint32_t       l2_w;
    uint32_t       l2_h;
    float          scale_x;
    float          scale_y;
    bool           has_prev;
    uint8_t        _pad[3];
    uint32_t       next_corner_id;
    uint32_t       num_corners;       /**< Active corners (tracked + newly detected). */
    uint32_t       num_tracked;       /**< Corners successfully tracked from prev frame (status==1). */
    BloomKltCorner corners[BLOOM_KLT_MAX_CORNERS];
    uint8_t        prev_l0[BLOOM_FLOW_L0_PIX];
    uint8_t        prev_l1[BLOOM_FLOW_L1_PIX];
    uint8_t        prev_l2[BLOOM_FLOW_L2_PIX];
    uint8_t        curr_l0[BLOOM_FLOW_L0_PIX];
    uint8_t        curr_l1[BLOOM_FLOW_L1_PIX];
    uint8_t        curr_l2[BLOOM_FLOW_L2_PIX];
    float          score_map[BLOOM_FLOW_L0_PIX];
} BloomKltState;

/** Initialize KLT tracker state with optional config (NULL uses defaults). */
void bloom_klt_init(BloomKltState *st, const BloomKltConfig *cfg);

/** Reset KLT tracking history while preserving configuration. */
void bloom_klt_reset(BloomKltState *st);

/**
 * Process one grayscale frame (width x height <= 8192 x 8192):
 * builds 3-level pyramid, tracks prior corners via pyramidal LK, replenishes
 * Shi-Tomasi/FAST corners, and returns count of tracked corners (status == 1).
 */
uint32_t bloom_klt_step_gray8(BloomKltState *st, const uint8_t *gray,
                              uint32_t width, uint32_t height);

/** Process one RGBA8 frame and return count of tracked corners (status == 1). */
uint32_t bloom_klt_step_rgba8(BloomKltState *st, const uint8_t *rgba,
                              uint32_t width, uint32_t height);

/**
 * Detect corners in the current grayscale image without advancing temporal state.
 * Writes up to max_out corners into out_corners and returns detected count.
 */
uint32_t bloom_klt_detect_corners_gray8(BloomKltState *st, const uint8_t *gray,
                                        uint32_t width, uint32_t height,
                                        BloomKltCorner *out_corners, uint32_t max_out);

/* ============================================================================
 * 2. 2D Rigid/Similarity RANSAC Camera Motion + Electronic Image Stabilization
 * ============================================================================ */

typedef enum {
    BLOOM_EIS_MODEL_TRANSLATION = 0,
    BLOOM_EIS_MODEL_RIGID = 1,
    BLOOM_EIS_MODEL_SIMILARITY = 2
} BloomEisModelType;

typedef enum {
    BLOOM_EIS_BORDER_ZERO = 0,
    BLOOM_EIS_BORDER_CLAMP = 1
} BloomEisBorderMode;

typedef struct {
    BloomEisModelType model;
    uint32_t          ransac_iters;    /**< Deterministic RANSAC trials (default 64). */
    float             inlier_thresh;   /**< Reprojection inlier threshold in px (default 2.0). */
    float             min_scale;       /**< Min valid similarity scale (default 0.75). */
    float             max_scale;       /**< Max valid similarity scale (default 1.35). */
    float             smooth_alpha;    /**< Trajectory low-pass alpha (default 0.15). */
    float             max_shift_px;    /**< Max stabilization shift clamp in px (default 96.0). */
    float             max_rot_rad;     /**< Max stabilization roll clamp in rad (default 0.25). */
    float             damping;         /**< Trajectory leak/return-to-center factor (default 0.02). */
} BloomEisConfig;

typedef struct {
    bool     valid;
    uint8_t  _pad[3];
    uint32_t inliers;
    uint32_t total_pairs;
    float    dx;             /**< Estimated translation x (prev -> curr, px). */
    float    dy;             /**< Estimated translation y (prev -> curr, px). */
    float    dtheta_rad;     /**< Estimated rotation angle (radians). */
    float    scale;          /**< Estimated uniform scale (1.0 for rigid/translation). */
    float    rms_err_px;     /**< Inlier RMS reprojection error (px). */
    float    affine_2x3[6];  /**< Forward 2x3 affine [a00, a01, tx, a10, a11, ty] (prev -> curr). */
    float    stab_inv_2x3[6];/**< Stabilization inverse warp (dst -> src) computed by bloom_eis_step. */
} BloomEisMotion;

typedef struct {
    BloomEisConfig cfg;
    uint32_t       frame_idx;
    float          acc_x;
    float          acc_y;
    float          acc_theta;
    float          acc_log_scale;
    float          smooth_x;
    float          smooth_y;
    float          smooth_theta;
    float          smooth_log_scale;
    float          last_stab_inv[6];
} BloomEisState;

/** Initialize EIS state with optional config (NULL uses defaults). */
void bloom_eis_init(BloomEisState *st, const BloomEisConfig *cfg);

/** Reset accumulated and smoothed camera trajectories. */
void bloom_eis_reset(BloomEisState *st);

/**
 * Pure deterministic RANSAC 2D global motion estimator from KLT corners.
 * Estimates prev -> curr transform over corners with status == BLOOM_KLT_STATUS_TRACKED.
 */
bool bloom_eis_estimate_motion(const BloomKltCorner *corners, uint32_t num_corners,
                               const BloomEisConfig *cfg, BloomEisMotion *out_motion);

/**
 * Update EIS trajectory from KLT corners and output stabilization inverse warp
 * matrix `stab_inv_2x3` (mapping stabilized dst pixel -> raw src pixel).
 */
bool bloom_eis_step(BloomEisState *st, const BloomKltCorner *corners, uint32_t num_corners,
                    uint32_t width, uint32_t height, BloomEisMotion *out_motion);

/** Invert a 2D 2x3 affine matrix; returns false if singular. */
bool bloom_eis_invert_affine(const float m[6], float out_inv[6]);

/** Bilinear warp of RGBA8 frame using inverse map: src(x,y) = inv[0]*dx + inv[1]*dy + inv[2]. */
bool bloom_eis_warp_rgba8(const uint8_t *src_rgba, uint8_t *dst_rgba,
                          uint32_t width, uint32_t height,
                          const float inv_affine_2x3[6], BloomEisBorderMode border_mode);

/** Bilinear warp of Gray8 frame using inverse map: src(x,y) = inv[0]*dx + inv[1]*dy + inv[2]. */
bool bloom_eis_warp_gray8(const uint8_t *src_gray, uint8_t *dst_gray,
                          uint32_t width, uint32_t height,
                          const float inv_affine_2x3[6], BloomEisBorderMode border_mode);

/* ============================================================================
 * 3. MOSSE 64x64 2D Radix-2 FFT Single-Target Gimbal Tracker
 * ============================================================================ */

typedef struct {
    float learning_rate;  /**< Online filter adaptation eta (default 0.125). */
    float reg_lambda;     /**< Tikhonov regularization in Fourier domain (default 1e-3). */
    float sigma;          /**< Desired Gaussian peak sigma in FFT grid px (default 2.0). */
    float psr_thresh;     /**< Minimum Peak-to-Sidelobe Ratio to stay locked (default 4.5). */
    float search_pad;     /**< Context window multiplier around target box (default 1.8). */
} BloomMosseConfig;

typedef struct {
    bool  locked;
    uint8_t _pad[3];
    float cx;             /**< Target center x in input pixel coordinates. */
    float cy;             /**< Target center y in input pixel coordinates. */
    float w;              /**< Target width in input pixel coordinates. */
    float h;              /**< Target height in input pixel coordinates. */
    float vx;             /**< Estimated x velocity (px/frame). */
    float vy;             /**< Estimated y velocity (px/frame). */
    float gimbal_err_x;   /**< Normalized pan error [-1, 1] relative to frame center. */
    float gimbal_err_y;   /**< Normalized tilt error [-1, 1] relative to frame center. */
    float psr;            /**< Peak-to-Sidelobe Ratio confidence metric. */
    float peak_val;       /**< Correlation peak response value. */
} BloomMosseResult;

typedef struct {
    BloomMosseConfig cfg;
    uint32_t         frame_idx;
    bool             initialized;
    bool             locked;
    uint8_t          _pad[2];
    float            cx;
    float            cy;
    float            w;
    float            h;
    float            vx;
    float            vy;
    float            last_psr;
    float            last_peak;
    float            cos_tab[BLOOM_MOSSE_FFT_SIZE];
    float            sin_tab[BLOOM_MOSSE_FFT_SIZE];
    float            hann2d[BLOOM_MOSSE_FFT_PIX];
    float            gauss_re[BLOOM_MOSSE_FFT_PIX];
    float            gauss_im[BLOOM_MOSSE_FFT_PIX];
    float            num_re[BLOOM_MOSSE_FFT_PIX];
    float            num_im[BLOOM_MOSSE_FFT_PIX];
    float            den[BLOOM_MOSSE_FFT_PIX];
    float            work_re[BLOOM_MOSSE_FFT_PIX];
    float            work_im[BLOOM_MOSSE_FFT_PIX];
    float            resp[BLOOM_MOSSE_FFT_PIX];
} BloomMosseState;

/** Initialize MOSSE tracker state (precomputes 64x64 FFT tables, Hann & Gaussian). */
void bloom_mosse_init(BloomMosseState *st, const BloomMosseConfig *cfg);

/** Lock onto initial target box (cx, cy, w, h) on a grayscale frame. */
bool bloom_mosse_init_target_gray8(BloomMosseState *st, const uint8_t *gray,
                                   uint32_t width, uint32_t height,
                                   float cx, float cy, float w, float h);

/** Lock onto initial target box (cx, cy, w, h) on an RGBA8 frame. */
bool bloom_mosse_init_target_rgba8(BloomMosseState *st, const uint8_t *rgba,
                                   uint32_t width, uint32_t height,
                                   float cx, float cy, float w, float h);

/** Track target in next grayscale frame; returns true if locked (PSR >= psr_thresh). */
bool bloom_mosse_step_gray8(BloomMosseState *st, const uint8_t *gray,
                            uint32_t width, uint32_t height,
                            BloomMosseResult *out_res);

/** Track target in next RGBA8 frame; returns true if locked (PSR >= psr_thresh). */
bool bloom_mosse_step_rgba8(BloomMosseState *st, const uint8_t *rgba,
                            uint32_t width, uint32_t height,
                            BloomMosseResult *out_res);

/* ============================================================================
 * 4. Camera Tamper / Defocus / Occlusion Health Monitor
 * ============================================================================ */

typedef enum {
    BLOOM_CAM_HEALTH_OK = 0u,
    BLOOM_CAM_HEALTH_DEFOCUS = (1u << 0u),
    BLOOM_CAM_HEALTH_OCCLUSION = (1u << 1u),
    BLOOM_CAM_HEALTH_TAMPER = (1u << 2u),
    BLOOM_CAM_HEALTH_DARK = (1u << 3u),
    BLOOM_CAM_HEALTH_OVEREXPOSED = (1u << 4u)
} BloomCamHealthFlag;

typedef struct {
    uint32_t warmup_frames;       /**< Frames used to learn reference baseline (default 4). */
    float    ref_alpha;           /**< Slow EMA baseline adaptation when OK (default 0.005). */
    float    edge_grad_thresh;    /**< Sobel gradient threshold for edge density (default 24.0). */
    float    defocus_lap_ratio;   /**< Trigger DEFOCUS if lap_var < ref * ratio (default 0.35). */
    float    occlusion_edge_ratio;/**< Trigger OCCLUSION if edge_dens < ref * ratio (default 0.25). */
    float    min_luma_std;        /**< Low-contrast std threshold for occlusion (default 10.0). */
    float    hist_shift_thresh;   /**< L1 histogram distance for TAMPER (default 0.45). */
    float    luma_shift_thresh;   /**< Mean luma shift for TAMPER (default 45.0). */
    float    dark_luma_thresh;    /**< Mean luma below which DARK fires (default 14.0). */
    float    bright_luma_thresh;  /**< Mean luma above which OVEREXPOSED fires (default 242.0). */
} BloomCamHealthConfig;

typedef struct {
    uint32_t flags;               /**< Bitmask of BloomCamHealthFlag. */
    float    lap_var;             /**< Variance of 3x3 discrete Laplacian. */
    float    edge_density;        /**< Fraction [0..1] of pixels with Sobel grad >= thresh. */
    float    mean_edge;           /**< Mean Sobel gradient magnitude. */
    float    mean_luma;           /**< Mean grayscale luma [0..255]. */
    float    luma_std;            /**< Standard deviation of grayscale luma. */
    float    sharpness_ratio;     /**< lap_var / ref_lap_var (1.0 during warmup). */
    float    edge_ratio;          /**< edge_density / ref_edge_density (1.0 during warmup). */
    float    hist_shift;          /**< Normalized L1 histogram shift vs reference [0..1]. */
    float    luma_shift;          /**< |mean_luma - ref_mean_luma|. */
    float    health_score;        /**< Overall camera health [0..1], 1=healthy. */
} BloomCamHealthReport;

typedef struct {
    BloomCamHealthConfig cfg;
    uint32_t             frame_idx;
    bool                 baseline_ready;
    uint8_t              _pad[3];
    float                ref_lap_var;
    float                ref_edge_density;
    float                ref_mean_luma;
    float                ref_hist[BLOOM_CAM_HEALTH_BINS];
    uint32_t             cur_hist[BLOOM_CAM_HEALTH_BINS];
} BloomCamHealthState;

/** Initialize camera health monitor with optional config (NULL uses defaults). */
void bloom_cam_health_init(BloomCamHealthState *st, const BloomCamHealthConfig *cfg);

/** Reset learned baseline so next warmup_frames establish a new healthy reference. */
void bloom_cam_health_reset_baseline(BloomCamHealthState *st);

/** Evaluate camera health on one grayscale frame; returns bitmask of BloomCamHealthFlag. */
uint32_t bloom_cam_health_step_gray8(BloomCamHealthState *st, const uint8_t *gray,
                                     uint32_t width, uint32_t height,
                                     BloomCamHealthReport *out_report);

/** Evaluate camera health on one RGBA8 frame; returns bitmask of BloomCamHealthFlag. */
uint32_t bloom_cam_health_step_rgba8(BloomCamHealthState *st, const uint8_t *rgba,
                                     uint32_t width, uint32_t height,
                                     BloomCamHealthReport *out_report);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_FLOW_TRACK_H */
