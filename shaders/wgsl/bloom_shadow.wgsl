struct BloomShadowUniforms {
    col0: vec4<f32>,
    col1: vec4<f32>,
    col2: vec4<f32>,
    col3: vec4<f32>,
    params: vec4<f32>,
};

@group(0) @binding(0) var<storage, read> hdrs: array<u32>;
@group(0) @binding(1) var<storage, read> verts: array<u32>;
@group(0) @binding(2) var<storage, read> lidx: array<u32>;
@group(0) @binding(3) var<storage, read> states: array<u32>;
@group(0) @binding(4) var<uniform> sh: BloomShadowUniforms;

struct ShadowVertOut {
    @builtin(position) pos: vec4<f32>,
};

fn rotate_quat(q: vec4<f32>, v: vec3<f32>) -> vec3<f32> {
    let t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

fn eval_gerstner_y(wx: f32, wz: f32, t: f32, amp: f32, freq: f32) -> f32 {
    let f_eff = max(freq, 0.01);
    let ph0 = (0.8213 * wx + 0.5705 * wz) * (f_eff * 1.00) + t * 1.35;
    let ph1 = (-0.6225 * wx + 0.7826 * wz) * (f_eff * 1.63) - t * 1.75;
    let ph2 = (0.1806 * wx - 0.9836 * wz) * (f_eff * 2.71) + t * 2.30;
    return amp * (0.52 * sin(ph0) + 0.30 * sin(ph1) + 0.18 * sin(ph2));
}

@vertex
fn v_meshlet_shadow(@builtin(vertex_index) vid: u32,
                    @builtin(instance_index) iid: u32) -> ShadowVertOut {
    let mh_w = iid * 8u;
    let vtx_offset = hdrs[mh_w + 0u];
    let idx_offset = hdrs[mh_w + 1u];
    let tri_cnt = hdrs[mh_w + 2u] >> 16u;
    let obj_id = hdrs[mh_w + 3u] & 0xFFFFu;
    let st_w = obj_id * 12u;
    let flags = states[st_w + 11u];

    var o: ShadowVertOut;
    if (vid >= tri_cnt * 3u || (flags & 2u) != 0u) {
        o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
        return o;
    }

    let ib = idx_offset + vid;
    let lv = (lidx[ib >> 2u] >> ((ib & 3u) * 8u)) & 0xFFu;
    let vw = (vtx_offset + lv) * 3u;
    let w0 = verts[vw + 0u];
    let w1 = verts[vw + 1u];
    let w2 = verts[vw + 2u];

    let qpx = f32(w0 & 0xFFFFu);
    let qpy = f32(w0 >> 16u);
    let qpz = f32(w1 & 0xFFFFu);
    let joint_id = (w2 >> 16u) & 0xFFu;

    let sxy = unpack2x16float(states[st_w + 5u]);
    let sz_d0 = unpack2x16float(states[st_w + 6u]);
    let d1_d2 = unpack2x16float(states[st_w + 7u]);
    let sc = vec3<f32>(sxy.x, sxy.y, sz_d0.x);
    var lp = (vec3<f32>(-1.5) + vec3<f32>(qpx, qpy, qpz) * (3.0 / 65535.0)) * sc;

    let wave_g = (flags & 16u) != 0u;
    if (!wave_g) {
        let jmod = joint_id % 3u;
        var dof = sz_d0.y;
        if (jmod == 1u) { dof = d1_d2.x; }
        else if (jmod == 2u) { dof = d1_d2.y; }
        lp.y = lp.y + (sin(dof + lp.x) - sin(lp.x)) * 0.08;
    }

    if ((flags & 1u) != 0u) {
        let cp01 = unpack2x16float(states[st_w + 9u]);
        let cp23 = unpack2x16float(states[st_w + 10u]);
        let cd = dot(lp, vec3<f32>(cp01.x, cp01.y, cp23.x)) - cp23.y;
        if (cd < 0.0) {
            o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
            return o;
        }
    }

    let qxy = unpack2x16float(states[st_w + 3u]);
    let qzw = unpack2x16float(states[st_w + 4u]);
    let q = vec4<f32>(qxy.x, qxy.y, qzw.x, qzw.y);
    let st_pos = vec3<f32>(
        bitcast<f32>(states[st_w + 0u]),
        bitcast<f32>(states[st_w + 1u]),
        bitcast<f32>(states[st_w + 2u])
    );
    var wp = rotate_quat(q, lp) + st_pos;
    if (wave_g && d1_d2.x > 0.0) {
        wp.y = wp.y + eval_gerstner_y(wp.x, wp.z, sz_d0.y, d1_d2.x, d1_d2.y);
    }

    o.pos = sh.col0 * wp.x + sh.col1 * wp.y + sh.col2 * wp.z + sh.col3;
    return o;
}
