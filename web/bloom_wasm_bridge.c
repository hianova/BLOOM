/* Pure C17 WebAssembly bridge exporting BLOOM Layer 0/1 ABI for bloom_wgpu.mjs. */
#include "bloom_abi.h"
#include "bloom_bobj.h"
#include "bloom_camera.h"
#include "bloom_mesh_builder.h"
#include "bloom_scene.h"
#include "bloom_spatial_qr.h"
#include "bloom_surveil.h"
#include "bloom_flow_track.h"
#include "bloom_aoi.h"
#include "bloom_noneuclid.h"
#include "bloom_spacetime4d.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t vtx_ptr;
    uint32_t vtx_cnt;
    uint32_t lidx_ptr;
    uint32_t lidx_bytes;
    uint32_t mh_ptr;
    uint32_t mh_cnt;
    uint32_t st_ptr;
    uint32_t st_cnt;
    uint32_t mat_ptr;
    uint32_t mat_cnt;
    uint32_t lt_ptr;
    uint32_t lt_cnt;
    uint32_t opq_quad_ptr;
    uint32_t opq_quad_cnt;
    uint32_t alp_quad_ptr;
    uint32_t alp_quad_cnt;
    uint32_t clip_ptr;
    uint32_t clip_cnt;
    uint32_t env_ptr;
    uint32_t uniforms_ptr;
    uint32_t has_pbr;
    uint32_t scene_dirty;
    uint32_t geom_dirty;
    uint32_t template_vtx_cnt;
    uint32_t template_idx_bytes;
} BloomWasmFrameDesc;

static BloomVtx12 *g_vtx_scratch = NULL;
static uint32_t    g_vtx_cap = 0u;
static uint8_t    *g_lidx_scratch = NULL;
static uint32_t    g_lidx_cap = 0u;
static BloomEnvironment   g_env_scratch;
static BloomFrameUniforms g_uniforms_scratch;
static BloomHandle        g_last_handle = BLOOM_HANDLE_NULL;

uint32_t bloom_w_sizeof_vtx12(void)     { return (uint32_t)sizeof(BloomVtx12); }
uint32_t bloom_w_sizeof_mh32(void)      { return (uint32_t)sizeof(BloomMeshletHeader32); }
uint32_t bloom_w_sizeof_state48(void)   { return (uint32_t)sizeof(BloomObjectState48); }
uint32_t bloom_w_sizeof_mat32(void)     { return (uint32_t)sizeof(BloomMaterial32); }
uint32_t bloom_w_sizeof_light32(void)   { return (uint32_t)sizeof(BloomLight32); }
uint32_t bloom_w_sizeof_uniforms80(void){ return (uint32_t)sizeof(BloomFrameUniforms); }
uint32_t bloom_w_sizeof_env64(void)     { return (uint32_t)sizeof(BloomEnvironment); }
uint32_t bloom_w_sizeof_shadow80(void)  { return (uint32_t)sizeof(BloomShadowUniforms); }
uint32_t bloom_w_sizeof_particle48(void){ return (uint32_t)sizeof(BloomParticle48); }
uint32_t bloom_w_sizeof_vfx32(void)     { return (uint32_t)sizeof(BloomVfxParams); }
uint32_t bloom_w_sizeof_quad32(void)    { return (uint32_t)sizeof(BloomQuadHot); }
uint32_t bloom_w_sizeof_clip16(void)    { return (uint32_t)sizeof(BloomClipRect); }
uint32_t bloom_w_sizeof_framedesc(void) { return (uint32_t)sizeof(BloomWasmFrameDesc); }

void *bloom_w_alloc(uint32_t bytes) {
    return calloc(1u, bytes ? bytes : 1u);
}

void bloom_w_free(void *ptr) {
    free(ptr);
}

BloomScene *bloom_w_scene_create(void) {
    return bloom_scene_create();
}

void bloom_w_scene_destroy(BloomScene *sc) {
    bloom_scene_destroy(sc);
}

int32_t bloom_w_load_bobc(BloomScene *sc, const uint8_t *data, uint32_t len,
                          uint32_t preserve_state, uint32_t templates_only) {
    if (!sc || !data || len < 16u) return -1;
    BloomBobjDoc doc;
    memset(&doc, 0, sizeof(doc));
    if (!bloom_bobj_decode_auto(data, (size_t)len, &doc)) return -1;

    uint32_t tcnt = doc.template_cnt;
    if (templates_only != 0u) {
        for (uint32_t t = 0u; t < doc.template_cnt; ++t) {
            const BloomBobjTemplate *bt = &doc.templates[t];
            if (bt->meshlet_cnt > 0u && bt->hdrs && bt->verts && bt->local_idx) {
                bloom_scene_add_template(sc, bt->name, bt->meshlet_cnt,
                                         bt->hdrs, bt->verts, bt->local_idx, bt->idx_bytes);
            }
        }
    } else {
        if (!bloom_scene_load_bobj(sc, &doc, preserve_state != 0u)) {
            bloom_bobj_free(&doc);
            return -1;
        }
    }
    bloom_bobj_free(&doc);
    return (int32_t)tcnt;
}

uint32_t bloom_w_mb_primitive(BloomScene *sc, const char *name, uint32_t kind,
                              float p0, float p1, float p2, uint32_t seg0, uint32_t seg1,
                              uint32_t mat_id, float *out_center3_scale3) {
    if (!sc || !name) return UINT16_MAX;
    BloomMeshBuilder mb;
    bloom_mb_init(&mb);
    uint8_t mid = (uint8_t)(mat_id & 0xFFu);
    bool ok = false;
    if (kind == 0u) {
        ok = bloom_mb_add_plane_grid(&mb, p0 > 0.0f ? p0 : 12.0f, p1 > 0.0f ? p1 : 12.0f,
                                     seg0 ? seg0 : 4u, seg1 ? seg1 : 4u, mid);
    } else if (kind == 1u) {
        ok = bloom_mb_add_box(&mb, p0 > 0.0f ? p0 : 1.0f, p1 > 0.0f ? p1 : 1.0f,
                              p2 > 0.0f ? p2 : 1.0f, mid);
    } else if (kind == 2u) {
        ok = bloom_mb_add_sphere(&mb, p0 > 0.0f ? p0 : 0.6f, seg0 ? seg0 : 20u,
                                 seg1 ? seg1 : 12u, false, mid);
    } else {
        ok = bloom_mb_add_cylinder(&mb, p0 > 0.0f ? p0 : 0.45f, p1 > 0.0f ? p1 : 0.45f,
                                   p2 > 0.0f ? p2 : 1.5f, seg0 ? seg0 : 20u, mid);
    }
    float c[3] = {0.0f, 0.0f, 0.0f};
    float s[3] = {1.0f, 1.0f, 1.0f};
    uint16_t tid = ok ? bloom_mb_commit_template(&mb, sc, name, c, s) : UINT16_MAX;
    bloom_mb_free(&mb);
    if (out_center3_scale3) {
        out_center3_scale3[0] = c[0]; out_center3_scale3[1] = c[1]; out_center3_scale3[2] = c[2];
        out_center3_scale3[3] = s[0]; out_center3_scale3[4] = s[1]; out_center3_scale3[5] = s[2];
    }
    return (uint32_t)tid;
}

uint32_t bloom_w_spawn_object(BloomScene *sc, const char *id, uint32_t template_id,
                              float px, float py, float pz,
                              float rx_deg, float ry_deg, float rz_deg,
                              float sx, float sy, float sz, uint32_t rgba8) {
    if (!sc || !id) return 0u;
    const float kD2R = 3.14159265359f / 180.0f;
    float hx = rx_deg * kD2R * 0.5f;
    float hy = ry_deg * kD2R * 0.5f;
    float hz = rz_deg * kD2R * 0.5f;
    float cx = cosf(hx), qx = sinf(hx);
    float cy = cosf(hy), qy = sinf(hy);
    float cz = cosf(hz), qz = sinf(hz);
    float quat[4] = {
        qx * cy * cz + cx * qy * qz,
        cx * qy * cz - qx * cy * qz,
        cx * cy * qz + qx * qy * cz,
        cx * cy * cz - qx * qy * qz
    };
    float pos[3] = {px, py, pz};
    float scl[3] = {sx, sy, sz};
    g_last_handle = bloom_scene_spawn_object(sc, id, (uint16_t)template_id, pos, quat, scl, rgba8, NULL);
    return (g_last_handle != BLOOM_HANDLE_NULL) ? 1u : 0u;
}

uint32_t bloom_w_set_last_object_material(BloomScene *sc, uint32_t mat_id) {
    return (sc && g_last_handle != BLOOM_HANDLE_NULL &&
            bloom_scene_set_object_material(sc, g_last_handle, (uint16_t)mat_id)) ? 1u : 0u;
}

uint32_t bloom_w_set_object_trs_by_key(BloomScene *sc, const char *id,
                                       float px, float py, float pz,
                                       float rx_rad, float ry_rad, float rz_rad,
                                       float sx, float sy, float sz) {
    if (!sc || !id) return 0u;
    BloomHandle h = bloom_scene_find_object_by_key(sc, bloom_fnv1a64(id));
    if (h == BLOOM_HANDLE_NULL) return 0u;
    float cx = cosf(rx_rad * 0.5f), qx = sinf(rx_rad * 0.5f);
    float cy = cosf(ry_rad * 0.5f), qy = sinf(ry_rad * 0.5f);
    float cz = cosf(rz_rad * 0.5f), qz = sinf(rz_rad * 0.5f);
    float quat[4] = {
        qx * cy * cz + cx * qy * qz,
        cx * qy * cz - qx * cy * qz,
        cx * cy * qz + qx * qy * cz,
        cx * cy * cz - qx * qy * qz
    };
    float pos[3] = {px, py, pz};
    float scl[3] = {sx, sy, sz};
    return bloom_scene_set_object_trs(sc, h, pos, quat, scl) ? 1u : 0u;
}

uint32_t bloom_w_set_object_material_by_key(BloomScene *sc, const char *id, uint32_t mat_id) {
    if (!sc || !id) return 0u;
    BloomHandle h = bloom_scene_find_object_by_key(sc, bloom_fnv1a64(id));
    if (h == BLOOM_HANDLE_NULL) return 0u;
    return bloom_scene_set_object_material(sc, h, (uint16_t)mat_id) ? 1u : 0u;
}

uint32_t bloom_w_set_object_color_by_key(BloomScene *sc, const char *id, uint32_t rgba8, uint32_t hidden) {
    if (!sc || !id) return 0u;
    BloomStateProjection pr;
    memset(&pr, 0, sizeof(pr));
    pr.node_key = bloom_fnv1a64(id);
    pr.rgba8 = rgba8;
    pr.flags = BLOOM_OBJ_FLAG_PBR | (hidden ? BLOOM_OBJ_FLAG_HIDDEN : 0u);
    pr.field_mask = BLOOM_PROJ_COLOR | BLOOM_PROJ_FLAGS;
    bloom_scene_apply_projections(sc, &pr, 1u);
    return 1u;
}

uint32_t bloom_w_add_material(BloomScene *sc, uint32_t base_rgba8, uint32_t emissive_rgba8,
                              float metallic, float roughness, float ao, uint32_t flags) {
    if (!sc) return UINT16_MAX;
    BloomMaterial32 m;
    memset(&m, 0, sizeof(m));
    m.base_rgba8 = base_rgba8;
    m.emissive_rgba8 = emissive_rgba8;
    m.metallic_f16 = bloom_f32_to_f16(metallic);
    m.roughness_f16 = bloom_f32_to_f16(roughness);
    m.ao_f16 = bloom_f32_to_f16(ao);
    m.normal_scale_f16 = bloom_f32_to_f16(1.0f);
    m.flags = (uint16_t)flags;
    return (uint32_t)bloom_scene_add_material(sc, &m);
}

void bloom_w_clear_lights(BloomScene *sc) {
    bloom_scene_clear_lights(sc);
}

uint32_t bloom_w_add_light(BloomScene *sc, uint32_t kind, float x, float y, float z,
                           float range, uint32_t rgba8_color, float intensity) {
    if (!sc) return UINT32_MAX;
    BloomLight32 lt;
    memset(&lt, 0, sizeof(lt));
    lt.pos_or_dir[0] = x;
    lt.pos_or_dir[1] = y;
    lt.pos_or_dir[2] = z;
    lt.range = range;
    lt.rgba8_color = rgba8_color;
    lt.intensity = intensity;
    lt.kind = kind;
    return bloom_scene_add_light(sc, &lt);
}

void bloom_w_set_environment(BloomScene *sc, const float *clear4, const float *zenith3,
                             const float *ground3, const float *fog3,
                             float fog_density, float exposure, float env_intensity) {
    if (!sc) return;
    BloomEnvironment env = bloom_environment_default();
    if (clear4) memcpy(env.clear_rgba, clear4, 16u);
    if (zenith3) memcpy(env.sky_zenith, zenith3, 12u);
    if (ground3) memcpy(env.sky_ground, ground3, 12u);
    if (fog3) memcpy(env.fog_color, fog3, 12u);
    env.fog_density = fog_density;
    env.exposure = exposure;
    env.env_intensity = env_intensity;
    bloom_scene_set_environment(sc, &env);
}

void bloom_w_set_camera_orbit(BloomScene *sc, float tx, float ty, float tz,
                              float yaw_rad, float pitch_rad, float dist, float focal) {
    if (!sc) return;
    BloomCamController cc;
    float tgt[3] = {tx, ty, tz};
    bloom_cam_init_orbit(&cc, tgt, yaw_rad, pitch_rad, dist);
    if (focal > 0.1f) cc.focal = focal;
    BloomCamera cam = bloom_cam_step(&cc, 0.0f);
    bloom_scene_set_camera(sc, &cam);
}

void bloom_w_set_camera_lookat(BloomScene *sc, float ex, float ey, float ez,
                               float tx, float ty, float tz, float focal,
                               float near_z, float far_z) {
    if (!sc) return;
    float dx = tx - ex;
    float dy = ty - ey;
    float dz = tz - ez;
    float lxz = sqrtf(dx * dx + dz * dz);
    if (lxz < 1e-5f) lxz = 1e-5f;
    float pitch = atan2f(-dy, lxz);
    if (pitch < -1.45f) pitch = -1.45f;
    if (pitch > 1.45f) pitch = 1.45f;
    BloomCamera cam;
    cam.pos[0] = ex; cam.pos[1] = ey; cam.pos[2] = ez;
    cam.yaw = atan2f(dx, dz);
    cam.pitch = pitch;
    cam.focal = focal > 0.1f ? focal : 1.75f;
    cam.near_z = near_z > 0.05f ? near_z : 0.4f;
    cam.far_z = far_z > 5.0f ? far_z : 120.0f;
    bloom_scene_set_camera(sc, &cam);
}

void bloom_w_add_anim_track(BloomScene *sc, const char *target_id, uint32_t channel,
                            float t_start, float t_end, float v_start, float v_end,
                            uint32_t easing, uint32_t loop_mode) {
    if (!sc || !target_id) return;
    BloomAnimTrack tr;
    tr.target_key = bloom_fnv1a64(target_id);
    tr.channel = (BloomAnimChannel)channel;
    tr.t_start = t_start;
    tr.t_end = t_end;
    tr.v_start = v_start;
    tr.v_end = v_end;
    tr.easing = (BloomEasing)easing;
    tr.loop_mode = (BloomLoopMode)loop_mode;
    bloom_timeline_add_track(sc, &tr);
    bloom_timeline_set_playing(sc, true);
}

void bloom_w_timeline_set_playing(BloomScene *sc, uint32_t playing) {
    if (sc) bloom_timeline_set_playing(sc, playing != 0u);
}

uint32_t bloom_w_timeline_step(BloomScene *sc, float dt_sec) {
    return (sc && bloom_timeline_step(sc, dt_sec)) ? 1u : 0u;
}

uint32_t bloom_w_add_ui_panel(BloomScene *sc, const char *id, float x, float y, float w, float h,
                              float radius, float border_px, uint32_t fill_rgba, uint32_t border_rgba) {
    if (!sc || !id) return 0u;
    BloomUiNodeDesc d;
    memset(&d, 0, sizeof(d));
    d.id = id;
    d.parent = BLOOM_HANDLE_NULL;
    d.kind = BLOOM_UI_PANEL;
    d.flex_dir = BLOOM_FLEX_COL;
    d.x = x; d.y = y; d.w = w; d.h = h;
    d.radius_px = radius;
    d.border_px = border_px;
    d.fill_rgba8 = fill_rgba;
    d.border_rgba8 = border_rgba;
    return (bloom_scene_add_ui(sc, &d) != BLOOM_HANDLE_NULL) ? 1u : 0u;
}

void bloom_w_mark_dirty(BloomScene *sc)  { bloom_scene_mark_dirty(sc); }
void bloom_w_clear_dirty(BloomScene *sc) { bloom_scene_clear_dirty(sc); }

static void pack_frame_uniforms(const BloomScene *sc, uint32_t vp_w, uint32_t vp_h,
                                uint32_t meshlet_cnt, uint32_t prim_cnt, BloomFrameUniforms *out) {
    BloomCamera cam = bloom_scene_get_camera(sc);
    float cy = cosf(cam.yaw), sy = sinf(cam.yaw);
    float cp = cosf(cam.pitch), sp = sinf(cam.pitch);
    float fx = sy * cp, fy = -sp, fz = cy * cp;
    float rx = cy, ry = 0.0f, rz = -sy;
    float ux = fy * rz - fz * ry;
    float uy = fz * rx - fx * rz;
    float uz = fx * ry - fy * rx;
    out->vp_w = (float)(vp_w ? vp_w : 1u);
    out->vp_h = (float)(vp_h ? vp_h : 1u);
    out->focal = cam.focal > 0.1f ? cam.focal : 1.8f;
    out->frustum_half_tan = 1.0f / out->focal;
    out->cam_pos[0] = cam.pos[0]; out->cam_pos[1] = cam.pos[1]; out->cam_pos[2] = cam.pos[2];
    out->near_z = cam.near_z > 0.05f ? cam.near_z : 0.5f;
    out->cam_right[0] = rx; out->cam_right[1] = ry; out->cam_right[2] = rz;
    out->far_z = cam.far_z > 5.0f ? cam.far_z : 80.0f;
    out->cam_up[0] = ux; out->cam_up[1] = uy; out->cam_up[2] = uz;
    out->total_meshlets = meshlet_cnt;
    out->cam_fwd[0] = fx; out->cam_fwd[1] = fy; out->cam_fwd[2] = fz;
    out->prim_count = prim_cnt;
}

uint32_t bloom_w_sync_frame(BloomScene *sc, uint32_t vp_w, uint32_t vp_h, BloomWasmFrameDesc *out_desc) {
    if (!sc || !out_desc) return 0u;
    memset(out_desc, 0, sizeof(*out_desc));

    uint32_t sc_dirty = bloom_scene_is_dirty(sc) ? 1u : 0u;
    uint32_t gm_dirty = bloom_scene_geom_dirty(sc) ? 1u : 0u;

    bloom_scene_sync_transforms(sc);
    bloom_scene_layout_ui(sc, (float)vp_w, (float)vp_h);

    uint32_t vtx_cnt = bloom_scene_get_template_vtx_count(sc);
    uint32_t idx_bytes = bloom_scene_get_template_idx_bytes(sc);
    uint32_t idx_aligned = (idx_bytes + 3u) & ~3u;
    if (gm_dirty && vtx_cnt > 0u && idx_bytes > 0u) {
        if (vtx_cnt > g_vtx_cap) {
            BloomVtx12 *nv = (BloomVtx12 *)realloc(g_vtx_scratch, (size_t)vtx_cnt * sizeof(BloomVtx12));
            if (nv) { g_vtx_scratch = nv; g_vtx_cap = vtx_cnt; }
        }
        if (idx_aligned > g_lidx_cap) {
            uint8_t *ni = (uint8_t *)realloc(g_lidx_scratch, (size_t)(idx_aligned ? idx_aligned : 4u));
            if (ni) { g_lidx_scratch = ni; g_lidx_cap = idx_aligned; }
        }
        if (g_vtx_scratch && g_lidx_scratch) {
            memset(g_lidx_scratch, 0, idx_aligned);
            bloom_scene_copy_template_geom(sc, g_vtx_scratch, g_lidx_scratch);
            bloom_scene_clear_geom_dirty(sc);
        }
    }

    const BloomMeshletHeader32 *mh_ptr = NULL;
    const BloomObjectState48   *st_ptr = NULL;
    const BloomMaterial32      *mat_ptr = NULL;
    const BloomLight32         *lt_ptr = NULL;
    const BloomQuadHot         *oq_ptr = NULL;
    const BloomQuadHot         *aq_ptr = NULL;
    const BloomClipRect        *cl_ptr = NULL;
    const BloomAnalyticPrim32  *pr_ptr = NULL;

    uint32_t mh_cnt = bloom_scene_get_gpu_meshlets(sc, &mh_ptr);
    uint32_t st_cnt = bloom_scene_get_gpu_states(sc, &st_ptr);
    uint32_t mat_cnt = bloom_scene_get_materials(sc, &mat_ptr);
    uint32_t lt_cnt = bloom_scene_get_lights(sc, &lt_ptr);
    uint32_t oq_cnt = bloom_scene_get_opaque_quads(sc, &oq_ptr);
    uint32_t aq_cnt = bloom_scene_get_alpha_quads(sc, &aq_ptr);
    uint32_t cl_cnt = bloom_scene_get_clips(sc, &cl_ptr);
    uint32_t pr_cnt = bloom_scene_get_analytics(sc, &pr_ptr);

    g_env_scratch = bloom_scene_get_environment(sc);
    pack_frame_uniforms(sc, vp_w, vp_h, mh_cnt, pr_cnt, &g_uniforms_scratch);

    out_desc->vtx_ptr = (uint32_t)(uintptr_t)g_vtx_scratch;
    out_desc->vtx_cnt = vtx_cnt;
    out_desc->lidx_ptr = (uint32_t)(uintptr_t)g_lidx_scratch;
    out_desc->lidx_bytes = idx_aligned;
    out_desc->mh_ptr = (uint32_t)(uintptr_t)mh_ptr;
    out_desc->mh_cnt = mh_cnt;
    out_desc->st_ptr = (uint32_t)(uintptr_t)st_ptr;
    out_desc->st_cnt = st_cnt;
    out_desc->mat_ptr = (uint32_t)(uintptr_t)mat_ptr;
    out_desc->mat_cnt = mat_cnt;
    out_desc->lt_ptr = (uint32_t)(uintptr_t)lt_ptr;
    out_desc->lt_cnt = lt_cnt;
    out_desc->opq_quad_ptr = (uint32_t)(uintptr_t)oq_ptr;
    out_desc->opq_quad_cnt = oq_cnt;
    out_desc->alp_quad_ptr = (uint32_t)(uintptr_t)aq_ptr;
    out_desc->alp_quad_cnt = aq_cnt;
    out_desc->clip_ptr = (uint32_t)(uintptr_t)cl_ptr;
    out_desc->clip_cnt = cl_cnt;
    out_desc->env_ptr = (uint32_t)(uintptr_t)&g_env_scratch;
    out_desc->uniforms_ptr = (uint32_t)(uintptr_t)&g_uniforms_scratch;
    out_desc->has_pbr = bloom_scene_has_pbr_objects(sc) ? 1u : 0u;
    out_desc->scene_dirty = sc_dirty;
    out_desc->geom_dirty = gm_dirty;
    out_desc->template_vtx_cnt = vtx_cnt;
    out_desc->template_idx_bytes = idx_bytes;
    return 1u;
}

/* ============================================================================
 * Spatial-QR (SQR1) Freestanding WASM Bridge (Static Buffers, 0 malloc/free)
 * ============================================================================ */

#define BLOOM_WASM_SQR_MAX_W        1280u
#define BLOOM_WASM_SQR_MAX_H        720u
#define BLOOM_WASM_SQR_FRAME_CAP    (BLOOM_WASM_SQR_MAX_W * BLOOM_WASM_SQR_MAX_H * 4u)
#define BLOOM_WASM_SQR_MAX_MOD_PX   32u
#define BLOOM_WASM_SQR_TAG_MAX_SIDE (BLOOM_SQR_RENDER_DIM * BLOOM_WASM_SQR_MAX_MOD_PX)
#define BLOOM_WASM_SQR_TAG_RGBA_CAP (BLOOM_WASM_SQR_TAG_MAX_SIDE * BLOOM_WASM_SQR_TAG_MAX_SIDE * 4u)

BLOOM_STATIC_ASSERT(sizeof(BloomSpatialQrPayload) == 16u,
                    "BloomSpatialQrPayload must be 16 bytes");
BLOOM_STATIC_ASSERT(sizeof(BloomSpatialQrDetection) == 96u,
                    "BloomSpatialQrDetection must be 96 bytes");

static uint8_t                 g_sqr_frame_buf[BLOOM_WASM_SQR_FRAME_CAP];
static uint8_t                 g_sqr_matrix[BLOOM_SQR_MATRIX_CELLS];
static uint8_t                 g_sqr_tag_rgba[BLOOM_WASM_SQR_TAG_RGBA_CAP];
static BloomSpatialQrDetection g_sqr_dets[BLOOM_SQR_MAX_DETECTIONS];
static BloomSpatialQrPayload   g_sqr_enc_payload;
static BloomSqrTracker         g_sqr_tracker;
static uint32_t                g_sqr_tracker_inited = 0u;
static BloomSurvState          g_surv_state;
static uint32_t                g_surv_inited = 0u;
static uint32_t                g_surv_stats[8];
static uint32_t                g_sqr_det_count = 0u;

uint32_t bloom_wasm_sqr_sizeof_payload(void)    { return (uint32_t)sizeof(BloomSpatialQrPayload); }
uint32_t bloom_wasm_sqr_sizeof_detection(void)  { return (uint32_t)sizeof(BloomSpatialQrDetection); }
uint32_t bloom_wasm_sqr_max_detections(void)    { return BLOOM_SQR_MAX_DETECTIONS; }
uint32_t bloom_wasm_sqr_get_frame_cap(void)     { return BLOOM_WASM_SQR_FRAME_CAP; }
uint32_t bloom_wasm_sqr_get_tag_rgba_cap(void)  { return BLOOM_WASM_SQR_TAG_RGBA_CAP; }

uint8_t *bloom_wasm_sqr_get_frame_ptr(void)     { return g_sqr_frame_buf; }
uint8_t *bloom_wasm_sqr_get_matrix_ptr(void)    { return g_sqr_matrix; }
uint8_t *bloom_wasm_sqr_get_tag_rgba_ptr(void)  { return g_sqr_tag_rgba; }
BloomSpatialQrDetection *bloom_wasm_sqr_get_det_ptr(void) { return g_sqr_dets; }
uint32_t bloom_wasm_sqr_get_det_count(void)     { return g_sqr_det_count; }
uint32_t bloom_wasm_sqr_get_last_crc16(void)    { return (uint32_t)g_sqr_enc_payload.crc16; }

uint32_t bloom_wasm_sqr_encode(uint32_t tag_id, uint32_t phys_size_mm,
                               uint32_t affordance_flags, uint32_t bbox_hx_mm,
                               uint32_t bbox_hy_mm, uint32_t bbox_hz_mm,
                               uint32_t env_kind, uint32_t policy_action) {
    BloomSpatialQrPayload p;
    memset(&p, 0, sizeof(p));
    p.magic_ver        = BLOOM_SQR_MAGIC_VER;
    p.env_policy       = bloom_sqr_pack_env_policy((uint8_t)(env_kind & 0x0Fu),
                                                   (uint8_t)(policy_action & 0x0Fu));
    p.tag_id           = (uint16_t)(tag_id & 0xFFFFu);
    p.phys_size_mm     = (uint16_t)(phys_size_mm & 0xFFFFu);
    p.affordance_flags = (uint16_t)(affordance_flags & 0xFFFFu);
    p.bbox_half_mm[0]  = (uint16_t)(bbox_hx_mm & 0xFFFFu);
    p.bbox_half_mm[1]  = (uint16_t)(bbox_hy_mm & 0xFFFFu);
    p.bbox_half_mm[2]  = (uint16_t)(bbox_hz_mm & 0xFFFFu);
    p.crc16            = bloom_sqr_crc16((const uint8_t *)&p, 14u);
    if (!bloom_sqr_encode(&p, g_sqr_matrix)) {
        return 0u;
    }
    g_sqr_enc_payload = p;
    return 1u;
}

uint32_t bloom_wasm_sqr_render_rgba8(uint32_t module_px) {
    uint32_t mpx = module_px;
    if (mpx == 0u) mpx = 8u;
    if (mpx > BLOOM_WASM_SQR_MAX_MOD_PX) mpx = BLOOM_WASM_SQR_MAX_MOD_PX;
    bloom_sqr_render_rgba8(g_sqr_matrix, mpx, g_sqr_tag_rgba, 0u);
    return BLOOM_SQR_RENDER_DIM * mpx;
}

uint32_t bloom_wasm_sqr_detect(uint32_t width, uint32_t height,
                               float fx, float fy, float cx, float cy,
                               uint32_t draw_overlay) {
    g_sqr_det_count = 0u;
    if (width == 0u || height == 0u) return 0u;
    uint64_t bytes = (uint64_t)width * (uint64_t)height * 4ull;
    if (bytes > (uint64_t)BLOOM_WASM_SQR_FRAME_CAP) return 0u;

    memset(g_sqr_dets, 0, sizeof(g_sqr_dets));
    BloomSpatialQrDetectOpts opts;
    opts.fx = fx;
    opts.fy = fy;
    opts.cx = cx;
    opts.cy = cy;
    opts.max_detections = BLOOM_SQR_MAX_DETECTIONS;

    uint32_t count = 0u;
    if (!bloom_sqr_detect_and_decode(g_sqr_frame_buf, width, height, &opts,
                                     g_sqr_dets, BLOOM_SQR_MAX_DETECTIONS, &count)) {
        g_sqr_det_count = 0u;
        return 0u;
    }
    if (count > BLOOM_SQR_MAX_DETECTIONS) {
        count = BLOOM_SQR_MAX_DETECTIONS;
    }
    g_sqr_det_count = count;

    if (draw_overlay != 0u) {
        for (uint32_t i = 0u; i < count; ++i) {
            if (g_sqr_dets[i].found) {
                bloom_sqr_draw_ar_overlay_rgba8(g_sqr_frame_buf, width, height,
                                                &opts, &g_sqr_dets[i]);
            }
        }
    }
    return count;
}

uint32_t bloom_wasm_sqr_draw_overlay(uint32_t width, uint32_t height,
                                     float fx, float fy, float cx, float cy,
                                     uint32_t det_idx) {
    if (width == 0u || height == 0u) return 0u;
    uint64_t bytes = (uint64_t)width * (uint64_t)height * 4ull;
    if (bytes > (uint64_t)BLOOM_WASM_SQR_FRAME_CAP) return 0u;

    BloomSpatialQrDetectOpts opts;
    opts.fx = fx;
    opts.fy = fy;
    opts.cx = cx;
    opts.cy = cy;
    opts.max_detections = BLOOM_SQR_MAX_DETECTIONS;

    if (det_idx == 0xFFFFFFFFu) {
        for (uint32_t i = 0u; i < g_sqr_det_count; ++i) {
            if (g_sqr_dets[i].found) {
                bloom_sqr_draw_ar_overlay_rgba8(g_sqr_frame_buf, width, height,
                                                &opts, &g_sqr_dets[i]);
            }
        }
        return g_sqr_det_count;
    }
    if (det_idx >= g_sqr_det_count || !g_sqr_dets[det_idx].found) return 0u;
    bloom_sqr_draw_ar_overlay_rgba8(g_sqr_frame_buf, width, height,
                                    &opts, &g_sqr_dets[det_idx]);
    return 1u;
}

void bloom_wasm_sqr_tracker_reset(float pos_alpha, float rot_alpha, uint32_t max_coast_frames) {
    bloom_sqr_tracker_init(&g_sqr_tracker, pos_alpha, rot_alpha, max_coast_frames);
    g_sqr_tracker_inited = 1u;
}

uint32_t bloom_wasm_sqr_detect_tracked(uint32_t width, uint32_t height,
                                       float fx, float fy, float cx, float cy,
                                       uint32_t draw_overlay) {
    g_sqr_det_count = 0u;
    if (width == 0u || height == 0u) return 0u;
    uint64_t bytes = (uint64_t)width * (uint64_t)height * 4ull;
    if (bytes > (uint64_t)BLOOM_WASM_SQR_FRAME_CAP) return 0u;
    if (g_sqr_tracker_inited == 0u) {
        bloom_sqr_tracker_init(&g_sqr_tracker, 0.45f, 0.40f, 8u);
        g_sqr_tracker_inited = 1u;
    }

    BloomSpatialQrDetection raw_dets[BLOOM_SQR_MAX_DETECTIONS];
    memset(raw_dets, 0, sizeof(raw_dets));
    memset(g_sqr_dets, 0, sizeof(g_sqr_dets));

    BloomSpatialQrDetectOpts opts;
    opts.fx = fx;
    opts.fy = fy;
    opts.cx = cx;
    opts.cy = cy;
    opts.max_detections = BLOOM_SQR_MAX_DETECTIONS;

    uint32_t raw_cnt = 0u;
    bloom_sqr_detect_and_decode(g_sqr_frame_buf, width, height, &opts,
                                raw_dets, BLOOM_SQR_MAX_DETECTIONS, &raw_cnt);
    uint32_t trk_cnt = bloom_sqr_tracker_update(&g_sqr_tracker, raw_dets, raw_cnt,
                                                g_sqr_dets, BLOOM_SQR_MAX_DETECTIONS);
    if (trk_cnt > BLOOM_SQR_MAX_DETECTIONS) trk_cnt = BLOOM_SQR_MAX_DETECTIONS;
    g_sqr_det_count = trk_cnt;

    if (draw_overlay != 0u) {
        for (uint32_t i = 0u; i < trk_cnt; ++i) {
            if (g_sqr_dets[i].found) {
                bloom_sqr_draw_ar_overlay_rgba8(g_sqr_frame_buf, width, height,
                                                &opts, &g_sqr_dets[i]);
            }
        }
    }
    return trk_cnt;
}

uint32_t bloom_wasm_sqr_is_rigidity_tamper(void) {
    return g_sqr_tracker.rigidity_tamper ? 1u : 0u;
}

float bloom_wasm_sqr_calibrate_focal(uint32_t det_idx, float known_dist_m) {
    if (det_idx >= g_sqr_det_count || !g_sqr_dets[det_idx].found) return 0.0f;
    return bloom_sqr_calibrate_focal(&g_sqr_dets[det_idx], known_dist_m);
}

void bloom_wasm_surv_init(float fps, float loiter_sec) {
    BloomSurvConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.fps = (fps > 1.0f) ? fps : 30.0f;
    cfg.bg_alpha = 0.04f;
    cfg.fg_thresh = 24.0f;
    cfg.loiter_sec = (loiter_sec > 0.2f) ? loiter_sec : 2.0f;
    cfg.abandon_sec = 3.5f;
    cfg.speed_hazard_thresh = 0.45f;
    cfg.max_coast_frames = 8u;
    cfg.min_blob_pixels = 10u;
    cfg.num_zones = 1u;
    cfg.zones[0].x0 = 0.20f;
    cfg.zones[0].y0 = 0.25f;
    cfg.zones[0].x1 = 0.80f;
    cfg.zones[0].y1 = 0.85f;
    cfg.num_tripwires = 1u;
    cfg.tripwires[0].x0 = 0.50f;
    cfg.tripwires[0].y0 = 0.08f;
    cfg.tripwires[0].x1 = 0.50f;
    cfg.tripwires[0].y1 = 0.92f;
    bloom_surv_init(&g_surv_state, &cfg);
    memset(g_surv_stats, 0, sizeof(g_surv_stats));
    g_surv_inited = 1u;
}

uint32_t bloom_wasm_surv_step(uint32_t width, uint32_t height, uint32_t draw_hud) {
    if (width == 0u || height == 0u) return 0u;
    uint64_t bytes = (uint64_t)width * (uint64_t)height * 4ull;
    if (bytes > (uint64_t)BLOOM_WASM_SQR_FRAME_CAP) return 0u;
    if (g_surv_inited == 0u) {
        bloom_wasm_surv_init(30.0f, 2.0f);
    }
    uint32_t active = bloom_surv_step_rgba8(&g_surv_state, g_sqr_frame_buf, width, height);
    if (draw_hud != 0u) {
        bloom_surv_draw_hud_rgba8(&g_surv_state, g_sqr_frame_buf, width, height);
    }
    g_surv_stats[0] = g_surv_state.frame_idx;
    g_surv_stats[1] = g_surv_state.active_tracks;
    g_surv_stats[2] = g_surv_state.total_in;
    g_surv_stats[3] = g_surv_state.total_out;
    g_surv_stats[4] = g_surv_state.total_alerts;
    g_surv_stats[5] = g_surv_state.global_alert_mask;
    g_surv_stats[6] = (g_surv_state.next_track_id > 0u) ? (g_surv_state.next_track_id - 1u) : 0u;
    g_surv_stats[7] = 0u;
    return active;
}

uint32_t *bloom_wasm_surv_get_stats_ptr(void) {
    return g_surv_stats;
}

/* ============================================================================
 * Non-Euclidean S^3/H^3 Uniforms, 4D Spacetime, AOI Caliper & MOSSE WASM Bridge
 * ============================================================================ */

#define BLOOM_WASM_ST4_OUT_MAX_W 640u
#define BLOOM_WASM_ST4_OUT_MAX_H 360u
#define BLOOM_WASM_ST4_OUT_CAP   (BLOOM_WASM_ST4_OUT_MAX_W * BLOOM_WASM_ST4_OUT_MAX_H * 4u)

static BloomNonEuclidUniforms g_ne_uniforms;
static BloomSt4Volume         g_st4_vol;
static BloomKltState          g_st4_klt;
static uint32_t               g_st4_inited = 0u;
static uint8_t                g_st4_gray[BLOOM_WASM_SQR_MAX_W * BLOOM_WASM_SQR_MAX_H];
static uint8_t                g_st4_out[BLOOM_WASM_ST4_OUT_CAP];
static uint32_t               g_st4_stats[4];
static BloomAoiCaliperScratch g_aoi_scratch;
static float                  g_aoi_out[4];
static BloomMosseState        g_mosse_state;
static float                  g_mosse_out[8];

uint8_t *bloom_wasm_noneuclid_get_uniforms_ptr(void) {
    return (uint8_t *)(void *)&g_ne_uniforms;
}

uint32_t bloom_wasm_noneuclid_sizeof_uniforms(void) {
    return (uint32_t)sizeof(BloomNonEuclidUniforms);
}

uint32_t bloom_wasm_noneuclid_make_uniforms(uint32_t width, uint32_t height,
                                            uint32_t mode, float time_sec) {
    return bloom_noneuclid_make_frame_uniforms(width, height, mode, time_sec, &g_ne_uniforms) ? 1u : 0u;
}

void bloom_wasm_st4_reset(void) {
    bloom_wasm_surv_init(30.0f, 1.5f);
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
    bloom_klt_init(&g_st4_klt, &kcfg);
    bloom_st4_init(&g_st4_vol);
    bloom_st4_set_overlay(&g_st4_vol,
                          true, 0.20f, 0.25f, 0.80f, 0.85f,
                          true, 0.50f, 0.08f, 0.50f, 0.92f);
    memset(g_st4_stats, 0, sizeof(g_st4_stats));
    g_st4_inited = 1u;
}

uint32_t bloom_wasm_st4_push_frame(uint32_t width, uint32_t height,
                                   float t_norm, uint32_t push_slice) {
    if (width == 0u || height == 0u ||
        width > BLOOM_WASM_SQR_MAX_W || height > BLOOM_WASM_SQR_MAX_H) {
        return 0u;
    }
    if (g_st4_inited == 0u) {
        bloom_wasm_st4_reset();
    }
    if (!bloom_aoi_rgba8_to_gray(g_sqr_frame_buf, width, height, g_st4_gray)) {
        return 0u;
    }
    (void)bloom_surv_step_rgba8(&g_surv_state, g_sqr_frame_buf, width, height);
    (void)bloom_klt_step_gray8(&g_st4_klt, g_st4_gray, width, height);
    (void)bloom_st4_push_surv_frame(&g_st4_vol, &g_surv_state, t_norm);
    (void)bloom_st4_push_klt_frame(&g_st4_vol, &g_st4_klt, g_sqr_frame_buf, width, height, t_norm);
    if (push_slice != 0u) {
        (void)bloom_st4_push_foliation_slice(&g_st4_vol, g_sqr_frame_buf, width, height, t_norm);
    }
    (void)bloom_st4_detect_cpa(&g_st4_vol, 0.14f, 0.08f);

    g_st4_stats[0] = g_st4_vol.num_samples;
    g_st4_stats[1] = g_st4_vol.num_fibers;
    g_st4_stats[2] = g_st4_vol.num_slices;
    g_st4_stats[3] = g_st4_vol.num_cpa;
    return g_st4_vol.num_fibers;
}

uint32_t bloom_wasm_st4_render(float cam_yaw, float cam_pitch, float current_t,
                               uint32_t pip_w, uint32_t pip_h,
                               uint32_t out_w, uint32_t out_h) {
    if (out_w == 0u || out_h == 0u ||
        out_w > BLOOM_WASM_ST4_OUT_MAX_W || out_h > BLOOM_WASM_ST4_OUT_MAX_H) {
        return 0u;
    }
    const uint8_t *pip = NULL;
    if (pip_w > 0u && pip_h > 0u &&
        pip_w <= BLOOM_WASM_SQR_MAX_W && pip_h <= BLOOM_WASM_SQR_MAX_H) {
        bloom_surv_draw_hud_rgba8(&g_surv_state, g_sqr_frame_buf, pip_w, pip_h);
        pip = g_sqr_frame_buf;
    }
    BloomSt4Hyperplane hp;
    bloom_st4_make_oblique_slice(0.55f * sinf(current_t * 4.5f),
                                 -0.28f * cosf(current_t * 3.1f),
                                 current_t, &hp);
    return bloom_st4_render_rgba8(&g_st4_vol, &hp, cam_yaw, cam_pitch, current_t,
                                  pip, pip_w, pip_h, g_st4_out, out_w, out_h) ? 1u : 0u;
}

uint8_t *bloom_wasm_st4_get_out_ptr(void)   { return g_st4_out; }
uint32_t *bloom_wasm_st4_get_stats_ptr(void){ return g_st4_stats; }

float *bloom_wasm_aoi_get_out_ptr(void)     { return g_aoi_out; }

uint32_t bloom_wasm_aoi_caliper_edge(uint32_t width, uint32_t height,
                                     float x0, float y0, float x1, float y1) {
    memset(g_aoi_out, 0, sizeof(g_aoi_out));
    if (width == 0u || height == 0u ||
        width > BLOOM_WASM_SQR_MAX_W || height > BLOOM_WASM_SQR_MAX_H) {
        return 0u;
    }
    if (!bloom_aoi_rgba8_to_gray(g_sqr_frame_buf, width, height, g_st4_gray)) {
        return 0u;
    }
    BloomAoiCaliperSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.x0 = x0;
    spec.y0 = y0;
    spec.x1 = x1;
    spec.y1 = y1;
    spec.rake_width = 5.0f;
    spec.sigma = 1.2f;
    spec.min_contrast = 12.0f;
    spec.min_separation_px = 2.0f;
    spec.sample_step_px = 0.5f;
    spec.polarity = BLOOM_AOI_POLARITY_ANY;

    BloomAoiEdge edges[8];
    uint32_t count = 0u;
    if (!bloom_aoi_caliper_edges(g_st4_gray, width, height, &spec,
                                 &g_aoi_scratch, edges, 8u, &count)) {
        return 0u;
    }
    if (count > 0u) {
        g_aoi_out[0] = edges[0].x;
        g_aoi_out[1] = edges[0].y;
        g_aoi_out[2] = edges[0].strength;
        g_aoi_out[3] = edges[0].s_px;
    }
    return count;
}

float *bloom_wasm_mosse_get_out_ptr(void)   { return g_mosse_out; }

uint32_t bloom_wasm_mosse_init(uint32_t width, uint32_t height,
                               float cx, float cy, float bw, float bh) {
    memset(g_mosse_out, 0, sizeof(g_mosse_out));
    if (width == 0u || height == 0u ||
        width > BLOOM_WASM_SQR_MAX_W || height > BLOOM_WASM_SQR_MAX_H) {
        return 0u;
    }
    bloom_mosse_init(&g_mosse_state, NULL);
    bool ok = bloom_mosse_init_target_rgba8(&g_mosse_state, g_sqr_frame_buf,
                                            width, height, cx, cy, bw, bh);
    if (ok) {
        g_mosse_out[0] = g_mosse_state.cx;
        g_mosse_out[1] = g_mosse_state.cy;
        g_mosse_out[2] = 0.0f;
        g_mosse_out[3] = 1.0f;
    }
    return ok ? 1u : 0u;
}

uint32_t bloom_wasm_mosse_step(uint32_t width, uint32_t height) {
    if (width == 0u || height == 0u ||
        width > BLOOM_WASM_SQR_MAX_W || height > BLOOM_WASM_SQR_MAX_H) {
        return 0u;
    }
    BloomMosseResult res;
    memset(&res, 0, sizeof(res));
    bool locked = bloom_mosse_step_rgba8(&g_mosse_state, g_sqr_frame_buf, width, height, &res);
    g_mosse_out[0] = res.cx;
    g_mosse_out[1] = res.cy;
    g_mosse_out[2] = res.psr;
    g_mosse_out[3] = locked ? 1.0f : 0.0f;
    g_mosse_out[4] = res.gimbal_err_x;
    g_mosse_out[5] = res.gimbal_err_y;
    return locked ? 1u : 0u;
}
