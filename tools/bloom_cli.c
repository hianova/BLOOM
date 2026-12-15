#include "bloom.h"
#include "bloom_vision.h"

#include <libgen.h>
#include <mach-o/dyld.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *name;
    const char *kind;
    const char *desc;
} BloomCliTarget;

static const BloomCliTarget kKnownTargets[] = {
    {"libbloom.a",            "lib",  "Self-contained Metal 3 + C17 static library (embedded shaders)"},
    {"bloom",                 "cli",  "Unified BLOOM CLI entry point"},
    {"test_bloom_core",       "test", "Layer 0/1 C17 core, BOBJ/BOBC, BLMW wire & streaming tests"},
    {"test_bloom_metal",      "test", "7-gate Metal 3 TBDR 4K composite & idle zero-submit CI"},
    {"test_bloom_sdk",        "test", "Embodied UI SDK, 3D pixel pick & GPU visual localization CI"},
    {"test_bloom_m2",         "test", "Milestone 2 Flexbox, CJK, IME, UI Kit, PBR+KTX2, Camera & Early-Z CI"},
    {"test_bloom_vrs",        "test", "Foveated VRS (MTLRasterizationRateMap) quality & timing suite"},
    {"test_bloom_stream_gpu", "test", "Open-world 10k+ instance chunk streaming + 4K VRS GPU test"},
    {"test_bloom_v3",         "test", "MeshBuilder, Environment, PostFX, VtxMat & live mutator tests"},
    {"test_bloom_stage12",    "test", "Stage 1/2 Shadow, GPU VFX, Audio & .bscene.json script render tests"},
    {"bloom_studio_demo",     "demo", "Native Retina Cocoa + Metal 3 Studio Demo (supports --headless-frames)"},
    {"bloom_deep_sea_demo",   "demo", "Deep-Sea underwater PBR + PostFX interactive demo"},
};

static const size_t kKnownTargetCount = sizeof(kKnownTargets) / sizeof(kKnownTargets[0]);

static void resolve_build_dir(char *out_dir, size_t cap) {
    char exe_buf[4096];
    uint32_t sz = (uint32_t)sizeof(exe_buf);
    if (_NSGetExecutablePath(exe_buf, &sz) == 0) {
        char real_buf[4096];
        const char *resolved = realpath(exe_buf, real_buf);
        const char *src = resolved ? resolved : exe_buf;
        char copy[4096];
        snprintf(copy, sizeof(copy), "%s", src);
        char *dir = dirname(copy);
        if (dir && dir[0] != '\0') {
            snprintf(out_dir, cap, "%s", dir);
            return;
        }
    }
    snprintf(out_dir, cap, "build");
}

static bool file_info(const char *path, off_t *out_bytes, bool *out_exec) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    if (out_bytes) *out_bytes = st.st_size;
    if (out_exec) *out_exec = (access(path, X_OK) == 0);
    return true;
}

static void print_usage(const char *argv0) {
    const char *prog = (argv0 && argv0[0]) ? argv0 : "bloom";
    printf(
        "BLOOM vNext — Pure-GPU Constraint-Native 3D + UI Substrate CLI\n"
        "\n"
        "Usage:\n"
        "  %s [command] [args...]\n"
        "\n"
        "Commands:\n"
        "  help, --help, -h       Show this help message and exit 0\n"
        "  version, --version, -v Print CLI and ABI version summary\n"
        "  info                   Inspect POD ABI layout, constants, and Metal GPU capabilities\n"
        "  status                 Report build directory artifacts and runtime Metal readiness\n"
        "  targets                List discoverable build/test/demo targets\n"
        "  selftest               Run integrated C17 + Metal 3 headless render/grounding selftest\n"
        "  render <scene.json>    Headless offline render to PNG / PPM / MP4 / WAV / Grounded QA (--view quad|front|top|iso)\n"
        "  track <video> --scene  Track 3D objects in MP4 via GPU BloomVision and emit SOUND video_trace JSON\n"
        "  analyze <video>        Open-scene real-time environment/behavior analyzer + Lean 4 policy emitter\n"
        "  lint <scene.json>      Deterministic GPU-grounded UI/3D lint (0-token stdout on clean scenes)\n"
        "  preview <scene.json>   Interactive Cocoa + Metal 3 hot-reload preview window\n"
        "  run <target> [args...] Execute a discovered test/demo binary in the build directory\n",
        prog);
}

static int cmd_version(void) {
    printf("bloom CLI vNext (C17 / Metal 3 / Apple Silicon TBDR)\n");
    printf("ABI POD sizes: BloomVtx12=%zu BloomMeshletHeader32=%zu BloomObjectState48=%zu "
           "BloomQuadHot=%zu BloomGlyphInst=%zu\n",
           sizeof(BloomVtx12), sizeof(BloomMeshletHeader32), sizeof(BloomObjectState48),
           sizeof(BloomQuadHot), sizeof(BloomGlyphInst));
    return 0;
}

static int cmd_info(void) {
    printf("=== BLOOM vNext Substrate Info ===\n");
    printf("  Cluster limits : vtx=%u tri=%u local_domain=[%.1f, %.1f]\n",
           BLOOM_CLUSTER_VTX, BLOOM_CLUSTER_TRI,
           (double)BLOOM_LOCAL_BOX_LO, (double)(BLOOM_LOCAL_BOX_LO + BLOOM_LOCAL_BOX_SPAN));
    printf("  POD sizes (B)  : BloomVtx12=%zu BloomMeshletHeader32=%zu BloomObjectState48=%zu "
           "BloomAnalyticPrim32=%zu\n",
           sizeof(BloomVtx12), sizeof(BloomMeshletHeader32),
           sizeof(BloomObjectState48), sizeof(BloomAnalyticPrim32));
    printf("                   BloomQuadHot=%zu BloomShadowHot=%zu BloomGlyphInst=%zu "
           "BloomUiNodeDesc=%zu\n",
           sizeof(BloomQuadHot), sizeof(BloomShadowHot),
           sizeof(BloomGlyphInst), sizeof(BloomUiNodeDesc));

    BloomGpu *gpu = bloom_gpu_create(NULL, NULL);
    if (!gpu) {
        printf("  Metal GPU      : unavailable (headless initialization failed)\n");
        return 0;
    }
    BloomGpuStats st = bloom_gpu_get_stats(gpu);
    printf("  Metal GPU      : ready (embedded shaders)\n");
    printf("  Occupancy      : max_tg_cull=%u max_tg_checksum=%u max_tg_ground=%u\n",
           st.max_tg_cull, st.max_tg_checksum, st.max_tg_ground);
    printf("  Features       : memoryless_depth=%s private_opt_atlas=%s vrs_supported=%s\n",
           st.memoryless_depth_active ? "yes" : "no",
           st.private_opt_atlas_active ? "yes" : "no",
           st.vrs_supported ? "yes" : "no");
    bloom_gpu_destroy(gpu);
    return 0;
}

static int cmd_targets(void) {
    char build_dir[4096];
    resolve_build_dir(build_dir, sizeof(build_dir));
    printf("Build directory: %s\n", build_dir);
    for (size_t i = 0; i < kKnownTargetCount; ++i) {
        char path[4352];
        snprintf(path, sizeof(path), "%s/%s", build_dir, kKnownTargets[i].name);
        off_t sz = 0;
        bool is_exec = false;
        bool exists = file_info(path, &sz, &is_exec);
        printf("  %-22s [%-4s] %-7s %10lld B  %s\n",
               kKnownTargets[i].name,
               kKnownTargets[i].kind,
               exists ? "READY" : "MISSING",
               exists ? (long long)sz : 0LL,
               kKnownTargets[i].desc);
    }
    return 0;
}

static int cmd_status(void) {
    char build_dir[4096];
    resolve_build_dir(build_dir, sizeof(build_dir));

    size_t present = 0;
    for (size_t i = 0; i < kKnownTargetCount; ++i) {
        char path[4352];
        snprintf(path, sizeof(path), "%s/%s", build_dir, kKnownTargets[i].name);
        if (file_info(path, NULL, NULL)) present++;
    }

    printf("=== BLOOM Status ===\n");
    printf("  Build directory : %s\n", build_dir);
    printf("  Artifacts ready : %zu / %zu\n", present, kKnownTargetCount);

    BloomGpu *gpu = bloom_gpu_create(NULL, NULL);
    if (gpu) {
        BloomGpuStats st = bloom_gpu_get_stats(gpu);
        printf("  Metal runtime   : READY (tg_cull=%u, vrs=%s)\n",
               st.max_tg_cull, st.vrs_supported ? "yes" : "no");
        bloom_gpu_destroy(gpu);
    } else {
        printf("  Metal runtime   : UNAVAILABLE\n");
    }

    printf("\nDiscovered targets:\n");
    return cmd_targets();
}

static void cli_atlas_measure_cb(void *userdata, const char *utf8, float font_px,
                                 float max_width, float *out_w, float *out_h) {
    BloomAtlas *atlas = (BloomAtlas *)userdata;
    bloom_atlas_measure_text(atlas, utf8, font_px, max_width, out_w, out_h);
}

static int cmd_selftest(void) {
    printf("=== BLOOM CLI Selftest ===\n");

    /* 1. BOBJ columnar round-trip */
    BloomBobjDoc doc = {0};
    uint8_t *blob = NULL;
    size_t blob_len = 0;
    if (!bloom_bobj_encode_col(&doc, true, &blob, &blob_len) || !blob || blob_len == 0) {
        fprintf(stderr, "  [FAIL] bloom_bobj_encode_col failed\n");
        free(blob);
        return 1;
    }
    BloomBobjDoc decoded = {0};
    if (!bloom_bobj_decode_auto(blob, blob_len, &decoded)) {
        fprintf(stderr, "  [FAIL] bloom_bobj_decode_auto failed\n");
        free(blob);
        return 1;
    }
    BloomDigest128 d0 = bloom_bobj_digest128(&doc, true);
    BloomDigest128 d1 = bloom_bobj_digest128(&decoded, true);
    bloom_bobj_free(&decoded);
    free(blob);
    if (d0.lo != d1.lo || d0.hi != d1.hi) {
        fprintf(stderr, "  [FAIL] BOBJ digest mismatch\n");
        return 1;
    }
    printf("  [PASS] BOBJ BOBC encode/decode digest (%zu B)\n", blob_len);

    /* 2. Metal 3 GPU + Scene + UI Kit + Idle Zero-Submit + SDK Grounding */
    BloomGpu *gpu = bloom_gpu_create(NULL, NULL);
    if (!gpu) {
        fprintf(stderr, "  [FAIL] bloom_gpu_create(NULL, NULL) returned NULL\n");
        return 1;
    }
    BloomScene *sc = bloom_scene_create();
    if (!sc) {
        fprintf(stderr, "  [FAIL] bloom_scene_create returned NULL\n");
        bloom_gpu_destroy(gpu);
        return 1;
    }
    bloom_scene_set_text_measurer(sc, cli_atlas_measure_cb, bloom_gpu_get_atlas(gpu));

    BloomTheme dark = bloom_theme_dark();
    BloomHandle pnl = bloom_kit_panel(sc, &dark, BLOOM_HANDLE_NULL, "cli_panel",
                                      "BLOOM Selftest", 40.0f, 40.0f, 420.0f, 220.0f, BLOOM_FLEX_COL);
    BloomHandle btn = bloom_kit_button(sc, &dark, pnl, "cli_btn", "Verify", 220.0f, 38.0f);
    if (pnl == BLOOM_HANDLE_NULL || btn == BLOOM_HANDLE_NULL) {
        fprintf(stderr, "  [FAIL] UI Kit creation failed\n");
        bloom_scene_destroy(sc);
        bloom_gpu_destroy(gpu);
        return 1;
    }

    if (!bloom_gpu_render_headless(gpu, sc, 1280u, 720u, true)) {
        fprintf(stderr, "  [FAIL] bloom_gpu_render_headless failed\n");
        bloom_scene_destroy(sc);
        bloom_gpu_destroy(gpu);
        return 1;
    }
    uint32_t chk = bloom_gpu_headless_checksum(gpu);
    if (chk == 0u) {
        fprintf(stderr, "  [FAIL] headless checksum is 0\n");
        bloom_scene_destroy(sc);
        bloom_gpu_destroy(gpu);
        return 1;
    }

    BloomGpuStats st0 = bloom_gpu_get_stats(gpu);
    if (!bloom_gpu_render_headless(gpu, sc, 1280u, 720u, false)) {
        fprintf(stderr, "  [FAIL] idle headless render failed\n");
        bloom_scene_destroy(sc);
        bloom_gpu_destroy(gpu);
        return 1;
    }
    BloomGpuStats st1 = bloom_gpu_get_stats(gpu);
    if (st1.submitted_cbs != st0.submitted_cbs || st1.idle_skipped_frames != st0.idle_skipped_frames + 1u) {
        fprintf(stderr, "  [FAIL] idle zero-submit invariant failed\n");
        bloom_scene_destroy(sc);
        bloom_gpu_destroy(gpu);
        return 1;
    }

    BloomSdkSnapshot snap = {0};
    if (!bloom_sdk_capture_snapshot(gpu, sc, 1280u, 720u, &snap)) {
        fprintf(stderr, "  [FAIL] bloom_sdk_capture_snapshot failed\n");
        bloom_scene_destroy(sc);
        bloom_gpu_destroy(gpu);
        return 1;
    }
    const BloomSdkEntity *e_btn = bloom_sdk_find_by_id(&snap, "cli_btn");
    bool ok_btn = (e_btn != NULL && e_btn->visible_px > 0u && !e_btn->occluded);
    uint32_t btn_px = e_btn ? e_btn->visible_px : 0u;
    bloom_sdk_free_snapshot(&snap);

    bloom_scene_destroy(sc);
    bloom_gpu_destroy(gpu);

    if (!ok_btn) {
        fprintf(stderr, "  [FAIL] SDK grounding failed to observe cli_btn\n");
        return 1;
    }

    printf("  [PASS] Metal 3 headless 1280x720 chk=0x%08x idle_skipped=%llu btn_px=%u\n",
           chk, (unsigned long long)st1.idle_skipped_frames, btn_px);
    printf("BLOOM CLI SELFTEST PASSED!\n");
    return 0;
}

static int cmd_run(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: bloom run <target> [args...]\n");
        return 2;
    }
    const char *target = argv[0];
    const BloomCliTarget *found = NULL;
    for (size_t i = 0; i < kKnownTargetCount; ++i) {
        if (strcmp(kKnownTargets[i].name, target) == 0) {
            found = &kKnownTargets[i];
            break;
        }
    }
    if (!found || (strcmp(found->kind, "test") != 0 && strcmp(found->kind, "demo") != 0)) {
        fprintf(stderr, "Unknown or non-executable target '%s'. Run 'bloom targets' to list targets.\n", target);
        return 2;
    }

    char build_dir[4096];
    resolve_build_dir(build_dir, sizeof(build_dir));
    char bin_path[4352];
    snprintf(bin_path, sizeof(bin_path), "%s/%s", build_dir, found->name);

    bool is_exec = false;
    if (!file_info(bin_path, NULL, &is_exec) || !is_exec) {
        fprintf(stderr, "Target binary not built or not executable: %s (run 'make all' first)\n", bin_path);
        return 1;
    }

    char **child_argv = (char **)calloc((size_t)argc + 1u, sizeof(char *));
    if (!child_argv) return 1;
    child_argv[0] = bin_path;
    for (int i = 1; i < argc; ++i) {
        child_argv[i] = argv[i];
    }
    child_argv[argc] = NULL;

    execv(bin_path, child_argv);
    perror("execv");
    free(child_argv);
    return 1;
}

static uint32_t parse_u32_clamped(const char *s, uint32_t def_val, uint32_t lo, uint32_t hi) {
    if (!s || !s[0]) return def_val;
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 10);
    if (!endp || *endp != '\0') return def_val;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return (uint32_t)v;
}

static int cmd_render(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr,
                "Usage: bloom render <scene.bscene.json> [--width W] [--height H] [--frames N] [--fps F]\n"
                "                    [--view scene|quad|front|back|right|left|top|iso]\n"
                "                    [--out-png G] [--out-ppm P] [--out-mp4 M] [--out-grounded J] [--out-wav W]\n");
        return 2;
    }
    const char *json_path = argv[0];
    BloomScriptRenderOpts opts = {0};
    opts.width = 1280u;
    opts.height = 720u;
    opts.frames = 1u;
    opts.fps = 30u;

    for (size_t ui = 1u; ui < (size_t)argc; ++ui) {
        int i = (int)ui;
        if (strcmp(argv[i], "--width") == 0 && ui + 1u < (size_t)argc) {
            opts.width = parse_u32_clamped(argv[++ui], 1280u, 64u, 7680u);
        } else if (strcmp(argv[i], "--height") == 0 && ui + 1u < (size_t)argc) {
            opts.height = parse_u32_clamped(argv[++ui], 720u, 64u, 4320u);
        } else if (strcmp(argv[i], "--frames") == 0 && ui + 1u < (size_t)argc) {
            opts.frames = parse_u32_clamped(argv[++ui], 1u, 1u, 18000u);
        } else if (strcmp(argv[i], "--fps") == 0 && ui + 1u < (size_t)argc) {
            opts.fps = parse_u32_clamped(argv[++ui], 30u, 1u, 120u);
        } else if (strcmp(argv[i], "--view") == 0 && ui + 1u < (size_t)argc) {
            opts.view = argv[++ui];
        } else if (strcmp(argv[i], "--out-png") == 0 && ui + 1u < (size_t)argc) {
            opts.out_png = argv[++ui];
        } else if (strcmp(argv[i], "--out-ppm") == 0 && ui + 1u < (size_t)argc) {
            opts.out_ppm = argv[++ui];
        } else if (strcmp(argv[i], "--out-mp4") == 0 && ui + 1u < (size_t)argc) {
            opts.out_mp4 = argv[++ui];
        } else if (strcmp(argv[i], "--out-grounded") == 0 && ui + 1u < (size_t)argc) {
            opts.out_grounded_json = argv[++ui];
        } else if (strcmp(argv[i], "--out-wav") == 0 && ui + 1u < (size_t)argc) {
            opts.out_wav = argv[++ui];
        } else {
            fprintf(stderr, "Unknown or incomplete render option: %s\n", argv[i]);
            return 2;
        }
    }

    BloomScriptRenderStats st = {0};
    if (!bloom_script_render_file(json_path, &opts, &st)) {
        fprintf(stderr, "[BLOOM render] Failed for '%s'\n", json_path);
        return 1;
    }

    printf("BLOOM RENDER OK: frames=%u chk=[0x%08x->0x%08x] mean_gpu_ms=%.3f "
           "shadow=%s postfx=%s visible=%u occluded_ui=%u audio_ev=%u rms=%.4f\n",
           st.frames_rendered, st.first_checksum, st.last_checksum, st.mean_gpu_ms,
           st.shadow_active ? "on" : "off", st.postfx_active ? "on" : "off",
           st.visible_entities, st.occluded_ui_count, st.audio_events, st.audio_peak_rms);
    return 0;
}

static int cmd_lint(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: bloom lint <scene.bscene.json> [--width W] [--height H] [--json] [--strict]\n");
        return 2;
    }
    const char *json_path = NULL;
    uint32_t width = 0u, height = 0u;
    bool json_out = false, strict = false;

    for (size_t ui = 0u; ui < (size_t)argc; ++ui) {
        const char *a = argv[ui];
        if (strcmp(a, "--width") == 0 && ui + 1u < (size_t)argc) {
            width = parse_u32_clamped(argv[++ui], 1280u, 64u, 7680u);
        } else if (strcmp(a, "--height") == 0 && ui + 1u < (size_t)argc) {
            height = parse_u32_clamped(argv[++ui], 720u, 64u, 4320u);
        } else if (strcmp(a, "--json") == 0) {
            json_out = true;
        } else if (strcmp(a, "--strict") == 0) {
            strict = true;
        } else if (a[0] != '-' && !json_path) {
            json_path = a;
        } else {
            fprintf(stderr, "Unknown or incomplete lint option: %s\n", a);
            return 2;
        }
    }
    if (!json_path) {
        fprintf(stderr, "Usage: bloom lint <scene.bscene.json> [--width W] [--height H] [--json] [--strict]\n");
        return 2;
    }

    BloomLintReport rep = {0};
    if (!bloom_script_lint_file(json_path, width, height, &rep)) {
        fprintf(stderr, "[BLOOM lint] Failed for '%s'\n", json_path);
        return 1;
    }

    if (json_out) {
        size_t need = bloom_sdk_lint_report_to_json(&rep, NULL, 0u);
        char *buf = (char *)malloc(need + 1u);
        if (buf) {
            bloom_sdk_lint_report_to_json(&rep, buf, need + 1u);
            printf("%s\n", buf);
            free(buf);
        }
    } else if (rep.finding_cnt > 0u) {
        for (uint32_t i = 0u; i < rep.finding_cnt; ++i) {
            const BloomLintFinding *f = &rep.findings[i];
            if (f->entity_b[0] != '\0') {
                printf("[%s] %s %s <-> %s: %s\n",
                       f->severity == BLOOM_LINT_ERROR ? "ERROR" : "WARN",
                       bloom_sdk_lint_code_name(f->code),
                       f->entity_a, f->entity_b, f->detail);
            } else {
                printf("[%s] %s %s: %s\n",
                       f->severity == BLOOM_LINT_ERROR ? "ERROR" : "WARN",
                       bloom_sdk_lint_code_name(f->code),
                       f->entity_a, f->detail);
            }
        }
    }
    /* Non-JSON clean mode emits 0 bytes stdout ("0-token clean critique"). */

    bool fail = (rep.error_cnt > 0u) || (strict && rep.finding_cnt > 0u);
    bloom_sdk_free_lint_report(&rep);
    return fail ? 1 : 0;
}

static int cmd_track(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr,
                "Usage: bloom track <video.mp4> --scene <scene.bscene.json> --out-trace <trace.json>\n"
                "                   [--width W] [--height H] [--max-frames N] [--iou-thresh F] [--v-max V] [--a-max A]\n");
        return 2;
    }
    const char *input_path = NULL;
    BloomVideoTrackOpts opts = {0};
    for (size_t ui = 0u; ui < (size_t)argc; ++ui) {
        const char *a = argv[ui];
        if (strcmp(a, "--scene") == 0 && ui + 1u < (size_t)argc) {
            opts.scene_json = argv[++ui];
        } else if (strcmp(a, "--out-trace") == 0 && ui + 1u < (size_t)argc) {
            opts.out_trace_json = argv[++ui];
        } else if (strcmp(a, "--width") == 0 && ui + 1u < (size_t)argc) {
            opts.width = parse_u32_clamped(argv[++ui], 640u, 64u, 7680u);
        } else if (strcmp(a, "--height") == 0 && ui + 1u < (size_t)argc) {
            opts.height = parse_u32_clamped(argv[++ui], 360u, 64u, 4320u);
        } else if (strcmp(a, "--max-frames") == 0 && ui + 1u < (size_t)argc) {
            opts.max_frames = parse_u32_clamped(argv[++ui], 60u, 1u, 256u);
        } else if (strcmp(a, "--iou-thresh") == 0 && ui + 1u < (size_t)argc) {
            opts.iou_thresh = (float)strtod(argv[++ui], NULL);
        } else if (strcmp(a, "--v-max") == 0 && ui + 1u < (size_t)argc) {
            opts.v_max = (float)strtod(argv[++ui], NULL);
        } else if (strcmp(a, "--a-max") == 0 && ui + 1u < (size_t)argc) {
            opts.a_max = (float)strtod(argv[++ui], NULL);
        } else if (a[0] != '-' && !input_path) {
            input_path = a;
        } else {
            fprintf(stderr, "Unknown or incomplete track option: %s\n", a);
            return 2;
        }
    }
    opts.input_path = input_path;
    if (!opts.input_path || !opts.scene_json || !opts.out_trace_json) {
        fprintf(stderr, "Usage: bloom track <video.mp4> --scene <scene.bscene.json> --out-trace <trace.json>\n");
        return 2;
    }

    BloomVideoTrackStats st = {0};
    if (!bloom_vision_track_video(&opts, &st)) {
        fprintf(stderr, "[BLOOM track] Failed for '%s'\n", opts.input_path);
        return 1;
    }
    printf("BLOOM TRACK OK: frames=%u objs=%u samples=%u occluded=%u edges=%u mean_gpu_ms=%.3f out=%s\n",
           st.frames_processed, st.tracked_objects, st.tracked_samples,
           st.occluded_samples, st.edges_emitted, st.mean_gpu_ms, opts.out_trace_json);
    return 0;
}

static int cmd_analyze(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr,
                "Usage: bloom analyze <video.mp4> [--out-json J] [--out-trace T] [--out-lean L]\n"
                "                     [--module M] [--max-frames N] [--fps F]\n");
        return 2;
    }
    const char *input_path = NULL;
    BloomAnalyzeOpts opts = {0};
    for (size_t ui = 0u; ui < (size_t)argc; ++ui) {
        const char *a = argv[ui];
        if (strcmp(a, "--out-json") == 0 && ui + 1u < (size_t)argc) {
            opts.out_json = argv[++ui];
        } else if (strcmp(a, "--out-trace") == 0 && ui + 1u < (size_t)argc) {
            opts.out_trace_json = argv[++ui];
        } else if (strcmp(a, "--out-lean") == 0 && ui + 1u < (size_t)argc) {
            opts.out_lean = argv[++ui];
        } else if (strcmp(a, "--module") == 0 && ui + 1u < (size_t)argc) {
            opts.lean_module_name = argv[++ui];
        } else if (strcmp(a, "--max-frames") == 0 && ui + 1u < (size_t)argc) {
            opts.max_frames = parse_u32_clamped(argv[++ui], 256u, 1u, 256u);
        } else if (strcmp(a, "--fps") == 0 && ui + 1u < (size_t)argc) {
            opts.fps = (float)strtod(argv[++ui], NULL);
        } else if (a[0] != '-' && !input_path) {
            input_path = a;
        } else {
            fprintf(stderr, "Unknown or incomplete analyze option: %s\n", a);
            return 2;
        }
    }
    opts.input_path = input_path;
    if (!opts.input_path) {
        fprintf(stderr, "Usage: bloom analyze <video.mp4> [--out-json J] [--out-trace T] [--out-lean L]\n");
        return 2;
    }

    BloomAnalyzeStats st = {0};
    if (!bloom_analyze_video(&opts, &st)) {
        fprintf(stderr, "[BLOOM analyze] Failed for '%s'\n", opts.input_path);
        return 1;
    }
    printf("BLOOM ANALYZE OK: frames=%u elapsed_ms=%.2f env_mask=0x%02x beh_mask=0x%02x "
           "hazard=%s action=%s\n",
           st.frames_analyzed, st.elapsed_ms, st.env_mask, st.behavior_mask,
           bloom_behavior_kind_str(st.dominant_hazard),
           bloom_policy_action_str(st.recommended_action));
    return 0;
}

static int cmd_preview(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: bloom preview <scene.bscene.json> [--width W] [--height H]\n");
        return 2;
    }
    const char *json_path = argv[0];
    uint32_t width = 1280u;
    uint32_t height = 720u;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = parse_u32_clamped(argv[++i], 1280u, 64u, 7680u);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = parse_u32_clamped(argv[++i], 720u, 64u, 4320u);
        } else {
            fprintf(stderr, "Unknown or incomplete preview option: %s\n", argv[i]);
            return 2;
        }
    }
    return bloom_script_preview_file(json_path, width, height);
}

int main(int argc, char **argv) {
    if (argc <= 1) {
        print_usage(argv[0]);
        return 0;
    }

    const char *cmd = argv[1];
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        print_usage(argv[0]);
        return 0;
    }
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0 || strcmp(cmd, "version") == 0) {
        return cmd_version();
    }
    if (strcmp(cmd, "info") == 0) {
        return cmd_info();
    }
    if (strcmp(cmd, "status") == 0) {
        return cmd_status();
    }
    if (strcmp(cmd, "targets") == 0) {
        return cmd_targets();
    }
    if (strcmp(cmd, "selftest") == 0) {
        return cmd_selftest();
    }
    if (strcmp(cmd, "render") == 0) {
        return cmd_render(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "track") == 0) {
        return cmd_track(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "analyze") == 0) {
        return cmd_analyze(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "lint") == 0) {
        return cmd_lint(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "preview") == 0) {
        return cmd_preview(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "run") == 0) {
        return cmd_run(argc - 2, argv + 2);
    }

    fprintf(stderr, "Unknown command: %s\n\n", cmd);
    print_usage(argv[0]);
    return 2;
}
