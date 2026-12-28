/*
 * sdk/world_portal.c -- Zero-frame seamless region portal handoff & GPU world
 * sync bridge (WS-3A).
 *
 * All aletheia symbols are declared weak so this translation unit compiles and
 * links cleanly both inside eidos_boot (wasm32) and in standalone host tests.
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "world_portal.h"
#include "world_graph.h"
#include "seamless_world.h"

#include <stddef.h>
#include <stdint.h>

#define WP_WEAK __attribute__((weak))
#define WP_TILE_FX 0x10000 /* 16 map units * 4096 fx32/unit */
#define WP_HALF_TILE_FX 0x8000

typedef struct WpVecFx32 {
    int32_t x;
    int32_t y;
    int32_t z;
} WpVecFx32;

typedef struct WpClockTime {
    uint32_t hour;
    uint32_t minute;
    uint32_t second;
} WpClockTime;

/* Matches FieldMapMapperParam in aletheia/src/game/ov021/fieldmap_types.h */
typedef struct WpMapperParam {
    uint32_t typeParam[5];
    uint16_t matrixWidth;
    uint16_t matrixHeight;
    uint32_t matrixCount;
    void    *matrixGrid;
    uint32_t enabled;
    uint32_t blockLoadMax;
    uint32_t texSetId;
    uint32_t itaAnimeId;
    uint32_t itpAnimeId;
    uint32_t typeParamTail[2];
} WpMapperParam;

/* --- Weak aletheia arm9 symbols --- */
extern void    *GAMESYSTEM_GetGameData(void *gameSystem) WP_WEAK;
extern void    *GAME_DATA_GetFieldWork(void *gameData) WP_WEAK;
extern uint8_t  GAME_DATA_GetSeason(const void *gameData) WP_WEAK;
extern int      GAME_DATA_IsSaving(const void *gameData) WP_WEAK;
extern uint32_t ZONEDATA_GetMatrixId(uint32_t zoneId) WP_WEAK;
extern void     GF_STANDARD_GetCachedTime(WpClockTime *t) WP_WEAK;

extern void G3D_CAMERA_GetEye(void *g3dCam, WpVecFx32 *out) WP_WEAK;
extern void G3D_CAMERA_GetCamTarget(void *g3dCam, WpVecFx32 *out) WP_WEAK;
extern void G3D_CAMERA_GetCamUp(void *g3dCam, WpVecFx32 *out) WP_WEAK;
extern void G3D_CAMERA_GetNearClipAlt(void *g3dCam, uint32_t *out) WP_WEAK;
extern void G3D_CAMERA_GetFovyCos(void *g3dCam, uint32_t *out) WP_WEAK;
extern void G3D_CAMERA_GetNear(void *g3dCam, uint32_t *out) WP_WEAK;

/* --- Weak aletheia ov010 symbols --- */
extern int   ov010_MAP_MATRIX_Load(void *matrix, int matrixId, uint16_t zoneId, int heapId) WP_WEAK;
extern void  ov010_MAP_MATRIX_ApplyReplace(void *matrix, void *gameSystem, int heapId) WP_WEAK;
extern void *ov010_FLDMMDL_SysSearchPlayer(void *mmdlSys) WP_WEAK;
extern void  ov010_FLDMMDL_GetPos(const void *mmdl, WpVecFx32 *out) WP_WEAK;

/* --- Weak aletheia ov021 symbols --- */
extern uint16_t ov021_FIELDMAP_GetZoneId(void *fieldMap) WP_WEAK;
extern uint16_t ov021_FIELDMAP_GetHeapId(void *fieldMap) WP_WEAK;
extern void    *ov021_FIELDMAP_GetGameSystem(void *fieldMap) WP_WEAK;
extern void    *ov021_FIELDMAP_GetAreaData(void *fieldMap) WP_WEAK;
extern void    *ov021_FIELDMAP_GetCamera(void *fieldMap) WP_WEAK;
extern void    *ov021_FIELDMAP_GetG3dMapper(void *fieldMap) WP_WEAK;
extern void    *ov021_FIELDMAP_GetFieldPlayer(void *fieldMap) WP_WEAK;
extern void    *ov021_FIELDMAP_GetMmdlSys(void *fieldMap) WP_WEAK;
extern void     ov021_FIELDMAP_SetupMapperParam(int zoneId, void *areaData,
                                                WpMapperParam *param, void *mapMatrix) WP_WEAK;
extern int      ov021_FIELDMAP_CheckPlayerMoved(void *fieldMap) WP_WEAK;
extern void     ov021_FIELDMAP_ChangeZone(void *fieldMap) WP_WEAK;

extern void  ov021_FIELD_PLAYER_GetPos(void *player, WpVecFx32 *out) WP_WEAK;
extern void  ov021_FIELD_PLAYER_SetPos(void *player, WpVecFx32 *pos) WP_WEAK;
extern void  ov021_FIELD_PLAYER_SaveToPlayerWork(void *player) WP_WEAK;

extern void *ov021_FIELD_CAMERA_GetG3dCamera(void *camera) WP_WEAK;
extern void  ov021_FIELD_CAMERA_GetTargetRaw(void *camera, WpVecFx32 *out) WP_WEAK;
extern void  ov021_FIELD_CAMERA_SetTarget(void *camera, const WpVecFx32 *target) WP_WEAK;
extern void  ov021_FIELD_CAMERA_GetEyeRaw(void *camera, WpVecFx32 *out) WP_WEAK;
extern void  ov021_FIELD_CAMERA_SetEyeRaw(void *camera, const WpVecFx32 *eye) WP_WEAK;
extern void  ov021_FIELD_CAMERA_RestartDelay(void *camera) WP_WEAK;
extern void  ov021_FIELD_CAMERA_SolveTrackMode(void *camera) WP_WEAK;
extern void  ov021_FIELD_CAMERA_ApplyToG3d(void *camera) WP_WEAK;
extern void  ov021_FIELD_CAMERA_SetAreasEnabled(void *camera, int enabled) WP_WEAK;
extern const WpVecFx32 *ov021_FIELD_CAMERA_GetTraceTarget(void *camera) WP_WEAK;

extern void  ov021_FIELD_G3D_MAPPER_ReleaseBlocks(void *mapper) WP_WEAK;
extern void  ov021_FIELD_G3D_MAPPER_Setup(void *mapper, const WpMapperParam *setup,
                                          const uint8_t *tintTable) WP_WEAK;
extern void  ov021_FIELD_G3D_MAPPER_SetFocusPos(void *mapper, const WpVecFx32 *pos) WP_WEAK;
extern void  ov021_FIELD_G3D_MAPPER_UpdateBlocking(void *mapper) WP_WEAK;

/* --- Weak engine/world symbols (allows standalone unit tests without GPU) --- */
extern int  seamless_world_update(uint16_t active_zone, uint16_t active_matrix,
                                  float player_x, float player_y, float player_z,
                                  int season, int hour, int minute) WP_WEAK;
extern void seamless_world_submit(const SeamlessWorldCamera *cam) WP_WEAK;
extern void seamless_world_clear_pending(void) WP_WEAK;
extern void eidos_zone_people_shift_all(void *sys, int dx_tiles, int dy_fx, int dz_tiles) WP_WEAK;
extern void eidos_field_camera_cut(void) WP_WEAK;
extern void eidos_field_moves_forget(void) WP_WEAK;

/* --- Cooldown & crossing state --- */
static int      g_is_crossing = 0;
static int      g_has_cooldown = 0;
static uint16_t g_last_cross_zone = 0;
static int      g_last_cross_tile_x = 0;
static int      g_last_cross_tile_z = 0;

static int32_t float_to_fx32(float v)
{
    return (int32_t)(v >= 0.0f ? (v * 4096.0f + 0.5f) : (v * 4096.0f - 0.5f));
}

static int fx32_to_tile(int32_t pos_fx)
{
    return pos_fx >= 0 ? (int)(pos_fx / WP_TILE_FX)
                       : -(int)((-pos_fx + (WP_TILE_FX - 1)) / WP_TILE_FX);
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

int world_portal_is_crossing(void)
{
    return g_is_crossing;
}

void world_portal_reset_cooldown(void)
{
    g_has_cooldown = 0;
    g_last_cross_zone = 0;
    g_last_cross_tile_x = 0;
    g_last_cross_tile_z = 0;
}

int world_portal_should_intercept(uint16_t src_zone, uint16_t connect_id)
{
    if (!world_graph_enabled()) {
        return 0;
    }
    return world_graph_find_connect(src_zone, connect_id) != NULL ? 1 : 0;
}

int world_portal_try_cross(void *field_map, uint16_t src_zone, uint16_t connect_id,
                           int *player_x_fx, int *player_y_fx, int *player_z_fx)
{
    const WorldPortal *p;
    int32_t off_x_fx, off_y_fx, off_z_fx;
    int32_t src_x, src_y, src_z;
    int32_t dst_x, dst_y, dst_z;
    int src_tile_x, src_tile_z;
    int dst_tile_x, dst_tile_z;
    int in_dx, in_dz;
    int dst_sx, dst_sz;
    WpVecFx32 dst_pos;

    if (player_x_fx == NULL || player_y_fx == NULL || player_z_fx == NULL) {
        return 0;
    }
    if (!world_graph_enabled()) {
        return 0;
    }

    p = world_graph_find_connect(src_zone, connect_id);
    if (p == NULL) {
        return 0;
    }

    src_x = (int32_t)*player_x_fx;
    src_y = (int32_t)*player_y_fx;
    src_z = (int32_t)*player_z_fx;
    src_tile_x = fx32_to_tile(src_x);
    src_tile_z = fx32_to_tile(src_z);

    /* 1-step cooldown: suppress immediate re-trigger on the exact landing tile. */
    if (g_has_cooldown &&
        g_last_cross_zone == src_zone &&
        g_last_cross_tile_x == src_tile_x &&
        g_last_cross_tile_z == src_tile_z) {
        return 0;
    }

    /* Transform src -> dst local space: dst = src - offset. */
    off_x_fx = float_to_fx32(p->offset_x);
    off_y_fx = float_to_fx32(p->offset_y);
    off_z_fx = float_to_fx32(p->offset_z);

    dst_x = src_x - off_x_fx;
    dst_y = src_y - off_y_fx;
    dst_z = src_z - off_z_fx;

    /* Nudge 1 tile into dst_zone (opposite of dst_dir) so an edge-aligned
     * seam lands cleanly inside dst_zone's entry tile rather than 1 tile
     * outside its grid or re-triggering the reverse seam. */
    dir_to_step(p->dst_dir, &in_dx, &in_dz);
    in_dx = -in_dx;
    in_dz = -in_dz;
    dst_x += (int32_t)(in_dx * WP_TILE_FX);
    dst_z += (int32_t)(in_dz * WP_TILE_FX);

    /* Clamp perpendicular axis into dst portal span only when asymmetric widths
     * would otherwise place the player off the destination road. */
    dst_sx = p->dst_size_x > 0 ? (int)p->dst_size_x : 1;
    dst_sz = p->dst_size_z > 0 ? (int)p->dst_size_z : 1;
    if (in_dx != 0) {
        int32_t min_z_fx = (int32_t)p->dst_tile_z * WP_TILE_FX;
        int32_t max_z_fx = ((int32_t)p->dst_tile_z + dst_sz) * WP_TILE_FX;
        if (dst_z < min_z_fx) {
            dst_z = min_z_fx + WP_HALF_TILE_FX;
        } else if (dst_z >= max_z_fx) {
            dst_z = max_z_fx - WP_HALF_TILE_FX;
        }
    } else if (in_dz != 0) {
        int32_t min_x_fx = (int32_t)p->dst_tile_x * WP_TILE_FX;
        int32_t max_x_fx = ((int32_t)p->dst_tile_x + dst_sx) * WP_TILE_FX;
        if (dst_x < min_x_fx) {
            dst_x = min_x_fx + WP_HALF_TILE_FX;
        } else if (dst_x >= max_x_fx) {
            dst_x = max_x_fx - WP_HALF_TILE_FX;
        }
    }

    /* If landing tile is still inside the destination connect box (e.g. a
     * blocked exitType==4 reverse-connect wall), advance 1 more tile inward
     * so the player lands on the first walkable tile of dst_zone. */
    dst_tile_x = fx32_to_tile(dst_x);
    dst_tile_z = fx32_to_tile(dst_z);
    if (dst_tile_x >= (int)p->dst_tile_x &&
        dst_tile_x < (int)p->dst_tile_x + dst_sx &&
        dst_tile_z >= (int)p->dst_tile_z &&
        dst_tile_z < (int)p->dst_tile_z + dst_sz) {
        dst_x += (int32_t)(in_dx * WP_TILE_FX);
        dst_z += (int32_t)(in_dz * WP_TILE_FX);
        dst_tile_x = fx32_to_tile(dst_x);
        dst_tile_z = fx32_to_tile(dst_z);
    }

    *player_x_fx = (int)dst_x;
    *player_y_fx = (int)dst_y;
    *player_z_fx = (int)dst_z;

    dst_pos.x = dst_x;
    dst_pos.y = dst_y;
    dst_pos.z = dst_z;

    g_is_crossing = 1;

    /* Record 1-step cooldown on the destination landing tile. */
    g_has_cooldown = 1;
    g_last_cross_zone = p->dst_zone;
    g_last_cross_tile_x = dst_tile_x;
    g_last_cross_tile_z = dst_tile_z;

    if (field_map != NULL) {
        void *gs = ov021_FIELDMAP_GetGameSystem != NULL
                   ? ov021_FIELDMAP_GetGameSystem(field_map) : NULL;
        void *gd = (gs != NULL && GAMESYSTEM_GetGameData != NULL)
                   ? GAMESYSTEM_GetGameData(gs) : NULL;
        void *map_matrix = (gd != NULL && GAME_DATA_GetFieldWork != NULL)
                           ? GAME_DATA_GetFieldWork(gd) : NULL;
        void *mapper = ov021_FIELDMAP_GetG3dMapper != NULL
                       ? ov021_FIELDMAP_GetG3dMapper(field_map) : NULL;
        void *player = ov021_FIELDMAP_GetFieldPlayer != NULL
                       ? ov021_FIELDMAP_GetFieldPlayer(field_map) : NULL;
        void *camera = ov021_FIELDMAP_GetCamera != NULL
                       ? ov021_FIELDMAP_GetCamera(field_map) : NULL;
        uint16_t heap_id = ov021_FIELDMAP_GetHeapId != NULL
                           ? ov021_FIELDMAP_GetHeapId(field_map) : 0x15u;

        /* 1. Reload MapMatrix & re-sync FieldG3dMapper when matrix changes. */
        if (p->dst_matrix != p->src_matrix && map_matrix != NULL) {
            if (ov010_MAP_MATRIX_Load != NULL) {
                ov010_MAP_MATRIX_Load(map_matrix, (int)p->dst_matrix,
                                      p->dst_zone, (int)heap_id);
            }
            if (ov010_MAP_MATRIX_ApplyReplace != NULL && gs != NULL) {
                ov010_MAP_MATRIX_ApplyReplace(map_matrix, gs, (int)heap_id);
            }
            if (mapper != NULL &&
                ov021_FIELD_G3D_MAPPER_ReleaseBlocks != NULL &&
                ov021_FIELDMAP_SetupMapperParam != NULL &&
                ov021_FIELD_G3D_MAPPER_Setup != NULL &&
                ov021_FIELDMAP_GetAreaData != NULL) {
                WpMapperParam mparam;
                void *area_data = ov021_FIELDMAP_GetAreaData(field_map);
                ov021_FIELD_G3D_MAPPER_ReleaseBlocks(mapper);
                ov021_FIELDMAP_SetupMapperParam((int)p->dst_zone, area_data,
                                                &mparam, map_matrix);
                ov021_FIELD_G3D_MAPPER_Setup(mapper, &mparam, NULL);
            }
        }

        /* 2. Move player to destination local coordinates and sync PlayerWork. */
        if (player != NULL) {
            if (ov021_FIELD_PLAYER_SetPos != NULL) {
                ov021_FIELD_PLAYER_SetPos(player, &dst_pos);
            }
            if (ov021_FIELD_PLAYER_SaveToPlayerWork != NULL) {
                ov021_FIELD_PLAYER_SaveToPlayerWork(player);
            }
        }

        /* 3. Re-sync FieldG3dMapper focus & collision blocks synchronously. */
        if (mapper != NULL) {
            if (ov021_FIELD_G3D_MAPPER_SetFocusPos != NULL) {
                ov021_FIELD_G3D_MAPPER_SetFocusPos(mapper, &dst_pos);
            }
            if (ov021_FIELD_G3D_MAPPER_UpdateBlocking != NULL) {
                ov021_FIELD_G3D_MAPPER_UpdateBlocking(mapper);
            }
        }

        /* 4. Shift FieldCamera by (-offset) and reset delay ring so there is
         *    zero camera jump on the transition frame. */
        if (camera != NULL) {
            if (ov021_FIELD_CAMERA_GetTargetRaw != NULL &&
                ov021_FIELD_CAMERA_SetTarget != NULL) {
                WpVecFx32 tgt;
                ov021_FIELD_CAMERA_GetTargetRaw(camera, &tgt);
                tgt.x -= off_x_fx;
                tgt.y -= off_y_fx;
                tgt.z -= off_z_fx;
                ov021_FIELD_CAMERA_SetTarget(camera, &tgt);
            }
            if (ov021_FIELD_CAMERA_GetEyeRaw != NULL &&
                ov021_FIELD_CAMERA_SetEyeRaw != NULL) {
                WpVecFx32 eye;
                ov021_FIELD_CAMERA_GetEyeRaw(camera, &eye);
                eye.x -= off_x_fx;
                eye.y -= off_y_fx;
                eye.z -= off_z_fx;
                ov021_FIELD_CAMERA_SetEyeRaw(camera, &eye);
            }
            if (ov021_FIELD_CAMERA_RestartDelay != NULL) {
                ov021_FIELD_CAMERA_RestartDelay(camera);
            }
            if (ov021_FIELD_CAMERA_SolveTrackMode != NULL) {
                ov021_FIELD_CAMERA_SolveTrackMode(camera);
            }
            if (ov021_FIELD_CAMERA_ApplyToG3d != NULL) {
                ov021_FIELD_CAMERA_ApplyToG3d(camera);
            }
        }

        /* 5. Shift existing NPCs into destination coordinate frame before
         *    FIELDMAP_ChangeZone so neighbor NPCs never pop out or jump. */
        if (eidos_zone_people_shift_all != NULL && ov021_FIELDMAP_GetMmdlSys != NULL) {
            void *mmdl_sys = ov021_FIELDMAP_GetMmdlSys(field_map);
            if (mmdl_sys != NULL) {
                int off_tx = (int)(p->offset_x >= 0.0f ? (p->offset_x / 16.0f + 0.5f) : (p->offset_x / 16.0f - 0.5f));
                int off_tz = (int)(p->offset_z >= 0.0f ? (p->offset_z / 16.0f + 0.5f) : (p->offset_z / 16.0f - 0.5f));
                eidos_zone_people_shift_all(mmdl_sys, -off_tx, -off_y_fx, -off_tz);
            }
        }

        /* 6. Update FieldMap.location.pos and perform zero-fade zone handoff
         *    (loads dst EventData/NPCs, updates zoneId, BGM, fog, weather,
         *    camera areas, scene areas, place name, and zone-change script). */
        if (ov021_FIELDMAP_CheckPlayerMoved != NULL) {
            ov021_FIELDMAP_CheckPlayerMoved(field_map);
        }
        if (ov021_FIELDMAP_ChangeZone != NULL) {
            ov021_FIELDMAP_ChangeZone(field_map);
        }
    }

    g_is_crossing = 0;
    return 1;
}

int world_portal_check_step_rebase(void *field_map)
{
    uint16_t zone_id;
    WpVecFx32 ppos = { 0, 0, 0 };
    int tile_x, tile_z;
    int count, i;

    if (field_map == NULL || !world_graph_enabled() || g_is_crossing) {
        return 0;
    }
    /* Only rebase at the start of a fresh SeqUpdate tick (halfFrame == 0),
     * never before SeqUpdateTop (halfFrame == 1) which finishes DrawEnd of
     * the previous tick without running FLDMMDL_UpdateSysProc (eliminates
     * the 1-frame NPC/player billboard blink on zone rebase). */
    if (((const uint8_t *)field_map)[0x0C9] != 0u) {
        return 0;
    }
    /* Never interfere with FieldMap / MapMatrix / Camera while a save is active. */
    if (GAME_DATA_IsSaving != NULL && ov021_FIELDMAP_GetGameSystem != NULL && GAMESYSTEM_GetGameData != NULL) {
        void *gs_chk = ov021_FIELDMAP_GetGameSystem(field_map);
        void *gd_chk = gs_chk != NULL ? GAMESYSTEM_GetGameData(gs_chk) : NULL;
        if (gd_chk != NULL && GAME_DATA_IsSaving(gd_chk) != 0) {
            return 0;
        }
    }
    if (ov021_FIELDMAP_GetZoneId == NULL) {
        return 0;
    }

    zone_id = ov021_FIELDMAP_GetZoneId(field_map);
    if (!world_graph_zone_is_seamless(zone_id)) {
        if (seamless_world_clear_pending != NULL) {
            seamless_world_clear_pending();
        }
        return 0;
    }

    if (ov021_FIELDMAP_GetMmdlSys != NULL &&
        ov010_FLDMMDL_SysSearchPlayer != NULL &&
        ov010_FLDMMDL_GetPos != NULL) {
        void *mmdl_sys = ov021_FIELDMAP_GetMmdlSys(field_map);
        void *me = mmdl_sys != NULL ? ov010_FLDMMDL_SysSearchPlayer(mmdl_sys) : NULL;
        if (me == NULL) {
            return 0;
        }
        ov010_FLDMMDL_GetPos(me, &ppos);
    } else {
        return 0;
    }

    tile_x = fx32_to_tile(ppos.x);
    tile_z = fx32_to_tile(ppos.z);

    /* Suppress DS edge-clamping CameraArea only on overworld (matrix 0)
     * approach zones within 6 tiles of an enabled seamless portal. Never
     * disable CameraArea on bridge matrices (e.g. Z253) whose native bridge
     * CameraArea sets a distinct vertical offset/pitch. */
    if (ov021_FIELDMAP_GetCamera != NULL && ov021_FIELD_CAMERA_SetAreasEnabled != NULL) {
        uint16_t cur_mat = ZONEDATA_GetMatrixId != NULL ? (uint16_t)ZONEDATA_GetMatrixId(zone_id) : 0u;
        if (cur_mat == 0u) {
            void *cam = ov021_FIELDMAP_GetCamera(field_map);
            if (cam != NULL) {
                int near_portal = 0;
                count = world_graph_portal_count();
                for (i = 0; i < count; i++) {
                    const WorldPortal *p = world_graph_portal_at(i);
                    int sx, sz, d_x, d_z;
                    if (p == NULL || (p->flags & WP_FLAG_ENABLED) == 0u || p->src_zone != zone_id) {
                        continue;
                    }
                    sx = p->src_size_x > 0 ? (int)p->src_size_x : 1;
                    sz = p->src_size_z > 0 ? (int)p->src_size_z : 1;
                    d_x = tile_x < (int)p->src_tile_x ? ((int)p->src_tile_x - tile_x)
                        : (tile_x >= (int)p->src_tile_x + sx ? (tile_x - ((int)p->src_tile_x + sx - 1)) : 0);
                    d_z = tile_z < (int)p->src_tile_z ? ((int)p->src_tile_z - tile_z)
                        : (tile_z >= (int)p->src_tile_z + sz ? (tile_z - ((int)p->src_tile_z + sz - 1)) : 0);
                    if (d_x <= 6 && d_z <= 6) {
                        near_portal = 1;
                        break;
                    }
                }
                ov021_FIELD_CAMERA_SetAreasEnabled(cam, near_portal ? 0 : 1);
            }
        }
    }

    /* Wait until the player has finished their 1-tile walk step and stands
     * cleanly on a tile center (0x8000) so we never interrupt mid-stride. */
    if ((ppos.x & 0xFFFF) != WP_HALF_TILE_FX || (ppos.z & 0xFFFF) != WP_HALF_TILE_FX) {
        return 0;
    }

    count = world_graph_portal_count();
    for (i = 0; i < count; i++) {
        const WorldPortal *p = world_graph_portal_at(i);
        int dx = 0, dz = 0;
        int sx, sz;
        int crossed = 0;

        if (p == NULL || (p->flags & WP_FLAG_ENABLED) == 0u || p->src_zone != zone_id) {
            continue;
        }
        dir_to_step(p->src_dir, &dx, &dz);
        sx = p->src_size_x > 0 ? (int)p->src_size_x : 1;
        sz = p->src_size_z > 0 ? (int)p->src_size_z : 1;

        /* Rebase at step == +2 past src_tile along src_dir: this maps 1:1 with
         * 0.0px world displacement onto dst_zone's first walkable tile. */
        if (dx > 0) {
            crossed = (tile_x >= (int)p->src_tile_x + 2 &&
                       tile_z >= (int)p->src_tile_z - 2 &&
                       tile_z <= (int)p->src_tile_z + sz + 1);
        } else if (dx < 0) {
            crossed = (tile_x <= (int)p->src_tile_x - 2 &&
                       tile_z >= (int)p->src_tile_z - 2 &&
                       tile_z <= (int)p->src_tile_z + sz + 1);
        } else if (dz > 0) {
            crossed = (tile_z >= (int)p->src_tile_z + 2 &&
                       tile_x >= (int)p->src_tile_x - 2 &&
                       tile_x <= (int)p->src_tile_x + sx + 1);
        } else if (dz < 0) {
            crossed = (tile_z <= (int)p->src_tile_z - 2 &&
                       tile_x >= (int)p->src_tile_x - 2 &&
                       tile_x <= (int)p->src_tile_x + sx + 1);
        }

        if (crossed) {
            int32_t off_x_fx = float_to_fx32(p->offset_x);
            int32_t off_y_fx = float_to_fx32(p->offset_y);
            int32_t off_z_fx = float_to_fx32(p->offset_z);
            WpVecFx32 dst_pos;
            void *gs = ov021_FIELDMAP_GetGameSystem != NULL ? ov021_FIELDMAP_GetGameSystem(field_map) : NULL;
            void *gd = (gs != NULL && GAMESYSTEM_GetGameData != NULL) ? GAMESYSTEM_GetGameData(gs) : NULL;
            void *map_matrix = (gd != NULL && GAME_DATA_GetFieldWork != NULL) ? GAME_DATA_GetFieldWork(gd) : NULL;
            void *mapper = ov021_FIELDMAP_GetG3dMapper != NULL ? ov021_FIELDMAP_GetG3dMapper(field_map) : NULL;
            void *player = ov021_FIELDMAP_GetFieldPlayer != NULL ? ov021_FIELDMAP_GetFieldPlayer(field_map) : NULL;
            void *camera = ov021_FIELDMAP_GetCamera != NULL ? ov021_FIELDMAP_GetCamera(field_map) : NULL;
            uint16_t heap_id = ov021_FIELDMAP_GetHeapId != NULL ? ov021_FIELDMAP_GetHeapId(field_map) : 0x15u;

            /* Exact 0.0px world-space coordinate rebase (clamp perpendicular
             * axis only if an asymmetric portal would land outside dst span). */
            dst_pos.x = ppos.x - off_x_fx;
            dst_pos.y = ppos.y - off_y_fx;
            dst_pos.z = ppos.z - off_z_fx;
            {
                int dst_sx = p->dst_size_x > 0 ? (int)p->dst_size_x : 1;
                int dst_sz = p->dst_size_z > 0 ? (int)p->dst_size_z : 1;
                if (dx != 0) {
                    int32_t min_z = (int32_t)p->dst_tile_z * WP_TILE_FX;
                    int32_t max_z = ((int32_t)p->dst_tile_z + dst_sz) * WP_TILE_FX;
                    if (dst_pos.z < min_z) dst_pos.z = min_z + WP_HALF_TILE_FX;
                    else if (dst_pos.z >= max_z) dst_pos.z = max_z - WP_HALF_TILE_FX;
                } else if (dz != 0) {
                    int32_t min_x = (int32_t)p->dst_tile_x * WP_TILE_FX;
                    int32_t max_x = ((int32_t)p->dst_tile_x + dst_sx) * WP_TILE_FX;
                    if (dst_pos.x < min_x) dst_pos.x = min_x + WP_HALF_TILE_FX;
                    else if (dst_pos.x >= max_x) dst_pos.x = max_x - WP_HALF_TILE_FX;
                }
            }

            g_is_crossing = 1;

            if (p->dst_matrix != p->src_matrix && map_matrix != NULL) {
                if (ov010_MAP_MATRIX_Load != NULL) {
                    ov010_MAP_MATRIX_Load(map_matrix, (int)p->dst_matrix, p->dst_zone, (int)heap_id);
                }
                if (ov010_MAP_MATRIX_ApplyReplace != NULL && gs != NULL) {
                    ov010_MAP_MATRIX_ApplyReplace(map_matrix, gs, (int)heap_id);
                }
                if (mapper != NULL &&
                    ov021_FIELD_G3D_MAPPER_ReleaseBlocks != NULL &&
                    ov021_FIELDMAP_SetupMapperParam != NULL &&
                    ov021_FIELD_G3D_MAPPER_Setup != NULL &&
                    ov021_FIELDMAP_GetAreaData != NULL) {
                    WpMapperParam mparam;
                    void *area_data = ov021_FIELDMAP_GetAreaData(field_map);
                    ov021_FIELD_G3D_MAPPER_ReleaseBlocks(mapper);
                    ov021_FIELDMAP_SetupMapperParam((int)p->dst_zone, area_data, &mparam, map_matrix);
                    ov021_FIELD_G3D_MAPPER_Setup(mapper, &mparam, NULL);
                }
            }

            if (player != NULL) {
                if (ov021_FIELD_PLAYER_SetPos != NULL) {
                    ov021_FIELD_PLAYER_SetPos(player, &dst_pos);
                }
                if (ov021_FIELD_PLAYER_SaveToPlayerWork != NULL) {
                    ov021_FIELD_PLAYER_SaveToPlayerWork(player);
                }
            }

            if (mapper != NULL) {
                if (ov021_FIELD_G3D_MAPPER_SetFocusPos != NULL) {
                    ov021_FIELD_G3D_MAPPER_SetFocusPos(mapper, &dst_pos);
                }
                if (ov021_FIELD_G3D_MAPPER_UpdateBlocking != NULL) {
                    ov021_FIELD_G3D_MAPPER_UpdateBlocking(mapper);
                }
            }

            if (camera != NULL) {
                /* Update FieldMap.nowPos (camera->targetSrc) BEFORE SolveTrackMode
                 * so PullTargetFromTrace reads dst_pos instead of the stale
                 * pre-rebase position (fixes the 1-frame sky/void flash). */
                if (ov021_FIELD_CAMERA_GetTraceTarget != NULL) {
                    WpVecFx32 *trace_pos = (WpVecFx32 *)ov021_FIELD_CAMERA_GetTraceTarget(camera);
                    if (trace_pos != NULL) {
                        *trace_pos = dst_pos;
                    }
                }
                if (ov021_FIELD_CAMERA_GetTargetRaw != NULL && ov021_FIELD_CAMERA_SetTarget != NULL) {
                    WpVecFx32 tgt;
                    ov021_FIELD_CAMERA_GetTargetRaw(camera, &tgt);
                    tgt.x -= off_x_fx;
                    tgt.y -= off_y_fx;
                    tgt.z -= off_z_fx;
                    ov021_FIELD_CAMERA_SetTarget(camera, &tgt);
                }
                if (ov021_FIELD_CAMERA_GetEyeRaw != NULL && ov021_FIELD_CAMERA_SetEyeRaw != NULL) {
                    WpVecFx32 eye;
                    ov021_FIELD_CAMERA_GetEyeRaw(camera, &eye);
                    eye.x -= off_x_fx;
                    eye.y -= off_y_fx;
                    eye.z -= off_z_fx;
                    ov021_FIELD_CAMERA_SetEyeRaw(camera, &eye);
                }
                if (ov021_FIELD_CAMERA_RestartDelay != NULL) {
                    ov021_FIELD_CAMERA_RestartDelay(camera);
                }
                if (ov021_FIELD_CAMERA_SolveTrackMode != NULL) {
                    ov021_FIELD_CAMERA_SolveTrackMode(camera);
                }
                if (ov021_FIELD_CAMERA_ApplyToG3d != NULL) {
                    ov021_FIELD_CAMERA_ApplyToG3d(camera);
                }
                if (eidos_field_camera_cut != NULL) {
                    eidos_field_camera_cut();
                }
            }

            if (eidos_zone_people_shift_all != NULL && ov021_FIELDMAP_GetMmdlSys != NULL) {
                void *mmdl_sys = ov021_FIELDMAP_GetMmdlSys(field_map);
                if (mmdl_sys != NULL) {
                    int off_tx = (int)(p->offset_x >= 0.0f ? (p->offset_x / 16.0f + 0.5f) : (p->offset_x / 16.0f - 0.5f));
                    int off_tz = (int)(p->offset_z >= 0.0f ? (p->offset_z / 16.0f + 0.5f) : (p->offset_z / 16.0f - 0.5f));
                    eidos_zone_people_shift_all(mmdl_sys, -off_tx, -off_y_fx, -off_tz);
                }
            }

            if (ov021_FIELDMAP_CheckPlayerMoved != NULL) {
                ov021_FIELDMAP_CheckPlayerMoved(field_map);
            }
            if (ov021_FIELDMAP_ChangeZone != NULL) {
                ov021_FIELDMAP_ChangeZone(field_map);
            }
            /* Keep FieldMap.zoneId (offset 0x0D0) consistent with location.zoneId. */
            *(uint16_t *)((uint8_t *)field_map + 0x0D0) = p->dst_zone;

            /* Clear all 60fps interpolation history (player, NPCs, rides, camera)
             * so nobody interpolates across the -offset rebase and blinks out
             * for 1 frame. */
            if (eidos_field_moves_forget != NULL) {
                eidos_field_moves_forget();
            } else if (eidos_field_camera_cut != NULL) {
                eidos_field_camera_cut();
            }

            /* Immediately re-sync GPU world origin & camera in lockstep with
             * the new zone so any draw/snapshot on this tick sees the exact
             * canonical camera (0-frame mismatch). */
            (void)world_portal_sync_gpu_world(field_map);

            g_is_crossing = 0;
            return 1;
        }
    }
    return 0;
}

int world_portal_sync_gpu_world(void *field_map)
{
    uint16_t zone_id;
    uint16_t matrix_id;
    WpVecFx32 ppos = { 0, 0, 0 };
    int season = 0;
    int hour = 12;
    int minute = 0;
    void *gs;
    void *gd;
    void *field_cam;
    void *g3d_cam;
    SeamlessWorldCamera cam;
    WpVecFx32 eye_fx = { 0, 0, 0 };
    WpVecFx32 tgt_fx = { 0, 0, 0 };
    WpVecFx32 up_fx = { 0, 4096, 0 };
    uint32_t fovy_sin_fx = 0;
    uint32_t fovy_cos_fx = 4096;
    uint32_t znear_fx = 4096;
    uint32_t aspect_fx;
    uint32_t zfar_fx;

    if (field_map == NULL || !world_graph_enabled()) {
        return 0;
    }
    if (seamless_world_update == NULL || seamless_world_submit == NULL) {
        return 0;
    }
    if (ov021_FIELDMAP_GetZoneId == NULL) {
        return 0;
    }

    zone_id = ov021_FIELDMAP_GetZoneId(field_map);
    if (!world_graph_zone_is_seamless(zone_id)) {
        if (seamless_world_clear_pending != NULL) {
            seamless_world_clear_pending();
        }
        return 0;
    }

    matrix_id = ZONEDATA_GetMatrixId != NULL
                ? (uint16_t)ZONEDATA_GetMatrixId(zone_id) : 0u;

    /* Extract player position (prefer FLDMMDL for sub-tile interpolation). */
    if (ov021_FIELDMAP_GetMmdlSys != NULL &&
        ov010_FLDMMDL_SysSearchPlayer != NULL &&
        ov010_FLDMMDL_GetPos != NULL) {
        void *mmdl_sys = ov021_FIELDMAP_GetMmdlSys(field_map);
        void *me = mmdl_sys != NULL ? ov010_FLDMMDL_SysSearchPlayer(mmdl_sys) : NULL;
        if (me != NULL) {
            ov010_FLDMMDL_GetPos(me, &ppos);
        }
    } else if (ov021_FIELDMAP_GetFieldPlayer != NULL &&
               ov021_FIELD_PLAYER_GetPos != NULL) {
        void *player = ov021_FIELDMAP_GetFieldPlayer(field_map);
        if (player != NULL) {
            ov021_FIELD_PLAYER_GetPos(player, &ppos);
        }
    }

    /* Extract season and in-game clock. */
    gs = ov021_FIELDMAP_GetGameSystem != NULL
         ? ov021_FIELDMAP_GetGameSystem(field_map) : NULL;
    gd = (gs != NULL && GAMESYSTEM_GetGameData != NULL)
         ? GAMESYSTEM_GetGameData(gs) : NULL;
    if (gd != NULL && GAME_DATA_GetSeason != NULL) {
        season = (int)GAME_DATA_GetSeason(gd);
    }
    if (GF_STANDARD_GetCachedTime != NULL) {
        WpClockTime clk;
        GF_STANDARD_GetCachedTime(&clk);
        hour = (int)clk.hour;
        minute = (int)clk.minute;
    }

    if (!seamless_world_update(zone_id, matrix_id,
                               (float)ppos.x / 4096.0f,
                               (float)ppos.y / 4096.0f,
                               (float)ppos.z / 4096.0f,
                               season, hour, minute)) {
        return 0;
    }

    /* Extract G3dCamera parameters (exact unshifted FieldMap camera). */
    field_cam = ov021_FIELDMAP_GetCamera != NULL
                ? ov021_FIELDMAP_GetCamera(field_map) : NULL;
    g3d_cam = (field_cam != NULL && ov021_FIELD_CAMERA_GetG3dCamera != NULL)
              ? ov021_FIELD_CAMERA_GetG3dCamera(field_cam) : NULL;
    if (g3d_cam == NULL) {
        return 0;
    }

    if (G3D_CAMERA_GetEye != NULL) {
        G3D_CAMERA_GetEye(g3d_cam, &eye_fx);
    }
    if (G3D_CAMERA_GetCamTarget != NULL) {
        G3D_CAMERA_GetCamTarget(g3d_cam, &tgt_fx);
    }
    if (G3D_CAMERA_GetCamUp != NULL) {
        G3D_CAMERA_GetCamUp(g3d_cam, &up_fx);
    }
    if (G3D_CAMERA_GetNearClipAlt != NULL) {
        G3D_CAMERA_GetNearClipAlt(g3d_cam, &fovy_sin_fx);
    }
    if (G3D_CAMERA_GetFovyCos != NULL) {
        G3D_CAMERA_GetFovyCos(g3d_cam, &fovy_cos_fx);
    }
    if (G3D_CAMERA_GetNear != NULL) {
        G3D_CAMERA_GetNear(g3d_cam, &znear_fx);
    }

    /* G3dCamera words [0..7] are fixed u32 fields (no pointers):
     * [3] = aspectRatio (fx32, e.g. 0x1555 = 4/3), [6] = zFar (fx32). */
    aspect_fx = ((const uint32_t *)g3d_cam)[3];
    zfar_fx   = ((const uint32_t *)g3d_cam)[6];

    cam.eye[0]    = (float)eye_fx.x / 4096.0f;
    cam.eye[1]    = (float)eye_fx.y / 4096.0f;
    cam.eye[2]    = (float)eye_fx.z / 4096.0f;
    cam.target[0] = (float)tgt_fx.x / 4096.0f;
    cam.target[1] = (float)tgt_fx.y / 4096.0f;
    cam.target[2] = (float)tgt_fx.z / 4096.0f;
    cam.up[0]     = (float)up_fx.x / 4096.0f;
    cam.up[1]     = (float)up_fx.y / 4096.0f;
    cam.up[2]     = (float)up_fx.z / 4096.0f;
    cam.fovy_sin  = (float)fovy_sin_fx / 4096.0f;
    cam.fovy_cos  = (float)fovy_cos_fx / 4096.0f;
    cam.aspect    = aspect_fx != 0u ? ((float)aspect_fx / 4096.0f) : (4.0f / 3.0f);
    cam.znear     = znear_fx != 0u  ? ((float)znear_fx / 4096.0f)  : 1.0f;
    cam.zfar      = zfar_fx != 0u   ? ((float)zfar_fx / 4096.0f)   : 4096.0f;

    seamless_world_submit(&cam);
    return 1;
}
