#ifndef BLOOM_ANALYZE_H
#define BLOOM_ANALYZE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BLOOM_ENV_SKY_OPEN = 0,
    BLOOM_ENV_URBAN_FACADE = 1,
    BLOOM_ENV_GROUND_SURFACE = 2,
    BLOOM_ENV_ROAD_CORRIDOR = 3,
    BLOOM_ENV_INDOOR_STATIC = 4
} BloomEnvKind;

typedef enum {
    BLOOM_BEHAVIOR_STATIC_PERCHED = 0,
    BLOOM_BEHAVIOR_FREE_FALL = 1,
    BLOOM_BEHAVIOR_CRUISING_MOTION = 2,
    BLOOM_BEHAVIOR_APPROACHING_HAZARD = 3,
    BLOOM_BEHAVIOR_IMPACT_COLLISION = 4,
    BLOOM_BEHAVIOR_REST_ON_GROUND = 5
} BloomBehaviorKind;

typedef enum {
    BLOOM_POLICY_PROCEED = 0,
    BLOOM_POLICY_MONITOR_ELEVATED = 1,
    BLOOM_POLICY_CLEAR_DROP_ZONE = 2,
    BLOOM_POLICY_DETOUR_AVOID_HAZARD = 3
} BloomPolicyAction;

typedef struct {
    const char *input_path;
    const char *out_json;
    const char *out_trace_json;
    const char *out_lean;
    const char *lean_module_name;
    uint32_t    max_frames;
    float       fps;
} BloomAnalyzeOpts;

typedef struct {
    uint32_t          frames_analyzed;
    uint32_t          env_mask;
    uint32_t          behavior_mask;
    uint32_t          policy_mask;
    BloomBehaviorKind dominant_hazard;
    BloomPolicyAction recommended_action;
    double            elapsed_ms;
} BloomAnalyzeStats;

/**
 * Analyze an arbitrary open-scene video (MP4/MOV) without 3D templates or neural weights:
 * separates camera ego-motion from salient actor dynamics, classifies per-frame environment
 * and behavior, derives reactive safety policies, and emits JSON / video_trace / Lean 4 certs.
 */
bool bloom_analyze_video(const BloomAnalyzeOpts *opts, BloomAnalyzeStats *out_stats);

const char *bloom_env_kind_str(BloomEnvKind e);
const char *bloom_behavior_kind_str(BloomBehaviorKind b);
const char *bloom_policy_action_str(BloomPolicyAction p);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_ANALYZE_H */
