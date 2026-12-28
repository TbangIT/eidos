/*
 * sdk/world_collision.h -- Seamless overworld portal seam corridor collision
 * patcher (WS-3A).
 *
 * Patches DS map-edge collision tiles along enabled WorldPortal seams so the
 * player can walk smoothly across region boundaries without hitting unwalkable
 * DS backdrop lips or out-of-grid boundaries.
 */

#ifndef EIDOS_SDK_WORLD_COLLISION_H
#define EIDOS_SDK_WORLD_COLLISION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WorldSeamTile {
    uint16_t zone_id;
    int16_t  tile_x;
    int16_t  tile_z;
    float    height_y;         /* Map units (converted to fx32 * 4096) */
    uint32_t attr;             /* Walkable MapAttr flags (0 = normal ground) */
} WorldSeamTile;

/* Returns 1 and fills out_height_fx / out_attr if (zone_id, tile_x, tile_z)
 * is a patched walkable seam corridor tile (either from the explicit per-tile
 * override table or generated from an enabled WorldPortal in world_graph). */
int  world_collision_query_seam(uint16_t zone_id, int tile_x, int tile_z,
                                int *out_height_fx, uint32_t *out_attr);

/* Convenience wrapper taking DS fx32 world coordinates (1 tile = 0x10000 fx32).
 * Returns 1 if (zone_id, pos_x_fx, pos_z_fx) falls on a patched seam tile. */
int  world_collision_query_pos(uint16_t zone_id, int pos_x_fx, int pos_z_fx,
                               int *out_height_fx, uint32_t *out_attr);

/* Extensible per-tile override table for 3D sloped/elevated bridge approaches
 * (e.g. Skyarrow, Village, Tubeline, Marvelous bridges) and unit tests.
 * Returns 1 on success, 0 if the override table is full or tile is NULL. */
int  world_collision_add_override(const WorldSeamTile *tile);
void world_collision_clear_overrides(void);

#ifdef __cplusplus
}
#endif

#endif /* EIDOS_SDK_WORLD_COLLISION_H */
