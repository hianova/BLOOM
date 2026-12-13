struct BloomVfxParams {
    phys: vec4<f32>,
    counts: vec4<u32>,
};

struct BloomFrameUniforms {
    vp_focal: vec4<f32>,
    cam_pos_near: vec4<f32>,
    cam_right_far: vec4<f32>,
    cam_up_misc: vec4<u32>,
    cam_fwd_misc: vec4<u32>,
};

@group(0) @binding(0) var<storage, read_write> particles: array<u32>;
@group(0) @binding(1) var<uniform> p: BloomVfxParams;

@group(0) @binding(2) var<storage, read> particles_ro: array<u32>;
@group(0) @binding(3) var<uniform> u: BloomFrameUniforms;
@group(0) @binding(4) var<uniform> p_ro: BloomVfxParams;

@compute @workgroup_size(64)
fn k_vfx_step(@builtin(global_invocation_id) gid_v: vec3<u32>) {
    let gid = gid_v.x;
    if (gid >= p.counts.x) { return; }
    let w = gid * 12u;
    let life = bitcast<f32>(particles[w + 3u]);
    if (life <= 0.0) { return; }
    let dt = p.phys.x;
    let next_life = life - dt;
    if (next_life <= 0.0) {
        particles[w + 3u] = bitcast<u32>(0.0);
        return;
    }
    let drag = p.phys.z;
    let gravity = p.phys.y;
    let damp = clamp(1.0 - drag * dt, 0.0, 1.0);
    var px = bitcast<f32>(particles[w + 0u]);
    var py = bitcast<f32>(particles[w + 1u]);
    var pz = bitcast<f32>(particles[w + 2u]);
    var vx = bitcast<f32>(particles[w + 4u]) * damp;
    var vy = (bitcast<f32>(particles[w + 5u]) + gravity * dt) * damp;
    var vz = bitcast<f32>(particles[w + 6u]) * damp;
    px = px + vx * dt;
    py = py + vy * dt;
    pz = pz + vz * dt;
    particles[w + 0u] = bitcast<u32>(px);
    particles[w + 1u] = bitcast<u32>(py);
    particles[w + 2u] = bitcast<u32>(pz);
    particles[w + 3u] = bitcast<u32>(next_life);
    particles[w + 4u] = bitcast<u32>(vx);
    particles[w + 5u] = bitcast<u32>(vy);
    particles[w + 6u] = bitcast<u32>(vz);
}

struct VfxVertOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) col: vec4<f32>,
};

@vertex
fn v_vfx_billboard(@builtin(vertex_index) vid: u32,
                   @builtin(instance_index) iid: u32) -> VfxVertOut {
    var o: VfxVertOut;
    if (iid >= p_ro.counts.x || vid >= 4u) {
        o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
        o.uv = vec2<f32>(0.0); o.col = vec4<f32>(0.0);
        return o;
    }
    let w = iid * 12u;
    let life = bitcast<f32>(particles_ro[w + 3u]);
    let max_life = bitcast<f32>(particles_ro[w + 7u]);
    if (life <= 0.0 || max_life <= 1e-5) {
        o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
        o.uv = vec2<f32>(0.0); o.col = vec4<f32>(0.0);
        return o;
    }
    let age = clamp(1.0 - (life / max_life), 0.0, 1.0);
    let size_start = bitcast<f32>(particles_ro[w + 8u]);
    let size_end = bitcast<f32>(particles_ro[w + 9u]);
    let rad = max(mix(size_start, size_end, age), 0.002);
    var c = vec2<f32>(-1.0, -1.0);
    if (vid == 1u) { c = vec2<f32>(1.0, -1.0); }
    else if (vid == 2u) { c = vec2<f32>(-1.0, 1.0); }
    else if (vid == 3u) { c = vec2<f32>(1.0, 1.0); }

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
    let p_pos = vec3<f32>(
        bitcast<f32>(particles_ro[w + 0u]),
        bitcast<f32>(particles_ro[w + 1u]),
        bitcast<f32>(particles_ro[w + 2u])
    );
    let wp = p_pos + cam_r * (c.x * rad) + cam_u * (c.y * rad);
    let d = wp - u.cam_pos_near.xyz;
    let vp = vec3<f32>(dot(d, cam_r), dot(d, cam_u), dot(d, cam_f));
    if (vp.z < 0.25) {
        o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
        o.uv = vec2<f32>(0.0); o.col = vec4<f32>(0.0);
        return o;
    }
    let aspect = u.vp_focal.x / max(u.vp_focal.y, 1.0);
    let nz = clamp(0.20 + (1.0 - (2.0 / vp.z)) * 0.78, 0.20, 0.98);
    o.pos = vec4<f32>((vp.x * u.vp_focal.z) / (vp.z * aspect), (vp.y * u.vp_focal.z) / vp.z, nz, 1.0);
    o.uv = c;
    let c0 = unpack4x8unorm(particles_ro[w + 10u]);
    let c1 = unpack4x8unorm(particles_ro[w + 11u]);
    let blended = mix(c0, c1, age);
    let fade = select(1.0, clamp(life / (max_life * 0.25), 0.0, 1.0), life < max_life * 0.25);
    let boost = select(min(p_ro.phys.w, 1.5), p_ro.phys.w, (p_ro.counts.y & 2u) != 0u);
    o.col = vec4<f32>(blended.rgb * boost, blended.a * fade);
    return o;
}

@fragment
fn f_vfx_billboard(in: VfxVertOut) -> @location(0) vec4<f32> {
    let r2 = dot(in.uv, in.uv);
    let soft = 1.0 - smoothstep(0.10, 1.0, r2);
    let alpha = clamp(in.col.a * soft, 0.0, 1.0);
    return vec4<f32>(in.col.rgb * alpha, alpha);
}
