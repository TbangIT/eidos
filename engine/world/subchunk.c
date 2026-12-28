/*
 * engine/world/subchunk.c -- 2x2 (16x16-tile) sub-chunk decomposition,
 * exact portal clip-plane filtering, and fixed-cap LRU geometry cache.
 */

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "subchunk.h"
#include "map/map.h"

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static uint64_t fnv1a_bytes(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t i;

    for (i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t hash_texture(const BmapTexture *t)
{
    uint64_t h = 14695981039346656037ULL;
    uint8_t meta[4];

    h = fnv1a_bytes(h, &t->w, sizeof t->w);
    h = fnv1a_bytes(h, &t->h, sizeof t->h);
    meta[0] = t->repeat_s;
    meta[1] = t->repeat_t;
    meta[2] = t->flip_s;
    meta[3] = t->flip_t;
    h = fnv1a_bytes(h, meta, sizeof meta);
    if (t->rgba != NULL && t->w > 0 && t->h > 0) {
        h = fnv1a_bytes(h, t->rgba, (size_t)t->w * (size_t)t->h * 4u);
    }
    return h ? h : 1ULL;
}

static int key_equal(const SubchunkBlockKey *a, const SubchunkBlockKey *b)
{
    return a->matrix_id == b->matrix_id &&
           a->area_id == b->area_id &&
           a->block_id == b->block_id &&
           a->season == b->season &&
           a->light_bucket == b->light_bucket;
}

/* Releases only per-block scratch arrays on a persistent Ctx, keeping open
 * NARC archives (arcs), area_file, parsed Area building sets, and ground
 * texture sets (tsets) warm across consecutive block decodes. */
static void ctx_reset_block(Ctx *c)
{
    size_t i;

    for (i = 0; i < c->nents; i++) {
        free(c->ents[i].rgba);
    }
    free(c->ents);
    c->ents = NULL;
    c->nents = 0;
    c->ent_cap = 0;

    for (i = 0; c->tex != NULL && i < c->ntex; i++) {
        free(c->tex[i].rgba);
    }
    free(c->tex);
    c->tex = NULL;
    c->ntex = 0;
    c->tex_cap = 0;

    free(c->texrefs);
    c->texrefs = NULL;

    free(c->v);
    c->v = NULL;
    c->nv = 0;
    c->vcap = 0;

    free(c->tag);
    c->tag = NULL;
    c->ntag = 0;
    c->tcap = 0;

    free(c->gt);
    c->gt = NULL;
    c->ngt = 0;
    c->gcap = 0;

    free(c->wet);
    c->wet = NULL;
    c->nwet = 0;
    c->wetcap = 0;

    free(c->walk);
    c->walk = NULL;
    c->nwalk = 0;
    c->walk_cap = 0;

    for (i = 0; c->uva != NULL && i < c->nuva; i++) {
        free(c->uva[i].m);
    }
    free(c->uva);
    c->uva = NULL;
    c->nuva = 0;
    c->uva_cap = 0;

    free((void *)c->uva_key);
    c->uva_key = NULL;

    for (i = 0; c->pat != NULL && i < c->npat; i++) {
        free(c->pat[i].tex);
    }
    free(c->pat);
    c->pat = NULL;
    c->npat = 0;
    c->pat_cap = 0;

    free(c->pat_key);
    c->pat_key = NULL;

    c->obj = 0;
    c->cur_far = 0;
    c->cur_bob = 0;
    c->cur_mount = 0;
    c->has_mount = 0;
    c->bob_n = 0;
}

static void ctx_flush_areas(Ctx *c)
{
    unsigned i;

    for (i = 0; i < c->nareas; i++) {
        bmap_area_free(&c->areas[i]);
    }
    c->nareas = 0;
}

static void ctx_flush_tsets(Ctx *c)
{
    unsigned i;

    for (i = 0; i < c->ntsets; i++) {
        blob_free(&c->tsets[i]);
    }
    c->ntsets = 0;
}

/* ------------------------------------------------------------------ */
/* Sub-chunk lifecycle & 2x2 decomposition                             */
/* ------------------------------------------------------------------ */

void subchunk_free(Subchunk *sc)
{
    if (sc == NULL) {
        return;
    }
    free(sc->v);
    free(sc->d);
    memset(sc, 0, sizeof *sc);
}

void subchunk_block_free(SubchunkBlock *blk)
{
    unsigned i;

    if (blk == NULL) {
        return;
    }
    for (i = 0; i < SUBCHUNK_PER_BLOCK; i++) {
        subchunk_free(&blk->sub[i]);
    }
    for (i = 0; i < blk->nt; i++) {
        free(blk->t[i].rgba);
    }
    free(blk->t);
    free(blk->tex_hash);
    for (i = 0; i < blk->nuva; i++) {
        free(blk->uva[i].m);
    }
    free(blk->uva);
    for (i = 0; i < blk->npat; i++) {
        free(blk->pat[i].tex);
    }
    free(blk->pat);
    memset(blk, 0, sizeof *blk);
}

int subchunk_split_draws(const BmapVertex *v, unsigned nv,
                         const BmapDraw *d, unsigned nd,
                         Subchunk out[SUBCHUNK_PER_BLOCK])
{
    unsigned q_tris[SUBCHUNK_PER_BLOCK] = { 0, 0, 0, 0 };
    unsigned q_draws[SUBCHUNK_PER_BLOCK] = { 0, 0, 0, 0 };
    unsigned i, k, q;

    memset(out, 0, SUBCHUNK_PER_BLOCK * sizeof out[0]);

    /* Pass 1: count triangles and draw runs per 16x16-tile quadrant. */
    for (i = 0; i < nd; i++) {
        const BmapDraw *dr = &d[i];
        uint8_t seen[SUBCHUNK_PER_BLOCK] = { 0, 0, 0, 0 };

        if (dr->first >= nv) {
            continue;
        }
        for (k = 0; k + 2u < dr->count && dr->first + k + 2u < nv; k += 3u) {
            const BmapVertex *tri = &v[dr->first + k];
            const float cx = (tri[0].x + tri[1].x + tri[2].x) * (1.0f / 3.0f);
            const float cz = (tri[0].z + tri[1].z + tri[2].z) * (1.0f / 3.0f);
            const unsigned qx = cx >= SUBCHUNK_UNITS ? 1u : 0u;
            const unsigned qz = cz >= SUBCHUNK_UNITS ? 1u : 0u;

            q = (qz << 1u) | qx;
            q_tris[q]++;
            if (!seen[q]) {
                seen[q] = 1u;
                q_draws[q]++;
            }
        }
    }

    /* Allocate exact buffers for each quadrant. */
    for (q = 0; q < SUBCHUNK_PER_BLOCK; q++) {
        if (q_tris[q] > 0u) {
            out[q].v = (BmapVertex *)malloc((size_t)q_tris[q] * 3u * sizeof(BmapVertex));
            out[q].d = (BmapDraw *)malloc((size_t)q_draws[q] * sizeof(BmapDraw));
            if (out[q].v == NULL || out[q].d == NULL) {
                for (i = 0; i <= q; i++) {
                    subchunk_free(&out[i]);
                }
                return -1;
            }
            out[q].min_x = FLT_MAX;
            out[q].min_y = FLT_MAX;
            out[q].min_z = FLT_MAX;
            out[q].max_x = -FLT_MAX;
            out[q].max_y = -FLT_MAX;
            out[q].max_z = -FLT_MAX;
        } else {
            const float x0 = (float)(q & 1u) * SUBCHUNK_UNITS;
            const float z0 = (float)((q >> 1u) & 1u) * SUBCHUNK_UNITS;

            out[q].min_x = x0;
            out[q].max_x = x0 + SUBCHUNK_UNITS;
            out[q].min_y = 0.0f;
            out[q].max_y = 0.0f;
            out[q].min_z = z0;
            out[q].max_z = z0 + SUBCHUNK_UNITS;
        }
    }

    /* Pass 2: populate each quadrant's vertices, draw runs, and exact AABB. */
    for (i = 0; i < nd; i++) {
        const BmapDraw *dr = &d[i];
        int draw_idx[SUBCHUNK_PER_BLOCK] = { -1, -1, -1, -1 };

        if (dr->first >= nv) {
            continue;
        }
        for (k = 0; k + 2u < dr->count && dr->first + k + 2u < nv; k += 3u) {
            const BmapVertex *tri = &v[dr->first + k];
            const float cx = (tri[0].x + tri[1].x + tri[2].x) * (1.0f / 3.0f);
            const float cz = (tri[0].z + tri[1].z + tri[2].z) * (1.0f / 3.0f);
            const unsigned qx = cx >= SUBCHUNK_UNITS ? 1u : 0u;
            const unsigned qz = cz >= SUBCHUNK_UNITS ? 1u : 0u;
            Subchunk *sc;
            BmapDraw *dst_d;
            unsigned j;

            q = (qz << 1u) | qx;
            sc = &out[q];
            if (draw_idx[q] < 0) {
                draw_idx[q] = (int)sc->nd;
                dst_d = &sc->d[sc->nd++];
                *dst_d = *dr;
                dst_d->first = sc->nv;
                dst_d->count = 0u;
            } else {
                dst_d = &sc->d[draw_idx[q]];
            }
            for (j = 0; j < 3u; j++) {
                const BmapVertex *vt = &tri[j];

                sc->v[sc->nv++] = *vt;
                if (vt->x < sc->min_x) sc->min_x = vt->x;
                if (vt->x > sc->max_x) sc->max_x = vt->x;
                if (vt->y < sc->min_y) sc->min_y = vt->y;
                if (vt->y > sc->max_y) sc->max_y = vt->y;
                if (vt->z < sc->min_z) sc->min_z = vt->z;
                if (vt->z > sc->max_z) sc->max_z = vt->z;
            }
            dst_d->count += 3u;
        }
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* Portal clip-plane filtering                                         */
/* ------------------------------------------------------------------ */

int subchunk_aabb_clipped(const Subchunk *sc, float block_x0, float block_z0,
                          const SubchunkClip *clip)
{
    unsigned c;

    if (sc == NULL || sc->nv == 0u) {
        return 1;
    }
    if (clip == NULL) {
        return 0;
    }
    if (clip->has_min_x && (sc->max_x + block_x0) < clip->min_x) return 1;
    if (clip->has_max_x && (sc->min_x + block_x0) > clip->max_x) return 1;
    if (clip->has_min_z && (sc->max_z + block_z0) < clip->min_z) return 1;
    if (clip->has_max_z && (sc->min_z + block_z0) > clip->max_z) return 1;
    for (c = 0u; c < clip->n_cutouts && c < 4u; c++) {
        if ((sc->min_x + block_x0) >= clip->cutouts[c].min_x &&
            (sc->max_x + block_x0) <= clip->cutouts[c].max_x &&
            (sc->min_z + block_z0) >= clip->cutouts[c].min_z &&
            (sc->max_z + block_z0) <= clip->cutouts[c].max_z) {
            return 1;
        }
    }
    return 0;
}

int subchunk_aabb_inside(const Subchunk *sc, float block_x0, float block_z0,
                         const SubchunkClip *clip)
{
    unsigned c;

    if (clip == NULL) {
        return 1;
    }
    if (clip->has_min_x && (sc->min_x + block_x0) < clip->min_x) return 0;
    if (clip->has_max_x && (sc->max_x + block_x0) > clip->max_x) return 0;
    if (clip->has_min_z && (sc->min_z + block_z0) < clip->min_z) return 0;
    if (clip->has_max_z && (sc->max_z + block_z0) > clip->max_z) return 0;
    for (c = 0u; c < clip->n_cutouts && c < 4u; c++) {
        if ((sc->max_x + block_x0) > clip->cutouts[c].min_x &&
            (sc->min_x + block_x0) < clip->cutouts[c].max_x &&
            (sc->max_z + block_z0) > clip->cutouts[c].min_z &&
            (sc->min_z + block_z0) < clip->cutouts[c].max_z) {
            return 0;
        }
    }
    return 1;
}

static int ensure_verts(BmapVertex **buf, unsigned *cap, unsigned needed)
{
    unsigned ncap;
    BmapVertex *p;

    if (needed <= *cap) {
        return 0;
    }
    ncap = *cap ? *cap : 2048u;
    while (ncap < needed) {
        ncap = ncap < 65536u ? ncap * 2u : ncap + ncap / 2u;
    }
    p = (BmapVertex *)realloc(*buf, (size_t)ncap * sizeof(BmapVertex));
    if (p == NULL) {
        return -1;
    }
    *buf = p;
    *cap = ncap;
    return 0;
}

static int ensure_draws(BmapDraw **buf, unsigned *cap, unsigned needed)
{
    unsigned ncap;
    BmapDraw *p;

    if (needed <= *cap) {
        return 0;
    }
    ncap = *cap ? *cap : 128u;
    while (ncap < needed) {
        ncap *= 2u;
    }
    p = (BmapDraw *)realloc(*buf, (size_t)ncap * sizeof(BmapDraw));
    if (p == NULL) {
        return -1;
    }
    *buf = p;
    *cap = ncap;
    return 0;
}

static unsigned char lerp_u8(unsigned char a, unsigned char b, float t)
{
    float v = (float)a + ((float)b - (float)a) * t;
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (unsigned char)(v + 0.5f);
}

static BmapVertex lerp_vert(const BmapVertex *a, const BmapVertex *b, float t)
{
    BmapVertex out;
    out.x = a->x + (b->x - a->x) * t;
    out.y = a->y + (b->y - a->y) * t;
    out.z = a->z + (b->z - a->z) * t;
    out.u = a->u + (b->u - a->u) * t;
    out.v = a->v + (b->v - a->v) * t;
    out.r = lerp_u8(a->r, b->r, t);
    out.g = lerp_u8(a->g, b->g, t);
    out.b = lerp_u8(a->b, b->b, t);
    out.a = lerp_u8(a->a, b->a, t);
    out.obj = a->obj;
    return out;
}

/* Sutherland-Hodgman clip of convex polygon against a single axis-aligned
 * half-space: axis 0=X, 1=Z; keep_gt 1 => coord >= bound, 0 => coord <= bound. */
static unsigned clip_poly_plane(const BmapVertex *in, unsigned n_in,
                                BmapVertex *out, int axis, int keep_gt, float bound)
{
    unsigned i, n_out = 0u;

    if (n_in < 3u) {
        return 0u;
    }
    for (i = 0u; i < n_in; i++) {
        const BmapVertex *a = &in[i];
        const BmapVertex *b = &in[(i + 1u) % n_in];
        const float ca = axis == 0 ? a->x : a->z;
        const float cb = axis == 0 ? b->x : b->z;
        const float da = keep_gt ? (ca - bound) : (bound - ca);
        const float db = keep_gt ? (cb - bound) : (bound - cb);
        const int in_a = da >= 0.0f;
        const int in_b = db >= 0.0f;

        if (in_a) {
            out[n_out++] = *a;
            if (!in_b) {
                float denom = da - db;
                float t = denom != 0.0f ? (da / denom) : 0.0f;
                out[n_out++] = lerp_vert(a, b, t);
            }
        } else if (in_b) {
            float denom = db - da;
            float t = denom != 0.0f ? (-da / denom) : 0.0f;
            out[n_out++] = lerp_vert(a, b, t);
        }
    }
    return n_out;
}

static void emit_poly_minus_cutouts(const BmapVertex *poly, unsigned n,
                                    const SubchunkClip *clip, unsigned cut_idx,
                                    float block_x0, float block_z0,
                                    float tx, float ty, float tz,
                                    BmapVertex **out_v, unsigned *out_nv, unsigned *out_vcap,
                                    unsigned *draw_count, unsigned *retained_tris)
{
    if (n < 3u) {
        return;
    }
    while (cut_idx < clip->n_cutouts && cut_idx < 4u) {
        const float cx0 = clip->cutouts[cut_idx].min_x - block_x0;
        const float cx1 = clip->cutouts[cut_idx].max_x - block_x0;
        const float cz0 = clip->cutouts[cut_idx].min_z - block_z0;
        const float cz1 = clip->cutouts[cut_idx].max_z - block_z0;
        float pmin_x = poly[0].x, pmax_x = poly[0].x;
        float pmin_z = poly[0].z, pmax_z = poly[0].z;
        unsigned i;

        for (i = 1u; i < n; i++) {
            if (poly[i].x < pmin_x) pmin_x = poly[i].x;
            if (poly[i].x > pmax_x) pmax_x = poly[i].x;
            if (poly[i].z < pmin_z) pmin_z = poly[i].z;
            if (poly[i].z > pmax_z) pmax_z = poly[i].z;
        }
        if (pmax_x <= cx0 || pmin_x >= cx1 || pmax_z <= cz0 || pmin_z >= cz1) {
            cut_idx++;
            continue;
        }
        /* Exact 4-strip CSG difference: P \ [cx0,cx1]x[cz0,cz1] */
        {
            BmapVertex piece[10], rem1[10], rem2[10];
            unsigned np, nr1, nr2;

            np = clip_poly_plane(poly, n, piece, 0, 0, cx0);
            if (np >= 3u) {
                emit_poly_minus_cutouts(piece, np, clip, cut_idx + 1u, block_x0, block_z0,
                                        tx, ty, tz, out_v, out_nv, out_vcap, draw_count, retained_tris);
            }
            nr1 = clip_poly_plane(poly, n, rem1, 0, 1, cx0);
            if (nr1 < 3u) return;

            np = clip_poly_plane(rem1, nr1, piece, 0, 1, cx1);
            if (np >= 3u) {
                emit_poly_minus_cutouts(piece, np, clip, cut_idx + 1u, block_x0, block_z0,
                                        tx, ty, tz, out_v, out_nv, out_vcap, draw_count, retained_tris);
            }
            nr2 = clip_poly_plane(rem1, nr1, rem2, 0, 0, cx1);
            if (nr2 < 3u) return;

            np = clip_poly_plane(rem2, nr2, piece, 1, 0, cz0);
            if (np >= 3u) {
                emit_poly_minus_cutouts(piece, np, clip, cut_idx + 1u, block_x0, block_z0,
                                        tx, ty, tz, out_v, out_nv, out_vcap, draw_count, retained_tris);
            }
            np = clip_poly_plane(rem2, nr2, piece, 1, 1, cz1);
            if (np >= 3u) {
                emit_poly_minus_cutouts(piece, np, clip, cut_idx + 1u, block_x0, block_z0,
                                        tx, ty, tz, out_v, out_nv, out_vcap, draw_count, retained_tris);
            }
            return;
        }
    }

    if (ensure_verts(out_v, out_vcap, *out_nv + (n - 2u) * 3u) != 0) {
        return;
    }
    {
        unsigned f;
        for (f = 1u; f + 1u < n; f++) {
            BmapVertex v0 = poly[0];
            BmapVertex v1 = poly[f];
            BmapVertex v2 = poly[f + 1u];
            v0.x += tx; v0.y += ty; v0.z += tz;
            v1.x += tx; v1.y += ty; v1.z += tz;
            v2.x += tx; v2.y += ty; v2.z += tz;
            (*out_v)[(*out_nv)++] = v0;
            (*out_v)[(*out_nv)++] = v1;
            (*out_v)[(*out_nv)++] = v2;
            *draw_count += 3u;
            (*retained_tris)++;
        }
    }
}

unsigned subchunk_filter_clip(const Subchunk *sc,
                              float block_x0, float block_z0,
                              float offset_x, float offset_y, float offset_z,
                              const SubchunkClip *clip,
                              const int *tex_remap,
                              const unsigned short *uva_remap,
                              const unsigned short *pat_remap,
                              BmapVertex **out_v, unsigned *out_nv, unsigned *out_vcap,
                              BmapDraw **out_d, unsigned *out_nd, unsigned *out_dcap)
{
    const float tx = block_x0 + offset_x;
    const float ty = offset_y;
    const float tz = block_z0 + offset_z;
    const int full_in = subchunk_aabb_inside(sc, block_x0, block_z0, clip);
    unsigned retained_tris = 0u;
    unsigned i, k;

    if (subchunk_aabb_clipped(sc, block_x0, block_z0, clip)) {
        return 0u;
    }

    for (i = 0; i < sc->nd; i++) {
        const BmapDraw *src_d = &sc->d[i];
        unsigned draw_first = *out_nv;
        unsigned draw_count = 0u;

        if (src_d->count == 0u || src_d->first >= sc->nv) {
            continue;
        }
        if (ensure_verts(out_v, out_vcap, *out_nv + src_d->count) != 0) {
            break;
        }

        if (full_in) {
            for (k = 0; k + 2u < src_d->count && src_d->first + k + 2u < sc->nv; k += 3u) {
                unsigned j;

                for (j = 0; j < 3u; j++) {
                    BmapVertex vt = sc->v[src_d->first + k + j];

                    vt.x += tx;
                    vt.y += ty;
                    vt.z += tz;
                    (*out_v)[(*out_nv)++] = vt;
                }
                draw_count += 3u;
                retained_tris++;
            }
        } else {
            const float l_min_x = clip->min_x - block_x0;
            const float l_max_x = clip->max_x - block_x0;
            const float l_min_z = clip->min_z - block_z0;
            const float l_max_z = clip->max_z - block_z0;

            for (k = 0; k + 2u < src_d->count && src_d->first + k + 2u < sc->nv; k += 3u) {
                BmapVertex buf_a[8], buf_b[8];
                BmapVertex *poly = buf_a;
                unsigned n = 3u;

                buf_a[0] = sc->v[src_d->first + k + 0u];
                buf_a[1] = sc->v[src_d->first + k + 1u];
                buf_a[2] = sc->v[src_d->first + k + 2u];

                if (clip->has_min_x && n >= 3u) {
                    BmapVertex *dst = (poly == buf_a) ? buf_b : buf_a;
                    n = clip_poly_plane(poly, n, dst, 0, 1, l_min_x);
                    poly = dst;
                }
                if (clip->has_max_x && n >= 3u) {
                    BmapVertex *dst = (poly == buf_a) ? buf_b : buf_a;
                    n = clip_poly_plane(poly, n, dst, 0, 0, l_max_x);
                    poly = dst;
                }
                if (clip->has_min_z && n >= 3u) {
                    BmapVertex *dst = (poly == buf_a) ? buf_b : buf_a;
                    n = clip_poly_plane(poly, n, dst, 1, 1, l_min_z);
                    poly = dst;
                }
                if (clip->has_max_z && n >= 3u) {
                    BmapVertex *dst = (poly == buf_a) ? buf_b : buf_a;
                    n = clip_poly_plane(poly, n, dst, 1, 0, l_max_z);
                    poly = dst;
                }
                if (n < 3u) {
                    continue;
                }
                emit_poly_minus_cutouts(poly, n, clip, 0u, block_x0, block_z0,
                                        tx, ty, tz, out_v, out_nv, out_vcap,
                                        &draw_count, &retained_tris);
            }
        }

        if (draw_count > 0u) {
            BmapDraw dst_d;

            if (ensure_draws(out_d, out_dcap, *out_nd + 1u) != 0) {
                *out_nv = draw_first;
                break;
            }
            dst_d = *src_d;
            dst_d.first = draw_first;
            dst_d.count = draw_count;
            if (tex_remap != NULL && dst_d.tex >= 0) {
                dst_d.tex = tex_remap[dst_d.tex];
            }
            if (uva_remap != NULL && dst_d.uvanim > 0u) {
                dst_d.uvanim = uva_remap[dst_d.uvanim - 1u];
            }
            if (pat_remap != NULL && dst_d.patanim > 0u) {
                dst_d.patanim = pat_remap[dst_d.patanim - 1u];
            }
            if (dst_d.billboard != 0u) {
                dst_d.pivot[0] += tx;
                dst_d.pivot[1] += ty;
                dst_d.pivot[2] += tz;
            }
            (*out_d)[(*out_nd)++] = dst_d;
        }
    }

    return retained_tris;
}

/* ------------------------------------------------------------------ */
/* Fixed-cap LRU block geometry cache                                  */
/* ------------------------------------------------------------------ */

void subchunk_cache_init(SubchunkCache *cache)
{
    if (cache == NULL) {
        return;
    }
    memset(cache, 0, sizeof *cache);
    cache->loader_season = -1;
}

void subchunk_cache_clear(SubchunkCache *cache)
{
    unsigned i;

    if (cache == NULL) {
        return;
    }
    for (i = 0; i < SUBCHUNK_CACHE_CAP; i++) {
        if (cache->slots[i].valid) {
            subchunk_block_free(&cache->slots[i]);
        }
    }
    cache->tick = 0;
}

void subchunk_cache_shutdown(SubchunkCache *cache)
{
    if (cache == NULL) {
        return;
    }
    subchunk_cache_clear(cache);
    if (cache->loader_ctx != NULL) {
        bmap_ctx_free((Ctx *)cache->loader_ctx);
        cache->loader_ctx = NULL;
    }
    cache->loader_season = -1;
}

static Ctx *cache_ensure_loader(SubchunkCache *cache, int season)
{
    Ctx *c = (Ctx *)cache->loader_ctx;
    const int s = season & 3;

    if (c == NULL) {
        c = (Ctx *)calloc(1, sizeof *c);
        if (c == NULL) {
            return NULL;
        }
        if (bmap_read_flat("a/0/1/3", &c->area_file) != 0) {
            bmap_ctx_free(c);
            return NULL;
        }
        cache->loader_ctx = c;
        cache->loader_season = -1;
    }
    if (cache->loader_season != s) {
        ctx_flush_areas(c);
        c->season = s;
        cache->loader_season = s;
    }
    if (c->nareas >= 60u) {
        ctx_flush_areas(c);
    }
    if (c->ntsets >= 60u) {
        ctx_flush_tsets(c);
    }
    return c;
}

const SubchunkBlock *subchunk_cache_get(SubchunkCache *cache,
                                        const SubchunkBlockKey *key,
                                        int hour, int minute)
{
    unsigned i, victim_idx = 0u;
    uint64_t oldest = UINT64_MAX;
    SubchunkBlock *slot;
    Ctx *c;
    Area *ar;
    BmapScene tmp;

    if (cache == NULL || key == NULL || key->block_id == NO_CHUNK) {
        return NULL;
    }

    /* Cache lookup */
    for (i = 0; i < SUBCHUNK_CACHE_CAP; i++) {
        if (cache->slots[i].valid && key_equal(&cache->slots[i].key, key)) {
            cache->slots[i].last_used = ++cache->tick;
            cache->hits++;
            return &cache->slots[i];
        }
    }

    /* Cache miss: choose free or LRU victim slot */
    cache->misses++;
    for (i = 0; i < SUBCHUNK_CACHE_CAP; i++) {
        if (!cache->slots[i].valid) {
            victim_idx = i;
            break;
        }
        if (cache->slots[i].last_used < oldest) {
            oldest = cache->slots[i].last_used;
            victim_idx = i;
        }
    }

    c = cache_ensure_loader(cache, (int)key->season);
    if (c == NULL) {
        return NULL;
    }

    ctx_reset_block(c);
    for (i = 0; i < g_bmap_ndones; i++) {
        g_bmap_dones[i].owner = NULL;
    }

    ar = bmap_area_get(c, key->area_id);
    if (ar == NULL) {
        ctx_reset_block(c);
        return NULL;
    }
    bmap_load_lights(c, ar->light_type, hour, minute);

    /* Decode canonical block-local geometry at cell (0, 0) -> [0..512, y, 0..512]. */
    c->cur_far = 0u;
    if (bmap_add_chunk(c, ar, key->block_id, 0, 0) != 0) {
        ctx_reset_block(c);
        return NULL;
    }

    memset(&tmp, 0, sizeof tmp);
    if (bmap_finish(c, &tmp) != 0) {
        free(tmp.v);
        free(tmp.d);
        ctx_reset_block(c);
        return NULL;
    }

    slot = &cache->slots[victim_idx];
    subchunk_block_free(slot);

    if (subchunk_split_draws(tmp.v, tmp.nv, tmp.d, tmp.nd, slot->sub) != 0) {
        free(tmp.v);
        free(tmp.d);
        ctx_reset_block(c);
        return NULL;
    }
    free(tmp.v);
    free(tmp.d);

    /* Hand over decoded textures and animations from Ctx to the cached block. */
    slot->t = c->tex;
    slot->nt = (unsigned)c->ntex;
    c->tex = NULL;
    c->ntex = 0;
    c->tex_cap = 0;

    if (slot->nt > 0u) {
        slot->tex_hash = (uint64_t *)malloc((size_t)slot->nt * sizeof(uint64_t));
        if (slot->tex_hash == NULL) {
            subchunk_block_free(slot);
            ctx_reset_block(c);
            return NULL;
        }
        for (i = 0; i < slot->nt; i++) {
            slot->tex_hash[i] = hash_texture(&slot->t[i]);
        }
    }

    slot->uva = c->uva;
    slot->nuva = (unsigned)c->nuva;
    c->uva = NULL;
    c->nuva = 0;
    c->uva_cap = 0;

    slot->pat = c->pat;
    slot->npat = (unsigned)c->npat;
    c->pat = NULL;
    c->npat = 0;
    c->pat_cap = 0;

    memcpy(slot->clear, c->lights.clear, 3u);
    memcpy(slot->fog, c->lights.fog, 3u);
    slot->outdoors = ar->indoor;
    slot->key = *key;
    slot->last_used = ++cache->tick;
    slot->valid = 1u;

    ctx_reset_block(c);
    return slot;
}

void subchunk_cache_stats(const SubchunkCache *cache,
                          unsigned *cached_blocks,
                          unsigned *cached_subchunks,
                          uint64_t *hits, uint64_t *misses)
{
    unsigned i, blocks = 0u, subs = 0u;

    if (cache != NULL) {
        for (i = 0; i < SUBCHUNK_CACHE_CAP; i++) {
            if (cache->slots[i].valid) {
                unsigned q;

                blocks++;
                for (q = 0; q < SUBCHUNK_PER_BLOCK; q++) {
                    if (cache->slots[i].sub[q].nv > 0u) {
                        subs++;
                    }
                }
            }
        }
    }
    if (cached_blocks != NULL) *cached_blocks = blocks;
    if (cached_subchunks != NULL) *cached_subchunks = subs;
    if (hits != NULL) *hits = cache != NULL ? cache->hits : 0ULL;
    if (misses != NULL) *misses = cache != NULL ? cache->misses : 0ULL;
}
