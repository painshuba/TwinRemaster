/* The remastered picture: taking notes from the machine, and the thread that draws from them (hd.h). */
#include <pthread.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <time.h>
#include <stdatomic.h>
#include "hd_int.h"

extern u8 *vram_texslot[4];

int hd_on;
#define DEFAULTS {4, HD_TEX_PAINTED, 1, 1, 1, 1, 1, 0, {-.55f, .6f, .6f}, .62f, .35f, 0, 0}
static HdSettings now = DEFAULTS;     /* the machine's thread owns these two, and writes `now` under mu */

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER, idle_cv = PTHREAD_COND_INITIALIZER;
static HdSettings wanted = DEFAULTS;
static int want_on;
static HdSnap *cur, *pending, *working, *spare[3];  /* cur: being written by the machine; pending: waits to be drawn */
static s64 clock_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
static HdSnap *last;                    /* graphics chip: the frame shown, kept to be drawn again in a new window */
static u32 frame_no;
static int running, quit, spares;
static pthread_t th;
static void (*ready_fn)(void);

/* pictures: one shown, one held by the reader, one being drawn */
typedef struct { u32 *px[2]; int scale; } Out;
static Out out[3];
static int front = -1, held = -1;
static u32 st_frames, st_ns;

HdRec *hd_line(int e, int l) { return cur->rec[e][l]; }
HdLine *hd_line_info(int e, int l) { return &cur->line[e][l]; }

void hd_configure(int on, const HdSettings *s) {
    pthread_mutex_lock(&mu);
    want_on = on;
    if (s) { wanted = *s; if (wanted.scale < 1 || wanted.scale > 4) wanted.scale = 4; if ((unsigned)wanted.textures > HD_TEX_PAINTED) wanted.textures = HD_TEX_PAINTED; }
    pthread_mutex_unlock(&mu);
}
void hd_profile(const char *code, HdSettings *s) {
    static const struct { char code[4]; float sun[3], crease, strength; int blobs, indoors; float roll[3], tile[2]; } P[] = {
        {"", {-.55f, .6f, .6f}, .62f, .35f, 0, 0, {0}, {0}},              /* any game */
        {"ADM", {-.6f, .37f, .69f}, .62f, .42f, 1, 1, {-25.4f, -40.0f, 31.34f}, {32, 32}},          /* Animal Crossing: Wild World: the camera always looks north */
    };
    u32 k = 0;
    for (u32 i = 1; i < sizeof P / sizeof *P; i++) if (code && !strncmp(code, P[i].code, 3)) k = i;
    memcpy(s->sun, P[k].sun, sizeof s->sun); s->crease = P[k].crease; s->strength = P[k].strength; s->blobs = P[k].blobs; s->indoors = P[k].indoors;
    memcpy(s->roll, P[k].roll, sizeof s->roll); memcpy(s->tile, P[k].tile, sizeof s->tile);
}
void hd_set_dir(const char *dir) { hd_tex_dir(dir); }

void hd_apply(void) {
    pthread_mutex_lock(&mu);
    now = wanted;
    int on = want_on && running;
    if (on && !hd_on) for (int e = 0; e < 2; e++) memset(cur->line[e], 0, sizeof cur->line[e]);
    if (!on && hd_on) front = -1;
    if (on && !hd_on) cur->has3d = 0;
    hd_on = on;
    pthread_mutex_unlock(&mu);
}

/* ---- the scene as sent: one list being filled, one complete, as the DS has them ---- */
static int gl_wanted, gl_on;
static Geo *geo_list[2];
void hd_want_gl(int want) { gl_wanted = want; }
int hd_gl_active(void) { return gl_on; }

void hd_polygon(Nds *s, G3dClipVtx *const *v, int n, int hidden) {
    const Gpu3d *g = &s->g3d;
    Geo *G = geo_list[0];
    if (!gl_on || G->npoly >= GEO_POLYS || G->nvtx + (u32)n > GEO_VERTS) return;
    u32 k = G->nproj;
    while (k && memcmp(G->proj[k - 1], g->proj, sizeof g->proj)) k--;
    if (k) k--;
    else { if (G->nproj == GEO_PROJ) return; k = G->nproj++; memcpy(G->proj[k], g->proj, sizeof g->proj); }
    u32 m = G->nmtx, near = m > 32 ? m - 32 : 0;
    while (m > near && memcmp(G->mtx[m - 1], g->pos, sizeof g->pos)) m--;
    if (m > near) m--;
    else { m = G->nmtx < GEO_MTX ? G->nmtx++ : GEO_MTX - 1; memcpy(G->mtx[m], g->pos, sizeof g->pos); }
    GeoPoly *p = &G->poly[G->npoly++];
    *p = (GeoPoly){g->attr, g->texparam, g->pltt, g->viewport, (u16)G->nvtx, (u16)m, (u8)n, (u8)k, (u8)hidden};
    for (int i = 0; i < n; i++) {
        const G3dClipVtx *c = v[i];
#define SIX(x) (u8)((x) < 0 ? 0 : (x) > 63 ? 63 : (x))
        G->vtx[G->nvtx++] = (GeoVtx){c->x, c->y, c->z, c->w, c->s, c->t, SIX(c->r), SIX(c->g), SIX(c->b), 0};
    }
}
void hd_swap(Nds *s) {
    if (!gl_on) return;
    Geo *t = geo_list[0]; geo_list[0] = geo_list[1]; geo_list[1] = t;
    t->swap = s->g3d.lists[s->g3d.cur ^ 1].swap;
    geo_list[0]->npoly = geo_list[0]->nvtx = geo_list[0]->nproj = geo_list[0]->nmtx = 0;
}

void hd_capture3d(Nds *s, const G3dList *L, const u64 *order, u32 nop) {
    const Gpu3d *g = &s->g3d;
    HdSnap *n = cur;
    pthread_mutex_lock(&mu);
    n->frame = ++frame_no;
    u32 oldest = working ? working->frame : frame_no;
    if (last && (s32)(last->frame - oldest) < 0) oldest = last->frame;
    if (pending && (s32)(pending->frame - oldest) < 0) oldest = pending->frame;
    pthread_mutex_unlock(&mu);
    memcpy(n->regs, g->regs, sizeof n->regs);
    n->disp3dcnt = g->disp3dcnt;
    if (g->disp3dcnt & 0x4000)
        for (int k = 0; k < 2; k++) { if (vram_texslot[2 + k]) memcpy(n->rear + 0x10000 * k, vram_texslot[2 + k], 0x20000); else memset(n->rear + 0x10000 * k, 0, 0x20000); }
    if (gl_on) {
        const Geo *G = geo_list[1];
        Geo *o = &n->geo;
        o->npoly = G->npoly; o->nvtx = G->nvtx; o->nproj = G->nproj; o->nmtx = G->nmtx; o->swap = L->swap;
        memcpy(o->poly, G->poly, G->npoly * sizeof *G->poly);
        memcpy(o->vtx, G->vtx, G->nvtx * sizeof *G->vtx);
        memcpy(o->proj, G->proj, G->nproj * sizeof *G->proj);
        memcpy(o->mtx, G->mtx, G->nmtx * sizeof *G->mtx);
        for (u32 i = 0; i < o->npoly; i++) o->tex[i] = (g->disp3dcnt & 1) ? hd_tex_find(o->poly[i].tex, o->poly[i].pltt, frame_no) : 0;
        n->has3d = 1;
        hd_tex_trim(oldest);
        return;
    }
    memcpy(n->L.vtx, L->vtx, L->nvtx * sizeof *L->vtx);
    memcpy(n->L.poly, L->poly, L->npoly * sizeof *L->poly);
    n->L.nvtx = L->nvtx; n->L.npoly = L->npoly; n->L.swap = L->swap;
    memcpy(n->order, order, L->npoly * sizeof *order);
    n->nop = nop;
    for (u32 i = 0; i < L->npoly; i++) n->ptex[i] = (g->disp3dcnt & 1) ? hd_tex_find(L->poly[i].tex, L->poly[i].pltt, frame_no) : 0;
    n->has3d = 1;
    hd_tex_trim(oldest);
}

void hd_submit(Nds *s) {
    if (gl_on) memcpy(cur->fb, s->fb, sizeof cur->fb);
    static int side[4], shown;          /* which screen had the 3D lately */
    int n3 = 0;
    for (int y = 0; y < SCREEN_H; y++) n3 += cur->line[0][y].is3d;
    for (int i = 3; i; i--) side[i] = side[i - 1];
    side[0] = cur->has3d && n3 > SCREEN_H / 2 ? 1 + cur->line[0][SCREEN_H / 2].screen : 0;
    cur->turns = side[0] && side[1] && side[0] != side[1] && side[1] != side[2] && side[2] && side[2] != side[3] && side[3];
    /* a drawing thread that takes every second frame must not get only those of one screen */
    int skip = cur->turns && shown == side[0];
    pthread_mutex_lock(&mu);
    if (!pending && spares && !skip) { shown = side[0]; pending = cur; cur = spare[--spares]; cur->has3d = 0; pthread_cond_signal(&cv); }
    /* else the drawing thread is behind: this frame is not shown, and its notes are written over */
    pthread_mutex_unlock(&mu);
}

/* ---- putting 2D and 3D together ---- */
static inline u32 c8(u32 c) { u32 r = c & 31, g = c >> 5 & 31, b = c >> 10 & 31; return (r << 3 | r >> 2) | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) << 16; }
static inline u32 c8_6(u32 c) { u32 r = c & 63, g = c >> 6 & 63, b = c >> 12 & 63; return (r << 2 | r >> 4) | (g << 2 | g >> 4) << 8 | (b << 2 | b >> 4) << 16; }
static inline u32 mix5(u32 a, u32 b, u32 ea, u32 eb) {      /* as gpu2d.c's blend_alpha */
    u32 o = 0;
    for (int k = 0; k < 15; k += 5) { u32 v = ((a >> k & 31) * ea + (b >> k & 31) * eb) >> 4; o |= (v > 31 ? 31 : v) << k; }
    return o;
}
static inline u32 bright5(u32 c, u32 y, int up) {
    u32 o = 0;
    for (int k = 0; k < 15; k += 5) { u32 v = c >> k & 31; v = up ? v + (((31 - v) * y) >> 4) : v - ((v * y) >> 4); o |= v << k; }
    return o;
}
static inline u32 mix8(u32 a, u32 b, u32 ea, u32 eb, int sh) {
    u32 o = 0;
    for (int k = 0; k < 24; k += 8) { u32 v = ((a >> k & 255) * ea + (b >> k & 255) * eb) >> sh; o |= (v > 255 ? 255 : v) << k; }
    return o;
}
static inline u32 bright8(u32 c, u32 y, int up) {
    u32 o = 0;
    for (int k = 0; k < 24; k += 8) { u32 v = c >> k & 255; v = up ? v + (((255 - v) * y) >> 4) : v - ((v * y) >> 4); o |= v << k; }
    return o;
}

/* The pixel as the DS makes it when no 3D is in it: in its 15 bits, so that it comes out the same. */
static u32 flat(const HdRec *r, const HdLine *H) {
    u32 c = r->c1;
    if (r->fl & HD_FX) {
        int first = H->bldcnt >> r->id1 & 1, second = H->bldcnt >> (8 + r->id2) & 1;
        if (r->fl & (HD_SEMI | HD_OBJALPHA) && second) c = r->fl & HD_OBJALPHA ? mix5(c, r->c2, (r->fl >> 4) + 1u, 15u - (r->fl >> 4)) : mix5(c, r->c2, H->eva, H->evb);
        else if (H->effect == 1 && first && second) c = mix5(c, r->c2, H->eva, H->evb);
        else if (H->effect >= 2 && first) c = bright5(c, H->ey, H->effect == 2);
    }
    if (H->mb == 1 || H->mb == 2) c = bright5(c, H->mf, H->mb == 1);
    return c8(c);
}
/* ... and with a 3D pixel v among its layers */
static u32 with3d(const HdRec *r, const HdLine *H, u32 v) {
    u32 a = v >> 18 & 31, c3 = c8_6(v), c;
    if (r->pos3d == 0) {
        c = c3;
        if (r->fl & HD_FX && H->bldcnt & 1) {
            if (H->effect == 1) { if (a < 31 && H->bldcnt >> (8 + r->id1) & 1) c = mix8(c3, c8(r->c1), a + 1, 31 - a, 5); }
            else if (H->effect >= 2) c = bright8(c, H->ey, H->effect == 2);
        }
    } else {                            /* seen only through the layer in front of it */
        c = c8(r->c1);
        if (r->fl & HD_FX) {
            int second = H->bldcnt >> 8 & 1, first = H->bldcnt >> r->id1 & 1;
            if (r->fl & (HD_SEMI | HD_OBJALPHA) && second) c = r->fl & HD_OBJALPHA ? mix8(c, c3, (r->fl >> 4) + 1u, 15u - (r->fl >> 4), 4) : mix8(c, c3, H->eva, H->evb, 4);
            else if (H->effect == 1 && first && second) c = mix8(c, c3, H->eva, H->evb, 4);
            else if (H->effect >= 2 && first) c = bright8(c, H->ey, H->effect == 2);
        }
    }
    if (H->mb == 1 || H->mb == 2) c = bright8(c, H->mf, H->mb == 1);
    return c;
}

/* Rounding off steps in pixel art: Scale2x, once per doubling. It only ever picks a neighbour's pixel, never mixes, and it picks whole
 * notes: a letter's rounded corner keeps its place in front of the 3D picture. Pixels are compared by what they show; under solid 3D
 * they all count as one, so a letter over 3D is rounded against it. */
static inline u32 key_of(const HdRec *r, const HdLine *H) {
    if (H->is3d && r->pos3d == 0 && r->fl & HD_SOLID3D) return ~0u;
    return r->c1 | (u32)r->id1 << 16 | (u32)(r->pos3d == 0) << 20 | (u32)(r->fl & (HD_SEMI | HD_OBJALPHA)) << 21;
}
typedef struct { const HdSnap *n; const HdGfx *g; Out *o; int shift, smooth, engine; u32 *key; u16 *idx[2]; } Comp;

static void band_keys(void *arg, int b) {
    const Comp *C = arg;
    for (int y = b * 8; y < b * 8 + 8; y++)
        for (int x = 0; x < SCREEN_W; x++) C->key[y * 256 + x] = key_of(&C->n->rec[C->engine][y][x], &C->n->line[C->engine][y]);
}
static void grow(const u32 *key, const u16 *in, u16 *o, u32 w, u32 h, u32 y0, u32 y1) {
    for (u32 y = y0; y < y1; y++) {
        const u16 *m = in + y * w, *u = y ? m - w : m, *d = y + 1 < h ? m + w : m;
        u16 *a = o + y * w * 4, *b = a + w * 2;
        for (u32 x = 0; x < w; x++) {
            u32 xl = x ? x - 1 : x, xr = x + 1 < w ? x + 1 : x;
            u16 e = m[x], B = u[x], D = m[xl], F = m[xr], G = d[x];
            u32 kB = key[B], kD = key[D], kF = key[F], kG = key[G];
            u16 p0 = e, p1 = e, p2 = e, p3 = e;
            if (kB != kG && kD != kF) {
                if (kD == kB) p0 = D;
                if (kB == kF) p1 = F;
                if (kD == kG) p2 = D;
                if (kG == kF) p3 = F;
            }
            a[2 * x] = p0; a[2 * x + 1] = p1; b[2 * x] = p2; b[2 * x + 1] = p3;
        }
    }
}
static void band_grow1(void *arg, int b) {
    const Comp *C = arg;
    static u16 same[192 * 256];
    static atomic_int made;
    if (b < 0) { for (int i = 0; i < 192 * 256; i++) same[i] = (u16)i; atomic_store(&made, 1); return; }
    grow(C->key, same, C->idx[0], 256, 192, (u32)b * 8, (u32)b * 8 + 8);
}
static void band_grow2(void *arg, int b) { const Comp *C = arg; grow(C->key, C->idx[0], C->idx[1], 512, 384, (u32)b * 16, (u32)b * 16 + 16); }

static void band_mix(void *arg, int b) {
    const Comp *C = arg;
    int f = 1 << C->shift, W = SCREEN_W << C->shift;
    const u16 *idx = C->smooth && C->shift ? C->idx[C->shift - 1] : 0;
    const HdRec *recs = C->n->rec[C->engine][0];
    for (int y = b * 8; y < b * 8 + 8; y++) {
        const HdLine *H = &C->n->line[C->engine][y];
        int use3d = H->is3d && C->n->has3d;
        u32 fl[SCREEN_W];               /* this line's own pixels, worked out once */
        for (int x = 0; x < SCREEN_W; x++) fl[x] = flat(recs + y * 256 + x, H);
        for (int k = 0; k < f; k++) {
            int Y = y * f + k;
            u32 *o = C->o->px[H->screen & 1] + (size_t)Y * (size_t)W;
            const u32 *g3 = use3d ? C->g->color + (size_t)Y * (size_t)W : 0;
            for (int x = 0; x < SCREEN_W; x++) {
                u32 hx = ((u32)x + H->hofs) & 511;
                const u32 *v = use3d && hx < 256 ? g3 + (hx << C->shift) : 0;
                for (int j = 0; j < f; j++) {
                    u32 i = idx ? idx[(size_t)Y * (size_t)W + (size_t)(x * f + j)] : (u32)(y * 256 + x);
                    const HdRec *r = recs + i;
                    u32 c;
                    if (v && r->pos3d < 2 && (v[j] >> 18 & 31)) c = with3d(r, H, v[j]);
                    else c = i >> 8 == (u32)y ? fl[i & 255] : flat(r, H);
                    *o++ = 0xFF000000u | c;
                }
            }
        }
    }
}


/* ---- with the graphics chip ---- */
static int gl_state;                    /* 1 it works, -1 it does not */
static struct { int set; void *win; } new_win[2];
static struct { int want, screen, w, h, ok; u32 *px; } grab;

/* with mu held; 1 when the frame should be drawn again */
static int gl_errands(void) {
    int again = 0;
    for (int i = 0; i < 2; i++) if (new_win[i].set) {
        void *w = new_win[i].win;
        pthread_mutex_unlock(&mu); gl_window(i, w); pthread_mutex_lock(&mu);
        new_win[i].set = 0; again |= w != 0;
        pthread_cond_broadcast(&idle_cv);
    }
    if (grab.want) {
        HdSettings S = now;
        pthread_mutex_unlock(&mu);
        int ok = last && !gl_grab(last, &S, grab.screen, grab.w, grab.h, grab.px);
        pthread_mutex_lock(&mu);
        grab.ok = ok; grab.want = 0;
        pthread_cond_broadcast(&idle_cv);
    }
    return again;
}
static void *gl_thread(void *arg) {
    (void)arg;
#ifdef __linux__
    prctl(PR_SET_NAME, "hd-draw");
#endif
    int ok = !gl_open();
    pthread_mutex_lock(&mu);
    gl_state = ok ? 1 : -1;
    pthread_cond_broadcast(&idle_cv);
    while (ok && !quit) {
        int again = gl_errands();
        if (!pending && !(again && last)) {
            if (quit || new_win[0].set || new_win[1].set || grab.want) continue;
            pthread_cond_broadcast(&idle_cv);
            pthread_cond_wait(&cv, &mu);
            continue;
        }
        HdSnap *n = pending ? pending : last;
        if (pending) { pending = 0; if (last) spare[spares++] = last; last = 0; }
        working = n;
        HdSettings S = now;
        pthread_mutex_unlock(&mu);
        s64 t0 = clock_ns();
        gl_draw(n, &S);
        s64 t1 = clock_ns();
        pthread_mutex_lock(&mu);
        working = 0; last = n;
        st_frames++; st_ns = (u32)(t1 - t0);
        pthread_cond_broadcast(&idle_cv);
    }
    pthread_mutex_unlock(&mu);
    if (ok) gl_close();
    return 0;
}
void hd_window(int screen, void *w) {
    pthread_mutex_lock(&mu);
    new_win[screen & 1].win = w; new_win[screen & 1].set = 1;
    pthread_cond_signal(&cv);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 2;       /* a driver stuck with a dying window must not freeze the app; EGL holds the window itself */
    while (running && !quit && new_win[screen & 1].set) if (pthread_cond_timedwait(&idle_cv, &mu, &t)) break;
    pthread_mutex_unlock(&mu);
}
int hd_grab(int screen, int w, int h, u32 *px) {
    pthread_mutex_lock(&mu);
    grab.screen = screen; grab.w = w; grab.h = h; grab.px = px; grab.want = 1;
    pthread_cond_signal(&cv);
    while (grab.want) pthread_cond_wait(&idle_cv, &mu);
    pthread_mutex_unlock(&mu);
    return !grab.ok;
}

static void *draw_thread(void *arg) {
    (void)arg;
#ifdef __linux__
    prctl(PR_SET_NAME, "hd-draw");       /* its helpers inherit the name: host.c finds them by it */
#endif
    const size_t most = (size_t)SCREEN_W * SCREEN_H * 16;
    HdGfx *g = calloc(1, sizeof *g);
    u32 *key = malloc(SCREEN_W * SCREEN_H * 4);
    u16 *i1 = malloc(SCREEN_W * SCREEN_H * 4 * 2), *i2 = malloc(most * 2);
    int ok = g && key && i1 && i2;
    if (ok) { g->color = malloc(most * 4); g->depth = malloc(most * 4); g->pattr = malloc(most * 4); ok = g->color && g->depth && g->pattr; }
    for (int i = 0; ok && i < 3; i++) for (int k = 0; k < 2; k++) ok = (out[i].px[k] = calloc(most, 4)) != 0;
    if (ok) band_grow1(0, -1);
    pthread_mutex_lock(&mu);
    for (;;) {
        while (!pending && !quit) { pthread_cond_broadcast(&idle_cv); pthread_cond_wait(&cv, &mu); }
        if (quit) break;
        HdSnap *n = working = pending;
        HdSettings S = now;
        int o = 0;
        while (o == front || o == held) o++;
        pending = 0;
        pthread_mutex_unlock(&mu);
        s64 t0 = clock_ns();
        if (ok) {
            int shift = S.scale >= 3 ? 2 : S.scale == 2 ? 1 : 0;
            if (n->has3d) hd_tex_prepare(n->ptex, n->L.npoly, S.textures);
            if (n->has3d) hd_raster(n, g, shift);
            for (int e = 0; e < 2; e++) {
                Comp C = {n, g, &out[o], shift, S.smooth2d, e, key, {i1, i2}};
                if (S.smooth2d && shift) {
                    hd_workers_run(24, band_keys, &C);
                    hd_workers_run(24, band_grow1, &C);
                    if (shift == 2) hd_workers_run(24, band_grow2, &C);
                }
                hd_workers_run(24, band_mix, &C);
            }
            if (n->turns && front >= 0 && out[front].scale == 1 << shift) { int k = !(n->line[0][96].screen & 1); memcpy(out[o].px[k], out[front].px[k], (size_t)SCREEN_W * SCREEN_H * 4 << 2 * shift); }
            out[o].scale = 1 << shift;
        }
        s64 t1 = clock_ns();
        pthread_mutex_lock(&mu);
        if (ok && hd_on) front = o;
        st_frames++; st_ns = (u32)(t1 - t0);
        working = 0;
        spare[spares++] = n;
        pthread_cond_broadcast(&idle_cv);
        if (ok && ready_fn) { pthread_mutex_unlock(&mu); ready_fn(); pthread_mutex_lock(&mu); }
    }
    pthread_mutex_unlock(&mu);
    if (g) { free(g->color); free(g->depth); free(g->pattr); }
    free(g); free(key); free(i1); free(i2);
    return 0;
}

void hd_start(void (*ready)(void)) {
    if (running) return;
    cur = calloc(1, sizeof *cur); spare[0] = calloc(1, sizeof *cur); spare[1] = calloc(1, sizeof *cur);
    spares = 2;
    scene_forget();
    ready_fn = ready; quit = 0;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 2 << 20);
    if (cur && spare[0] && spare[1] && gl_wanted && (geo_list[0] = calloc(1, sizeof(Geo))) && (geo_list[1] = calloc(1, sizeof(Geo))) && (spare[2] = calloc(1, sizeof *cur))) {
        spares = 3;
        gl_state = 0;
        if (!pthread_create(&th, &at, gl_thread, 0)) {
            pthread_mutex_lock(&mu);
            while (!gl_state) pthread_cond_wait(&idle_cv, &mu);
            pthread_mutex_unlock(&mu);
            if (gl_state > 0) running = gl_on = 1;
            else { pthread_join(th, 0); spares = 2; }
        }
    }
    if (!running && cur && spare[0] && spare[1]) running = !pthread_create(&th, &at, draw_thread, 0);
    pthread_attr_destroy(&at);
}
void hd_stop(void) {
    if (!running) return;
    pthread_mutex_lock(&mu); quit = 1; hd_on = 0; front = -1; pthread_cond_signal(&cv); pthread_mutex_unlock(&mu);
    pthread_join(th, 0);
    running = 0;
    gl_on = 0;
    hd_tex_shutdown();
}
const u32 *hd_acquire(int screen, int *scale) {
    pthread_mutex_lock(&mu);
    held = front;
    const u32 *p = held >= 0 ? out[held].px[screen & 1] : 0;
    if (p) *scale = out[held].scale;
    pthread_mutex_unlock(&mu);
    return p;
}
void hd_release(void) { pthread_mutex_lock(&mu); held = -1; pthread_mutex_unlock(&mu); }
const HdSnap *hd_last(void) { return last; }         /* tools only, after hd_wait */
void hd_wait(void) {
    pthread_mutex_lock(&mu);
    while (running && (pending || working)) pthread_cond_wait(&idle_cv, &mu);
    pthread_mutex_unlock(&mu);
}
void hd_stats(u32 *frames, u32 *ns, u32 *textures) { pthread_mutex_lock(&mu); *frames = st_frames; *ns = st_ns; *textures = hd_tex_made; pthread_mutex_unlock(&mu); }
