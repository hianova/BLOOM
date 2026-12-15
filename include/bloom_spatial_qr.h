#ifndef BLOOM_SPATIAL_QR_H
#define BLOOM_SPATIAL_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define BLOOM_SQR_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define BLOOM_SQR_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/**
 * Spatial-QR SQR1 constants.
 *
 * Matrix layout (16x16 active grid, row-major, 0 = white, 1 = black):
 *  - TL (0..2, 0..2), TR (0..2, 13..15), BL (13..15, 0..2): 3x3 finder rings
 *    with 1-cell white separator inside the tag.
 *  - BR (14..15, 14..15): 2x2 solid alignment/orientation marker with 1-cell
 *    white separator.
 *  - Remaining 199 cells: 192 bits (24 bytes) of RS(24,16) codeword + 7 fixed
 *    alternating sync/format bits.
 *  - Rendered RGBA8 adds a 1-module white quiet zone around all 4 sides, giving
 *    an 18x18 module image (BLOOM_SQR_RENDER_DIM * module_px square).
 */
#define BLOOM_SQR_MAGIC_VER      0x51u
#define BLOOM_SQR_MATRIX_DIM     16u
#define BLOOM_SQR_MATRIX_CELLS   256u
#define BLOOM_SQR_QUIET_DIM      1u
#define BLOOM_SQR_RENDER_DIM     18u
#define BLOOM_SQR_RS_N           24u
#define BLOOM_SQR_RS_K           16u
#define BLOOM_SQR_RS_PARITY      8u
#define BLOOM_SQR_MAX_DETECTIONS 8u

/** Packed 16-byte SQR1 payload (little-endian, zero implicit padding). */
typedef struct {
    uint8_t  magic_ver;        /**< Must be BLOOM_SQR_MAGIC_VER (0x51). */
    uint8_t  env_policy;       /**< Low nibble: env_kind (0..15); high nibble: policy_action (0..15). */
    uint16_t tag_id;           /**< Spatial tag identifier. */
    uint16_t phys_size_mm;     /**< Physical side length of 16x16 active matrix in mm. */
    uint16_t affordance_flags; /**< Spatial affordance bitmask. */
    uint16_t bbox_half_mm[3];  /**< Wireframe half-extents (hx, hy, hz) in mm. */
    uint16_t crc16;            /**< CRC-16/CCITT-FALSE over bytes [0..13]; auto-filled on encode. */
} BloomSpatialQrPayload;

BLOOM_SQR_STATIC_ASSERT(sizeof(BloomSpatialQrPayload) == 16,
                        "BloomSpatialQrPayload must be exactly 16 bytes");

/**
 * Decoded Spatial-QR tag + 6-DoF pose in right-handed camera coordinates:
 *   +X right, +Y down, +Z forward (optical axis).
 * Tag local frame: center at (0,0,0), +X right across tag, +Y down across tag,
 * +Z pointing into the tag (away from camera when facing straight on).
 * Quaternion layout: [x, y, z, w] (identity [0, 0, 0, 1]).
 */
typedef struct {
    bool                  found;
    uint8_t               ecc_errors_corrected;
    uint8_t               _pad[2];
    BloomSpatialQrPayload payload;
    float                 pos_m[3];
    float                 quat[4];
    float                 euler_ypr[3];
    float                 corners_px[8]; /**< TL(x,y), TR(x,y), BR(x,y), BL(x,y). */
    float                 reproj_err_px;
} BloomSpatialQrDetection;

BLOOM_SQR_STATIC_ASSERT(sizeof(BloomSpatialQrDetection) == 96,
                        "BloomSpatialQrDetection must be 96 bytes");

/** Camera intrinsics and detection limits. Zero fields use safe defaults. */
typedef struct {
    float    fx;
    float    fy;
    float    cx;
    float    cy;
    uint32_t max_detections;
} BloomSpatialQrDetectOpts;

static inline uint8_t bloom_sqr_pack_env_policy(uint8_t env_kind, uint8_t policy_action) {
    return (uint8_t)(((uint32_t)(env_kind & 0x0Fu)) |
                     (((uint32_t)(policy_action & 0x0Fu)) << 4u));
}

static inline uint8_t bloom_sqr_env_kind(const BloomSpatialQrPayload *p) {
    return p ? (uint8_t)(p->env_policy & 0x0Fu) : 0u;
}

static inline uint8_t bloom_sqr_policy_action(const BloomSpatialQrPayload *p) {
    return p ? (uint8_t)((p->env_policy >> 4u) & 0x0Fu) : 0u;
}

/** Compute CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF). */
uint16_t bloom_sqr_crc16(const uint8_t *data, size_t len);

/**
 * Encode a 16-byte payload into a 16x16 binary module matrix (0 = white, 1 = black).
 * Automatically sets magic_ver if 0 and computes crc16 over bytes [0..13].
 */
bool bloom_sqr_encode(const BloomSpatialQrPayload *p, uint8_t out_matrix[256]);

/**
 * Render a 16x16 module matrix to RGBA8 with a 1-module white quiet zone on all sides.
 * Output dimensions: (18 * module_px) x (18 * module_px).
 * out_stride_px is the row stride in pixels (0 defaults to 18 * module_px).
 */
void bloom_sqr_render_rgba8(const uint8_t matrix[256], uint32_t module_px,
                            uint8_t *out_rgba, uint32_t out_stride_px);

/**
 * Detect, RS(24,16)-decode, and 6-DoF localize SQR1 tags in an RGBA8 image.
 * Freestanding & allocation-free (uses bounded stack/static scratch).
 */
bool bloom_sqr_detect_and_decode(const uint8_t *rgba, uint32_t width, uint32_t height,
                                 const BloomSpatialQrDetectOpts *opts,
                                 BloomSpatialQrDetection *out_det, uint32_t max_det,
                                 uint32_t *out_count);

/**
 * Draw crisp 3D wireframe bounding box + RGB XYZ pose axes onto an RGBA8 image.
 */
void bloom_sqr_draw_ar_overlay_rgba8(uint8_t *rgba, uint32_t width, uint32_t height,
                                     const BloomSpatialQrDetectOpts *opts,
                                     const BloomSpatialQrDetection *det);

/* ============================================================================
 * Temporal SE(3) Tracker, B4_BOT Occlusion Coasting & Multi-Tag Rigidity Check
 * ============================================================================ */

#define BLOOM_SQR_MAX_RIGID_PAIRS 16u

typedef struct {
    bool                    active;
    bool                    occluded; /**< B4_BOT coasting when briefly occluded. */
    uint8_t                 _pad[2];
    uint32_t                tag_id;
    uint32_t                hits;
    uint32_t                missed_frames;
    BloomSpatialQrDetection det;
} BloomSqrTrackSlot;

typedef struct {
    bool     used;
    uint8_t  _pad[3];
    uint32_t tag_a;
    uint32_t tag_b;
    float    ref_dist_m;
} BloomSqrRigidPair;

typedef struct {
    float             pos_alpha;
    float             rot_alpha;
    uint32_t          max_coast_frames;
    uint32_t          active_count;
    bool              rigidity_tamper; /**< Sheaf H^1 check: relative tag geometry altered. */
    uint8_t           _pad[3];
    uint32_t          tamper_tag_a;
    uint32_t          tamper_tag_b;
    float             tamper_delta_m;
    BloomSqrTrackSlot slots[BLOOM_SQR_MAX_DETECTIONS];
    BloomSqrRigidPair rigid_pairs[BLOOM_SQR_MAX_RIGID_PAIRS];
} BloomSqrTracker;

/** Initialize SE(3) temporal smoother + B4_BOT occlusion coaster + rigid tamper detector. */
void bloom_sqr_tracker_init(BloomSqrTracker *tr, float pos_alpha, float rot_alpha,
                            uint32_t max_coast_frames);

/** Update smoothed SE(3) tracks from current frame detections; returns active tracks count. */
uint32_t bloom_sqr_tracker_update(BloomSqrTracker *tr, const BloomSpatialQrDetection *raw_dets,
                                  uint32_t raw_count, BloomSpatialQrDetection *out_dets,
                                  uint32_t max_out);

/** Estimate focal length (px) from a single frontal tag observation at known_dist_m. */
float bloom_sqr_calibrate_focal(const BloomSpatialQrDetection *det, float known_dist_m);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_SPATIAL_QR_H */
