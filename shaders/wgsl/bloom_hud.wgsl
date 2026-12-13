struct BloomFrameUniforms {
    vp_focal: vec4<f32>,
    cam_pos_near: vec4<f32>,
    cam_right_far: vec4<f32>,
    cam_up_misc: vec4<u32>,
    cam_fwd_misc: vec4<u32>,
};

@group(0) @binding(0) var<storage, read> quads: array<u32>;
@group(0) @binding(1) var<storage, read> clips: array<u32>;
@group(0) @binding(2) var<uniform> u: BloomFrameUniforms;

struct HudVertOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) @interpolate(flat) idx: u32,
};

fn unpack_u16_vec4(w0: u32, w1: u32) -> vec4<f32> {
    return vec4<f32>(
        f32(w0 & 0xFFFFu),
        f32(w0 >> 16u),
        f32(w1 & 0xFFFFu),
        f32(w1 >> 16u)
    ) * 0.25;
}

@vertex
fn v_hud_quad(@builtin(vertex_index) vid: u32,
              @builtin(instance_index) iid: u32) -> HudVertOut {
    let qw = iid * 8u;
    let b = unpack_u16_vec4(quads[qw + 0u], quads[qw + 1u]);
    let clip_id = quads[qw + 6u] & 0xFFFFu;
    let cw = clip_id * 4u;
    let clip_r = vec4<f32>(
        bitcast<f32>(clips[cw + 0u]),
        bitcast<f32>(clips[cw + 1u]),
        bitcast<f32>(clips[cw + 2u]),
        bitcast<f32>(clips[cw + 3u])
    );

    let p0 = max(b.xy, clip_r.xy);
    let p1 = min(b.xy + b.zw, clip_r.xy + clip_r.zw);
    var o: HudVertOut;
    if (p1.x <= p0.x || p1.y <= p0.y) {
        o.pos = vec4<f32>(0.0, 0.0, -2.0, 1.0);
        o.idx = iid;
        return o;
    }
    let uv = vec2<f32>(f32(vid & 1u), f32((vid >> 1u) & 1u));
    let px = mix(p0, p1, uv);
    let ndc = vec2<f32>(
        (px.x / max(u.vp_focal.x, 1.0)) * 2.0 - 1.0,
        1.0 - (px.y / max(u.vp_focal.y, 1.0)) * 2.0
    );
    let z = 0.14 - clamp(f32(quads[qw + 7u] & 0xFFFFu) * 1e-5, 0.0, 0.12);
    o.pos = vec4<f32>(ndc, z, 1.0);
    o.idx = iid;
    return o;
}

@fragment
fn f_hud_quad(in: HudVertOut) -> @location(0) vec4<f32> {
    let qw = in.idx * 8u;
    let b = unpack_u16_vec4(quads[qw + 0u], quads[qw + 1u]);
    let fill_col = unpack4x8unorm(quads[qw + 2u]);
    let border_col = unpack4x8unorm(quads[qw + 3u]);
    let rr = unpack4x8unorm(quads[qw + 4u]) * (255.0 * 0.25);
    let bb = unpack4x8unorm(quads[qw + 5u]) * (255.0 * 0.25);

    let hs = b.zw * 0.5;
    let c2p = (in.pos.xy - b.xy) - hs;
    let r_top = select(rr.y, rr.x, c2p.x < 0.0);
    let r_bot = select(rr.z, rr.w, c2p.x < 0.0);
    let r = select(r_bot, r_top, c2p.y < 0.0);
    let bx = select(bb.y, bb.w, c2p.x < 0.0);
    let by = select(bb.z, bb.x, c2p.y < 0.0);
    let bw = min(bx, by);
    let d = abs(c2p) - hs + vec2<f32>(r);
    let outer = length(max(d, vec2<f32>(0.0))) + min(max(d.x, d.y), 0.0) - r;
    var col = mix(border_col, fill_col, clamp(0.5 - (outer + bw), 0.0, 1.0));
    col.a = col.a * clamp(0.5 - outer, 0.0, 1.0);
    return col;
}
