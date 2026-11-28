#include "bloom_mesh_builder.h"

#include <stdlib.h>

static bool mb_grow_verts(BloomMeshBuilder *mb, uint32_t needed) {
    if (needed <= mb->vtx_cap) return true;
    uint32_t ncap = mb->vtx_cap ? (mb->vtx_cap * 2u) : 64u;
    while (ncap < needed) ncap *= 2u;
    BloomBuilderVertex *nv =
        (BloomBuilderVertex *)realloc(mb->verts, (size_t)ncap * sizeof(BloomBuilderVertex));
    if (!nv) return false;
    mb->verts = nv;
    mb->vtx_cap = ncap;
    return true;
}

static bool mb_grow_idx(BloomMeshBuilder *mb, uint32_t needed) {
    if (needed <= mb->idx_cap) return true;
    uint32_t ncap = mb->idx_cap ? (mb->idx_cap * 2u) : 128u;
    while (ncap < needed) ncap *= 2u;
    uint32_t *ni = (uint32_t *)realloc(mb->indices, (size_t)ncap * sizeof(uint32_t));
    if (!ni) return false;
    mb->indices = ni;
    mb->idx_cap = ncap;
    return true;
}

void bloom_mb_init(BloomMeshBuilder *mb) {
    if (!mb) return;
    memset(mb, 0, sizeof(*mb));
}

void bloom_mb_free(BloomMeshBuilder *mb) {
    if (!mb) return;
    free(mb->verts);
    free(mb->indices);
    memset(mb, 0, sizeof(*mb));
}

void bloom_mb_clear(BloomMeshBuilder *mb) {
    if (!mb) return;
    mb->vtx_cnt = 0u;
    mb->idx_cnt = 0u;
}

uint32_t bloom_mb_add_vertex(BloomMeshBuilder *mb, const float pos[3], const float norm[3],
                             const float uv[2], uint8_t joint_id, uint8_t mat_id) {
    if (!mb || !pos || !mb_grow_verts(mb, mb->vtx_cnt + 1u)) return UINT32_MAX;
    uint32_t id = mb->vtx_cnt++;
    BloomBuilderVertex *v = &mb->verts[id];
    v->pos[0] = pos[0];
    v->pos[1] = pos[1];
    v->pos[2] = pos[2];
    if (norm) {
        v->norm[0] = norm[0];
        v->norm[1] = norm[1];
        v->norm[2] = norm[2];
    } else {
        v->norm[0] = 0.0f;
        v->norm[1] = 1.0f;
        v->norm[2] = 0.0f;
    }
    if (uv) {
        v->uv[0] = uv[0];
        v->uv[1] = uv[1];
    } else {
        v->uv[0] = 0.0f;
        v->uv[1] = 0.0f;
    }
    v->joint_id = joint_id;
    v->mat_id = mat_id;
    return id;
}

bool bloom_mb_add_tri(BloomMeshBuilder *mb, uint32_t i0, uint32_t i1, uint32_t i2) {
    if (!mb || i0 >= mb->vtx_cnt || i1 >= mb->vtx_cnt || i2 >= mb->vtx_cnt) return false;
    if (!mb_grow_idx(mb, mb->idx_cnt + 3u)) return false;
    mb->indices[mb->idx_cnt++] = i0;
    mb->indices[mb->idx_cnt++] = i1;
    mb->indices[mb->idx_cnt++] = i2;
    return true;
}

bool bloom_mb_add_quad(BloomMeshBuilder *mb, uint32_t i0, uint32_t i1, uint32_t i2, uint32_t i3) {
    return bloom_mb_add_tri(mb, i0, i1, i2) && bloom_mb_add_tri(mb, i0, i2, i3);
}

bool bloom_mb_add_plane_grid(BloomMeshBuilder *mb, float width, float depth,
                             uint32_t seg_x, uint32_t seg_z, uint8_t mat_id) {
    if (!mb || seg_x == 0u || seg_z == 0u) return false;
    uint32_t base = mb->vtx_cnt;
    const float n[3] = {0.0f, 1.0f, 0.0f};
    for (uint32_t iz = 0u; iz <= seg_z; ++iz) {
        float vz = (float)iz / (float)seg_z;
        float pz = (vz - 0.5f) * depth;
        for (uint32_t ix = 0u; ix <= seg_x; ++ix) {
            float ux = (float)ix / (float)seg_x;
            float px = (ux - 0.5f) * width;
            float p[3] = {px, 0.0f, pz};
            float uv[2] = {ux, vz};
            if (bloom_mb_add_vertex(mb, p, n, uv, 0u, mat_id) == UINT32_MAX) return false;
        }
    }
    uint32_t row = seg_x + 1u;
    for (uint32_t iz = 0u; iz < seg_z; ++iz) {
        for (uint32_t ix = 0u; ix < seg_x; ++ix) {
            uint32_t i0 = base + iz * row + ix;
            uint32_t i1 = i0 + 1u;
            uint32_t i2 = i0 + row;
            uint32_t i3 = i2 + 1u;
            if (!bloom_mb_add_quad(mb, i0, i2, i3, i1)) return false;
        }
    }
    return true;
}

bool bloom_mb_add_box(BloomMeshBuilder *mb, float sx, float sy, float sz, uint8_t mat_id) {
    if (!mb) return false;
    const float hx = sx * 0.5f, hy = sy * 0.5f, hz = sz * 0.5f;
    static const float kFaces[6][15] = {
        { 0,  0,  1,  -1, -1,  1,   1, -1,  1,   1,  1,  1,  -1,  1,  1},
        { 0,  0, -1,   1, -1, -1,  -1, -1, -1,  -1,  1, -1,   1,  1, -1},
        { 1,  0,  0,   1, -1,  1,   1, -1, -1,   1,  1, -1,   1,  1,  1},
        {-1,  0,  0,  -1, -1, -1,  -1, -1,  1,  -1,  1,  1,  -1,  1, -1},
        { 0,  1,  0,  -1,  1,  1,   1,  1,  1,   1,  1, -1,  -1,  1, -1},
        { 0, -1,  0,  -1, -1, -1,   1, -1, -1,   1, -1,  1,  -1, -1,  1},
    };
    static const float kUvs[4][2] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
    for (int f = 0; f < 6; ++f) {
        const float n[3] = {kFaces[f][0], kFaces[f][1], kFaces[f][2]};
        uint32_t ids[4];
        for (int c = 0; c < 4; ++c) {
            float p[3] = {kFaces[f][3 + c * 3] * hx, kFaces[f][4 + c * 3] * hy, kFaces[f][5 + c * 3] * hz};
            ids[c] = bloom_mb_add_vertex(mb, p, n, kUvs[c], 0u, mat_id);
            if (ids[c] == UINT32_MAX) return false;
        }
        if (!bloom_mb_add_quad(mb, ids[0], ids[1], ids[2], ids[3])) return false;
    }
    return true;
}

bool bloom_mb_add_sphere(BloomMeshBuilder *mb, float radius, uint32_t seg_u, uint32_t seg_v,
                         bool inward_normals, uint8_t mat_id) {
    if (!mb || seg_u < 3u || seg_v < 2u || radius <= 0.0f) return false;
    const float kTwoPi = 6.28318530718f;
    const float kPi = 3.14159265359f;
    uint32_t base = mb->vtx_cnt;
    for (uint32_t iv = 0u; iv <= seg_v; ++iv) {
        float v = (float)iv / (float)seg_v;
        float phi = v * kPi;
        float sp = sinf(phi), cp = cosf(phi);
        for (uint32_t iu = 0u; iu <= seg_u; ++iu) {
            float u = (float)iu / (float)seg_u;
            float th = u * kTwoPi;
            float nx = sp * cosf(th), ny = cp, nz = sp * sinf(th);
            float p[3] = {nx * radius, ny * radius, nz * radius};
            float n[3] = {inward_normals ? -nx : nx, inward_normals ? -ny : ny, inward_normals ? -nz : nz};
            float uv[2] = {u, v};
            if (bloom_mb_add_vertex(mb, p, n, uv, 0u, mat_id) == UINT32_MAX) return false;
        }
    }
    uint32_t row = seg_u + 1u;
    for (uint32_t iv = 0u; iv < seg_v; ++iv) {
        for (uint32_t iu = 0u; iu < seg_u; ++iu) {
            uint32_t i0 = base + iv * row + iu;
            uint32_t i1 = i0 + 1u;
            uint32_t i2 = i0 + row;
            uint32_t i3 = i2 + 1u;
            bool ok = inward_normals ? bloom_mb_add_quad(mb, i0, i2, i3, i1)
                                     : bloom_mb_add_quad(mb, i0, i1, i3, i2);
            if (!ok) return false;
        }
    }
    return true;
}

bool bloom_mb_add_cylinder(BloomMeshBuilder *mb, float r_top, float r_bot, float height,
                           uint32_t segs, uint8_t mat_id) {
    if (!mb || segs < 3u) return false;
    const float kTwoPi = 6.28318530718f;
    const float hy = height * 0.5f;
    float dr = r_bot - r_top;
    float sl = sqrtf(dr * dr + height * height);
    float ny_s = (sl > 1e-6f) ? (dr / sl) : 0.0f;
    float nr_s = (sl > 1e-6f) ? (height / sl) : 1.0f;

    uint32_t base = mb->vtx_cnt;
    for (uint32_t i = 0u; i <= segs; ++i) {
        float u = (float)i / (float)segs;
        float th = u * kTwoPi;
        float ct = cosf(th), st = sinf(th);
        float p_bot[3] = {r_bot * ct, -hy, r_bot * st};
        float p_top[3] = {r_top * ct,  hy, r_top * st};
        float n[3] = {ct * nr_s, ny_s, st * nr_s};
        float uv0[2] = {u, 1.0f};
        float uv1[2] = {u, 0.0f};
        if (bloom_mb_add_vertex(mb, p_bot, n, uv0, 0u, mat_id) == UINT32_MAX) return false;
        if (bloom_mb_add_vertex(mb, p_top, n, uv1, 0u, mat_id) == UINT32_MAX) return false;
    }
    for (uint32_t i = 0u; i < segs; ++i) {
        uint32_t b0 = base + i * 2u;
        uint32_t t0 = b0 + 1u;
        uint32_t b1 = b0 + 2u;
        uint32_t t1 = b0 + 3u;
        if (!bloom_mb_add_quad(mb, b0, b1, t1, t0)) return false;
    }
    return true;
}

uint16_t bloom_mb_commit_template_bounds(const BloomMeshBuilder *mb, BloomScene *scene,
                                         const char *name, const float center[3],
                                         const float scale[3]) {
    if (!mb || !scene || !name || !center || !scale || mb->idx_cnt < 3u) return UINT16_MAX;
    uint32_t total_tris = mb->idx_cnt / 3u;

    uint32_t hdr_cap = (total_tris / 8u) + 16u;
    BloomMeshletHeader32 *hdrs = (BloomMeshletHeader32 *)calloc(hdr_cap, sizeof(BloomMeshletHeader32));
    BloomVtx12 *verts = (BloomVtx12 *)calloc((size_t)hdr_cap * BLOOM_CLUSTER_VTX, sizeof(BloomVtx12));
    uint8_t *lidx = (uint8_t *)calloc((size_t)total_tris * 3u, sizeof(uint8_t));
    uint16_t *remap = (uint16_t *)malloc((size_t)mb->vtx_cnt * sizeof(uint16_t));
    if (!hdrs || !verts || !lidx || !remap) {
        free(hdrs); free(verts); free(lidx); free(remap);
        return UINT16_MAX;
    }

    float sx = bloom_quantize_scale_f16(fabsf(scale[0]) > 1e-4f ? fabsf(scale[0]) : 1.0f);
    float sy = bloom_quantize_scale_f16(fabsf(scale[1]) > 1e-4f ? fabsf(scale[1]) : 1.0f);
    float sz = bloom_quantize_scale_f16(fabsf(scale[2]) > 1e-4f ? fabsf(scale[2]) : 1.0f);

    uint32_t mcnt = 0u;
    uint32_t t = 0u;
    uint32_t idx_cursor = 0u;

    while (t < total_tris) {
        if (mcnt >= hdr_cap) {
            uint32_t ncap = hdr_cap * 2u;
            BloomMeshletHeader32 *nh =
                (BloomMeshletHeader32 *)realloc(hdrs, (size_t)ncap * sizeof(BloomMeshletHeader32));
            BloomVtx12 *nv =
                (BloomVtx12 *)realloc(verts, (size_t)ncap * BLOOM_CLUSTER_VTX * sizeof(BloomVtx12));
            if (!nh || !nv) {
                free(nh ? nh : hdrs);
                free(nv ? nv : verts);
                free(lidx);
                free(remap);
                return UINT16_MAX;
            }
            hdrs = nh;
            verts = nv;
            hdr_cap = ncap;
        }
        memset(remap, 0xFF, (size_t)mb->vtx_cnt * sizeof(uint16_t));
        uint16_t local_v = 0u;
        uint16_t local_t = 0u;
        uint32_t vbase = mcnt * BLOOM_CLUSTER_VTX;
        uint32_t ibase = idx_cursor;
        float lp_accum[3] = {0.0f, 0.0f, 0.0f};
        float local_pts[BLOOM_CLUSTER_VTX][3];

        while (t < total_tris && local_t < BLOOM_CLUSTER_TRI) {
            uint32_t g0 = mb->indices[t * 3u + 0u];
            uint32_t g1 = mb->indices[t * 3u + 1u];
            uint32_t g2 = mb->indices[t * 3u + 2u];
            uint16_t add_v = 0u;
            if (remap[g0] == UINT16_MAX) add_v++;
            if (g1 != g0 && remap[g1] == UINT16_MAX) add_v++;
            if (g2 != g0 && g2 != g1 && remap[g2] == UINT16_MAX) add_v++;
            if ((uint32_t)local_v + add_v > BLOOM_CLUSTER_VTX) break;

            uint32_t gs[3] = {g0, g1, g2};
            for (int k = 0; k < 3; ++k) {
                uint32_t gv = gs[k];
                if (remap[gv] == UINT16_MAX) {
                    const BloomBuilderVertex *bv = &mb->verts[gv];
                    float lx = (bv->pos[0] - center[0]) / sx;
                    float ly = (bv->pos[1] - center[1]) / sy;
                    float lz = (bv->pos[2] - center[2]) / sz;
                    local_pts[local_v][0] = lx;
                    local_pts[local_v][1] = ly;
                    local_pts[local_v][2] = lz;
                    lp_accum[0] += lx;
                    lp_accum[1] += ly;
                    lp_accum[2] += lz;

                    BloomVtx12 *dv = &verts[vbase + local_v];
                    dv->pos_unorm16[0] = bloom_pack_pos_unorm16(lx, BLOOM_LOCAL_BOX_LO, BLOOM_LOCAL_BOX_SPAN);
                    dv->pos_unorm16[1] = bloom_pack_pos_unorm16(ly, BLOOM_LOCAL_BOX_LO, BLOOM_LOCAL_BOX_SPAN);
                    dv->pos_unorm16[2] = bloom_pack_pos_unorm16(lz, BLOOM_LOCAL_BOX_LO, BLOOM_LOCAL_BOX_SPAN);

                    float pnx = bv->norm[0] * sx;
                    float pny = bv->norm[1] * sy;
                    float pnz = bv->norm[2] * sz;
                    float nl = sqrtf(pnx * pnx + pny * pny + pnz * pnz);
                    if (nl > 1e-6f) { pnx /= nl; pny /= nl; pnz /= nl; }
                    else { pnx = 0.0f; pny = 1.0f; pnz = 0.0f; }
                    bloom_oct_encode(pnx, pny, pnz, dv->oct_norm);

                    long uq = lround((double)(bv->uv[0] < 0.0f ? 0.0f : (bv->uv[0] > 1.0f ? 1.0f : bv->uv[0])) * 255.0);
                    long vq = lround((double)(bv->uv[1] < 0.0f ? 0.0f : (bv->uv[1] > 1.0f ? 1.0f : bv->uv[1])) * 255.0);
                    dv->uv_u8[0] = (uint8_t)uq;
                    dv->uv_u8[1] = (uint8_t)vq;
                    dv->joint_id = bv->joint_id;
                    dv->mat_id = bv->mat_id;
                    remap[gv] = local_v++;
                }
                lidx[idx_cursor++] = (uint8_t)remap[gv];
            }
            local_t++;
            t++;
        }

        if (local_v == 0u || local_t == 0u) break;
        for (uint16_t k = local_v; k < BLOOM_CLUSTER_VTX; ++k) {
            verts[vbase + k].pos_unorm16[0] = 32768u;
            verts[vbase + k].pos_unorm16[1] = 32768u;
            verts[vbase + k].pos_unorm16[2] = 32768u;
            verts[vbase + k].oct_norm[0] = 0;
            verts[vbase + k].oct_norm[1] = 127;
        }
        float cx = lp_accum[0] / (float)local_v;
        float cy = lp_accum[1] / (float)local_v;
        float cz = lp_accum[2] / (float)local_v;
        float r2 = 0.0f;
        for (uint16_t k = 0u; k < local_v; ++k) {
            float dx = local_pts[k][0] - cx;
            float dy = local_pts[k][1] - cy;
            float dz = local_pts[k][2] - cz;
            float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > r2) r2 = d2;
        }

        BloomMeshletHeader32 *mh = &hdrs[mcnt++];
        memset(mh, 0, sizeof(*mh));
        mh->vtx_offset = vbase;
        mh->idx_offset = ibase;
        mh->vtx_cnt = local_v;
        mh->tri_cnt = local_t;
        mh->bsphere_f16[0] = bloom_f32_to_f16(cx);
        mh->bsphere_f16[1] = bloom_f32_to_f16(cy);
        mh->bsphere_f16[2] = bloom_f32_to_f16(cz);
        mh->bsphere_f16[3] = bloom_f32_to_f16(sqrtf(r2) + 0.05f);
        mh->cone_axis[2] = 127;
        mh->cone_cutoff = 127;
    }

    uint16_t tid = UINT16_MAX;
    if (mcnt > 0u) {
        tid = bloom_scene_add_template(scene, name, mcnt, hdrs, verts, lidx, idx_cursor);
    }
    free(hdrs);
    free(verts);
    free(lidx);
    free(remap);
    return tid;
}

uint16_t bloom_mb_commit_template(const BloomMeshBuilder *mb, BloomScene *scene, const char *name,
                                  float out_center[3], float out_scale[3]) {
    if (!mb || !scene || !name || mb->vtx_cnt == 0u || mb->idx_cnt < 3u) return UINT16_MAX;
    float lo[3] = {mb->verts[0].pos[0], mb->verts[0].pos[1], mb->verts[0].pos[2]};
    float hi[3] = {lo[0], lo[1], lo[2]};
    for (uint32_t i = 1u; i < mb->vtx_cnt; ++i) {
        for (int k = 0; k < 3; ++k) {
            if (mb->verts[i].pos[k] < lo[k]) lo[k] = mb->verts[i].pos[k];
            if (mb->verts[i].pos[k] > hi[k]) hi[k] = mb->verts[i].pos[k];
        }
    }
    float c[3], sc[3];
    for (int k = 0; k < 3; ++k) {
        c[k] = 0.5f * (lo[k] + hi[k]);
        float half_ext = 0.5f * (hi[k] - lo[k]);
        float raw_sc = (half_ext > 1e-4f) ? (half_ext / 1.48f) : 1.0f;
        sc[k] = bloom_quantize_scale_f16(raw_sc);
        if (sc[k] <= 1e-4f) sc[k] = 1.0f;
        if (out_center) out_center[k] = c[k];
        if (out_scale) out_scale[k] = sc[k];
    }
    return bloom_mb_commit_template_bounds(mb, scene, name, c, sc);
}
