#include <metal_stdlib>
using namespace metal;

struct BloomNonEuclidUniforms {
    uint   width;
    uint   height;
    uint   mode;
    float  time_sec;
    float  morph;
    float  rot_xy;
    float  rot_zw;
    float  exposure;
    float4 cam_pos;
    float4 cam_right;
    float4 cam_up;
    float4 cam_fwd;
};

constant float H3_COSH_F = 1.3449970f;
constant float H3_SINH_F = 0.8994537f;

inline float smin(float a, float b, float k) {
    float h = clamp(0.5f + 0.5f * (b - a) / k, 0.0f, 1.0f);
    return mix(b, a, h) - k * h * (1.0f - h);
}

inline float4 so4_rot(float4 p, float a1, float a2) {
    float c1 = cos(a1), s1 = sin(a1);
    float c2 = cos(a2), s2 = sin(a2);
    return float4(c1 * p.x - s1 * p.y, s1 * p.x + c1 * p.y,
                  c2 * p.z - s2 * p.w, s2 * p.z + c2 * p.w);
}

inline float s3_dist(float4 a, float4 b) {
    return acos(clamp(dot(a, b), -1.0f, 1.0f));
}

inline float s3_map(float4 p, constant BloomNonEuclidUniforms &u, thread float &mat_id, thread float &fiber) {
    float4 q = so4_rot(p, u.rot_xy, u.rot_zw);
    // Braided Hopf-fiber ribbons embedded on the Clifford Torus (r_xy == r_zw) in S^3.
    float r1 = length(q.xy);
    float r2 = length(q.zw);
    float surf_d = asin(clamp(abs(r1 - r2) * 0.70710678f, 0.0f, 1.0f));
    float ph1 = atan2(q.y, q.x);
    float ph2 = atan2(q.w, q.z);
    float helix_d = abs(sin(5.0f * (ph1 - ph2) + 1.2f * u.time_sec)) * 0.14f;
    float d_clifford = sqrt(surf_d * surf_d + helix_d * helix_d) - 0.028f;
    fiber = 0.5f + 0.5f * sin(3.0f * (ph1 + ph2) + 2.0f * u.time_sec);

    // 8-cell hyperspherical lattice struts (great-circle ribs where |a| == |b|).
    float4 aq = abs(q);
    float d_rib = min(min(abs(aq.x - aq.y), abs(aq.y - aq.z)),
                      min(abs(aq.z - aq.w), abs(aq.w - aq.x))) * 0.7071f - 0.018f;
    float d_axis = min(min(length(aq.xy), length(aq.zw)),
                       min(length(aq.xz), length(aq.yw))) - 0.030f;
    float d_lat = max(d_axis, -d_rib - 0.04f);

    // Antipodal beacon spheres at north/south poles +/- (0,0,0,1).
    float d_north = s3_dist(p, float4(0.0f, 0.0f, 0.0f, 1.0f)) - 0.14f;
    float d_south = s3_dist(p, float4(0.0f, 0.0f, 0.0f, -1.0f)) - 0.14f;
    float d_poles = min(d_north, d_south);

    float d = smin(d_clifford, d_lat, 0.06f);
    mat_id = (d_clifford < d_lat + 0.02f) ? 1.0f : 2.0f;
    if (d_poles < d) {
        d = d_poles;
        mat_id = 3.0f;
    }
    return d;
}

inline float4 s3_normal(float4 p, constant BloomNonEuclidUniforms &u) {
    float m, f;
    float e = 0.0025f;
    float4 n = float4(
        s3_map(normalize(p + float4(e, 0, 0, 0)), u, m, f) - s3_map(normalize(p - float4(e, 0, 0, 0)), u, m, f),
        s3_map(normalize(p + float4(0, e, 0, 0)), u, m, f) - s3_map(normalize(p - float4(0, e, 0, 0)), u, m, f),
        s3_map(normalize(p + float4(0, 0, e, 0)), u, m, f) - s3_map(normalize(p - float4(0, 0, e, 0)), u, m, f),
        s3_map(normalize(p + float4(0, 0, 0, e)), u, m, f) - s3_map(normalize(p - float4(0, 0, 0, e)), u, m, f)
    );
    n -= dot(n, p) * p;
    return normalize(n);
}

inline float3 render_s3(float2 uv, constant BloomNonEuclidUniforms &u) {
    float3 rd_loc = normalize(float3(uv * 0.92f, 1.0f));
    float4 p0 = normalize(u.cam_pos);
    float4 v0 = normalize(rd_loc.x * u.cam_right + rd_loc.y * u.cam_up + rd_loc.z * u.cam_fwd);

    float t = 0.08f;
    float mat_id = 0.0f, fiber = 0.0f;
    bool hit = false;
    float glow = 0.0f;

    for (uint i = 0u; i < 110u; ++i) {
        float ct = cos(t), st = sin(t);
        float4 p = normalize(ct * p0 + st * v0);
        float d = s3_map(p, u, mat_id, fiber);
        glow += exp(-max(d, 0.0f) * 24.0f) * 0.008f;
        if (d < 0.0022f) {
            hit = true;
            break;
        }
        t += max(d * 0.72f, 0.003f);
        if (t > 6.283185f) break; // Full 2*pi great-circle wraparound!
    }

    float3 col = float3(0.012f, 0.020f, 0.048f) + float3(0.04f, 0.16f, 0.32f) * min(glow, 0.6f);
    if (hit) {
        float ct = cos(t), st = sin(t);
        float4 p = normalize(ct * p0 + st * v0);
        float4 tanv = normalize(-st * p0 + ct * v0);
        float4 n = s3_normal(p, u);

        float4 lpos = normalize(float4(0.4f, 0.7f, -0.3f, 0.5f));
        float4 ldir = lpos - dot(lpos, p) * p;
        ldir = (length(ldir) > 1e-4f) ? normalize(ldir) : n;

        float diff = max(dot(n, ldir), 0.08f);
        float4 hv = normalize(ldir - tanv);
        float spec = pow(max(dot(n, hv), 0.0f), 42.0f);
        float fres = pow(1.0f - max(dot(n, -tanv), 0.0f), 3.0f);

        float3 base = float3(0.10f, 0.72f, 0.92f);
        if (mat_id < 1.5f) {
            base = mix(float3(0.06f, 0.58f, 0.92f), float3(1.00f, 0.68f, 0.22f), smoothstep(0.35f, 0.65f, fiber));
        } else if (mat_id < 2.5f) {
            base = float3(0.16f, 0.22f, 0.34f);
        } else {
            base = float3(1.00f, 0.45f, 0.25f) * (1.2f + 0.5f * sin(u.time_sec * 4.0f));
        }

        float wrap_fade = exp(-0.14f * t);
        float3 lit = base * (0.28f + 0.95f * diff) + float3(0.95f, 0.98f, 1.0f) * spec * 0.85f +
                     float3(0.25f, 0.80f, 1.0f) * fres * 0.55f;
        col = mix(float3(0.015f, 0.025f, 0.06f), lit, wrap_fade) + float3(0.04f, 0.15f, 0.30f) * min(glow, 0.4f);
    }
    return col;
}

inline float mdot(float4 a, float4 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z - a.w * b.w;
}

inline float4 h3_fold(float4 p, thread uint &folds) {
    folds = 0u;
    for (uint it = 0u; it < 20u; ++it) {
        p.xyz = abs(p.xyz);
        float3 d = p.xyz * H3_COSH_F - p.w * H3_SINH_F;
        if (d.x >= d.y && d.x >= d.z && d.x > 1e-5f) {
            p.x -= 2.0f * d.x * H3_COSH_F;
            p.w -= 2.0f * d.x * H3_SINH_F;
            folds++;
        } else if (d.y >= d.z && d.y > 1e-5f) {
            p.y -= 2.0f * d.y * H3_COSH_F;
            p.w -= 2.0f * d.y * H3_SINH_F;
            folds++;
        } else if (d.z > 1e-5f) {
            p.z -= 2.0f * d.z * H3_COSH_F;
            p.w -= 2.0f * d.z * H3_SINH_F;
            folds++;
        } else {
            break;
        }
    }
    p.xyz = abs(p.xyz);
    return p;
}

inline float h3_map(float4 p, constant BloomNonEuclidUniforms &u, thread uint &folds, thread float &mat_id) {
    float4 q = h3_fold(p, folds);
    // Distance to the 3 face mirrors inside fundamental octant of {4,3,5}:
    float3 fw = abs(q.xyz * H3_COSH_F - q.w * H3_SINH_F);
    float df_x = asinh(fw.x);
    float df_y = asinh(fw.y);
    float df_z = asinh(fw.z);

    // Hyperbolic cathedral edge struts where two cell walls meet (length in 2 wall coords).
    float e_xy = sqrt(df_x * df_x + df_y * df_y) - 0.105f;
    float e_yz = sqrt(df_y * df_y + df_z * df_z) - 0.105f;
    float e_zx = sqrt(df_z * df_z + df_x * df_x) - 0.105f;
    float d_edges = min(e_xy, min(e_yz, e_zx));

    // Open face ring portals (hollow arches carved cleanly through every face center).
    float ring_z = sqrt(df_z * df_z + pow(asinh(length(q.xy)) - 0.48f, 2.0f)) - 0.045f;
    float ring_x = sqrt(df_x * df_x + pow(asinh(length(q.yz)) - 0.48f, 2.0f)) - 0.045f;
    float ring_y = sqrt(df_y * df_y + pow(asinh(length(q.xz)) - 0.48f, 2.0f)) - 0.045f;
    float d_rings = min(ring_z, min(ring_x, ring_y));

    float d_orb = acosh(max(q.w, 1.0f)) - (0.085f + 0.012f * sin(u.time_sec * 3.0f + float(folds)));

    float d_arch = smin(d_edges, d_rings, 0.03f);
    mat_id = (d_orb < d_arch) ? 2.0f : (float(folds % 5u) / 4.0f);
    return min(d_arch, d_orb);
}

inline float4 h3_normal(float4 p, constant BloomNonEuclidUniforms &u) {
    uint f; float m;
    float e = 0.0028f;
    float dx = h3_map(float4(p.x + e, p.y, p.z, sqrt(1.0f + (p.x + e)*(p.x + e) + p.y*p.y + p.z*p.z)), u, f, m) -
               h3_map(float4(p.x - e, p.y, p.z, sqrt(1.0f + (p.x - e)*(p.x - e) + p.y*p.y + p.z*p.z)), u, f, m);
    float dy = h3_map(float4(p.x, p.y + e, p.z, sqrt(1.0f + p.x*p.x + (p.y + e)*(p.y + e) + p.z*p.z)), u, f, m) -
               h3_map(float4(p.x, p.y - e, p.z, sqrt(1.0f + p.x*p.x + (p.y - e)*(p.y - e) + p.z*p.z)), u, f, m);
    float dz = h3_map(float4(p.x, p.y, p.z + e, sqrt(1.0f + p.x*p.x + p.y*p.y + (p.z + e)*(p.z + e))), u, f, m) -
               h3_map(float4(p.x, p.y, p.z - e, sqrt(1.0f + p.x*p.x + p.y*p.y + (p.z - e)*(p.z - e))), u, f, m);
    float4 n = float4(dx, dy, dz, 0.0f);
    n += mdot(n, p) * p;
    float vv = max(mdot(n, n), 1e-10f);
    return n * rsqrt(vv);
}

inline float3 render_h3(float2 uv, constant BloomNonEuclidUniforms &u) {
    float3 rd_loc = normalize(float3(uv * 0.98f, 1.0f));
    float4 p0 = u.cam_pos;
    float4 v0 = rd_loc.x * u.cam_right + rd_loc.y * u.cam_up + rd_loc.z * u.cam_fwd;
    v0 += mdot(p0, v0) * p0;
    v0 *= rsqrt(max(mdot(v0, v0), 1e-8f));

    float t = 0.12f;
    uint folds = 0u;
    float mat_id = 0.0f;
    bool hit = false;
    float glow = 0.0f;

    for (uint i = 0u; i < 110u; ++i) {
        float cht = cosh(t), sht = sinh(t);
        float4 p = cht * p0 + sht * v0;
        p *= rsqrt(max(-mdot(p, p), 1e-6f));
        float d = h3_map(p, u, folds, mat_id);
        glow += exp(-max(d, 0.0f) * 20.0f) * 0.006f;
        if (d < 0.0025f) {
            hit = true;
            break;
        }
        t += max(d * 0.68f, 0.004f);
        if (t > 6.5f) break;
    }

    float3 fog_col = float3(0.012f, 0.010f, 0.032f);
    float3 col = fog_col + float3(0.14f, 0.07f, 0.03f) * min(glow, 0.35f);
    if (hit) {
        float cht = cosh(t), sht = sinh(t);
        float4 p = cht * p0 + sht * v0;
        p *= rsqrt(max(-mdot(p, p), 1e-6f));
        float4 tanv = sht * p0 + cht * v0;
        tanv += mdot(p, tanv) * p;
        tanv *= rsqrt(max(mdot(tanv, tanv), 1e-8f));

        float4 n = h3_normal(p, u);
        float diff = max(abs(mdot(n, tanv)), 0.12f);
        float rim = pow(clamp(1.0f - abs(mdot(n, tanv)), 0.0f, 1.0f), 2.8f);

        float3 base = (mat_id > 1.5f)
            ? float3(0.12f, 0.90f, 0.88f) * 1.15f
            : mix(float3(0.14f, 0.22f, 0.36f), float3(0.95f, 0.52f, 0.14f), clamp(mat_id, 0.0f, 1.0f));

        float fog = exp(-0.36f * t);
        float3 lit = base * (0.20f + 0.92f * diff) + float3(0.24f, 0.78f, 1.0f) * rim * 0.55f;
        col = mix(fog_col, lit, fog) + float3(0.12f, 0.06f, 0.03f) * min(glow, 0.30f);
    }
    return col;
}

inline float4 noneuclid_shade_uv(float2 uv, constant BloomNonEuclidUniforms &u) {
    float3 col;
    if (u.morph <= 0.001f) {
        col = render_s3(uv, u);
    } else if (u.morph >= 0.999f) {
        col = render_h3(uv, u);
    } else {
        col = mix(render_s3(uv, u), render_h3(uv, u), u.morph);
    }

    // Subtle vignette + ACES filmic tone map
    float vig = 1.0f - 0.18f * dot(uv, uv * 0.35f);
    col *= clamp(vig, 0.55f, 1.0f) * u.exposure;
    col = clamp((col * (2.51f * col + 0.03f)) / (col * (2.43f * col + 0.59f) + 0.14f), 0.0f, 1.0f);
    col = pow(col, float3(1.0f / 2.2f));
    return float4(col, 1.0f);
}

kernel void noneuclid_render_kernel(texture2d<float, access::write> out_tex [[texture(0)]],
                                    constant BloomNonEuclidUniforms &u [[buffer(0)]],
                                    uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= u.width || gid.y >= u.height) return;
    float2 uv = (float2(gid) + 0.5f - 0.5f * float2(u.width, u.height)) / float(u.height) * 2.0f;
    uv.y = -uv.y;
    out_tex.write(noneuclid_shade_uv(uv, u), gid);
}

struct NeFsOut {
    float4 pos [[position]];
    float2 uv;
};

vertex NeFsOut noneuclid_fs_vert(uint vid [[vertex_id]],
                                 constant BloomNonEuclidUniforms &u [[buffer(0)]]) {
    float2 pos[3] = {
        float2(-1.0f, -1.0f),
        float2( 3.0f, -1.0f),
        float2(-1.0f,  3.0f)
    };
    NeFsOut o;
    o.pos = float4(pos[vid], 0.0f, 1.0f);
    float aspect = float(u.width) / max(float(u.height), 1.0f);
    o.uv = pos[vid] * float2(aspect, 1.0f);
    return o;
}

fragment float4 noneuclid_fs_frag(NeFsOut in [[stage_in]],
                                  constant BloomNonEuclidUniforms &u [[buffer(0)]]) {
    return noneuclid_shade_uv(in.uv, u);
}
