/* The remastered picture's textures: found by what they look like, enlarged and filtered, kept as PNG files.
 *
 *   <key>.png                               the player's own, at 1, 2, 4 or 8 times the original's size: used before anything else
 *   <key>-smooth.png, <key>-painted.png     what the filters make: a start for one's own, and for the processor's picture a saving */
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include "hd_int.h"
#include "hd_png.h"

extern u8 *vram_texslot[4], *vram_texpal[8];

#define BUCKETS 4096u
#define KEEP_BYTES (768u << 20)         /* textures in memory: more than this and the longest unused go */
#define DISK_FILES 8000                 /* new files a folder may grow to: a game that animates its palettes makes ever new ones */

static HdTex *bucket[BUCKETS];
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;     /* bytes, and the save queue below */
static u64 total_bytes;
static char tex_dir[512];
u32 hd_tex_made;

/* ---- which texture is it ---- */
static inline u64 mix(u64 h, u64 v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ h >> 29; }
static u64 hash_part(u64 h, const u8 *p, u32 n) {
    u32 i = 0;
    if (!p) return mix(h, n);           /* no bank there: reads as zero */
    for (u64 v; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); h = mix(h, v); }
    for (; i < n; i++) h = mix(h, p[i]);
    return h;
}
static u64 hash_vram(u64 h, u32 a, u32 n) {
    while (n) { u32 o = a & 0x1FFFF, k = 0x20000 - o < n ? 0x20000 - o : n; const u8 *p = vram_texslot[(a >> 17) & 3]; h = hash_part(h, p ? p + o : 0, k); a += k; n -= k; }
    return h;
}
static u64 hash_pal(u64 h, u32 a, u32 n) {
    while (n) { u32 o = a & 0x3FFF, k = 0x4000 - o < n ? 0x4000 - o : n; const u8 *p = vram_texpal[(a >> 14) & 7]; h = hash_part(h, p ? p + o : 0, k); a += k; n -= k; }
    return h;
}

/* from the memory it lies in: quick, but the same texture can have several, as colours it does not use count too */
static u64 quick_key(u32 tex, u32 pltt) {
    static const u8 bits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
    static const u16 colours[8] = {0, 32, 4, 16, 256, 0, 8, 0};
    u32 fmt = (tex >> 26) & 7, w = 8u << ((tex >> 20) & 7), h = 8u << ((tex >> 23) & 7), base = (tex & 0xFFFF) * 8, pb = pltt * (fmt == 2 ? 8 : 16);
    u64 k = mix(0x5457494E48440001ull, fmt | w << 4 | h << 16 | ((tex >> 29) & 1) << 31);
    k = hash_vram(k, base, w * h * bits[fmt] / 8);
    if (fmt == 5) {                     /* each 4x4 block names its own colours */
        u32 at = 0x20000 + ((base >> 17 & 2) ? 0x10000 : 0) + ((base & 0x1FFFF) >> 1), n = w * h / 16, top = 0;
        const u8 *p = vram_texslot[1];
        k = hash_vram(k, at, n * 2);
        for (u32 i = 0; p && i < n; i++) { u16 v; memcpy(&v, p + ((at + i * 2) & 0x1FFFF), 2); if ((v & 0x3FFFu) > top) top = v & 0x3FFF; }
        k = hash_pal(k, pb, top * 4 + 8 > 0x20000 ? 0x20000 : top * 4 + 8);
    } else k = hash_pal(k, pb, colours[fmt] * 2u);
    return k ? k : 1;
}

/* from its pixels: the name of its PNG */
static u64 content_key(u32 *px, u32 w, u32 h, int cutout) {
    for (u32 i = 0; i < w * h; i++) if (!(px[i] >> 24)) px[i] = 0;
    u64 k = hash_part(mix(0x5457494E48440002ull, w | h << 12 | (u32)cutout << 24), (const u8 *)px, w * h * 4);
    return k ? k : 1;
}
static u32 *decode(u32 tex, u32 pltt, u64 *key) {
    u32 w = 8u << ((tex >> 20) & 7), h = 8u << ((tex >> 23) & 7), fmt = (tex >> 26) & 7, *px = malloc((size_t)w * h * 4);
    if (px) { gpu3d_decode_texture(tex, pltt, px); *key = content_key(px, w, h, fmt != 1 && fmt != 6); }
    return px;
}
u64 hd_tex_key(u32 tex, u32 pltt) { u64 k = 0; free(decode(tex & 0x3FFFFFFF, pltt, &k)); return k; }

/* Whether opposite edges go on into each other: they differ no more than neighbouring rows or columns inside do. */
static int far_apart(u32 a, u32 b) { int d = 0; for (int s = 0; s < 32; s += 8) d += abs((int)(a >> s & 255) - (int)(b >> s & 255)); return d; }
u32 hd_tex_continues(const u32 *px, u32 w, u32 h) {
    u32 r = 0;
    for (int v = 0; v < 2; v++) {
        u32 along = v ? w : h, across = v ? h : w, st = v ? w : 1, sl = v ? 1 : w;
        u64 edge = 0, in = 0;
        u32 holes = 0;                  /* solid at one edge, clear at the other */
        for (u32 i = 0; i < along; i++) {
            const u32 *p = px + (size_t)i * sl;
            edge += (u64)far_apart(p[0], p[(size_t)(across - 1) * st]);
            holes += (p[0] >> 31) != (p[(size_t)(across - 1) * st] >> 31);
            for (u32 k = 0; k + 1 < across; k++) in += (u64)far_apart(p[(size_t)k * st], p[(size_t)(k + 1) * st]);
        }
        if (holes * 16 <= along && edge * (across - 1) <= in * 2 + (u64)along * (across - 1) * 6) r |= 1u << v;
    }
    return r;
}
static struct { u64 quick; HdTex *t; } known[8192];

/* the same parameters again in one frame are the same texture: video memory does not change while a frame is drawn */
static struct { u32 frame, tex, pltt; HdTex *t; } seen[1024];

HdTex *hd_tex_find(u32 tex, u32 pltt, u32 frame) {
    u32 fmt = (tex >> 26) & 7;
    if (!fmt) return 0;
    tex &= 0x3FF0FFFF;
    u32 m = (u32)(mix(mix(0, tex), pltt) >> 32) & 1023;
    if (seen[m].t && seen[m].frame == frame && seen[m].tex == tex && seen[m].pltt == pltt) return seen[m].t;
    tex &= ~0xF0000u;                   /* how it repeats is the polygon's matter */
    u64 quick = quick_key(tex, pltt), key;
    HdTex *t = 0;
    if (known[quick & 8191].quick == quick) t = known[quick & 8191].t;
    if (!t) {
        u32 *px = decode(tex, pltt, &key);
        if (!px) return 0;
        t = bucket[key % BUCKETS];
        while (t && t->key != key) t = t->next;
        if (t) free(px);
        else {
            if (!(t = calloc(1, sizeof *t))) { free(px); return 0; }
            t->key = key; t->w = 8u << ((tex >> 20) & 7); t->h = 8u << ((tex >> 23) & 7); t->raw = px;
            t->cutout = fmt != 1 && fmt != 6;
            t->wrap = hd_tex_continues(px, t->w, t->h);
            t->white = 1;
            for (u32 i = 0; i < t->w * t->h && !t->holes; i++) t->holes = !(px[i] >> 24);
            for (u32 i = 0; i < t->w * t->h && t->white; i++) if (px[i] >> 28 && (px[i] & 0xF0F0F0) != 0xF0F0F0) t->white = 0;
            t->next = bucket[key % BUCKETS]; bucket[key % BUCKETS] = t;
            pthread_mutex_lock(&mu); t->bytes = t->w * t->h * 4; total_bytes += t->bytes; pthread_mutex_unlock(&mu);
        }
        known[quick & 8191].quick = quick; known[quick & 8191].t = t;
    }
    t->last = frame;
    seen[m].frame = frame; seen[m].tex = tex; seen[m].pltt = pltt; seen[m].t = t;
    return t;
}

static void drop_levels(HdTex *t) {
    u32 n = 0;
    for (int i = 0; i < HD_LEVELS; i++) {
        if (t->lv[i]) { u32 w = (t->w << t->kshift) >> i, h = (t->h << t->kshift) >> i; n += w * h * 4; }
        free(t->lv[i]); t->lv[i] = 0;
    }
    t->built = 0;
    pthread_mutex_lock(&mu); t->bytes -= n; total_bytes -= n; pthread_mutex_unlock(&mu);
}

void hd_tex_trim(u32 oldest) {
    pthread_mutex_lock(&mu); u64 have = total_bytes; pthread_mutex_unlock(&mu);
    if (have <= KEEP_BYTES) return;
    for (u32 age = 1800; ; age /= 4) {
        for (u32 b = 0; b < BUCKETS; b++)
            for (HdTex **p = &bucket[b]; *p;) {
                HdTex *t = *p;
                if ((s32)(oldest - t->last) <= (s32)age) { p = &t->next; continue; }
                *p = t->next;
                drop_levels(t);
                if (t->gl) gl_forget(t->gl);
                pthread_mutex_lock(&mu); total_bytes -= t->bytes; have = total_bytes; pthread_mutex_unlock(&mu);
                free(t->raw); free(t);
            }
        if (have <= KEEP_BYTES * 3ull / 4 || !age) break;
    }
    memset(seen, 0, sizeof seen); memset(known, 0, sizeof known);
}

/* ---- enlarging ---- */
static u32 at_edge(s32 v, u32 n, int rep, int flip) {
    if (!rep) return v < 0 ? 0 : v >= (s32)n ? n - 1 : (u32)v;
    if (flip && (v & (s32)n)) return n - 1 - ((u32)v & (n - 1));
    return (u32)v & (n - 1);
}
static inline int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* Clear texels get the colour of the solid ones around them, so that no dark rim shows where the two are mixed. */
void hd_tex_bleed(u32 *px, u32 w, u32 h) {
    u32 *src = malloc((size_t)w * h * 4);
    if (!src) return;
    for (int pass = 0; pass < 3; pass++) {
        int left = 0;
        memcpy(src, px, (size_t)w * h * 4);
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x++) {
                u32 r = 0, g = 0, b = 0, n = 0;
                if (src[y * w + x] >> 24) continue;         /* alpha 1..: solid, or filled in a pass before */
                for (int dy = -1; dy < 2; dy++) for (int dx = -1; dx < 2; dx++) {
                    if (y + (u32)dy >= h || x + (u32)dx >= w) continue;
                    u32 c = src[(y + (u32)dy) * w + x + (u32)dx];
                    if (c >> 24) { r += c & 255; g += c >> 8 & 255; b += c >> 16 & 255; n++; }
                }
                if (n) px[y * w + x] = r / n | (g / n) << 8 | (b / n) << 16 | 1u << 24;
                else left = 1;
            }
        if (!left) break;
    }
    free(src);
}

/* Bicubic, 1 << k times as large, columns then rows. Colours use the family of cubics between Catmull-Rom (b = 0: crisp) and the
 * B-spline (b = 1: soft, no steps left); the alpha always the B-spline, as cutting it at a half afterwards makes it sharp again,
 * and an outline of whole texels becomes a curve. */
static void taps(int k, double b, s16 co[4][4]) {
    int f = 1 << k;
    double c = (1 - b) / 2;
    for (int i = 0; i < f; i++) {
        double t = (i + 0.5) / f - 0.5; if (t < 0) t += 1;
        int sum = 0;
        for (int n = 0; n < 4; n++) {
            double d = n == 0 ? 1 + t : n == 1 ? t : n == 2 ? 1 - t : 2 - t;
            double v = d < 1 ? ((12 - 9 * b - 6 * c) * d * d * d + (-18 + 12 * b + 6 * c) * d * d + 6 - 2 * b) / 6
                             : ((-b - 6 * c) * d * d * d + (6 * b + 30 * c) * d * d + (-12 * b - 48 * c) * d + 8 * b + 24 * c) / 6;
            co[i][n] = (s16)(v * 64 + (v < 0 ? -.5 : .5));
            sum += co[i][n];
        }
        co[i][t < .5 ? 1 : 2] = (s16)(co[i][t < .5 ? 1 : 2] + 64 - sum);
    }
}
static u32 tap4(const u32 *p, const s16 *c, const s16 *ca) {
    u32 o = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const s16 *w = sh == 24 ? ca : c;
        int v = 0;
        for (int i = 0; i < 4; i++) v += (int)(p[i] >> sh & 255) * w[i];
        o |= (u32)clamp8((v + 32) >> 6) << sh;
    }
    return o;
}
static u32 *bicubic(const u32 *src, u32 w, u32 h, u32 wrap, int k, double soft) {
    s16 co[4][4], ca[4][4];
    u32 f = 1u << k, W = w << k, H = h << k;
    u32 *mid = malloc((size_t)W * h * 4), *out = malloc((size_t)W * H * 4);
    if (!mid || !out) { free(mid); free(out); return 0; }
    taps(k, soft, co); taps(k, 1, ca);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < W; x++) {
            u32 p[4];
            s32 b = (s32)(x >> k) - ((x & (f - 1)) < f / 2 ? 1 : 0);
            for (s32 i = 0; i < 4; i++) p[i] = src[y * w + at_edge(b + i - 1, w, wrap & 1, 0)];
            mid[y * W + x] = tap4(p, co[x & (f - 1)], ca[x & (f - 1)]);
        }
    for (u32 y = 0; y < H; y++) {
        s32 b = (s32)(y >> k) - ((y & (f - 1)) < f / 2 ? 1 : 0);
        const u32 *r[4];
        for (s32 i = 0; i < 4; i++) r[i] = mid + (size_t)at_edge(b + i - 1, h, wrap >> 1 & 1, 0) * W;
        for (u32 x = 0; x < W; x++) { u32 p[4] = {r[0][x], r[1][x], r[2][x], r[3][x]}; out[y * W + x] = tap4(p, co[y & (f - 1)], ca[y & (f - 1)]); }
    }
    free(mid);
    return out;
}

/* Kuwahara: a texel becomes the average of whichever of the four squares around it varies least, which flattens noise and
 * dithering into brush strokes and keeps edges sharp. The squares are read from running sums, modulo 2^32: their
 * differences are right all the same. */
#define KR 3
static void kuwahara(u32 *px, u32 w, u32 h, u32 wrap) {
    u32 W = w + 2 * KR + 1, H = h + 2 * KR + 1;
    u32 (*sum)[4] = malloc((size_t)W * H * sizeof *sum);
    if (!sum) return;
    memset(sum, 0, W * sizeof *sum);
    for (u32 y = 1; y < H; y++) {
        const u32 *r = px + (size_t)at_edge((s32)y - 1 - KR, h, wrap >> 1 & 1, 0) * w;
        u32 a[4] = {0, 0, 0, 0};
        memset(sum[y * W], 0, sizeof *sum);
        for (u32 x = 1; x < W; x++) {
            u32 c = r[at_edge((s32)x - 1 - KR, w, wrap & 1, 0)], cr = c & 255, cg = c >> 8 & 255, cb = c >> 16 & 255;
            a[0] += cr; a[1] += cg; a[2] += cb; a[3] += cr * cr + cg * cg + cb * cb;
            for (int i = 0; i < 4; i++) sum[y * W + x][i] = sum[(y - 1) * W + x][i] + a[i];
        }
    }
    const u32 n = (KR + 1) * (KR + 1);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            u32 best = ~0u, col = 0;
            for (int q = 0; q < 4; q++) {
                u32 x0 = x + (q & 1 ? KR : 0), y0 = y + (q & 2 ? KR : 0), s[4];
                const u32 *a = sum[y0 * W + x0], *b = sum[y0 * W + x0 + KR + 1], *c = sum[(y0 + KR + 1) * W + x0], *d = sum[(y0 + KR + 1) * W + x0 + KR + 1];
                for (int i = 0; i < 4; i++) s[i] = d[i] - b[i] - c[i] + a[i];
                u32 var = s[3] - (s[0] * s[0] + s[1] * s[1] + s[2] * s[2]) / n;
                if (var < best) { best = var; col = (s[0] + n / 2) / n | (s[1] + n / 2) / n << 8 | (s[2] + n / 2) / n << 16; }
            }
            px[y * w + x] = (px[y * w + x] & 0xFF000000u) | col;
        }
    free(sum);
}

static u32 *halve(const u32 *s, u32 w, u32 h) {
    u32 W = w / 2, H = h / 2, *o = malloc((size_t)W * H * 4);
    for (u32 y = 0; o && y < H; y++)
        for (u32 x = 0; x < W; x++) {
            const u32 p[4] = {s[2 * y * w + 2 * x], s[2 * y * w + 2 * x + 1], s[(2 * y + 1) * w + 2 * x], s[(2 * y + 1) * w + 2 * x + 1]};
            u32 r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int i = 0; i < 4; i++) { u32 k = (p[i] >> 24) + 1; r += (p[i] & 255) * k; g += (p[i] >> 8 & 255) * k; b += (p[i] >> 16 & 255) * k; a += p[i] >> 24; n += k; }
            o[y * W + x] = r / n | (g / n) << 8 | (b / n) << 16 | ((a + 2) / 4) << 24;
        }
    return o;
}

/* ---- the PNG folder: written by a thread of its own ---- */
typedef struct Save { struct Save *next; char path[600]; u32 *px, w, h; HdTex like; int filter; } Save_;     /* like.raw: still to be made, from this copy */
static Save_ *save_q;
static int save_n, save_run, save_files;
static pthread_t save_th;
static pthread_cond_t save_cv = PTHREAD_COND_INITIALIZER;

static void make_picture(HdTex *t, int filter, u32 **px);
static void *saver(void *arg) {
    (void)arg;
    if (nice(10) < 0) {}
    pthread_mutex_lock(&mu);
    for (;;) {
        while (!save_q && save_run) pthread_cond_wait(&save_cv, &mu);
        Save_ *j = save_q;
        if (!j) break;
        save_q = j->next;
        pthread_mutex_unlock(&mu);
        if (j->like.raw) { make_picture(&j->like, j->filter, &j->px); j->w = j->like.w << j->like.kshift; j->h = j->like.h << j->like.kshift; free(j->like.raw); }
        int bad = !j->px || png_write(j->path, j->px, j->w, j->h);
        free(j->px); free(j);
        pthread_mutex_lock(&mu);
        save_n--;
        if (bad) save_files = DISK_FILES;       /* no room, most likely: write no more in this run */
    }
    pthread_mutex_unlock(&mu);
    return 0;
}

static const char *const filter_name[3] = {"original", "smooth", "painted"};
static void tex_path(const HdTex *t, const char *suffix, char *out, size_t n) { snprintf(out, n, "%s/%016llx%s%s.png", tex_dir, (unsigned long long)t->key, *suffix ? "-" : "", suffix); }

static void save(HdTex *t, int filter) {
    char path[600];
    t->saved = 1;
    if (!tex_dir[0]) return;
    tex_path(t, filter_name[filter], path, sizeof path);
    if (!t->lv[0] && !access(path, F_OK)) return;       /* from an earlier run */
    pthread_mutex_lock(&mu);
    if (save_files >= DISK_FILES) { pthread_mutex_unlock(&mu); return; }
    if (save_n >= (t->lv[0] ? 32 : 256)) { t->saved = 0; pthread_mutex_unlock(&mu); return; }      /* later */
    pthread_mutex_unlock(&mu);
    u32 w = t->w << t->kshift, h = t->h << t->kshift;
    Save_ *j = malloc(sizeof *j);
    if (!t->lv[0]) { w = t->w; h = t->h; }
    u32 *px = malloc((size_t)w * h * 4);
    if (!j || !px) { free(j); free(px); return; }
    memcpy(px, t->lv[0] ? t->lv[0] : t->raw, (size_t)w * h * 4);
    memset(&j->like, 0, sizeof j->like);
    memcpy(j->path, path, sizeof path); j->px = t->lv[0] ? px : 0; j->w = w; j->h = h; j->filter = filter;
    if (!t->lv[0]) { j->like = *t; j->like.raw = px; }
    pthread_mutex_lock(&mu);
    if (!save_run) { save_run = 1; if (pthread_create(&save_th, 0, saver, 0)) save_run = 0; }
    if (save_run) { j->next = save_q; save_q = j; save_n++; save_files++; pthread_cond_signal(&save_cv); j = 0; }
    pthread_mutex_unlock(&mu);
    if (j) { free(px); free(j); }
}

static u32 *load(const HdTex *t, const char *suffix, int *k) {
    char path[600];
    u32 w, h;
    if (!tex_dir[0]) return 0;
    tex_path(t, suffix, path, sizeof path);
    if (access(path, R_OK)) return 0;
    u32 *px = png_read(path, &w, &h, 8192);
    for (*k = 0; px && *k < 4; ++*k) if (w == t->w << *k && h == t->h << *k) return px;
    if (px) fprintf(stderr, "hd: %s is %ux%u, not 1, 2, 4 or 8 times %ux%u: not used\n", path, w, h, t->w, t->h);
    free(px);
    return 0;
}

int hd_tex_grow(const HdTex *t, int filter) { return filter == HD_TEX_ORIGINAL ? 0 : t->w * t->h <= 256 * 256 ? 2 : t->w * t->h <= 512 * 512 ? 1 : 0; }

/* Several textures at once, a thread each. */
typedef struct { HdTex *t; int filter, made; } Make;
static void make_picture(HdTex *t, int filter, u32 **out) {
    u32 *src = malloc((size_t)t->w * t->h * 4), *px;
    int k = hd_tex_grow(t, filter);
    *out = 0;
    if (!src) return;
    memcpy(src, t->raw, (size_t)t->w * t->h * 4);
    hd_tex_bleed(src, t->w, t->h);
    if (k) {
        px = bicubic(src, t->w, t->h, t->wrap, k, filter == HD_TEX_PAINTED ? .7 : .2);
        free(src);
        if (!px) return;
        if (filter == HD_TEX_PAINTED) kuwahara(px, t->w << k, t->h << k, t->wrap);
    } else px = src;
    t->kshift = k; *out = px;
}
static void make(void *arg, int i) {
    Make *m = (Make *)arg + i;
    HdTex *t = m->t;
    int k = 0;
    u32 *px = m->filter == HD_TEX_ORIGINAL ? 0 : load(t, "", &k);
    if (!px && m->filter != HD_TEX_ORIGINAL) px = load(t, filter_name[m->filter], &k);
    m->made = 0;
    if (!px) {
        make_picture(t, m->filter, &px);
        if (!px) return;
        k = t->kshift;
        m->made = m->filter != HD_TEX_ORIGINAL;
    }
    t->kshift = k; t->lv[0] = px;
    for (int i2 = 1; i2 < HD_LEVELS && i2 <= k + 1; i2++) if (!(t->lv[i2] = halve(t->lv[i2 - 1], (t->w << k) >> (i2 - 1), (t->h << k) >> (i2 - 1)))) break;
    t->saved = !m->made;
}

void hd_tex_prepare(HdTex *const *list, u32 count, int filter) {
    Make m[64];
    int n = 0;
    u32 texels = 0;
    for (u32 i = 0; i < count; i++) {
        HdTex *t = list[i];
        if (!t || t->built == filter + 1) {
            if (t && !t->saved) save(t, filter);
            continue;
        }
        if (n == 64 || texels > 128 * 1024) continue;       /* the rest at the next frames; until then it shows as it was */
        if (t->built > 0) drop_levels(t);
        t->built = -1 - filter;         /* being made: a later polygon with it does not ask again */
        int dup = 0;
        for (int k = 0; k < n; k++) dup |= m[k].t == t;
        if (dup) continue;
        m[n].t = t; m[n++].filter = filter;
        texels += t->w * t->h;
    }
    if (!n) return;
    hd_workers_run(n, make, m);
    for (int i = 0; i < n; i++) {
        HdTex *t = m[i].t;
        u32 b = 0;
        t->built = t->lv[0] ? filter + 1 : 0;
        for (int k = 0; k < HD_LEVELS; k++) if (t->lv[k]) b += ((t->w << t->kshift) >> k) * ((t->h << t->kshift) >> k) * 4;
        pthread_mutex_lock(&mu); t->bytes += b; total_bytes += b; pthread_mutex_unlock(&mu);
        hd_tex_made++;
        if (!t->saved) save(t, filter);
    }
}

/* with the graphics chip: see hd_gl.c for how it makes the others */
static u64 own[1024];                   /* the keys with a <key>.png, sorted out once when the folder is set */
static int nown;
void hd_tex_custom(HdTex *const *list, u32 count, int filter) {
    for (u32 i = 0; i < count; i++) {
        HdTex *t = list[i];
        if (!t || t->built == filter + 1) continue;
        if (t->built > 0) drop_levels(t);
        t->built = filter + 1; t->saved = filter == HD_TEX_ORIGINAL;
        if (!t->gl_bytes) {             /* what it takes on the graphics chip counts as well */
            t->gl_bytes = 1;
            pthread_mutex_lock(&mu); u32 b = ((t->w * t->h * 4) << 2 * hd_tex_grow(t, filter)) / 3 * 4; t->bytes += b; total_bytes += b; pthread_mutex_unlock(&mu);
        }
        hd_tex_made++;
        for (int k = 0; k < nown && filter != HD_TEX_ORIGINAL; k++) if (own[k] == t->key) {
            int up = 0;
            if ((t->lv[0] = load(t, "", &up))) {
                t->kshift = up; t->saved = 1;
                pthread_mutex_lock(&mu); u32 b = (t->w << up) * (t->h << up) * 4; t->bytes += b; total_bytes += b; pthread_mutex_unlock(&mu);
            }
            break;
        }
        if (!t->saved) save(t, filter);
    }
}

void hd_tex_dir(const char *dir) {
    DIR *d = dir && *dir ? opendir(dir) : 0;
    nown = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
        char *end;
        u64 k = strtoull(e->d_name, &end, 16);
        if (end == e->d_name + 16 && !strcmp(end, ".png") && nown < 1024) own[nown++] = k;
    }
    if (d) closedir(d);
    snprintf(tex_dir, sizeof tex_dir, "%s", dir ? dir : ""); }
void hd_tex_shutdown(void) {
    pthread_mutex_lock(&mu);
    int was = save_run;
    save_run = 0;
    pthread_cond_signal(&save_cv);
    pthread_mutex_unlock(&mu);
    if (was) pthread_join(save_th, 0);
}
