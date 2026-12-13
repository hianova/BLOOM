struct BloomFrameUniforms {
    vp_focal: vec4<f32>,
    cam_pos_near: vec4<f32>,
    cam_right_far: vec4<f32>,
    cam_up_misc: vec4<u32>,
    cam_fwd_misc: vec4<u32>,
};

struct BloomEnvironment {
    clear_rgba: vec4<f32>,
    sky_zenith_fog: vec4<f32>,
    sky_ground_exp: vec4<f32>,
    fog_col_env: vec4<f32>,
};

struct BloomShadowUniforms {
    col0: vec4<f32>,
    col1: vec4<f32>,
    col2: vec4<f32>,
    col3: vec4<f32>,
    params: vec4<f32>,
};

@group(0) @binding(0) var<storage, read> surviving_ids: array<u32>;
@group(0) @binding(1) var<storage, read> hdrs: array<u32>;
@group(0) @binding(2) var<storage, read> verts: array<u32>;
@group(0) @binding(3) var<storage, read> lidx: array<u32>;
@group(0) @binding(4) var<storage, read> states: array<u32>;
@group(0) @binding(5) var<uniform> u: BloomFrameUniforms;

@group(1) @binding(0) var<storage, read> materials: array<u32>;
@group(1) @binding(1) var<storage, read> lights: array<u32>;
@group(1) @binding(2) var<uniform> light_meta: vec4<u32>;
@group(1) @binding(3) var<uniform> env: BloomEnvironment;
@group(1) @binding(4) var<uniform> sh: BloomShadowUniforms;
@group(1) @binding(5) var shadow_tex: texture_depth_2d;
@group(1) @binding(6) var shadow_smp: sampler_comparison;

struct PbrVertOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) wp: vec3<f32>,
    @location(1) uv: vec2<f32>,
    @location(2) nrm: vec3<f32>,
    @location(3) col: vec4<f32>,
    @location(4) @interpolate(flat) mat_id: u32,
};

fn rotate_quat(q: vec4<f32>, v: vec3<f32>) -> vec3<f32> {
    let t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

fn oct_decode_gpu(w1: u32) -> vec3<f32> {
    var o = unpack4x8snorm(w1).zw;
    let nz = 1.0 - abs(o.x) - abs(o.y);
    if (nz < 0.0) {
        let s = vec2<f32>(select(-1.0, 1.0, o.x >= 0.0), select(-1.0, 1.0, o.y >= 0.0));
        o = (vec2<f32>(1.0) - abs(o.yx)) * s;
    }
    return normalize(vec3<f32>(o.x, o.y, nz));
}

fn eval_gerstner(wx: f32, wz: f32, t: f32, amp: f32, freq: f32) -> vec4<f32> {
    let f_eff = max(freq, 0.01);
    let dx0 = 0.8213; let dz0 = 0.5705; let k0 = f_eff * 1.00; let a0 = amp * 0.52;
    let dx1 = -0.6225; let dz1 = 0.7826; let k1 = f_eff * 1.63; let a1 = amp * 0.30;
    let dx2 = 0.1806; let dz2 = -0.9836; let k2 = f_eff * 2.71; let a2 = amp * 0.18;
    let ph0 = (dx0 * wx + dz0 * wz) * k0 + t * 1.35;
    let ph1 = (dx1 * wx + dz1 * wz) * k1 - t * 1.75;
    let ph2 = (dx2 * wx + dz2 * wz) * k2 + t * 2.30;
    let wy = a0 * sin(ph0) + a1 * sin(ph1) + a2 * sin(ph2);
    let c0 = a0 * k0 * cos(ph0); let c1 = a1 * k1 * cos(ph1); let c2 = a2 * k2 * cos(ph2);
    let dhdx = dx0 * c0 + dx1 * c1 + dx2 * c2;
    let dhdz = dz0 * c0 + dz1 * c1 + dz2 * c2;
    let wn = normalize(vec3<f32>(-dhdx, 1.0, -dhdz));
    return vec4<f32>(wn, wy);
}

@vertex
fn v_meshlet_pbr(@builtin(vertex_index) vid: u32,
                 @builtin(instance_index) iid: u32) -> PbrVertOut {
    let mh_w = surviving_ids[iid] * 8u;
    let vtx_offset = hdrs[mh_w + 0u];
    let idx_offset = hdrs[mh_w + 1u];
    let tri_cnt = hdrs[mh_w + 2u] >> 16u;
    let obj_id = hdrs[mh_w + 3u] & 0xFFFFu;

    var o: PbrVertOut;
    if (vid >= tri_cnt * 3u) {
        o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
        o.wp = vec3<f32>(0.0); o.uv = vec2<f32>(0.0);
        o.nrm = vec3<f32>(0.0, 1.0, 0.0); o.col = vec4<f32>(0.0); o.mat_id = 0u;
        return o;
    }

    let st_w = obj_id * 12u;
    let flags = states[st_w + 11u];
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
    let v_mat_id = (w2 >> 24u) & 0xFFu;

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
        if (dot(lp, vec3<f32>(cp01.x, cp01.y, cp23.x)) - cp23.y < 0.0) {
            o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
            o.wp = vec3<f32>(0.0); o.uv = vec2<f32>(0.0);
            o.nrm = vec3<f32>(0.0, 1.0, 0.0); o.col = vec4<f32>(0.0); o.mat_id = 0u;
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
    let inv_sc = select(1.0 / sc, vec3<f32>(1.0), abs(sc) < vec3<f32>(1e-5));
    var wn = rotate_quat(q, normalize(oct_decode_gpu(w1) * inv_sc));
    if (wave_g && d1_d2.x > 0.0) {
        let gw = eval_gerstner(wp.x, wp.z, sz_d0.y, d1_d2.x, d1_d2.y);
        wp.y = wp.y + gw.w;
        wn = normalize(wn + (gw.xyz - vec3<f32>(0.0, 1.0, 0.0)));
    }

    let cam_r = u.cam_right_far.xyz;
    let cam_u = vec3<f32>(
        bitcast<f32>(u.cam_up_misc.x),
        bitcast<f32>(u.cam_up_misc.y),
        bitcast<f32>(u.cam_up_misc.z)
    );
    let cam_f = vec3<f32>(
        bitcast<f32>(u.cam_fwd_misc.x),
        bitcast<f32>(u.cam_fwd_misc.y),
        bitcast<f32>(u.cam_fwd_misc.z)
    );
    let d = wp - u.cam_pos_near.xyz;
    let vp = vec3<f32>(dot(d, cam_r), dot(d, cam_u), dot(d, cam_f));
    let z = max(vp.z, 0.25);
    let aspect = u.vp_focal.x / max(u.vp_focal.y, 1.0);
    let nz = clamp(0.20 + (1.0 - (2.0 / z)) * 0.78, 0.20, 0.98);
    o.pos = vec4<f32>((vp.x * u.vp_focal.z) / (z * aspect), (vp.y * u.vp_focal.z) / z, nz, 1.0);
    o.wp = wp;
    o.uv = unpack4x8unorm(w2).xy;
    o.nrm = wn;
    o.col = unpack4x8unorm(states[st_w + 8u]);
    let base_mat = (flags >> 16u) & 0xFFFFu;
    o.mat_id = select(base_mat, v_mat_id, (flags & 8u) != 0u && v_mat_id > 0u);
    return o;
}

fn sample_dir_shadow_pcf3x3(wp: vec3<f32>, N: vec3<f32>) -> f32 {
    let p = wp + N * sh.params.y;
    let clip = sh.col0 * p.x + sh.col1 * p.y + sh.col2 * p.z + sh.col3;
    let inv_w = select(1.0, 1.0 / clip.w, abs(clip.w) > 1e-5);
    let ndc = clip.xyz * inv_w;
    let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    let in_bounds = uv.x > 0.001 && uv.x < 0.999 && uv.y > 0.001 && uv.y < 0.999 && ndc.z > 0.0 && ndc.z < 1.0;
    let ref_z = clamp(ndc.z - sh.params.x, 0.0, 0.99999);
    var acc = 0.0;
    for (var dy = -1; dy <= 1; dy = dy + 1) {
        for (var dx = -1; dx <= 1; dx = dx + 1) {
            let off = vec2<f32>(f32(dx), f32(dy)) * sh.params.z;
            acc = acc + textureSampleCompareLevel(shadow_tex, shadow_smp, clamp(uv + off, vec2<f32>(0.0), vec2<f32>(1.0)), ref_z);
        }
    }
    return select(1.0, acc * (1.0 / 9.0), in_bounds);
}

fn d_ggx(ndh: f32, a2: f32) -> f32 {
    let d = ndh * ndh * (a2 - 1.0) + 1.0;
    return a2 / max(3.1415926 * d * d, 1e-5);
}

fn g_smith(ndv: f32, ndl: f32, r: f32) -> f32 {
    let k = (r + 1.0) * (r + 1.0) * 0.125;
    return (ndv / (ndv * (1.0 - k) + k)) * (ndl / (ndl * (1.0 - k) + k));
}

@fragment
fn f_meshlet_pbr(in: PbrVertOut, @builtin(front_facing) front_facing: bool) -> @location(0) vec4<f32> {
    let mw = in.mat_id * 8u;
    let base_rgba = unpack4x8unorm(materials[mw + 0u]);
    let em_rgba = unpack4x8unorm(materials[mw + 1u]);
    let mr_p = unpack2x16float(materials[mw + 2u]);
    let ao_n = unpack2x16float(materials[mw + 3u]);
    let m_flags = (materials[mw + 5u] >> 16u) & 0xFFFFu;

    var N0 = normalize(in.nrm);
    if (!front_facing) { N0 = -N0; }

    var col: vec3<f32>;
    if ((m_flags & 4u) != 0u) {
        col = in.col.rgb * base_rgba.rgb * ao_n.x + em_rgba.rgb;
    } else if ((m_flags & 1u) == 0u) {
        let ndotl = clamp(dot(N0, normalize(vec3<f32>(0.4, 0.7, -0.5))), 0.18, 1.0);
        let rim = pow(clamp(1.0 - abs(N0.z), 0.0, 1.0), 2.0) * 0.28;
        col = in.col.rgb * ndotl + vec3<f32>(0.10, 0.25, 0.35) * rim;
        if ((light_meta.y & 1u) == 0u) { return vec4<f32>(clamp(col, vec3<f32>(0.0), vec3<f32>(1.0)), 1.0); }
        return vec4<f32>(max(col, vec3<f32>(0.0)), 1.0);
    } else {
        let albedo = in.col.rgb * base_rgba.rgb;
        let metal = clamp(mr_p.x, 0.0, 1.0);
        let rough = clamp(mr_p.y, 0.04, 1.0);
        let V = normalize(u.cam_pos_near.xyz - in.wp);
        let ndv = max(dot(N0, V), 1e-4);
        let F0 = mix(vec3<f32>(0.04), albedo, metal);
        let a2 = rough * rough * rough * rough;
        var Lo = vec3<f32>(0.0);
        let sh_vis = sample_dir_shadow_pcf3x3(in.wp, N0);
        let dir_vis = select(1.0, mix(1.0, sh_vis, clamp(sh.params.w, 0.0, 1.0)), (light_meta.y & 2u) != 0u);
        let lcnt = min(light_meta.x, 16u);
        for (var li = 0u; li < lcnt; li = li + 1u) {
            let lw = li * 8u;
            let l_pos = vec3<f32>(bitcast<f32>(lights[lw + 0u]), bitcast<f32>(lights[lw + 1u]), bitcast<f32>(lights[lw + 2u]));
            let l_rng = bitcast<f32>(lights[lw + 3u]);
            let l_col = unpack4x8unorm(lights[lw + 4u]).rgb;
            let l_int = bitcast<f32>(lights[lw + 5u]);
            let l_kind = lights[lw + 6u];
            var L: vec3<f32>;
            var att = l_int;
            if (l_kind == 0u) {
                L = normalize(-l_pos);
                att = att * dir_vis;
            } else {
                let to_l = l_pos - in.wp;
                let dist = length(to_l);
                L = to_l / max(dist, 1e-4);
                let rg = max(l_rng, 0.1);
                let f = clamp(1.0 - (dist * dist) / (rg * rg), 0.0, 1.0);
                att = att * (f * f) / (1.0 + dist * dist * 0.25);
            }
            let ndl = max(dot(N0, L), 0.0);
            if (ndl > 0.0) {
                let H = normalize(V + L);
                let D = d_ggx(max(dot(N0, H), 0.0), a2);
                let G = g_smith(ndv, ndl, rough);
                let F = F0 + (vec3<f32>(1.0) - F0) * pow(clamp(1.0 - max(dot(H, V), 0.0), 0.0, 1.0), 5.0);
                let spec = (D * G * F) / max(4.0 * ndv * ndl, 1e-4);
                let kD = (vec3<f32>(1.0) - F) * (1.0 - metal);
                Lo = Lo + (kD * albedo * (1.0 / 3.1415926) + spec) * l_col * att * ndl;
            }
        }
        let R = reflect(-V, N0);
        let sky_z = env.sky_zenith_fog.xyz;
        let sky_g = env.sky_ground_exp.xyz;
        let env_i = env.fog_col_env.w;
        let sky_ir = mix(sky_g, sky_z, N0.y * 0.5 + 0.5) * env_i;
        let env_col = mix(sky_g * 0.85, sky_z * vec3<f32>(2.02, 1.70, 1.39), smoothstep(-0.2, 0.8, R.y)) * env_i;
        let Fr = F0 + (max(vec3<f32>(1.0 - rough), F0) - F0) * pow(1.0 - ndv, 5.0);
        let ambient = (vec3<f32>(1.0) - Fr) * (1.0 - metal) * sky_ir * albedo + Fr * env_col * (1.0 - rough * 0.65);
        col = ambient * ao_n.x + Lo + em_rgba.rgb;
    }

    if (env.sky_zenith_fog.w > 0.0 && (m_flags & 8u) == 0u) {
        let df = length(u.cam_pos_near.xyz - in.wp) * env.sky_zenith_fog.w;
        col = mix(col, env.fog_col_env.xyz, clamp(1.0 - exp(-(df * df)), 0.0, 1.0));
    }
    col = col * max(env.sky_ground_exp.w, 0.0);
    if ((light_meta.y & 1u) != 0u) {
        return vec4<f32>(clamp(col, vec3<f32>(0.0), vec3<f32>(65000.0)), 1.0);
    }
    col = (col * (2.51 * col + 0.03)) / (col * (2.43 * col + 0.59) + 0.14);
    return vec4<f32>(clamp(col, vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}
