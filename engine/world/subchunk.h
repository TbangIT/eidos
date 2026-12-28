/*
 * engine/world/subchunk.h -- 2x2 (16x16-tile) sub-chunk decomposition,
 * exact portal clip-plane filtering, and fixed-cap LRU geometry cache
 * for the Seamless Overworld GPU streamer.
 */

#ifndef EIDOS_ENGINE_WORLD_SUBCHUNK_H
#define EIDOS_ENGINE_WORLD_SUBCHUNK_H

#include <stdint.h>
#include "bmap.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SUBCHUNK_TILES
#define SUBCHUNK_TILES 16
#endif
#ifndef SUBCHUNK_UNITS
#define SUBCHUNK_UNITS (SUBCHUNK_TILES * 16.0f) /* 256.0f map units */
#endif

#define SUBCHUNK_BLOCK_UNITS 512.0f /* 32x32 tiles = 512x512 map units */
#define SUBCHUNK_PER_BLOCK   4      /* 2x2 quadrants per DS map block  */
#define SUBCHUNK_CACHE_CAP   128    /* 128 blocks = 512 sub-chunks     */

typedef struct SubchunkBlockKey {
    uint16_t matrix_id;
    uint16_t area_id;
    uint32_t block_id;
    uint8_t  season;
    uint16_t light_bucket;
} SubchunkBlockKey;

typedef struct SubchunkClip {
    uint8_t has_min_x;
    uint8_t has_max_x;
    uint8_t has_min_z;
    uint8_t has_max_z;
    float   min_x; /* Region-local map units */
    float   max_x;
    float   min_z;
    float   max_z;
    uint8_t n_cutouts;
    struct {
        float min_x, max_x, min_z, max_z;
    } cutouts[4];
} SubchunkClip;

typedef struct Subchunk {
    float       min_x, min_y, min_z;
    float       max_x, max_y, max_z;
    BmapVertex *v;
    unsigned    nv;
    BmapDraw   *d;
    unsigned    nd;
} Subchunk;

typedef struct SubchunkBlock {
    SubchunkBlockKey key;
    BmapTexture     *t;
    uint64_t        *tex_hash;
    unsigned         nt;
    BmapUvAnim      *uva;
    unsigned         nuva;
    BmapPatAnim     *pat;
    unsigned         npat;
    uint8_t          clear[3];
    uint8_t          fog[3];
    int              outdoors;
    Subchunk         sub[SUBCHUNK_PER_BLOCK]; /* index = (qz << 1) | qx */
    uint64_t         last_used;
    uint8_t          valid;
} SubchunkBlock;

typedef struct SubchunkCache {
    SubchunkBlock slots[SUBCHUNK_CACHE_CAP];
    uint64_t      tick;
    uint64_t      hits;
    uint64_t      misses;
    void         *loader_ctx; /* Persistent engine/world/map Ctx */
    int           loader_season;
} SubchunkCache;

void subchunk_cache_init(SubchunkCache *cache);
void subchunk_cache_shutdown(SubchunkCache *cache);
void subchunk_cache_clear(SubchunkCache *cache);

/* Fetches (or decodes and caches) a 32x32-tile DS map block split into 2x2
 * sub-chunks in block-local coordinates [0..512, y, 0..512].
 * Returns NULL on decode failure. */
const SubchunkBlock *subchunk_cache_get(SubchunkCache *cache,
                                        const SubchunkBlockKey *key,
                                        int hour, int minute);

void subchunk_cache_stats(const SubchunkCache *cache,
                          unsigned *cached_blocks,
                          unsigned *cached_subchunks,
                          uint64_t *hits, uint64_t *misses);

/* Splits block-local draws and vertices into 2x2 sub-chunks (16x16 tiles each)
 * with exact per-sub-chunk AABBs. Returns 0 on success, -1 on OOM. */
int  subchunk_split_draws(const BmapVertex *v, unsigned nv,
                          const BmapDraw *d, unsigned nd,
                          Subchunk out[SUBCHUNK_PER_BLOCK]);

void subchunk_free(Subchunk *sc);
void subchunk_block_free(SubchunkBlock *blk);

/* Fast AABB clip tests in region-local coordinates. */
int  subchunk_aabb_clipped(const Subchunk *sc, float block_x0, float block_z0,
                           const SubchunkClip *clip);
int  subchunk_aabb_inside(const Subchunk *sc, float block_x0, float block_z0,
                          const SubchunkClip *clip);

/* Filters triangles of `sc` by exact centroid against `clip` in region-local
 * space, translates retained vertices and billboard pivots by
 * (block_x0 + offset_x, offset_y, block_z0 + offset_z), remaps texture/anim
 * indices (if remap tables are non-NULL), and appends to dynamic output arrays.
 * Returns the number of retained triangles. */
unsigned subchunk_filter_clip(const Subchunk *sc,
                              float block_x0, float block_z0,
                              float offset_x, float offset_y, float offset_z,
                              const SubchunkClip *clip,
                              const int *tex_remap,
                              const unsigned short *uva_remap,
                              const unsigned short *pat_remap,
                              BmapVertex **out_v, unsigned *out_nv, unsigned *out_vcap,
                              BmapDraw **out_d, unsigned *out_nd, unsigned *out_dcap);

#ifdef __cplusplus
}
#endif

#endif /* EIDOS_ENGINE_WORLD_SUBCHUNK_H */
