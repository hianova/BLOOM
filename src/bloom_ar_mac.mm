#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurface.h>

#include "bloom.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

@interface BloomSqrCaptureDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@end

struct BloomSqrLiveCtx {
    uint32_t req_w = 1280u;
    uint32_t req_h = 720u;
    uint32_t max_frames = 0u;
    bool     headless = false;
    float    fx = 0.0f;
    float    fy = 0.0f;

    /* AVFoundation capture state */
    AVCaptureSession          *session = nil;
    AVCaptureVideoDataOutput  *output = nil;
    BloomSqrCaptureDelegate   *delegate = nil;
    dispatch_queue_t           cap_queue = nil;
    bool                       cam_active = false;

    std::mutex           cap_mtx;
    std::vector<uint8_t> cap_rgba;
    uint32_t             cap_w = 0u;
    uint32_t             cap_h = 0u;
    uint64_t             cap_seq = 0u;

    /* Metal / BLOOM render & HUD state */
    BloomGpu    *gpu = nullptr;
    BloomScene  *scene = nullptr;
    IOSurfaceRef io_surf = nullptr;
    uint32_t     surf_w = 0u;
    uint32_t     surf_h = 0u;

    BloomHandle h_sprite = BLOOM_HANDLE_NULL;
    BloomHandle h_hud_src = BLOOM_HANDLE_NULL;
    BloomHandle h_hud_tag = BLOOM_HANDLE_NULL;
    BloomHandle h_hud_pos = BLOOM_HANDLE_NULL;
    BloomHandle h_hud_rot = BLOOM_HANDLE_NULL;

    std::vector<uint8_t> work_rgba;
    uint8_t              synth_matrix[BLOOM_SQR_MATRIX_CELLS]{};
    std::vector<uint8_t> synth_tag_rgba;
    uint32_t             synth_tag_dim = 0u;
    bool                 synth_ready = false;

    uint32_t frames_rendered = 0u;
    uint32_t detections_total = 0u;
    double   fps_ema = 30.0;
    uint32_t last_checksum = 0u;
    bool     stop_requested = false;

    BloomSqrTracker                 sqr_tracker{};
    std::unique_ptr<BloomSurvState> surv_state;
};

static BloomSqrLiveCtx *g_active_ctx = nullptr;

@implementation BloomSqrCaptureDelegate
- (void)captureOutput:(AVCaptureOutput *)output
didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
       fromConnection:(AVCaptureConnection *)connection {
    (void)output;
    (void)connection;
    BloomSqrLiveCtx *ctx = g_active_ctx;
    if (!ctx) return;

    CVImageBufferRef img = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!img) return;
    if (CVPixelBufferLockBaseAddress(img, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return;

    size_t w = CVPixelBufferGetWidth(img);
    size_t h = CVPixelBufferGetHeight(img);
    size_t bpr = CVPixelBufferGetBytesPerRow(img);
    const uint8_t *src = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(img));
    if (src && w > 0u && h > 0u && w <= 4096u && h <= 4096u) {
        std::lock_guard<std::mutex> lk(ctx->cap_mtx);
        ctx->cap_rgba.resize(w * h * 4u);
        uint8_t *dst = ctx->cap_rgba.data();
        for (size_t y = 0u; y < h; ++y) {
            const uint8_t *srow = src + y * bpr;
            uint8_t *drow = dst + y * w * 4u;
            for (size_t x = 0u; x < w; ++x) {
                drow[x * 4u + 0u] = srow[x * 4u + 2u];
                drow[x * 4u + 1u] = srow[x * 4u + 1u];
                drow[x * 4u + 2u] = srow[x * 4u + 0u];
                drow[x * 4u + 3u] = 255u;
            }
        }
        ctx->cap_w = static_cast<uint32_t>(w);
        ctx->cap_h = static_cast<uint32_t>(h);
        ctx->cap_seq++;
    }
    CVPixelBufferUnlockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
}
@end

static void ar_measure_cb(void *userdata, const char *utf8, float font_px,
                          float max_width, float *out_w, float *out_h) {
    BloomAtlas *atlas = static_cast<BloomAtlas *>(userdata);
    bloom_atlas_measure_text(atlas, utf8, font_px, max_width, out_w, out_h);
}

static bool init_camera_capture(BloomSqrLiveCtx *ctx) {
    if (!ctx) return false;
    AVAuthorizationStatus auth = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    if (auth == AVAuthorizationStatusDenied || auth == AVAuthorizationStatusRestricted) {
        return false;
    }
    if (ctx->headless && auth != AVAuthorizationStatusAuthorized) {
        /* Never block headless/CI on a GUI TCC permission dialog. */
        return false;
    }

    AVCaptureDevice *dev = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
    if (!dev) return false;

    NSError *err = nil;
    AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:dev error:&err];
    if (!input || err) return false;

    AVCaptureSession *session = [[AVCaptureSession alloc] init];
    if (ctx->req_w >= 1000u && [session canSetSessionPreset:AVCaptureSessionPreset1280x720]) {
        session.sessionPreset = AVCaptureSessionPreset1280x720;
    } else if ([session canSetSessionPreset:AVCaptureSessionPreset640x480]) {
        session.sessionPreset = AVCaptureSessionPreset640x480;
    }
    if (![session canAddInput:input]) return false;
    [session addInput:input];

    AVCaptureVideoDataOutput *output = [[AVCaptureVideoDataOutput alloc] init];
    output.videoSettings = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA)
    };
    output.alwaysDiscardsLateVideoFrames = YES;
    if (![session canAddOutput:output]) return false;
    [session addOutput:output];

    BloomSqrCaptureDelegate *del = [[BloomSqrCaptureDelegate alloc] init];
    dispatch_queue_t q = dispatch_queue_create("bloom.sqr.capture", DISPATCH_QUEUE_SERIAL);
    [output setSampleBufferDelegate:del queue:q];

    ctx->session = session;
    ctx->output = output;
    ctx->delegate = del;
    ctx->cap_queue = q;
    g_active_ctx = ctx;

    [session startRunning];
    ctx->cam_active = session.isRunning ? true : false;
    return ctx->cam_active;
}

static void stop_camera_capture(BloomSqrLiveCtx *ctx) {
    if (!ctx) return;
    if (ctx->output) {
        [ctx->output setSampleBufferDelegate:nil queue:nullptr];
    }
    if (ctx->session && ctx->session.isRunning) {
        [ctx->session stopRunning];
    }
    if (g_active_ctx == ctx) g_active_ctx = nullptr;
    ctx->output = nil;
    ctx->session = nil;
    ctx->delegate = nil;
    ctx->cap_queue = nil;
    ctx->cam_active = false;
}

static void ensure_synth_tag(BloomSqrLiveCtx *ctx, uint32_t frame_w, uint32_t frame_h) {
    uint32_t min_dim = std::min(frame_w, frame_h);
    uint32_t mod_px = std::clamp(min_dim / 32u, 4u, 20u);
    uint32_t tag_dim = BLOOM_SQR_RENDER_DIM * mod_px;
    if (ctx->synth_ready && ctx->synth_tag_dim == tag_dim) return;

    BloomSpatialQrPayload p{};
    p.magic_ver = BLOOM_SQR_MAGIC_VER;
    p.env_policy = bloom_sqr_pack_env_policy(4u, 0u);
    p.tag_id = 42u;
    p.phys_size_mm = 120u;
    p.affordance_flags = 0x05u;
    p.bbox_half_mm[0] = 60u;
    p.bbox_half_mm[1] = 60u;
    p.bbox_half_mm[2] = 60u;
    bloom_sqr_encode(&p, ctx->synth_matrix);

    ctx->synth_tag_rgba.assign((size_t)tag_dim * (size_t)tag_dim * 4u, 255u);
    bloom_sqr_render_rgba8(ctx->synth_matrix, mod_px, ctx->synth_tag_rgba.data(), tag_dim);
    ctx->synth_tag_dim = tag_dim;
    ctx->synth_ready = true;
}

static void render_synthetic_frame(BloomSqrLiveCtx *ctx, uint32_t w, uint32_t h, uint32_t frame_idx) {
    ensure_synth_tag(ctx, w, h);
    ctx->work_rgba.resize((size_t)w * (size_t)h * 4u);
    uint8_t *dst = ctx->work_rgba.data();

    for (uint32_t y = 0u; y < h; ++y) {
        bool grid_y = ((y % 48u) == 0u);
        uint8_t *row = dst + (size_t)y * (size_t)w * 4u;
        for (uint32_t x = 0u; x < w; ++x) {
            bool grid = grid_y || ((x % 48u) == 0u);
            row[x * 4u + 0u] = grid ? 26u : 16u;
            row[x * 4u + 1u] = grid ? 34u : 22u;
            row[x * 4u + 2u] = grid ? 48u : 32u;
            row[x * 4u + 3u] = 255u;
        }
    }

    uint32_t td = ctx->synth_tag_dim;
    if (td < w && td < h) {
        float phase = (float)frame_idx * 0.25f;
        int32_t ox = (int32_t)((w - td) / 2u) + (int32_t)lroundf(sinf(phase) * (float)w * 0.04f);
        int32_t oy = (int32_t)((h - td) / 2u) + (int32_t)lroundf(cosf(phase * 0.7f) * (float)h * 0.03f);
        ox = std::clamp(ox, 8, (int32_t)(w - td - 8u));
        oy = std::clamp(oy, 8, (int32_t)(h - td - 8u));
        for (uint32_t ty = 0u; ty < td; ++ty) {
            uint8_t *drow = dst + ((size_t)(oy + (int32_t)ty) * (size_t)w + (size_t)ox) * 4u;
            const uint8_t *srow = ctx->synth_tag_rgba.data() + (size_t)ty * (size_t)td * 4u;
            memcpy(drow, srow, (size_t)td * 4u);
        }
    }
}

static bool ensure_iosurface_for_frame(BloomSqrLiveCtx *ctx, uint32_t w, uint32_t h) {
    if (!ctx || !ctx->gpu || w == 0u || h == 0u) return false;
    if (ctx->io_surf && ctx->surf_w == w && ctx->surf_h == h) return true;

    if (ctx->io_surf) {
        bloom_gpu_set_external_iosurface(ctx->gpu, nullptr);
        CFRelease(ctx->io_surf);
        ctx->io_surf = nullptr;
    }

    size_t bpr = (size_t)w * 4u;
    size_t alloc_sz = bpr * (size_t)h;
    NSDictionary *props = @{
        (id)kIOSurfaceWidth:           @(w),
        (id)kIOSurfaceHeight:          @(h),
        (id)kIOSurfaceBytesPerElement: @(4),
        (id)kIOSurfaceBytesPerRow:     @(bpr),
        (id)kIOSurfaceAllocSize:       @(alloc_sz),
        (id)kIOSurfacePixelFormat:     @((uint32_t)kCVPixelFormatType_32BGRA)
    };
    ctx->io_surf = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    if (!ctx->io_surf) return false;
    ctx->surf_w = w;
    ctx->surf_h = h;
    return bloom_gpu_set_external_iosurface(ctx->gpu, ctx->io_surf);
}

static void upload_rgba_to_iosurface(BloomSqrLiveCtx *ctx, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!ensure_iosurface_for_frame(ctx, w, h)) return;
    if (IOSurfaceLock(ctx->io_surf, 0, nullptr) != kIOReturnSuccess) return;
    uint8_t *base = static_cast<uint8_t *>(IOSurfaceGetBaseAddress(ctx->io_surf));
    size_t dst_bpr = IOSurfaceGetBytesPerRow(ctx->io_surf);
    if (base) {
        for (uint32_t y = 0u; y < h; ++y) {
            const uint8_t *srow = rgba + (size_t)y * (size_t)w * 4u;
            uint8_t *drow = base + (size_t)y * dst_bpr;
            for (uint32_t x = 0u; x < w; ++x) {
                drow[x * 4u + 0u] = srow[x * 4u + 2u];
                drow[x * 4u + 1u] = srow[x * 4u + 1u];
                drow[x * 4u + 2u] = srow[x * 4u + 0u];
                drow[x * 4u + 3u] = 255u;
            }
        }
    }
    IOSurfaceUnlock(ctx->io_surf, 0, nullptr);
}

static bool build_ar_scene(BloomSqrLiveCtx *ctx, uint32_t vp_w, uint32_t vp_h) {
    ctx->scene = bloom_scene_create();
    if (!ctx->scene || !ctx->gpu) return false;
    bloom_scene_set_text_measurer(ctx->scene, ar_measure_cb, bloom_gpu_get_atlas(ctx->gpu));

    BloomUiNodeDesc sp{};
    sp.id = "sqr_cam_feed";
    sp.parent = BLOOM_HANDLE_NULL;
    sp.kind = BLOOM_UI_SPRITE;
    sp.pos_absolute = true;
    sp.x = 0.0f;
    sp.y = 0.0f;
    sp.w = static_cast<float>(vp_w);
    sp.h = static_cast<float>(vp_h);
    sp.sprite_uv_unorm16[0] = 0u;
    sp.sprite_uv_unorm16[1] = 0u;
    sp.sprite_uv_unorm16[2] = 65535u;
    sp.sprite_uv_unorm16[3] = 65535u;
    sp.sprite_tint_rgba8 = 0xFFFFFFFFu;
    sp.sprite_tex_id = 1u;
    ctx->h_sprite = bloom_scene_add_ui(ctx->scene, &sp);

    BloomTheme dark = bloom_theme_dark();
    dark.bg_surface = BLOOM_RGBA(0x0D, 0x14, 0x20, 0xD8);
    dark.border_subtle = BLOOM_RGBA(0x38, 0xD0, 0xFF, 0xC8);
    BloomHandle hud = bloom_kit_panel(ctx->scene, &dark, BLOOM_HANDLE_NULL, "sqr_pose_hud",
                                      "BLOOM Spatial-QR 6-DoF AR",
                                      16.0f, 16.0f, 460.0f, 180.0f, BLOOM_FLEX_COL);

    BloomUiNodeDesc lbl{};
    lbl.parent = hud;
    lbl.kind = BLOOM_UI_TEXT;
    lbl.h = 24.0f;
    lbl.font_px = 14.0f;
    lbl.text_rgba8 = BLOOM_RGBA(0xE8, 0xF4, 0xFF, 0xFF);

    lbl.id = "sqr_hud_src";
    lbl.label = "SRC: initializing...";
    ctx->h_hud_src = bloom_scene_add_ui(ctx->scene, &lbl);

    lbl.id = "sqr_hud_tag";
    lbl.label = "TAG: scanning for SQR1...";
    ctx->h_hud_tag = bloom_scene_add_ui(ctx->scene, &lbl);

    lbl.id = "sqr_hud_pos";
    lbl.label = "POS: --";
    ctx->h_hud_pos = bloom_scene_add_ui(ctx->scene, &lbl);

    lbl.id = "sqr_hud_rot";
    lbl.label = "ROT: --";
    ctx->h_hud_rot = bloom_scene_add_ui(ctx->scene, &lbl);

    return ctx->h_sprite != BLOOM_HANDLE_NULL && hud != BLOOM_HANDLE_NULL;
}

static void process_ar_frame(BloomSqrLiveCtx *ctx, double dt_sec, uint32_t vp_w, uint32_t vp_h) {
    if (!ctx || !ctx->gpu || !ctx->scene) return;
    if (dt_sec > 0.0005 && dt_sec < 1.0) {
        double inst_fps = 1.0 / dt_sec;
        ctx->fps_ema = ctx->fps_ema * 0.85 + inst_fps * 0.15;
    }

    uint32_t fw = ctx->req_w;
    uint32_t fh = ctx->req_h;
    bool using_cam = false;

    {
        std::lock_guard<std::mutex> lk(ctx->cap_mtx);
        if (ctx->cap_seq > 0u && ctx->cap_w > 0u && ctx->cap_h > 0u &&
            ctx->cap_rgba.size() == (size_t)ctx->cap_w * (size_t)ctx->cap_h * 4u) {
            fw = ctx->cap_w;
            fh = ctx->cap_h;
            ctx->work_rgba = ctx->cap_rgba;
            using_cam = true;
        }
    }
    if (!using_cam) {
        render_synthetic_frame(ctx, fw, fh, ctx->frames_rendered);
    }

    BloomSpatialQrDetectOpts opts{};
    opts.fx = ctx->fx;
    opts.fy = ctx->fy;
    opts.cx = 0.5f * static_cast<float>(fw);
    opts.cy = 0.5f * static_cast<float>(fh);
    opts.max_detections = BLOOM_SQR_MAX_DETECTIONS;

    BloomSpatialQrDetection raw_dets[BLOOM_SQR_MAX_DETECTIONS]{};
    BloomSpatialQrDetection dets[BLOOM_SQR_MAX_DETECTIONS]{};
    uint32_t raw_cnt = 0u;
    bloom_sqr_detect_and_decode(ctx->work_rgba.data(), fw, fh, &opts,
                                raw_dets, BLOOM_SQR_MAX_DETECTIONS, &raw_cnt);
    uint32_t det_cnt = bloom_sqr_tracker_update(&ctx->sqr_tracker, raw_dets, raw_cnt,
                                                dets, BLOOM_SQR_MAX_DETECTIONS);
    if (ctx->surv_state) {
        bloom_surv_step_rgba8(ctx->surv_state.get(), ctx->work_rgba.data(), fw, fh);
        bloom_surv_draw_hud_rgba8(ctx->surv_state.get(), ctx->work_rgba.data(), fw, fh);
    }
    for (uint32_t i = 0u; i < det_cnt; ++i) {
        bloom_sqr_draw_ar_overlay_rgba8(ctx->work_rgba.data(), fw, fh, &opts, &dets[i]);
    }
    ctx->detections_total += raw_cnt;

    upload_rgba_to_iosurface(ctx, ctx->work_rgba.data(), fw, fh);
    bloom_scene_set_ui_rect(ctx->scene, ctx->h_sprite, 0.0f, 0.0f,
                            static_cast<float>(vp_w), static_cast<float>(vp_h));

    char buf[128];
    uint32_t surv_trk = ctx->surv_state ? ctx->surv_state->active_tracks : 0u;
    uint32_t surv_al = ctx->surv_state ? ctx->surv_state->total_alerts : 0u;
    snprintf(buf, sizeof(buf), "SRC:%s %ux%u FPS:%.0f SQR:%u SurvTrk:%u Al:%u%s",
             using_cam ? "Cam" : "Syn", fw, fh, ctx->fps_ema, det_cnt, surv_trk, surv_al,
             ctx->sqr_tracker.rigidity_tamper ? " TAMPER!" : "");
    bloom_scene_set_ui_label(ctx->scene, ctx->h_hud_src, buf);

    if (det_cnt > 0u) {
        const BloomSpatialQrDetection &d = dets[0];
        const float kRadToDeg = 180.0f / 3.14159265359f;
        snprintf(buf, sizeof(buf), "TAG #%u | %umm | Aff:0x%04x | ECC:%u",
                 d.payload.tag_id, d.payload.phys_size_mm,
                 d.payload.affordance_flags, d.ecc_errors_corrected);
        bloom_scene_set_ui_label(ctx->scene, ctx->h_hud_tag, buf);

        snprintf(buf, sizeof(buf), "POS(m): X=%+.3f Y=%+.3f Z=%+.3f | Err:%.2fpx",
                 d.pos_m[0], d.pos_m[1], d.pos_m[2], d.reproj_err_px);
        bloom_scene_set_ui_label(ctx->scene, ctx->h_hud_pos, buf);

        snprintf(buf, sizeof(buf), "YPR(deg): %+.1f/%+.1f/%+.1f | E:%u P:%u",
                 d.euler_ypr[0] * kRadToDeg, d.euler_ypr[1] * kRadToDeg,
                 d.euler_ypr[2] * kRadToDeg,
                 bloom_sqr_env_kind(&d.payload),
                 bloom_sqr_policy_action(&d.payload));
        bloom_scene_set_ui_label(ctx->scene, ctx->h_hud_rot, buf);
    } else {
        bloom_scene_set_ui_label(ctx->scene, ctx->h_hud_tag, "TAG: scanning for SQR1...");
        bloom_scene_set_ui_label(ctx->scene, ctx->h_hud_pos, "POS(m): --");
        bloom_scene_set_ui_label(ctx->scene, ctx->h_hud_rot, "YPR(deg): --");
    }

    bloom_scene_mark_dirty(ctx->scene);
    ctx->frames_rendered++;
}

static void ar_on_init(void *ud, void *ca_metal_layer, uint32_t vp_w, uint32_t vp_h) {
    BloomSqrLiveCtx *ctx = static_cast<BloomSqrLiveCtx *>(ud);
    ctx->gpu = bloom_gpu_create(ca_metal_layer, nullptr);
    if (!ctx->gpu) return;
    build_ar_scene(ctx, vp_w, vp_h);
    init_camera_capture(ctx);
}

static void ar_on_frame(void *ud, double dt_sec, uint32_t vp_w, uint32_t vp_h) {
    BloomSqrLiveCtx *ctx = static_cast<BloomSqrLiveCtx *>(ud);
    if (!ctx || ctx->stop_requested || !ctx->gpu || !ctx->scene) return;
    process_ar_frame(ctx, dt_sec, vp_w, vp_h);
    bloom_gpu_render_drawable(ctx->gpu, ctx->scene, vp_w, vp_h, true);

    if (ctx->max_frames > 0u && ctx->frames_rendered >= ctx->max_frames) {
        ctx->stop_requested = true;
        [NSApp stop:nil];
        NSEvent *ev = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                          location:NSZeroPoint modifierFlags:0 timestamp:0
                                      windowNumber:0 context:nil subtype:0 data1:0 data2:0];
        [NSApp postEvent:ev atStart:YES];
    }
}

static void ar_on_input(void *ud, const BloomInputEvent *ev) {
    BloomSqrLiveCtx *ctx = static_cast<BloomSqrLiveCtx *>(ud);
    if (ctx && ctx->scene) bloom_scene_handle_input(ctx->scene, ev);
}

static void ar_on_shutdown(void *ud) {
    BloomSqrLiveCtx *ctx = static_cast<BloomSqrLiveCtx *>(ud);
    if (!ctx) return;
    stop_camera_capture(ctx);
    if (ctx->io_surf) {
        if (ctx->gpu) bloom_gpu_set_external_iosurface(ctx->gpu, nullptr);
        CFRelease(ctx->io_surf);
        ctx->io_surf = nullptr;
    }
    if (ctx->scene) { bloom_scene_destroy(ctx->scene); ctx->scene = nullptr; }
    if (ctx->gpu) { bloom_gpu_destroy(ctx->gpu); ctx->gpu = nullptr; }
}

int bloom_sqr_live_mac(uint32_t width, uint32_t height, uint32_t max_frames,
                       bool headless, float fx, float fy) {
    BloomSqrLiveCtx ctx{};
    ctx.req_w = std::clamp(width > 0u ? width : 1280u, 160u, 3840u);
    ctx.req_h = std::clamp(height > 0u ? height : 720u, 120u, 2160u);
    ctx.max_frames = (headless && max_frames == 0u) ? 5u : max_frames;
    ctx.headless = headless;
    ctx.fx = fx;
    ctx.fy = fy;
    bloom_sqr_tracker_init(&ctx.sqr_tracker, 0.45f, 0.40f, 8u);
    ctx.surv_state = std::make_unique<BloomSurvState>();
    BloomSurvConfig scfg{};
    scfg.fps = 30.0f;
    scfg.bg_alpha = 0.04f;
    scfg.fg_thresh = 24.0f;
    scfg.loiter_sec = 2.0f;
    scfg.abandon_sec = 3.5f;
    scfg.speed_hazard_thresh = 0.45f;
    scfg.max_coast_frames = 8u;
    scfg.min_blob_pixels = 10u;
    scfg.num_zones = 1u;
    scfg.zones[0] = {0.20f, 0.25f, 0.80f, 0.85f, 0u, {0}};
    scfg.num_tripwires = 1u;
    scfg.tripwires[0] = {0.50f, 0.10f, 0.50f, 0.90f, 0u, 0u};
    bloom_surv_init(ctx.surv_state.get(), &scfg);

    if (headless) {
        @autoreleasepool {
            ctx.gpu = bloom_gpu_create(nullptr, nullptr);
            if (!ctx.gpu || !build_ar_scene(&ctx, ctx.req_w, ctx.req_h)) {
                ar_on_shutdown(&ctx);
                fprintf(stderr, "[BLOOM sqr live] Headless Metal init failed\n");
                return 1;
            }
            init_camera_capture(&ctx);
            for (uint32_t f = 0u; f < ctx.max_frames; ++f) {
                process_ar_frame(&ctx, 1.0 / 30.0, ctx.req_w, ctx.req_h);
                if (!bloom_gpu_render_headless(ctx.gpu, ctx.scene, ctx.req_w, ctx.req_h, true)) {
                    ar_on_shutdown(&ctx);
                    fprintf(stderr, "[BLOOM sqr live] Headless render failed at frame %u\n", f);
                    return 1;
                }
                ctx.last_checksum = bloom_gpu_headless_checksum(ctx.gpu);
            }
            bool cam_used = ctx.cam_active;
            ar_on_shutdown(&ctx);
            if (ctx.last_checksum == 0u) {
                fprintf(stderr, "[BLOOM sqr live] Headless checksum was 0\n");
                return 1;
            }
            printf("BLOOM SQR LIVE OK (headless): frames=%u dim=%ux%u src=%s detections=%u chk=0x%08x\n",
                   ctx.frames_rendered, ctx.req_w, ctx.req_h,
                   cam_used ? "AVFoundation" : "Synthetic",
                   ctx.detections_total, ctx.last_checksum);
            return 0;
        }
    }

    BloomHostCallbacks cbs{};
    cbs.on_init = ar_on_init;
    cbs.on_frame = ar_on_frame;
    cbs.on_input = ar_on_input;
    cbs.on_shutdown = ar_on_shutdown;
    cbs.userdata = &ctx;
    int rc = bloom_host_run_cocoa("BLOOM Spatial-QR 6-DoF AR", ctx.req_w, ctx.req_h, &cbs);
    printf("BLOOM SQR LIVE OK: frames=%u dim=%ux%u detections=%u\n",
           ctx.frames_rendered, ctx.req_w, ctx.req_h, ctx.detections_total);
    return rc;
}
