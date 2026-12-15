#ifndef BLOOM_SPACETIME4D_H
#define BLOOM_SPACETIME4D_H

#include "bloom_surveil.h"
#include "bloom_flow_track.h"
#include "bloom_stereo.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Pure-C17 4D Spacetime Surveillance Manifold Visualizer ((x, y, z, t)).
 *
 * Bridges deterministic multi-object tracking (`bloom_surveil`) into a
 * 4D world-tube manifold with:
 *   - Monocular/metric depth lifting z from box scale or disparity
 *   - Oblique 4D hyperplane slicing (n . p = d) across space AND time simultaneously
 *   - 4D Closest Point of Approach (CPA) spatiotemporal convergence detection
 *   - Freestanding-safe RGBA8 3D-projected tactical renderer + PiP live HUD
 *
 * Zero heap allocation, zero external coupling, stack <= 8192 B, wasm32-safe.
 */

#define BLOOM_ST4_MAX_SAMPLES 4096u
#define BLOOM_ST4_MAX_FIBERS  16384u
#define BLOOM_ST4_MAX_SLICES  12u
#define BLOOM_ST4_SLICE_DIM   64u
#define BLOOM_ST4_MAX_HITS    64u
#define BLOOM_ST4_MAX_CPA     32u

typedef struct {
    float    x;
    float    y;
    float    t;
    float    speed;
    uint32_t fiber_id;
    uint8_t  luma;
    uint8_t  _pad[3];
} BloomSt4FiberNode;

typedef struct {
    float   t;
    uint8_t edge[BLOOM_ST4_SLICE_DIM * BLOOM_ST4_SLICE_DIM];
} BloomSt4FoliationSlice;

typedef struct {
    float    x;          /**< Normalized image/world X [0..1]. */
    float    y;          /**< Normalized image/world Y [0..1] (0=top, 1=bottom). */
    float    z;          /**< Normalized relative depth [0..1] (0=near, 1=far). */
    float    z_m;        /**< Metric stereo depth in meters (0.0 when monocular-only). */
    float    t;          /**< Normalized timestamp [0..1]. */
    uint32_t track_id;
    uint32_t alert_mask;
    uint8_t  occluded;
    uint8_t  _pad[3];
} BloomSt4Sample;

/** Normalized 4D hyperplane n0*x + n1*y + n2*z + n3*t = d. */
typedef struct {
    float n[4];
    float d;
} BloomSt4Hyperplane;

typedef struct {
    float    x, y, z, t;
    float    dist4;
    uint32_t track_a;
    uint32_t track_b;
} BloomSt4CpaEvent;

typedef struct {
    float          zone_x0, zone_y0, zone_x1, zone_y1;
    bool           has_zone;
    uint8_t        _pad[3];
    float          trip_x0, trip_y0, trip_x1, trip_y1;
    bool           has_tripwire;
    uint8_t        _pad2[3];
    uint32_t               num_samples;
    BloomSt4Sample         samples[BLOOM_ST4_MAX_SAMPLES];
    uint32_t               num_fibers;
    BloomSt4FiberNode      fibers[BLOOM_ST4_MAX_FIBERS];
    uint32_t               num_slices;
    BloomSt4FoliationSlice slices[BLOOM_ST4_MAX_SLICES];
    uint32_t               num_cpa;
    BloomSt4CpaEvent       cpa[BLOOM_ST4_MAX_CPA];
} BloomSt4Volume;

/** Initialize an empty caller-supplied 4D spacetime volume. */
void bloom_st4_init(BloomSt4Volume *vol);

/** Configure optional restricted zone & tripwire geometry for 4D extrusion. */
void bloom_st4_set_overlay(BloomSt4Volume *vol,
                           bool has_zone, float zx0, float zy0, float zx1, float zy1,
                           bool has_trip, float tx0, float ty0, float tx1, float ty1);

/** Lift normalized bounding box height/area to monotonic relative depth z in [0..1]. */
float bloom_st4_estimate_z(float box_w, float box_h);

/** Push one surveillance frame of active/coasting tracks into the 4D volume. */
uint32_t bloom_st4_push_surv_frame(BloomSt4Volume *vol, const BloomSurvState *surv,
                                   float t_norm);

/**
 * Push one surveillance frame fused with live Stereo SGM metric depth (`sgm->depth_m`),
 * sampling median valid depth inside the central 60% of each bounding box.
 */
uint32_t bloom_st4_push_surv_stereo_frame(BloomSt4Volume *vol,
                                          const BloomSurvState *surv,
                                          const BloomStereoState *sgm,
                                          float max_depth_m, float t_norm);

/** Push dense KLT corner trajectories from a frame as 4D worldline fibers. */
uint32_t bloom_st4_push_klt_frame(BloomSt4Volume *vol, const BloomKltState *klt,
                                  const uint8_t *rgba, uint32_t width, uint32_t height,
                                  float t_norm);

/** Capture a 64x64 high-gradient edge foliation slice at normalized timestamp `t_norm`. */
bool bloom_st4_push_foliation_slice(BloomSt4Volume *vol, const uint8_t *rgba,
                                    uint32_t width, uint32_t height, float t_norm);

/** Normalize a 4D hyperplane normal & construct an oblique spacetime slice at time t. */
void bloom_st4_make_oblique_slice(float tilt_x, float tilt_y, float t_center,
                                  BloomSt4Hyperplane *out_hp);

/** Compute exact linear intersections of world-tube segments with hyperplane n.p = d. */
uint32_t bloom_st4_slice_intersections(const BloomSt4Volume *vol,
                                       const BloomSt4Hyperplane *hp,
                                       BloomSt4Sample *out_hits,
                                       uint32_t max_hits);

/** Detect spatiotemporal Closest-Point-of-Approach convergence events between distinct tracks. */
uint32_t bloom_st4_detect_cpa(BloomSt4Volume *vol, float dist_thresh, float time_window);

/**
 * Render the 4D spacetime world-tube manifold, extruded alert zone, oblique
 * hyperplane slice + intersection crosshairs, CPA beacons, and optional PiP
 * surveillance HUD frame into a caller-supplied RGBA8 buffer.
 */
bool bloom_st4_render_rgba8(const BloomSt4Volume *vol,
                            const BloomSt4Hyperplane *hp,
                            float cam_yaw, float cam_pitch,
                            float current_t,
                            const uint8_t *pip_rgba, uint32_t pip_w, uint32_t pip_h,
                            uint8_t *out_rgba, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_SPACETIME4D_H */
