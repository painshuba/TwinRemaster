/* The remastered picture's 3D scene for the graphics chip: polygons back from clip space to the space in front of the camera (which
 * lighting and shadows need), normals for them, and curves in place of the flat faces of round models.
 *
 * Curves: a face becomes a curved patch (PN triangles, Vlachos et al. 2001) that bends along the normals of its corners. An edge bends only
 * when exactly two faces meet there at less than the crease angle, and both sides then use the same normals and so the same curve; any
 * other edge stays straight. So no gap opens between two faces, corners of the model stay where they were, and a box stays a box. */
#include <math.h>
#include "hd_int.h"

#define MAX_TRI (GEO_POLYS * 2)
#define MAX_OUT 200000u

typedef struct { float x, y, z; } V3;
static inline V3 sub3(V3 a, V3 b) { return (V3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline V3 add3(V3 a, V3 b) { return (V3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline V3 mul3(V3 a, float k) { return (V3){a.x * k, a.y * k, a.z * k}; }
static inline float dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 cross3(V3 a, V3 b) { return (V3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static inline V3 unit3(V3 a) { float l = sqrtf(dot3(a, a)); return l > 1e-12f ? mul3(a, 1 / l) : (V3){0, 0, 1}; }

static int invert(const float *m, float *out) {         /* Gauss-Jordan, 4x4 */
    double a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : c - 4 == r;
    for (int i = 0; i < 4; i++) {
        int p = i;
        for (int r = i + 1; r < 4; r++) if (fabs(a[r][i]) > fabs(a[p][i])) p = r;
        if (fabs(a[p][i]) < 1e-9) return 1;
        for (int c = 0; c < 8; c++) { double t = a[i][c]; a[i][c] = a[p][c]; a[p][c] = t; }
        double d = 1 / a[i][i];
        for (int c = 0; c < 8; c++) a[i][c] *= d;
        for (int r = 0; r < 4; r++) if (r != i) { double f = a[r][i]; for (int c = 0; c < 8; c++) a[r][c] -= f * a[i][c]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[r * 4 + c] = (float)a[r][c + 4];
    return 0;
}

typedef struct { u32 v[3], at[3]; V3 n; u32 poly; s32 dup; u8 soft; } Tri;     /* v: vertex, at: welded place; soft: bit i: the edge from corner i to the next bends */
typedef struct { u32 a, b, tri[2]; u8 side[2], n, bad; } Edge;

static V3 pos[GEO_VERTS];
static u32 weld[GEO_VERTS], weld_tab[65536];
static Tri tri[MAX_TRI];
static Edge edge[MAX_TRI * 3];
static u32 edge_tab[65536], edge_next[MAX_TRI * 3], tri_tab[32768], tri_next[MAX_TRI];
static u32 root_[MAX_TRI * 3];
static V3 corner_n[MAX_TRI * 3];
static u32 first_tri[GEO_POLYS + 1];
static MeshVtx out[MAX_OUT];
static MeshRun runs[GEO_POLYS];
static u32 nout;

static u32 find_root(u32 i) { while (root_[i] != i) i = root_[i] = root_[root_[i]]; return i; }
static u32 h32(u32 a, u32 b, u32 c, u32 d) { u32 h = a * 0x9E3779B1u; h = (h ^ h >> 15 ^ b) * 0x85EBCA77u; h = (h ^ h >> 13 ^ c) * 0xC2B2AE3Du; h = (h ^ h >> 16 ^ d) * 0x27D4EB2Fu; return h ^ h >> 15; }

static void emit(const Geo *g, V3 p, V3 n, const u32 v[3], const float b[3], float iw, float ih) {
    if (nout >= MAX_OUT) return;
    MeshVtx *o = &out[nout++];
    float s = 0, t = 0, c[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        const GeoVtx *q = &g->vtx[v[i]];
        s += (float)q->s * b[i]; t += (float)q->t * b[i];
        c[0] += q->r * b[i]; c[1] += q->g * b[i]; c[2] += q->b * b[i];
    }
    o->p[0] = p.x; o->p[1] = p.y; o->p[2] = p.z; o->n[0] = n.x; o->n[1] = n.y; o->n[2] = n.z;
    o->uv[0] = s * iw / 16; o->uv[1] = t * ih / 16;
    for (int i = 0; i < 3; i++) o->c[i] = (u8)(c[i] * (255.0f / 63) + .5f);
    o->c[3] = 255;
}

static V3 edge_point(V3 a, V3 b, V3 na) {       /* a third of the way from a to b, pulled into the plane at a */
    V3 d = sub3(b, a);
    float off = dot3(d, na), most = .3f * sqrtf(dot3(d, d));
    off = off > 0 ? 0 : off < -most ? -most : off;       /* outwards only: bent inwards, the foot of a tree would sink into the ground */
    return mul3(sub3(add3(mul3(a, 2), b), mul3(na, off)), 1 / 3.0f);
}

static void patch(const Geo *g, const Tri *T, u32 ti, int level, float iw, float ih) {
    static const float unit[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    V3 P[3], N[3];
    for (int i = 0; i < 3; i++) { P[i] = pos[T->v[i]]; N[i] = corner_n[find_root(ti * 3 + (u32)i)]; }
    if (!T->soft || level < 2) { for (int i = 0; i < 3; i++) emit(g, P[i], N[i], T->v, unit[i], iw, ih); return; }
    V3 e[3][2];                                 /* on the edge from i to i + 1: near i, near i + 1 */
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3;
        if (T->soft >> i & 1) { e[i][0] = edge_point(P[i], P[j], N[i]); e[i][1] = edge_point(P[j], P[i], N[j]); }
        else { e[i][0] = mul3(add3(mul3(P[i], 2), P[j]), 1 / 3.0f); e[i][1] = mul3(add3(mul3(P[j], 2), P[i]), 1 / 3.0f); }
    }
    V3 E = {0, 0, 0}, C;
    for (int i = 0; i < 3; i++) E = add3(E, add3(e[i][0], e[i][1]));
    E = mul3(E, 1 / 6.0f);
    C = add3(E, mul3(sub3(E, mul3(add3(add3(P[0], P[1]), P[2]), 1 / 3.0f)), .5f));
    V3 q[28], qn[28];
    float qb[28][3];
    int at[8][8], k = 0;
    for (int i = 0; i <= level; i++) for (int j = 0; i + j <= level; j++, k++) {
        float u = (float)i / (float)level, v = (float)j / (float)level, w = 1 - u - v;      /* of corners 1, 2, 0 */
        if (i + j == level) w = 0;
        V3 p = add3(add3(mul3(P[0], w * w * w), mul3(P[1], u * u * u)), mul3(P[2], v * v * v));
        p = add3(p, add3(mul3(e[0][0], 3 * w * w * u), mul3(e[0][1], 3 * w * u * u)));
        p = add3(p, add3(mul3(e[1][0], 3 * u * u * v), mul3(e[1][1], 3 * u * v * v)));
        p = add3(p, add3(mul3(e[2][0], 3 * v * v * w), mul3(e[2][1], 3 * v * w * w)));
        q[k] = add3(p, mul3(C, 6 * u * v * w));
        qn[k] = unit3(add3(add3(mul3(N[0], w), mul3(N[1], u)), mul3(N[2], v)));
        qb[k][0] = w; qb[k][1] = u; qb[k][2] = v;
        at[i][j] = k;
    }
    for (int i = 0; i < level; i++) for (int j = 0; i + j < level; j++) {
        int a[6] = {at[i][j], at[i + 1][j], at[i][j + 1], 0, 0, 0}, n = 3;
        if (i + j + 1 < level) { a[3] = at[i + 1][j]; a[4] = at[i + 1][j + 1]; a[5] = at[i][j + 1]; n = 6; }
        for (int m = 0; m < n; m++) emit(g, q[a[m]], qn[a[m]], T->v, qb[a[m]], iw, ih);
    }
}

static int is_late(const GeoPoly *P, u32 disp) {        /* gpu3d_render.c's late_pass */
    u32 alpha = (P->attr >> 16) & 31, mode = (P->attr >> 4) & 3, fmt = (P->tex >> 26) & 7;
    if (alpha && alpha < 31) return 1;
    if (!(disp & 1) || (fmt != 1 && fmt != 6)) return 0;
    return mode != 1 && !(mode == 3 && !((P->attr >> 24) & 63));
}
static int by_key(const void *a, const void *b) { u64 x = *(const u64 *)a, y = *(const u64 *)b; return (x > y) - (x < y); }

void mesh_build(const Geo *g, u32 disp, const HdSettings *set, Mesh *m) {
    static float inv[GEO_PROJ][16];
    int flat[GEO_PROJ];
    u32 use[GEO_PROJ] = {0};
    memset(m, 0, sizeof *m);
    for (u32 k = 0; k < g->nproj; k++) {
        float *P = m->proj[k];
        for (int i = 0; i < 16; i++) P[i] = (float)g->proj[k][i] / 4096.0f;
        flat[k] = fabsf(P[3]) + fabsf(P[7]) + fabsf(P[11]) < 1e-6f;
        if (invert(P, inv[k])) { flat[k] = 2; for (int i = 0; i < 16; i++) P[i] = inv[k][i] = i % 5 == 0; }
    }
    /* places: vertices with the same clip coordinates are one */
    memset(weld_tab, 0xFF, sizeof weld_tab);
    for (u32 i = 0; i < g->npoly; i++) {
        const GeoPoly *p = &g->poly[i];
        const float *I = inv[p->proj];
        if (!p->hidden) use[p->proj] += p->n;
        for (u32 v = p->first; v < p->first + (u32)p->n; v++) {
            const GeoVtx *q = &g->vtx[v];
            float x = (float)q->x / 4096, y = (float)q->y / 4096, z = (float)q->z / 4096, w = (float)q->w / 4096;
            float vw = x * I[3] + y * I[7] + z * I[11] + w * I[15];
            vw = fabsf(vw) > 1e-9f ? 1 / vw : 1;
            if (flat[p->proj] == 2) vw = 1;
            pos[v] = (V3){(x * I[0] + y * I[4] + z * I[8] + w * I[12]) * vw, (x * I[1] + y * I[5] + z * I[9] + w * I[13]) * vw, (x * I[2] + y * I[6] + z * I[10] + w * I[14]) * vw};
            u32 h = h32((u32)q->x, (u32)q->y, (u32)q->z, (u32)q->w) & 65535;
            for (;; h = (h + 1) & 65535) {
                u32 o = weld_tab[h];
                if (o == ~0u) { weld_tab[h] = v; weld[v] = v; break; }
                const GeoVtx *r = &g->vtx[o];
                if (r->x == q->x && r->y == q->y && r->z == q->z && r->w == q->w) { weld[v] = o; break; }
            }
        }
    }
    for (u32 k = 1; k < g->nproj; k++) if ((flat[k] ? 0 : use[k] + 1) > (flat[m->main_proj] ? 0 : use[m->main_proj] + 1)) m->main_proj = (int)k;
    /* triangles, their normals (outwards: a face that is hidden points away from the viewer) */
    u32 nt = 0, ne = 0;
    double lum = 0; u32 lumn = 0;
    memset(tri_tab, 0xFF, sizeof tri_tab); memset(edge_tab, 0xFF, sizeof edge_tab);
    for (u32 i = 0; i < g->npoly; i++) {
        const GeoPoly *p = &g->poly[i];
        first_tri[i] = nt;
        for (u32 k = 0; k + 2 < p->n; k++) {
            Tri *T = &tri[nt];
            T->v[0] = p->first; T->v[1] = p->first + k + 1; T->v[2] = p->first + k + 2;
            for (int c = 0; c < 3; c++) { T->at[c] = weld[T->v[c]]; root_[nt * 3 + (u32)c] = nt * 3 + (u32)c; }
            V3 N = cross3(sub3(pos[T->v[1]], pos[T->v[0]]), sub3(pos[T->v[2]], pos[T->v[0]]));
            if ((dot3(N, pos[T->v[0]]) > 0) != (p->hidden != 0)) N = mul3(N, -1);
            T->n = unit3(N); T->poly = i; T->soft = 0; T->dup = -1;
            if (T->at[0] == T->at[1] || T->at[1] == T->at[2] || T->at[0] == T->at[2] || flat[p->proj]) { T->dup = -2; nt++; continue; }
            u32 lo = T->at[0], hi = lo, sum = T->at[0] + T->at[1] + T->at[2];
            for (int c = 1; c < 3; c++) { if (T->at[c] < lo) lo = T->at[c]; if (T->at[c] > hi) hi = T->at[c]; }
            u32 h = h32(lo, hi, sum, 0) & 32767;
            for (u32 o = tri_tab[h]; o != ~0u; o = tri_next[o]) {
                const Tri *Q = &tri[o];
                u32 l2 = Q->at[0], h2 = l2;
                for (int c = 1; c < 3; c++) { if (Q->at[c] < l2) l2 = Q->at[c]; if (Q->at[c] > h2) h2 = Q->at[c]; }
                if (l2 == lo && h2 == hi && Q->at[0] + Q->at[1] + Q->at[2] == sum) { T->dup = (s32)o; break; }
            }
            if (T->dup < 0) {           /* a second layer on the same place (a face on a head) shares the first one's shape */
                tri_next[nt] = tri_tab[h]; tri_tab[h] = nt;
                for (u8 c = 0; c < 3; c++) {
                    u32 a = T->at[c], b = T->at[(c + 1) % 3];
                    if (a > b) { u32 t = a; a = b; b = t; }
                    u32 eh = h32(a, b, 1, 2) & 65535, e = edge_tab[eh];
                    while (e != ~0u && (edge[e].a != a || edge[e].b != b)) e = edge_next[e];
                    if (e == ~0u) { e = ne++; edge[e] = (Edge){a, b, {nt, 0}, {c, 0}, 1, 0}; edge_next[e] = edge_tab[eh]; edge_tab[eh] = e; }
                    else if (edge[e].n == 1) { edge[e].tri[1] = nt; edge[e].side[1] = c; edge[e].n = 2; }
                    else edge[e].bad = 1;
                }
            }
            nt++;
        }
        if (!p->hidden && !flat[p->proj]) for (u32 v = p->first; v < p->first + (u32)p->n; v++) { lum += .3 * g->vtx[v].r + .59 * g->vtx[v].g + .11 * g->vtx[v].b; lumn++; }
    }
    first_tri[g->npoly] = nt;
    m->light = lumn ? (float)(lum / lumn / 63) : 1;
    /* edges that bend join their faces' corners: a corner's normal is the average over the faces joined with it */
    for (u32 e = 0; e < ne; e++) {
        Edge *E = &edge[e];
        if (E->n != 2 || E->bad) continue;
        Tri *A = &tri[E->tri[0]], *B = &tri[E->tri[1]];
        if (dot3(A->n, B->n) < set->crease) continue;
        /* nearly flat (12 degrees): lit as one surface, but left where it is, since things lie exactly on the ground */
        if (dot3(A->n, B->n) < .978f) { A->soft |= (u8)(1 << E->side[0]); B->soft |= (u8)(1 << E->side[1]); }
        for (int k = 0; k < 2; k++) {
            u32 a = E->side[0] + (u32)k, b = E->side[1] + (u32)k;
            a = E->tri[0] * 3 + a % 3; b = E->tri[1] * 3 + b % 3;
            if (tri[a / 3].at[a % 3] != tri[b / 3].at[b % 3]) b = E->tri[1] * 3 + (E->side[1] + 1u - (u32)k) % 3;
            root_[find_root(a)] = find_root(b);
        }
    }
    memset(corner_n, 0, nt * 3 * sizeof *corner_n);
    for (u32 t = 0; t < nt; t++) {
        const Tri *T = &tri[t];
        if (T->dup >= 0) { for (u32 c = 0; c < 3; c++) for (u32 k = 0; k < 3; k++) if (tri[T->dup].at[k] == T->at[c]) root_[t * 3 + c] = find_root((u32)T->dup * 3 + k); continue; }
        for (u32 c = 0; c < 3; c++) {
            V3 a = unit3(sub3(pos[T->v[(c + 1) % 3]], pos[T->v[c]])), b = unit3(sub3(pos[T->v[(c + 2) % 3]], pos[T->v[c]]));
            float d = dot3(a, b), w = acosf(d < -1 ? -1 : d > 1 ? 1 : d);
            u32 r = find_root(t * 3 + c);
            corner_n[r] = add3(corner_n[r], mul3(T->n, w));
        }
    }
    for (u32 i = 0; i < nt * 3; i++) if (root_[i] == i) corner_n[i] = unit3(corner_n[i]);
    for (u32 t = 0; t < nt; t++) if (tri[t].dup >= 0) {      /* the first layer's bends, in this one's order of corners */
        Tri *T = &tri[t]; const Tri *Q = &tri[T->dup];
        for (int c = 0; c < 3; c++) for (int k = 0; k < 3; k++) {
            u32 a = T->at[c], b = T->at[(c + 1) % 3], x = Q->at[k], y = Q->at[(k + 1) % 3];
            if ((Q->soft >> k & 1) && ((a == x && b == y) || (a == y && b == x))) T->soft |= (u8)(1 << c);
        }
    }
    /* the order of drawing: solid ones as sent, then the see-through ones from the top down unless the game sorts them itself */
    static u64 order[GEO_POLYS];
    for (u32 i = 0; i < g->npoly; i++) {
        const GeoPoly *p = &g->poly[i];
        u64 key = 0;
        if (is_late(p, disp)) {
            int lo = 192, hi = 0;
            for (u32 v = p->first; v < p->first + (u32)p->n; v++) {
                const GeoVtx *q = &g->vtx[v];
                int y = q->w > 0 ? 96 - (int)((s64)q->y * 96 / q->w) : 192;
                y = y < 0 ? 0 : y > 192 ? 192 : y;
                if (y < lo) lo = y;
                if (y > hi) hi = y;
            }
            key = 1ull << 50 | (g->swap & 1 ? 0 : (u64)hi << 34 | (u64)lo << 18);
        }
        order[i] = key | i;
    }
    qsort(order, g->npoly, sizeof *order, by_key);
    nout = 0;
    int level = !set->round ? 1 : nt < 2500 ? 4 : nt < 6000 ? 3 : 2;
    MeshRun *cur = 0;
    for (u32 o = 0; o < g->npoly; o++) {
        u32 i = (u32)order[o] & 0x3FFFF;
        const GeoPoly *p = &g->poly[i];
        u8 late = (u8)(order[o] >> 50 & 1);
        if (p->hidden && late) continue;
        if (late && set->shadows && set->blobs && g->tex[i] && g->tex[i]->white) {
            const GeoVtx *q = &g->vtx[p->first];
            if (q->r <= 52 && q->g <= 52 && q->b <= 52 && q->b >= q->r) continue;
        }
        int line = !((p->attr >> 16) & 31);     /* a wire frame, or a polygon without an area: seen as a line */
        if (!line && !p->hidden) {
            line = 1;
            for (u32 t = first_tri[i]; t < first_tri[i + 1]; t++) line &= tri[t].at[0] == tri[t].at[1] || tri[t].at[1] == tri[t].at[2] || tri[t].at[0] == tri[t].at[2];
        }
        if (line && p->hidden) continue;
        HdTex *tex = g->tex[i];
        u32 attr = p->attr & 0x3F1FF8F0u;
        u8 fl = (u8)(flat[p->proj] != 0 | (line ? 2 : 0));
        if (!cur || cur->attr != attr || cur->tex != tex || cur->viewport != p->viewport || cur->proj != p->proj || cur->hidden != p->hidden || cur->late != late || cur->flat != fl) {
            cur = &runs[m->nrun++];
            *cur = (MeshRun){attr, p->viewport, tex, p->proj, p->hidden, late, fl, nout, 0};
        }
        float iw = tex ? 1.0f / (float)tex->w : 0, ih = tex ? 1.0f / (float)tex->h : 0;
        if (line) {
            const u32 n = p->n;
            for (u32 k = 0; k < n; k++) {
                u32 a = p->first + k, b = p->first + (k + 1) % n, v[3] = {a, b, b};
                static const float one[3] = {1, 0, 0}, two[3] = {0, 1, 0};
                if (weld[a] == weld[b]) continue;
                emit(g, pos[a], (V3){0, 0, 1}, v, one, iw, ih); emit(g, pos[b], (V3){0, 0, 1}, v, two, iw, ih);
            }
        } else for (u32 t = first_tri[i]; t < first_tri[i + 1]; t++) patch(g, &tri[t], t, level, iw, ih);
        cur->count = nout - cur->first;
    }
    m->v = out; m->nv = nout; m->run = runs;
}
