/*
 * sdk/world_graph.c -- Seamless overworld region portal graph and BFS
 * region placement resolver.
 */

#include "world_graph.h"

#include <stdlib.h>
#include <string.h>

static const WorldPortal k_world_portals[] = {
#include "world_graph_data.inc"
};

#define WORLD_PORTAL_COUNT ((int)(sizeof(k_world_portals) / sizeof(k_world_portals[0])))
#define WORLD_BFS_MAX_DEPTH 2

static void apply_clip_plane(WorldRegionPlacement *r, uint8_t axis, float val)
{
    switch (axis) {
    case WP_CLIP_MAX_X:
        if (!r->has_clip_max_x || val < r->clip_max_x) {
            r->has_clip_max_x = 1;
            r->clip_max_x = val;
        }
        break;
    case WP_CLIP_MIN_X:
        if (!r->has_clip_min_x || val > r->clip_min_x) {
            r->has_clip_min_x = 1;
            r->clip_min_x = val;
        }
        break;
    case WP_CLIP_MAX_Z:
        if (!r->has_clip_max_z || val < r->clip_max_z) {
            r->has_clip_max_z = 1;
            r->clip_max_z = val;
        }
        break;
    case WP_CLIP_MIN_Z:
        if (!r->has_clip_min_z || val > r->clip_min_z) {
            r->has_clip_min_z = 1;
            r->clip_min_z = val;
        }
        break;
    default:
        break;
    }
}

static int find_region_index(const WorldRegionPlacement *regions, int count,
                             uint16_t zone_id, uint16_t matrix_id)
{
    int i;
    for (i = 0; i < count; i++) {
        if (regions[i].zone_id == zone_id && regions[i].matrix_id == matrix_id) {
            return i;
        }
    }
    return -1;
}

int world_graph_enabled(void)
{
    const char *env = getenv("EIDOS_SEAMLESS_WORLD");
    if (env != NULL && strcmp(env, "0") == 0) {
        return 0;
    }
    return 1;
}

int world_graph_portal_count(void)
{
    return WORLD_PORTAL_COUNT;
}

const WorldPortal *world_graph_portal_at(int index)
{
    if (index < 0 || index >= WORLD_PORTAL_COUNT) {
        return NULL;
    }
    return &k_world_portals[index];
}

const WorldPortal *world_graph_find_connect(uint16_t src_zone, uint16_t src_connect_id)
{
    int i;
    if (!world_graph_enabled()) {
        return NULL;
    }
    for (i = 0; i < WORLD_PORTAL_COUNT; i++) {
        const WorldPortal *p = &k_world_portals[i];
        if ((p->flags & WP_FLAG_ENABLED) == 0u) {
            continue;
        }
        if (p->src_zone == src_zone && p->src_connect_id == src_connect_id) {
            return p;
        }
    }
    return NULL;
}

const WorldPortal *world_graph_find_tile(uint16_t src_zone, int tile_x, int tile_z, int dir)
{
    int i;
    if (!world_graph_enabled()) {
        return NULL;
    }
    for (i = 0; i < WORLD_PORTAL_COUNT; i++) {
        const WorldPortal *p = &k_world_portals[i];
        if ((p->flags & WP_FLAG_ENABLED) == 0u) {
            continue;
        }
        if (p->src_zone != src_zone) {
            continue;
        }
        if (dir != 0 && p->src_dir != (uint8_t)dir) {
            continue;
        }
        if (tile_x >= (int)p->src_tile_x &&
            tile_x < (int)p->src_tile_x + (int)p->src_size_x &&
            tile_z >= (int)p->src_tile_z &&
            tile_z < (int)p->src_tile_z + (int)p->src_size_z) {
            return p;
        }
    }
    return NULL;
}

int world_graph_resolve_regions(uint16_t active_zone, uint16_t active_matrix,
                                float player_x, float player_z,
                                WorldRegionPlacement *out, int max_out)
{
    int depth[WORLD_MAX_VISIBLE_REGIONS];
    int limit;
    int count;
    int q;

    (void)player_x;
    (void)player_z;

    if (out == NULL || max_out <= 0) {
        return 0;
    }

    limit = max_out < WORLD_MAX_VISIBLE_REGIONS ? max_out : WORLD_MAX_VISIBLE_REGIONS;

    memset(&out[0], 0, sizeof(out[0]));
    out[0].zone_id = active_zone;
    out[0].matrix_id = active_matrix;
    depth[0] = 0;
    count = 1;

    if (!world_graph_enabled()) {
        return count;
    }

    for (q = 0; q < count; q++) {
        int i;
        int cur_depth = depth[q];
        uint16_t cur_zone = out[q].zone_id;
        uint16_t cur_matrix = out[q].matrix_id;

        for (i = 0; i < WORLD_PORTAL_COUNT; i++) {
            const WorldPortal *p = &k_world_portals[i];
            int dst_idx;

            if ((p->flags & WP_FLAG_ENABLED) == 0u) {
                continue;
            }
            if (p->src_zone != cur_zone || p->src_matrix != cur_matrix) {
                continue;
            }

            dst_idx = find_region_index(out, count, p->dst_zone, p->dst_matrix);
            if (dst_idx >= 0) {
                apply_clip_plane(&out[q], p->src_clip_axis, p->src_clip_val);
                apply_clip_plane(&out[dst_idx], p->dst_clip_axis, p->dst_clip_val);
                continue;
            }

            if (cur_depth >= WORLD_BFS_MAX_DEPTH || count >= limit) {
                continue;
            }

            apply_clip_plane(&out[q], p->src_clip_axis, p->src_clip_val);

            memset(&out[count], 0, sizeof(out[count]));
            out[count].zone_id = p->dst_zone;
            out[count].matrix_id = p->dst_matrix;
            out[count].offset_x = out[q].offset_x + p->offset_x;
            out[count].offset_y = out[q].offset_y + p->offset_y;
            out[count].offset_z = out[q].offset_z + p->offset_z;
            apply_clip_plane(&out[count], p->dst_clip_axis, p->dst_clip_val);
            depth[count] = cur_depth + 1;
            count++;
        }
    }

    return count;
}

int world_graph_zone_is_seamless(uint16_t zone_id)
{
    int i;
    if (!world_graph_enabled()) {
        return 0;
    }
    for (i = 0; i < WORLD_PORTAL_COUNT; i++) {
        const WorldPortal *p = &k_world_portals[i];
        if ((p->flags & WP_FLAG_ENABLED) == 0u) {
            continue;
        }
        if (p->src_zone == zone_id || p->dst_zone == zone_id) {
            return 1;
        }
    }
    return 0;
}
