#include <metal_stdlib>
using namespace metal;

struct BloomVtx12 {
    ushort px, py, pz;
    char oct_x, oct_y;
    uchar u, v, joint_id, mat_id;
};

struct BloomMeshletHeader32 {
    uint vtx_offset, idx_offset;
    ushort vtx_cnt, tri_cnt, obj_id, flags;
    half bs_x, bs_y, bs_z, bs_r;
    char cone_x, cone_y, cone_z, cone_c;
    uint aabb_scale_tag;
};

struct BloomObjectState48 {
    float px, py, pz;
    half qx, qy, qz, qw;
    half sx, sy, sz, dof0, dof1, dof2;
    uint rgba8_mat;
    half cp0, cp1, cp2, cp3;
    uint flags;
};

struct BloomMaterial32 {
    uint base_rgba8, emissive_rgba8;
    half metallic, roughness, ao, normal_scale;
    ushort albedo_tex, mr_tex, normal_tex, flags;
    ushort emissive_tex, ao_tex;
    ushort uv_tile_u, uv_tile_v;
};

struct BloomLight32 {
    packed_float3 pos_or_dir;
    float range;
    uint rgba8_color;
    float intensity;
    uint kind, pad0;
};

struct BloomFrameUniforms {
    float vp_w, vp_h, focal, frustum_half_tan;
    packed_float3 cam_pos; float near_z;
    packed_float3 cam_right; float far_z;
    packed_float3 cam_up; uint total_meshlets;
    packed_float3 cam_fwd; uint prim_count;
};

struct BloomEnvironment {
    float4 clear_rgba;
    packed_float3 sky_zenith; float fog_density;
    packed_float3 sky_ground; float exposure;
    packed_float3 fog_color; float env_intensity;
};

struct BloomShadowUniforms {
    float4 col0;
    float4 col1;
    float4 col2;
    float4 col3;
    float bias;
    float normal_bias;
    float inv_res;
    float strength;
};

static_assert(sizeof(BloomMaterial32) == 32, "MSL BloomMaterial32");
static_assert(sizeof(BloomLight32) == 32, "MSL BloomLight32");
static_assert(sizeof(BloomEnvironment) == 64, "MSL BloomEnvironment");
static_assert(sizeof(BloomShadowUniforms) == 80, "MSL BloomShadowUniforms");

inline float sample_dir_shadow_pcf3x3(float3 wp, float3 N, constant BloomShadowUniforms &sh,
                                      depth2d<float, access::sample> shadow_tex) {
    float3 p = wp + N * sh.normal_bias;
    float4 clip = sh.col0 * p.x + sh.col1 * p.y + sh.col2 * p.z + sh.col3;
    float inv_w = (abs(clip.w) > 1e-5f) ? (1.0f / clip.w) : 1.0f;
    float3 ndc = clip.xyz * inv_w;
    float2 uv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
    if (uv.x <= 0.001f || uv.x >= 0.999f || uv.y <= 0.001f || uv.y >= 0.999f ||
        ndc.z <= 0.0f || ndc.z >= 1.0f) {
        return 1.0f;
    }
    constexpr sampler s_sh(coord::normalized, address::clamp_to_edge, filter::linear, compare_func::less_equal);
    float ref_z = clamp(ndc.z - sh.bias, 0.0f, 0.99999f);
    float acc = 0.0f;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            float2 off = float2(float(dx), float(dy)) * sh.inv_res;
            acc += shadow_tex.sample_compare(s_sh, uv + off, ref_z);
        }
    }
    return acc * (1.0f / 9.0f);
}

inline float3 rotate_quat(float4 q, float3 v) {
    float3 t = 2.0f * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

inline float3 oct_decode_gpu(char ox, char oy) {
    float2 o = float2(float(ox), float(oy)) * (1.0f / 127.0f);
    float nz = 1.0f - abs(o.x) - abs(o.y);
    if (nz < 0.0f) {
        float2 s = float2(o.x >= 0.0f ? 1.0f : -1.0f, o.y >= 0.0f ? 1.0f : -1.0f);
        o = (1.0f - abs(o.yx)) * s;
    }
    return normalize(float3(o.x, o.y, nz));
}

inline void eval_gerstner(float wx, float wz, float t, float amp, float freq,
                          thread float &out_y, thread float3 &out_wn) {
    float f_eff = max(freq, 0.01f);
    float dx0 = 0.8213f, dz0 = 0.5705f, k0 = f_eff * 1.00f, a0 = amp * 0.52f;
    float dx1 = -0.6225f, dz1 = 0.7826f, k1 = f_eff * 1.63f, a1 = amp * 0.30f;
    float dx2 = 0.1806f, dz2 = -0.9836f, k2 = f_eff * 2.71f, a2 = amp * 0.18f;
    float ph0 = (dx0 * wx + dz0 * wz) * k0 + t * 1.35f;
    float ph1 = (dx1 * wx + dz1 * wz) * k1 - t * 1.75f;
    float ph2 = (dx2 * wx + dz2 * wz) * k2 + t * 2.30f;
    out_y = a0 * sin(ph0) + a1 * sin(ph1) + a2 * sin(ph2);
    float c0 = a0 * k0 * cos(ph0), c1 = a1 * k1 * cos(ph1), c2 = a2 * k2 * cos(ph2);
    float dhdx = dx0 * c0 + dx1 * c1 + dx2 * c2;
    float dhdz = dz0 * c0 + dz1 * c1 + dz2 * c2;
    out_wn = normalize(float3(-dhdx, 1.0f, -dhdz));
}

struct PbrVertOut {
    float4 pos [[position]];
    float clip_d [[clip_distance]] [1];
    float3 wp;
    float2 uv;
    half3 nrm;
    half4 col;
    uint mat_id [[flat]];
};

struct PbrFragIn {
    float4 pos [[position]];
    float3 wp;
    float2 uv;
    half3 nrm;
    half4 col;
    uint mat_id [[flat]];
};

vertex PbrVertOut v_meshlet_pbr(uint vid [[vertex_id]], uint iid [[instance_id]],
                                device const uint *surviving_ids [[buffer(0)]],
                                device const BloomMeshletHeader32 *hdrs [[buffer(1)]],
                                device const BloomVtx12 *verts [[buffer(2)]],
                                device const uchar *local_idx [[buffer(3)]],
                                device const BloomObjectState48 *states [[buffer(4)]],
                                constant BloomFrameUniforms &u [[buffer(5)]]) {
    BloomMeshletHeader32 m = hdrs[surviving_ids[iid]];
    PbrVertOut o;
    if (vid >= uint(m.tri_cnt) * 3u) {
        o.pos = float4(0.0f, 0.0f, -2.0f, 1.0f);
        o.clip_d[0] = -1.0f; o.wp = float3(0.0f); o.uv = float2(0.0f);
        o.nrm = half3(0.0h, 1.0h, 0.0h); o.col = half4(0.0h); o.mat_id = 0u;
        return o;
    }
    BloomVtx12 v = verts[m.vtx_offset + uint(local_idx[m.idx_offset + vid])];
    BloomObjectState48 st = states[m.obj_id];
    float3 sc = float3(float(st.sx), float(st.sy), float(st.sz));
    float3 lp = (float3(-1.5f) + float3(float(v.px), float(v.py), float(v.pz)) * (3.0f / 65535.0f)) * sc;
    bool wave_g = (st.flags & 16u) != 0u;
    if (!wave_g) {
        uint jmod = uint(v.joint_id % 3u);
        float dof = float(jmod == 0u ? st.dof0 : (jmod == 1u ? st.dof1 : st.dof2));
        lp.y += (sin(dof + lp.x) - sin(lp.x)) * 0.08f;
    }
    float4 q = float4(float(st.qx), float(st.qy), float(st.qz), float(st.qw));
    float3 wp = rotate_quat(q, lp) + float3(st.px, st.py, st.pz);
    float3 inv_sc = select(1.0f / sc, float3(1.0f), abs(sc) < 1e-5f);
    float3 wn = rotate_quat(q, normalize(oct_decode_gpu(v.oct_x, v.oct_y) * inv_sc));
    if (wave_g && float(st.dof1) > 0.0f) {
        float wy = 0.0f;
        float3 gwn;
        eval_gerstner(wp.x, wp.z, float(st.dof0), float(st.dof1), float(st.dof2), wy, gwn);
        wp.y += wy;
        wn = normalize(wn + (gwn - float3(0.0f, 1.0f, 0.0f)));
    }
    float3 d = wp - float3(u.cam_pos);
    float3 vp = float3(dot(d, float3(u.cam_right)), dot(d, float3(u.cam_up)), dot(d, float3(u.cam_fwd)));
    float z = max(vp.z, 0.25f);
    float aspect = u.vp_w / u.vp_h;
    o.pos = float4((vp.x * u.focal) / (z * aspect), (vp.y * u.focal) / z,
                   clamp(0.20f + (1.0f - (2.0f / z)) * 0.78f, 0.20f, 0.98f), 1.0f);
    o.clip_d[0] = ((st.flags & 1u) != 0u) ? (dot(lp, float3(float(st.cp0), float(st.cp1), float(st.cp2))) - float(st.cp3)) : 1.0f;
    o.wp = wp;
    o.uv = float2(float(v.u), float(v.v)) * (1.0f / 255.0f);
    o.nrm = half3(wn);
    o.col = unpack_unorm4x8_to_half(st.rgba8_mat);
    uint base_mat = (st.flags >> 16u) & 0xFFFFu;
    o.mat_id = ((st.flags & 8u) != 0u && v.mat_id > 0u) ? uint(v.mat_id) : base_mat;
    return o;
}

inline float3 perturb_normal(float3 N, float3 wp, float2 uv, half3 map_n, float scale) {
    float3 dp1 = dfdx(wp), dp2 = dfdy(wp);
    float2 duv1 = dfdx(uv), duv2 = dfdy(uv);
    float3 dp2p = cross(dp2, N), dp1p = cross(N, dp1);
    float3 T = dp2p * duv1.x + dp1p * duv2.x;
    float3 B = dp2p * duv1.y + dp1p * duv2.y;
    float invmax = rsqrt(max(max(dot(T, T), dot(B, B)), 1e-8f));
    float3 tn = float3(map_n) * 2.0f - 1.0f;
    tn.xy *= scale;
    return normalize(T * (tn.x * invmax) + B * (tn.y * invmax) + N * tn.z);
}

inline float d_ggx(float ndh, float a2) {
    float d = ndh * ndh * (a2 - 1.0f) + 1.0f;
    return a2 / max(3.1415926f * d * d, 1e-5f);
}

inline float g_smith(float ndv, float ndl, float r) {
    float k = (r + 1.0f) * (r + 1.0f) * 0.125f;
    return (ndv / (ndv * (1.0f - k) + k)) * (ndl / (ndl * (1.0f - k) + k));
}

fragment half4 f_meshlet_pbr(PbrFragIn in [[stage_in]],
                             bool front_facing [[front_facing]],
                             device const BloomMaterial32 *materials [[buffer(0)]],
                             device const BloomLight32 *lights [[buffer(1)]],
                             constant uint4 &light_meta [[buffer(2)]],
                             constant BloomFrameUniforms &u [[buffer(3)]],
                             constant BloomEnvironment &env [[buffer(4)]],
                             constant BloomShadowUniforms &sh [[buffer(5)]],
                             texture2d_array<half, access::sample> tex_arr [[texture(0)]],
                             depth2d<float, access::sample> shadow_tex [[texture(1)]]) {
    BloomMaterial32 mat = materials[in.mat_id];
    constexpr sampler s_pbr(coord::normalized, address::repeat, filter::linear, mip_filter::linear);
    float2 uv = in.uv * float2(mat.uv_tile_u > 0u ? float(mat.uv_tile_u) / 256.0f : 1.0f,
                               mat.uv_tile_v > 0u ? float(mat.uv_tile_v) / 256.0f : 1.0f);
    half3 N0 = normalize(in.nrm);
    if (!front_facing) N0 = -N0;

    float3 col;
    if ((mat.flags & 4u) != 0u) {
        float3 base = float3(in.col.rgb) * float3(unpack_unorm4x8_to_half(mat.base_rgba8).rgb);
        if (mat.albedo_tex > 0u) base *= float3(tex_arr.sample(s_pbr, uv, mat.albedo_tex - 1u).rgb);
        float3 em = float3(unpack_unorm4x8_to_half(mat.emissive_rgba8).rgb);
        if (mat.emissive_tex > 0u) em *= float3(tex_arr.sample(s_pbr, uv, mat.emissive_tex - 1u).rgb);
        col = base * float(mat.ao) + em;
    } else if ((mat.flags & 1u) == 0u) {
        half ndotl = clamp(dot(N0, normalize(half3(0.4h, 0.7h, -0.5h))), 0.18h, 1.0h);
        half rim = pow(clamp(1.0h - abs(N0.z), 0.0h, 1.0h), 2.0h) * 0.28h;
        col = float3(in.col.rgb * ndotl + half3(0.10h, 0.25h, 0.35h) * rim);
        if ((light_meta.y & 1u) == 0u) return half4(half3(clamp(col, 0.0f, 1.0f)), 1.0h);
        return half4(half3(max(col, 0.0f)), 1.0h);
    } else {
        float3 albedo = float3(in.col.rgb) * float3(unpack_unorm4x8_to_half(mat.base_rgba8).rgb);
        if (mat.albedo_tex > 0u) albedo *= float3(tex_arr.sample(s_pbr, uv, mat.albedo_tex - 1u).rgb);
        float rough = clamp(float(mat.roughness), 0.04f, 1.0f);
        float metal = clamp(float(mat.metallic), 0.0f, 1.0f);
        if (mat.mr_tex > 0u) {
            float3 mr = float3(tex_arr.sample(s_pbr, uv, mat.mr_tex - 1u).rgb);
            rough = clamp(rough * mr.y, 0.04f, 1.0f);
            metal = clamp(metal * mr.z, 0.0f, 1.0f);
        }
        float3 N = float3(N0);
        if (mat.normal_tex > 0u) {
            half3 nm = tex_arr.sample(s_pbr, uv, mat.normal_tex - 1u).xyz;
            N = perturb_normal(N, in.wp, uv, nm, float(mat.normal_scale));
        }

        float3 V = normalize(float3(u.cam_pos) - in.wp);
        float ndv = max(dot(N, V), 1e-4f);
        float3 F0 = mix(float3(0.04f), albedo, metal);
        float a2 = rough * rough * rough * rough;
        float3 Lo = float3(0.0f);
        float dir_vis = ((light_meta.y & 2u) != 0u)
            ? mix(1.0f, sample_dir_shadow_pcf3x3(in.wp, N, sh, shadow_tex), clamp(sh.strength, 0.0f, 1.0f))
            : 1.0f;
        uint lcnt = min(light_meta.x, 16u);
        for (uint li = 0u; li < lcnt; ++li) {
            BloomLight32 lt = lights[li];
            float3 L;
            float att = lt.intensity;
            if (lt.kind == 0u) {
                L = normalize(-float3(lt.pos_or_dir));
                att *= dir_vis;
            } else {
                float3 to_l = float3(lt.pos_or_dir) - in.wp;
                float dist = length(to_l);
                L = to_l / max(dist, 1e-4f);
                float rg = max(lt.range, 0.1f);
                float f = clamp(1.0f - (dist * dist) / (rg * rg), 0.0f, 1.0f);
                att *= (f * f) / (1.0f + dist * dist * 0.25f);
            }
            float ndl = max(dot(N, L), 0.0f);
            if (ndl <= 0.0f) continue;
            float3 H = normalize(V + L);
            float D = d_ggx(max(dot(N, H), 0.0f), a2);
            float G = g_smith(ndv, ndl, rough);
            float3 F = F0 + (1.0f - F0) * pow(clamp(1.0f - max(dot(H, V), 0.0f), 0.0f, 1.0f), 5.0f);
            float3 spec = (D * G * F) / max(4.0f * ndv * ndl, 1e-4f);
            float3 kD = (1.0f - F) * (1.0f - metal);
            Lo += (kD * albedo * (1.0f / 3.1415926f) + spec) * float3(unpack_unorm4x8_to_half(lt.rgba8_color).rgb) * att * ndl;
        }
        float3 R = reflect(-V, N);
        float3 sky_ir = mix(float3(env.sky_ground), float3(env.sky_zenith), N.y * 0.5f + 0.5f) * env.env_intensity;
        float3 env_col = mix(float3(env.sky_ground) * 0.85f, float3(env.sky_zenith) * float3(2.02f, 1.70f, 1.39f),
                             smoothstep(-0.2f, 0.8f, R.y)) * env.env_intensity;
        float3 Fr = F0 + (max(float3(1.0f - rough), F0) - F0) * pow(1.0f - ndv, 5.0f);
        float ao = float(mat.ao);
        if (mat.ao_tex > 0u) ao *= float(tex_arr.sample(s_pbr, uv, mat.ao_tex - 1u).r);
        float3 ambient = (1.0f - Fr) * (1.0f - metal) * sky_ir * albedo + Fr * env_col * (1.0f - rough * 0.65f);
        float3 em = float3(unpack_unorm4x8_to_half(mat.emissive_rgba8).rgb);
        if (mat.emissive_tex > 0u) em *= float3(tex_arr.sample(s_pbr, uv, mat.emissive_tex - 1u).rgb);
        col = ambient * ao + Lo + em;
    }

    if (env.fog_density > 0.0f && (mat.flags & 8u) == 0u) {
        float df = length(float3(u.cam_pos) - in.wp) * env.fog_density;
        col = mix(col, float3(env.fog_color), clamp(1.0f - exp(-(df * df)), 0.0f, 1.0f));
    }
    col *= max(env.exposure, 0.0f);
    if ((light_meta.y & 1u) != 0u) return half4(half3(clamp(col, 0.0f, 65000.0f)), 1.0h);
    col = (col * (2.51f * col + 0.03f)) / (col * (2.43f * col + 0.59f) + 0.14f);
    return half4(half3(clamp(col, 0.0f, 1.0f)), 1.0h);
}
