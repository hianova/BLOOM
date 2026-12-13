struct PostFxParams {
    thresh_int_vig_exp: vec4<f32>,
    dir_inv: vec4<f32>,
};

@group(0) @binding(0) var<uniform> p: PostFxParams;
@group(0) @binding(1) var tex0: texture_2d<f32>;
@group(0) @binding(2) var tex1: texture_2d<f32>;
@group(0) @binding(3) var s_lin: sampler;

struct PostFxOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn v_postfx_tri(@builtin(vertex_index) vid: u32) -> PostFxOut {
    var pos = vec2<f32>(-1.0, -1.0);
    var uv = vec2<f32>(0.0, 1.0);
    if (vid == 1u) {
        pos = vec2<f32>(3.0, -1.0);
        uv = vec2<f32>(2.0, 1.0);
    } else if (vid == 2u) {
        pos = vec2<f32>(-1.0, 3.0);
        uv = vec2<f32>(0.0, -1.0);
    }
    var o: PostFxOut;
    o.pos = vec4<f32>(pos, 0.9999, 1.0);
    o.uv = uv;
    return o;
}

@fragment
fn f_postfx_bright(in: PostFxOut) -> @location(0) vec4<f32> {
    let c = textureSampleLevel(tex0, s_lin, in.uv, 0.0).rgb;
    let lum = dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
    let threshold = p.thresh_int_vig_exp.x;
    let knee = max(threshold * 0.5, 0.05);
    let soft = clamp((lum - threshold + knee) / (2.0 * knee), 0.0, 1.0);
    let contrib = max(max(lum - threshold, 0.0), soft * soft * knee) / max(lum, 1e-4);
    return vec4<f32>(c * clamp(contrib, 0.0, 4.0), 1.0);
}

@fragment
fn f_postfx_blur(in: PostFxOut) -> @location(0) vec4<f32> {
    let step_uv = vec2<f32>(p.dir_inv.x * p.dir_inv.z, p.dir_inv.y * p.dir_inv.w);
    let w = array<f32, 5>(0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216);
    var acc = textureSampleLevel(tex0, s_lin, in.uv, 0.0).rgb * w[0];
    for (var i = 1; i < 5; i = i + 1) {
        let off = step_uv * (f32(i) * 1.45);
        acc = acc + textureSampleLevel(tex0, s_lin, in.uv + off, 0.0).rgb * w[i];
        acc = acc + textureSampleLevel(tex0, s_lin, in.uv - off, 0.0).rgb * w[i];
    }
    return vec4<f32>(acc, 1.0);
}

@fragment
fn f_postfx_composite(in: PostFxOut) -> @location(0) vec4<f32> {
    let hdr = textureSampleLevel(tex0, s_lin, in.uv, 0.0).rgb;
    let blm = textureSampleLevel(tex1, s_lin, in.uv, 0.0).rgb;
    let intensity = p.thresh_int_vig_exp.y;
    let vignette = p.thresh_int_vig_exp.z;
    let exposure = max(p.thresh_int_vig_exp.w, 0.01);
    var col = (hdr + blm * intensity) * exposure;
    let d = in.uv - vec2<f32>(0.5, 0.5);
    let vig = clamp(1.0 - dot(d, d) * vignette * 1.6, 0.0, 1.0);
    col = col * mix(1.0, vig, clamp(vignette, 0.0, 1.0));
    col = (col * (2.51 * col + 0.03)) / (col * (2.43 * col + 0.59) + 0.14);
    return vec4<f32>(clamp(col, vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}
