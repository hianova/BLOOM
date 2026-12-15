#include "bloom.h"
#include "bloom_vision.h"

#include <libgen.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const char *name;
    const char *kind;
    const char *desc;
} BloomCliTarget;

static const BloomCliTarget kKnownTargets[] = {
    {"libbloom.a",            "lib",  "Self-contained Metal 3 + C17 static library (embedded shaders)"},
    {"bloom",                 "cli",  "Unified BLOOM CLI entry point"},
    {"bloom_cli",             "cli",  "Unified BLOOM CLI entry point"},
    {"test_bloom_core",       "test", "Layer 0/1 C17 core, BOBJ/BOBC, BLMW wire & streaming tests"},
    {"test_spatial_qr",       "test", "SQR1 RS(24,16), 6-DoF PnP pose & temporal rigidity tracker tests"},
    {"test_surveil",          "test", "Tactical multi-object Kalman tracker, tripwire & perimeter analytics tests"},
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
        "  surveil <video>        Classic multi-object adaptive BG, Kalman tracker, tripwire & intrusion HUD\n"
        "  spacetime <video>      4D (x,y,z,t) world-tube manifold + oblique hyperplane slice + CPA -> MP4\n"
        "  noneuclid              GPU Metal 3 Non-Euclidean S^3 (3-sphere) & H^3 (hyperbolic) renderer -> MP4\n"
        "  lint <scene.json>      Deterministic GPU-grounded UI/3D lint (0-token stdout on clean scenes)\n"
        "  preview <scene.json>   Interactive Cocoa + Metal 3 hot-reload preview window\n"
        "  sqr <subcommand>       Spatial-QR 6-DoF AR tools (encode, decode, live)\n"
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

static bool write_rgba8_as_ppm(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!path || !rgba || w == 0u || h == 0u || w > 8192u || h > 8192u) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    if (fprintf(fp, "P6\n%u %u\n255\n", w, h) < 0) {
        fclose(fp);
        return false;
    }
    size_t row_rgb_len = (size_t)w * 3u;
    uint8_t *row_rgb = (uint8_t *)malloc(row_rgb_len);
    if (!row_rgb) {
        fclose(fp);
        return false;
    }
    bool ok = true;
    for (uint32_t y = 0u; y < h; ++y) {
        const uint8_t *srow = rgba + (size_t)y * (size_t)w * 4u;
        for (uint32_t x = 0u; x < w; ++x) {
            row_rgb[(size_t)x * 3u + 0u] = srow[(size_t)x * 4u + 0u];
            row_rgb[(size_t)x * 3u + 1u] = srow[(size_t)x * 4u + 1u];
            row_rgb[(size_t)x * 3u + 2u] = srow[(size_t)x * 4u + 2u];
        }
        if (fwrite(row_rgb, 1u, row_rgb_len, fp) != row_rgb_len) {
            ok = false;
            break;
        }
    }
    free(row_rgb);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static bool ppm_next_token(FILE *fp, char *buf, size_t cap) {
    if (!fp || !buf || cap < 2u) return false;
    int ch = 0;
    for (;;) {
        ch = fgetc(fp);
        if (ch == EOF) return false;
        if (ch == '#') {
            while (ch != '\n' && ch != EOF) ch = fgetc(fp);
            continue;
        }
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') break;
    }
    size_t n = 0u;
    while (ch != EOF && ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n' && ch != '#') {
        if (n + 1u < cap) buf[n++] = (char)ch;
        ch = fgetc(fp);
    }
    if (ch == '#') {
        while (ch != '\n' && ch != EOF) ch = fgetc(fp);
    }
    buf[n] = '\0';
    return n > 0u;
}

static bool load_ppm_p6_rgba8(const char *path, uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h) {
    if (!path || !out_rgba || !out_w || !out_h) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    char tok[64];
    if (!ppm_next_token(fp, tok, sizeof(tok)) || strcmp(tok, "P6") != 0) {
        fclose(fp);
        return false;
    }
    char w_tok[64], h_tok[64], m_tok[64];
    if (!ppm_next_token(fp, w_tok, sizeof(w_tok)) ||
        !ppm_next_token(fp, h_tok, sizeof(h_tok)) ||
        !ppm_next_token(fp, m_tok, sizeof(m_tok))) {
        fclose(fp);
        return false;
    }
    char *ew = NULL, *eh = NULL, *em = NULL;
    unsigned long w_ul = strtoul(w_tok, &ew, 10);
    unsigned long h_ul = strtoul(h_tok, &eh, 10);
    unsigned long m_ul = strtoul(m_tok, &em, 10);
    if (!ew || *ew != '\0' || !eh || *eh != '\0' || !em || *em != '\0' ||
        w_ul == 0ul || h_ul == 0ul || w_ul > 8192ul || h_ul > 8192ul || m_ul != 255ul) {
        fclose(fp);
        return false;
    }
    uint32_t w = (uint32_t)w_ul;
    uint32_t h = (uint32_t)h_ul;
    size_t rgb_bytes = (size_t)w * (size_t)h * 3u;
    size_t rgba_bytes = (size_t)w * (size_t)h * 4u;
    uint8_t *rgb = (uint8_t *)malloc(rgb_bytes);
    uint8_t *rgba = (uint8_t *)malloc(rgba_bytes);
    if (!rgb || !rgba) {
        free(rgb);
        free(rgba);
        fclose(fp);
        return false;
    }
    if (fread(rgb, 1u, rgb_bytes, fp) != rgb_bytes) {
        free(rgb);
        free(rgba);
        fclose(fp);
        return false;
    }
    fclose(fp);
    size_t px_cnt = (size_t)w * (size_t)h;
    for (size_t i = 0u; i < px_cnt; ++i) {
        rgba[i * 4u + 0u] = rgb[i * 3u + 0u];
        rgba[i * 4u + 1u] = rgb[i * 3u + 1u];
        rgba[i * 4u + 2u] = rgb[i * 3u + 2u];
        rgba[i * 4u + 3u] = 255u;
    }
    free(rgb);
    *out_rgba = rgba;
    *out_w = w;
    *out_h = h;
    return true;
}

static bool probe_media_dims_ffprobe(const char *path, uint32_t *out_w, uint32_t *out_h) {
    if (!path || !out_w || !out_h) return false;
    int pipefd[2];
    if (pipe(pipefd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        const char *args[] = {
            "ffprobe", "-v", "error", "-select_streams", "v:0",
            "-show_entries", "stream=width,height", "-of", "csv=p=0:s=x",
            path, NULL
        };
        execvp("ffprobe", (char *const *)args);
        _exit(127);
    }
    close(pipefd[1]);
    char buf[128];
    size_t used = 0u;
    while (used + 1u < sizeof(buf)) {
        ssize_t n = read(pipefd[0], buf + used, sizeof(buf) - 1u - used);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(pipefd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    buf[used] = '\0';
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return false;

    unsigned int w = 0u, h = 0u;
    if (sscanf(buf, "%ux%u", &w, &h) != 2 || w < 16u || h < 16u || w > 8192u || h > 8192u) {
        return false;
    }
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    return true;
}

static bool load_media_ffmpeg_rgba8(const char *path, uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h) {
    uint32_t w = 0u, h = 0u;
    if (!probe_media_dims_ffprobe(path, &w, &h)) return false;

    size_t frame_bytes = (size_t)w * (size_t)h * 4u;
    uint8_t *rgba = (uint8_t *)malloc(frame_bytes);
    if (!rgba) return false;

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        free(rgba);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        free(rgba);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        const char *args[] = {
            "ffmpeg", "-v", "error", "-i", path,
            "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgba", "-", NULL
        };
        execvp("ffmpeg", (char *const *)args);
        _exit(127);
    }
    close(pipefd[1]);
    size_t got = 0u;
    while (got < frame_bytes) {
        ssize_t n = read(pipefd[0], rgba + got, frame_bytes - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(pipefd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || got < frame_bytes) {
        free(rgba);
        return false;
    }
    *out_rgba = rgba;
    *out_w = w;
    *out_h = h;
    return true;
}

static bool write_sqr_svg(const char *path, const uint8_t matrix[BLOOM_SQR_MATRIX_CELLS],
                          uint32_t module_px, const BloomSpatialQrPayload *p) {
    if (!path || !matrix || !p) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    uint32_t dim_px = BLOOM_SQR_RENDER_DIM * module_px;
    fprintf(fp,
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %u %u\" "
            "width=\"%u\" height=\"%u\" shape-rendering=\"crispEdges\">\n"
            "  <!-- SQR1 tag_id=%u size_mm=%u affordance=0x%04x bbox=(%u,%u,%u) env=%u policy=%u crc16=0x%04x -->\n"
            "  <rect width=\"%u\" height=\"%u\" fill=\"#ffffff\"/>\n",
            BLOOM_SQR_RENDER_DIM, BLOOM_SQR_RENDER_DIM, dim_px, dim_px,
            p->tag_id, p->phys_size_mm, p->affordance_flags,
            p->bbox_half_mm[0], p->bbox_half_mm[1], p->bbox_half_mm[2],
            bloom_sqr_env_kind(p), bloom_sqr_policy_action(p), p->crc16,
            BLOOM_SQR_RENDER_DIM, BLOOM_SQR_RENDER_DIM);
    for (uint32_t r = 0u; r < BLOOM_SQR_MATRIX_DIM; ++r) {
        for (uint32_t c = 0u; c < BLOOM_SQR_MATRIX_DIM; ++c) {
            if (matrix[r * BLOOM_SQR_MATRIX_DIM + c] != 0u) {
                fprintf(fp, "  <rect x=\"%u\" y=\"%u\" width=\"1\" height=\"1\" fill=\"#000000\"/>\n",
                        c + BLOOM_SQR_QUIET_DIM, r + BLOOM_SQR_QUIET_DIM);
            }
        }
    }
    fprintf(fp, "</svg>\n");
    bool ok = (ferror(fp) == 0);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static bool write_sqr_json(const char *path, uint32_t w, uint32_t h,
                           const BloomSpatialQrDetection *dets, uint32_t det_cnt) {
    if (!path) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fprintf(fp, "{\n  \"width\": %u,\n  \"height\": %u,\n  \"count\": %u,\n  \"detections\": [\n",
            w, h, det_cnt);
    for (uint32_t i = 0u; i < det_cnt; ++i) {
        const BloomSpatialQrDetection *d = &dets[i];
        const BloomSpatialQrPayload *p = &d->payload;
        fprintf(fp,
                "    {\n"
                "      \"tag_id\": %u,\n"
                "      \"phys_size_mm\": %u,\n"
                "      \"affordance_flags\": %u,\n"
                "      \"bbox_half_mm\": [%u, %u, %u],\n"
                "      \"env_kind\": %u,\n"
                "      \"policy_action\": %u,\n"
                "      \"crc16\": %u,\n"
                "      \"ecc_errors_corrected\": %u,\n"
                "      \"pos_m\": [%.6f, %.6f, %.6f],\n"
                "      \"quat\": [%.6f, %.6f, %.6f, %.6f],\n"
                "      \"euler_ypr\": [%.6f, %.6f, %.6f],\n"
                "      \"corners_px\": [%.2f, %.2f, %.2f, %.2f, %.2f, %.2f, %.2f, %.2f],\n"
                "      \"reproj_err_px\": %.4f\n"
                "    }%s\n",
                p->tag_id, p->phys_size_mm, p->affordance_flags,
                p->bbox_half_mm[0], p->bbox_half_mm[1], p->bbox_half_mm[2],
                bloom_sqr_env_kind(p), bloom_sqr_policy_action(p),
                p->crc16, d->ecc_errors_corrected,
                (double)d->pos_m[0], (double)d->pos_m[1], (double)d->pos_m[2],
                (double)d->quat[0], (double)d->quat[1], (double)d->quat[2], (double)d->quat[3],
                (double)d->euler_ypr[0], (double)d->euler_ypr[1], (double)d->euler_ypr[2],
                (double)d->corners_px[0], (double)d->corners_px[1],
                (double)d->corners_px[2], (double)d->corners_px[3],
                (double)d->corners_px[4], (double)d->corners_px[5],
                (double)d->corners_px[6], (double)d->corners_px[7],
                (double)d->reproj_err_px,
                (i + 1u < det_cnt) ? "," : "");
    }
    fprintf(fp, "  ]\n}\n");
    bool ok = (ferror(fp) == 0);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static uint16_t parse_hex_u16(const char *s, uint16_t def_val) {
    if (!s || !s[0]) return def_val;
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 0);
    if (!endp || *endp != '\0') {
        v = strtoul(s, &endp, 16);
        if (!endp || *endp != '\0') return def_val;
    }
    if (v > 65535ul) v = 65535ul;
    return (uint16_t)v;
}

static int cmd_sqr_encode(int argc, char **argv) {
    uint16_t tag_id = 1u;
    uint16_t size_mm = 100u;
    uint16_t affordance = 0u;
    uint16_t bbox[3] = {50u, 50u, 50u};
    bool has_bbox = false;
    uint8_t env = 0u;
    uint8_t policy = 0u;
    uint32_t module_px = 16u;
    const char *out_ppm = NULL;
    const char *out_svg = NULL;

    for (size_t ui = 0u; ui < (size_t)argc; ++ui) {
        const char *a = argv[ui];
        if (strcmp(a, "--id") == 0 && ui + 1u < (size_t)argc) {
            tag_id = (uint16_t)parse_u32_clamped(argv[++ui], 1u, 0u, 65535u);
        } else if (strcmp(a, "--size-mm") == 0 && ui + 1u < (size_t)argc) {
            size_mm = (uint16_t)parse_u32_clamped(argv[++ui], 100u, 1u, 65535u);
        } else if (strcmp(a, "--affordance") == 0 && ui + 1u < (size_t)argc) {
            affordance = parse_hex_u16(argv[++ui], 0u);
        } else if (strcmp(a, "--bbox") == 0 && ui + 1u < (size_t)argc) {
            unsigned int hx = 0u, hy = 0u, hz = 0u;
            if (sscanf(argv[++ui], "%u,%u,%u", &hx, &hy, &hz) != 3) {
                fprintf(stderr, "Invalid --bbox format (expected hx,hy,hz in mm)\n");
                return 2;
            }
            bbox[0] = (uint16_t)(hx > 65535u ? 65535u : hx);
            bbox[1] = (uint16_t)(hy > 65535u ? 65535u : hy);
            bbox[2] = (uint16_t)(hz > 65535u ? 65535u : hz);
            has_bbox = true;
        } else if (strcmp(a, "--env") == 0 && ui + 1u < (size_t)argc) {
            env = (uint8_t)parse_u32_clamped(argv[++ui], 0u, 0u, 4u);
        } else if (strcmp(a, "--policy") == 0 && ui + 1u < (size_t)argc) {
            policy = (uint8_t)parse_u32_clamped(argv[++ui], 0u, 0u, 3u);
        } else if (strcmp(a, "--module-px") == 0 && ui + 1u < (size_t)argc) {
            module_px = parse_u32_clamped(argv[++ui], 16u, 2u, 64u);
        } else if (strcmp(a, "--out-ppm") == 0 && ui + 1u < (size_t)argc) {
            out_ppm = argv[++ui];
        } else if (strcmp(a, "--out-svg") == 0 && ui + 1u < (size_t)argc) {
            out_svg = argv[++ui];
        } else {
            fprintf(stderr, "Unknown or incomplete sqr encode option: %s\n", a);
            return 2;
        }
    }

    if (!has_bbox) {
        uint16_t half = (uint16_t)(size_mm / 2u);
        if (half == 0u) half = 1u;
        bbox[0] = half;
        bbox[1] = half;
        bbox[2] = half;
    }

    BloomSpatialQrPayload payload = {0};
    payload.magic_ver = BLOOM_SQR_MAGIC_VER;
    payload.env_policy = bloom_sqr_pack_env_policy(env, policy);
    payload.tag_id = tag_id;
    payload.phys_size_mm = size_mm;
    payload.affordance_flags = affordance;
    payload.bbox_half_mm[0] = bbox[0];
    payload.bbox_half_mm[1] = bbox[1];
    payload.bbox_half_mm[2] = bbox[2];
    payload.crc16 = bloom_sqr_crc16((const uint8_t *)&payload, 14u);

    uint8_t matrix[BLOOM_SQR_MATRIX_CELLS];
    if (!bloom_sqr_encode(&payload, matrix)) {
        fprintf(stderr, "[BLOOM sqr encode] Encoding failed\n");
        return 1;
    }

    uint32_t dim_px = BLOOM_SQR_RENDER_DIM * module_px;
    if (out_ppm) {
        size_t rgba_bytes = (size_t)dim_px * (size_t)dim_px * 4u;
        uint8_t *rgba = (uint8_t *)malloc(rgba_bytes);
        if (!rgba) return 1;
        bloom_sqr_render_rgba8(matrix, module_px, rgba, dim_px);
        bool ok = write_rgba8_as_ppm(out_ppm, rgba, dim_px, dim_px);
        free(rgba);
        if (!ok) {
            fprintf(stderr, "[BLOOM sqr encode] Failed writing PPM '%s'\n", out_ppm);
            return 1;
        }
    }
    if (out_svg && !write_sqr_svg(out_svg, matrix, module_px, &payload)) {
        fprintf(stderr, "[BLOOM sqr encode] Failed writing SVG '%s'\n", out_svg);
        return 1;
    }

    printf("BLOOM SQR ENCODE OK: id=%u size_mm=%u affordance=0x%04x bbox=(%u,%u,%u) "
           "env=%u policy=%u crc16=0x%04x dim=%ux%u\n",
           payload.tag_id, payload.phys_size_mm, payload.affordance_flags,
           payload.bbox_half_mm[0], payload.bbox_half_mm[1], payload.bbox_half_mm[2],
           env, policy, payload.crc16, dim_px, dim_px);
    return 0;
}

static int cmd_sqr_decode(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr,
                "Usage: bloom sqr decode <in.ppm|in.mp4> [--fx F] [--fy F] "
                "[--out-json J] [--out-overlay-ppm P]\n");
        return 2;
    }
    const char *in_path = NULL;
    const char *out_json = NULL;
    const char *out_overlay_ppm = NULL;
    float fx = 0.0f;
    float fy = 0.0f;

    for (size_t ui = 0u; ui < (size_t)argc; ++ui) {
        const char *a = argv[ui];
        if (strcmp(a, "--fx") == 0 && ui + 1u < (size_t)argc) {
            fx = (float)strtod(argv[++ui], NULL);
        } else if (strcmp(a, "--fy") == 0 && ui + 1u < (size_t)argc) {
            fy = (float)strtod(argv[++ui], NULL);
        } else if (strcmp(a, "--out-json") == 0 && ui + 1u < (size_t)argc) {
            out_json = argv[++ui];
        } else if (strcmp(a, "--out-overlay-ppm") == 0 && ui + 1u < (size_t)argc) {
            out_overlay_ppm = argv[++ui];
        } else if (a[0] != '-' && !in_path) {
            in_path = a;
        } else {
            fprintf(stderr, "Unknown or incomplete sqr decode option: %s\n", a);
            return 2;
        }
    }
    if (!in_path) {
        fprintf(stderr, "Usage: bloom sqr decode <in.ppm|in.mp4> [--fx F] [--fy F] "
                        "[--out-json J] [--out-overlay-ppm P]\n");
        return 2;
    }

    uint8_t *rgba = NULL;
    uint32_t w = 0u, h = 0u;
    if (!load_ppm_p6_rgba8(in_path, &rgba, &w, &h)) {
        if (!load_media_ffmpeg_rgba8(in_path, &rgba, &w, &h)) {
            fprintf(stderr, "[BLOOM sqr decode] Failed loading '%s' as PPM P6 or via ffmpeg\n", in_path);
            return 1;
        }
    }

    BloomSpatialQrDetectOpts opts = {0};
    opts.fx = fx;
    opts.fy = fy;
    opts.cx = 0.5f * (float)w;
    opts.cy = 0.5f * (float)h;
    opts.max_detections = BLOOM_SQR_MAX_DETECTIONS;

    BloomSpatialQrDetection dets[BLOOM_SQR_MAX_DETECTIONS];
    memset(dets, 0, sizeof(dets));
    uint32_t det_cnt = 0u;
    bloom_sqr_detect_and_decode(rgba, w, h, &opts, dets, BLOOM_SQR_MAX_DETECTIONS, &det_cnt);

    if (out_overlay_ppm) {
        for (uint32_t i = 0u; i < det_cnt; ++i) {
            bloom_sqr_draw_ar_overlay_rgba8(rgba, w, h, &opts, &dets[i]);
        }
        if (!write_rgba8_as_ppm(out_overlay_ppm, rgba, w, h)) {
            fprintf(stderr, "[BLOOM sqr decode] Failed writing overlay PPM '%s'\n", out_overlay_ppm);
            free(rgba);
            return 1;
        }
    }
    free(rgba);

    if (out_json && !write_sqr_json(out_json, w, h, dets, det_cnt)) {
        fprintf(stderr, "[BLOOM sqr decode] Failed writing JSON '%s'\n", out_json);
        return 1;
    }

    printf("BLOOM SQR DECODE %s: img=%ux%u count=%u\n",
           det_cnt > 0u ? "OK" : "NONE", w, h, det_cnt);
    for (uint32_t i = 0u; i < det_cnt; ++i) {
        const BloomSpatialQrDetection *d = &dets[i];
        printf("  [%u] tag_id=%u size_mm=%u aff=0x%04x ecc=%u pos=(%.3f,%.3f,%.3f)m "
               "ypr=(%.3f,%.3f,%.3f)rad reproj=%.3fpx\n",
               i, d->payload.tag_id, d->payload.phys_size_mm, d->payload.affordance_flags,
               d->ecc_errors_corrected,
               (double)d->pos_m[0], (double)d->pos_m[1], (double)d->pos_m[2],
               (double)d->euler_ypr[0], (double)d->euler_ypr[1], (double)d->euler_ypr[2],
               (double)d->reproj_err_px);
    }
    return det_cnt > 0u ? 0 : 1;
}

static int cmd_sqr_live(int argc, char **argv) {
    uint32_t width = 1280u;
    uint32_t height = 720u;
    uint32_t frames = 0u;
    bool headless = false;
    float fx = 0.0f;
    float fy = 0.0f;

    for (size_t ui = 0u; ui < (size_t)argc; ++ui) {
        const char *a = argv[ui];
        if (strcmp(a, "--width") == 0 && ui + 1u < (size_t)argc) {
            width = parse_u32_clamped(argv[++ui], 1280u, 160u, 3840u);
        } else if (strcmp(a, "--height") == 0 && ui + 1u < (size_t)argc) {
            height = parse_u32_clamped(argv[++ui], 720u, 120u, 2160u);
        } else if (strcmp(a, "--frames") == 0 && ui + 1u < (size_t)argc) {
            frames = parse_u32_clamped(argv[++ui], 5u, 1u, 100000u);
        } else if (strcmp(a, "--headless") == 0) {
            headless = true;
        } else if (strcmp(a, "--fx") == 0 && ui + 1u < (size_t)argc) {
            fx = (float)strtod(argv[++ui], NULL);
        } else if (strcmp(a, "--fy") == 0 && ui + 1u < (size_t)argc) {
            fy = (float)strtod(argv[++ui], NULL);
        } else {
            fprintf(stderr, "Unknown or incomplete sqr live option: %s\n", a);
            return 2;
        }
    }
    return bloom_sqr_live_mac(width, height, frames, headless, fx, fy);
}

static int cmd_sqr(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr,
                "Usage: bloom sqr <encode|decode|live> [options...]\n"
                "  encode --id <u16> [--size-mm <u16>] [--affordance <hex>] [--bbox <hx,hy,hz>]\n"
                "         [--env <0..4>] [--policy <0..3>] [--module-px <n>] [--out-ppm <p>] [--out-svg <p>]\n"
                "  decode <in.ppm|in.mp4> [--fx <f>] [--fy <f>] [--out-json <p>] [--out-overlay-ppm <p>]\n"
                "  live   [--width <w>] [--height <h>] [--frames <max>] [--headless]\n");
        return 2;
    }
    const char *sub = argv[0];
    if (strcmp(sub, "encode") == 0) {
        return cmd_sqr_encode(argc - 1, argv + 1);
    }
    if (strcmp(sub, "decode") == 0) {
        return cmd_sqr_decode(argc - 1, argv + 1);
    }
    if (strcmp(sub, "live") == 0) {
        return cmd_sqr_live(argc - 1, argv + 1);
    }
    fprintf(stderr, "Unknown sqr subcommand: %s\n", sub);
    return 2;
}

static bool parse_float4_csv(const char *s, float out[4]) {
    if (!s) return false;
    double a = 0.0, b = 0.0, c = 0.0, d = 0.0;
    if (sscanf(s, "%lf,%lf,%lf,%lf", &a, &b, &c, &d) != 4) return false;
    out[0] = (float)a;
    out[1] = (float)b;
    out[2] = (float)c;
    out[3] = (float)d;
    return true;
}

static void cli_init_klt_eis(BloomKltState *klt, BloomEisState *eis) {
    BloomKltConfig kcfg;
    memset(&kcfg, 0, sizeof(kcfg));
    kcfg.corner_mode = BLOOM_KLT_CORNER_SHITOMASI;
    kcfg.max_corners = BLOOM_KLT_MAX_CORNERS;
    kcfg.win_half = 3u;
    kcfg.max_iters = 10u;
    kcfg.min_dist = 8.0f;
    kcfg.min_eig_thresh = 8.0f;
    kcfg.fast_thresh = 16.0f;
    kcfg.err_thresh = 35.0f;
    kcfg.fb_err_thresh = 2.0f;
    bloom_klt_init(klt, &kcfg);

    BloomEisConfig ecfg;
    memset(&ecfg, 0, sizeof(ecfg));
    ecfg.model = BLOOM_EIS_MODEL_RIGID;
    ecfg.ransac_iters = 64u;
    ecfg.inlier_thresh = 2.0f;
    ecfg.smooth_alpha = 0.03f;
    ecfg.max_shift_px = 48.0f;
    ecfg.max_rot_rad = 0.15f;
    ecfg.damping = 0.015f;
    bloom_eis_init(eis, &ecfg);
}

static void cli_stabilize_rgba8(BloomKltState *klt, BloomEisState *eis,
                                uint8_t *gray_buf, const uint8_t *src_rgba,
                                uint8_t *stab_rgba, uint32_t w, uint32_t h) {
    if (w == 0u || h == 0u || w > 8192u || h > 8192u) return;
    if (!bloom_aoi_rgba8_to_gray(src_rgba, w, h, gray_buf)) {
        memcpy(stab_rgba, src_rgba, (size_t)w * (size_t)h * 4u);
        return;
    }
    (void)bloom_klt_step_gray8(klt, gray_buf, w, h);
    BloomEisMotion mot;
    memset(&mot, 0, sizeof(mot));
    if (bloom_eis_step(eis, klt->corners, klt->num_corners, w, h, &mot) &&
        mot.valid && mot.inliers >= 6u) {
        (void)bloom_eis_warp_rgba8(src_rgba, stab_rgba, w, h, mot.stab_inv_2x3,
                                   BLOOM_EIS_BORDER_CLAMP);
    } else {
        memcpy(stab_rgba, src_rgba, (size_t)w * (size_t)h * 4u);
    }
}

static int cmd_surveil(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr,
                "Usage: bloom surveil <in.mp4> [--zone x0,y0,x1,y1] [--tripwire x0,y0,x1,y1]\n"
                "                     [--loiter-sec <f>] [--abandon-sec <f>] [--max-frames <n>]\n"
                "                     [--out-json <p>] [--out-overlay-ppm <p>]\n");
        return 2;
    }
    const char *in_path = NULL;
    const char *out_json = NULL;
    const char *out_overlay_ppm = NULL;
    uint32_t max_frames = 240u;

    BloomSurvConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fps = 30.0f;
    cfg.bg_alpha = 0.035f;
    cfg.fg_thresh = 32.0f;
    cfg.loiter_sec = 1.5f;
    cfg.abandon_sec = 3.0f;
    cfg.speed_hazard_thresh = 0.45f;
    cfg.max_coast_frames = 8u;
    cfg.min_blob_pixels = 32u;
    cfg.min_confirm_hits = 3u;

    for (size_t ui = 0u; ui < (size_t)argc; ++ui) {
        const char *a = argv[ui];
        if (strcmp(a, "--zone") == 0 && ui + 1u < (size_t)argc) {
            float v[4];
            if (!parse_float4_csv(argv[++ui], v)) {
                fprintf(stderr, "Invalid --zone format (expected x0,y0,x1,y1)\n");
                return 2;
            }
            if (cfg.num_zones < BLOOM_SURV_MAX_ZONES) {
                cfg.zones[cfg.num_zones++] = (BloomSurvZone){v[0], v[1], v[2], v[3], 0u, {0}};
            }
        } else if (strcmp(a, "--tripwire") == 0 && ui + 1u < (size_t)argc) {
            float v[4];
            if (!parse_float4_csv(argv[++ui], v)) {
                fprintf(stderr, "Invalid --tripwire format (expected x0,y0,x1,y1)\n");
                return 2;
            }
            if (cfg.num_tripwires < BLOOM_SURV_MAX_TRIPWIRES) {
                cfg.tripwires[cfg.num_tripwires++] =
                    (BloomSurvTripwire){v[0], v[1], v[2], v[3], 0u, 0u};
            }
        } else if (strcmp(a, "--loiter-sec") == 0 && ui + 1u < (size_t)argc) {
            cfg.loiter_sec = (float)strtod(argv[++ui], NULL);
        } else if (strcmp(a, "--abandon-sec") == 0 && ui + 1u < (size_t)argc) {
            cfg.abandon_sec = (float)strtod(argv[++ui], NULL);
        } else if (strcmp(a, "--max-frames") == 0 && ui + 1u < (size_t)argc) {
            max_frames = parse_u32_clamped(argv[++ui], 240u, 1u, 10000u);
        } else if (strcmp(a, "--out-json") == 0 && ui + 1u < (size_t)argc) {
            out_json = argv[++ui];
        } else if (strcmp(a, "--out-overlay-ppm") == 0 && ui + 1u < (size_t)argc) {
            out_overlay_ppm = argv[++ui];
        } else if (a[0] != '-' && !in_path) {
            in_path = a;
        } else {
            fprintf(stderr, "Unknown or incomplete surveil option: %s\n", a);
            return 2;
        }
    }
    if (!in_path) {
        fprintf(stderr, "Usage: bloom surveil <in.mp4> [...]\n");
        return 2;
    }
    if (cfg.num_zones == 0u) {
        cfg.zones[cfg.num_zones++] = (BloomSurvZone){0.25f, 0.65f, 0.75f, 0.98f, 0u, {0}};
    }
    if (cfg.num_tripwires == 0u) {
        cfg.tripwires[cfg.num_tripwires++] =
            (BloomSurvTripwire){0.05f, 0.55f, 0.95f, 0.55f, 0u, 0u};
    }

    uint32_t w = 320u, h = 240u;
    if (!probe_media_dims_ffprobe(in_path, &w, &h)) {
        fprintf(stderr, "[BLOOM surveil] Failed probing '%s'\n", in_path);
        return 1;
    }
    uint32_t dec_w = 320u;
    uint32_t dec_h = (w > 0u) ? ((h * dec_w) / w) : 240u;
    if (dec_h < 64u) dec_h = 64u;
    if ((dec_h & 1u) != 0u) dec_h++;

    char scale_arg[64], maxf_arg[32];
    snprintf(scale_arg, sizeof(scale_arg), "scale=%u:%u", dec_w, dec_h);
    snprintf(maxf_arg, sizeof(maxf_arg), "%u", max_frames);

    size_t frame_bytes = (size_t)dec_w * (size_t)dec_h * 4u;
    uint8_t *frame = (uint8_t *)malloc(frame_bytes);
    uint8_t *stab_frame = (uint8_t *)malloc(frame_bytes);
    uint8_t *gray_buf = (uint8_t *)malloc((size_t)dec_w * (size_t)dec_h);
    BloomKltState *klt = (BloomKltState *)calloc(1u, sizeof(BloomKltState));
    BloomEisState *eis = (BloomEisState *)calloc(1u, sizeof(BloomEisState));
    uint8_t *peak_hud = out_overlay_ppm ? (uint8_t *)malloc(frame_bytes) : NULL;
    if (!frame || !stab_frame || !gray_buf || !klt || !eis || (out_overlay_ppm && !peak_hud)) {
        free(frame);
        free(stab_frame);
        free(gray_buf);
        free(klt);
        free(eis);
        free(peak_hud);
        return 1;
    }

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        free(frame); free(stab_frame); free(gray_buf); free(klt); free(eis); free(peak_hud);
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        free(frame); free(stab_frame); free(gray_buf); free(klt); free(eis); free(peak_hud);
        return 1;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        const char *args[] = {
            "ffmpeg", "-v", "error", "-i", in_path,
            "-vf", scale_arg, "-frames:v", maxf_arg,
            "-f", "rawvideo", "-pix_fmt", "rgba", "-", NULL
        };
        execvp("ffmpeg", (char *const *)args);
        _exit(127);
    }
    close(pipefd[1]);

    static BloomSurvState surv_st;
    bloom_surv_init(&surv_st, &cfg);
    cli_init_klt_eis(klt, eis);
    static BloomSqrTracker sqr_tr;
    bloom_sqr_tracker_init(&sqr_tr, 0.45f, 0.40f, 8u);

    BloomSpatialQrDetectOpts sqr_opts = {
        (float)dec_w, (float)dec_w, 0.5f * (float)dec_w, 0.5f * (float)dec_h,
        BLOOM_SQR_MAX_DETECTIONS
    };
    BloomSpatialQrDetection sqr_raw[BLOOM_SQR_MAX_DETECTIONS];
    BloomSpatialQrDetection sqr_sm[BLOOM_SQR_MAX_DETECTIONS];

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    uint32_t frames = 0u, max_conc_tracks = 0u, sqr_total = 0u;
    bool has_peak = false;
    uint32_t peak_score = 0u;

    while (frames < max_frames) {
        size_t got = 0u;
        while (got < frame_bytes) {
            ssize_t n = read(pipefd[0], frame + got, frame_bytes - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (got < frame_bytes) break;

        cli_stabilize_rgba8(klt, eis, gray_buf, frame, stab_frame, dec_w, dec_h);
        uint32_t tr_cnt = bloom_surv_step_rgba8(&surv_st, stab_frame, dec_w, dec_h);
        if (tr_cnt > max_conc_tracks) max_conc_tracks = tr_cnt;

        uint32_t raw_cnt = 0u;
        bloom_sqr_detect_and_decode(stab_frame, dec_w, dec_h, &sqr_opts, sqr_raw,
                                    BLOOM_SQR_MAX_DETECTIONS, &raw_cnt);
        uint32_t trk_cnt = bloom_sqr_tracker_update(&sqr_tr, sqr_raw, raw_cnt, sqr_sm,
                                                    BLOOM_SQR_MAX_DETECTIONS);
        if (raw_cnt > 0u) sqr_total += raw_cnt;

        uint32_t score = tr_cnt + (surv_st.total_alerts > 0u ? 10u : 0u);
        if (peak_hud && (!has_peak || score >= peak_score)) {
            peak_score = score;
            has_peak = true;
            memcpy(peak_hud, stab_frame, frame_bytes);
            bloom_surv_draw_hud_rgba8(&surv_st, peak_hud, dec_w, dec_h);
            for (uint32_t i = 0u; i < trk_cnt; ++i) {
                if (sqr_sm[i].found) {
                    bloom_sqr_draw_ar_overlay_rgba8(peak_hud, dec_w, dec_h, &sqr_opts, &sqr_sm[i]);
                }
            }
        }
        frames++;
    }
    close(pipefd[0]);
    int st_wait = 0;
    waitpid(pid, &st_wait, 0);

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double elapsed_ms = ((double)(t1.tv_sec - t0.tv_sec) * 1e3) +
                        ((double)(t1.tv_nsec - t0.tv_nsec) * 1e-6);

    if (out_overlay_ppm && peak_hud && has_peak) {
        (void)write_rgba8_as_ppm(out_overlay_ppm, peak_hud, dec_w, dec_h);
    }

    if (out_json) {
        FILE *fp = fopen(out_json, "wb");
        if (fp) {
            fprintf(fp,
                    "{\n"
                    "  \"input\": \"%s\",\n"
                    "  \"width\": %u,\n"
                    "  \"height\": %u,\n"
                    "  \"frames\": %u,\n"
                    "  \"elapsed_ms\": %.2f,\n"
                    "  \"fps\": %.2f,\n"
                    "  \"unique_tracks\": %u,\n"
                    "  \"max_concurrent_tracks\": %u,\n"
                    "  \"tripwire_in\": %u,\n"
                    "  \"tripwire_out\": %u,\n"
                    "  \"total_alerts\": %u,\n"
                    "  \"global_alert_mask\": %u,\n"
                    "  \"sqr_detections\": %u,\n"
                    "  \"sqr_rigidity_tamper\": %s,\n"
                    "  \"alerts\": [\n",
                    in_path, dec_w, dec_h, frames, elapsed_ms,
                    (elapsed_ms > 0.0) ? ((double)frames * 1000.0 / elapsed_ms) : 0.0,
                    (surv_st.next_track_id > 0u) ? (surv_st.next_track_id - 1u) : 0u,
                    max_conc_tracks, surv_st.total_in, surv_st.total_out,
                    surv_st.total_alerts, surv_st.global_alert_mask, sqr_total,
                    sqr_tr.rigidity_tamper ? "true" : "false");
            for (uint32_t i = 0u; i < surv_st.num_alerts; ++i) {
                const BloomSurvAlert *al = &surv_st.alerts[i];
                fprintf(fp,
                        "    {\"frame\": %u, \"track_id\": %u, \"kind\": \"%s\", "
                        "\"x\": %.3f, \"y\": %.3f, \"speed\": %.3f}%s\n",
                        al->frame_idx, al->track_id, bloom_surv_alert_str(al->kind),
                        (double)al->x, (double)al->y, (double)al->speed,
                        (i + 1u < surv_st.num_alerts) ? "," : "");
            }
            fprintf(fp, "  ]\n}\n");
            fclose(fp);
        }
    }

    printf("BLOOM SURVEIL OK: frames=%u (%ux%u) %.2fms (%.1f fps) tracks=%u(max_conc=%u) "
           "in=%u out=%u alerts=%u mask=0x%02x sqr=%u tamper=%u\n",
           frames, dec_w, dec_h, elapsed_ms,
           (elapsed_ms > 0.0) ? ((double)frames * 1000.0 / elapsed_ms) : 0.0,
           (surv_st.next_track_id > 0u) ? (surv_st.next_track_id - 1u) : 0u,
           max_conc_tracks, surv_st.total_in, surv_st.total_out,
           surv_st.total_alerts, surv_st.global_alert_mask, sqr_total,
           sqr_tr.rigidity_tamper ? 1u : 0u);

    free(frame);
    free(stab_frame);
    free(gray_buf);
    free(klt);
    free(eis);
    free(peak_hud);
    return (frames > 0u) ? 0 : 1;
}

static int cmd_noneuclid(int argc, char **argv) {
    uint32_t mode = BLOOM_NE_MODE_SHOWCASE;
    uint32_t w = 1280u, h = 720u, frames = 300u, fps = 30u;
    const char *out_mp4 = "build/videos/bloom_noneuclid_s3_h3.mp4";

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "s3") == 0) mode = BLOOM_NE_MODE_S3;
            else if (strcmp(m, "h3") == 0) mode = BLOOM_NE_MODE_H3;
            else mode = BLOOM_NE_MODE_SHOWCASE;
        } else if (strcmp(argv[i], "--w") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 64u && v <= 4096u) w = v;
        } else if (strcmp(argv[i], "--h") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 64u && v <= 4096u) h = v;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 1u && v <= 3600u) frames = v;
        } else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 1u && v <= 120u) fps = v;
        } else if (strcmp(argv[i], "--out-mp4") == 0 && i + 1 < argc) {
            out_mp4 = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: bloom noneuclid [--mode s3|h3|showcase] [--w 1280] [--h 720] [--frames 300] [--fps 30] [--out-mp4 P]\n");
            return 0;
        }
    }

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bool ok = bloom_noneuclid_export_mp4_mac(mode, w, h, frames, fps, out_mp4);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = ((double)(t1.tv_sec - t0.tv_sec) * 1e3) + ((double)(t1.tv_nsec - t0.tv_nsec) * 1e-6);
    if (!ok) {
        fprintf(stderr, "[BLOOM noneuclid] Failed exporting MP4 to '%s'\n", out_mp4);
        return 1;
    }
    printf("BLOOM NONEUCLID OK: mode=%u %ux%u frames=%u fps=%u %.2fms (%.1f fps) -> %s\n",
           mode, w, h, frames, fps, ms, (ms > 0.0) ? ((double)frames * 1000.0 / ms) : 0.0, out_mp4);
    return 0;
}

static int cmd_spacetime(int argc, char **argv) {
    const char *in_path = NULL;
    const char *out_mp4 = "build/videos/bloom_spacetime4d.mp4";
    uint32_t out_w = 1280u, out_h = 720u, out_fps = 30u, max_in_frames = 240u;

    BloomSurvConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fps = 30.0f;
    cfg.bg_alpha = 0.035f;
    cfg.fg_thresh = 32.0f;
    cfg.loiter_sec = 1.5f;
    cfg.abandon_sec = 3.0f;
    cfg.speed_hazard_thresh = 0.45f;
    cfg.max_coast_frames = 8u;
    cfg.min_blob_pixels = 32u;
    cfg.min_confirm_hits = 3u;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--out-mp4") == 0 && i + 1 < argc) {
            out_mp4 = argv[++i];
        } else if (strcmp(argv[i], "--w") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 160u && v <= 4096u) out_w = v;
        } else if (strcmp(argv[i], "--h") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 120u && v <= 4096u) out_h = v;
        } else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 1u && v <= 120u) out_fps = v;
        } else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
            uint32_t v = (uint32_t)atoi(argv[++i]);
            if (v >= 2u && v <= 360u) max_in_frames = v;
        } else if (strcmp(argv[i], "--zone") == 0 && i + 1 < argc && cfg.num_zones < BLOOM_SURV_MAX_ZONES) {
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (sscanf(argv[++i], "%f,%f,%f,%f", &x0, &y0, &x1, &y1) == 4) {
                BloomSurvZone *zn = &cfg.zones[cfg.num_zones++];
                zn->x0 = x0; zn->y0 = y0; zn->x1 = x1; zn->y1 = y1; zn->kind = 0u;
            }
        } else if (strcmp(argv[i], "--tripwire") == 0 && i + 1 < argc && cfg.num_tripwires < BLOOM_SURV_MAX_TRIPWIRES) {
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (sscanf(argv[++i], "%f,%f,%f,%f", &x0, &y0, &x1, &y1) == 4) {
                BloomSurvTripwire *tw = &cfg.tripwires[cfg.num_tripwires++];
                tw->x0 = x0; tw->y0 = y0; tw->x1 = x1; tw->y1 = y1;
            }
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: bloom spacetime <in.mp4> [--zone x0,y0,x1,y1] [--tripwire x0,y0,x1,y1] [--w 1280] [--h 720] [--fps 30] [--out-mp4 P]\n");
            return 0;
        } else if (argv[i][0] != '-' && !in_path) {
            in_path = argv[i];
        }
    }

    if (!in_path) {
        fprintf(stderr, "Usage: bloom spacetime <in.mp4> [--out-mp4 P]\n");
        return 1;
    }

    uint32_t dec_w = 0u, dec_h = 0u;
    if (!probe_media_dims_ffprobe(in_path, &dec_w, &dec_h) || dec_w == 0u || dec_h == 0u) {
        dec_w = 320u;
        dec_h = 320u;
    }
    if (dec_w > 480u || dec_h > 480u) {
        if (dec_w >= dec_h) {
            dec_h = (dec_h * 480u) / dec_w;
            dec_w = 480u;
        } else {
            dec_w = (dec_w * 480u) / dec_h;
            dec_h = 480u;
        }
    }
    dec_w &= ~1u;
    dec_h &= ~1u;
    if (dec_w < 16u) dec_w = 16u;
    if (dec_h < 16u) dec_h = 16u;

    size_t pip_bytes = (size_t)dec_w * (size_t)dec_h * 4u;
    size_t gray_bytes = (size_t)dec_w * (size_t)dec_h;
    uint8_t *pip_ring = (uint8_t *)malloc(pip_bytes * (size_t)max_in_frames);
    uint8_t *stab_buf = (uint8_t *)malloc(pip_bytes);
    BloomSt4Volume *vol = (BloomSt4Volume *)calloc(1u, sizeof(BloomSt4Volume));
    BloomKltState *klt = (BloomKltState *)calloc(1u, sizeof(BloomKltState));
    BloomEisState *eis = (BloomEisState *)calloc(1u, sizeof(BloomEisState));
    uint8_t *gray_buf = (uint8_t *)malloc(gray_bytes);
    uint8_t *out_rgba = (uint8_t *)malloc((size_t)out_w * (size_t)out_h * 4u);
    if (!pip_ring || !stab_buf || !vol || !klt || !eis || !gray_buf || !out_rgba) {
        free(pip_ring);
        free(stab_buf);
        free(vol);
        free(klt);
        free(eis);
        free(gray_buf);
        free(out_rgba);
        return 1;
    }

    char scale_arg[64], maxf_arg[32];
    snprintf(scale_arg, sizeof(scale_arg), "scale=%u:%u", dec_w, dec_h);
    snprintf(maxf_arg, sizeof(maxf_arg), "%u", max_in_frames);

    int pipe_in[2];
    if (pipe(pipe_in) != 0) {
        free(pip_ring); free(stab_buf); free(vol); free(klt); free(eis); free(gray_buf); free(out_rgba);
        return 1;
    }
    pid_t dec_pid = fork();
    if (dec_pid < 0) {
        close(pipe_in[0]); close(pipe_in[1]);
        free(pip_ring); free(stab_buf); free(vol); free(klt); free(eis); free(gray_buf); free(out_rgba);
        return 1;
    }
    if (dec_pid == 0) {
        close(pipe_in[0]);
        dup2(pipe_in[1], STDOUT_FILENO);
        close(pipe_in[1]);
        const char *args[] = {
            "ffmpeg", "-v", "error", "-i", in_path,
            "-vf", scale_arg, "-frames:v", maxf_arg,
            "-f", "rawvideo", "-pix_fmt", "rgba", "-", NULL
        };
        execvp("ffmpeg", (char *const *)args);
        _exit(127);
    }
    close(pipe_in[1]);

    static BloomSurvState surv_st;
    bloom_surv_init(&surv_st, &cfg);
    cli_init_klt_eis(klt, eis);

    bloom_st4_init(vol);
    bloom_st4_set_overlay(vol,
                          cfg.num_zones > 0u,
                          cfg.num_zones > 0u ? cfg.zones[0].x0 : 0.0f,
                          cfg.num_zones > 0u ? cfg.zones[0].y0 : 0.0f,
                          cfg.num_zones > 0u ? cfg.zones[0].x1 : 0.0f,
                          cfg.num_zones > 0u ? cfg.zones[0].y1 : 0.0f,
                          cfg.num_tripwires > 0u,
                          cfg.num_tripwires > 0u ? cfg.tripwires[0].x0 : 0.0f,
                          cfg.num_tripwires > 0u ? cfg.tripwires[0].y0 : 0.0f,
                          cfg.num_tripwires > 0u ? cfg.tripwires[0].x1 : 0.0f,
                          cfg.num_tripwires > 0u ? cfg.tripwires[0].y1 : 0.0f);

    uint32_t n_vid = 0u;
    while (n_vid < max_in_frames) {
        uint8_t *dst = pip_ring + (size_t)n_vid * pip_bytes;
        size_t got = 0u;
        while (got < pip_bytes) {
            ssize_t n = read(pipe_in[0], dst + got, pip_bytes - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (got < pip_bytes) break;

        cli_stabilize_rgba8(klt, eis, gray_buf, dst, stab_buf, dec_w, dec_h);
        memcpy(dst, stab_buf, pip_bytes);

        (void)bloom_surv_step_rgba8(&surv_st, dst, dec_w, dec_h);

        float tn = (float)n_vid / (float)(max_in_frames > 1u ? (max_in_frames - 1u) : 1u);
        (void)bloom_st4_push_surv_frame(vol, &surv_st, tn);
        (void)bloom_st4_push_klt_frame(vol, klt, dst, dec_w, dec_h, tn);
        if ((n_vid % 12u) == 0u && vol->num_slices < 10u) {
            (void)bloom_st4_push_foliation_slice(vol, dst, dec_w, dec_h, tn);
        }

        bloom_surv_draw_hud_rgba8(&surv_st, dst, dec_w, dec_h);
        n_vid++;
    }
    close(pipe_in[0]);
    int st_dec = 0;
    waitpid(dec_pid, &st_dec, 0);

    if (n_vid > 1u) {
        /* Rescale recorded sample, fiber & slice timestamps tightly into [0..1]. */
        float inv_span = (float)(max_in_frames - 1u) / (float)(n_vid - 1u);
        for (uint32_t i = 0u; i < vol->num_samples; ++i) {
            float ts = vol->samples[i].t * inv_span;
            vol->samples[i].t = (ts > 1.0f) ? 1.0f : ts;
        }
        for (uint32_t i = 0u; i < vol->num_fibers; ++i) {
            float ts = vol->fibers[i].t * inv_span;
            vol->fibers[i].t = (ts > 1.0f) ? 1.0f : ts;
        }
        for (uint32_t i = 0u; i < vol->num_slices; ++i) {
            float ts = vol->slices[i].t * inv_span;
            vol->slices[i].t = (ts > 1.0f) ? 1.0f : ts;
        }
    }
    uint32_t cpa_cnt = bloom_st4_detect_cpa(vol, 0.14f, 0.08f);

    uint32_t out_frames = (n_vid >= 240u) ? n_vid : 240u;
    char dim_arg[64], fps_arg[32];
    snprintf(dim_arg, sizeof(dim_arg), "%ux%u", out_w, out_h);
    snprintf(fps_arg, sizeof(fps_arg), "%u", out_fps);

    int pipe_out[2];
    if (pipe(pipe_out) != 0 || n_vid == 0u) {
        if (n_vid > 0u) { close(pipe_out[0]); close(pipe_out[1]); }
        free(pip_ring); free(stab_buf); free(vol); free(klt); free(eis); free(gray_buf); free(out_rgba);
        return 1;
    }
    pid_t enc_pid = fork();
    if (enc_pid < 0) {
        close(pipe_out[0]); close(pipe_out[1]);
        free(pip_ring); free(stab_buf); free(vol); free(klt); free(eis); free(gray_buf); free(out_rgba);
        return 1;
    }
    if (enc_pid == 0) {
        close(pipe_out[1]);
        dup2(pipe_out[0], STDIN_FILENO);
        close(pipe_out[0]);
        const char *args[] = {
            "ffmpeg", "-y", "-v", "error",
            "-f", "rawvideo", "-pix_fmt", "rgba",
            "-s", dim_arg, "-r", fps_arg, "-i", "-",
            "-c:v", "libx264", "-pix_fmt", "yuv420p",
            "-crf", "18", "-movflags", "+faststart",
            out_mp4, NULL
        };
        execvp("ffmpeg", (char *const *)args);
        _exit(127);
    }
    close(pipe_out[0]);

    bool enc_ok = true;
    size_t out_frame_bytes = (size_t)out_w * (size_t)out_h * 4u;
    for (uint32_t f = 0u; f < out_frames; ++f) {
        float u = (out_frames > 1u) ? ((float)f / (float)(out_frames - 1u)) : 0.0f;
        uint32_t pidx = (uint32_t)(u * (float)(n_vid - 1u) + 0.5f);
        if (pidx >= n_vid) pidx = n_vid - 1u;
        const uint8_t *pip = pip_ring + (size_t)pidx * pip_bytes;

        BloomSt4Hyperplane hp;
        bloom_st4_make_oblique_slice(0.55f * sinf(u * 4.5f), -0.28f * cosf(u * 3.1f), u, &hp);
        float yaw = -0.85f + 1.70f * u;
        float pitch = 0.28f + 0.16f * sinf(u * 6.283185f);

        (void)bloom_st4_render_rgba8(vol, &hp, yaw, pitch, u, pip, dec_w, dec_h,
                                     out_rgba, out_w, out_h);

        size_t sent = 0u;
        while (sent < out_frame_bytes) {
            ssize_t w = write(pipe_out[1], out_rgba + sent, out_frame_bytes - sent);
            if (w <= 0) { enc_ok = false; break; }
            sent += (size_t)w;
        }
        if (!enc_ok) break;
    }

    close(pipe_out[1]);
    int st_enc = 0;
    waitpid(enc_pid, &st_enc, 0);

    printf("BLOOM SPACETIME4D OK: vid_frames=%u out_frames=%u (%ux%u) samples=%u fibers=%u slices=%u cpa=%u -> %s\n",
           n_vid, out_frames, out_w, out_h, vol->num_samples, vol->num_fibers, vol->num_slices, cpa_cnt, out_mp4);

    free(pip_ring);
    free(stab_buf);
    free(vol);
    free(klt);
    free(eis);
    free(gray_buf);
    free(out_rgba);
    return (enc_ok && WIFEXITED(st_enc) && WEXITSTATUS(st_enc) == 0) ? 0 : 1;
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
    if (strcmp(cmd, "surveil") == 0) {
        return cmd_surveil(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "noneuclid") == 0) {
        return cmd_noneuclid(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "spacetime") == 0) {
        return cmd_spacetime(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "lint") == 0) {
        return cmd_lint(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "preview") == 0) {
        return cmd_preview(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "sqr") == 0) {
        return cmd_sqr(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "run") == 0) {
        return cmd_run(argc - 2, argv + 2);
    }

    fprintf(stderr, "Unknown command: %s\n\n", cmd);
    print_usage(argv[0]);
    return 2;
}
