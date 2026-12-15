#ifndef BLOOM_AOI_H
#define BLOOM_AOI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Deterministic Industrial AOI Sub-Pixel Metrology & Inspection Module.
 *
 * Pure C17, freestanding wasm32-safe (0 malloc/free, 0 stdio, 0 external coupling,
 * stack frames <= 8192 B using caller-supplied scratch structs):
 *   1. Sub-pixel 1D/2D Caliper Edge Detector (Gaussian derivative + 3-point parabolic fit)
 *   2. Deterministic RANSAC Sub-Pixel Line & Circle Metrology with Tolerance Pass/Fail
 *   3. Coarse-to-Fine Pyramid Gradient-Orientation / ZNCC Shape Template Matching
 *   4. Golden-Reference Rigid Alignment + Residual Defect Map & Span-UF Bounding Boxes
 */

#define BLOOM_AOI_MAX_DIM                8192u
#define BLOOM_AOI_MAX_CALIPER_SAMPLES    4096u
#define BLOOM_AOI_MAX_CALIPER_EDGES      64u
#define BLOOM_AOI_RANSAC_MAX_INLIER_MASK 8192u

#define BLOOM_AOI_MATCH_MAX_TMPL_DIM     512u
#define BLOOM_AOI_MATCH_MAX_TMPL_PIX     (BLOOM_AOI_MATCH_MAX_TMPL_DIM * BLOOM_AOI_MATCH_MAX_TMPL_DIM)
#define BLOOM_AOI_MATCH_PYR_L1_MAX_PIX   (512u * 512u)
#define BLOOM_AOI_MATCH_PYR_L2_MAX_PIX   (256u * 256u)
#define BLOOM_AOI_MATCH_PYR_L3_MAX_PIX   (128u * 128u)
#define BLOOM_AOI_MATCH_MAX_TMPL_EDGES   1024u
#define BLOOM_AOI_MAX_MATCHES            8u

#define BLOOM_AOI_GOLDEN_PYR_L1_MAX_PIX  (512u * 512u)
#define BLOOM_AOI_GOLDEN_PYR_L2_MAX_PIX  (256u * 256u)
#define BLOOM_AOI_GOLDEN_PYR_L3_MAX_PIX  (128u * 128u)
#define BLOOM_AOI_MAX_ROW_SPANS          1024u
#define BLOOM_AOI_MAX_DEFECT_LABELS      1024u
#define BLOOM_AOI_MAX_DEFECTS            64u

typedef struct {
    float x;
    float y;
} BloomAoiPoint2f;

typedef enum {
    BLOOM_AOI_POLARITY_ANY     = 0,
    BLOOM_AOI_POLARITY_RISING  = 1, /**< Dark-to-bright along caliper direction. */
    BLOOM_AOI_POLARITY_FALLING = 2  /**< Bright-to-dark along caliper direction. */
} BloomAoiPolarity;

typedef enum {
    BLOOM_AOI_TOL_OK            = 0u,
    BLOOM_AOI_TOL_FAIL_FIT      = (1u << 0u),
    BLOOM_AOI_TOL_FAIL_RMS      = (1u << 1u),
    BLOOM_AOI_TOL_FAIL_MAX_ERR  = (1u << 2u),
    BLOOM_AOI_TOL_FAIL_INLIERS  = (1u << 3u),
    BLOOM_AOI_TOL_FAIL_ANGLE    = (1u << 4u),
    BLOOM_AOI_TOL_FAIL_OFFSET   = (1u << 5u),
    BLOOM_AOI_TOL_FAIL_RADIUS   = (1u << 6u),
    BLOOM_AOI_TOL_FAIL_CENTER   = (1u << 7u)
} BloomAoiTolFailBit;

typedef enum {
    BLOOM_AOI_MATCH_HYBRID      = 0, /**< Gradient-orientation + ZNCC combined verification. */
    BLOOM_AOI_MATCH_GRAD_ORIENT = 1, /**< Contrast-invariant gradient-orientation shape match. */
    BLOOM_AOI_MATCH_ZNCC        = 2  /**< Zero-mean normalized cross-correlation. */
} BloomAoiMatchMode;

/* ============================================================================
 * 1. Sub-Pixel 1D/2D Caliper Edge Detector
 * ============================================================================ */

typedef struct {
    float            x0;
    float            y0;
    float            x1;
    float            y1;
    float            rake_width;        /**< <= 1.0f for 1D scanline; > 1.0f for 2D rake projection. */
    float            sigma;             /**< Gaussian derivative sigma in px (0 -> 1.2f). */
    float            min_contrast;      /**< Minimum |response| in gray levels (0 -> 10.0f). */
    float            min_separation_px; /**< Minimum spacing between distinct edges (0 -> 2.0f). */
    float            sample_step_px;    /**< Sampling step along ray in px (0 -> 1.0f). */
    BloomAoiPolarity polarity;
} BloomAoiCaliperSpec;

typedef struct {
    float            s_px;     /**< Distance along caliper ray from (x0, y0) in pixels. */
    float            x;        /**< Sub-pixel image X coordinate. */
    float            y;        /**< Sub-pixel image Y coordinate. */
    float            strength; /**< Signed derivative response (positive = rising). */
    BloomAoiPolarity polarity; /**< Detected edge polarity (RISING or FALLING). */
} BloomAoiEdge;

typedef struct {
    float profile[BLOOM_AOI_MAX_CALIPER_SAMPLES];
    float response[BLOOM_AOI_MAX_CALIPER_SAMPLES];
    float kernel[32];
} BloomAoiCaliperScratch;

/**
 * Convert an RGBA8 image (width x height x 4) to 8-bit grayscale luma (BT.601).
 * Returns false on invalid dimensions (> BLOOM_AOI_MAX_DIM or 0) or NULL pointers.
 */
bool bloom_aoi_rgba8_to_gray(const uint8_t *rgba, uint32_t width, uint32_t height,
                             uint8_t *out_gray);

/**
 * Detect sub-pixel edges along a 1D scanline or 2D projected rake from (x0, y0) to (x1, y1).
 * Uses bilinear resampling, Gaussian derivative convolution, and 3-point parabolic peak fit.
 */
bool bloom_aoi_caliper_edges(const uint8_t *gray, uint32_t width, uint32_t height,
                             const BloomAoiCaliperSpec *spec,
                             BloomAoiCaliperScratch *scratch,
                             BloomAoiEdge *out_edges, uint32_t max_edges,
                             uint32_t *out_count);

/**
 * 2D Rectangular Rake Caliper: sweeps `num_lines` parallel calipers across a rectangle
 * centered along (x0, y0) -> (x1, y1) with total span `rake_span_px` perpendicular to the ray,
 * emitting the strongest edge (per line) as sub-pixel 2D points for RANSAC line fitting.
 */
bool bloom_aoi_caliper_rake(const uint8_t *gray, uint32_t width, uint32_t height,
                            const BloomAoiCaliperSpec *spec,
                            float rake_span_px, uint32_t num_lines,
                            BloomAoiCaliperScratch *scratch,
                            BloomAoiPoint2f *out_points, uint32_t max_points,
                            uint32_t *out_count);

/**
 * 2D Radial Spoke Caliper: sweeps `num_spokes` radial calipers around (cx, cy) from
 * `r_inner` to `r_outer` over [angle_start_rad, angle_end_rad], emitting the strongest edge
 * per spoke as sub-pixel 2D points for RANSAC circle fitting.
 */
bool bloom_aoi_caliper_radial(const uint8_t *gray, uint32_t width, uint32_t height,
                              float cx, float cy, float r_inner, float r_outer,
                              float angle_start_rad, float angle_end_rad,
                              uint32_t num_spokes,
                              const BloomAoiCaliperSpec *base_spec,
                              BloomAoiCaliperScratch *scratch,
                              BloomAoiPoint2f *out_points, uint32_t max_points,
                              uint32_t *out_count);

/* ============================================================================
 * 2. RANSAC Sub-Pixel Line & Circle Metrology Fitting
 * ============================================================================ */

typedef struct {
    float    max_rms_err_px;    /**< > 0 enables RMS residual tolerance check. */
    float    max_point_err_px;  /**< > 0 enables max inlier residual tolerance check. */
    uint32_t min_inlier_count;  /**< > 0 enables minimum inlier count check. */
    float    min_inlier_ratio;  /**< > 0 enables minimum inlier ratio check [0..1]. */
    bool     check_angle;       /**< Enable undirected line orientation tolerance check. */
    uint8_t  _pad0[3];
    float    nominal_angle_rad; /**< Expected line angle in radians. */
    float    angle_tol_rad;     /**< Maximum allowed angular deviation in radians. */
    bool     check_offset;      /**< Enable perpendicular distance from reference point check. */
    uint8_t  _pad1[3];
    float    ref_x;
    float    ref_y;
    float    nominal_offset_px;
    float    offset_tol_px;
} BloomAoiLineTol;

typedef struct {
    uint32_t        max_iters;        /**< 0 defaults to 200. */
    float           inlier_thresh_px; /**< <= 0 defaults to 0.75f. */
    uint32_t        seed;             /**< 0 defaults to deterministic seed 0x9E3779B9u. */
    BloomAoiLineTol tol;
} BloomAoiLineFitOpts;

typedef struct {
    bool     valid;
    bool     passed;
    uint8_t  _pad[2];
    uint32_t fail_flags;   /**< Bitmask of BloomAoiTolFailBit. */
    float    a, b, c;      /**< Normalized line: a*x + b*y + c = 0, a^2 + b^2 = 1. */
    float    cx, cy;       /**< Inlier centroid. */
    float    x0, y0;       /**< Projected start endpoint of inliers. */
    float    x1, y1;       /**< Projected end endpoint of inliers. */
    float    angle_rad;    /**< Canonical undirected tangent angle in (-pi/2, pi/2]. */
    float    rms_err_px;
    float    max_err_px;
    float    inlier_ratio;
    uint32_t inlier_count;
    uint32_t total_points;
} BloomAoiLineFitResult;

typedef struct {
    float    max_rms_err_px;
    float    max_point_err_px;
    uint32_t min_inlier_count;
    float    min_inlier_ratio;
    float    nominal_radius_px; /**< Checked when radius_tol_px > 0. */
    float    radius_tol_px;
    float    nominal_cx;        /**< Checked when center_tol_px > 0. */
    float    nominal_cy;
    float    center_tol_px;
} BloomAoiCircleTol;

typedef struct {
    uint32_t          max_iters;        /**< 0 defaults to 300. */
    float             inlier_thresh_px; /**< <= 0 defaults to 0.75f. */
    float             min_radius_px;    /**< <= 0 defaults to 1.0f. */
    float             max_radius_px;    /**< <= 0 defaults to 1e6f. */
    uint32_t          seed;             /**< 0 defaults to deterministic seed 0x9E3779B9u. */
    BloomAoiCircleTol tol;
} BloomAoiCircleFitOpts;

typedef struct {
    bool     valid;
    bool     passed;
    uint8_t  _pad[2];
    uint32_t fail_flags; /**< Bitmask of BloomAoiTolFailBit. */
    float    cx;
    float    cy;
    float    radius;
    float    rms_err_px;
    float    max_err_px;
    float    inlier_ratio;
    uint32_t inlier_count;
    uint32_t total_points;
} BloomAoiCircleFitResult;

typedef struct {
    uint8_t inlier_mask[BLOOM_AOI_RANSAC_MAX_INLIER_MASK];
} BloomAoiRansacScratch;

/**
 * Deterministic RANSAC + Orthogonal Total-Least-Squares line fit with tolerance checks.
 * `scratch` may be NULL if the caller does not inspect `scratch->inlier_mask`.
 */
bool bloom_aoi_fit_line(const BloomAoiPoint2f *points, uint32_t num_points,
                        const BloomAoiLineFitOpts *opts,
                        BloomAoiRansacScratch *scratch,
                        BloomAoiLineFitResult *out_res);

/**
 * Deterministic RANSAC + Geometric Gauss-Newton circle fit with tolerance checks.
 * `scratch` may be NULL if the caller does not inspect `scratch->inlier_mask`.
 */
bool bloom_aoi_fit_circle(const BloomAoiPoint2f *points, uint32_t num_points,
                          const BloomAoiCircleFitOpts *opts,
                          BloomAoiRansacScratch *scratch,
                          BloomAoiCircleFitResult *out_res);

/* ============================================================================
 * 3. Coarse-to-Fine Pyramid Gradient-Orientation / ZNCC Template Matching
 * ============================================================================ */

typedef struct {
    float dx;   /**< Offset from template center X. */
    float dy;   /**< Offset from template center Y. */
    float gx_u; /**< Unit gradient X. */
    float gy_u; /**< Unit gradient Y. */
} BloomAoiGradSample;

typedef struct {
    BloomAoiMatchMode mode;
    float             min_score;         /**< Acceptance threshold in [0..1] (0 -> 0.55f). */
    float             grad_thresh;       /**< Template gradient threshold (0 -> 12.0f). */
    float             angle_min_rad;     /**< Search start angle (0 with max==0 -> no rotation). */
    float             angle_max_rad;     /**< Search end angle. */
    float             angle_step_rad;    /**< Optional coarse step (0 -> auto from template radius). */
    uint32_t          num_levels;        /**< Max pyramid levels 1..4 (0 -> 4). */
    uint32_t          max_matches;       /**< 1..BLOOM_AOI_MAX_MATCHES (0 -> 1). */
    bool              polarity_invariant;/**< If true, uses |dot(gT, gI)| for grad-orient mode. */
    uint8_t           _pad[3];
} BloomAoiMatchOpts;

typedef struct {
    float center_x;
    float center_y;
    float top_left_x;
    float top_left_y;
    float angle_rad;
    float score;
    float grad_score;
    float ncc_score;
} BloomAoiMatch;

typedef struct {
    bool          found;
    uint8_t       _pad[3];
    uint32_t      levels_used;
    uint32_t      num_matches;
    BloomAoiMatch best;
    BloomAoiMatch matches[BLOOM_AOI_MAX_MATCHES];
} BloomAoiMatchResult;

typedef struct {
    uint8_t            img_l1[BLOOM_AOI_MATCH_PYR_L1_MAX_PIX];
    uint8_t            img_l2[BLOOM_AOI_MATCH_PYR_L2_MAX_PIX];
    uint8_t            img_l3[BLOOM_AOI_MATCH_PYR_L3_MAX_PIX];
    uint8_t            tmpl_l0[BLOOM_AOI_MATCH_MAX_TMPL_PIX];
    uint8_t            tmpl_l1[BLOOM_AOI_MATCH_MAX_TMPL_PIX / 4u];
    uint8_t            tmpl_l2[BLOOM_AOI_MATCH_MAX_TMPL_PIX / 16u];
    uint8_t            tmpl_l3[BLOOM_AOI_MATCH_MAX_TMPL_PIX / 64u];
    float              coarse_gx[BLOOM_AOI_MATCH_PYR_L2_MAX_PIX];
    float              coarse_gy[BLOOM_AOI_MATCH_PYR_L2_MAX_PIX];
    BloomAoiGradSample tmpl_edges[4][BLOOM_AOI_MATCH_MAX_TMPL_EDGES];
    uint32_t           tmpl_edge_cnt[4];
    BloomAoiGradSample rot_edges[BLOOM_AOI_MATCH_MAX_TMPL_EDGES];
} BloomAoiMatchScratch;

/**
 * Coarse-to-fine pyramid shape template matching using gradient-orientation similarity
 * and/or ZNCC with sub-pixel parabolic peak refinement.
 */
bool bloom_aoi_match_template(const uint8_t *image, uint32_t img_w, uint32_t img_h,
                              const uint8_t *templ, uint32_t tmpl_w, uint32_t tmpl_h,
                              const BloomAoiMatchOpts *opts,
                              BloomAoiMatchScratch *scratch,
                              BloomAoiMatchResult *out_result);

/* ============================================================================
 * 4. Golden-Reference Alignment + Residual Defect Map & Defect Bounding Boxes
 * ============================================================================ */

typedef struct {
    bool     enable_alignment;          /**< Enable rigid + IRLS Lucas-Kanade alignment. */
    bool     normalize_illumination;    /**< Fit global gain & bias on aligned inliers. */
    bool     despeckle;                 /**< Suppress isolated 1-pixel noise in defect mask. */
    uint8_t  _pad;
    float    max_shift_px;              /**< Coarse search translation bound (0 -> 16.0f). */
    float    max_angle_rad;             /**< Coarse search rotation bound (0 -> 0.087266f). */
    float    defect_thresh;             /**< Residual threshold in gray levels (0 -> 25.0f). */
    float    edge_suppress_k;           /**< Edge-gradient slack factor (<= 0 disables; default 0.15f if < 0? use flag/default). */
    bool     use_edge_suppress;         /**< True applies edge_suppress_k * local_grad slack. */
    uint8_t  _pad2[3];
    uint32_t min_defect_pixels;         /**< Minimum component area in px (0 -> 4u). */
    uint32_t border_ignore_px;          /**< Margin ignored near image borders (0 -> 2u). */
    uint32_t max_allowed_defect_pixels; /**< Pass/fail budget (0 requires 0 defects). */
} BloomAoiGoldenOpts;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t area_px;
    float    cx;
    float    cy;
    float    mean_severity;
    float    max_severity;
} BloomAoiDefectBox;

typedef struct {
    bool              valid;
    bool              passed;
    uint8_t           _pad[2];
    float             align_dx;
    float             align_dy;
    float             align_angle_rad;
    float             illum_gain;
    float             illum_bias;
    float             mean_residual;
    float             max_residual;
    uint32_t          total_defect_pixels;
    uint32_t          num_defects;
    BloomAoiDefectBox defects[BLOOM_AOI_MAX_DEFECTS];
} BloomAoiGoldenResult;

typedef struct {
    uint16_t lx;
    uint16_t rx;
    uint16_t label;
    uint16_t _pad;
} BloomAoiSpan;

typedef struct {
    uint8_t      gold_l1[BLOOM_AOI_GOLDEN_PYR_L1_MAX_PIX];
    uint8_t      gold_l2[BLOOM_AOI_GOLDEN_PYR_L2_MAX_PIX];
    uint8_t      gold_l3[BLOOM_AOI_GOLDEN_PYR_L3_MAX_PIX];
    uint8_t      samp_l1[BLOOM_AOI_GOLDEN_PYR_L1_MAX_PIX];
    uint8_t      samp_l2[BLOOM_AOI_GOLDEN_PYR_L2_MAX_PIX];
    uint8_t      samp_l3[BLOOM_AOI_GOLDEN_PYR_L3_MAX_PIX];
    uint8_t      row_bin[3][BLOOM_AOI_MAX_DIM];
    uint8_t      row_res[BLOOM_AOI_MAX_DIM];
    BloomAoiSpan spans_a[BLOOM_AOI_MAX_ROW_SPANS];
    BloomAoiSpan spans_b[BLOOM_AOI_MAX_ROW_SPANS];
    uint16_t     uf_parent[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint16_t     bb_min_x[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint16_t     bb_min_y[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint16_t     bb_max_x[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint16_t     bb_max_y[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint32_t     comp_area[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint32_t     comp_sum_sev[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint8_t      comp_max_sev[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint64_t     comp_sum_x[BLOOM_AOI_MAX_DEFECT_LABELS];
    uint64_t     comp_sum_y[BLOOM_AOI_MAX_DEFECT_LABELS];
} BloomAoiGoldenScratch;

/**
 * Initialize default Golden-Reference inspection options.
 */
void bloom_aoi_golden_default_opts(BloomAoiGoldenOpts *opts);

/**
 * Align `sample` to `golden` (if enabled), compute edge-aware residual defect map
 * (written to `out_residual` if non-NULL), and extract 8-connected defect bounding boxes.
 */
bool bloom_aoi_golden_diff(const uint8_t *golden, const uint8_t *sample,
                           uint32_t width, uint32_t height,
                           const BloomAoiGoldenOpts *opts,
                           BloomAoiGoldenScratch *scratch,
                           uint8_t *out_residual,
                           BloomAoiGoldenResult *out_result);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_AOI_H */
