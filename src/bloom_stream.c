#include "bloom_stream.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    bool         active;
    int32_t      cx;
    int32_t      cz;
    BloomHandle *handles;
    uint32_t     cnt;
    uint32_t     cap;
} StreamChunkSlot;

struct BloomChunkGrid {
    BloomChunkGridConfig cfg;
    StreamChunkSlot     *chunks;
    uint32_t             chunk_cap;
    BloomChunkGridStats  stats;
    bool                 has_center;

    /* Transient state active only during populate_cb invocation */
    BloomScene          *cur_scene;
    uint32_t             cur_slot;
};

static int32_t chunk_floor_div(float coord, float size_m) {
    float q = floorf(coord / size_m);
    return (int32_t)q;
}

BloomChunkGrid *bloom_stream_create(const BloomChunkGridConfig *cfg) {
    if (!cfg || !cfg->populate_cb) return NULL;
    BloomChunkGrid *g = (BloomChunkGrid *)calloc(1u, sizeof(BloomChunkGrid));
    if (!g) return NULL;
    g->cfg = *cfg;
    if (g->cfg.chunk_size_m <= 0.1f) g->cfg.chunk_size_m = 64.0f;
    if (g->cfg.active_radius_chunks < 0) g->cfg.active_radius_chunks = 0;
    if (g->cfg.active_radius_chunks > 7) g->cfg.active_radius_chunks = 7;

    uint32_t side = (uint32_t)(g->cfg.active_radius_chunks * 2 + 1);
    uint32_t min_needed = side * side;
    if (g->cfg.max_active_chunks < min_needed) g->cfg.max_active_chunks = min_needed;
    if (g->cfg.max_active_chunks > 256u) g->cfg.max_active_chunks = 256u;

    g->chunk_cap = g->cfg.max_active_chunks;
    g->chunks = (StreamChunkSlot *)calloc(g->chunk_cap, sizeof(StreamChunkSlot));
    if (!g->chunks) {
        free(g);
        return NULL;
    }
    return g;
}

static void unload_chunk_slot(BloomChunkGrid *g, BloomScene *scene, StreamChunkSlot *slot) {
    if (!slot || !slot->active) return;
    for (uint32_t i = 0u; i < slot->cnt; ++i) {
        if (scene && slot->handles[i] != BLOOM_HANDLE_NULL) {
            bloom_scene_destroy_object(scene, slot->handles[i]);
        }
        if (g->stats.active_instances > 0u) g->stats.active_instances--;
        g->stats.total_instances_destroyed++;
    }
    slot->cnt = 0u;
    slot->active = false;
    if (g->stats.active_chunks > 0u) g->stats.active_chunks--;
    g->stats.total_chunks_unloaded++;
}

void bloom_stream_destroy(BloomChunkGrid *grid, BloomScene *optional_scene) {
    if (!grid) return;
    for (uint32_t i = 0u; i < grid->chunk_cap; ++i) {
        if (grid->chunks[i].active) {
            unload_chunk_slot(grid, optional_scene, &grid->chunks[i]);
        }
        free(grid->chunks[i].handles);
    }
    free(grid->chunks);
    free(grid);
}

static int32_t find_chunk_slot(const BloomChunkGrid *g, int32_t cx, int32_t cz) {
    for (uint32_t i = 0u; i < g->chunk_cap; ++i) {
        if (g->chunks[i].active && g->chunks[i].cx == cx && g->chunks[i].cz == cz) {
            return (int32_t)i;
        }
    }
    return -1;
}

static int32_t find_free_chunk_slot(const BloomChunkGrid *g) {
    for (uint32_t i = 0u; i < g->chunk_cap; ++i) {
        if (!g->chunks[i].active) return (int32_t)i;
    }
    return -1;
}

bool bloom_stream_add_instance(BloomChunkGrid *grid,
                               uint16_t template_id,
                               uint16_t material_id,
                               const float pos[3],
                               const float quat[4],
                               const float scale[3],
                               uint32_t rgba8_tint) {
    if (!grid || !grid->cur_scene || grid->cur_slot >= grid->chunk_cap) return false;
    if (grid->stats.active_instances >= BLOOM_STREAM_MAX_INSTANCES) return false;
    StreamChunkSlot *slot = &grid->chunks[grid->cur_slot];
    if (!slot->active) return false;

    if (slot->cnt >= slot->cap) {
        uint32_t ncap = slot->cap ? (slot->cap * 2u) : 64u;
        BloomHandle *nh = (BloomHandle *)realloc(slot->handles, (size_t)ncap * sizeof(BloomHandle));
        if (!nh) return false;
        slot->handles = nh;
        slot->cap = ncap;
    }

    BloomHandle h = bloom_scene_spawn_object(grid->cur_scene, NULL, template_id, pos, quat, scale,
                                             rgba8_tint ? rgba8_tint : 0xFFFFFFFFu, NULL);
    if (h == BLOOM_HANDLE_NULL) return false;
    if (material_id != 0u) {
        bloom_scene_set_object_material(grid->cur_scene, h, material_id);
    }
    slot->handles[slot->cnt++] = h;
    grid->stats.active_instances++;
    grid->stats.total_instances_spawned++;
    return true;
}

uint32_t bloom_stream_update(BloomChunkGrid *grid, BloomScene *scene, float focus_x, float focus_z) {
    if (!grid || !scene) return 0u;
    int32_t ccx = chunk_floor_div(focus_x, grid->cfg.chunk_size_m);
    int32_t ccz = chunk_floor_div(focus_z, grid->cfg.chunk_size_m);
    if (grid->has_center && ccx == grid->stats.center_cx && ccz == grid->stats.center_cz) {
        return 0u;
    }

    int32_t r = grid->cfg.active_radius_chunks;
    uint32_t transitions = 0u;

    /* 1. Unload out-of-window chunks first to recycle object slots cleanly */
    for (uint32_t i = 0u; i < grid->chunk_cap; ++i) {
        StreamChunkSlot *slot = &grid->chunks[i];
        if (!slot->active) continue;
        int32_t dx = slot->cx - ccx;
        int32_t dz = slot->cz - ccz;
        if (dx < -r || dx > r || dz < -r || dz > r) {
            unload_chunk_slot(grid, scene, slot);
            transitions++;
        }
    }

    /* 2. Load entering chunks within [-r, +r]^2 */
    grid->cur_scene = scene;
    for (int32_t dz = -r; dz <= r; ++dz) {
        for (int32_t dx = -r; dx <= r; ++dx) {
            int32_t cx = ccx + dx;
            int32_t cz = ccz + dz;
            if (find_chunk_slot(grid, cx, cz) >= 0) continue;
            int32_t si = find_free_chunk_slot(grid);
            if (si < 0) continue;
            StreamChunkSlot *slot = &grid->chunks[si];
            slot->active = true;
            slot->cx = cx;
            slot->cz = cz;
            slot->cnt = 0u;
            grid->cur_slot = (uint32_t)si;
            grid->cfg.populate_cb(grid, cx, cz, bloom_stream_chunk_seed(grid->cfg.world_seed64, cx, cz),
                                  grid->cfg.userdata);
            grid->stats.active_chunks++;
            grid->stats.total_chunks_loaded++;
            transitions++;
        }
    }
    grid->cur_scene = NULL;
    grid->stats.center_cx = ccx;
    grid->stats.center_cz = ccz;
    grid->has_center = true;
    return transitions;
}

BloomChunkGridStats bloom_stream_get_stats(const BloomChunkGrid *grid) {
    BloomChunkGridStats z = {0};
    return grid ? grid->stats : z;
}
