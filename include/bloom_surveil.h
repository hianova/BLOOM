#ifndef BLOOM_SURVEIL_H
#define BLOOM_SURVEIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Classic Tactical Multi-Object Surveillance, Kalman Tracker & Perimeter Analytics.
 *
 * Pure C17, freestanding-safe (0 malloc/free, 0 stdio, 0 external coupling):
 *   - 160x120 K=8 ViBe YCbCr Multi-Modal Background + Chromaticity Cast-Shadow Suppression
 *   - Morphology + 4-Connected Blobs
 *   - 2D Constant-Velocity Kalman Filter + Hungarian-style Greedy IoU/Dist Association
 *   - B4_BOT Temporal Occlusion Coasting (preserves persistent track IDs across dropouts)
 *   - Tactical Analytics: Perimeter Intrusion, Loitering Dwell, Abandoned Object,
 *     Directed Tripwire IN/OUT Counting, High-Speed & Looming-Approach Hazard Alerts
 */

#define BLOOM_SURV_GRID_W        160u
#define BLOOM_SURV_GRID_H        120u
#define BLOOM_SURV_GRID_PIX      (BLOOM_SURV_GRID_W * BLOOM_SURV_GRID_H)
#define BLOOM_SURV_VIBE_K        8u
#define BLOOM_SURV_VIBE_SAMPLES  (BLOOM_SURV_GRID_PIX * BLOOM_SURV_VIBE_K * 3u)
#define BLOOM_SURV_MAX_BLOBS     32u
#define BLOOM_SURV_MAX_TRACKS    16u
#define BLOOM_SURV_TRAIL_LEN     16u
#define BLOOM_SURV_MAX_ZONES     4u
#define BLOOM_SURV_MAX_TRIPWIRES 4u
#define BLOOM_SURV_MAX_ALERTS    64u

typedef enum {
    BLOOM_SURV_ALERT_NONE = 0,
    BLOOM_SURV_ALERT_INTRUSION = 1,
    BLOOM_SURV_ALERT_TRIPWIRE_IN = 2,
    BLOOM_SURV_ALERT_TRIPWIRE_OUT = 3,
    BLOOM_SURV_ALERT_LOITERING = 4,
    BLOOM_SURV_ALERT_ABANDONED_OBJ = 5,
    BLOOM_SURV_ALERT_HIGH_SPEED_HAZARD = 6,
    BLOOM_SURV_ALERT_LOOMING_APPROACH = 7
} BloomSurvAlertKind;

typedef enum {
    BLOOM_SURV_ALERT_BIT_INTRUSION = (1u << 0u),
    BLOOM_SURV_ALERT_BIT_TRIPWIRE_IN = (1u << 1u),
    BLOOM_SURV_ALERT_BIT_TRIPWIRE_OUT = (1u << 2u),
    BLOOM_SURV_ALERT_BIT_LOITERING = (1u << 3u),
    BLOOM_SURV_ALERT_BIT_ABANDONED = (1u << 4u),
    BLOOM_SURV_ALERT_BIT_HIGH_SPEED = (1u << 5u),
    BLOOM_SURV_ALERT_BIT_LOOMING = (1u << 6u)
} BloomSurvAlertBit;

typedef struct {
    float   x0, y0, x1, y1; /**< Normalized [0..1] ROI bounds. */
    uint8_t kind;           /**< 0=restricted perimeter, 1=drop-zone/hazard. */
    uint8_t _pad[3];
} BloomSurvZone;

typedef struct {
    float    x0, y0, x1, y1; /**< Directed segment [0..1]; left-to-right cross = IN. */
    uint32_t count_in;
    uint32_t count_out;
} BloomSurvTripwire;

typedef struct {
    bool     active;
    bool     occluded;      /**< True when coasting via B4_BOT prediction across brief dropout. */
    bool     confirmed;     /**< True once hits >= min_confirm_hits (suppresses 1-frame noise). */
    uint8_t  _pad[1];
    uint32_t track_id;
    uint32_t age_frames;
    uint32_t hits;
    uint32_t missed_frames;
    uint32_t dwell_frames;
    uint32_t low_speed_frames;
    float    cx, cy;        /**< Normalized centroid [0..1]. */
    float    prev_cx, prev_cy;
    float    vx, vy;        /**< Normalized velocity (units/frame). */
    float    w, h;          /**< Normalized bounding-box size [0..1]. */
    float    area;          /**< Normalized box/blob area [0..1]. */
    float    area_rate;     /**< Smoothed area change per frame. */
    float    trail_x[BLOOM_SURV_TRAIL_LEN];
    float    trail_y[BLOOM_SURV_TRAIL_LEN];
    uint32_t trail_len;
    uint32_t alert_mask;
} BloomSurvTrack;

typedef struct {
    uint32_t           frame_idx;
    uint32_t           track_id;
    uint32_t           obj_idx;
    BloomSurvAlertKind kind;
    float              x, y;
    float              speed;
} BloomSurvAlert;

typedef struct {
    float             fps;
    float             bg_alpha;
    float             fg_thresh;
    float             loiter_sec;
    float             abandon_sec;
    float             speed_hazard_thresh; /**< Normalized units/sec threshold. */
    uint32_t          max_coast_frames;
    uint32_t          min_blob_pixels;     /**< Minimum pixels on 160x120 grid. */
    uint32_t          min_confirm_hits;    /**< Hits before confirming track (0 -> 3). */
    uint32_t          num_zones;
    BloomSurvZone     zones[BLOOM_SURV_MAX_ZONES];
    uint32_t          num_tripwires;
    BloomSurvTripwire tripwires[BLOOM_SURV_MAX_TRIPWIRES];
} BloomSurvConfig;

typedef struct {
    BloomSurvConfig cfg;
    uint32_t        frame_idx;
    uint32_t        next_track_id;
    uint32_t        active_tracks;
    uint32_t        total_in;
    uint32_t        total_out;
    uint32_t        total_alerts;
    uint32_t        global_alert_mask;
    uint32_t        num_alerts;
    BloomSurvAlert  alerts[BLOOM_SURV_MAX_ALERTS];
    BloomSurvTrack  tracks[BLOOM_SURV_MAX_TRACKS];
    uint32_t        rng_state;
    uint8_t         bg_samples[BLOOM_SURV_VIBE_SAMPLES]; /**< K=8 YCbCr samples per cell. */
    uint8_t         luma_cur[BLOOM_SURV_GRID_PIX];
    uint8_t         cb_cur[BLOOM_SURV_GRID_PIX];
    uint8_t         cr_cur[BLOOM_SURV_GRID_PIX];
    uint8_t         cb_tmp[BLOOM_SURV_GRID_PIX];
    uint8_t         cr_tmp[BLOOM_SURV_GRID_PIX];
    uint8_t         fg_static_cnt[BLOOM_SURV_GRID_PIX];
    uint8_t         fg_mask[BLOOM_SURV_GRID_PIX];
    uint8_t         fg_tmp[BLOOM_SURV_GRID_PIX];
    uint16_t        labels[BLOOM_SURV_GRID_PIX];
    uint16_t        bfs_q[BLOOM_SURV_GRID_PIX];
} BloomSurvState;

/** Initialize surveillance state with optional config (NULL uses safe defaults). */
void bloom_surv_init(BloomSurvState *st, const BloomSurvConfig *cfg);

/**
 * Process one RGBA8 video/camera frame: updates background model, extracts moving blobs,
 * updates multi-object Kalman tracks with occlusion coasting, evaluates perimeter/tripwire/
 * loitering/abandoned/looming alerts, and returns count of currently active tracks.
 */
uint32_t bloom_surv_step_rgba8(BloomSurvState *st, const uint8_t *rgba,
                               uint32_t width, uint32_t height);

/**
 * Draw tactical surveillance HUD directly onto RGBA8 buffer:
 *   - Restricted perimeter zones (yellow/red boxes) & directed tripwires
 *   - Active target boxes (cyan=track, amber=coasting/B4_BOT, red=alert), trails & velocity vectors
 *   - Top-left activity telemetry & alert bar
 */
void bloom_surv_draw_hud_rgba8(const BloomSurvState *st, uint8_t *rgba,
                               uint32_t width, uint32_t height);

const char *bloom_surv_alert_str(BloomSurvAlertKind kind);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_SURVEIL_H */
