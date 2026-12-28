/*
 * tests/test_seamless_world.c -- Unit tests for Seamless Overworld:
 *   1. sdk/world_graph.c: portal table symmetry, Driftveil Drawbridge seam
 *      clip-plane alignment, BFS region placement resolver, and portal lookup.
 *   2. engine/world/subchunk.c: 2x2 (16x16-tile) sub-chunk decomposition,
 *      fast AABB clip tests, and exact per-triangle portal clip-plane filtering
 *      with world-space translation.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "world_graph.h"
#include "subchunk.h"
#include "map/map.h"

/* ------------------------------------------------------------------ */
/* Minimal stubs for bmap_* symbols referenced by subchunk_cache_get  */
/* ------------------------------------------------------------------ */

Done g_bmap_dones[512];
unsigned g_bmap_ndones = 0u;

void bmap_area_free(Area *a) { (void)a; }
void bmap_ctx_free(Ctx *c) { free(c); }
int bmap_read_flat(const char *rel, Blob *out)
{
    (void)rel;
    (void)out;
    return -1;
}
Area *bmap_area_get(Ctx *c, unsigned area)
{
    (void)c;
    (void)area;
    return NULL;
}
void bmap_load_lights(Ctx *c, unsigned light_type, int hour, int minute)
{
    (void)c;
    (void)light_type;
    (void)hour;
    (void)minute;
}
int bmap_add_chunk(Ctx *c, Area *ar, unsigned chunk, int cx, int cz)
{
    (void)c;
    (void)ar;
    (void)chunk;
    (void)cx;
    (void)cz;
    return -1;
}
int bmap_finish(Ctx *c, BmapScene *s)
{
    (void)c;
    (void)s;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Test harness helpers                                               */
/* ------------------------------------------------------------------ */

static int g_failed = 0;
static int g_checks = 0;

#define CHECK(cond, ...)                                                     \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__);           \
            fprintf(stderr, __VA_ARGS__);                                    \
            fprintf(stderr, "\n");                                           \
            g_failed++;                                                      \
        }                                                                    \
    } while (0)

static int nearf(float a, float b, float eps)
{
    return fabsf(a - b) < eps;
}

static const WorldRegionPlacement *find_region(const WorldRegionPlacement *r,
                                               int n,
                                               uint16_t zone_id,
                                               uint16_t matrix_id)
{
    int i;
    for (i = 0; i < n; i++) {
        if (r[i].zone_id == zone_id && r[i].matrix_id == matrix_id) {
            return &r[i];
        }
    }
    return NULL;
}

static void make_tri(BmapVertex *out,
                     float cx, float cy, float cz,
                     float half_x, float half_y, float half_z)
{
    memset(out, 0, 3u * sizeof(BmapVertex));
    out[0].x = cx - half_x; out[0].y = cy - half_y; out[0].z = cz - half_z;
    out[1].x = cx + half_x; out[1].y = cy + half_y; out[1].z = cz - half_z;
    out[2].x = cx;          out[2].y = cy;          out[2].z = cz + half_z;
    out[0].a = out[1].a = out[2].a = 255u;
}

/* ------------------------------------------------------------------ */
/* 1. world_graph.c tests                                             */
/* ------------------------------------------------------------------ */

static void test_world_graph_table_integrity(void)
{
    const int n = world_graph_portal_count();
    int i, j;

    CHECK(n > 0, "world_graph_portal_count() must be > 0 (got %d)", n);
    CHECK(world_graph_portal_at(-1) == NULL, "portal_at(-1) must be NULL");
    CHECK(world_graph_portal_at(n) == NULL, "portal_at(count) must be NULL");

    for (i = 0; i < n; i++) {
        const WorldPortal *p = world_graph_portal_at(i);
        const WorldPortal *rev = NULL;
        int rev_matches = 0;

        CHECK(p != NULL, "portal_at(%d) returned NULL", i);
        if (p == NULL) {
            continue;
        }

        for (j = 0; j < n; j++) {
            const WorldPortal *q = world_graph_portal_at(j);
            if (q == NULL) {
                continue;
            }
            if (q->src_zone == p->dst_zone &&
                q->dst_zone == p->src_zone &&
                q->src_matrix == p->dst_matrix &&
                q->dst_matrix == p->src_matrix &&
                q->src_connect_id == p->dst_connect_id &&
                q->dst_connect_id == p->src_connect_id) {
                rev = q;
                rev_matches++;
            }
        }

        CHECK(rev_matches == 1 && rev != NULL,
              "portal %u (Z%u[%u] -> Z%u[%u]) expected 1 reverse portal, found %d",
              (unsigned)p->id, (unsigned)p->src_zone, (unsigned)p->src_connect_id,
              (unsigned)p->dst_zone, (unsigned)p->dst_connect_id, rev_matches);

        if (rev != NULL) {
            CHECK(nearf(p->offset_x, -rev->offset_x, 1e-3f) &&
                  nearf(p->offset_y, -rev->offset_y, 1e-3f) &&
                  nearf(p->offset_z, -rev->offset_z, 1e-3f),
                  "portal %u <-> %u asymmetric offset: (%.2f,%.2f,%.2f) vs (%.2f,%.2f,%.2f)",
                  (unsigned)p->id, (unsigned)rev->id,
                  p->offset_x, p->offset_y, p->offset_z,
                  rev->offset_x, rev->offset_y, rev->offset_z);
            CHECK(p->src_clip_axis == rev->dst_clip_axis &&
                  p->dst_clip_axis == rev->src_clip_axis &&
                  nearf(p->src_clip_val, rev->dst_clip_val, 1e-3f) &&
                  nearf(p->dst_clip_val, rev->src_clip_val, 1e-3f),
                  "portal %u <-> %u asymmetric clip planes",
                  (unsigned)p->id, (unsigned)rev->id);
        }
    }
}

static void test_world_graph_driftveil_drawbridge(void)
{
    const WorldPortal *p96_253 = world_graph_find_connect(96, 0);
    const WorldPortal *p253_96 = world_graph_find_connect(253, 0);
    const WorldPortal *p253_329 = world_graph_find_connect(253, 1);
    const WorldPortal *p329_253 = world_graph_find_connect(329, 1);
    const WorldPortal *portals[4];
    int i;

    portals[0] = p96_253;
    portals[1] = p253_96;
    portals[2] = p253_329;
    portals[3] = p329_253;

    CHECK(p96_253 != NULL && p96_253->dst_zone == 253, "missing 96 -> 253 portal");
    CHECK(p253_96 != NULL && p253_96->dst_zone == 96, "missing 253 -> 96 portal");
    CHECK(p253_329 != NULL && p253_329->dst_zone == 329, "missing 253 -> 329 portal");
    CHECK(p329_253 != NULL && p329_253->dst_zone == 253, "missing 329 -> 253 portal");

    for (i = 0; i < 4; i++) {
        const WorldPortal *p = portals[i];
        if (p == NULL) {
            continue;
        }
        CHECK((p->flags & WP_FLAG_ENABLED) != 0u,
              "Driftveil Drawbridge portal %u must have WP_FLAG_ENABLED", (unsigned)p->id);
        CHECK((p->flags & WP_FLAG_BRIDGE) != 0u,
              "Driftveil Drawbridge portal %u must have WP_FLAG_BRIDGE", (unsigned)p->id);
        CHECK(nearf(p->dst_clip_val + p->offset_x, p->src_clip_val, 1e-3f),
              "portal %u seam clip mismatch: dst_clip(%.3f) + offset_x(%.3f) != src_clip(%.3f)",
              (unsigned)p->id, p->dst_clip_val, p->offset_x, p->src_clip_val);
    }

    CHECK(world_graph_zone_is_seamless(96) == 1, "zone 96 must be seamless");
    CHECK(world_graph_zone_is_seamless(253) == 1, "zone 253 must be seamless");
    CHECK(world_graph_zone_is_seamless(329) == 1, "zone 329 must be seamless");
    CHECK(world_graph_zone_is_seamless(9999) == 0, "zone 9999 must not be seamless");
}

static void test_world_graph_resolve_regions(void)
{
    WorldRegionPlacement regs[WORLD_MAX_VISIBLE_REGIONS];
    const WorldRegionPlacement *r96, *r253, *r329;
    int n, i, j;

    /* Active zone 96 (Driftveil City, M0) near eastern drawbridge seam. */
    n = world_graph_resolve_regions(96, 0, 3944.0f, 6920.0f, regs, WORLD_MAX_VISIBLE_REGIONS);
    CHECK(n == 3, "resolve_regions(96, 0) expected 3 regions, got %d", n);
    for (i = 0; i < n; i++) {
        for (j = i + 1; j < n; j++) {
            CHECK(!(regs[i].zone_id == regs[j].zone_id && regs[i].matrix_id == regs[j].matrix_id),
                  "duplicate region Z%u M%u in resolve_regions(96, 0)",
                  (unsigned)regs[i].zone_id, (unsigned)regs[i].matrix_id);
        }
    }

    r96 = find_region(regs, n, 96, 0);
    r253 = find_region(regs, n, 253, 106);
    r329 = find_region(regs, n, 329, 0);
    CHECK(r96 != NULL && r253 != NULL && r329 != NULL,
          "resolve_regions(96, 0) missing expected regions");
    if (r96 != NULL) {
        CHECK(nearf(r96->offset_x, 0.0f, 1e-3f) &&
              nearf(r96->offset_y, 0.0f, 1e-3f) &&
              nearf(r96->offset_z, 0.0f, 1e-3f),
              "Z96 offset mismatch: (%.2f, %.2f, %.2f)",
              r96->offset_x, r96->offset_y, r96->offset_z);
        CHECK(r96->has_clip_max_x && nearf(r96->clip_max_x, 3968.0f, 1e-3f),
              "Z96 clip_max_x expected 3968.0");
    }
    if (r253 != NULL) {
        CHECK(nearf(r253->offset_x, 3264.0f, 1e-3f) &&
              nearf(r253->offset_y, 0.0f, 1e-3f) &&
              nearf(r253->offset_z, 6160.0f, 1e-3f),
              "Z253 offset from Z96 mismatch: (%.2f, %.2f, %.2f)",
              r253->offset_x, r253->offset_y, r253->offset_z);
        CHECK(r253->has_clip_min_x && nearf(r253->clip_min_x, 704.0f, 1e-3f) &&
              r253->has_clip_max_x && nearf(r253->clip_max_x, 3392.0f, 1e-3f),
              "Z253 clip planes expected [704.0, 3392.0]");
    }
    if (r329 != NULL) {
        CHECK(nearf(r329->offset_x, 1408.0f, 1e-3f) &&
              nearf(r329->offset_y, 0.0f, 1e-3f) &&
              nearf(r329->offset_z, 0.0f, 1e-3f),
              "Z329 offset from Z96 mismatch: (%.2f, %.2f, %.2f)",
              r329->offset_x, r329->offset_y, r329->offset_z);
        CHECK(r329->has_clip_min_x && nearf(r329->clip_min_x, 5248.0f, 1e-3f),
              "Z329 clip_min_x expected 5248.0");
    }

    /* Active zone 253 (Driftveil Drawbridge, M106) at mid-span. */
    n = world_graph_resolve_regions(253, 106, 2000.0f, 760.0f, regs, WORLD_MAX_VISIBLE_REGIONS);
    CHECK(n == 3, "resolve_regions(253, 106) expected 3 regions, got %d", n);
    for (i = 0; i < n; i++) {
        for (j = i + 1; j < n; j++) {
            CHECK(!(regs[i].zone_id == regs[j].zone_id && regs[i].matrix_id == regs[j].matrix_id),
                  "duplicate region Z%u M%u in resolve_regions(253, 106)",
                  (unsigned)regs[i].zone_id, (unsigned)regs[i].matrix_id);
        }
    }

    r253 = find_region(regs, n, 253, 106);
    r96 = find_region(regs, n, 96, 0);
    r329 = find_region(regs, n, 329, 0);
    CHECK(r253 != NULL && r96 != NULL && r329 != NULL,
          "resolve_regions(253, 106) missing expected regions");
    if (r253 != NULL) {
        CHECK(nearf(r253->offset_x, 0.0f, 1e-3f) &&
              nearf(r253->offset_y, 0.0f, 1e-3f) &&
              nearf(r253->offset_z, 0.0f, 1e-3f),
              "Z253 active offset mismatch: (%.2f, %.2f, %.2f)",
              r253->offset_x, r253->offset_y, r253->offset_z);
    }
    if (r96 != NULL) {
        CHECK(nearf(r96->offset_x, -3264.0f, 1e-3f) &&
              nearf(r96->offset_y, 0.0f, 1e-3f) &&
              nearf(r96->offset_z, -6160.0f, 1e-3f),
              "Z96 offset from Z253 mismatch: (%.2f, %.2f, %.2f)",
              r96->offset_x, r96->offset_y, r96->offset_z);
    }
    if (r329 != NULL) {
        CHECK(nearf(r329->offset_x, -1856.0f, 1e-3f) &&
              nearf(r329->offset_y, 0.0f, 1e-3f) &&
              nearf(r329->offset_z, -6160.0f, 1e-3f),
              "Z329 offset from Z253 mismatch: (%.2f, %.2f, %.2f)",
              r329->offset_x, r329->offset_y, r329->offset_z);
    }
}

static void test_world_graph_lookups(void)
{
    const WorldPortal *p;

    /* find_connect: valid enabled portals */
    p = world_graph_find_connect(96, 0);
    CHECK(p != NULL && p->id == 1 && p->dst_zone == 253, "find_connect(96, 0) failed");

    p = world_graph_find_connect(253, 0);
    CHECK(p != NULL && p->id == 2 && p->dst_zone == 96, "find_connect(253, 0) failed");

    p = world_graph_find_connect(253, 1);
    CHECK(p != NULL && p->id == 3 && p->dst_zone == 329, "find_connect(253, 1) failed");

    p = world_graph_find_connect(329, 1);
    CHECK(p != NULL && p->id == 4 && p->dst_zone == 253, "find_connect(329, 1) failed");

    /* find_connect: non-portal and disabled connects must return NULL */
    CHECK(world_graph_find_connect(96, 99) == NULL, "find_connect(96, 99) must be NULL");
    CHECK(world_graph_find_connect(329, 0) == NULL, "disabled gate Z329[0] must return NULL");
    CHECK(world_graph_find_connect(383, 0) == NULL, "disabled bridge Z383[0] must return NULL");
    CHECK(world_graph_find_connect(9999, 0) == NULL, "unknown zone must return NULL");

    /* find_tile: exact span, wildcard direction, wrong direction, out-of-bounds */
    p = world_graph_find_tile(96, 246, 431, 3);
    CHECK(p != NULL && p->id == 1, "find_tile(96, 246, 431, E) must match portal 1");
    p = world_graph_find_tile(96, 246, 433, 3);
    CHECK(p != NULL && p->id == 1, "find_tile(96, 246, 433, E) must match portal 1");
    p = world_graph_find_tile(96, 246, 432, 0);
    CHECK(p != NULL && p->id == 1, "find_tile with dir=0 wildcard must match portal 1");
    CHECK(world_graph_find_tile(96, 246, 432, 4) == NULL, "wrong dir must return NULL");
    CHECK(world_graph_find_tile(96, 246, 434, 3) == NULL, "tile past size_z must return NULL");
    CHECK(world_graph_find_tile(96, 245, 432, 3) == NULL, "tile before src_tile_x must return NULL");

    p = world_graph_find_tile(253, 43, 44, 4);
    CHECK(p != NULL && p->id == 2, "find_tile(253, 43, 44, W) must match portal 2");
    p = world_graph_find_tile(253, 43, 50, 4);
    CHECK(p != NULL && p->id == 2, "find_tile(253, 43, 50, W) must match portal 2");
    CHECK(world_graph_find_tile(253, 43, 51, 4) == NULL, "tile past Z253[0] span must return NULL");

    p = world_graph_find_tile(253, 212, 47, 3);
    CHECK(p != NULL && p->id == 3, "find_tile(253, 212, 47, E) must match portal 3");

    p = world_graph_find_tile(329, 329, 432, 4);
    CHECK(p != NULL && p->id == 4, "find_tile(329, 329, 432, W) must match portal 4");
}

/* ------------------------------------------------------------------ */
/* 2. subchunk.c tests                                                */
/* ------------------------------------------------------------------ */

static void test_subchunk_split_four_quadrants(void)
{
    static const float centers[4][2] = {
        {  64.0f,  64.0f }, /* q=0: qx=0, qz=0 */
        { 384.0f,  64.0f }, /* q=1: qx=1, qz=0 */
        {  64.0f, 384.0f }, /* q=2: qx=0, qz=1 */
        { 384.0f, 384.0f }  /* q=3: qx=1, qz=1 */
    };
    BmapVertex verts[12];
    BmapDraw draw;
    Subchunk out[SUBCHUNK_PER_BLOCK];
    unsigned q;
    int rc;

    for (q = 0; q < SUBCHUNK_PER_BLOCK; q++) {
        make_tri(&verts[q * 3u],
                 centers[q][0], (float)(q + 1u) * 10.0f, centers[q][1],
                 12.0f, 2.0f, 8.0f);
    }

    memset(&draw, 0, sizeof draw);
    draw.tex = 7;
    draw.first = 0u;
    draw.count = 12u;
    draw.alpha = 31u;
    draw.cull = 1u;

    rc = subchunk_split_draws(verts, 12u, &draw, 1u, out);
    CHECK(rc == 0, "subchunk_split_draws failed with rc=%d", rc);

    for (q = 0; q < SUBCHUNK_PER_BLOCK; q++) {
        const float cx = centers[q][0];
        const float cy = (float)(q + 1u) * 10.0f;
        const float cz = centers[q][1];

        CHECK(out[q].nv == 3u, "subchunk[%u].nv expected 3, got %u", q, out[q].nv);
        CHECK(out[q].nd == 1u, "subchunk[%u].nd expected 1, got %u", q, out[q].nd);
        if (out[q].nd == 1u) {
            CHECK(out[q].d[0].first == 0u && out[q].d[0].count == 3u && out[q].d[0].tex == 7,
                  "subchunk[%u] draw metadata mismatch", q);
        }
        CHECK(nearf(out[q].min_x, cx - 12.0f, 1e-4f) &&
              nearf(out[q].max_x, cx + 12.0f, 1e-4f) &&
              nearf(out[q].min_y, cy - 2.0f, 1e-4f) &&
              nearf(out[q].max_y, cy + 2.0f, 1e-4f) &&
              nearf(out[q].min_z, cz - 8.0f, 1e-4f) &&
              nearf(out[q].max_z, cz + 8.0f, 1e-4f),
              "subchunk[%u] AABB mismatch: [%.1f..%.1f, %.1f..%.1f, %.1f..%.1f]",
              q, out[q].min_x, out[q].max_x, out[q].min_y, out[q].max_y,
              out[q].min_z, out[q].max_z);
        subchunk_free(&out[q]);
        CHECK(out[q].v == NULL && out[q].d == NULL && out[q].nv == 0u,
              "subchunk_free(%u) did not zero struct", q);
    }
}

static void test_subchunk_clip_max_x(void)
{
    /*
     * Emulate Driftveil City (Z96) eastern seam: WP_CLIP_MAX_X at 3952.0.
     * Block origin at block_x0 = 3584.0, block_z0 = 6656.0 -> seam in block-local
     * coordinates is at x = 368.0 (inside quadrant q=1 [256..512]).
     */
    const float block_x0 = 3584.0f;
    const float block_z0 = 6656.0f;
    const float offset_x = -128.0f;
    const float offset_y = 16.0f;
    const float offset_z = 256.0f;
    SubchunkClip clip;
    BmapVertex verts[12];
    BmapDraw draw;
    Subchunk sub[SUBCHUNK_PER_BLOCK];
    BmapVertex *out_v = NULL;
    BmapDraw *out_d = NULL;
    unsigned out_nv = 0u, out_vcap = 0u, out_nd = 0u, out_dcap = 0u;
    unsigned kept;
    unsigned i;

    memset(&clip, 0, sizeof clip);
    clip.has_max_x = 1u;
    clip.max_x = 3952.0f; /* local x <= 368.0 kept; local x > 368.0 discarded */

    /* Tri 0: q=0, entirely inside [52..76] -> region [3636..3660] */
    make_tri(&verts[0], 64.0f, 4.0f, 64.0f, 12.0f, 0.0f, 12.0f);
    /* Tri 1: q=1, valid side of seam [300..320] -> region [3884..3904] (cx=3894 < 3952) */
    make_tri(&verts[3], 310.0f, 8.0f, 64.0f, 10.0f, 0.0f, 10.0f);
    /* Tri 2: q=1, fake backdrop past seam [410..430] -> region [3994..4014] (cx=4004 > 3952) */
    make_tri(&verts[6], 420.0f, 8.0f, 64.0f, 10.0f, 0.0f, 10.0f);
    /* Tri 3: q=3, entirely clipped fake backdrop [400..440] -> region [3984..4024] */
    make_tri(&verts[9], 420.0f, 12.0f, 384.0f, 20.0f, 0.0f, 20.0f);

    memset(&draw, 0, sizeof draw);
    draw.tex = 1;
    draw.first = 0u;
    draw.count = 12u;
    draw.billboard = 1u;
    draw.pivot[0] = 310.0f;
    draw.pivot[1] = 8.0f;
    draw.pivot[2] = 64.0f;

    CHECK(subchunk_split_draws(verts, 12u, &draw, 1u, sub) == 0,
          "subchunk_split_draws failed in WP_CLIP_MAX_X test");

    /* q=0: fully inside */
    CHECK(subchunk_aabb_clipped(&sub[0], block_x0, block_z0, &clip) == 0,
          "q=0 must not be clipped");
    CHECK(subchunk_aabb_inside(&sub[0], block_x0, block_z0, &clip) == 1,
          "q=0 must be fully inside");

    /* q=1: straddling the seam */
    CHECK(subchunk_aabb_clipped(&sub[1], block_x0, block_z0, &clip) == 0,
          "q=1 straddling must not be rejected as fully clipped");
    CHECK(subchunk_aabb_inside(&sub[1], block_x0, block_z0, &clip) == 0,
          "q=1 straddling must not be reported as fully inside");

    /* q=3: entirely past max_x */
    CHECK(subchunk_aabb_clipped(&sub[3], block_x0, block_z0, &clip) == 1,
          "q=3 past max_x must be fully clipped");
    CHECK(subchunk_aabb_inside(&sub[3], block_x0, block_z0, &clip) == 0,
          "q=3 past max_x must not be inside");

    /* Filter q=3: 0 triangles retained */
    kept = subchunk_filter_clip(&sub[3], block_x0, block_z0,
                                offset_x, offset_y, offset_z, &clip,
                                NULL, NULL, NULL,
                                &out_v, &out_nv, &out_vcap,
                                &out_d, &out_nd, &out_dcap);
    CHECK(kept == 0u && out_nv == 0u && out_nd == 0u,
          "q=3 past WP_CLIP_MAX_X must discard 100%% of triangles (kept=%u)", kept);

    /* Filter q=1: only Tri 1 retained, Tri 2 (fake backdrop) discarded */
    kept = subchunk_filter_clip(&sub[1], block_x0, block_z0,
                                offset_x, offset_y, offset_z, &clip,
                                NULL, NULL, NULL,
                                &out_v, &out_nv, &out_vcap,
                                &out_d, &out_nd, &out_dcap);
    CHECK(kept == 1u && out_nv == 3u && out_nd == 1u,
          "q=1 straddling WP_CLIP_MAX_X expected 1 retained tri, got %u", kept);
    if (out_nv == 3u) {
        const float tx = block_x0 + offset_x;
        const float ty = offset_y;
        const float tz = block_z0 + offset_z;
        for (i = 0; i < 3u; i++) {
            CHECK(nearf(out_v[i].x, verts[3u + i].x + tx, 1e-3f) &&
                  nearf(out_v[i].y, verts[3u + i].y + ty, 1e-3f) &&
                  nearf(out_v[i].z, verts[3u + i].z + tz, 1e-3f),
                  "retained vertex %u translation mismatch", i);
        }
        CHECK(nearf(out_d[0].pivot[0], 310.0f + tx, 1e-3f) &&
              nearf(out_d[0].pivot[1], 8.0f + ty, 1e-3f) &&
              nearf(out_d[0].pivot[2], 64.0f + tz, 1e-3f),
              "billboard pivot translation mismatch");
    }

    free(out_v);
    free(out_d);
    for (i = 0; i < SUBCHUNK_PER_BLOCK; i++) {
        subchunk_free(&sub[i]);
    }
}

static void test_subchunk_clip_min_x(void)
{
    /*
     * Emulate Driftveil Drawbridge (Z253) western seam: WP_CLIP_MIN_X at 688.0.
     * Block origin at block_x0 = 512.0, block_z0 = 512.0 -> seam in block-local
     * coordinates is at x = 176.0 (inside quadrant q=0 [0..256]), placed into
     * Z96 space with offset (+3264.0, 0.0, +6160.0).
     */
    const float block_x0 = 512.0f;
    const float block_z0 = 512.0f;
    const float offset_x = 3264.0f;
    const float offset_y = 0.0f;
    const float offset_z = 6160.0f;
    const int tex_remap[4] = { 10, 20, 30, 40 };
    const unsigned short uva_remap[2] = { 5u, 6u };
    const unsigned short pat_remap[2] = { 7u, 8u };
    SubchunkClip clip;
    BmapVertex verts[12];
    BmapDraw draw;
    Subchunk sub[SUBCHUNK_PER_BLOCK];
    BmapVertex *out_v = NULL;
    BmapDraw *out_d = NULL;
    unsigned out_nv = 0u, out_vcap = 0u, out_nd = 0u, out_dcap = 0u;
    unsigned kept;
    unsigned i;

    memset(&clip, 0, sizeof clip);
    clip.has_min_x = 1u;
    clip.min_x = 688.0f; /* local x < 176.0 discarded; local x >= 176.0 kept */

    /* Tri 0: q=0, fake backdrop west of seam [80..100] -> region [592..612] (cx=602 < 688) */
    make_tri(&verts[0], 90.0f, 0.0f, 64.0f, 10.0f, 0.0f, 10.0f);
    /* Tri 1: q=0, valid bridge deck east of seam [200..220] -> region [712..732] (cx=722 > 688) */
    make_tri(&verts[3], 210.0f, 24.0f, 64.0f, 10.0f, 0.0f, 10.0f);
    /* Tri 2: q=2, entirely clipped fake backdrop [40..60] -> region [552..572] */
    make_tri(&verts[6], 50.0f, 0.0f, 384.0f, 10.0f, 0.0f, 10.0f);
    /* Tri 3: q=1, entirely inside valid bridge [374..394] -> region [886..906] */
    make_tri(&verts[9], 384.0f, 24.0f, 64.0f, 10.0f, 0.0f, 10.0f);

    memset(&draw, 0, sizeof draw);
    draw.tex = 2;
    draw.uvanim = 1u;
    draw.patanim = 2u;
    draw.first = 0u;
    draw.count = 12u;

    CHECK(subchunk_split_draws(verts, 12u, &draw, 1u, sub) == 0,
          "subchunk_split_draws failed in WP_CLIP_MIN_X test");

    /* q=2: entirely west of min_x */
    CHECK(subchunk_aabb_clipped(&sub[2], block_x0, block_z0, &clip) == 1,
          "q=2 west of min_x must be fully clipped");
    CHECK(subchunk_aabb_inside(&sub[2], block_x0, block_z0, &clip) == 0,
          "q=2 west of min_x must not be inside");

    /* q=0: straddling min_x */
    CHECK(subchunk_aabb_clipped(&sub[0], block_x0, block_z0, &clip) == 0,
          "q=0 straddling min_x must not be fully clipped");
    CHECK(subchunk_aabb_inside(&sub[0], block_x0, block_z0, &clip) == 0,
          "q=0 straddling min_x must not be fully inside");

    /* q=1: fully inside */
    CHECK(subchunk_aabb_clipped(&sub[1], block_x0, block_z0, &clip) == 0,
          "q=1 east of min_x must not be clipped");
    CHECK(subchunk_aabb_inside(&sub[1], block_x0, block_z0, &clip) == 1,
          "q=1 east of min_x must be fully inside");

    /* Filter q=2: 0 triangles retained */
    kept = subchunk_filter_clip(&sub[2], block_x0, block_z0,
                                offset_x, offset_y, offset_z, &clip,
                                tex_remap, uva_remap, pat_remap,
                                &out_v, &out_nv, &out_vcap,
                                &out_d, &out_nd, &out_dcap);
    CHECK(kept == 0u && out_nv == 0u && out_nd == 0u,
          "q=2 west of WP_CLIP_MIN_X must discard 100%% of triangles");

    /* Filter q=0: only Tri 1 retained, Tri 0 discarded */
    kept = subchunk_filter_clip(&sub[0], block_x0, block_z0,
                                offset_x, offset_y, offset_z, &clip,
                                tex_remap, uva_remap, pat_remap,
                                &out_v, &out_nv, &out_vcap,
                                &out_d, &out_nd, &out_dcap);
    CHECK(kept == 1u && out_nv == 3u && out_nd == 1u,
          "q=0 straddling WP_CLIP_MIN_X expected 1 retained tri, got %u", kept);
    if (out_nv == 3u && out_nd == 1u) {
        const float tx = block_x0 + offset_x;
        const float ty = offset_y;
        const float tz = block_z0 + offset_z;
        for (i = 0; i < 3u; i++) {
            CHECK(nearf(out_v[i].x, verts[3u + i].x + tx, 1e-3f) &&
                  nearf(out_v[i].y, verts[3u + i].y + ty, 1e-3f) &&
                  nearf(out_v[i].z, verts[3u + i].z + tz, 1e-3f),
                  "WP_CLIP_MIN_X retained vertex %u translation mismatch", i);
        }
        CHECK(out_d[0].tex == 30 && out_d[0].uvanim == 5u && out_d[0].patanim == 8u,
              "remap mismatch: tex=%d uvanim=%u patanim=%u",
              out_d[0].tex, (unsigned)out_d[0].uvanim, (unsigned)out_d[0].patanim);
    }

    /* Filter q=1 (fast full-inside path): Tri 3 retained and appended */
    kept = subchunk_filter_clip(&sub[1], block_x0, block_z0,
                                offset_x, offset_y, offset_z, &clip,
                                tex_remap, uva_remap, pat_remap,
                                &out_v, &out_nv, &out_vcap,
                                &out_d, &out_nd, &out_dcap);
    CHECK(kept == 1u && out_nv == 6u && out_nd == 2u,
          "q=1 full-inside expected 1 retained tri (total 6 verts), got kept=%u nv=%u",
          kept, out_nv);
    if (out_nv == 6u) {
        const float tx = block_x0 + offset_x;
        const float tz = block_z0 + offset_z;
        for (i = 0; i < 3u; i++) {
            CHECK(nearf(out_v[3u + i].x, verts[9u + i].x + tx, 1e-3f) &&
                  nearf(out_v[3u + i].y, verts[9u + i].y + offset_y, 1e-3f) &&
                  nearf(out_v[3u + i].z, verts[9u + i].z + tz, 1e-3f),
                  "q=1 full-inside vertex %u translation mismatch", i);
        }
    }

    free(out_v);
    free(out_d);
    for (i = 0; i < SUBCHUNK_PER_BLOCK; i++) {
        subchunk_free(&sub[i]);
    }
}

int main(void)
{
    test_world_graph_table_integrity();
    test_world_graph_driftveil_drawbridge();
    test_world_graph_resolve_regions();
    test_world_graph_lookups();
    test_subchunk_split_four_quadrants();
    test_subchunk_clip_max_x();
    test_subchunk_clip_min_x();

    if (g_failed != 0) {
        fprintf(stderr, "test_seamless_world: %d/%d checks FAILED\n", g_failed, g_checks);
        return 1;
    }
    printf("test_seamless_world: all %d checks PASSED\n", g_checks);
    return 0;
}
