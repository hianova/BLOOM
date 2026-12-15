struct BloomNonEuclidUniforms {
    width     : u32,
    height    : u32,
    mode      : u32,
    time_sec  : f32,
    morph     : f32,
    rot_xy    : f32,
    rot_zw    : f32,
    exposure  : f32,
    cam_pos   : vec4<f32>,
    cam_right : vec4<f32>,
    cam_up    : vec4<f32>,
    cam_fwd   : vec4<f32>,
};

@group(0) @binding(0) var<uniform> u : BloomNonEuclidUniforms;

const H3_COSH_F : f32 = 1.3449970;
const H3_SINH_F : f32 = 0.8994537;

fn smin(a: f32, b: f32, k: f32) -> f32 {
    let h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
    return mix(b, a, h) - k * h * (1.0 - h);
}

fn so4_rot(p: vec4<f32>, a1: f32, a2: f32) -> vec4<f32> {
    let c1 = cos(a1); let s1 = sin(a1);
    let c2 = cos(a2); let s2 = sin(a2);
    return vec4<f32>(c1 * p.x - s1 * p.y, s1 * p.x + c1 * p.y,
                     c2 * p.z - s2 * p.w, s2 * p.z + c2 * p.w);
}

fn s3_dist(a: vec4<f32>, b: vec4<f32>) -> f32 {
    return acos(clamp(dot(a, b), -1.0, 1.0));
}

fn s3_map(p: vec4<f32>) -> vec3<f32> {
    let q = so4_rot(p, u.rot_xy, u.rot_zw);
    let r1 = length(q.xy);
    let r2 = length(q.zw);
    let surf_d = asin(clamp(abs(r1 - r2) * 0.70710678, 0.0, 1.0));
    let ph1 = atan2(q.y, q.x);
    let ph2 = atan2(q.w, q.z);
    let helix_d = abs(sin(5.0 * (ph1 - ph2) + 1.2 * u.time_sec)) * 0.14;
    let d_clifford = sqrt(surf_d * surf_d + helix_d * helix_d) - 0.028;
    let fiber = 0.5 + 0.5 * sin(3.0 * (ph1 + ph2) + 2.0 * u.time_sec);

    let aq = abs(q);
    let d_rib = min(min(abs(aq.x - aq.y), abs(aq.y - aq.z)),
                    min(abs(aq.z - aq.w), abs(aq.w - aq.x))) * 0.7071 - 0.018;
    let d_axis = min(min(length(aq.xy), length(aq.zw)),
                     min(length(aq.xz), length(aq.yw))) - 0.030;
    let d_lat = max(d_axis, -d_rib - 0.04);

    let d_north = s3_dist(p, vec4<f32>(0.0, 0.0, 0.0, 1.0)) - 0.14;
    let d_south = s3_dist(p, vec4<f32>(0.0, 0.0, 0.0, -1.0)) - 0.14;
    let d_poles = min(d_north, d_south);

    var d = smin(d_clifford, d_lat, 0.06);
    var mat_id = select(2.0, 1.0, d_clifford < d_lat + 0.02);
    if (d_poles < d) {
        d = d_poles;
        mat_id = 3.0;
    }
    return vec3<f32>(d, mat_id, fiber);
}

fn s3_normal(p: vec4<f32>) -> vec4<f32> {
    let e = 0.0025;
    let dx = s3_map(normalize(p + vec4<f32>(e, 0.0, 0.0, 0.0))).x -
             s3_map(normalize(p - vec4<f32>(e, 0.0, 0.0, 0.0))).x;
    let dy = s3_map(normalize(p + vec4<f32>(0.0, e, 0.0, 0.0))).x -
             s3_map(normalize(p - vec4<f32>(0.0, e, 0.0, 0.0))).x;
    let dz = s3_map(normalize(p + vec4<f32>(0.0, 0.0, e, 0.0))).x -
             s3_map(normalize(p - vec4<f32>(0.0, 0.0, e, 0.0))).x;
    let dw = s3_map(normalize(p + vec4<f32>(0.0, 0.0, 0.0, e))).x -
             s3_map(normalize(p - vec4<f32>(0.0, 0.0, 0.0, e))).x;
    var n = vec4<f32>(dx, dy, dz, dw);
    n -= dot(n, p) * p;
    return normalize(n);
}

fn render_s3(uv: vec2<f32>) -> vec3<f32> {
    let rd_loc = normalize(vec3<f32>(uv * 0.92, 1.0));
    let p0 = normalize(u.cam_pos);
    let v0 = normalize(rd_loc.x * u.cam_right + rd_loc.y * u.cam_up + rd_loc.z * u.cam_fwd);

    var t : f32 = 0.08;
    var mat_id : f32 = 0.0;
    var fiber : f32 = 0.0;
    var hit : bool = false;
    var glow : f32 = 0.0;

    for (var i : u32 = 0u; i < 96u; i++) {
        let p = normalize(cos(t) * p0 + sin(t) * v0);
        let res = s3_map(p);
        let d = res.x;
        mat_id = res.y;
        fiber = res.z;
        glow += exp(-max(d, 0.0) * 24.0) * 0.008;
        if (d < 0.0025) {
            hit = true;
            break;
        }
        t += max(d * 0.72, 0.003);
        if (t > 6.283185) { break; }
    }

    var col = vec3<f32>(0.012, 0.020, 0.048) + vec3<f32>(0.04, 0.16, 0.32) * min(glow, 0.6);
    if (hit) {
        let ct = cos(t); let st = sin(t);
        let p = normalize(ct * p0 + st * v0);
        let tanv = normalize(-st * p0 + ct * v0);
        let n = s3_normal(p);

        let lpos = normalize(vec4<f32>(0.4, 0.7, -0.3, 0.5));
        var ldir = lpos - dot(lpos, p) * p;
        ldir = select(n, normalize(ldir), length(ldir) > 0.0001);

        let diff = max(dot(n, ldir), 0.08);
        let hv = normalize(ldir - tanv);
        let spec = pow(max(dot(n, hv), 0.0), 42.0);
        let fres = pow(1.0 - max(dot(n, -tanv), 0.0), 3.0);

        var base = vec3<f32>(0.16, 0.22, 0.34);
        if (mat_id < 1.5) {
            base = mix(vec3<f32>(0.06, 0.58, 0.92), vec3<f32>(1.00, 0.68, 0.22), smoothstep(0.35, 0.65, fiber));
        } else if (mat_id > 2.5) {
            base = vec3<f32>(1.00, 0.45, 0.25) * (1.2 + 0.5 * sin(u.time_sec * 4.0));
        }
        let wrap_fade = exp(-0.14 * t);
        let lit = base * (0.28 + 0.95 * diff) + vec3<f32>(0.95, 0.98, 1.0) * spec * 0.85 +
                  vec3<f32>(0.25, 0.80, 1.0) * fres * 0.55;
        col = mix(vec3<f32>(0.015, 0.025, 0.06), lit, wrap_fade) + vec3<f32>(0.04, 0.15, 0.30) * min(glow, 0.4);
    }
    return col;
}

fn mdot(a: vec4<f32>, b: vec4<f32>) -> f32 {
    return a.x * b.x + a.y * b.y + a.z * b.z - a.w * b.w;
}

fn h3_map(p_in: vec4<f32>) -> vec2<f32> {
    var p = p_in;
    var folds : u32 = 0u;
    for (var it : u32 = 0u; it < 20u; it++) {
        p = vec4<f32>(abs(p.xyz), p.w);
        let d = p.xyz * H3_COSH_F - p.w * H3_SINH_F;
        if (d.x >= d.y && d.x >= d.z && d.x > 0.00001) {
            p.x -= 2.0 * d.x * H3_COSH_F;
            p.w -= 2.0 * d.x * H3_SINH_F;
            folds++;
        } else if (d.y >= d.z && d.y > 0.00001) {
            p.y -= 2.0 * d.y * H3_COSH_F;
            p.w -= 2.0 * d.y * H3_SINH_F;
            folds++;
        } else if (d.z > 0.00001) {
            p.z -= 2.0 * d.z * H3_COSH_F;
            p.w -= 2.0 * d.z * H3_SINH_F;
            folds++;
        } else {
            break;
        }
    }
    let q = vec4<f32>(abs(p.xyz), p.w);
    let fw = abs(q.xyz * H3_COSH_F - q.w * H3_SINH_F);
    let df_x = asinh(fw.x);
    let df_y = asinh(fw.y);
    let df_z = asinh(fw.z);

    let e_xy = sqrt(df_x * df_x + df_y * df_y) - 0.105;
    let e_yz = sqrt(df_y * df_y + df_z * df_z) - 0.105;
    let e_zx = sqrt(df_z * df_z + df_x * df_x) - 0.105;
    let d_edges = min(e_xy, min(e_yz, e_zx));

    let ring_z = sqrt(df_z * df_z + pow(asinh(length(q.xy)) - 0.48, 2.0)) - 0.045;
    let ring_x = sqrt(df_x * df_x + pow(asinh(length(q.yz)) - 0.48, 2.0)) - 0.045;
    let ring_y = sqrt(df_y * df_y + pow(asinh(length(q.xz)) - 0.48, 2.0)) - 0.045;
    let d_rings = min(ring_z, min(ring_x, ring_y));

    let d_orb = acosh(max(q.w, 1.0)) - (0.085 + 0.012 * sin(u.time_sec * 3.0 + f32(folds)));
    let d_arch = smin(d_edges, d_rings, 0.03);
    let mat_id = select(f32(folds % 5u) / 4.0, 2.0, d_orb < d_arch);
    return vec2<f32>(min(d_arch, d_orb), mat_id);
}

fn h3_normal(p: vec4<f32>) -> vec4<f32> {
    let e = 0.0028;
    let pxp = vec4<f32>(p.x + e, p.y, p.z, sqrt(1.0 + (p.x + e)*(p.x + e) + p.y*p.y + p.z*p.z));
    let pxm = vec4<f32>(p.x - e, p.y, p.z, sqrt(1.0 + (p.x - e)*(p.x - e) + p.y*p.y + p.z*p.z));
    let pyp = vec4<f32>(p.x, p.y + e, p.z, sqrt(1.0 + p.x*p.x + (p.y + e)*(p.y + e) + p.z*p.z));
    let pym = vec4<f32>(p.x, p.y - e, p.z, sqrt(1.0 + p.x*p.x + (p.y - e)*(p.y - e) + p.z*p.z));
    let pzp = vec4<f32>(p.x, p.y, p.z + e, sqrt(1.0 + p.x*p.x + p.y*p.y + (p.z + e)*(p.z + e)));
    let pzm = vec4<f32>(p.x, p.y, p.z - e, sqrt(1.0 + p.x*p.x + p.y*p.y + (p.z - e)*(p.z - e)));
    var n = vec4<f32>(h3_map(pxp).x - h3_map(pxm).x,
                      h3_map(pyp).x - h3_map(pym).x,
                      h3_map(pzp).x - h3_map(pzm).x, 0.0);
    n += mdot(n, p) * p;
    return n * inverseSqrt(max(mdot(n, n), 1e-10));
}

fn render_h3(uv: vec2<f32>) -> vec3<f32> {
    let rd_loc = normalize(vec3<f32>(uv * 0.98, 1.0));
    let p0 = u.cam_pos;
    var v0 = rd_loc.x * u.cam_right + rd_loc.y * u.cam_up + rd_loc.z * u.cam_fwd;
    v0 += mdot(p0, v0) * p0;
    v0 *= inverseSqrt(max(mdot(v0, v0), 1e-8));

    var t : f32 = 0.12;
    var mat_id : f32 = 0.0;
    var hit : bool = false;
    var glow : f32 = 0.0;

    for (var i : u32 = 0u; i < 96u; i++) {
        var p = cosh(t) * p0 + sinh(t) * v0;
        p *= inverseSqrt(max(-mdot(p, p), 1e-6));
        let res = h3_map(p);
        let d = res.x;
        mat_id = res.y;
        glow += exp(-max(d, 0.0) * 20.0) * 0.006;
        if (d < 0.0025) {
            hit = true;
            break;
        }
        t += max(d * 0.68, 0.004);
        if (t > 6.5) { break; }
    }

    let fog_col = vec3<f32>(0.012, 0.010, 0.032);
    var col = fog_col + vec3<f32>(0.14, 0.07, 0.03) * min(glow, 0.35);
    if (hit) {
        let cht = cosh(t); let sht = sinh(t);
        var p = cht * p0 + sht * v0;
        p *= inverseSqrt(max(-mdot(p, p), 1e-6));
        var tanv = sht * p0 + cht * v0;
        tanv += mdot(p, tanv) * p;
        tanv *= inverseSqrt(max(mdot(tanv, tanv), 1e-8));

        let n = h3_normal(p);
        let diff = max(abs(mdot(n, tanv)), 0.12);
        let rim = pow(clamp(1.0 - abs(mdot(n, tanv)), 0.0, 1.0), 2.8);

        let base = select(
            mix(vec3<f32>(0.14, 0.22, 0.36), vec3<f32>(0.95, 0.52, 0.14), clamp(mat_id, 0.0, 1.0)),
            vec3<f32>(0.12, 0.90, 0.88) * 1.15,
            mat_id > 1.5
        );
        let fog = exp(-0.36 * t);
        let lit = base * (0.20 + 0.92 * diff) + vec3<f32>(0.24, 0.78, 1.0) * rim * 0.55;
        col = mix(fog_col, lit, fog) + vec3<f32>(0.12, 0.06, 0.03) * min(glow, 0.30);
    }
    return col;
}

struct VsOut {
    @builtin(position) pos : vec4<f32>,
    @location(0) uv : vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) vid : u32) -> VsOut {
    var pos = array<vec2<f32>, 3>(
        vec2<f32>(-1.0, -1.0),
        vec2<f32>( 3.0, -1.0),
        vec2<f32>(-1.0,  3.0)
    );
    var o : VsOut;
    o.pos = vec4<f32>(pos[vid], 0.0, 1.0);
    let aspect = f32(u.width) / max(f32(u.height), 1.0);
    o.uv = pos[vid] * vec2<f32>(aspect, 1.0);
    return o;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    var col : vec3<f32>;
    if (u.morph <= 0.001) {
        col = render_s3(in.uv);
    } else if (u.morph >= 0.999) {
        col = render_h3(in.uv);
    } else {
        col = mix(render_s3(in.uv), render_h3(in.uv), u.morph);
    }
    let vig = 1.0 - 0.18 * dot(in.uv, in.uv * 0.35);
    col *= clamp(vig, 0.55, 1.0) * u.exposure;
    col = clamp((col * (2.51 * col + 0.03)) / (col * (2.43 * col + 0.59) + 0.14), vec3<f32>(0.0), vec3<f32>(1.0));
    col = pow(col, vec3<f32>(1.0 / 2.2));
    return vec4<f32>(col, 1.0);
}
