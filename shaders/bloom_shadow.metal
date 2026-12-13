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

static_assert(sizeof(BloomShadowUniforms) == 80, "MSL BloomShadowUniforms");

inline float3 sh_rotate_quat(float4 q, float3 v) {
    float3 t = 2.0f * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

inline float sh_eval_gerstner_y(float wx, float wz, float t, float amp, float freq) {
    float f_eff = max(freq, 0.01f);
    float ph0 = (0.8213f * wx + 0.5705f * wz) * (f_eff * 1.00f) + t * 1.35f;
    float ph1 = (-0.6225f * wx + 0.7826f * wz) * (f_eff * 1.63f) - t * 1.75f;
    float ph2 = (0.1806f * wx - 0.9836f * wz) * (f_eff * 2.71f) + t * 2.30f;
    return amp * (0.52f * sin(ph0) + 0.30f * sin(ph1) + 0.18f * sin(ph2));
}

struct ShadowVertOut {
    float4 pos [[position]];
    float clip_d [[clip_distance]] [1];
};

vertex ShadowVertOut v_meshlet_shadow(uint vid [[vertex_id]], uint iid [[instance_id]],
                                      device const BloomMeshletHeader32 *hdrs [[buffer(0)]],
                                      device const BloomVtx12 *verts [[buffer(1)]],
                                      device const uchar *local_idx [[buffer(2)]],
                                      device const BloomObjectState48 *states [[buffer(3)]],
                                      constant BloomShadowUniforms &sh [[buffer(4)]]) {
    BloomMeshletHeader32 m = hdrs[iid];
    BloomObjectState48 st = states[m.obj_id];
    ShadowVertOut o;
    if (vid >= uint(m.tri_cnt) * 3u || (st.flags & 2u) != 0u) {
        o.pos = float4(0.0f, 0.0f, -2.0f, 1.0f);
        o.clip_d[0] = -1.0f;
        return o;
    }
    BloomVtx12 v = verts[m.vtx_offset + uint(local_idx[m.idx_offset + vid])];
    float3 sc = float3(float(st.sx), float(st.sy), float(st.sz));
    float3 lp = (float3(-1.5f) + float3(float(v.px), float(v.py), float(v.pz)) * (3.0f / 65535.0f)) * sc;
    bool wave_g = (st.flags & 16u) != 0u;
    if (!wave_g) {
        uint jmod = uint(v.joint_id % 3u);
        float dof = float(jmod == 0u ? st.dof0 : (jmod == 1u ? st.dof1 : st.dof2));
        lp.y += (sin(dof + lp.x) - sin(lp.x)) * 0.08f;
    }
    float4 q = float4(float(st.qx), float(st.qy), float(st.qz), float(st.qw));
    float3 wp = sh_rotate_quat(q, lp) + float3(st.px, st.py, st.pz);
    if (wave_g && float(st.dof1) > 0.0f) {
        wp.y += sh_eval_gerstner_y(wp.x, wp.z, float(st.dof0), float(st.dof1), float(st.dof2));
    }
    o.pos = sh.col0 * wp.x + sh.col1 * wp.y + sh.col2 * wp.z + sh.col3;
    o.clip_d[0] = ((st.flags & 1u) != 0u)
        ? (dot(lp, float3(float(st.cp0), float(st.cp1), float(st.cp2))) - float(st.cp3))
        : 1.0f;
    return o;
}
