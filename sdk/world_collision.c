/*
 * sdk/world_collision.c -- Seamless overworld portal seam corridor collision
 * patcher (WS-3A).
 */

#include "world_collision.h"
#include "world_graph.h"

#include <stddef.h>

#define WORLD_SEAM_MAX_OVERRIDES 128
#define WORLD_SEAM_APPROACH_BACK 1   /* 1 tile before seam inside src_zone */
#define WORLD_SEAM_APPROACH_FWD  2   /* 2 tiles past seam across boundary */
#define WORLD_ATTR_NORMAL_GROUND 0u  /* MAP_ATTR_IsPresent(0)==1, IsBlocked(0)==0 */

/* Static built-in per-tile overrides for sloped/elevated 3D bridge approaches.
 * Extend this table as Skyarrow/Village/Tubeline/Marvelous bridges are enabled. */
static const WorldSeamTile k_static_overrides[] = {
    /* Sentinel entry (zone_id == 0xFFFF is ignored) so array is valid C99. */
    { 0xFFFFu, 0, 0, 0.0f, WORLD_ATTR_NORMAL_GROUND }
};

#define STATIC_OVERRIDE_COUNT \
    ((int)(sizeof(k_static_overrides) / sizeof(k_static_overrides[0])))

static WorldSeamTile g_dynamic_overrides[WORLD_SEAM_MAX_OVERRIDES];
static int g_dynamic_override_count = 0;

static int float_to_fx32(float v)
{
    return (int)(v >= 0.0f ? (v * 4096.0f + 0.5f) : (v * 4096.0f - 0.5f));
}

static int fx32_to_tile(int pos_fx)
{
    return pos_fx >= 0 ? (pos_fx / 0x10000) : -((-pos_fx + 0xFFFF) / 0x10000);
}

/* DS ConnectData facing dir: 1=N (-Z), 2=S (+Z), 3=E (+X), 4=W (-X). */
static void dir_to_step(uint8_t dir, int *dx, int *dz)
{
    switch (dir) {
    case 1: *dx =  0; *dz = -1; break;
    case 2: *dx =  0; *dz =  1; break;
    case 3: *dx =  1; *dz =  0; break;
    case 4: *dx = -1; *dz =  0; break;
    default: *dx = 0; *dz =  0; break;
    }
}

int world_collision_add_override(const WorldSeamTile *tile)
{
    int i;
    if (tile == NULL) {
        return 0;
    }
    for (i = 0; i < g_dynamic_override_count; i++) {
        if (g_dynamic_overrides[i].zone_id == tile->zone_id &&
            g_dynamic_overrides[i].tile_x == tile->tile_x &&
            g_dynamic_overrides[i].tile_z == tile->tile_z) {
            g_dynamic_overrides[i] = *tile;
            return 1;
        }
    }
    if (g_dynamic_override_count >= WORLD_SEAM_MAX_OVERRIDES) {
        return 0;
    }
    g_dynamic_overrides[g_dynamic_override_count++] = *tile;
    return 1;
}

void world_collision_clear_overrides(void)
{
    g_dynamic_override_count = 0;
}

int world_collision_query_seam(uint16_t zone_id, int tile_x, int tile_z,
                               int *out_height_fx, uint32_t *out_attr)
{
    int i;
    int count;

    if (!world_graph_enabled()) {
        return 0;
    }

    /* 1. Dynamic per-tile overrides (highest priority). */
    for (i = 0; i < g_dynamic_override_count; i++) {
        const WorldSeamTile *t = &g_dynamic_overrides[i];
        if (t->zone_id == zone_id &&
            (int)t->tile_x == tile_x &&
            (int)t->tile_z == tile_z) {
            if (out_height_fx != NULL) {
                *out_height_fx = float_to_fx32(t->height_y);
            }
            if (out_attr != NULL) {
                *out_attr = t->attr;
            }
            return 1;
        }
    }

    /* 2. Static per-tile overrides for 3D sloped/elevated approaches. */
    for (i = 0; i < STATIC_OVERRIDE_COUNT; i++) {
        const WorldSeamTile *t = &k_static_overrides[i];
        if (t->zone_id == 0xFFFFu) {
            continue;
        }
        if (t->zone_id == zone_id &&
            (int)t->tile_x == tile_x &&
            (int)t->tile_z == tile_z) {
            if (out_height_fx != NULL) {
                *out_height_fx = float_to_fx32(t->height_y);
            }
            if (out_attr != NULL) {
                *out_attr = t->attr;
            }
            return 1;
        }
    }

    /* 3. Procedural walkable seam corridor for every enabled WorldPortal. */
    count = world_graph_portal_count();
    for (i = 0; i < count; i++) {
        const WorldPortal *p = world_graph_portal_at(i);
        int sx, sz, dx, dz;
        int min_x, max_x, min_z, max_z;
        int step;

        if (p == NULL || (p->flags & WP_FLAG_ENABLED) == 0u) {
            continue;
        }
        if (p->src_zone != zone_id) {
            continue;
        }

        sx = p->src_size_x > 0 ? (int)p->src_size_x : 1;
        sz = p->src_size_z > 0 ? (int)p->src_size_z : 1;
        dir_to_step(p->src_dir, &dx, &dz);

        /* Clamp perpendicular corridor width to min(src_size, dst_size) so
         * asymmetric portals (e.g. Nimbasa 5-wide -> Ferris Wheel 4-wide)
         * never unblock a row that leads into a solid wall/hedge. */
        if (dx != 0 && p->dst_size_z > 0 && (int)p->dst_size_z < sz) {
            sz = (int)p->dst_size_z;
        }
        if (dz != 0 && p->dst_size_x > 0 && (int)p->dst_size_x < sx) {
            sx = (int)p->dst_size_x;
        }

        min_x = (int)p->src_tile_x;
        max_x = min_x + sx - 1;
        min_z = (int)p->src_tile_z;
        max_z = min_z + sz - 1;

        /* Unblock the full seam corridor (-1..+2 tiles along src_dir) so the
         * player physically walks 1 tile at a time across the boundary until
         * reaching the exact coordinate-rebase tile (step == +2, which maps
         * 1:1 with 0px displacement onto dst_zone's first walkable tile). */
        for (step = -WORLD_SEAM_APPROACH_BACK; step <= WORLD_SEAM_APPROACH_FWD; step++) {
            int cx0 = min_x + step * dx;
            int cx1 = max_x + step * dx;
            int cz0 = min_z + step * dz;
            int cz1 = max_z + step * dz;

            if (tile_x >= cx0 && tile_x <= cx1 &&
                tile_z >= cz0 && tile_z <= cz1) {
                if (out_height_fx != NULL && p->offset_y != 0.0f) {
                    float height_y = 0.0f;
                    if (step > 0) {
                        float t = (float)step / (float)WORLD_SEAM_APPROACH_FWD;
                        height_y = p->offset_y * t;
                    }
                    *out_height_fx = float_to_fx32(height_y);
                }
                if (out_attr != NULL) {
                    *out_attr = WORLD_ATTR_NORMAL_GROUND;
                }
                return 1;
            }
        }
    }

    return 0;
}

int world_collision_query_pos(uint16_t zone_id, int pos_x_fx, int pos_z_fx,
                              int *out_height_fx, uint32_t *out_attr)
{
    return world_collision_query_seam(zone_id,
                                      fx32_to_tile(pos_x_fx),
                                      fx32_to_tile(pos_z_fx),
                                      out_height_fx,
                                      out_attr);
}
