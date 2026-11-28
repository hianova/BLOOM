#ifndef BLOOM_MESH_BUILDER_H
#define BLOOM_MESH_BUILDER_H

#include "bloom_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float    pos[3];
    float    norm[3];
    float    uv[2];
    uint8_t  joint_id;
    uint8_t  mat_id;
} BloomBuilderVertex;

typedef struct {
    BloomBuilderVertex *verts;
    uint32_t            vtx_cnt;
    uint32_t            vtx_cap;
    uint32_t           *indices;
    uint32_t            idx_cnt;
    uint32_t            idx_cap;
} BloomMeshBuilder;

void bloom_mb_init(BloomMeshBuilder *mb);
void bloom_mb_free(BloomMeshBuilder *mb);
void bloom_mb_clear(BloomMeshBuilder *mb);

uint32_t bloom_mb_add_vertex(BloomMeshBuilder *mb, const float pos[3], const float norm[3],
                             const float uv[2], uint8_t joint_id, uint8_t mat_id);
bool bloom_mb_add_tri(BloomMeshBuilder *mb, uint32_t i0, uint32_t i1, uint32_t i2);
bool bloom_mb_add_quad(BloomMeshBuilder *mb, uint32_t i0, uint32_t i1, uint32_t i2, uint32_t i3);

/** Built-in procedural primitives (Three.js-like ergonomics, C17/C++20 safe). */
bool bloom_mb_add_plane_grid(BloomMeshBuilder *mb, float width, float depth,
                             uint32_t seg_x, uint32_t seg_z, uint8_t mat_id);
bool bloom_mb_add_box(BloomMeshBuilder *mb, float sx, float sy, float sz, uint8_t mat_id);
bool bloom_mb_add_sphere(BloomMeshBuilder *mb, float radius, uint32_t seg_u, uint32_t seg_v,
                         bool inward_normals, uint8_t mat_id);
bool bloom_mb_add_cylinder(BloomMeshBuilder *mb, float r_top, float r_bot, float height,
                           uint32_t segs, uint8_t mat_id);

/**
 * Automatically split triangles into <=64-vtx / <=96-tri meshlets, normalize AABB
 * into [-1.5, +1.5]^3, pre-compensate octahedral normals for anisotropic f16 scale,
 * and upload as a template to `scene`.
 */
uint16_t bloom_mb_commit_template(const BloomMeshBuilder *mb, BloomScene *scene, const char *name,
                                  float out_center[3], float out_scale[3]);

/**
 * Same automatic meshlet partitioner, but keeps explicit bounds `[center - 1.5*scale, center + 1.5*scale]`.
 * Ideal for perfectly seamless tiled grids sharing an exact f16 scale.
 */
uint16_t bloom_mb_commit_template_bounds(const BloomMeshBuilder *mb, BloomScene *scene,
                                         const char *name, const float center[3],
                                         const float scale[3]);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_MESH_BUILDER_H */
