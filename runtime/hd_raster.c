/* The remastered picture's 3D: gpu3d_render.c once more at 2 or 4 times the size (blending, shadows, toon shading, fog and edge
 * marking are the same code), with vertices placed between the DS's pixels and textures from hd_tex.c. */
#include <math.h>
#include "hd_int.h"

static int hd_shift;                    /* the size of the frame being drawn: one at a time */
#define HD
#define GW (256u << hd_shift)
#define GH (192u << hd_shift)
#define GFX HdGfx
#define EDGE_REACH (1 << hd_shift >> 1)         /* outlines half a DS pixel wide */

typedef struct { u32 r, g, b, a; } HdTexel;
static inline s32 hd_wrap(s32 v, s32 n, int rep, int flip) {
    if (!rep) return v < 0 ? 0 : v >= n ? n - 1 : v;
    if (flip && (v & n)) return n - 1 - (v & (n - 1));
    return v & (n - 1);
}
/* (s, t) in texels of the original, 12 fraction bits. Colours come out in 6 bits, alpha in 5, as the DS code wants them. */
static inline void hd_sample(const HdTex *T, int lod, int rs, int rt, int fs, int ft, s32 s, s32 t, HdTexel *o) {
    const u32 *px = T->lv[lod];
    u32 c;
    if (T->built <= 1 || !px) {         /* the original's texels, or not made yet */
        if (!(px = T->lv[0])) px = T->raw;
        int k = px == T->raw ? 0 : T->kshift;
        c = px[(u32)hd_wrap(t >> (12 - k), (s32)(T->h << k), rt, ft) * (T->w << k) + (u32)hd_wrap(s >> (12 - k), (s32)(T->w << k), rs, fs)];
    } else {
        int k = T->kshift - lod;
        s32 w = (s32)(k >= 0 ? T->w << k : T->w >> -k), h = (s32)(k >= 0 ? T->h << k : T->h >> -k);
        s = (k >= 0 ? s << k : s >> -k) - 2048; t = (k >= 0 ? t << k : t >> -k) - 2048;
        u32 fx = (u32)s >> 4 & 255, fy = (u32)t >> 4 & 255;
        s32 x = s >> 12, y = t >> 12;
        const u32 *r0 = px + hd_wrap(y, h, rt, ft) * w, *r1 = px + hd_wrap(y + 1, h, rt, ft) * w;
        s32 x0 = hd_wrap(x, w, rs, fs), x1 = hd_wrap(x + 1, w, rs, fs);
        u32 a = r0[x0], b = r0[x1], d = r1[x0], e = r1[x1];
        const u32 M = 0xFF00FF;
        u32 al = ((a & M) * (256 - fx) + (b & M) * fx) >> 8 & M, ah = ((a >> 8 & M) * (256 - fx) + (b >> 8 & M) * fx) >> 8 & M;
        u32 dl = ((d & M) * (256 - fx) + (e & M) * fx) >> 8 & M, dh = ((d >> 8 & M) * (256 - fx) + (e >> 8 & M) * fx) >> 8 & M;
        c = ((al * (256 - fy) + dl * fy) >> 8 & M) | ((ah * (256 - fy) + dh * fy) >> 8 & M) << 8;
    }
    o->r = c >> 2 & 63; o->g = c >> 10 & 63; o->b = c >> 18 & 63;
    o->a = T->cutout ? (c >> 31 ? 31 : 0) : (c >> 24) + 4 > 255 ? 31 : ((c >> 24) + 4) >> 3;
}
#define hd_fetch(T, lod, rs, rt, fs, ft, s, t, o) do { HdTexel q_; hd_sample(T, lod, rs, rt, fs, ft, s, t, &q_); (o)->r = q_.r; (o)->g = q_.g; (o)->b = q_.b; (o)->a = q_.a; } while (0)

#pragma GCC diagnostic ignored "-Wunused-function"
#include "gpu3d_render.c"

/* The DS code's span with floating point in place of 64-bit divisions: there are up to 16 times as many pixels. */
static void span(const Poly *P, int y, const Cross *l, const Cross *r, int edge_row, int thin) {
    s32 start = (s32)((l->x + 0x7FFF) >> 16), end = (s32)((r->x + 0x7FFF) >> 16);
    s32 llo = (s32)(l->lo >> 16), lhi = (s32)((l->hi + 0xFFFF) >> 16);
    s32 rlo = (s32)(r->lo >> 16), rhi = (s32)((r->hi + 0xFFFF) >> 16);
    if (P->wire || thin) {
        if (llo < start) start = llo;
        if (rhi > end) end = rhi;
        if (end <= start) end = start + 1;
    }
    float den = (float)(r->x - l->x);
    float inv = den > 0 ? 65536.0f / den : 0, tx = den > 0 ? ((float)((s64)0x8000 - l->x)) / den : 0;
    float lw = (float)l->wn, rw = (float)r->wn, dz = (float)(r->z - l->z), dw = (float)(r->w - l->w);
    float dr = (float)(r->r - l->r), dg = (float)(r->g - l->g), db = (float)(r->b - l->b), ds = (float)(r->s - l->s), dt = (float)(r->t - l->t);
    int x0 = start < 0 ? 0 : start, x1 = end > (int)GW ? (int)GW : end, flat = l->wn == r->wn;
    const u32 *zrow = P->g->depth + (u32)y * GW;
    for (int x = x0; x < x1; x++) {
        int on_edge = edge_row || x == start || x == end - 1 || (x >= llo && x < lhi) || (x >= rlo && x < rhi);
        if (P->wire && !on_edge) continue;
        float t = tx + (float)x * inv, p = 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        u32 depth;
        if (P->wbuf) {
            p = flat ? t : t * lw / ((1 - t) * rw + t * lw);
            s32 w = l->w + (s32)(dw * p); depth = (u32)(w < 0 ? 0 : w > 0xFFFFFF ? 0xFFFFFF : w);
        } else depth = (u32)(l->z + (s32)(dz * t));
        if (!depth_pass(P, depth, zrow[x])) continue;
        if (!P->wbuf) p = flat ? t : t * lw / ((1 - t) * rw + t * lw);
        u32 cov = 31;
        int right = 0;
        if (P->aa && !thin && !P->wire) {
            s64 c = 31;
            if (x == start) { c = ((s64)(start + 1) << 16) - l->x; c = c < 0 ? 0 : c >> 11; }
            if (x == end - 1) {
                s64 c2 = r->x - ((s64)(end - 1) << 16);
                c2 = c2 < 0 ? 0 : c2 >> 11;
                if (c2 < c || x != start) { c = c2; right = x != start; }
            }
            cov = c > 31 ? 31 : c < 1 ? 1 : (u32)c;
        }
        fragment(P, x, y, depth, (u32)(l->r + (s32)(dr * p)) >> 8, (u32)(l->g + (s32)(dg * p)) >> 8, (u32)(l->b + (s32)(db * p)) >> 8,
                 l->s + (s32)(ds * p), l->t + (s32)(dt * p), cov, right, on_edge);
    }
}

#define HD_BANDS 24
static void band_draw(void *arg, int b) { const Frame *F = arg; draw_rows(F, b * (int)GH / HD_BANDS, (b + 1) * (int)GH / HD_BANDS); }
static void band_after(void *arg, int b) {
    HdGfx *g = ((const Frame *)arg)->g;
    int y0 = b * (int)GH / HD_BANDS, y1 = (b + 1) * (int)GH / HD_BANDS;
    if (g->disp3dcnt & 0x20) edge_marking(g, 0, y0, y1);
    if (g->disp3dcnt & 0x80) fog(g, (u32)y0, (u32)y1);
    if (g->disp3dcnt & 0x10) anti_alias(g, y0, y1);
}

void hd_raster(HdSnap *n, HdGfx *g, int shift) {
    static u8 lod[G3D_MAX_POLYS];
    static u32 toon[32];
    G3dList *L = &n->L;
    hd_shift = shift;
    for (int i = 0; i < 32; i++) toon[i] = rgb6(rd16r(n->regs + 0x80 + 2 * i));
    for (u32 i = 0; i < L->nvtx; i++) { G3dVertex *v = &L->vtx[i]; v->x = v->hx >> (4 - shift); v->y = v->hy >> (4 - shift); }
    for (u32 i = 0; i < L->npoly; i++) {
        G3dPoly *p = &L->poly[i];
        s64 area = 0, tarea = 0;
        s32 lo = 1 << 20, hi = -(1 << 20);
        for (u32 k = 0; k < p->n; k++) {
            const G3dVertex *a = &L->vtx[p->v[k]], *b = &L->vtx[p->v[(k + 1u) % p->n]];
            area += (s64)a->x * b->y - (s64)b->x * a->y; tarea += (s64)a->s * b->t - (s64)b->s * a->t;
            if (a->y < lo) lo = a->y;
            if (a->y > hi) hi = a->y;
        }
        p->ymin = (s16)lo; p->ymax = (s16)hi;
        lod[i] = 0;
        const HdTex *t = n->ptex[i];
        if (t && t->built > 1 && area) {        /* the level with about one texel to a pixel, over the polygon as a whole */
            float r = fabsf((float)tarea) / 256.0f / fabsf((float)area) * (float)(1 << 2 * t->kshift);
            int l = 0;
            while (l + 1 < HD_LEVELS && t->lv[l + 1] && r > 2.8f) { l++; r /= 4; }
            lod[i] = (u8)l;
        }
    }
    memcpy(g->regs, n->regs, sizeof g->regs);
    g->disp3dcnt = n->disp3dcnt; g->rear = n->rear; g->ptex = (const HdTex **)n->ptex; g->plod = lod;
    Frame F = {g, L, toon, n->order, n->nop, (L->swap >> 1) & 1};
    hd_workers_run(HD_BANDS, band_draw, &F);
    if (g->disp3dcnt & 0xB0) hd_workers_run(HD_BANDS, band_after, &F);
}
