/*
 * engine/world/seamless_world.h -- Multi-region GPU Sub-Chunk World Streamer
 * for the Seamless Overworld architecture.
 */

#ifndef EIDOS_ENGINE_WORLD_SEAMLESS_WORLD_H
#define EIDOS_ENGINE_WORLD_SEAMLESS_WORLD_H

#include <stdint.h>
#include "bmap.h"

#if defined(__has_include)
#  if __has_include("world_graph.h")
#    include "world_graph.h"
#  endif
#else
#  include "world_graph.h"
#endif

#ifndef EIDOS_SDK_WORLD_GRAPH_H
#define WORLD_MAX_VISIBLE_REGIONS 8

typedef struct WorldRegionPlacement {
    uint16_t zone_id;
    uint16_t matrix_id;
    float    offset_x;
    float    offset_y;
    float    offset_z;
    uint8_t  has_clip_min_x;
    uint8_t  has_clip_max_x;
    uint8_t  has_clip_min_z;
    uint8_t  has_clip_max_z;
    float    clip_min_x;
    float    clip_max_x;
    float    clip_min_z;
    float    clip_max_z;
} WorldRegionPlacement;

int world_graph_resolve_regions(uint16_t active_zone, uint16_t active_matrix,
                                float player_x, float player_z,
                                WorldRegionPlacement *out, int max_out);
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SUBCHUNK_TILES
#define SUBCHUNK_TILES 16
#endif
#ifndef SUBCHUNK_UNITS
#define SUBCHUNK_UNITS (SUBCHUNK_TILES * 16.0f) /* 256.0f map units */
#endif

struct G3dBackdrop;

typedef struct SeamlessWorldCamera {
    float eye[3];
    float target[3];
    float up[3];
    float fovy_sin;
    float fovy_cos;
    float aspect;
    float znear;
    float zfar;
} SeamlessWorldCamera;

void seamless_world_init(void);
void seamless_world_shutdown(void);
void seamless_world_invalidate(void);
void seamless_world_clear_pending(void);

/* Updates the LRU sub-chunk cache and builds/updates the unified GPU BmapScene
 * for the active region + all BFS-connected neighbor regions within render radius.
 * Returns 1 if a valid seamless GPU scene is ready for the current frame. */
int  seamless_world_update(uint16_t active_zone, uint16_t active_matrix,
                           float player_x, float player_y, float player_z,
                           int season, int hour, int minute);

/* Submits the unified BmapScene to hw3d as the frame's GPU backdrop using the
 * exact unshifted FieldMap camera so DS-rendered characters/NPCs/shadows
 * depth-test seamlessly against it. */
void seamless_world_submit(const SeamlessWorldCamera *cam);

/* Populates a G3dBackdrop during hw3d's snapshot backdrop hook (called either
 * from sdk/battle_view.c's backdrop_hook on non-battle frames or directly when
 * no battle_view hook is linked). Returns 1 if a seamless backdrop was written. */
int  seamless_world_fill_backdrop(struct G3dBackdrop *out);

/* Diagnostics: returns active sub-chunk count, cached sub-chunk count, and
 * total triangles in the active unified GPU scene. */
void seamless_world_stats(unsigned *active_subchunks, unsigned *cached_subchunks,
                          unsigned *total_tris);

#ifdef __cplusplus
}
#endif

#endif /* EIDOS_ENGINE_WORLD_SEAMLESS_WORLD_H */
