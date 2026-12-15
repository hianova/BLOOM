#ifndef BLOOM_STEREO_H
#define BLOOM_STEREO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Deterministic Stereo SGM Depth, Lens Undistortion & 2.5D Obstacle Occupancy Grid.
 *
 * Pure C17, freestanding wasm32-safe (0 malloc/free, 0 stdio, 0 external coupling):
 *   - Brown-Conrady radial (k1, k2, k3) & tangential (p1, p2) lens undistortion
 *     with bilinear interpolation
 *   - 5x5 Census Transform + Hamming matching cost + 8-path Semi-Global Matching (SGM)
 *     with left-right consistency check, 3x3 valid-neighbor median filter, and
 *     quadratic sub-pixel disparity refinement
 *   - 2.5D Free-Space / Obstacle Occupancy Grid projection + nearest-obstacle distance
 *     & safe-corridor steering output
 */

#define BLOOM_STEREO_MAX_W     480u
#define BLOOM_STEREO_MAX_H     384u
#define BLOOM_STEREO_MAX_PIX   (BLOOM_STEREO_MAX_W * BLOOM_STEREO_MAX_H)
#define BLOOM_STEREO_MAX_DISP  64u

#define BLOOM_STEREO_GRID_W    64u
#define BLOOM_STEREO_GRID_H    64u
#define BLOOM_STEREO_GRID_PIX  (BLOOM_STEREO_GRID_W * BLOOM_STEREO_GRID_H)

typedef enum {
    BLOOM_GRID_UNKNOWN  = 0u,
    BLOOM_GRID_FREE     = 1u,
    BLOOM_GRID_OCCUPIED = 2u
} BloomGridCellState;

typedef struct {
    float fx; /**< Horizontal focal length (px). */
    float fy; /**< Vertical focal length (px). */
    float cx; /**< Principal point X (px). */
    float cy; /**< Principal point Y (px). */
    float k1; /**< Radial distortion coefficient k1. */
    float k2; /**< Radial distortion coefficient k2. */
    float k3; /**< Radial distortion coefficient k3. */
    float p1; /**< Tangential distortion coefficient p1. */
    float p2; /**< Tangential distortion coefficient p2. */
} BloomCamIntrinsics;

typedef struct {
    float    fx;              /**< Rectified horizontal focal length (px at input resolution). */
    float    fy;              /**< Rectified vertical focal length (px at input resolution). */
    float    cx;              /**< Rectified principal point X (px; <=0 defaults to 0.5*width). */
    float    cy;              /**< Rectified principal point Y (px; <=0 defaults to 0.5*height). */
    float    baseline_m;      /**< Stereo baseline in meters (default 0.12). */
    uint32_t max_disparity;   /**< Disparity range [4..BLOOM_STEREO_MAX_DISP] (default 48). */
    uint32_t sgm_p1;          /**< SGM small disparity-change penalty (default 8). */
    uint32_t sgm_p2;          /**< SGM large disparity-jump penalty (default 32). */
    float    lr_max_diff;     /**< Left-right consistency max disparity delta in px (default 1.5). */
    float    min_disparity;   /**< Minimum valid disparity in px (default 0.5). */
    bool     subpixel_enable; /**< Enable quadratic sub-pixel refinement (default true). */
    uint8_t  _pad[3];
} BloomStereoConfig;

typedef struct {
    BloomStereoConfig cfg;
    uint32_t          work_w;
    uint32_t          work_h;
    uint32_t          active_disp;
    uint32_t          valid_pixels;
    uint32_t          invalid_pixels;
    float             work_fx;
    float             work_fy;
    float             work_cx;
    float             work_cy;
    float             min_depth_m;
    float             mean_depth_m;
    float             disp_map[BLOOM_STEREO_MAX_PIX]; /**< Disparity in input px (<0 = invalid). */
    float             depth_m[BLOOM_STEREO_MAX_PIX];  /**< Metric depth in meters (0 = invalid). */
    /* Caller-allocated working buffers (zero heap allocation in step loops). */
    uint8_t           gray_l[BLOOM_STEREO_MAX_PIX];
    uint8_t           gray_r[BLOOM_STEREO_MAX_PIX];
    uint32_t          census_l[BLOOM_STEREO_MAX_PIX];
    uint32_t          census_r[BLOOM_STEREO_MAX_PIX];
    uint8_t           cost[BLOOM_STEREO_MAX_PIX * BLOOM_STEREO_MAX_DISP];
    uint16_t          agg[BLOOM_STEREO_MAX_PIX * BLOOM_STEREO_MAX_DISP];
    uint16_t          dp_row[BLOOM_STEREO_MAX_W * BLOOM_STEREO_MAX_DISP];
    float             disp_r[BLOOM_STEREO_MAX_PIX];
} BloomStereoState;

typedef struct {
    float    fx;                    /**< Depth-map horizontal focal length (px; <=0 uses 0.85*w). */
    float    fy;                    /**< Depth-map vertical focal length (px; <=0 uses 0.85*w). */
    float    cx;                    /**< Principal point X (px; <=0 uses 0.5*w). */
    float    cy;                    /**< Principal point Y (px; <=0 uses 0.5*h). */
    float    cam_height_m;          /**< Camera mounting height above ground plane (m, default 0.5). */
    float    cam_pitch_rad;         /**< Downward camera pitch angle (rad, default 0.0). */
    float    cell_size_m;           /**< Grid cell edge size (m, default 0.1). */
    float    min_range_m;           /**< Minimum valid depth range (m, default 0.2). */
    float    max_range_m;           /**< Maximum valid depth range (m, default 6.4). */
    float    obstacle_min_height_m; /**< Min height above ground for obstacle (m, default 0.15). */
    float    obstacle_max_height_m; /**< Max height above ground for obstacle (m, default 2.2). */
    float    robot_radius_m;        /**< Half-width clearance for safe corridor (m, default 0.35). */
    float    max_steer_rad;         /**< Max steering angle magnitude (rad, default 0.785398). */
    float    stop_dist_m;           /**< Corridor clear distance below this is blocked (default 0.8). */
    uint32_t min_cell_hits;         /**< Minimum obstacle hits per cell to mark OCCUPIED (default 2). */
} BloomStereoGridConfig;

typedef struct {
    bool     has_obstacle;
    bool     corridor_blocked;
    uint8_t  _pad[2];
    float    nearest_obstacle_m;   /**< Euclidean distance to nearest occupied cell (m). */
    float    nearest_obstacle_x_m; /**< Lateral X of nearest occupied cell (m, +right). */
    float    nearest_obstacle_z_m; /**< Forward Z of nearest occupied cell (m). */
    float    corridor_clear_m;     /**< Clear distance along selected safe corridor (m). */
    float    steer_angle_rad;      /**< Recommended steering angle (rad, <0 left, >0 right). */
    float    steer_norm;           /**< Normalized steering [-1..+1]. */
    uint32_t occupied_cells;
    uint32_t free_cells;
} BloomStereoNavOutput;

typedef struct {
    BloomStereoGridConfig cfg;
    uint8_t               cells[BLOOM_STEREO_GRID_PIX];        /**< BloomGridCellState per cell. */
    uint16_t              obs_hits[BLOOM_STEREO_GRID_PIX];     /**< Obstacle point counts. */
    uint16_t              gnd_hits[BLOOM_STEREO_GRID_PIX];     /**< Ground/free point counts. */
    float                 max_height_m[BLOOM_STEREO_GRID_PIX]; /**< 2.5D max height above ground. */
    BloomStereoNavOutput  nav;
} BloomStereoGrid;

/**
 * Undistort an RGBA8 image using Brown-Conrady radial/tangential distortion
 * with bilinear interpolation. If dst_cam is NULL, src_cam pinhole intrinsics
 * (fx, fy, cx, cy) are used for the undistorted output view.
 * Out-of-bounds pixels are written as opaque black (0, 0, 0, 255).
 * Returns false on invalid pointers, dimensions, or focal lengths.
 */
bool bloom_cam_undistort_rgba8(const uint8_t *src_rgba, uint8_t *dst_rgba,
                               uint32_t width, uint32_t height,
                               const BloomCamIntrinsics *src_cam,
                               const BloomCamIntrinsics *dst_cam);

/** Initialize stereo SGM state with optional config (NULL uses safe defaults). */
void bloom_stereo_init(BloomStereoState *st, const BloomStereoConfig *cfg);

/**
 * Compute deterministic 5x5 Census + Hamming + 8-path SGM disparity & metric depth
 * (with left-right consistency check and 3x3 valid-neighbor median filter)
 * from a rectified RGBA8 stereo pair.
 * If width > BLOOM_STEREO_MAX_W or height > BLOOM_STEREO_MAX_H, inputs are
 * downsampled cleanly into st->work_w x st->work_h and disparity is scaled back
 * to input pixel units. Returns false on invalid pointers or dimensions.
 */
bool bloom_stereo_sgm_step(BloomStereoState *st,
                           const uint8_t *left_rgba, const uint8_t *right_rgba,
                           uint32_t width, uint32_t height);

/** Initialize 2.5D occupancy grid state with optional config (NULL uses safe defaults). */
void bloom_stereo_grid_init(BloomStereoGrid *grid, const BloomStereoGridConfig *cfg);

/**
 * Project a metric depth map (meters, <=0 invalid) into a 2.5D top-down
 * free-space / obstacle occupancy grid, compute nearest-obstacle distance,
 * and evaluate safe-corridor steering. out_nav may be NULL (also stored in grid->nav).
 */
bool bloom_stereo_occupancy_grid(BloomStereoGrid *grid,
                                 const float *depth_m,
                                 uint32_t width, uint32_t height,
                                 BloomStereoNavOutput *out_nav);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_STEREO_H */
