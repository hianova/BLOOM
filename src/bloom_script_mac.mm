#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

#include "bloom_abi.h"
#include "bloom_atlas.h"
#include "bloom_audio.h"
#include "bloom_bobj.h"
#include "bloom_camera.h"
#include "bloom_gpu.h"
#include "bloom_host.h"
#include "bloom_mesh_builder.h"
#include "bloom_scene.h"
#include "bloom_script.h"
#include "bloom_sdk.h"
#include "bloom_vision.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

struct ScriptBurstCue {
    float            at_sec;
    bool             fired;
    BloomVfxBurstDesc desc;
};

struct ScriptAudioCue {
    float           at_sec;
    bool            fired;
    BloomAudioEvent ev;
};

struct ScriptEntityMeta {
    std::string id;
    uint16_t    tpl_id = 0u;
    float       init_pos[3]{};
    float       hint_scale = 1.0f;
    float       radius = 0.5f;
    bool        is_plane = false;
};

struct LoadedScriptScene {
    uint32_t vp_w = 1280u;
    uint32_t vp_h = 720u;
    uint32_t frames = 45u;
    uint32_t fps = 30u;
    BloomCamController cam_ctrl{};
    float orbit_deg_per_sec = 0.0f;
    std::vector<ScriptBurstCue> vfx_cues;
    std::vector<ScriptAudioCue> audio_cues;
    std::vector<ScriptEntityMeta> entities;
};

static std::string jstr(id obj, const char *fb = "") {
    if (!obj || obj == (id)[NSNull null]) return fb ? std::string(fb) : "";
    if ([obj isKindOfClass:[NSString class]]) {
        const char *s = [(NSString *)obj UTF8String];
        return s ? std::string(s) : "";
    }
    return fb ? std::string(fb) : "";
}

static float jf32(id obj, float fb) {
    if (!obj || obj == (id)[NSNull null]) return fb;
    if ([obj isKindOfClass:[NSNumber class]]) return [(NSNumber *)obj floatValue];
    return fb;
}

static uint32_t ju32(id obj, uint32_t fb) {
    if (!obj || obj == (id)[NSNull null]) return fb;
    if ([obj isKindOfClass:[NSNumber class]]) return (uint32_t)[(NSNumber *)obj unsignedLongLongValue];
    return fb;
}

static bool jbool(id obj, bool fb) {
    if (!obj || obj == (id)[NSNull null]) return fb;
    if ([obj isKindOfClass:[NSNumber class]]) return [(NSNumber *)obj boolValue];
    return fb;
}

static void jvec3(id obj, float out[3], const float fb[3]) {
    out[0] = fb[0]; out[1] = fb[1]; out[2] = fb[2];
    if ([obj isKindOfClass:[NSArray class]] && [(NSArray *)obj count] >= 3u) {
        NSArray *a = (NSArray *)obj;
        out[0] = jf32(a[0], fb[0]);
        out[1] = jf32(a[1], fb[1]);
        out[2] = jf32(a[2], fb[2]);
    }
}

static uint32_t parse_rgba(id obj, uint32_t fb) {
    if (!obj || obj == (id)[NSNull null]) return fb;
    if ([obj isKindOfClass:[NSNumber class]]) {
        return (uint32_t)[(NSNumber *)obj unsignedLongLongValue];
    }
    if ([obj isKindOfClass:[NSArray class]] && [(NSArray *)obj count] >= 4u) {
        NSArray *a = (NSArray *)obj;
        auto ch = [](id v) -> uint32_t {
            float f = jf32(v, 1.0f);
            if (f <= 1.0f) f *= 255.0f;
            return (uint32_t)std::clamp((int)lroundf(f), 0, 255);
        };
        return BLOOM_RGBA(ch(a[0]), ch(a[1]), ch(a[2]), ch(a[3]));
    }
    if ([obj isKindOfClass:[NSString class]]) {
        std::string s = jstr(obj);
        if (!s.empty() && s[0] == '#') s = s.substr(1);
        if (s.size() == 6u) s += "FF";
        if (s.size() == 8u) {
            unsigned long v = std::strtoul(s.c_str(), nullptr, 16);
            uint32_t r = (uint32_t)((v >> 24u) & 0xFFu);
            uint32_t g = (uint32_t)((v >> 16u) & 0xFFu);
            uint32_t b = (uint32_t)((v >> 8u) & 0xFFu);
            uint32_t a = (uint32_t)(v & 0xFFu);
            return BLOOM_RGBA(r, g, b, a);
        }
    }
    return fb;
}

static void euler_deg_to_quat(const float deg[3], float out_q[4]) {
    const float kDegToRad = 3.14159265359f / 180.0f;
    float rx = deg[0] * kDegToRad * 0.5f;
    float ry = deg[1] * kDegToRad * 0.5f;
    float rz = deg[2] * kDegToRad * 0.5f;
    float cx = cosf(rx), sx = sinf(rx);
    float cy = cosf(ry), sy = sinf(ry);
    float cz = cosf(rz), sz = sinf(rz);
    out_q[0] = sx * cy * cz + cx * sy * sz;
    out_q[1] = cx * sy * cz - sx * cy * sz;
    out_q[2] = cx * cy * sz + sx * sy * cz;
    out_q[3] = cx * cy * cz - sx * sy * sz;
}

static void script_measure_cb(void *userdata, const char *utf8, float font_px,
                              float max_width, float *out_w, float *out_h) {
    BloomAtlas *atlas = static_cast<BloomAtlas *>(userdata);
    bloom_atlas_measure_text(atlas, utf8, font_px, max_width, out_w, out_h);
}

static bool populate_scene_from_json(const char *json_path, BloomGpu *gpu, BloomScene *scene,
                                     LoadedScriptScene *out_meta) {
    if (!json_path || !gpu || !scene || !out_meta) return false;
    NSString *nsPath = [NSString stringWithUTF8String:json_path];
    NSData *data = [NSData dataWithContentsOfFile:nsPath];
    if (!data) {
        fprintf(stderr, "bloom_script: cannot read %s\n", json_path);
        return false;
    }
    NSError *err = nil;
    id rootObj = [NSJSONSerialization JSONObjectWithData:data options:0 error:&err];
    if (!rootObj || ![rootObj isKindOfClass:[NSDictionary class]] || err) {
        fprintf(stderr, "bloom_script: invalid JSON in %s\n", json_path);
        return false;
    }
    NSDictionary *root = (NSDictionary *)rootObj;

    bloom_scene_set_text_measurer(scene, script_measure_cb, bloom_gpu_get_atlas(gpu));
    bloom_scene_clear_lights(scene);
    bloom_timeline_clear(scene);
    out_meta->vfx_cues.clear();
    out_meta->audio_cues.clear();
    out_meta->entities.clear();

    if ([root[@"viewport"] isKindOfClass:[NSDictionary class]]) {
        NSDictionary *vp = root[@"viewport"];
        out_meta->vp_w = std::clamp(ju32(vp[@"width"], 1280u), 64u, 3840u);
        out_meta->vp_h = std::clamp(ju32(vp[@"height"], 720u), 64u, 2160u);
        out_meta->frames = std::clamp(ju32(vp[@"frames"], 45u), 1u, 3600u);
        out_meta->fps = std::clamp(ju32(vp[@"fps"], 30u), 1u, 120u);
    }

    BloomEnvironment env = bloom_environment_default();
    if ([root[@"environment"] isKindOfClass:[NSDictionary class]]) {
        NSDictionary *ed = root[@"environment"];
        if ([ed[@"clear_rgba"] isKindOfClass:[NSArray class]] && [(NSArray *)ed[@"clear_rgba"] count] >= 4u) {
            NSArray *a = ed[@"clear_rgba"];
            for (int i = 0; i < 4; ++i) env.clear_rgba[i] = jf32(a[(NSUInteger)i], env.clear_rgba[i]);
        }
        jvec3(ed[@"sky_zenith"], env.sky_zenith, env.sky_zenith);
        jvec3(ed[@"sky_ground"], env.sky_ground, env.sky_ground);
        jvec3(ed[@"fog_color"], env.fog_color, env.fog_color);
        env.fog_density = jf32(ed[@"fog_density"], env.fog_density);
        env.exposure = jf32(ed[@"exposure"], env.exposure);
        env.env_intensity = jf32(ed[@"env_intensity"], env.env_intensity);
    }
    bloom_scene_set_environment(scene, &env);

    BloomPostFxConfig pfx = bloom_postfx_default_config();
    if ([root[@"postfx"] isKindOfClass:[NSDictionary class]]) {
        NSDictionary *pd = root[@"postfx"];
        pfx.enabled = jbool(pd[@"enabled"], false);
        pfx.bloom_threshold = jf32(pd[@"bloom_threshold"], pfx.bloom_threshold);
        pfx.bloom_intensity = jf32(pd[@"bloom_intensity"], pfx.bloom_intensity);
        pfx.vignette = jf32(pd[@"vignette"], pfx.vignette);
        pfx.exposure_override = jf32(pd[@"exposure_override"], pfx.exposure_override);
    }
    bloom_gpu_set_postfx(gpu, &pfx);

    BloomShadowConfig sh = bloom_shadow_default_config();
    if ([root[@"shadow"] isKindOfClass:[NSDictionary class]]) {
        NSDictionary *sd = root[@"shadow"];
        sh.enabled = jbool(sd[@"enabled"], false);
        sh.resolution = ju32(sd[@"resolution"], sh.resolution);
        sh.ortho_extent = jf32(sd[@"ortho_extent"], sh.ortho_extent);
        sh.bias = jf32(sd[@"bias"], sh.bias);
        sh.normal_bias = jf32(sd[@"normal_bias"], sh.normal_bias);
        sh.strength = jf32(sd[@"strength"], sh.strength);
        jvec3(sd[@"focus"], sh.focus, sh.focus);
    }
    bloom_gpu_set_shadow(gpu, &sh);

    const float def_tgt[3] = {0.0f, 0.8f, 0.0f};
    bloom_cam_init_orbit(&out_meta->cam_ctrl, def_tgt, 0.55f, 0.42f, 8.5f);
    out_meta->cam_ctrl.focal = 1.65f;
    out_meta->orbit_deg_per_sec = 0.0f;
    if ([root[@"camera"] isKindOfClass:[NSDictionary class]]) {
        NSDictionary *cd = root[@"camera"];
        const float kDegToRad = 3.14159265359f / 180.0f;
        jvec3(cd[@"target"], out_meta->cam_ctrl.target, out_meta->cam_ctrl.target);
        if (cd[@"yaw_deg"]) out_meta->cam_ctrl.yaw = jf32(cd[@"yaw_deg"], 30.0f) * kDegToRad;
        if (cd[@"pitch_deg"]) out_meta->cam_ctrl.pitch = jf32(cd[@"pitch_deg"], 24.0f) * kDegToRad;
        out_meta->cam_ctrl.distance = jf32(cd[@"dist"], out_meta->cam_ctrl.distance);
        out_meta->cam_ctrl.target_yaw = out_meta->cam_ctrl.yaw;
        out_meta->cam_ctrl.target_pitch = out_meta->cam_ctrl.pitch;
        out_meta->cam_ctrl.target_distance = out_meta->cam_ctrl.distance;
        out_meta->cam_ctrl.focal = jf32(cd[@"focal"], out_meta->cam_ctrl.focal);
        out_meta->cam_ctrl.trauma = jf32(cd[@"trauma"], 0.0f);
        out_meta->orbit_deg_per_sec = jf32(cd[@"orbit_deg_per_sec"], 0.0f);
    }
    BloomCamera cam = bloom_cam_step(&out_meta->cam_ctrl, 0.0f);
    bloom_scene_set_camera(scene, &cam);

    if ([root[@"lights"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"lights"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *ld = (NSDictionary *)item;
            BloomLight32 lt{};
            std::string ks = jstr(ld[@"kind"], "dir");
            lt.kind = (ks == "point") ? BLOOM_LIGHT_POINT : BLOOM_LIGHT_DIR;
            const float def_dir[3] = {-0.45f, -0.78f, 0.43f};
            jvec3(ld[@"pos_or_dir"], lt.pos_or_dir, def_dir);
            lt.range = jf32(ld[@"range"], 18.0f);
            lt.rgba8_color = parse_rgba(ld[@"rgba"] ? ld[@"rgba"] : ld[@"color"], BLOOM_RGBA(255, 248, 236, 255));
            lt.intensity = jf32(ld[@"intensity"], 2.2f);
            bloom_scene_add_light(scene, &lt);
        }
    }

    std::unordered_map<std::string, uint16_t> mat_map;
    if ([root[@"materials"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"materials"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *md = (NSDictionary *)item;
            BloomMaterial32 mat{};
            mat.base_rgba8 = parse_rgba(md[@"base_rgba"], BLOOM_RGBA(220, 226, 238, 255));
            mat.emissive_rgba8 = parse_rgba(md[@"emissive_rgba"], BLOOM_RGBA(0, 0, 0, 255));
            mat.metallic_f16 = bloom_f32_to_f16(jf32(md[@"metallic"], 0.15f));
            mat.roughness_f16 = bloom_f32_to_f16(jf32(md[@"roughness"], 0.45f));
            mat.ao_f16 = bloom_f32_to_f16(jf32(md[@"ao"], 1.0f));
            mat.normal_scale_f16 = bloom_f32_to_f16(1.0f);
            mat.flags = jbool(md[@"unlit"], false) ? BLOOM_MAT_FLAG_UNLIT : BLOOM_MAT_FLAG_PBR;
            if (jbool(md[@"double_sided"], false)) mat.flags |= BLOOM_MAT_FLAG_DOUBLE_SIDED;
            if (jbool(md[@"no_fog"], false)) mat.flags |= BLOOM_MAT_FLAG_NO_FOG;
            uint16_t mid = bloom_scene_add_material(scene, &mat);
            std::string id_s = jstr(md[@"id"]);
            if (!id_s.empty()) mat_map[id_s] = mid;
        }
    }

    struct AssetTpl {
        uint16_t tpl_id = 0u;
        float    center[3]{};
        float    scale[3]{1.0f, 1.0f, 1.0f};
        bool     is_plane = false;
        float    radius = 0.5f;
    };
    std::unordered_map<std::string, AssetTpl> asset_map;
    if ([root[@"assets"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"assets"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *ad = (NSDictionary *)item;
            std::string aid = jstr(ad[@"id"]);
            std::string akind = jstr(ad[@"kind"], "box");
            if (aid.empty()) continue;

            if (akind == "bobc" || akind == "bobr") {
                std::string apath = jstr(ad[@"path"]);
                if (!apath.empty()) {
                    BloomBobjDoc doc{};
                    if (bloom_bobj_load_file(apath.c_str(), &doc)) {
                        bloom_scene_load_bobj(scene, &doc, true);
                        bloom_bobj_free(&doc);
                    }
                }
                continue;
            }

            uint8_t def_mat = (uint8_t)ju32(ad[@"mat_id"], 0u);
            if (ad[@"material"]) {
                auto it = mat_map.find(jstr(ad[@"material"]));
                if (it != mat_map.end()) def_mat = (uint8_t)it->second;
            }
            BloomMeshBuilder mb{};
            bloom_mb_init(&mb);
            if (akind == "plane") {
                bloom_mb_add_plane_grid(&mb, jf32(ad[@"width"], 12.0f), jf32(ad[@"depth"], 12.0f),
                                        ju32(ad[@"seg_x"], 4u), ju32(ad[@"seg_z"], 4u), def_mat);
            } else if (akind == "sphere") {
                bloom_mb_add_sphere(&mb, jf32(ad[@"radius"], 0.7f), ju32(ad[@"seg_u"], 20u),
                                    ju32(ad[@"seg_v"], 12u), false, def_mat);
            } else if (akind == "cylinder") {
                bloom_mb_add_cylinder(&mb, jf32(ad[@"r_top"], 0.45f), jf32(ad[@"r_bot"], 0.45f),
                                      jf32(ad[@"height"], 1.5f), ju32(ad[@"segs"], 20u), def_mat);
            } else {
                const float def_sz[3] = {1.0f, 1.0f, 1.0f};
                float sz[3]{};
                jvec3(ad[@"size"], sz, def_sz);
                bloom_mb_add_box(&mb, sz[0], sz[1], sz[2], def_mat);
            }
            AssetTpl tpl{};
            tpl.tpl_id = bloom_mb_commit_template(&mb, scene, aid.c_str(), tpl.center, tpl.scale);
            bloom_mb_free(&mb);
            tpl.is_plane = (akind == "plane");
            tpl.radius = std::max({tpl.scale[0], tpl.scale[1], tpl.scale[2]}) * 1.48f;
            if (tpl.tpl_id != UINT16_MAX) asset_map[aid] = tpl;
        }
    }

    if ([root[@"objects"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"objects"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *od = (NSDictionary *)item;
            std::string oid = jstr(od[@"id"]);
            std::string asset_name = jstr(od[@"asset"]);
            auto it = asset_map.find(asset_name);
            if (oid.empty() || it == asset_map.end()) continue;
            const float z3[3] = {0.0f, 0.0f, 0.0f};
            const float o3[3] = {1.0f, 1.0f, 1.0f};
            float pos[3]{}, rdeg[3]{}, u_sc[3]{}, q[4]{};
            jvec3(od[@"pos"], pos, z3);
            jvec3(od[@"rot_deg"], rdeg, z3);
            jvec3(od[@"scale"], u_sc, o3);
            euler_deg_to_quat(rdeg, q);
            float sc[3] = {
                it->second.scale[0] * u_sc[0],
                it->second.scale[1] * u_sc[1],
                it->second.scale[2] * u_sc[2]
            };
            pos[0] += it->second.center[0] * u_sc[0];
            pos[1] += it->second.center[1] * u_sc[1];
            pos[2] += it->second.center[2] * u_sc[2];
            uint32_t rgba = parse_rgba(od[@"rgba"], BLOOM_RGBA(255, 255, 255, 255));
            BloomHandle oh = bloom_scene_spawn_object(scene, oid.c_str(), it->second.tpl_id, pos, q, sc, rgba, nullptr);
            if (oh != BLOOM_HANDLE_NULL) {
                if (od[@"material"]) {
                    auto mit = mat_map.find(jstr(od[@"material"]));
                    if (mit != mat_map.end()) bloom_scene_set_object_material(scene, oh, mit->second);
                } else if (bloom_scene_get_materials(scene, nullptr) > 0u) {
                    bloom_scene_set_object_vtx_mat(scene, oh, true);
                }
                ScriptEntityMeta em{};
                em.id = oid;
                em.tpl_id = it->second.tpl_id;
                em.init_pos[0] = pos[0];
                em.init_pos[1] = pos[1];
                em.init_pos[2] = pos[2];
                em.hint_scale = (sc[0] + sc[1] + sc[2]) / 3.0f;
                em.radius = std::max(0.1f, it->second.radius * ((u_sc[0] + u_sc[1] + u_sc[2]) / 3.0f));
                em.is_plane = it->second.is_plane;
                out_meta->entities.push_back(em);
            }
        }
    }

    if ([root[@"animations"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"animations"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *ad = (NSDictionary *)item;
            std::string tgt = jstr(ad[@"target"]);
            if (tgt.empty()) continue;
            BloomAnimTrack tr{};
            tr.target_key = bloom_fnv1a64(tgt.c_str());
            std::string ch = jstr(ad[@"channel"], "pos_y");
            if (ch == "pos_x") tr.channel = BLOOM_ANIM_POS_X;
            else if (ch == "pos_y") tr.channel = BLOOM_ANIM_POS_Y;
            else if (ch == "pos_z") tr.channel = BLOOM_ANIM_POS_Z;
            else if (ch == "rot_y") tr.channel = BLOOM_ANIM_ROT_Y;
            else if (ch == "scale") tr.channel = BLOOM_ANIM_SCALE;
            else if (ch == "dof_0") tr.channel = BLOOM_ANIM_DOF_0;
            else if (ch == "dof_1") tr.channel = BLOOM_ANIM_DOF_1;
            else if (ch == "dof_2") tr.channel = BLOOM_ANIM_DOF_2;
            else tr.channel = BLOOM_ANIM_CLIP_D;
            tr.t_start = jf32(ad[@"t_start"], 0.0f);
            tr.t_end = jf32(ad[@"t_end"], 2.0f);
            tr.v_start = jf32(ad[@"v_start"], 0.0f);
            tr.v_end = jf32(ad[@"v_end"], 1.0f);
            std::string es = jstr(ad[@"easing"], "cubic");
            tr.easing = (es == "linear") ? BLOOM_EASE_LINEAR : ((es == "spring") ? BLOOM_EASE_SPRING : BLOOM_EASE_CUBIC_IN_OUT);
            std::string lp = jstr(ad[@"loop"], "once");
            tr.loop_mode = (lp == "repeat") ? BLOOM_LOOP_REPEAT : ((lp == "ping_pong") ? BLOOM_LOOP_PING_PONG : BLOOM_LOOP_ONCE);
            bloom_timeline_add_track(scene, &tr);
        }
        bloom_timeline_set_playing(scene, true);
    }

    if ([root[@"vfx_bursts"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"vfx_bursts"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *vd = (NSDictionary *)item;
            ScriptBurstCue cue{};
            cue.at_sec = jf32(vd[@"at_sec"], 0.0f);
            cue.fired = false;
            const float dp[3] = {0.0f, 1.0f, 0.0f};
            const float dv[3] = {0.0f, 1.2f, 0.0f};
            jvec3(vd[@"pos"], cue.desc.pos, dp);
            jvec3(vd[@"vel"], cue.desc.vel, dv);
            cue.desc.spread = jf32(vd[@"spread"], 1.2f);
            cue.desc.speed_min = jf32(vd[@"speed_min"], 1.0f);
            cue.desc.speed_max = jf32(vd[@"speed_max"], 3.5f);
            cue.desc.life_min = jf32(vd[@"life_min"], 0.6f);
            cue.desc.life_max = jf32(vd[@"life_max"], 1.4f);
            cue.desc.size_start = jf32(vd[@"size_start"], 0.10f);
            cue.desc.size_end = jf32(vd[@"size_end"], 0.02f);
            cue.desc.rgba_start = parse_rgba(vd[@"rgba_start"], BLOOM_RGBA(255, 220, 120, 255));
            cue.desc.rgba_end = parse_rgba(vd[@"rgba_end"], BLOOM_RGBA(56, 208, 255, 0));
            cue.desc.count = ju32(vd[@"count"], 64u);
            cue.desc.gravity = jf32(vd[@"gravity"], -4.5f);
            cue.desc.drag = jf32(vd[@"drag"], 1.2f);
            cue.desc.emissive_boost = jf32(vd[@"emissive_boost"], 2.4f);
            cue.desc.additive = jbool(vd[@"additive"], true);
            out_meta->vfx_cues.push_back(cue);
        }
    }

    if ([root[@"audio_cues"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"audio_cues"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *ad = (NSDictionary *)item;
            ScriptAudioCue ac{};
            ac.at_sec = jf32(ad[@"at_sec"], 0.0f);
            ac.fired = false;
            std::string ks = jstr(ad[@"kind"], "chime");
            if (ks == "impulse") ac.ev.kind = BLOOM_AUDIO_IMPULSE_HIT;
            else if (ks == "alert") ac.ev.kind = BLOOM_AUDIO_ALERT_HAZARD;
            else if (ks == "whoosh") ac.ev.kind = BLOOM_AUDIO_WHOOSH_TRANSIT;
            else if (ks == "click") ac.ev.kind = BLOOM_AUDIO_UI_CLICK;
            else if (ks == "pulse") ac.ev.kind = BLOOM_AUDIO_AMBIENT_PULSE;
            else ac.ev.kind = BLOOM_AUDIO_CHIME_COLLECT;
            ac.ev.source_id = ju32(ad[@"source_id"], 1u);
            ac.ev.gain = jf32(ad[@"gain"], 0.45f);
            ac.ev.pan = jf32(ad[@"pan"], 0.0f);
            ac.ev.pitch_scale = jf32(ad[@"pitch_scale"], 1.0f);
            out_meta->audio_cues.push_back(ac);
        }
    }

    /* Strict allowlisted A2UI-style 2D UI tree */
    std::unordered_map<std::string, BloomHandle> ui_map;
    if ([root[@"ui_a2ui"] isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)root[@"ui_a2ui"]) {
            if (![item isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *ud = (NSDictionary *)item;
            std::string uid = jstr(ud[@"id"]);
            std::string ukind = jstr(ud[@"kind"], "Text");
            if (uid.empty()) continue;

            BloomUiKind kind;
            if (ukind == "Panel" || ukind == "Card" || ukind == "Column" || ukind == "Row") kind = BLOOM_UI_PANEL;
            else if (ukind == "Button") kind = BLOOM_UI_BUTTON;
            else if (ukind == "Progress") kind = BLOOM_UI_PROGRESS;
            else if (ukind == "Toast") kind = BLOOM_UI_TOAST;
            else if (ukind == "Text") kind = BLOOM_UI_TEXT;
            else continue; /* Strict catalog allowlist */

            std::string parent_s = jstr(ud[@"parent"]);
            std::string lbl_s = jstr(ud[@"label"]);
            BloomUiNodeDesc d{};
            d.id = uid.c_str();
            d.parent = (!parent_s.empty() && ui_map.count(parent_s)) ? ui_map[parent_s] : BLOOM_HANDLE_NULL;
            d.kind = kind;
            d.flex_dir = (ukind == "Row" || jstr(ud[@"flex_dir"]) == "row") ? BLOOM_FLEX_ROW : BLOOM_FLEX_COL;
            d.x = jf32(ud[@"x"], 24.0f);
            d.y = jf32(ud[@"y"], 24.0f);
            d.w = jf32(ud[@"w"], 0.0f);
            d.h = jf32(ud[@"h"], (kind == BLOOM_UI_PROGRESS) ? 14.0f : ((kind == BLOOM_UI_TEXT) ? 26.0f : 0.0f));
            d.pad = jf32(ud[@"pad"], (kind == BLOOM_UI_PANEL) ? 14.0f : 6.0f);
            d.gap = jf32(ud[@"gap"], 8.0f);
            d.radius_px = jf32(ud[@"radius"], 8.0f);
            d.border_px = jf32(ud[@"border_px"], (kind == BLOOM_UI_PANEL || kind == BLOOM_UI_TOAST) ? 1.5f : 0.0f);
            d.font_px = jf32(ud[@"font_px"], 16.0f);
            d.fill_rgba8 = parse_rgba(ud[@"fill_rgba"], (kind == BLOOM_UI_TEXT) ? 0u : BLOOM_RGBA(16, 22, 34, 218));
            d.border_rgba8 = parse_rgba(ud[@"border_rgba"], (kind == BLOOM_UI_TEXT) ? 0u : BLOOM_RGBA(56, 208, 255, 190));
            d.text_rgba8 = parse_rgba(ud[@"text_rgba"], BLOOM_RGBA(236, 242, 250, 255));
            d.label = lbl_s.c_str();
            d.progress_t = jf32(ud[@"progress"], 0.75f);
            d.action_mask = (kind == BLOOM_UI_BUTTON) ? BLOOM_ACT_CLICK : BLOOM_ACT_NONE;
            BloomHandle h = bloom_scene_add_ui(scene, &d);
            if (h != BLOOM_HANDLE_NULL) ui_map[uid] = h;
        }
    }

    return true;
}

static bool encode_mp4_with_ffmpeg(const std::vector<uint8_t> &all_rgba, uint32_t w, uint32_t h,
                                   uint32_t frames, uint32_t fps, const char *wav_path,
                                   const char *out_mp4, const char *codec) {
    char dim[64], fps_s[32];
    snprintf(dim, sizeof(dim), "%ux%u", w, h);
    snprintf(fps_s, sizeof(fps_s), "%u", fps);

    int pipefd[2];
    if (pipe(pipefd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]); close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[1]);
        dup2(pipefd[0], STDIN_FILENO);
        close(pipefd[0]);
        std::vector<const char *> args = {
            "ffmpeg", "-y", "-loglevel", "error",
            "-f", "rawvideo", "-pix_fmt", "rgba", "-s", dim, "-r", fps_s, "-i", "-"
        };
        if (wav_path && wav_path[0]) {
            args.push_back("-i"); args.push_back(wav_path);
            args.push_back("-c:a"); args.push_back("aac");
            args.push_back("-b:a"); args.push_back("128k");
            args.push_back("-shortest");
        }
        args.push_back("-c:v"); args.push_back(codec);
        if (std::strcmp(codec, "h264_videotoolbox") == 0) {
            args.push_back("-b:v"); args.push_back("8M");
        } else {
            args.push_back("-preset"); args.push_back("fast");
            args.push_back("-crf"); args.push_back("20");
        }
        args.push_back("-pix_fmt"); args.push_back("yuv420p");
        args.push_back("-movflags"); args.push_back("+faststart");
        args.push_back(out_mp4);
        args.push_back(nullptr);
        execvp("ffmpeg", const_cast<char *const *>(args.data()));
        _exit(127);
    }

    close(pipefd[0]);
    const size_t frame_bytes = (size_t)w * (size_t)h * 4u;
    const size_t total_bytes = frame_bytes * (size_t)frames;
    size_t written = 0u;
    bool write_ok = true;
    while (written < total_bytes) {
        ssize_t n = write(pipefd[1], all_rgba.data() + written, total_bytes - written);
        if (n <= 0) {
            write_ok = false;
            break;
        }
        written += (size_t)n;
    }
    close(pipefd[1]);
    int status = 0;
    waitpid(pid, &status, 0);
    return write_ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool write_rgba8_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!path || !rgba || w == 0u || h == 0u) return false;
    @autoreleasepool {
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
            initWithBitmapDataPlanes:nullptr
                          pixelsWide:(NSInteger)w
                          pixelsHigh:(NSInteger)h
                       bitsPerSample:8
                     samplesPerPixel:4
                            hasAlpha:YES
                            isPlanar:NO
                      colorSpaceName:NSDeviceRGBColorSpace
                         bytesPerRow:(NSInteger)(w * 4u)
                        bitsPerPixel:32];
        if (!rep) return false;
        uint8_t *dst = [rep bitmapData];
        if (!dst) return false;
        const size_t px_cnt = (size_t)w * (size_t)h;
        for (size_t i = 0u; i < px_cnt; ++i) {
            dst[i * 4u + 0u] = rgba[i * 4u + 0u];
            dst[i * 4u + 1u] = rgba[i * 4u + 1u];
            dst[i * 4u + 2u] = rgba[i * 4u + 2u];
            dst[i * 4u + 3u] = 255u;
        }
        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (!png) return false;
        NSString *nsPath = [NSString stringWithUTF8String:path];
        if (!nsPath) return false;
        return [png writeToFile:nsPath atomically:YES];
    }
}

static bool write_rgba8_ppm(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!path || !rgba || w == 0u || h == 0u) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    const size_t px_cnt = (size_t)w * (size_t)h;
    std::vector<uint8_t> rgb(px_cnt * 3u);
    for (size_t i = 0u; i < px_cnt; ++i) {
        rgb[i * 3u + 0u] = rgba[i * 4u + 0u];
        rgb[i * 3u + 1u] = rgba[i * 4u + 1u];
        rgb[i * 3u + 2u] = rgba[i * 4u + 2u];
    }
    size_t wr = fwrite(rgb.data(), 1u, rgb.size(), fp);
    fclose(fp);
    return wr == rgb.size();
}

static bool resolve_preset_angles(const char *view, float *out_yaw, float *out_pitch) {
    if (!view) return false;
    if (strcmp(view, "front") == 0) { *out_yaw = 0.0f;          *out_pitch = 0.05f; return true; }
    if (strcmp(view, "back") == 0)  { *out_yaw = 3.14159265f;   *out_pitch = 0.05f; return true; }
    if (strcmp(view, "right") == 0) { *out_yaw = 1.57079633f;   *out_pitch = 0.05f; return true; }
    if (strcmp(view, "left") == 0)  { *out_yaw = -1.57079633f;  *out_pitch = 0.05f; return true; }
    if (strcmp(view, "top") == 0)   { *out_yaw = 0.0f;          *out_pitch = 1.48f; return true; }
    if (strcmp(view, "iso") == 0)   { *out_yaw = 0.78539816f;   *out_pitch = 0.55f; return true; }
    return false;
}

static bool apply_preset_view_camera(const LoadedScriptScene &meta, const char *view, BloomScene *scene) {
    float yaw = 0.0f, pitch = 0.0f;
    if (!resolve_preset_angles(view, &yaw, &pitch)) return false;
    BloomCamController vc = meta.cam_ctrl;
    if (vc.distance < 0.25f) {
        vc.distance = 6.0f;
        vc.target_distance = 6.0f;
    }
    vc.mode = BLOOM_CAM_ORBIT;
    vc.yaw = yaw;
    vc.target_yaw = yaw;
    vc.pitch = pitch;
    vc.target_pitch = pitch;
    vc.trauma = 0.0f;
    BloomCamera c = bloom_cam_step(&vc, 0.0f);
    bloom_scene_set_camera(scene, &c);
    return true;
}

bool bloom_script_render_file(const char *json_path, const BloomScriptRenderOpts *opts,
                              BloomScriptRenderStats *out_stats) {
    if (!json_path) return false;
    BloomScriptRenderStats st{};
    BloomGpu *gpu = bloom_gpu_create(nullptr, nullptr);
    if (!gpu) return false;
    BloomScene *scene = bloom_scene_create();
    if (!scene) { bloom_gpu_destroy(gpu); return false; }

    LoadedScriptScene meta{};
    if (!populate_scene_from_json(json_path, gpu, scene, &meta)) {
        bloom_scene_destroy(scene);
        bloom_gpu_destroy(gpu);
        return false;
    }

    const char *view = (opts && opts->view && opts->view[0]) ? opts->view : nullptr;
    bool is_quad = (view != nullptr && strcmp(view, "quad") == 0);
    if (view && !is_quad && strcmp(view, "scene") != 0) {
        apply_preset_view_camera(meta, view, scene);
    }

    uint32_t vp_w = (opts && opts->width > 0u) ? opts->width : meta.vp_w;
    uint32_t vp_h = (opts && opts->height > 0u) ? opts->height : meta.vp_h;
    uint32_t frames = (opts && opts->frames > 0u) ? opts->frames : meta.frames;
    uint32_t fps = (opts && opts->fps > 0u) ? opts->fps : meta.fps;
    float dt = 1.0f / (float)std::max(fps, 1u);
    const float kDegToRad = 3.14159265359f / 180.0f;

    bool need_audio = ((opts && opts->out_mp4) || (opts && opts->out_wav)) && !meta.audio_cues.empty();
    BloomAudio *audio = need_audio ? bloom_audio_create(true) : nullptr;
    uint32_t spf = 48000u / std::max(fps, 1u);
    std::vector<float> audio_pcm;
    if (audio) audio_pcm.resize((size_t)frames * (size_t)spf * 2u, 0.0f);

    bool need_rgba = (opts && opts->out_mp4 && opts->out_mp4[0]);
    const size_t frame_bytes = (size_t)vp_w * (size_t)vp_h * 4u;
    std::vector<uint8_t> all_rgba;
    if (need_rgba) all_rgba.resize(frame_bytes * (size_t)frames);

    double sum_gpu_ms = 0.0;
    for (uint32_t f = 0u; f < frames; ++f) {
        float t_sec = (float)f * dt;
        if (f > 0u) {
            bloom_timeline_step(scene, dt);
            if (fabsf(meta.orbit_deg_per_sec) > 1e-4f || meta.cam_ctrl.trauma > 1e-4f) {
                meta.cam_ctrl.yaw += meta.orbit_deg_per_sec * kDegToRad * dt;
                meta.cam_ctrl.target_yaw = meta.cam_ctrl.yaw;
                BloomCamera c = bloom_cam_step(&meta.cam_ctrl, dt);
                bloom_scene_set_camera(scene, &c);
            }
            bloom_gpu_vfx_step(gpu, dt);
        }
        for (auto &vc : meta.vfx_cues) {
            if (!vc.fired && t_sec + 1e-4f >= vc.at_sec) {
                bloom_gpu_vfx_emit_burst(gpu, &vc.desc);
                vc.fired = true;
            }
        }
        if (audio) {
            for (auto &ac : meta.audio_cues) {
                if (!ac.fired && t_sec + 1e-4f >= ac.at_sec) {
                    bloom_audio_push(audio, &ac.ev);
                    ac.fired = true;
                }
            }
            bloom_audio_render_pcm(audio, audio_pcm.data() + (size_t)f * (size_t)spf * 2u, spf);
        }

        if (!bloom_gpu_render_headless(gpu, scene, vp_w, vp_h, true)) {
            if (audio) bloom_audio_destroy(audio);
            bloom_scene_destroy(scene);
            bloom_gpu_destroy(gpu);
            return false;
        }
        uint32_t chk = bloom_gpu_headless_checksum(gpu);
        if (f == 0u) st.first_checksum = chk;
        st.last_checksum = chk;
        BloomGpuStats gs = bloom_gpu_get_stats(gpu);
        sum_gpu_ms += gs.last_gpu_ms;
        st.shadow_active = st.shadow_active || gs.shadow_active;
        st.postfx_active = st.postfx_active || gs.postfx_active;

        if (need_rgba) {
            uint32_t rw = 0u, rh = 0u;
            if (!bloom_gpu_readback_headless_rgba8(gpu, all_rgba.data() + (size_t)f * frame_bytes,
                                                   (uint32_t)frame_bytes, &rw, &rh)) {
                if (audio) bloom_audio_destroy(audio);
                bloom_scene_destroy(scene);
                bloom_gpu_destroy(gpu);
                return false;
            }
        }
    }

    st.frames_rendered = frames;
    st.mean_gpu_ms = sum_gpu_ms / (double)frames;

    bool image_ok = true;
    if (is_quad && ((opts && opts->out_png && opts->out_png[0]) || (opts && opts->out_ppm && opts->out_ppm[0]))) {
        uint32_t qw = std::max(64u, vp_w / 2u);
        uint32_t qh = std::max(64u, vp_h / 2u);
        uint32_t out_w = qw * 2u;
        uint32_t out_h = qh * 2u;
        std::vector<uint8_t> quad_rgba((size_t)out_w * (size_t)out_h * 4u, 255u);
        std::vector<uint8_t> tile_rgba((size_t)qw * (size_t)qh * 4u, 0u);
        struct QuadCell { const char *v; uint32_t col; uint32_t row; };
        const QuadCell cells[4] = {
            {"front", 0u, 0u}, {"right", 1u, 0u},
            {"top",   0u, 1u}, {"iso",   1u, 1u},
        };
        BloomCamController saved_cam = meta.cam_ctrl;
        for (int ci = 0; ci < 4; ++ci) {
            apply_preset_view_camera(meta, cells[ci].v, scene);
            if (!bloom_gpu_render_headless(gpu, scene, qw, qh, true)) {
                image_ok = false;
                break;
            }
            uint32_t tw = 0u, th = 0u;
            if (!bloom_gpu_readback_headless_rgba8(gpu, tile_rgba.data(), (uint32_t)tile_rgba.size(), &tw, &th) ||
                tw != qw || th != qh) {
                image_ok = false;
                break;
            }
            for (uint32_t y = 0u; y < qh; ++y) {
                uint32_t dy = cells[ci].row * qh + y;
                uint32_t dx = cells[ci].col * qw;
                memcpy(quad_rgba.data() + ((size_t)dy * (size_t)out_w + (size_t)dx) * 4u,
                       tile_rgba.data() + (size_t)y * (size_t)qw * 4u,
                       (size_t)qw * 4u);
            }
        }
        /* Draw subtle 2px panel dividers */
        for (uint32_t y = 0u; y < out_h; ++y) {
            for (uint32_t x = (qw > 0u ? qw - 1u : 0u); x <= qw && x < out_w; ++x) {
                uint8_t *px = quad_rgba.data() + ((size_t)y * (size_t)out_w + (size_t)x) * 4u;
                px[0] = 42u; px[1] = 52u; px[2] = 68u; px[3] = 255u;
            }
        }
        for (uint32_t y = (qh > 0u ? qh - 1u : 0u); y <= qh && y < out_h; ++y) {
            for (uint32_t x = 0u; x < out_w; ++x) {
                uint8_t *px = quad_rgba.data() + ((size_t)y * (size_t)out_w + (size_t)x) * 4u;
                px[0] = 42u; px[1] = 52u; px[2] = 68u; px[3] = 255u;
            }
        }
        /* Restore original camera & re-render full viewport so Grounded QA snapshot matches scene */
        BloomCamera orig_cam = bloom_cam_step(&saved_cam, 0.0f);
        bloom_scene_set_camera(scene, &orig_cam);
        (void)bloom_gpu_render_headless(gpu, scene, vp_w, vp_h, true);

        if (image_ok && opts->out_png && opts->out_png[0]) {
            image_ok = write_rgba8_png(opts->out_png, quad_rgba.data(), out_w, out_h);
        }
        if (image_ok && opts->out_ppm && opts->out_ppm[0]) {
            image_ok = write_rgba8_ppm(opts->out_ppm, quad_rgba.data(), out_w, out_h);
        }
    } else {
        if (opts && opts->out_ppm && opts->out_ppm[0]) {
            bloom_gpu_save_headless_ppm(gpu, opts->out_ppm);
        }
        if (opts && opts->out_png && opts->out_png[0]) {
            std::vector<uint8_t> single_rgba(frame_bytes, 0u);
            uint32_t rw = 0u, rh = 0u;
            if (!bloom_gpu_readback_headless_rgba8(gpu, single_rgba.data(), (uint32_t)frame_bytes, &rw, &rh) ||
                !write_rgba8_png(opts->out_png, single_rgba.data(), rw, rh)) {
                image_ok = false;
            }
        }
    }

    std::string wav_tmp;
    if (audio) {
        BloomAudioStats ast = bloom_audio_get_stats(audio);
        st.audio_events = (uint32_t)ast.events_pushed;
        st.audio_peak_rms = ast.last_peak_rms;
        if (opts && opts->out_wav && opts->out_wav[0]) {
            bloom_audio_write_wav(audio_pcm.data(), frames * spf, 48000u, opts->out_wav);
        } else if (opts && opts->out_mp4 && opts->out_mp4[0]) {
            wav_tmp = std::string(opts->out_mp4) + ".audio.wav";
            bloom_audio_write_wav(audio_pcm.data(), frames * spf, 48000u, wav_tmp.c_str());
        }
        bloom_audio_destroy(audio);
        audio = nullptr;
    }

    bool mp4_ok = true;
    if (need_rgba) {
        const char *wp = (opts->out_wav && opts->out_wav[0]) ? opts->out_wav : (wav_tmp.empty() ? nullptr : wav_tmp.c_str());
        mp4_ok = encode_mp4_with_ffmpeg(all_rgba, vp_w, vp_h, frames, fps, wp, opts->out_mp4, "h264_videotoolbox");
        if (!mp4_ok) {
            mp4_ok = encode_mp4_with_ffmpeg(all_rgba, vp_w, vp_h, frames, fps, wp, opts->out_mp4, "libx264");
        }
        if (!wav_tmp.empty()) unlink(wav_tmp.c_str());
    }

    BloomSdkSnapshot snap{};
    if (bloom_sdk_capture_snapshot(gpu, scene, vp_w, vp_h, &snap)) {
        for (uint32_t i = 0u; i < snap.entity_cnt; ++i) {
            if (snap.entities[i].visible_px > 0u) st.visible_entities++;
            if (snap.entities[i].domain == BLOOM_GROUND_UI && snap.entities[i].occluded) {
                st.occluded_ui_count++;
            }
        }
        if (opts && opts->out_grounded_json && opts->out_grounded_json[0]) {
            size_t need = bloom_sdk_snapshot_to_json(&snap, nullptr, 0u);
            std::vector<char> sbuf(need + 1u, '\0');
            bloom_sdk_snapshot_to_json(&snap, sbuf.data(), sbuf.size());
            FILE *fp = fopen(opts->out_grounded_json, "wb");
            if (fp) {
                fprintf(fp,
                        "{\n"
                        "  \"frames_rendered\": %u,\n"
                        "  \"first_checksum\": %u,\n"
                        "  \"last_checksum\": %u,\n"
                        "  \"motion_changed\": %s,\n"
                        "  \"mean_gpu_ms\": %.3f,\n"
                        "  \"shadow_active\": %s,\n"
                        "  \"postfx_active\": %s,\n"
                        "  \"audio_events\": %u,\n"
                        "  \"audio_peak_rms\": %.5f,\n"
                        "  \"visible_entities\": %u,\n"
                        "  \"occluded_ui_count\": %u,\n"
                        "  \"snapshot\": %s\n"
                        "}\n",
                        st.frames_rendered, st.first_checksum, st.last_checksum,
                        (st.first_checksum != st.last_checksum) ? "true" : "false",
                        st.mean_gpu_ms,
                        st.shadow_active ? "true" : "false",
                        st.postfx_active ? "true" : "false",
                        st.audio_events, st.audio_peak_rms,
                        st.visible_entities, st.occluded_ui_count,
                        sbuf.data());
                fclose(fp);
            }
        }
        bloom_sdk_free_snapshot(&snap);
    }

    if (out_stats) *out_stats = st;
    bloom_scene_destroy(scene);
    bloom_gpu_destroy(gpu);
    return mp4_ok && image_ok;
}

bool bloom_script_lint_file(const char *json_path, uint32_t width, uint32_t height,
                            BloomLintReport *out_report) {
    if (!json_path || !out_report) return false;
    memset(out_report, 0, sizeof(*out_report));

    BloomGpu *gpu = bloom_gpu_create(nullptr, nullptr);
    if (!gpu) return false;
    BloomScene *scene = bloom_scene_create();
    if (!scene) {
        bloom_gpu_destroy(gpu);
        return false;
    }
    LoadedScriptScene meta{};
    if (!populate_scene_from_json(json_path, gpu, scene, &meta)) {
        bloom_scene_destroy(scene);
        bloom_gpu_destroy(gpu);
        return false;
    }
    uint32_t vp_w = (width > 0u) ? width : meta.vp_w;
    uint32_t vp_h = (height > 0u) ? height : meta.vp_h;

    bool ok = bloom_gpu_render_headless(gpu, scene, vp_w, vp_h, true);
    if (ok) {
        BloomSdkSnapshot snap{};
        ok = bloom_sdk_capture_snapshot(gpu, scene, vp_w, vp_h, &snap);
        if (ok) {
            ok = bloom_sdk_lint_snapshot(scene, &snap, out_report);
            bloom_sdk_free_snapshot(&snap);
        }
    }
    bloom_scene_destroy(scene);
    bloom_gpu_destroy(gpu);
    return ok;
}

struct PreviewApp {
    std::string       json_path;
    BloomGpu         *gpu = nullptr;
    BloomScene       *scene = nullptr;
    BloomAudio       *audio = nullptr;
    LoadedScriptScene meta{};
    time_t            last_mtime = 0;
    double            elapsed_sec = 0.0;
};

static time_t file_mtime_sec(const char *p) {
    struct stat st{};
    if (stat(p, &st) != 0) return 0;
    return st.st_mtimespec.tv_sec;
}

static void pv_init(void *ud, void *layer, uint32_t w, uint32_t h) {
    (void)w; (void)h;
    PreviewApp *app = static_cast<PreviewApp *>(ud);
    app->gpu = bloom_gpu_create(layer, nullptr);
    app->scene = bloom_scene_create();
    app->audio = bloom_audio_create(false);
    if (!app->gpu || !app->scene) return;
    app->last_mtime = file_mtime_sec(app->json_path.c_str());
    populate_scene_from_json(app->json_path.c_str(), app->gpu, app->scene, &app->meta);
}

static void pv_frame(void *ud, double dt_sec, uint32_t w, uint32_t h) {
    PreviewApp *app = static_cast<PreviewApp *>(ud);
    if (!app->gpu || !app->scene) return;
    time_t cur_mt = file_mtime_sec(app->json_path.c_str());
    if (cur_mt != 0 && cur_mt != app->last_mtime) {
        app->last_mtime = cur_mt;
        BloomScene *next = bloom_scene_create();
        LoadedScriptScene nm{};
        if (next && populate_scene_from_json(app->json_path.c_str(), app->gpu, next, &nm)) {
            bloom_scene_destroy(app->scene);
            app->scene = next;
            app->meta = std::move(nm);
            bloom_gpu_vfx_clear(app->gpu);
            app->elapsed_sec = 0.0;
        } else if (next) {
            bloom_scene_destroy(next);
        }
    }
    float dt = (float)std::clamp(dt_sec, 0.001, 0.05);
    app->elapsed_sec += dt;
    bloom_timeline_step(app->scene, dt);
    if (fabsf(app->meta.orbit_deg_per_sec) > 1e-4f || app->meta.cam_ctrl.trauma > 1e-4f) {
        app->meta.cam_ctrl.yaw += app->meta.orbit_deg_per_sec * (3.14159265359f / 180.0f) * dt;
        app->meta.cam_ctrl.target_yaw = app->meta.cam_ctrl.yaw;
        BloomCamera c = bloom_cam_step(&app->meta.cam_ctrl, dt);
        bloom_scene_set_camera(app->scene, &c);
    }
    for (auto &vc : app->meta.vfx_cues) {
        if (!vc.fired && (float)app->elapsed_sec >= vc.at_sec) {
            bloom_gpu_vfx_emit_burst(app->gpu, &vc.desc);
            vc.fired = true;
        }
    }
    if (app->audio) {
        for (auto &ac : app->meta.audio_cues) {
            if (!ac.fired && (float)app->elapsed_sec >= ac.at_sec) {
                bloom_audio_push(app->audio, &ac.ev);
                ac.fired = true;
            }
        }
    }
    bloom_gpu_vfx_step(app->gpu, dt);
    bloom_gpu_render_drawable(app->gpu, app->scene, w, h, false);
}

static void pv_input(void *ud, const BloomInputEvent *ev) {
    PreviewApp *app = static_cast<PreviewApp *>(ud);
    if (app->scene) bloom_scene_handle_input(app->scene, ev);
}

static void pv_shutdown(void *ud) {
    PreviewApp *app = static_cast<PreviewApp *>(ud);
    if (app->audio) bloom_audio_destroy(app->audio);
    if (app->scene) bloom_scene_destroy(app->scene);
    if (app->gpu) bloom_gpu_destroy(app->gpu);
}

int bloom_script_preview_file(const char *json_path, uint32_t width, uint32_t height) {
    if (!json_path) return 1;
    PreviewApp app{};
    app.json_path = json_path;
    uint32_t w = (width > 0u) ? width : 1280u;
    uint32_t h = (height > 0u) ? height : 720u;
    BloomHostCallbacks cbs{pv_init, pv_frame, pv_input, pv_shutdown, &app};
    return bloom_host_run_cocoa("BLOOM Declarative Scene Preview", w, h, &cbs);
}

static bool decode_video_with_ffmpeg(const char *video_path, uint32_t w, uint32_t h,
                                     uint32_t max_frames, std::vector<uint8_t> *out_rgba,
                                     uint32_t *out_frames) {
    if (!video_path || !out_rgba || !out_frames || w < 64u || h < 64u || max_frames == 0u) {
        return false;
    }
    char scale_f[64], mf_s[32];
    snprintf(scale_f, sizeof(scale_f), "scale=%u:%u", w, h);
    snprintf(mf_s, sizeof(mf_s), "%u", max_frames);

    int pipefd[2];
    if (pipe(pipefd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]); close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        const char *args[] = {
            "ffmpeg", "-v", "error", "-i", video_path,
            "-vf", scale_f, "-frames:v", mf_s,
            "-f", "rawvideo", "-pix_fmt", "rgba", "-", nullptr
        };
        execvp("ffmpeg", const_cast<char *const *>(args));
        _exit(127);
    }

    close(pipefd[1]);
    out_rgba->clear();
    const size_t frame_bytes = (size_t)w * (size_t)h * 4u;
    uint8_t buf[65536];
    for (;;) {
        ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n < 0) {
            close(pipefd[0]);
            int st = 0;
            waitpid(pid, &st, 0);
            return false;
        }
        if (n == 0) break;
        out_rgba->insert(out_rgba->end(), buf, buf + n);
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return false;
    uint32_t nframes = (uint32_t)(out_rgba->size() / frame_bytes);
    if (nframes == 0u) return false;
    out_rgba->resize((size_t)nframes * frame_bytes);
    *out_frames = nframes;
    return true;
}

bool bloom_vision_track_video(const BloomVideoTrackOpts *opts, BloomVideoTrackStats *out_stats) {
    if (!opts || !opts->scene_json || !opts->input_path || !opts->out_trace_json) return false;
    BloomVideoTrackStats st{};

    BloomGpu *gpu = bloom_gpu_create(nullptr, nullptr);
    if (!gpu) return false;
    BloomScene *scene = bloom_scene_create();
    if (!scene) {
        bloom_gpu_destroy(gpu);
        return false;
    }

    LoadedScriptScene meta{};
    if (!populate_scene_from_json(opts->scene_json, gpu, scene, &meta)) {
        bloom_scene_destroy(scene);
        bloom_gpu_destroy(gpu);
        return false;
    }

    uint32_t w = (opts->width >= 64u) ? opts->width : meta.vp_w;
    uint32_t h = (opts->height >= 64u) ? opts->height : meta.vp_h;
    uint32_t max_frames = (opts->max_frames > 0u) ? opts->max_frames : 60u;
    float iou_thresh = (opts->iou_thresh > 0.0f) ? opts->iou_thresh : 0.18f;
    float v_max = (opts->v_max > 0.0f) ? opts->v_max : 1.5f;
    float a_max = (opts->a_max > 0.0f) ? opts->a_max : 1.0f;

    std::vector<ScriptEntityMeta> targets;
    for (const auto &em : meta.entities) {
        if (!em.is_plane) targets.push_back(em);
    }
    if (targets.empty()) targets = meta.entities;
    if (targets.empty()) {
        bloom_scene_destroy(scene);
        bloom_gpu_destroy(gpu);
        return false;
    }
    if (targets.size() > 8u) targets.resize(8u);
    uint32_t sample_cap = 240u / (uint32_t)targets.size();
    max_frames = std::min(max_frames, std::max(1u, sample_cap));

    std::vector<uint8_t> all_rgba;
    uint32_t nframes = 0u;
    if (!decode_video_with_ffmpeg(opts->input_path, w, h, max_frames, &all_rgba, &nframes)) {
        bloom_scene_destroy(scene);
        bloom_gpu_destroy(gpu);
        return false;
    }

    struct TrackerCtx {
        ScriptEntityMeta meta;
        BloomVision *vis = nullptr;
        float hint[3]{};
        float prev_pos[3]{};
        float prev_vel[3]{};
        bool has_prev = false;
        bool in_occlusion = false;
        uint32_t enter_node = 0u;
        uint16_t enter_tpl = 0u;
    };
    std::vector<TrackerCtx> trackers(targets.size());
    for (size_t i = 0u; i < targets.size(); ++i) {
        trackers[i].meta = targets[i];
        memcpy(trackers[i].hint, targets[i].init_pos, 12u);
        trackers[i].vis = bloom_vision_create(nullptr);
        if (!trackers[i].vis ||
            !bloom_vision_register_from_scene(trackers[i].vis, scene, targets[i].tpl_id,
                                              targets[i].id.c_str())) {
            for (size_t j = 0u; j <= i; ++j) {
                if (trackers[j].vis) bloom_vision_destroy(trackers[j].vis);
            }
            bloom_scene_destroy(scene);
            bloom_gpu_destroy(gpu);
            return false;
        }
        bloom_vision_set_hint_scale(trackers[i].vis, targets[i].hint_scale);
    }

    struct TraceSampleOut {
        uint32_t frame_idx, obj_id, template_id;
        int64_t px, py, pz, vx, vy, vz, radius_q16, iou_q16, inv_q16;
        const char *b4;
    };
    struct TraceEdgeOut {
        uint32_t src, dst;
        uint8_t shift_z4;
        uint64_t drift_weight;
    };
    std::vector<TraceSampleOut> samples;
    std::vector<TraceEdgeOut> edges;
    uint32_t next_sheaf_node = 0u;
    uint32_t occluded_cnt = 0u;
    double sum_gpu_ms = 0.0;
    uint32_t gpu_calls = 0u;

    uint32_t fps = std::max(1u, meta.fps);
    float dt = 1.0f / (float)fps;
    const float kDegToRad = 3.14159265359f / 180.0f;
    const size_t frame_bytes = (size_t)w * (size_t)h * 4u;
    uint64_t stream_hash = UINT64_C(14695981039346656037);

    auto to_q16 = [](double x) -> int64_t {
        return (int64_t)llround(x * 65536.0);
    };

    for (uint32_t f = 0u; f < nframes; ++f) {
        const uint8_t *frame_px = all_rgba.data() + (size_t)f * frame_bytes;
        for (size_t b = 0u; b < frame_bytes; b += 64u) {
            stream_hash ^= (uint64_t)frame_px[b];
            stream_hash *= UINT64_C(1099511628211);
        }
        if (f > 0u) {
            bloom_timeline_step(scene, dt);
            if (fabsf(meta.orbit_deg_per_sec) > 1e-4f || meta.cam_ctrl.trauma > 1e-4f) {
                meta.cam_ctrl.yaw += meta.orbit_deg_per_sec * kDegToRad * dt;
                meta.cam_ctrl.target_yaw = meta.cam_ctrl.yaw;
                BloomCamera c = bloom_cam_step(&meta.cam_ctrl, dt);
                bloom_scene_set_camera(scene, &c);
            }
        }
        BloomCamera cam = bloom_scene_get_camera(scene);

        for (size_t ti = 0u; ti < trackers.size(); ++ti) {
            TrackerCtx &tc = trackers[ti];
            BloomVisionMatch match{};
            float sr = tc.in_occlusion ? 1.25f : 0.75f;
            bloom_vision_localize_rgba8(tc.vis, frame_px, w, h, &cam, tc.hint, sr, &match);
            sum_gpu_ms += match.gpu_ms;
            gpu_calls++;

            bool vis_ok = (match.iou >= iou_thresh);
            TraceSampleOut s{};
            s.frame_idx = f;
            s.obj_id = (uint32_t)ti;
            s.template_id = vis_ok ? (uint32_t)match.template_id : (uint32_t)tc.meta.tpl_id;
            s.radius_q16 = to_q16((double)tc.meta.radius);
            s.iou_q16 = to_q16((double)match.iou);
            s.inv_q16 = to_q16((double)tc.meta.radius + (double)tc.meta.hint_scale);

            if (vis_ok) {
                s.b4 = "TRUE";
                s.px = to_q16((double)match.pos[0]);
                s.py = to_q16((double)match.pos[1]);
                s.pz = to_q16((double)match.pos[2]);
                if (tc.has_prev) {
                    tc.prev_vel[0] = match.pos[0] - tc.prev_pos[0];
                    tc.prev_vel[1] = match.pos[1] - tc.prev_pos[1];
                    tc.prev_vel[2] = match.pos[2] - tc.prev_pos[2];
                }
                s.vx = to_q16((double)tc.prev_vel[0]);
                s.vy = to_q16((double)tc.prev_vel[1]);
                s.vz = to_q16((double)tc.prev_vel[2]);
                memcpy(tc.prev_pos, match.pos, 12u);
                tc.hint[0] = match.pos[0] + tc.prev_vel[0];
                tc.hint[1] = match.pos[1] + tc.prev_vel[1];
                tc.hint[2] = match.pos[2] + tc.prev_vel[2];
                if (tc.in_occlusion && edges.size() + 2u <= 32u && next_sheaf_node + 1u < 32u) {
                    uint32_t exit_node = next_sheaf_node++;
                    uint8_t sh = (match.template_id == tc.enter_tpl) ? 0u : 1u;
                    edges.push_back({tc.enter_node, exit_node, sh, 0u});
                    edges.push_back({exit_node, tc.enter_node, 0u, (sh != 0u) ? 1u : 0u});
                    tc.in_occlusion = false;
                }
                tc.has_prev = true;
            } else {
                s.b4 = "BOT";
                occluded_cnt++;
                s.px = to_q16((double)tc.hint[0]);
                s.py = to_q16((double)tc.hint[1]);
                s.pz = to_q16((double)tc.hint[2]);
                if (tc.has_prev && !tc.in_occlusion && next_sheaf_node + 1u < 32u) {
                    tc.in_occlusion = true;
                    tc.enter_node = next_sheaf_node++;
                    tc.enter_tpl = tc.meta.tpl_id;
                }
                tc.hint[0] += tc.prev_vel[0];
                tc.hint[1] += tc.prev_vel[1];
                tc.hint[2] += tc.prev_vel[2];
            }
            samples.push_back(s);
        }
    }

    for (auto &tc : trackers) {
        if (tc.in_occlusion && edges.size() + 1u <= 32u && next_sheaf_node + 1u < 32u) {
            uint32_t ghost_node = next_sheaf_node++;
            edges.push_back({tc.enter_node, ghost_node, 2u, 1u});
        }
        bloom_vision_destroy(tc.vis);
    }

    FILE *fp = fopen(opts->out_trace_json, "wb");
    bool write_ok = false;
    if (fp) {
        fprintf(fp, "{\n");
        fprintf(fp, "  \"schema\": \"sound.video_trace/v1\",\n");
        fprintf(fp, "  \"seed\": %llu,\n", (unsigned long long)stream_hash);
        fprintf(fp, "  \"total_frames\": %u,\n", nframes);
        fprintf(fp, "  \"covered_frames\": %u,\n", nframes);
        fprintf(fp, "  \"v_max_q16\": %lld,\n", (long long)to_q16((double)v_max));
        fprintf(fp, "  \"a_max_q16\": %lld,\n", (long long)to_q16((double)a_max));
        fprintf(fp, "  \"eps_q16\": %lld,\n", (long long)to_q16(0.35));
        fprintf(fp, "  \"inv_tol_q16\": %lld,\n", (long long)to_q16(0.125));
        fprintf(fp, "  \"min_iou_q16\": %lld,\n", (long long)to_q16((double)iou_thresh));
        fprintf(fp, "  \"escape_hatch\": false,\n");
        fprintf(fp, "  \"samples\": [\n");
        for (size_t i = 0u; i < samples.size(); ++i) {
            const auto &s = samples[i];
            fprintf(fp,
                    "    {\"frame_idx\":%u,\"obj_id\":%u,\"template_id\":%u,"
                    "\"pos_x\":%lld,\"pos_y\":%lld,\"pos_z\":%lld,"
                    "\"vel_x\":%lld,\"vel_y\":%lld,\"vel_z\":%lld,"
                    "\"radius_q16\":%lld,\"iou_q16\":%lld,\"invariant_q16\":%lld,"
                    "\"visible_b4\":\"%s\"}%s\n",
                    s.frame_idx, s.obj_id, s.template_id, (long long)s.px, (long long)s.py,
                    (long long)s.pz, (long long)s.vx, (long long)s.vy, (long long)s.vz,
                    (long long)s.radius_q16, (long long)s.iou_q16, (long long)s.inv_q16, s.b4,
                    (i + 1u < samples.size()) ? "," : "");
        }
        fprintf(fp, "  ],\n");
        fprintf(fp, "  \"edges\": [\n");
        for (size_t i = 0u; i < edges.size(); ++i) {
            const auto &e = edges[i];
            fprintf(fp,
                    "    {\"src\":%u,\"dst\":%u,\"shift_z4\":%u,\"drift_weight\":%llu}%s\n",
                    e.src, e.dst, (unsigned)e.shift_z4, (unsigned long long)e.drift_weight,
                    (i + 1u < edges.size()) ? "," : "");
        }
        fprintf(fp, "  ]\n");
        fprintf(fp, "}\n");
        write_ok = (ferror(fp) == 0);
        if (fclose(fp) != 0) write_ok = false;
    }

    bloom_scene_destroy(scene);
    bloom_gpu_destroy(gpu);

    st.frames_processed = nframes;
    st.tracked_objects = (uint32_t)targets.size();
    st.tracked_samples = (uint32_t)samples.size();
    st.occluded_samples = occluded_cnt;
    st.edges_emitted = (uint32_t)edges.size();
    st.mean_gpu_ms = (gpu_calls > 0u) ? (sum_gpu_ms / (double)gpu_calls) : 0.0;
    if (out_stats) *out_stats = st;
    return write_ok;
}
