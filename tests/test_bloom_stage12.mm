#include "bloom.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <sys/stat.h>
#include <vector>

static bool file_nonempty(const char *path) {
    struct stat st{};
    return stat(path, &st) == 0 && st.st_size > 0;
}

static void test_shadow_and_vfx(void) {
    printf("[stage12] 1/3 Shadow map + GPU Particle VFX + Idle Zero-Submit...\n");
    BloomGpu *gpu = bloom_gpu_create(nullptr, nullptr);
    assert(gpu != nullptr);

    BloomScene *sc = bloom_scene_create();
    assert(sc != nullptr);

    BloomCamController cam_ctrl{};
    const float cam_tgt[3] = {0.0f, 0.6f, 0.0f};
    bloom_cam_init_orbit(&cam_ctrl, cam_tgt, 0.55f, 0.45f, 7.2f);
    BloomCamera cam = bloom_cam_step(&cam_ctrl, 0.0f);
    bloom_scene_set_camera(sc, &cam);

    BloomLight32 dir_light{};
    dir_light.kind = BLOOM_LIGHT_DIR;
    dir_light.pos_or_dir[0] = -0.5f; dir_light.pos_or_dir[1] = -0.8f; dir_light.pos_or_dir[2] = 0.3f;
    dir_light.rgba8_color = BLOOM_RGBA(255, 245, 228, 255);
    dir_light.intensity = 2.8f;
    bloom_scene_add_light(sc, &dir_light);

    BloomMaterial32 mat_floor{};
    mat_floor.base_rgba8 = BLOOM_RGBA(70, 92, 120, 255);
    mat_floor.metallic_f16 = bloom_f32_to_f16(0.1f);
    mat_floor.roughness_f16 = bloom_f32_to_f16(0.6f);
    mat_floor.ao_f16 = bloom_f32_to_f16(1.0f);
    mat_floor.normal_scale_f16 = bloom_f32_to_f16(1.0f);
    mat_floor.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t m_floor = bloom_scene_add_material(sc, &mat_floor);

    BloomMaterial32 mat_box = mat_floor;
    mat_box.base_rgba8 = BLOOM_RGBA(230, 140, 64, 255);
    uint16_t m_box = bloom_scene_add_material(sc, &mat_box);

    BloomMeshBuilder mb{};
    bloom_mb_init(&mb);
    bloom_mb_add_plane_grid(&mb, 10.0f, 10.0f, 4u, 4u, (uint8_t)m_floor);
    float c0[3], s0[3];
    uint16_t tpl_floor = bloom_mb_commit_template(&mb, sc, "st12_floor", c0, s0);
    bloom_mb_free(&mb);
    assert(tpl_floor != UINT16_MAX);

    bloom_mb_init(&mb);
    bloom_mb_add_box(&mb, 1.4f, 2.2f, 1.4f, (uint8_t)m_box);
    float c1[3], s1[3];
    uint16_t tpl_box = bloom_mb_commit_template(&mb, sc, "st12_box", c1, s1);
    bloom_mb_free(&mb);
    assert(tpl_box != UINT16_MAX);

    const float q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    BloomHandle h_floor = bloom_scene_spawn_object(sc, "floor", tpl_floor, c0, q_id, s0, BLOOM_RGBA(255, 255, 255, 255), nullptr);
    float box_pos[3] = {c1[0], c1[1] + 1.1f, c1[2]};
    BloomHandle h_caster = bloom_scene_spawn_object(sc, "caster", tpl_box, box_pos, q_id, s1, BLOOM_RGBA(255, 255, 255, 255), nullptr);
    assert(h_floor != BLOOM_HANDLE_NULL && h_caster != BLOOM_HANDLE_NULL);
    assert(bloom_scene_set_object_material(sc, h_floor, m_floor));
    assert(bloom_scene_set_object_material(sc, h_caster, m_box));

    BloomShadowConfig sh_off = bloom_shadow_default_config();
    sh_off.enabled = false;
    bloom_gpu_set_shadow(gpu, &sh_off);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, false));
    uint32_t chk_no_sh = bloom_gpu_headless_checksum(gpu);

    BloomShadowConfig sh_on = bloom_shadow_default_config();
    sh_on.enabled = true;
    sh_on.resolution = 2048u;
    sh_on.ortho_extent = 10.0f;
    bloom_gpu_set_shadow(gpu, &sh_on);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, true));
    uint32_t chk_with_sh = bloom_gpu_headless_checksum(gpu);
    BloomGpuStats st_sh = bloom_gpu_get_stats(gpu);
    assert(st_sh.shadow_active);
    assert(st_sh.shadow_res == 2048u);
    assert(chk_with_sh != chk_no_sh);

    /* GPU VFX burst + temporal motion + decay back to Idle Zero-Submit */
    BloomVfxBurstDesc burst{};
    burst.pos[0] = 0.0f; burst.pos[1] = 2.5f; burst.pos[2] = 0.0f;
    burst.vel[0] = 0.0f; burst.vel[1] = 2.0f; burst.vel[2] = 0.0f;
    burst.spread = 1.2f;
    burst.speed_min = 1.0f;
    burst.speed_max = 3.0f;
    burst.life_min = 0.25f;
    burst.life_max = 0.40f;
    burst.size_start = 0.16f;
    burst.size_end = 0.04f;
    burst.rgba_start = BLOOM_RGBA(255, 210, 90, 255);
    burst.rgba_end = BLOOM_RGBA(64, 210, 255, 0);
    burst.count = 96u;
    burst.gravity = -4.0f;
    burst.drag = 1.0f;
    burst.emissive_boost = 2.5f;
    burst.additive = true;

    bloom_gpu_vfx_emit_burst(gpu, &burst);
    assert(bloom_gpu_vfx_active_count(gpu) == 96u);
    bloom_gpu_vfx_step(gpu, 0.02f);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, false));
    uint32_t chk_vfx1 = bloom_gpu_headless_checksum(gpu);

    bloom_gpu_vfx_step(gpu, 0.12f);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, false));
    uint32_t chk_vfx2 = bloom_gpu_headless_checksum(gpu);
    assert(chk_vfx1 != chk_vfx2);

    /* Advance beyond max particle lifetime so VFX returns to 0 active particles */
    for (int i = 0; i < 12; ++i) {
        bloom_gpu_vfx_step(gpu, 0.05f);
    }
    assert(bloom_gpu_vfx_active_count(gpu) == 0u);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, false));
    BloomGpuStats st_idle0 = bloom_gpu_get_stats(gpu);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, false));
    BloomGpuStats st_idle1 = bloom_gpu_get_stats(gpu);
    assert(st_idle1.submitted_cbs == st_idle0.submitted_cbs);
    assert(st_idle1.idle_skipped_frames == st_idle0.idle_skipped_frames + 1u);

    bloom_scene_destroy(sc);
    bloom_gpu_destroy(gpu);
    printf("  PASS: shadow_chk=[0x%08x->0x%08x] vfx_chk=[0x%08x->0x%08x] idle_skipped=%llu\n",
           chk_no_sh, chk_with_sh, chk_vfx1, chk_vfx2, (unsigned long long)st_idle1.idle_skipped_frames);
}

static void test_headless_audio(void) {
    printf("[stage12] 2/3 Headless C17 Audio synth + WAV writer...\n");
    BloomAudio *audio = bloom_audio_create(true);
    assert(audio != nullptr);

    BloomAudioEvent e0{BLOOM_AUDIO_IMPULSE_HIT, 1u, 0.75f, -0.35f, 1.0f};
    BloomAudioEvent e1{BLOOM_AUDIO_CHIME_COLLECT, 2u, 0.65f, 0.25f, 1.15f};
    BloomAudioEvent e2{BLOOM_AUDIO_ALERT_HAZARD, 3u, 0.60f, 0.0f, 0.95f};
    assert(bloom_audio_push(audio, &e0));
    assert(bloom_audio_push(audio, &e1));
    assert(bloom_audio_push(audio, &e2));

    const uint32_t frames = 2400u; /* 50ms at 48kHz */
    std::vector<float> pcm((size_t)frames * 2u, 0.0f);
    uint32_t active_after = bloom_audio_render_pcm(audio, pcm.data(), frames);
    assert(active_after == 3u);

    double sq = 0.0;
    for (float s : pcm) sq += (double)s * (double)s;
    double rms = sqrt(sq / (double)pcm.size());
    assert(rms > 0.01);

    BloomAudioStats ast = bloom_audio_get_stats(audio);
    assert(ast.headless);
    assert(ast.events_pushed == 3u);
    assert(ast.samples_rendered == frames);

    assert(bloom_audio_write_wav(pcm.data(), frames, 48000u, "build/test_stage12_audio.wav"));
    assert(file_nonempty("build/test_stage12_audio.wav"));

    bloom_audio_destroy(audio);
    printf("  PASS: rms=%.4f events=%llu wav=build/test_stage12_audio.wav\n",
           rms, (unsigned long long)ast.events_pushed);
}

static void test_bscene_script_render(void) {
    printf("[stage12] 3/3 .bscene.json render -> PPM + MP4 + WAV + Grounded QA...\n");
    BloomScriptRenderOpts opts{};
    opts.width = 640u;
    opts.height = 360u;
    opts.frames = 18u;
    opts.fps = 30u;
    opts.out_ppm = "build/test_stage12.ppm";
    opts.out_mp4 = "build/test_stage12.mp4";
    opts.out_wav = "build/test_stage12.wav";
    opts.out_grounded_json = "build/test_stage12_qa.json";

    BloomScriptRenderStats st{};
    bool ok = bloom_script_render_file("examples/sample_stage12.bscene.json", &opts, &st);
    assert(ok);
    assert(st.frames_rendered == 18u);
    assert(st.first_checksum != 0u);
    assert(st.first_checksum != st.last_checksum);
    assert(st.shadow_active);
    assert(st.postfx_active);
    assert(st.visible_entities > 0u);
    assert(st.occluded_ui_count == 0u);
    assert(st.audio_events >= 2u);
    assert(st.audio_peak_rms > 0.005f);

    assert(file_nonempty("build/test_stage12.ppm"));
    assert(file_nonempty("build/test_stage12.mp4"));
    assert(file_nonempty("build/test_stage12.wav"));
    assert(file_nonempty("build/test_stage12_qa.json"));

    printf("  PASS: frames=%u chk=[0x%08x->0x%08x] visible=%u occluded_ui=%u audio_ev=%u rms=%.4f\n",
           st.frames_rendered, st.first_checksum, st.last_checksum,
           st.visible_entities, st.occluded_ui_count, st.audio_events, st.audio_peak_rms);
}

int main(void) {
    test_shadow_and_vfx();
    test_headless_audio();
    test_bscene_script_render();
    printf("ALL BLOOM STAGE 1/2 TESTS PASSED!\n");
    return 0;
}
