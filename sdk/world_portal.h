/*
 * sdk/world_portal.h -- Zero-frame seamless region portal handoff & GPU world
 * sync bridge (WS-3A).
 */

#ifndef EIDOS_SDK_WORLD_PORTAL_H
#define EIDOS_SDK_WORLD_PORTAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 if (src_zone, connect_id) corresponds to an enabled seamless
 * WorldPortal in world_graph and should be intercepted instead of running a
 * vanilla DS fade-warp map change. */
int  world_portal_should_intercept(uint16_t src_zone, uint16_t connect_id);

/* Performs a zero-frame seamless handoff across an enabled WorldPortal:
 *   - Transforms (*player_x_fx, *player_y_fx, *player_z_fx) from src_zone
 *     local space into dst_zone local space (nudged onto dst_zone's entry tile
 *     and clamped to the portal's perpendicular span if needed).
 *   - Enforces a 1-step cooldown on the landing tile to prevent ping-pong.
 *   - When field_map != NULL, updates MapMatrix, FieldG3dMapper, FieldPlayer,
 *     FieldCamera (shifted by -offset with delay reset), and invokes
 *     FIELDMAP_ChangeZone with zero fade and zero reload.
 * Returns 1 if a crossing occurred, 0 if no enabled portal matched or if
 * suppressed by the 1-step seam cooldown. */
int  world_portal_try_cross(void *field_map, uint16_t src_zone, uint16_t connect_id,
                            int *player_x_fx, int *player_y_fx, int *player_z_fx);

/* Returns 1 while a seamless portal handoff is in progress. */
int  world_portal_is_crossing(void);

/* Clears the 1-step seam cooldown (e.g. on debug warp or unit test reset). */
void world_portal_reset_cooldown(void);

/* Checks after a completed player step whether the player has walked onto the
 * exact 0px-displacement rebase tile of an enabled seamless portal, and if so
 * silently rebases coordinates/matrix/camera/NPCs into dst_zone.
 * Returns 1 if a seamless rebase occurred, 0 otherwise. */
int  world_portal_check_step_rebase(void *field_map);

/* Extracts (zoneId, matrixId, player_pos, season, hour, minute, camera) from
 * FieldMap and drives seamless_world_update() + seamless_world_submit().
 * Returns 1 if a seamless GPU backdrop was submitted for this frame, 0 if
 * the current zone is not seamless or rendering fell back to DS G3dMapper. */
int  world_portal_sync_gpu_world(void *field_map);

#ifdef __cplusplus
}
#endif

#endif /* EIDOS_SDK_WORLD_PORTAL_H */
