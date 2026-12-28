# Seamless Overworld & Sub-Chunk GPU Architecture — Contracts

## 1. Architectural Goal
Replace Pokémon Black/White's DS-era `2×2` / `3×2` `32×32`-tile `FieldG3dMapper` rendering and fade/teleport bridge/gate transitions with a **general, data-driven, modern overworld architecture**:
1. **GPU Sub-Chunk World Streamer (`engine/world/`)**: Renders the active region and all seamlessly connected neighbor regions (bridges, gates, adjacent routes/cities) via static GPU VBOs (`BmapScene` / `G3dBackdrop` pipeline), bypassing DS 4 MB NTR RAM, 512 KB VRAM, and CPU GX FIFO limits. Decomposes `32×32` map blocks into `16×16` sub-chunks with frustum culling and exact **portal clip planes** to discard fake DS backdrop geometry past seams.
2. **Region-Graph Seamless Space (`sdk/world_*`)**: Maintains a directed graph of `WorldPortal` edges between `(zoneId, matrixId)` regions. Each zone keeps its native local coordinates (preserving 100% of original scripts, NPC paths, `EventRec` triggers, and story cutscenes). Connected regions are aligned 1:1 in world space via exact `(dx, dy, dz)` portal offsets.
3. **Zero-Frame Portal Handoff & Collision Patcher (`sdk/world_portal.c`, `sdk/world_collision.c`)**: Crossing an enabled `WorldPortal` performs an instant, zero-fade, zero-teleport, zero-camera-jump region transition, while patching unwalkable DS approach/ramp tiles in seam corridors.

---

## 2. Shared Data Contracts

### 2.1 `sdk/world_graph.h`
```c
#ifndef EIDOS_SDK_WORLD_GRAPH_H
#define EIDOS_SDK_WORLD_GRAPH_H

#include <stdint.h>

typedef enum WorldPortalFlags {
    WP_FLAG_NONE    = 0,
    WP_FLAG_ENABLED = 1u << 0, /* Active in runtime seamless transitions */
    WP_FLAG_BRIDGE  = 1u << 1, /* Major Unova bridge connection */
    WP_FLAG_GATE    = 1u << 2, /* Route-to-City gatehouse connection */
    WP_FLAG_RAIL    = 1u << 3, /* Uses FieldRail / nogrid movement */
    WP_FLAG_HYBRID  = 1u << 4, /* Uses hybrid Grid+Rail controller */
} WorldPortalFlags;

typedef enum WorldClipAxis {
    WP_CLIP_NONE   = 0,
    WP_CLIP_MAX_X  = 1, /* Discard geometry with local x > clip_val */
    WP_CLIP_MIN_X  = 2, /* Discard geometry with local x < clip_val */
    WP_CLIP_MAX_Z  = 3, /* Discard geometry with local z > clip_val */
    WP_CLIP_MIN_Z  = 4, /* Discard geometry with local z < clip_val */
} WorldClipAxis;

typedef struct WorldPortal {
    uint16_t id;
    uint16_t src_zone;
    uint16_t src_matrix;
    uint16_t src_connect_id;   /* Index in src_zone's ConnectData table */
    int16_t  src_tile_x;       /* Trigger / seam tile X in src_zone */
    int16_t  src_tile_z;       /* Trigger / seam tile Z in src_zone */
    uint8_t  src_size_x;
    uint8_t  src_size_z;
    uint8_t  src_dir;          /* DS facing dir: 1=N, 2=S, 3=E, 4=W */
    uint8_t  dst_dir;

    uint16_t dst_zone;
    uint16_t dst_matrix;
    uint16_t dst_connect_id;
    int16_t  dst_tile_x;       /* Matching seam tile X in dst_zone */
    int16_t  dst_tile_z;       /* Matching seam tile Z in dst_zone */
    uint8_t  dst_size_x;
    uint8_t  dst_size_z;
    uint8_t  src_clip_axis;    /* WorldClipAxis for src fake backdrop */
    uint8_t  dst_clip_axis;    /* WorldClipAxis for dst fake backdrop */

    float    src_clip_val;     /* World units in src local space */
    float    dst_clip_val;     /* World units in dst local space */

    float    offset_x;         /* dst_in_src_space = dst_local + offset */
    float    offset_y;
    float    offset_z;

    uint32_t flags;            /* Bitmask of WorldPortalFlags */
    uint16_t story_work_id;    /* Optional EventWork ID gating portal (0 = always open) */
    uint16_t story_work_min;   /* Minimum work value required for portal to be open */
} WorldPortal;

#define WORLD_MAX_VISIBLE_REGIONS 8

typedef struct WorldRegionPlacement {
    uint16_t zone_id;
    uint16_t matrix_id;
    float    offset_x;         /* Translation from region-local -> active-region world space */
    float    offset_y;
    float    offset_z;
    uint8_t  has_clip_min_x;
    uint8_t  has_clip_max_x;
    uint8_t  has_clip_min_z;
    uint8_t  has_clip_max_z;
    float    clip_min_x;       /* In region-local map units */
    float    clip_max_x;
    float    clip_min_z;
    float    clip_max_z;
} WorldRegionPlacement;

int  world_graph_enabled(void);
int  world_graph_portal_count(void);
const WorldPortal *world_graph_portal_at(int index);
const WorldPortal *world_graph_find_connect(uint16_t src_zone, uint16_t src_connect_id);
const WorldPortal *world_graph_find_tile(uint16_t src_zone, int tile_x, int tile_z, int dir);
int  world_graph_resolve_regions(uint16_t active_zone, uint16_t active_matrix,
                                 float player_x, float player_z,
                                 WorldRegionPlacement *out, int max_out);
int  world_graph_zone_is_seamless(uint16_t zone_id);

#endif
```

### 2.2 `engine/world/seamless_world.h`
```c
#ifndef EIDOS_ENGINE_WORLD_SEAMLESS_WORLD_H
#define EIDOS_ENGINE_WORLD_SEAMLESS_WORLD_H

#include "bmap.h"
#include "world_graph.h"

#define SUBCHUNK_TILES 16
#define SUBCHUNK_UNITS (SUBCHUNK_TILES * 16.0f) /* 256.0f map units */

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

/* Diagnostics: returns active sub-chunk count and cache hit ratio. */
void seamless_world_stats(unsigned *active_subchunks, unsigned *cached_subchunks,
                          unsigned *total_tris);

#endif
```

### 2.3 `sdk/world_portal.h` & `sdk/world_collision.h`
```c
/* sdk/world_portal.h */
int  world_portal_try_cross(void *field_map, uint16_t src_zone, uint16_t connect_id,
                            int *player_x_fx, int *player_y_fx, int *player_z_fx);
int  world_portal_is_crossing(void);

/* sdk/world_collision.h */
typedef struct WorldSeamTile {
    uint16_t zone_id;
    int16_t  tile_x;
    int16_t  tile_z;
    float    height_y;         /* Map units (converted to fx32 * 4096) */
    uint32_t attr;             /* Walkable MapAttr flags (e.g. normal ground) */
} WorldSeamTile;

/* Returns 1 and fills out_height_fx / out_attr if (zone_id, tile_x, tile_z)
 * is a patched walkable seam corridor tile. */
int  world_collision_query_seam(uint16_t zone_id, int tile_x, int tile_z,
                                int *out_height_fx, uint32_t *out_attr);
```

---

## 3. Verified Vertical Slice Data: Driftveil Drawbridge
From `aletheia/extract/data` (`a/0/1/2`, `a/0/0/9`, `a/1/2/5`):
- **Driftveil City (`Zone 96`, `Matrix 0`)**:
  - `connect[0]` → `Zone 253`, `exitId=0`, `dir=3` (East), `pos=(3944, 0, 6904)`, `size=(1, 3)`, tile `(246, 431..433)`.
- **Driftveil Drawbridge (`Zone 253`, `Matrix 106`, `8×3` blocks `123..146`)**:
  - `connect[0]` → `Zone 96`, `exitId=0`, `dir=4` (West), `pos=(696, 0, 712)`, `size=(1, 7)`, tile `(43, 44..50)`.
  - `connect[1]` → `Zone 329`, `exitId=1`, `dir=3` (East), `pos=(3400, 0, 712)`, `size=(1, 7)`, tile `(212, 44..50)`.
- **Route 5 (`Zone 329`, `Matrix 0`)**:
  - `connect[1]` → `Zone 253`, `exitId=1`, `dir=4` (West), `pos=(5272, 0, 6904)`, `size=(1, 3)`, tile `(329, 431..433)`.

---

## 4. Verification & Acceptance Criteria
1. **Deterministic Gate**:
   - `python3 tools/build64.py --build-dir build64 --aletheia-root ../aletheia --data-root ../aletheia/extract/data --fast` succeeds with exit code `0`.
   - `tests/test_seamless_world.c` compiles and passes 100% of assertions.
   - `patch_originals` check passes with zero drift errors.
2. **Visual Verification Gate (Driftveil Drawbridge)**:
   - Automated `EIDOS_WINDOW_HIDDEN=1` + `EIDOS_DEBUG_WARP` + `EIDOS_UI_SCRIPT` + `EIDOS_GL_DUMP` captures frames walking continuously from Driftveil City (`Zone 96`) → onto Driftveil Drawbridge (`Zone 253`) → off into Route 5 (`Zone 329`).
   - Visual inspection via `read_file` confirms:
     - Zero fade-to-black, zero teleport snap, zero missing terrain or fake backdrop overlap, correct player/NPC depth testing, and smooth 60fps performance.
