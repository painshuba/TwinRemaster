/* What any game's scene is like, told from what it sends: where the camera is and how it has moved, which way is up, what is only a painted sky, and
 * whether a sun could shine in at all. hd_mesh.c has the places in front of the camera; hd_gl.c draws the shadows with the answers.
 *
 * A game never says how its camera moves, only where each thing is in front of it. But things that stand still in the world all move alike there, and
 * most of what is seen stands still: the motion that most of the scene agrees on is the camera's. With it the sun, and the grid of its shadow map, stay
 * with the world. When nothing agrees, shadows fade out rather than swing about. */
#include <math.h>
#include "hd_int.h"

typedef struct { float r[9], t[3]; } Pose;              /* row vectors: p' = p r + t */
static void to(const Pose *m, const float *p, float *o) { for (int i = 0; i < 3; i++) o[i] = p[0] * m->r[i] + p[1] * m->r[3 + i] + p[2] * m->r[6 + i] + m->t[i]; }
static void turn(const Pose *m, const float *p, float *o) { for (int i = 0; i < 3; i++) o[i] = p[0] * m->r[i] + p[1] * m->r[3 + i] + p[2] * m->r[6 + i]; }
static Pose then(const Pose *a, const Pose *b) {         /* a, then b */
    Pose o;
    for (int i = 0; i < 3; i++) turn(b, a->r + 3 * i, o.r + 3 * i);
    to(b, a->t, o.t);
    return o;
}
static int undo(const Pose *a, Pose *o) {
    const float *m = a->r;
    float c0 = m[4] * m[8] - m[5] * m[7], c1 = m[5] * m[6] - m[3] * m[8], c2 = m[3] * m[7] - m[4] * m[6], det = m[0] * c0 + m[1] * c1 + m[2] * c2;
    float big = 0;
    for (int i = 0; i < 9; i++) big = fmaxf(big, fabsf(m[i]));
    if (fabsf(det) < 1e-3f * big * big * big || big < 1e-3f) return 1;
    det = 1 / det;
    const float r[9] = {c0 * det, (m[2] * m[7] - m[1] * m[8]) * det, (m[1] * m[5] - m[2] * m[4]) * det, c1 * det, (m[0] * m[8] - m[2] * m[6]) * det, (m[2] * m[3] - m[0] * m[5]) * det,
                        c2 * det, (m[1] * m[6] - m[0] * m[7]) * det, (m[0] * m[4] - m[1] * m[3]) * det};
    memcpy(o->r, r, sizeof r);
    float t[3];
    o->t[0] = o->t[1] = o->t[2] = 0;
    turn(o, a->t, t);
    for (int i = 0; i < 3; i++) o->t[i] = -t[i];
    return 0;
}
static float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float len(const float *a) { return sqrtf(dot(a, a)); }
static void unit(float *a) { float l = len(a); if (l > 1e-12f) for (int i = 0; i < 3; i++) a[i] /= l; }
static void cross(const float *a, const float *b, float *o) { const float r[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; memcpy(o, r, sizeof r); }

/* A projection may have the camera's place in it, a scale, or a view off the middle. Taken apart: `view` puts things in front of the camera, and P becomes
 * a plain projection of that, whose w is the distance times -P[11]. 1 when it has no point it looks from. */
int scene_camera(const s32 *raw, float *P, float *view) {
    float m[16], C0[3], C1[3], C3[3], C2[3];
    for (int i = 0; i < 16; i++) m[i] = (float)raw[i] / 4096;
    for (int i = 0; i < 3; i++) { C0[i] = m[i * 4]; C1[i] = m[i * 4 + 1]; C2[i] = m[i * 4 + 2]; C3[i] = m[i * 4 + 3]; }
    float s = len(C3);
    if (s < 1e-5f) return 1;
    float kx = dot(C0, C3) / (s * s), ky = dot(C1, C3) / (s * s), al = dot(C2, C3) / (s * s);
    float R0[3], R1[3];
    for (int i = 0; i < 3; i++) { R0[i] = C0[i] - kx * C3[i]; R1[i] = C1[i] - ky * C3[i]; }
    float a = len(R0), b = len(R1);
    if (a < 1e-5f || b < 1e-5f || fabsf(dot(R0, R1)) > .1f * a * b) return 1;
    /* where x, y and w are all nothing */
    float tx = (m[12] - kx * m[15]) / a, ty = (m[13] - ky * m[15]) / b, tw = m[15] / s;
    Pose V;
    for (int i = 0; i < 3; i++) { V.r[i * 3] = R0[i] / a; V.r[i * 3 + 1] = R1[i] / b; V.r[i * 3 + 2] = -C3[i] / s; }
    V.t[0] = tx; V.t[1] = ty; V.t[2] = -tw;
    memcpy(view, &V, sizeof V);
    memset(P, 0, 16 * sizeof *P);
    P[0] = a; P[5] = b; P[8] = -kx * s; P[9] = -ky * s; P[10] = -al * s; P[11] = -s; P[14] = m[14] - al * m[15];
    return 0;
}

/* ---- following the camera ---- */
typedef struct { u32 sig, seen, poly; Pose w; u8 good, used; } Thing;       /* w: where it stands in the world; good: how often it stood still there */
#define THINGS 4096
/* One of these for each view that is followed: two when a game draws its 3D on both screens in turn. */
static struct Seen {
    Thing thing[THINGS];
    u32 nthing, lost, up_age;
    Pose cam;                           /* the world, in front of the camera */
    int have_cam, have_up, closed;
    float up_w[3], sun_w[3], fade, dark, body;
} seen[2], *C = &seen[0];
static u32 now_, k_;

void scene_forget(void) { memset(seen, 0, sizeof seen); }
void scene_view(int k) { C = &seen[k & 1]; }

typedef struct { Pose a; u32 sig, n; float size; s32 thing; } Part;       /* what one matrix placed in this picture */
static Part part[GEO_MTX];
static u32 of_part[GEO_POLYS];

static float differs(const Part *p, const Thing *t, const Pose *c) {     /* how far p is from where t would be, by its distance */
    Pose e = then(&t->w, c);
    float d[3], rot = 0, sc = 0;
    for (int i = 0; i < 3; i++) d[i] = e.t[i] - p->a.t[i];
    for (int i = 0; i < 9; i++) { float q = e.r[i] - p->a.r[i]; rot += q * q; sc += p->a.r[i] * p->a.r[i]; }
    return len(d) / (len(p->a.t) + p->size + 1e-3f) + .5f * sqrtf(rot / (sc + 1e-9f));
}

static void follow(u32 np) {
    if (!C->have_cam) {
        C->cam = (Pose){{1, 0, 0, 0, 1, 0, 0, 0, 1}, {0, 0, 0}};
        C->have_cam = 1; C->nthing = 0;
    }
    Pose best = C->cam, back;
    float most = 0, all = 0;
    if (undo(&C->cam, &back)) { C->have_cam = 0; return; }
    for (u32 i = 0; i < C->nthing; i++) C->thing[i].used = 0;
    /* each part's likeliest thing: of those that look like it, the one nearest to where it would stand if the camera had not moved */
    for (u32 i = 0; i < np; i++) {
        Part *p = &part[i];
        p->thing = -1;
        if (!p->n) continue;
        Pose w = then(&p->a, &back);
        float near = 1e30f;
        for (u32 k = 0; k < C->nthing; k++) if (C->thing[k].sig == p->sig && !C->thing[k].used) {
            const float d[3] = {C->thing[k].w.t[0] - w.t[0], C->thing[k].w.t[1] - w.t[1], C->thing[k].w.t[2] - w.t[2]};
            float l = dot(d, d);
            if (l < near) { near = l; p->thing = (s32)k; }
        }
        if (p->thing >= 0) { C->thing[p->thing].used = 1; all += (float)(p->n > 300 ? 300 : p->n) * (1 + (float)C->thing[p->thing].good); }
    }
    /* the camera that the most of them agree on: tried from the heaviest */
    static u32 tried[24];
    u32 nt = 0;
    for (; nt < 24; nt++) {
        float w = 0; s32 at = -1;
        for (u32 i = 0; i < np; i++) if (part[i].thing >= 0) {
            float q = (float)(part[i].n > 300 ? 300 : part[i].n) * (1 + (float)C->thing[part[i].thing].good);
            for (u32 k = 0; k < nt; k++) if (tried[k] == i) q = 0;
            if (q > w) { w = q; at = (s32)i; }
        }
        if (at < 0) break;
        tried[nt] = (u32)at;
        Pose inv, c;
        if (undo(&C->thing[part[at].thing].w, &inv)) continue;
        c = then(&inv, &part[at].a);
        float o = fabsf(dot(c.r, c.r) - 1) + fabsf(dot(c.r + 3, c.r + 3) - 1) + fabsf(dot(c.r + 6, c.r + 6) - 1) + fabsf(dot(c.r, c.r + 3)) + fabsf(dot(c.r, c.r + 6)) + fabsf(dot(c.r + 3, c.r + 6));
        if (o > .08f) continue;                 /* not a turn: something that changes its size */
        float sum = 0;
        for (u32 i = 0; i < np; i++) if (part[i].thing >= 0 && differs(&part[i], &C->thing[part[i].thing], &c) < .012f) sum += (float)(part[i].n > 300 ? 300 : part[i].n) * (1 + (float)C->thing[part[i].thing].good);
        if (sum > most) { most = sum; best = c; }
        if (most > all * .5f) break;
    }
    int ok = all > 0 && most > all * .3f;
    if (ok) { C->cam = best; C->lost = 0; } else if (C->nthing && ++C->lost > 3) { C->have_cam = 0; C->have_up = 0; C->lost = 0; C->fade = 0; C->dark = -1; return; }
    if (undo(&C->cam, &back)) { C->have_cam = 0; return; }
    for (u32 i = 0; i < np; i++) if (part[i].n) {
        Thing *t = part[i].thing >= 0 ? &C->thing[part[i].thing] : 0;
        if (t && ok && differs(&part[i], t, &C->cam) < .012f) { if (t->good < 20) t->good++; t->seen = now_; continue; }
        if (!t) {
            if (C->nthing == THINGS || (C->nthing > 600 && !(now_ & 63) && k_ != now_)) {
                k_ = now_;             /* those not seen for longest make room */
                u32 k = 0;
                for (u32 q = 0; q < C->nthing; q++) if (now_ - C->thing[q].seen < (C->thing[q].good ? 900u : 30u)) C->thing[k++] = C->thing[q];
                C->nthing = k < THINGS ? k : 0;
            }
            t = &C->thing[C->nthing++];
        } else if (!ok) continue;
        *t = (Thing){part[i].sig, now_, part[i].n, then(&part[i].a, &back), 0, 1};
    }
}

/* ---- which way is up: what most of the level ground faces, not too far from the camera's own up; and straight along the level's own axes when near one ---- */
static void find_up(const Geo *g, const float (*pos)[3], const u8 *use, const Pose *biggest) {
    static float n[GEO_POLYS][4];
    u32 k = 0;
    for (u32 i = 0; i < g->npoly; i++) if (use[i] == 1) {
        const float *a = pos[g->poly[i].first], *b = a + 3, *c = a + 6;
        float e[3], f[3], x[3];
        for (int j = 0; j < 3; j++) { e[j] = b[j] - a[j]; f[j] = c[j] - a[j]; }
        cross(e, f, x);
        float l = len(x);
        if (l < 1e-9f) continue;
        if (g->poly[i].n == 4) { for (int j = 0; j < 3; j++) e[j] = c[3 + j] - a[j]; float y[3]; cross(f, e, y); l += len(y); }
        float d = len(a) + 1e-3f;
        l = l > d * d ? d * d : l;                      /* no wall right in front of the camera may outvote the rest */
        for (int j = 0; j < 3; j++) n[k][j] = x[j];
        unit(n[k]);
        if (n[k][1] < 0) for (int j = 0; j < 3; j++) n[k][j] = -n[k][j];
        n[k++][3] = l / (d * d);
    }
    if (k < 4) return;
    float best = 0, at[3] = {0, 1, 0};
    u32 step = k / 48 + 1;
    for (u32 q = 0; q < k; q += step) if (n[q][1] > .25f) {
        float s = 0;
        for (u32 i = 0; i < k; i++) if (fabsf(dot(n[i], n[q])) > .985f) s += n[i][3];
        s *= .4f + n[q][1];
        if (s > best) { best = s; memcpy(at, n[q], sizeof at); }
    }
    if (best <= 0) return;
    if (biggest) for (int a = 0; a < 3; a++) {
        float x[3] = {biggest->r[a * 3], biggest->r[a * 3 + 1], biggest->r[a * 3 + 2]};
        unit(x);
        float d = dot(x, at);
        if (fabsf(d) > .97f) { for (int j = 0; j < 3; j++) at[j] = d > 0 ? x[j] : -x[j]; break; }
    }
    Pose back;
    float w[3];
    if (undo(&C->cam, &back)) return;
    turn(&back, at, w); unit(w);
    if (C->have_up && (dot(w, C->up_w) > .9f || ++C->up_age < 30)) { if (dot(w, C->up_w) > .9f) C->up_age = 0; return; }
    C->up_age = 0;
    if (C->have_up) C->fade = 0;
    memcpy(C->up_w, w, sizeof C->up_w);
    C->have_up = 1;
}

/* ---- could a sun shine in? the visible ground, looked at from the sun, over a coarse grid of what lies in between ---- */
#define GRID 64
static float closed(const Geo *g, const float (*pos)[3], const u8 *use, const float *s, const float *up, float reach) {
    static float top[GRID][GRID];
    float r[3], u[3], in = 0, all = 0;
    cross(up, s, r);
    if (len(r) < 1e-3f) return 0;
    unit(r); cross(s, r, u);
    for (int y = 0; y < GRID; y++) for (int x = 0; x < GRID; x++) top[y][x] = -1e30f;
    float cen[3] = {0, 0, -reach * .45f}, k = GRID / (reach * 1.6f), cx = dot(cen, r), cy = dot(cen, u);
    for (int pass = 0; pass < 2; pass++) for (u32 i = 0; i < g->npoly; i++) {
        const GeoPoly *p = &g->poly[i];
        if (!(use[i] & 1)) continue;
        for (u32 t = 0; t + 2 < p->n; t++) {
            const float *v[3] = {pos[p->first], pos[p->first + t + 1], pos[p->first + t + 2]};
            float q[3][3], lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
            for (int c = 0; c < 3; c++) {
                q[c][0] = (dot(v[c], r) - cx) * k + GRID / 2; q[c][1] = (dot(v[c], u) - cy) * k + GRID / 2; q[c][2] = dot(v[c], s);
                for (int a = 0; a < 2; a++) { lo[a] = fminf(lo[a], q[c][a]); hi[a] = fmaxf(hi[a], q[c][a]); }
            }
            if (pass) {                     /* what faces away from the sun is C->dark anywhere */
                float e[3], f[3], n[3];
                for (int a = 0; a < 3; a++) { e[a] = v[1][a] - v[0][a]; f[a] = v[2][a] - v[0][a]; }
                cross(e, f, n); unit(n);
                if ((dot(n, v[0]) > 0 ? -1 : 1) * dot(n, s) < .15f) continue;
            }
            if (hi[0] < 0 || hi[1] < 0 || lo[0] > GRID || lo[1] > GRID) continue;
            float den = (q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) - (q[2][0] - q[0][0]) * (q[1][1] - q[0][1]);
            if (fabsf(den) < 1e-6f) continue;
            int x0 = lo[0] < 0 ? 0 : (int)lo[0], x1 = hi[0] > GRID - 1 ? GRID - 1 : (int)hi[0], y0 = lo[1] < 0 ? 0 : (int)lo[1], y1 = hi[1] > GRID - 1 ? GRID - 1 : (int)hi[1];
            for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
                float X = (float)x + .5f - q[0][0], Y = (float)y + .5f - q[0][1];
                float b = (X * (q[2][1] - q[0][1]) - (q[2][0] - q[0][0]) * Y) / den, c = ((q[1][0] - q[0][0]) * Y - X * (q[1][1] - q[0][1])) / den;
                if (b < 0 || c < 0 || b + c > 1) continue;
                float z = q[0][2] + b * (q[1][2] - q[0][2]) + c * (q[2][2] - q[0][2]);
                if (pass == 0) { if (z > top[y][x]) top[y][x] = z; continue; }
                /* what the camera sees of it, by the size it is seen at */
                float e[3];
                for (int a = 0; a < 3; a++) e[a] = v[0][a] + b * (v[1][a] - v[0][a]) + c * (v[2][a] - v[0][a]);
                if (e[2] > -reach * .01f || fabsf(e[0]) > -e[2] || fabsf(e[1]) > -e[2] * .8f || p->hidden) continue;
                float w = 1 / (e[2] * e[2] + reach * reach * .01f);
                all += w;
                if (top[y][x] > z + reach * .03f) in += w;
            }
        }
    }
    return all > 0 ? in / all : 0;
}

/* use: by polygon, 1 what is solid in this view; becomes 2 for the sky, 3 for small things */
void scene_read(const Geo *g, const float (*pos)[3], const float *views, u8 *use, const HdSettings *set, Mesh *m) {
    static u16 slot[GEO_MTX][4];
    u32 np = 0;
    now_++;
    m->fade = 0;
    /* parts: what one matrix, under one projection, placed */
    memset(slot, 0xFF, g->nmtx * sizeof *slot);
    for (u32 i = 0; i < g->npoly; i++) {
        const GeoPoly *p = &g->poly[i];
        of_part[i] = ~0u;
        if (!use[i]) continue;
        u32 pr = p->proj < 4 ? p->proj : 3;
        if (slot[p->mtx][pr] == 0xFFFF) {
            if (np == GEO_MTX) continue;
            Part *q = &part[np];
            Pose M, V;
            const s32 *a = g->mtx[p->mtx];
            for (int r = 0; r < 3; r++) { for (int c = 0; c < 3; c++) M.r[r * 3 + c] = (float)a[r * 4 + c] / 4096; M.t[r] = (float)a[12 + r] / 4096; }
            memcpy(&V, views + 12 * p->proj, sizeof V);
            *q = (Part){then(&M, &V), 1469598103u, 0, 0, -1};
            slot[p->mtx][pr] = (u16)np++;
        }
        Part *q = &part[slot[p->mtx][pr]];
        of_part[i] = slot[p->mtx][pr];
        if (q->n < 24) {        /* what it looks like, without what changes: colours do, by light */
            const GeoVtx *v = &g->vtx[p->first];
            q->sig = (q->sig ^ (p->tex + p->n)) * 16777619u; q->sig = (q->sig ^ p->pltt) * 16777619u;
            q->sig = (q->sig ^ ((u32)v[1].s + (u32)v[2].t * 65537u)) * 16777619u;
        }
        q->n++;
        for (u32 v = p->first; v < p->first + (u32)p->n; v += 2) { const float d[3] = {pos[v][0] - q->a.t[0], pos[v][1] - q->a.t[1], pos[v][2] - q->a.t[2]}; float l = dot(d, d); if (l > q->size) q->size = l; }
    }
    for (u32 i = 0; i < np; i++) part[i].size = sqrtf(part[i].size);
    if (!np) { C->fade = C->fade > .1f ? C->fade - .1f : 0; return; }
    follow(np);
    /* the sky: something all round the camera with nothing of it near */
    static struct { float near, far; u16 round; } ring[GEO_MTX];
    float far = 0;
    for (u32 i = 0; i < np; i++) { ring[i].near = 1e30f; ring[i].far = 0; ring[i].round = 0; }
    for (u32 i = 0; i < g->npoly; i++) if (of_part[i] != ~0u) for (u32 v = g->poly[i].first; v < g->poly[i].first + (u32)g->poly[i].n; v++) {
        const float *p = pos[v];
        float l = len(p);
        u32 k = of_part[i];
        if (l < ring[k].near) ring[k].near = l;
        if (l > ring[k].far) ring[k].far = l;
        int a = (int)floorf(atan2f(p[0], -p[2]) * 8 / 3.14159265f + 8) & 15;
        ring[k].round |= (u16)(1u << a);
        if (l > far) far = l;
    }
    float land = 0;
    for (u32 i = 0; i < np; i++) {
        int sky = __builtin_popcount(ring[i].round) >= 11 && ((ring[i].near > ring[i].far * .35f && ring[i].near > far * .12f) || (ring[i].near > ring[i].far * .04f && len(part[i].a.t) < ring[i].far * 1e-3f));        /* a dome, or one that goes with the camera */
        if (sky) part[i].thing = -2;
        else if (ring[i].far > land) land = ring[i].far;
    }
    /* the shadow map is too coarse for a small body's shadow on itself, which would change with every breath */
    if (land * .03f > C->body * 1.3f || land * .03f < C->body * .7f) C->body = land * .03f;
    m->body = C->body;
    for (u32 i = 0; i < g->npoly; i++) if (of_part[i] != ~0u) { const Part *q = &part[of_part[i]]; if (q->thing == -2) use[i] = 2; else if (q->size < C->body * .5f) use[i] = 3; }
    /* the largest thing standing still knows the level's axes */
    const Part *big = 0;
    for (u32 i = 0; i < np; i++) if (part[i].thing >= 0 && (!big || part[i].n > big->n)) big = &part[i];
    if (C->have_cam) find_up(g, pos, use, big ? &big->a : 0);
    if (C->have_cam && C->have_up) {
        if (C->fade <= 0 && !C->lost) {               /* a new place: the sun over the viewer's shoulder, as the profile has it, at its height over this ground */
            float up[3], s[3], flat[3], h, y = set->sun[1] / len(set->sun);
            turn(&C->cam, C->up_w, up); unit(up);
            const float side[3] = {set->sun[0], 0, set->sun[2]};
            h = dot(side, up);
            for (int i = 0; i < 3; i++) flat[i] = side[i] - h * up[i];
            unit(flat);
            float c = sqrtf(1 - y * y);
            for (int i = 0; i < 3; i++) s[i] = flat[i] * c + up[i] * y;
            Pose back;
            if (!undo(&C->cam, &back)) { turn(&back, s, C->sun_w); unit(C->sun_w); }
        }
        turn(&C->cam, C->sun_w, m->sun); unit(m->sun);
        turn(&C->cam, C->up_w, m->up); unit(m->up);
        memcpy(m->home, C->cam.t, sizeof m->home);
        float f = closed(g, pos, use, m->sun, m->up, land);
        C->dark = C->dark <= 0 ? f : C->dark * .8f + f * .2f;
        m->closed = C->dark;
        if (C->dark > .6f) C->closed = 1; else if (C->dark < .45f) C->closed = 0;
        float want = C->closed ? 0 : 1;
        if (C->fade <= 0) C->fade = 0;
        C->fade = want > C->fade ? fminf(C->fade + .07f, want) : fmaxf(C->fade - .07f, want);
        C->fade = C->fade < 1e-3f ? 1e-3f : C->fade > 1 ? 1 : C->fade;
        if (want == 0 && C->fade <= .07f) C->fade = 1e-3f;
    } else C->fade = 0;
    m->fade = C->fade <= 2e-3f ? 0 : C->fade;
}
