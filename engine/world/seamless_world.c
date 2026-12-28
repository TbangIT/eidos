/*
 * engine/world/seamless_world.c -- Multi-region GPU Sub-Chunk World Streamer.
 *
 * Queries world_graph_resolve_regions() for the active region and all
 * seamlessly connected neighbor regions, fetches 2x2 (16x16-tile) sub-chunks
 * from the fixed-cap LRU cache, applies exact portal clip planes and region
 * offsets, and merges visible geometry into a static unified BmapScene
 * submitted via hw3d's G3dBackdrop pipeline.
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "seamless_world.h"
#include "subchunk.h"
#include "map/map.h"
#include "hw3d.h"

#if defined(__GNUC__) || defined(__clang__)
extern void eidos_backdrop_hook_on(void) __attribute__((weak));
#endif

#define SEAMLESS_RENDER_RADIUS     1280.0f
#define SEAMLESS_SCENE_SLOTS       3u
#define SEAMLESS_MATRIX_CACHE_CAP  16u
#define SEAMLESS_MAX_VISIBLE_SUBS  512u

/* ------------------------------------------------------------------ */
/* Matrix & zone-header metadata cache                                 */
/* ------------------------------------------------------------------ */

typedef struct MatrixEntry {
    uint16_t matrix_id;
    uint8_t  valid;
    unsigned mode;
    unsigned w;
    unsigned h;
    Blob     data;
    uint64_t last_used;
} MatrixEntry;

typedef struct VisSub {
    uint8_t  reg_idx;
    uint8_t  q;
    uint16_t matrix_id;
    uint16_t area_id;
    int      cx;
    int      cz;
    uint32_t block_id;
} VisSub;

typedef struct SceneMerger {
    BmapTexture *t;
    uint64_t    *t_hash;
    unsigned     nt;
    unsigned     t_cap;

    BmapUvAnim  *uva;
    unsigned     nuva;
    unsigned     uva_cap;

    BmapPatAnim *pat;
    unsigned     npat;
    unsigned     pat_cap;
} SceneMerger;

/* ------------------------------------------------------------------ */
/* Module state                                                        */
/* ------------------------------------------------------------------ */

static int                 g_inited;
static SubchunkCache       g_cache;
static Ctx                *g_meta_ctx;
static Blob                g_headers;
static MatrixEntry         g_matrices[SEAMLESS_MATRIX_CACHE_CAP];
static uint64_t            g_matrix_tick;

static BmapScene           g_scenes[SEAMLESS_SCENE_SLOTS];
static unsigned            g_active_slot;
static uint32_t            g_scene_gen;
static int                 g_scene_valid;
static uint64_t            g_last_sig;

static unsigned            g_active_subchunks;
static unsigned            g_total_tris;

static SeamlessWorldCamera g_pending_cam;
static int                 g_pending_valid;

/* Canonical world-space anchor: when active_zone rebases across a portal to a
 * region that was already visible on the previous frame, we shift g_world_origin
 * by that region's previous offset so every region keeps identical canonical
 * vertex coordinates and the GPU VBO does NOT rebuild on the crossing frame. */
static float               g_world_origin[3];
static WorldRegionPlacement g_prev_regions[WORLD_MAX_VISIBLE_REGIONS];
static int                 g_prev_n_regions;

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static uint64_t fnv1a_u64(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t i;

    for (i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int ensure_meta_loaded(void)
{
    if (g_meta_ctx == NULL) {
        g_meta_ctx = (Ctx *)calloc(1, sizeof *g_meta_ctx);
        if (g_meta_ctx == NULL) {
            return -1;
        }
    }
    if (g_headers.p == NULL) {
        if (bmap_arc_load(g_meta_ctx, "a/0/1/2", 0u, &g_headers) != 0) {
            return -1;
        }
    }
    return 0;
}

static uint16_t zone_area_id(uint16_t zone_id)
{
    Buf h = bb_of(&g_headers);

    if ((size_t)(zone_id + 1u) * 48u > h.n) {
        return 0u;
    }
    return (uint16_t)rd16(h, (size_t)zone_id * 48u + 2u);
}

static const MatrixEntry *get_matrix(uint16_t matrix_id)
{
    unsigned i, victim = 0u;
    uint64_t oldest = UINT64_MAX;
    MatrixEntry *e;
    Buf mb;

    if (ensure_meta_loaded() != 0) {
        return NULL;
    }
    for (i = 0; i < SEAMLESS_MATRIX_CACHE_CAP; i++) {
        if (g_matrices[i].valid && g_matrices[i].matrix_id == matrix_id) {
            g_matrices[i].last_used = ++g_matrix_tick;
            return &g_matrices[i];
        }
    }
    for (i = 0; i < SEAMLESS_MATRIX_CACHE_CAP; i++) {
        if (!g_matrices[i].valid) {
            victim = i;
            break;
        }
        if (g_matrices[i].last_used < oldest) {
            oldest = g_matrices[i].last_used;
            victim = i;
        }
    }
    e = &g_matrices[victim];
    blob_free(&e->data);
    memset(e, 0, sizeof *e);

    if (bmap_arc_load(g_meta_ctx, "a/0/0/9", (u32)matrix_id, &e->data) != 0) {
        return NULL;
    }
    mb = bb_of(&e->data);
    e->mode = rd16(mb, 0);
    e->w = rd16(mb, 4);
    e->h = rd16(mb, 6);
    if (e->w == 0u || e->h == 0u || 8u + (size_t)e->w * (size_t)e->h * 4u > mb.n) {
        blob_free(&e->data);
        memset(e, 0, sizeof *e);
        return NULL;
    }
    e->matrix_id = matrix_id;
    e->valid = 1u;
    e->last_used = ++g_matrix_tick;
    return e;
}

static void merger_free(SceneMerger *m)
{
    unsigned i;

    for (i = 0; i < m->nt; i++) {
        free(m->t[i].rgba);
    }
    free(m->t);
    free(m->t_hash);
    for (i = 0; i < m->nuva; i++) {
        free(m->uva[i].m);
    }
    free(m->uva);
    for (i = 0; i < m->npat; i++) {
        free(m->pat[i].tex);
    }
    free(m->pat);
    memset(m, 0, sizeof *m);
}

static int merger_add_tex(SceneMerger *m, const BmapTexture *src, uint64_t hash)
{
    unsigned i;
    BmapTexture *nt_arr;
    uint64_t *nh_arr;
    size_t rgba_bytes;

    for (i = 0; i < m->nt; i++) {
        if (m->t_hash[i] == hash &&
            m->t[i].w == src->w &&
            m->t[i].h == src->h &&
            m->t[i].repeat_s == src->repeat_s &&
            m->t[i].repeat_t == src->repeat_t &&
            m->t[i].flip_s == src->flip_s &&
            m->t[i].flip_t == src->flip_t) {
            return (int)i;
        }
    }

    if (m->nt >= m->t_cap) {
        unsigned ncap = m->t_cap ? m->t_cap * 2u : 64u;

        nt_arr = (BmapTexture *)realloc(m->t, (size_t)ncap * sizeof *nt_arr);
        if (nt_arr == NULL) {
            return -1;
        }
        m->t = nt_arr;
        nh_arr = (uint64_t *)realloc(m->t_hash, (size_t)ncap * sizeof *nh_arr);
        if (nh_arr == NULL) {
            return -1;
        }
        m->t_hash = nh_arr;
        m->t_cap = ncap;
    }

    m->t[m->nt] = *src;
    m->t[m->nt].rgba = NULL;
    if (src->rgba != NULL && src->w > 0 && src->h > 0) {
        rgba_bytes = (size_t)src->w * (size_t)src->h * 4u;
        m->t[m->nt].rgba = (unsigned char *)malloc(rgba_bytes);
        if (m->t[m->nt].rgba == NULL) {
            return -1;
        }
        memcpy(m->t[m->nt].rgba, src->rgba, rgba_bytes);
    }
    m->t_hash[m->nt] = hash;
    return (int)(m->nt++);
}

static unsigned short merger_add_uva(SceneMerger *m, const BmapUvAnim *src)
{
    BmapUvAnim *na;
    size_t bytes;

    if (src->frames == 0u || src->m == NULL) {
        return 0u;
    }
    if (m->nuva >= m->uva_cap) {
        unsigned ncap = m->uva_cap ? m->uva_cap * 2u : 16u;

        na = (BmapUvAnim *)realloc(m->uva, (size_t)ncap * sizeof *na);
        if (na == NULL) {
            return 0u;
        }
        m->uva = na;
        m->uva_cap = ncap;
    }
    bytes = (size_t)src->frames * 6u * sizeof(float);
    m->uva[m->nuva].frames = src->frames;
    m->uva[m->nuva].m = (float *)malloc(bytes);
    if (m->uva[m->nuva].m == NULL) {
        return 0u;
    }
    memcpy(m->uva[m->nuva].m, src->m, bytes);
    m->nuva++;
    return (unsigned short)m->nuva; /* 1-based in BmapDraw.uvanim */
}

static unsigned short merger_add_pat(SceneMerger *m, const BmapPatAnim *src,
                                     const int *tex_remap, unsigned blk_nt)
{
    BmapPatAnim *np;
    unsigned i;

    if (src->frames == 0u || src->tex == NULL) {
        return 0u;
    }
    if (m->npat >= m->pat_cap) {
        unsigned ncap = m->pat_cap ? m->pat_cap * 2u : 16u;

        np = (BmapPatAnim *)realloc(m->pat, (size_t)ncap * sizeof *np);
        if (np == NULL) {
            return 0u;
        }
        m->pat = np;
        m->pat_cap = ncap;
    }
    m->pat[m->npat].frames = src->frames;
    m->pat[m->npat].rate = src->rate;
    m->pat[m->npat].tex = (int *)malloc((size_t)src->frames * sizeof(int));
    if (m->pat[m->npat].tex == NULL) {
        return 0u;
    }
    for (i = 0; i < src->frames; i++) {
        int t = src->tex[i];

        m->pat[m->npat].tex[i] = (t >= 0 && (unsigned)t < blk_nt) ? tex_remap[t] : -1;
    }
    m->npat++;
    return (unsigned short)m->npat; /* 1-based in BmapDraw.patanim */
}

/* Stable partition: opaque draws first, translucent draws after. */
static BmapDraw *partition_draws(BmapDraw *d, unsigned nd)
{
    BmapDraw *sorted;
    unsigned i, out = 0u;

    if (nd == 0u || d == NULL) {
        return d;
    }
    sorted = (BmapDraw *)malloc((size_t)nd * sizeof(BmapDraw));
    if (sorted == NULL) {
        return d;
    }
    for (i = 0; i < nd; i++) {
        if (!d[i].translucent) {
            sorted[out++] = d[i];
        }
    }
    for (i = 0; i < nd; i++) {
        if (d[i].translucent) {
            sorted[out++] = d[i];
        }
    }
    free(d);
    return sorted;
}

static void seamless_backdrop_hook_standalone(G3dBackdrop *out)
{
    (void)seamless_world_fill_backdrop(out);
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void seamless_world_init(void)
{
    if (g_inited) {
        return;
    }
    subchunk_cache_init(&g_cache);
    memset(g_matrices, 0, sizeof g_matrices);
    memset(g_scenes, 0, sizeof g_scenes);
    g_meta_ctx = NULL;
    memset(&g_headers, 0, sizeof g_headers);
    g_matrix_tick = 0;
    g_active_slot = 0;
    g_scene_gen = 0;
    g_scene_valid = 0;
    g_last_sig = 0;
    g_active_subchunks = 0;
    g_total_tris = 0;
    g_pending_valid = 0;
    g_inited = 1;
}

void seamless_world_invalidate(void)
{
    g_last_sig = 0;
    g_scene_valid = 0;
    g_pending_valid = 0;
}

void seamless_world_shutdown(void)
{
    unsigned i;

    if (!g_inited) {
        return;
    }
    for (i = 0; i < SEAMLESS_SCENE_SLOTS; i++) {
        g3d_hw_backdrop_forget(&g_scenes[i]);
        bmap_free(&g_scenes[i]);
    }
    for (i = 0; i < SEAMLESS_MATRIX_CACHE_CAP; i++) {
        blob_free(&g_matrices[i].data);
        memset(&g_matrices[i], 0, sizeof g_matrices[i]);
    }
    blob_free(&g_headers);
    if (g_meta_ctx != NULL) {
        bmap_ctx_free(g_meta_ctx);
        g_meta_ctx = NULL;
    }
    subchunk_cache_shutdown(&g_cache);
    g_scene_valid = 0;
    g_last_sig = 0;
    g_active_subchunks = 0;
    g_total_tris = 0;
    g_pending_valid = 0;
    g_world_origin[0] = g_world_origin[1] = g_world_origin[2] = 0.0f;
    g_prev_n_regions = 0;
    g_inited = 0;
}

static void build_region_clip(const WorldRegionPlacement *regions, int n_regions,
                              int r, SubchunkClip *clip)
{
    const WorldRegionPlacement *reg = &regions[r];
    int k, split_m0 = 0;

    memset(clip, 0, sizeof *clip);
    if (reg->matrix_id == 0u) {
        for (k = 0; k < n_regions; k++) {
            if (k != r && regions[k].matrix_id == 0u) {
                split_m0 = 1;
                break;
            }
        }
    }

    if (reg->matrix_id != 0u || split_m0) {
        clip->has_min_x = reg->has_clip_min_x;
        clip->has_max_x = reg->has_clip_max_x;
        clip->has_min_z = reg->has_clip_min_z;
        clip->has_max_z = reg->has_clip_max_z;
        clip->min_x = reg->clip_min_x;
        clip->max_x = reg->clip_max_x;
        clip->min_z = reg->clip_min_z;
        clip->max_z = reg->clip_max_z;
        return;
    }

    /* Single M0 overworld with attached finite sub-matrices (e.g. Nimbasa Ferris
     * Wheel, Dreamyard, Pinwheel Inner, Moor of Icirrus, Abundant Shrine,
     * Lostlorn Forest): cut ONLY each neighbor's finite 2D footprint out of M0
     * so the rest of the city/overworld stays 100% intact. */
    for (k = 0; k < n_regions && clip->n_cutouts < 4u; k++) {
        const WorldRegionPlacement *nb = &regions[k];
        const MatrixEntry *nb_mat;
        float bx0, bx1, bz0, bz1;

        if (k == r || nb->matrix_id == 0u) {
            continue;
        }
        nb_mat = get_matrix(nb->matrix_id);
        if (nb_mat == NULL) {
            continue;
        }
        bx0 = (nb->has_clip_min_x ? nb->clip_min_x : 0.0f) + (nb->offset_x - reg->offset_x);
        bx1 = (nb->has_clip_max_x ? nb->clip_max_x : (float)nb_mat->w * SUBCHUNK_BLOCK_UNITS) + (nb->offset_x - reg->offset_x);
        bz0 = (nb->has_clip_min_z ? nb->clip_min_z : 0.0f) + (nb->offset_z - reg->offset_z);
        bz1 = (nb->has_clip_max_z ? nb->clip_max_z : (float)nb_mat->h * SUBCHUNK_BLOCK_UNITS) + (nb->offset_z - reg->offset_z);
        if (bx1 > bx0 && bz1 > bz0) {
            clip->cutouts[clip->n_cutouts].min_x = bx0;
            clip->cutouts[clip->n_cutouts].max_x = bx1;
            clip->cutouts[clip->n_cutouts].min_z = bz0;
            clip->cutouts[clip->n_cutouts].max_z = bz1;
            clip->n_cutouts++;
        }
    }
}

int seamless_world_update(uint16_t active_zone, uint16_t active_matrix,
                          float player_x, float player_y, float player_z,
                          int season, int hour, int minute)
{
    WorldRegionPlacement regions[WORLD_MAX_VISIBLE_REGIONS];
    VisSub vis[SEAMLESS_MAX_VISIBLE_SUBS];
    unsigned n_vis = 0u;
    int n_regions, r;
    uint16_t light_bucket;
    uint64_t sig;
    unsigned next_slot, i, active_subs = 0u;
    SceneMerger merger;
    BmapVertex *out_v = NULL;
    unsigned out_nv = 0u, out_vcap = 0u;
    BmapDraw *out_d = NULL;
    unsigned out_nd = 0u, out_dcap = 0u;
    uint8_t active_clear[3] = { 150u, 190u, 235u };
    uint8_t active_fog[3] = { 150u, 190u, 235u };
    int active_outdoors = 1;
    int have_active_sky = 0;
    BmapScene *sc;

    (void)player_y;

    if (!g_inited) {
        seamless_world_init();
    }

    n_regions = world_graph_resolve_regions(active_zone, active_matrix,
                                            player_x, player_z,
                                            regions, WORLD_MAX_VISIBLE_REGIONS);
    if (n_regions <= 0) {
        g_scene_valid = 0;
        g_pending_valid = 0;
        g_active_subchunks = 0;
        g_total_tris = 0;
        return 0;
    }
    if (n_regions > WORLD_MAX_VISIBLE_REGIONS) {
        n_regions = WORLD_MAX_VISIBLE_REGIONS;
    }

    /* Maintain canonical world-space anchor across seamless region rebases. */
    if (g_prev_n_regions > 0 &&
        (g_prev_regions[0].zone_id != active_zone || g_prev_regions[0].matrix_id != active_matrix)) {
        int found = 0;
        for (r = 1; r < g_prev_n_regions; r++) {
            if (g_prev_regions[r].zone_id == active_zone &&
                g_prev_regions[r].matrix_id == active_matrix) {
                g_world_origin[0] += g_prev_regions[r].offset_x;
                g_world_origin[1] += g_prev_regions[r].offset_y;
                g_world_origin[2] += g_prev_regions[r].offset_z;
                found = 1;
                break;
            }
        }
        if (!found) {
            g_world_origin[0] = g_world_origin[1] = g_world_origin[2] = 0.0f;
        }
    }
    memcpy(g_prev_regions, regions, (size_t)n_regions * sizeof(regions[0]));
    g_prev_n_regions = n_regions;

    {
        int h_clamped = hour < 0 ? 0 : (hour % 24);
        int m_clamped = minute < 0 ? 0 : (minute % 60);

        light_bucket = (uint16_t)((h_clamped * 60 + m_clamped) / 15);
    }

    /* Order-independent signature over canonical (subchunk + world offset + clip)
     * so rebasing between already-visible regions hits the fast path (0 VBO rebuild). */
    sig = 14695981039346656037ULL;
    sig = fnv1a_u64(sig, &season, sizeof season);
    sig = fnv1a_u64(sig, &light_bucket, sizeof light_bucket);

    /* Collect visible sub-chunks across all resolved regions and hash visibility. */
    for (r = 0; r < n_regions; r++) {
        const WorldRegionPlacement *reg = &regions[r];
        const MatrixEntry *mat = get_matrix(reg->matrix_id);
        const uint16_t reg_area = zone_area_id(reg->zone_id);
        float lpx, lpz;
        int cx_min, cx_max, cz_min, cz_max, cx, cz;
        Buf mb;

        if (mat == NULL) {
            continue;
        }
        mb = bb_of(&mat->data);
        lpx = player_x - reg->offset_x;
        lpz = player_z - reg->offset_z;

        cx_min = (int)floorf((lpx - SEAMLESS_RENDER_RADIUS) / SUBCHUNK_BLOCK_UNITS);
        cx_max = (int)floorf((lpx + SEAMLESS_RENDER_RADIUS) / SUBCHUNK_BLOCK_UNITS);
        cz_min = (int)floorf((lpz - SEAMLESS_RENDER_RADIUS) / SUBCHUNK_BLOCK_UNITS);
        cz_max = (int)floorf((lpz + SEAMLESS_RENDER_RADIUS) / SUBCHUNK_BLOCK_UNITS);
        if (cx_min < 0) cx_min = 0;
        if (cz_min < 0) cz_min = 0;
        if (cx_max >= (int)mat->w) cx_max = (int)mat->w - 1;
        if (cz_max >= (int)mat->h) cz_max = (int)mat->h - 1;

        for (cz = cz_min; cz <= cz_max; cz++) {
            for (cx = cx_min; cx <= cx_max; cx++) {
                const unsigned cell = (unsigned)cz * mat->w + (unsigned)cx;
                const uint32_t block_id = rd32(mb, 8u + (size_t)cell * 4u);
                uint16_t area_id = reg_area;
                unsigned q;

                if (block_id == NO_CHUNK) {
                    continue;
                }
                if (mat->mode == 1u &&
                    8u + (size_t)mat->w * (size_t)mat->h * 8u <= mb.n) {
                    const uint32_t cell_zone = rd32(mb, 8u + (size_t)mat->w * (size_t)mat->h * 4u + (size_t)cell * 4u);

                    if (cell_zone != 0xFFFFFFFFu && cell_zone <= 0xFFFFu) {
                        area_id = zone_area_id((uint16_t)cell_zone);
                    }
                }

                SubchunkClip rclip;
                build_region_clip(regions, n_regions, r, &rclip);

                for (q = 0u; q < SUBCHUNK_PER_BLOCK; q++) {
                    const float sx0 = (float)cx * SUBCHUNK_BLOCK_UNITS + (float)(q & 1u) * SUBCHUNK_UNITS;
                    const float sx1 = sx0 + SUBCHUNK_UNITS;
                    const float sz0 = (float)cz * SUBCHUNK_BLOCK_UNITS + (float)((q >> 1u) & 1u) * SUBCHUNK_UNITS;
                    const float sz1 = sz0 + SUBCHUNK_UNITS;
                    const float dx = lpx < sx0 ? (sx0 - lpx) : (lpx > sx1 ? (lpx - sx1) : 0.0f);
                    const float dz = lpz < sz0 ? (sz0 - lpz) : (lpz > sz1 ? (lpz - sz1) : 0.0f);

                    if (dx > SEAMLESS_RENDER_RADIUS || dz > SEAMLESS_RENDER_RADIUS) {
                        continue;
                    }
                    if (rclip.has_min_x && sx1 < rclip.min_x) continue;
                    if (rclip.has_max_x && sx0 > rclip.max_x) continue;
                    if (rclip.has_min_z && sz1 < rclip.min_z) continue;
                    if (rclip.has_max_z && sz0 > rclip.max_z) continue;

                    if (n_vis < SEAMLESS_MAX_VISIBLE_SUBS) {
                        VisSub *vs = &vis[n_vis++];
                        const float wx = reg->offset_x + g_world_origin[0];
                        const float wy = reg->offset_y + g_world_origin[1];
                        const float wz = reg->offset_z + g_world_origin[2];
                        uint64_t sh = 14695981039346656037ULL;

                        vs->reg_idx = (uint8_t)r;
                        vs->q = (uint8_t)q;
                        vs->matrix_id = reg->matrix_id;
                        vs->area_id = area_id;
                        vs->cx = cx;
                        vs->cz = cz;
                        vs->block_id = block_id;

                        sh = fnv1a_u64(sh, &vs->q, sizeof vs->q);
                        sh = fnv1a_u64(sh, &vs->matrix_id, sizeof vs->matrix_id);
                        sh = fnv1a_u64(sh, &vs->area_id, sizeof vs->area_id);
                        sh = fnv1a_u64(sh, &vs->cx, sizeof vs->cx);
                        sh = fnv1a_u64(sh, &vs->cz, sizeof vs->cz);
                        sh = fnv1a_u64(sh, &vs->block_id, sizeof vs->block_id);
                        sh = fnv1a_u64(sh, &wx, sizeof wx);
                        sh = fnv1a_u64(sh, &wy, sizeof wy);
                        sh = fnv1a_u64(sh, &wz, sizeof wz);
                        sh = fnv1a_u64(sh, &rclip, sizeof rclip);
                        sig ^= sh;
                    }
                }
            }
        }
    }

    if (n_vis == 0u) {
        g_scene_valid = 0;
        g_pending_valid = 0;
        g_active_subchunks = 0;
        g_total_tris = 0;
        return 0;
    }

    /* Fast path: visible sub-chunk set & lighting unchanged -> keep static GPU VBO. */
    if (g_scene_valid && sig == g_last_sig) {
        return 1;
    }

    /* Slow path: rebuild unified BmapScene into the next ring-buffer slot. */
    memset(&merger, 0, sizeof merger);

    i = 0u;
    while (i < n_vis) {
        const VisSub *first = &vis[i];
        const WorldRegionPlacement *reg = &regions[first->reg_idx];
        SubchunkBlockKey key;
        const SubchunkBlock *blk;
        SubchunkClip clip;
        int *tex_remap = NULL;
        unsigned short *uva_remap = NULL;
        unsigned short *pat_remap = NULL;
        unsigned j, end;

        /* Group consecutive sub-chunks belonging to the same (reg_idx, cx, cz). */
        end = i + 1u;
        while (end < n_vis &&
               vis[end].reg_idx == first->reg_idx &&
               vis[end].cx == first->cx &&
               vis[end].cz == first->cz) {
            end++;
        }

        key.matrix_id = first->matrix_id;
        key.area_id = first->area_id;
        key.block_id = first->block_id;
        key.season = (uint8_t)(season & 3);
        key.light_bucket = light_bucket;

        blk = subchunk_cache_get(&g_cache, &key, hour, minute);
        if (blk == NULL) {
            i = end;
            continue;
        }

        if (!have_active_sky && first->reg_idx == 0u) {
            memcpy(active_clear, blk->clear, 3u);
            memcpy(active_fog, blk->fog, 3u);
            active_outdoors = blk->outdoors;
            have_active_sky = 1;
        }

        if (blk->nt > 0u) {
            tex_remap = (int *)malloc((size_t)blk->nt * sizeof(int));
            if (tex_remap == NULL) {
                i = end;
                continue;
            }
            for (j = 0; j < blk->nt; j++) {
                tex_remap[j] = merger_add_tex(&merger, &blk->t[j], blk->tex_hash[j]);
            }
        }
        if (blk->nuva > 0u) {
            uva_remap = (unsigned short *)malloc((size_t)blk->nuva * sizeof(unsigned short));
            if (uva_remap != NULL) {
                for (j = 0; j < blk->nuva; j++) {
                    uva_remap[j] = merger_add_uva(&merger, &blk->uva[j]);
                }
            }
        }
        if (blk->npat > 0u) {
            pat_remap = (unsigned short *)malloc((size_t)blk->npat * sizeof(unsigned short));
            if (pat_remap != NULL) {
                for (j = 0; j < blk->npat; j++) {
                    pat_remap[j] = merger_add_pat(&merger, &blk->pat[j], tex_remap, blk->nt);
                }
            }
        }

        build_region_clip(regions, n_regions, (int)first->reg_idx, &clip);

        for (j = i; j < end; j++) {
            const Subchunk *sub = &blk->sub[vis[j].q];
            const float bx0 = (float)first->cx * SUBCHUNK_BLOCK_UNITS;
            const float bz0 = (float)first->cz * SUBCHUNK_BLOCK_UNITS;
            unsigned tris;

            tris = subchunk_filter_clip(sub, bx0, bz0,
                                        reg->offset_x + g_world_origin[0],
                                        reg->offset_y + g_world_origin[1],
                                        reg->offset_z + g_world_origin[2],
                                        &clip, tex_remap, uva_remap, pat_remap,
                                        &out_v, &out_nv, &out_vcap,
                                        &out_d, &out_nd, &out_dcap);
            if (tris > 0u) {
                active_subs++;
            }
        }

        free(tex_remap);
        free(uva_remap);
        free(pat_remap);
        i = end;
    }

    if (out_nv == 0u || out_nd == 0u) {
        free(out_v);
        free(out_d);
        merger_free(&merger);
        g_scene_valid = 0;
        g_active_subchunks = 0;
        g_total_tris = 0;
        return 0;
    }

    out_d = partition_draws(out_d, out_nd);

    next_slot = (g_active_slot + 1u) % SEAMLESS_SCENE_SLOTS;
    sc = &g_scenes[next_slot];
    g3d_hw_backdrop_forget(sc);
    bmap_free(sc);

    sc->v = out_v;
    sc->nv = out_nv;
    sc->d = out_d;
    sc->nd = out_nd;
    sc->t = merger.t;
    sc->nt = merger.nt;
    sc->uva = merger.uva;
    sc->nuva = merger.nuva;
    sc->pat = merger.pat;
    sc->npat = merger.npat;
    sc->place_k = 1.0f;
    sc->outdoors = active_outdoors;
    memcpy(sc->clear, active_clear, 3u);
    memcpy(sc->fog, active_fog, 3u);
    sc->tex_gen = bmap_tex_gen();

    free(merger.t_hash);

    sc->bound = (float (*)[4])malloc((size_t)sc->nd * sizeof *sc->bound);
    if (sc->bound != NULL) {
        bmap_draw_bounds(sc, sc->bound);
        sc->n_bound = sc->nd;
    }

    g_active_slot = next_slot;
    if (++g_scene_gen == 0u) {
        g_scene_gen = 1u;
    }
    g_scene_valid = 1;
    g_last_sig = sig;
    g_active_subchunks = active_subs;
    g_total_tris = out_nv / 3u;
    return 1;
}

void seamless_world_submit(const SeamlessWorldCamera *cam)
{
    if (cam == NULL || !g_scene_valid) {
        g_pending_valid = 0;
        return;
    }
    g_pending_cam = *cam;
    g_pending_cam.eye[0]    += g_world_origin[0];
    g_pending_cam.eye[1]    += g_world_origin[1];
    g_pending_cam.eye[2]    += g_world_origin[2];
    g_pending_cam.target[0] += g_world_origin[0];
    g_pending_cam.target[1] += g_world_origin[1];
    g_pending_cam.target[2] += g_world_origin[2];
    g_pending_valid = 1;

#if defined(__GNUC__) || defined(__clang__)
    if (eidos_backdrop_hook_on != NULL) {
        eidos_backdrop_hook_on();
        return;
    }
#endif
    g3d_hw_set_backdrop_hook(seamless_backdrop_hook_standalone);
}

void seamless_world_clear_pending(void)
{
    g_pending_valid = 0;
}

int seamless_world_fill_backdrop(G3dBackdrop *out)
{
    const BmapScene *sc;

    if (out == NULL || !g_pending_valid || !g_scene_valid) {
        return 0;
    }
    /* Keep g_pending_valid alive across 60fps interpolated frames until the
     * field exits or switches to a non-seamless zone (prevents 1-frame sky
     * flash when hw3d renders between two 30fps field ticks). */
    sc = &g_scenes[g_active_slot];
    if (sc->nv == 0u || sc->nd == 0u) {
        return 0;
    }

    out->valid = 1u;
    memcpy(out->eye, g_pending_cam.eye, sizeof out->eye);
    memcpy(out->target, g_pending_cam.target, sizeof out->target);
    memcpy(out->up, g_pending_cam.up, sizeof out->up);
    out->fovy_sin = g_pending_cam.fovy_sin;
    out->fovy_cos = g_pending_cam.fovy_cos;
    out->aspect = g_pending_cam.aspect;
    out->znear = g_pending_cam.znear;
    out->zfar = g_pending_cam.zfar;
    out->scene = sc;
    out->scene_gen = g_scene_gen;
    memcpy(out->sky, sc->clear, sizeof out->sky);
    out->n_poke = 0u;
    out->n_clear = 0u;
    out->front_only = 0u;
    return 1;
}

void seamless_world_stats(unsigned *active_subchunks, unsigned *cached_subchunks,
                          unsigned *total_tris)
{
    unsigned c_subs = 0u;

    subchunk_cache_stats(&g_cache, NULL, &c_subs, NULL, NULL);
    if (active_subchunks != NULL) *active_subchunks = g_active_subchunks;
    if (cached_subchunks != NULL) *cached_subchunks = c_subs;
    if (total_tris != NULL) *total_tris = g_total_tris;
}
