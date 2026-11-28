#include <metal_stdlib>
using namespace metal;

struct PostFxParams {
    float threshold;
    float intensity;
    float vignette;
    float exposure;
    float dir_x;
    float dir_y;
    float inv_w;
    float inv_h;
};

struct PostFxOut {
    float4 pos [[position]];
    float2 uv;
};

vertex PostFxOut v_postfx_tri(uint vid [[vertex_id]]) {
    float2 pos[3] = {
        float2(-1.0f, -1.0f),
        float2( 3.0f, -1.0f),
        float2(-1.0f,  3.0f)
    };
    float2 uvs[3] = {
        float2(0.0f, 1.0f),
        float2(2.0f, 1.0f),
        float2(0.0f, -1.0f)
    };
    PostFxOut o;
    o.pos = float4(pos[vid], 0.9999f, 1.0f);
    o.uv = uvs[vid];
    return o;
}

fragment half4 f_postfx_bright(PostFxOut in [[stage_in]],
                               texture2d<half, access::sample> hdr_tex [[texture(0)]],
                               constant PostFxParams &p [[buffer(0)]]) {
    constexpr sampler s_lin(coord::normalized, address::clamp_to_edge, filter::linear);
    float3 c = float3(hdr_tex.sample(s_lin, in.uv).rgb);
    float lum = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    float knee = max(p.threshold * 0.5f, 0.05f);
    float soft = clamp((lum - p.threshold + knee) / (2.0f * knee), 0.0f, 1.0f);
    float contrib = max(max(lum - p.threshold, 0.0f), soft * soft * knee) / max(lum, 1e-4f);
    return half4(half3(c * clamp(contrib, 0.0f, 4.0f)), 1.0h);
}

fragment half4 f_postfx_blur(PostFxOut in [[stage_in]],
                             texture2d<half, access::sample> src_tex [[texture(0)]],
                             constant PostFxParams &p [[buffer(0)]]) {
    constexpr sampler s_lin(coord::normalized, address::clamp_to_edge, filter::linear);
    float2 step_uv = float2(p.dir_x * p.inv_w, p.dir_y * p.inv_h);
    const float w[5] = {0.227027f, 0.1945946f, 0.1216216f, 0.054054f, 0.016216f};
    float3 acc = float3(src_tex.sample(s_lin, in.uv).rgb) * w[0];
    for (int i = 1; i < 5; ++i) {
        float2 off = step_uv * (float(i) * 1.45f);
        acc += float3(src_tex.sample(s_lin, in.uv + off).rgb) * w[i];
        acc += float3(src_tex.sample(s_lin, in.uv - off).rgb) * w[i];
    }
    return half4(half3(acc), 1.0h);
}

fragment half4 f_postfx_composite(PostFxOut in [[stage_in]],
                                  texture2d<half, access::sample> hdr_tex [[texture(0)]],
                                  texture2d<half, access::sample> bloom_tex [[texture(1)]],
                                  constant PostFxParams &p [[buffer(0)]]) {
    constexpr sampler s_lin(coord::normalized, address::clamp_to_edge, filter::linear);
    float3 hdr = float3(hdr_tex.sample(s_lin, in.uv).rgb);
    float3 blm = float3(bloom_tex.sample(s_lin, in.uv).rgb);
    float3 col = (hdr + blm * p.intensity) * max(p.exposure, 0.01f);
    float2 d = in.uv - float2(0.5f, 0.5f);
    float vig = clamp(1.0f - dot(d, d) * p.vignette * 1.6f, 0.0f, 1.0f);
    col *= mix(1.0f, vig, clamp(p.vignette, 0.0f, 1.0f));
    col = (col * (2.51f * col + 0.03f)) / (col * (2.43f * col + 0.59f) + 0.14f);
    return half4(half3(clamp(col, 0.0f, 1.0f)), 1.0h);
}
