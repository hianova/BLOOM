#ifndef BLOOM_STREAM_H
#define BLOOM_STREAM_H

#include "bloom_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Deterministic spatial Chunk Grid streaming controller for open-world scenes.
 * Loads/unloads fixed-size square chunks around (focus_x, focus_z) with O(1)
 * generational object handle cleanup and zero stale-handle leaks.
 */

#define BLOOM_STREAM_MAX_INSTANCES 15000u

typedef struct BloomChunkGrid BloomChunkGrid;

typedef void (*BloomChunkPopulateFn)(BloomChunkGrid *grid,
                                     int32_t cx,
                                     int32_t cz,
                                     uint64_t chunk_seed,
                                     void *userdata);

typedef struct {
    float                chunk_size_m;
    int32_t              active_radius_chunks;
    uint32_t             max_active_chunks;
    uint64_t             world_seed64;
    BloomChunkPopulateFn populate_cb;
    void                *userdata;
} BloomChunkGridConfig;

typedef struct {
    uint32_t active_chunks;
    uint32_t active_instances;
    uint64_t total_chunks_loaded;
    uint64_t total_chunks_unloaded;
    uint64_t total_instances_spawned;
    uint64_t total_instances_destroyed;
    int32_t  center_cx;
    int32_t  center_cz;
} BloomChunkGridStats;

static inline uint64_t bloom_stream_chunk_seed(uint64_t world_seed64, int32_t cx, int32_t cz) {
    uint64_t h = world_seed64 ^ 0x9E3779B97F4A7C15ULL;
    h ^= (uint64_t)(uint32_t)cx * 0xBF58476D1CE4E5B9ULL;
    h ^= (uint64_t)(uint32_t)cz * 0x94D049BB133111EBULL;
    h ^= (h >> 30u);
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= (h >> 27u);
    h *= 0x94D049BB133111EBULL;
    h ^= (h >> 31u);
    return h;
}

BloomChunkGrid *bloom_stream_create(const BloomChunkGridConfig *cfg);
void bloom_stream_destroy(BloomChunkGrid *grid, BloomScene *optional_scene);

/** Step chunk window centered at (focus_x, focus_z); returns count of chunk transitions. */
uint32_t bloom_stream_update(BloomChunkGrid *grid, BloomScene *scene, float focus_x, float focus_z);

/** Called strictly from inside BloomChunkPopulateFn to register an instance into the active chunk. */
bool bloom_stream_add_instance(BloomChunkGrid *grid,
                               uint16_t template_id,
                               uint16_t material_id,
                               const float pos[3],
                               const float quat[4],
                               const float scale[3],
                               uint32_t rgba8_tint);

BloomChunkGridStats bloom_stream_get_stats(const BloomChunkGrid *grid);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_STREAM_H */
