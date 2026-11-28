#include "bloom.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

static void make_solid_tex(std::vector<uint8_t> &px, uint32_t dim, uint8_t r, uint8_t g, uint8_t b) {
    px.resize((size_t)dim * dim * 4u);
    for (size_t i = 0u; i < (size_t)dim * dim; ++i) {
        px[i * 4u + 0u] = r;
        px[i * 4u + 1u] = g;
        px[i * 4u + 2u] = b;
        px[i * 4u + 3u] = 255u;
    }
}

static void make_checker_tex(std::vector<uint8_t> &px, uint32_t dim) {
    px.resize((size_t)dim * dim * 4u);
    for (uint32_t y = 0u; y < dim; ++y) {
        for (uint32_t x = 0u; x < dim; ++x) {
            bool hi = (((x >> 4u) ^ (y >> 4u)) & 1u) != 0u;
            size_t i = (size_t)y * dim + x;
            px[i * 4u + 0u] = hi ? 250u : 18u;
            px[i * 4u + 1u] = hi ? 210u : 22u;
            px[i * 4u + 2u] = hi ? 140u : 30u;
            px[i * 4u + 3u] = 255u;
        }
    }
}

static void atlas_measure_cb(void *userdata, const char *utf8, float font_px,
                             float max_width, float *out_w, float *out_h) {
    bloom_atlas_measure_text(static_cast<BloomAtlas *>(userdata), utf8, font_px, max_width, out_w, out_h);
}

static void test_mesh_builder_caps_and_wave(void) {
    BloomScene *sc = bloom_scene_create();
    assert(sc != nullptr);

    BloomMeshBuilder mb;
    bloom_mb_init(&mb);
    /* 16x16 grid = 289 verts, 512 tris -> forces multiple <=64v / <=96t meshlets */
    assert(bloom_mb_add_plane_grid(&mb, 20.0f, 10.0f, 16u, 16u, 0u));
    float center[3]{}, scale[3]{};
    uint16_t tid = bloom_mb_commit_template(&mb, sc, "big_plane", center, scale);
    assert(tid != UINT16_MAX);

    uint32_t mcnt = 0u, ibytes = 0u;
    const BloomMeshletHeader32 *hdrs = nullptr;
    const BloomVtx12 *verts = nullptr;
    const uint8_t *lidx = nullptr;
    assert(bloom_scene_get_template_mesh(sc, tid, &mcnt, &hdrs, &verts, &lidx, &ibytes));
    assert(mcnt >= 6u);
    for (uint32_t m = 0u; m < mcnt; ++m) {
        assert(hdrs[m].vtx_cnt > 0u && hdrs[m].vtx_cnt <= BLOOM_CLUSTER_VTX);
        assert(hdrs[m].tri_cnt > 0u && hdrs[m].tri_cnt <= BLOOM_CLUSTER_TRI);
    }

    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
    float y0 = bloom_eval_gerstner_wave(2.5f, 8.0f, 1.25f, 0.3f, 0.7f, &nx, &ny, &nz);
    float nlen = sqrtf(nx * nx + ny * ny + nz * nz);
    assert(fabsf(nlen - 1.0f) < 1e-4f && ny > 0.0f && fabsf(y0) <= 0.31f);

    bloom_mb_clear(&mb);
    assert(bloom_mb_add_box(&mb, 1.0f, 2.0f, 1.0f, 1u));
    assert(bloom_mb_add_sphere(&mb, 0.5f, 12u, 8u, false, 2u));
    assert(bloom_mb_add_cylinder(&mb, 0.2f, 0.4f, 1.2f, 10u, 1u));
    float c2[3]{}, s2[3]{};
    uint16_t tid2 = bloom_mb_commit_template(&mb, sc, "compound_prop", c2, s2);
    assert(tid2 != UINT16_MAX);

    bloom_mb_free(&mb);
    bloom_scene_destroy(sc);
    printf("  [PASS] test_mesh_builder_caps_and_wave (mcnt=%u)\n", mcnt);
}

static void test_gpu_env_postfx_vtxmat_update(BloomGpu *gpu) {
    BloomScene *sc = bloom_scene_create();
    assert(sc != nullptr);
    bloom_scene_set_text_measurer(sc, atlas_measure_cb, bloom_gpu_get_atlas(gpu));

    /* ClearColor + dark environment test on empty scene */
    BloomEnvironment env = bloom_environment_default();
    env.clear_rgba[0] = 0.0f; env.clear_rgba[1] = 0.0f; env.clear_rgba[2] = 0.0f;
    env.sky_zenith[0] = 0.02f; env.sky_zenith[1] = 0.02f; env.sky_zenith[2] = 0.02f;
    env.sky_ground[0] = 0.0f; env.sky_ground[1] = 0.0f; env.sky_ground[2] = 0.0f;
    env.fog_color[0] = 0.05f; env.fog_color[1] = 0.05f; env.fog_color[2] = 0.06f;
    env.fog_density = 0.03f;
    bloom_scene_set_environment(sc, &env);
    assert(bloom_gpu_render_headless(gpu, sc, 320u, 180u, true));
    uint32_t chk_black = bloom_gpu_headless_checksum(gpu);

    env.clear_rgba[0] = 0.6f; env.clear_rgba[1] = 0.2f; env.clear_rgba[2] = 0.1f;
    bloom_scene_set_environment(sc, &env);
    assert(bloom_gpu_render_headless(gpu, sc, 320u, 180u, true));
    uint32_t chk_warm = bloom_gpu_headless_checksum(gpu);
    assert(chk_black != chk_warm);

    /* Texture upload + in-place update without allocating new slice */
    std::vector<uint8_t> tex_px;
    make_checker_tex(tex_px, 64u);
    uint16_t s_tex = bloom_gpu_upload_texture_rgba8(gpu, tex_px.data(), 64u, 64u, true);
    assert(s_tex > 0u);
    uint32_t slices_before = bloom_gpu_get_stats(gpu).uploaded_textures;

    /* Materials 1 (PBR textured + UV tile 4x) and 2 (UNLIT + NO_FOG bright emissive) */
    BloomMaterial32 m1{};
    m1.base_rgba8 = BLOOM_RGBA(255, 255, 255, 255);
    m1.roughness_f16 = bloom_f32_to_f16(0.25f);
    m1.ao_f16 = bloom_f32_to_f16(0.4f);
    m1.normal_scale_f16 = bloom_f32_to_f16(1.0f);
    m1.albedo_tex = s_tex;
    m1.uv_tile_q8[0] = bloom_uv_tile_q8(4.0f);
    m1.uv_tile_q8[1] = bloom_uv_tile_q8(4.0f);
    m1.flags = BLOOM_MAT_FLAG_PBR;
    uint16_t id_m1 = bloom_scene_add_material(sc, &m1);

    BloomMaterial32 m2{};
    m2.base_rgba8 = BLOOM_RGBA(0, 0, 0, 255);
    m2.emissive_rgba8 = BLOOM_RGBA(255, 230, 170, 255);
    m2.ao_f16 = bloom_f32_to_f16(0.0f);
    m2.flags = BLOOM_MAT_FLAG_PBR | BLOOM_MAT_FLAG_UNLIT | BLOOM_MAT_FLAG_NO_FOG;
    uint16_t id_m2 = bloom_scene_add_material(sc, &m2);
    assert(id_m1 == 1u && id_m2 == 2u);

    /* Build single multi-material object (plane mat1 + glowing box mat2) */
    BloomMeshBuilder mb;
    bloom_mb_init(&mb);
    assert(bloom_mb_add_plane_grid(&mb, 6.0f, 6.0f, 8u, 8u, (uint8_t)id_m1));
    assert(bloom_mb_add_box(&mb, 0.8f, 0.8f, 0.8f, (uint8_t)id_m2));
    float c[3]{}, s[3]{};
    uint16_t tpl = bloom_mb_commit_template(&mb, sc, "vtxmat_combo", c, s);
    bloom_mb_free(&mb);

    float pos[3] = {c[0], c[1], c[2] + 6.0f};
    BloomHandle obj = bloom_scene_spawn_object(sc, "combo_obj", tpl, pos, nullptr, s, 0xFFFFFFFFu, nullptr);
    assert(bloom_scene_set_object_material(sc, obj, id_m1));
    assert(bloom_scene_set_object_vtx_mat(sc, obj, true));
    assert(bloom_scene_set_object_wave(sc, obj, true, 0.25f, 1.0f));
    assert(bloom_scene_set_object_dof(sc, obj, 0u, 3.5f)); /* time > 1.5 not clamped! */

    BloomLight32 pt{{0.0f, 2.0f, 4.0f}, 20.0f, BLOOM_RGBA(255, 220, 170, 255), 8.0f, BLOOM_LIGHT_POINT, 0u};
    uint32_t lidx = bloom_scene_add_light(sc, &pt);
    assert(lidx == 0u);

    BloomUiNodeDesc hud{};
    hud.id = "v3_lbl"; hud.kind = BLOOM_UI_TEXT;
    hud.x = 12.0f; hud.y = 12.0f; hud.w = 240.0f; hud.h = 28.0f;
    hud.font_px = 14.0f; hud.text_rgba8 = BLOOM_RGBA(255, 255, 255, 255);
    hud.label = "BLOOM v3 Sharp HUD";
    bloom_scene_add_ui(sc, &hud);

    BloomCamera cam{{0.0f, 2.0f, 0.0f}, 0.0f, -0.25f, 1.6f, 0.5f, 100.0f};
    bloom_scene_set_camera(sc, &cam);

    env.clear_rgba[0] = 0.01f; env.clear_rgba[1] = 0.012f; env.clear_rgba[2] = 0.015f;
    bloom_scene_set_environment(sc, &env);

    /* Legacy Single-Pass path check */
    BloomPostFxConfig pf = bloom_postfx_default_config();
    bloom_gpu_set_postfx(gpu, &pf);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, true));
    assert(!bloom_gpu_get_stats(gpu).postfx_active);
    uint32_t chk_nopfx = bloom_gpu_headless_checksum(gpu);

    /* HDR Bloom + Vignette PostFX path check */
    pf.enabled = true;
    pf.bloom_threshold = 0.6f;
    pf.bloom_intensity = 0.8f;
    pf.vignette = 0.35f;
    bloom_gpu_set_postfx(gpu, &pf);
    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, true));
    assert(bloom_gpu_get_stats(gpu).postfx_active);
    uint32_t chk_pfx = bloom_gpu_headless_checksum(gpu);
    assert(chk_pfx != chk_nopfx);

    /* In-place light, material & texture update without new slices or lights */
    pt.rgba8_color = BLOOM_RGBA(110, 180, 255, 255);
    pt.intensity = 14.0f;
    assert(bloom_scene_update_light(sc, lidx, &pt));
    m2.emissive_rgba8 = BLOOM_RGBA(100, 200, 255, 255);
    assert(bloom_scene_update_material(sc, id_m2, &m2));
    make_solid_tex(tex_px, 64u, 220u, 80u, 40u);
    assert(bloom_gpu_update_texture_rgba8(gpu, s_tex, tex_px.data(), 64u, 64u, true));
    assert(bloom_gpu_get_stats(gpu).uploaded_textures == slices_before);

    assert(bloom_gpu_render_headless(gpu, sc, 640u, 360u, true));
    uint32_t chk_upd = bloom_gpu_headless_checksum(gpu);
    assert(chk_upd != chk_pfx);

    /* Restore default PostFX */
    BloomPostFxConfig off = bloom_postfx_default_config();
    bloom_gpu_set_postfx(gpu, &off);
    bloom_scene_destroy(sc);
    printf("  [PASS] test_gpu_env_postfx_vtxmat_update (nopfx=0x%08X pfx=0x%08X upd=0x%08X)\n",
           chk_nopfx, chk_pfx, chk_upd);
}

int main(void) {
    printf("[test_bloom_v3] Running MeshBuilder, Environment, PostFX, VtxMat & Mutator tests...\n");
    test_mesh_builder_caps_and_wave();
    BloomGpu *gpu = bloom_gpu_create(nullptr, "shaders/bloom_core.metal");
    assert(gpu != nullptr);
    test_gpu_env_postfx_vtxmat_update(gpu);
    bloom_gpu_destroy(gpu);
    printf("[test_bloom_v3] ALL TESTS PASSED!\n");
    return 0;
}
