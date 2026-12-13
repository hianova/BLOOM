#include <metal_stdlib>
using namespace metal;

struct BloomParticle48 {
    float px, py, pz, life;
    float vx, vy, vz, max_life;
    float size_start, size_end;
    uint rgba_start, rgba_end;
};

struct BloomVfxParams {
    float dt;
    float gravity;
    float drag;
    float emissive_boost;
    uint max_particles;
    uint flags;
    uint pad0, pad1;
};

struct BloomFrameUniforms {
    float vp_w, vp_h, focal, frustum_half_tan;
    packed_float3 cam_pos; float near_z;
    packed_float3 cam_right; float far_z;
    packed_float3 cam_up; uint total_meshlets;
    packed_float3 cam_fwd; uint prim_count;
};

static_assert(sizeof(BloomParticle48) == 48, "MSL BloomParticle48");
static_assert(sizeof(BloomVfxParams) == 32, "MSL BloomVfxParams");

kernel void k_vfx_step(device BloomParticle48 *particles [[buffer(0)]],
                       constant BloomVfxParams &p [[buffer(1)]],
                       uint gid [[thread_position_in_grid]]) {
    if (gid >= p.max_particles) return;
    BloomParticle48 pt = particles[gid];
    if (pt.life <= 0.0f) return;
    float next_life = pt.life - p.dt;
    if (next_life <= 0.0f) {
        pt.life = 0.0f;
        particles[gid] = pt;
        return;
    }
    float damp = clamp(1.0f - p.drag * p.dt, 0.0f, 1.0f);
    pt.vy += p.gravity * p.dt;
    pt.vx *= damp;
    pt.vy *= damp;
    pt.vz *= damp;
    pt.px += pt.vx * p.dt;
    pt.py += pt.vy * p.dt;
    pt.pz += pt.vz * p.dt;
    pt.life = next_life;
    particles[gid] = pt;
}

struct VfxVertOut {
    float4 pos [[position]];
    float2 uv;
    half4 col;
};

vertex VfxVertOut v_vfx_billboard(uint vid [[vertex_id]], uint iid [[instance_id]],
                                  device const BloomParticle48 *particles [[buffer(0)]],
                                  constant BloomFrameUniforms &u [[buffer(1)]],
                                  constant BloomVfxParams &p [[buffer(2)]]) {
    VfxVertOut o;
    if (iid >= p.max_particles || vid >= 4u) {
        o.pos = float4(0.0f, 0.0f, -2.0f, 1.0f);
        o.uv = float2(0.0f);
        o.col = half4(0.0h);
        return o;
    }
    BloomParticle48 pt = particles[iid];
    if (pt.life <= 0.0f || pt.max_life <= 1e-5f) {
        o.pos = float4(0.0f, 0.0f, -2.0f, 1.0f);
        o.uv = float2(0.0f);
        o.col = half4(0.0h);
        return o;
    }
    float age = clamp(1.0f - (pt.life / pt.max_life), 0.0f, 1.0f);
    float rad = max(mix(pt.size_start, pt.size_end, age), 0.002f);
    const float2 corners[4] = {
        float2(-1.0f, -1.0f),
        float2( 1.0f, -1.0f),
        float2(-1.0f,  1.0f),
        float2( 1.0f,  1.0f)
    };
    float2 c = corners[vid];
    float3 wp = float3(pt.px, pt.py, pt.pz) +
                float3(u.cam_right) * (c.x * rad) +
                float3(u.cam_up) * (c.y * rad);
    float3 d = wp - float3(u.cam_pos);
    float3 vp = float3(dot(d, float3(u.cam_right)), dot(d, float3(u.cam_up)), dot(d, float3(u.cam_fwd)));
    if (vp.z < 0.25f) {
        o.pos = float4(0.0f, 0.0f, -2.0f, 1.0f);
        o.uv = float2(0.0f);
        o.col = half4(0.0h);
        return o;
    }
    float z = vp.z;
    float aspect = u.vp_w / max(u.vp_h, 1.0f);
    o.pos = float4((vp.x * u.focal) / (z * aspect), (vp.y * u.focal) / z,
                   clamp(0.20f + (1.0f - (2.0f / z)) * 0.78f, 0.20f, 0.98f), 1.0f);
    o.uv = c;
    half4 c0 = unpack_unorm4x8_to_half(pt.rgba_start);
    half4 c1 = unpack_unorm4x8_to_half(pt.rgba_end);
    half4 blended = mix(c0, c1, half(age));
    float fade = (pt.life < pt.max_life * 0.25f) ? clamp(pt.life / (pt.max_life * 0.25f), 0.0f, 1.0f) : 1.0f;
    float boost = ((p.flags & 2u) != 0u) ? p.emissive_boost : min(p.emissive_boost, 1.5f);
    o.col = half4(blended.rgb * half(boost), blended.a * half(fade));
    return o;
}

fragment half4 f_vfx_billboard(VfxVertOut in [[stage_in]]) {
    float r2 = dot(in.uv, in.uv);
    float soft = 1.0f - smoothstep(0.10f, 1.0f, r2);
    half alpha = clamp(in.col.a * half(soft), 0.0h, 1.0h);
    return half4(in.col.rgb * alpha, alpha);
}
