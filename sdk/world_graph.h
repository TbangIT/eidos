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
