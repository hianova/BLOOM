#ifndef BLOOM_SCRIPT_H
#define BLOOM_SCRIPT_H

#include "bloom_sdk.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t    width;
    uint32_t    height;
    uint32_t    frames;
    uint32_t    fps;
    const char *out_ppm;
    const char *out_mp4;
    const char *out_grounded_json;
    const char *out_wav;
    const char *out_png;
    const char *view;
} BloomScriptRenderOpts;

typedef struct {
    uint32_t frames_rendered;
    uint32_t first_checksum;
    uint32_t last_checksum;
    double   mean_gpu_ms;
    bool     shadow_active;
    bool     postfx_active;
    uint32_t audio_events;
    float    audio_peak_rms;
    uint32_t visible_entities;
    uint32_t occluded_ui_count;
} BloomScriptRenderStats;

bool bloom_script_render_file(const char *json_path, const BloomScriptRenderOpts *opts,
                              BloomScriptRenderStats *out_stats);

bool bloom_script_lint_file(const char *json_path, uint32_t width, uint32_t height,
                            BloomLintReport *out_report);

int bloom_script_preview_file(const char *json_path, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_SCRIPT_H */
