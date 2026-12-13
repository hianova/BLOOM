struct BloomFrameUniforms {
    vp_focal: vec4<f32>,
    cam_pos_near: vec4<f32>,
    cam_right_far: vec4<f32>,
    cam_up_misc: vec4<u32>,
    cam_fwd_misc: vec4<u32>,
};

struct DrawIndexedIndirectArgs {
    index_count: u32,
    instance_count: atomic<u32>,
    first_index: u32,
    base_vertex: i32,
    first_instance: u32,
};

@group(0) @binding(0) var<storage, read> hdrs: array<u32>;
@group(0) @binding(1) var<storage, read> states: array<u32>;
@group(0) @binding(2) var<uniform> u: BloomFrameUniforms;
@group(0) @binding(3) var<storage, read_write> surviving_ids: array<u32>;
@group(0) @binding(4) var<storage, read_write> ind: DrawIndexedIndirectArgs;

@group(0) @binding(5) var chk_tex: texture_2d<f32>;
@group(0) @binding(6) var<storage, read_write> chk_acc: array<atomic<u32>>;

var<workgroup> wg_keep: array<u32, 64>;
var<workgroup> wg_scan: array<u32, 64>;
var<workgroup> wg_base: u32;
var<workgroup> wg_chk: array<u32, 64>;

fn rotate_quat(q: vec4<f32>, v: vec3<f32>) -> vec3<f32> {
    let t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

fn to_view(wp: vec3<f32>) -> vec3<f32> {
    let d = wp - u.cam_pos_near.xyz;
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
    return vec3<f32>(dot(d, cam_r), dot(d, cam_u), dot(d, cam_f));
}

@compute @workgroup_size(64)
fn k_cull_meshlets(@builtin(global_invocation_id) gid_v: vec3<u32>,
                   @builtin(local_invocation_id) lid_v: vec3<u32>) {
    let gid = gid_v.x;
    let lid = lid_v.x;
    let total_m = u.cam_up_misc.w;
    var keep = gid < total_m;
    if (keep) {
        let mh_w = gid * 8u;
        let obj_id = hdrs[mh_w + 3u] & 0xFFFFu;
        let st_w = obj_id * 12u;
        let flags = states[st_w + 11u];
        keep = (flags & 2u) == 0u;
        if (keep) {
            let qxy = unpack2x16float(states[st_w + 3u]);
            let qzw = unpack2x16float(states[st_w + 4u]);
            let q = vec4<f32>(qxy.x, qxy.y, qzw.x, qzw.y);
            let sxy = unpack2x16float(states[st_w + 5u]);
            let sz_d = unpack2x16float(states[st_w + 6u]);
            let sc = vec3<f32>(sxy.x, sxy.y, sz_d.x);
            let bxy = unpack2x16float(hdrs[mh_w + 4u]);
            let bzr = unpack2x16float(hdrs[mh_w + 5u]);
            let st_pos = vec3<f32>(
                bitcast<f32>(states[st_w + 0u]),
                bitcast<f32>(states[st_w + 1u]),
                bitcast<f32>(states[st_w + 2u])
            );
            let wc = rotate_quat(q, vec3<f32>(bxy.x, bxy.y, bzr.x) * sc) + st_pos;
            let vc = to_view(wc);
            let rad = bzr.y * max(abs(sc.x), max(abs(sc.y), abs(sc.z)));
            let near_z = u.cam_pos_near.w;
            let far_z = u.cam_right_far.w;
            let ly = vc.z * u.vp_focal.w;
            let lx = ly * (u.vp_focal.x / max(u.vp_focal.y, 1.0));
            keep = !(vc.z + rad < near_z || vc.z - rad > far_z ||
                     abs(vc.x) - rad > lx || abs(vc.y) - rad > ly);
            if (keep) {
                let d_cam = wc - u.cam_pos_near.xyz;
                let d_len = length(d_cam);
                let cone = unpack4x8snorm(hdrs[mh_w + 6u]);
                let axis = rotate_quat(q, cone.xyz);
                keep = (d_len < 1e-4) || (dot(d_cam / d_len, axis) < cone.w + rad / d_len);
            }
        }
    }
    wg_keep[lid] = select(0u, 1u, keep);
    workgroupBarrier();
    if (lid == 0u) {
        var total = 0u;
        for (var i = 0u; i < 64u; i = i + 1u) {
            wg_scan[i] = total;
            total = total + wg_keep[i];
        }
        if (total > 0u) {
            wg_base = atomicAdd(&ind.instance_count, total);
        } else {
            wg_base = 0u;
        }
    }
    workgroupBarrier();
    if (keep) {
        surviving_ids[wg_base + wg_scan[lid]] = gid;
    }
}

@compute @workgroup_size(8, 8)
fn k_tex_checksum(@builtin(global_invocation_id) gid: vec3<u32>,
                  @builtin(local_invocation_index) lidx: u32) {
    let dim = textureDimensions(chk_tex, 0);
    let x = gid.x * 8u;
    let y = gid.y * 8u;
    var q = 0u;
    if (x < dim.x && y < dim.y) {
        let p = textureLoad(chk_tex, vec2<i32>(i32(x), i32(y)), 0);
        let r = u32(clamp(p.r * 255.0, 0.0, 255.0));
        let g = u32(clamp(p.g * 255.0, 0.0, 255.0));
        let b = u32(clamp(p.b * 255.0, 0.0, 255.0));
        q = r + (g << 8u) + (b << 16u);
    }
    wg_chk[lidx] = q;
    workgroupBarrier();
    if (lidx == 0u) {
        var acc = 0u;
        for (var i = 0u; i < 64u; i = i + 1u) {
            acc = acc + wg_chk[i];
        }
        if (acc != 0u) {
            atomicAdd(&chk_acc[0], acc);
        }
    }
}
