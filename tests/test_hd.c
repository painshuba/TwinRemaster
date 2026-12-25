/* The remastered picture against the DS's own, on a scene with every kind of thing in it: textured, translucent and cut-out
 * polygons, and 2D text and windows over and under them. Writes build/hd_*.png to look at.
 *   test_hd [frames for timing] */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include "../runtime/nds.h"
#include "../runtime/hd.h"
#include "../runtime/hd_png.h"

static Nds *s;
static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("FAILED: " __VA_ARGS__); printf("\n"); bad = 1; } } while (0)
static void gx(u32 cmd, u32 v) { gpu3d_io_write(s, 0, 0x400 + 4 * cmd, 4, v); }
static void io16(u32 a, u16 v) { memcpy(&s->io[0][a], &v, 2); }
static void io32(u32 a, u32 v) { memcpy(&s->io[0][a], &v, 4); }
static u16 rgb(int r, int g, int b) { return (u16)(r | g << 5 | b << 10); }
static u32 rnd(void) { static u32 v = 12345; v = v * 1103515245 + 12345; return v >> 16; }
static s32 fx(double v) { return (s32)lrint(v * 4096); }
static void load(const double *m) { for (int i = 0; i < 16; i++) gx(0x16, (u32)fx(m[i])); }
static void vtx(double x, double y, double z) { gx(0x23, (u32)(u16)fx(x) | (u32)(u16)fx(y) << 16); gx(0x23, (u16)fx(z)); }
static void uv(double u, double v) { gx(0x22, (u32)(u16)(s16)lrint(u * 16) | (u32)(u16)(s16)lrint(v * 16) << 16); }
static void quad(const double p[4][3], const double t[4][2]) { for (int i = 0; i < 4; i++) { uv(t[i][0], t[i][1]); vtx(p[i][0], p[i][1], p[i][2]); } }

/* 64x64, 16 colours, at texture address n * 2048; its palette at n * 32 */
static u8 *texmem, *palmem;
static u32 texparam(int n, int clear, int rep) { return (u32)(n * 2048 / 8) | (rep ? 3u << 16 : 0) | 3u << 20 | 3u << 23 | 3u << 26 | (u32)clear << 29; }
static void put(int n, int x, int y, int c) { u8 *p = texmem + n * 2048 + (y * 64 + x) / 2; *p = (u8)(x & 1 ? (*p & 15) | c << 4 : (*p & 240) | c); }
static void pal(int n, int i, u16 c) { memcpy(palmem + n * 32 + i * 2, &c, 2); }

static void textures(void) {
    for (int i = 0; i < 16; i++) { pal(0, i, rgb(4 + i / 2, 12 + i, 3 + i / 4)); pal(1, i, rgb(8 + i, 7 + i, 6 + i * 3 / 4)); pal(3, i, rgb(3 + i / 3, 10 + i, 24 + i / 3)); }
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        put(0, x, y, (int)((rnd() & 7) + (((x * 5 + y * 3) & 15) < 3 ? 6 : 1)));                      /* grass */
        int row = y / 16, bx = (x + (row & 1) * 16) & 31, edge = y % 16 < 2 || bx < 2;
        put(1, x, y, edge ? 1 : 8 + (int)(rnd() & 3) + (y % 16 < 4 || bx < 4 ? 3 : 0));                   /* bricks */
        put(3, x, y, 6 + (int)(4 * sin(x * .39) * cos(y * .39)) + (int)(rnd() & 1));                      /* water */
        double dx = x - 31.5, dy = y - 31.5, r = sqrt(dx * dx + dy * dy);                                   /* a face, clear around */
        int c = r > 29 ? 0 : r > 26 ? 1 : 2 + (dx - dy > 18);
        for (int e = -1; e < 2; e += 2) { double ex = dx - e * 10, ey = dy + 6; if (ex * ex / 25 + ey * ey / 64 < 1) c = 4; if (ex * ex / 6 + ey * ey / 30 < 1) c = 5; }
        if (fabs(dy - 12 + dx * dx / 40) < 1.6 && fabs(dx) < 14) c = 1;
        put(2, x, y, c);
    }
    static const u16 f[6] = {0, 0x1064, 0x229F, 0x15D8, 0x7FFF, 0x2800};
    for (int i = 0; i < 6; i++) pal(2, i, f[i]);
}

static void scene(double turn) {
    double f = 1 / tan(.5), n = .25, z = 24, a = 4.0 / 3;
    const double proj[16] = {f / a, 0, 0, 0, 0, f, 0, 0, 0, 0, (n + z) / (n - z), -1, 0, 0, 2 * n * z / (n - z), 0};
    double c = cos(turn), q = sin(turn), tilt = .42, ct = cos(tilt), st = sin(tilt);
    const double view[16] = {c, st * q, -ct * q, 0, 0, ct, st, 0, q, -st * c, ct * c, 0, 0, -.3, -7, 1};
    gx(0x10, 0); load(proj); gx(0x10, 2); load(view); gx(0x60, 0xBFFF0000);
    gx(0x20, 0x7FFF);
    gx(0x29, 0x1F0000 | 0xC0 | 1u << 24);
    gx(0x2A, texparam(0, 0, 1)); gx(0x2B, 0); gx(0x40, 1);
    for (int x = -4; x < 4; x += 2) for (int y = -4; y < 4; y += 2) {
        const double p[4][3] = {{x, 0, y}, {x, 0, y + 2}, {x + 2, 0, y + 2}, {x + 2, 0, y}}, t[4][2] = {{0, 0}, {0, 64}, {64, 64}, {64, 0}};
        quad(p, t);
    }
    gx(0x29, 0x1F0000 | 0xC0 | 2u << 24); gx(0x2A, texparam(1, 0, 1)); gx(0x2B, 2);
    static const int side[5][4] = {{0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}, {4, 5, 6, 7}};
    for (int i = 0; i < 5; i++) {
        double p[4][3];
        const double t[4][2] = {{0, 64}, {64, 64}, {64, 0}, {0, 0}};
        for (int k = 0; k < 4; k++) { int v = side[i][k]; p[k][0] = (((v & 3) == 1 || (v & 3) == 2) ? 1 : -1) - 1.9; p[k][1] = v > 3 ? 2 : 0; p[k][2] = (v & 2 ? -1 : 1) - .6; }
        static const u16 shade[5] = {0x6F7B, 0x4A52, 0x3DEF, 0x5AD6, 0x7FFF};
        gx(0x20, shade[i]); quad(p, t);
    }
    gx(0x20, 0x7FFF);
    gx(0x29, 0x1F0000 | 0xC0 | 3u << 24); gx(0x2A, texparam(2, 1, 0)); gx(0x2B, 4);
    { const double p[4][3] = {{.4, 0, 1.4}, {2.8, 0, 1.4}, {2.8, 2.4, 1.4}, {.4, 2.4, 1.4}}, t[4][2] = {{0, 64}, {64, 64}, {64, 0}, {0, 0}}; quad(p, t); }
    gx(0x29, 0x120000 | 0xC0 | 4u << 24); gx(0x2A, texparam(3, 0, 1)); gx(0x2B, 6);
    { const double p[4][3] = {{-4, .35, 2}, {-4, .35, 4}, {4, .35, 4}, {4, .35, 2}}, t[4][2] = {{0, 0}, {0, 64}, {256, 64}, {256, 0}}; quad(p, t); }
    gx(0x41, 0); gx(0x50, 0);
}

/* text over the 3D (BG1), a sky behind it (BG2), and the same tiles on the lower screen */
static void layers(void) {
    static const char *glyph[8] = {"..####..", ".##..##.", "##....##", "##....##", "########", "##....##", "##....##", "........"};
    for (int e = 0; e < 2; e++) {
        u8 *bank = s->vram + (e ? 0x40000 : 0x80000);
        for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
            if (glyph[y][x] == '#') bank[32 + y * 4 + x / 2] |= (u8)(x & 1 ? 0x10 : 1);
            bank[64 + y * 4 + x / 2] |= (u8)((x ^ y) & 4 ? (x & 1 ? 0x20 : 2) : (x & 1 ? 0x30 : 3));
        }
        for (int i = 0; i < 1024; i++) {
            u16 text = (i / 32 == 1 || i / 32 == 20) && i % 32 > 1 && i % 32 < 12 ? 1 : 0, sky = 0x1002;
            memcpy(bank + 0x800 + i * 2, &text, 2); memcpy(bank + 0x1000 + i * 2, &sky, 2);
        }
        u16 *p = (u16 *)(s->pal + e * 0x400);
        p[0] = rgb(2, 3, 8); p[1] = rgb(31, 31, 20); p[18] = rgb(14, 20, 30); p[19] = rgb(17, 23, 31);
        u32 b = e ? 0x1000u : 0;
        io16(b + 0x0A, 1 << 8); io16(b + 0x0C, 2 << 8 | 3); io16(b + 8, 1);
        io32(b, e ? 0x10600 : 0x10708);
    }
}

static void picture(const char *name, int k) {
    int scale = 0;
    const u32 *p = hd_acquire(k, &scale);
    if (p) png_write(name, p, 256u * (u32)scale, 192u * (u32)scale);
    hd_release();
}
/* as in a game: nobody waits for anybody, the settings change, and so do the textures */
static void frame_plain(double turn) { scene(turn); nds_run_frame(s); hd_apply(); }
static _Atomic int reading;
static void *reader(void *a) { (void)a; u32 sum = 0; while (reading) { int k; const u32 *p = hd_acquire(0, &k); if (p) for (int i = 0; i < 49152 * k * k; i += 97) sum += p[i]; hd_release(); usleep(500); } return (void *)(size_t)sum; }
static void rush(int n) {
    pthread_t t;
    reading = 1;
    pthread_create(&t, 0, reader, 0);
    for (int i = 0; i < n; i++) {
        if (i % 7 == 0) { HdSettings S = {i % 3 ? 4 : 2, i / 7 % 3, i / 14 % 2}; hd_configure(i % 35 != 0, &S); }
        for (int k = 0; k < 4; k++) pal(k, 3 + i % 8, (u16)(rnd() & 0x7FFF));
        frame_plain(i * .03);
    }
    hd_wait();
    reading = 0;
    pthread_join(t, 0);
}
static double secs(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void frame(double turn) { scene(turn); nds_run_frame(s); hd_apply(); }
static u64 fb_hash(void) { u64 h = 1; for (int i = 0; i < 2 * SCREEN_W * SCREEN_H; i++) h = (h ^ s->fb[i >= SCREEN_W * SCREEN_H][i % (SCREEN_W * SCREEN_H)]) * 0x100000001B3ull; return h; }
/* biggest difference in a channel between the large picture's DS pixel, averaged, and the DS's own; and the mean over the screen */
static double compare(int k, int *worst) {
    int scale = 0;
    const u32 *p = hd_acquire(k, &scale);
    double sum = 0;
    *worst = p ? 0 : 999;
    for (int y = 0; p && y < 192; y++) for (int x = 0; x < 256; x++) for (int c = 0; c < 3; c++) {
        int a = 0, d = (int)(s->fb[k][y * 256 + x] >> (16 - 8 * c) & 255);
        for (int j = 0; j < scale * scale; j++) a += (int)(p[(y * scale + j / scale) * 256 * scale + x * scale + j % scale] >> 8 * c & 255);
        d = abs(d - a / (scale * scale));
        if (d > *worst) *worst = d;
        sum += d;
    }
    hd_release();
    return sum / (256 * 192 * 3);
}

/* a screen from the graphics chip at 4 times the size against the DS's own: the mean and the biggest difference */
static double chip(int k, int *worst, u32 *px) {
    double sum = 0;
    *worst = 999;
    if (hd_grab(k, 1024, 768, px)) return 999;
    *worst = 0;
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) for (int c = 0; c < 3; c++) {
        int a = 0, d = (int)(s->fb[k][y * 256 + x] >> (16 - 8 * c) & 255);
        for (int j = 0; j < 16; j++) a += (int)(px[(767 - y * 4 - j / 4) * 1024 + x * 4 + j % 4] >> 8 * c & 255);
        d = abs(d - a / 16);
        if (d > *worst) *worst = d;
        sum += d;
    }
    return sum / (256 * 192 * 3);
}
static int test_chip(int rounds) {
    static u32 px[1920 * 1080];
    int worst;
    u64 plain[4];
    frame(.7);
    for (int i = 0; i < 4; i++) { frame(.4 + i * .1); plain[i] = fb_hash(); }
    hd_want_gl(1); hd_start(0);
    if (!hd_gl_active()) { printf("no OpenGL ES 3 here: the graphics chip's picture is not tested\n"); hd_stop(); return bad; }
    HdSettings S = {2, HD_TEX_ORIGINAL, 0};
    hd_profile("", &S);
    for (int k = 0; k < 3; k++) {
        static const char *const what[3] = {"nothing added", "the DS's own", "everything on"};
        if (k == 1) S.original = 1;
        if (k == 2) { S.original = 0; S.textures = HD_TEX_PAINTED; S.smooth2d = S.shading = S.shadows = S.round = S.wide = 1; S.scale = 4; }
        hd_configure(1, &S); hd_apply();
        for (int i = 0; i < 4; i++) { frame(.4 + i * .1); hd_wait(); CHECK(fb_hash() == plain[i], "the DS's own picture changed (chip, frame %d)", i); }
        double mean = chip(0, &worst, px);
        CHECK(k == 1 ? worst <= 1 : mean < (k ? 25 : 9), "%s: the 3D screen is off by %.1f on average, %d at most", what[k], mean, worst);
        printf("graphics chip, %s: 3D screen off by %.2f on average", what[k], mean);
        mean = chip(1, &worst, px);
        CHECK(k == 2 ? mean < 6 : worst <= 1, "%s: the 2D screen differs by %d", what[k], worst);
        printf(", 2D screen by %d at most\n", worst);
    }
    for (int i = 0; i < rounds; i++) {
        HdSettings T = S;
        T.scale = i % 3 ? 2 : 4; T.textures = i / 7 % 3; T.smooth2d = i & 1; T.shading = i >> 1 & 1; T.shadows = i >> 2 & 1; T.round = i >> 3 & 1; T.wide = i >> 4 & 1; T.original = i % 11 == 0;
        hd_configure(1, &T);
        for (int k = 0; k < 4; k++) pal(k, 3 + i % 8, (u16)(rnd() & 0x7FFF));
        frame_plain(i * .03);
        if (i % 9 == 0) CHECK(!hd_grab(i / 9 & 1, 640 + i % 5 * 200, 480, px), "no picture in round %d", i);
    }
    hd_wait();
    hd_stop();
    if (!bad) printf("ok: the graphics chip's picture agrees with the DS's own, which it leaves as it was\n");
    return bad;
}

int main(int argc, char **argv) {
    static u8 rom[0x200] = "HDTEST";
    s = nds_create(rom, sizeof rom);
    s->arm9.stop = s->arm7.stop = 1;
    /* bank A texture, E texture palette, F and C backgrounds of A and B */
    s->powcnt1 = 0x820F;
    s->vramcnt[0] = 0x83; s->vramcnt[4] = 0x83; s->vramcnt[2] = 0x84; s->vramcnt[3] = 0; s->vramcnt[5] = 0x81;
    nds_remap(s);
    texmem = s->vram; palmem = s->vram + 0x80000;
    { extern u8 *vram_texslot[4], *vram_texpal[8]; texmem = vram_texslot[0]; palmem = vram_texpal[0]; }
    CHECK(texmem && palmem, "texture memory is not mapped");
    if (bad) return 1;
    textures();
    { extern u8 *const *vram_engine_table(int, int, u32 *); u32 m; u8 *a = vram_engine_table(0, 0, &m)[0], *b = vram_engine_table(1, 0, &m)[0];
      CHECK(a && b, "background memory is not mapped"); if (bad) return 1;
      layers();
      /* layers() wrote to plain offsets: move its work to where the banks are */
      memmove(a, s->vram + 0x80000, 0); if (a != s->vram + 0x80000) { u8 t[0x1800]; memcpy(t, s->vram + 0x40000, sizeof t); memcpy(a, t, sizeof t); if (b != s->vram + 0x40000) memcpy(b, t, sizeof t); }
      textures(); }
    gpu3d_io_write(s, 0, 0x60, 2, 1 | 8 | 0x10);
    { u32 v = 0x3F000000; gpu3d_io_write(s, 0, 0x350, 4, v); gpu3d_io_write(s, 0, 0x354, 2, 0x7FFF); }

    u64 plain[4];
    frame(.7);                      /* a scene shows in the frame after the one it is sent in: go round once first */
    for (int i = 0; i < 4; i++) { frame(.4 + i * .1); plain[i] = fb_hash(); }
    { static u32 t[SCREEN_W * SCREEN_H]; for (int i = 0; i < SCREEN_W * SCREEN_H; i++) { u32 c = s->fb[0][i]; t[i] = (c & 0xFF00FF00u) | (c & 255) << 16 | (c >> 16 & 255); } png_write("build/hd_ds.png", t, 256, 192); }
    CHECK(s->g3d.lists[s->g3d.cur ^ 1].npoly >= 20, "the scene has %u polygons", s->g3d.lists[s->g3d.cur ^ 1].npoly);

    if (argc > 1 && !strcmp(argv[1], "chip")) return test_chip(argc > 2 ? atoi(argv[2]) : 60);
    mkdir("build/hd_tex", 0755);
    if (system("rm -f build/hd_tex/*")) {}
    hd_set_dir("build/hd_tex");
    hd_start(0);
    int worst = 0;
    double mean;
    static const char *const names[3] = {"build/hd_original.png", "build/hd_smooth.png", "build/hd_painted.png"};
    for (int tex = 0; tex < 3; tex++) for (int scale = 1; scale <= 4; scale *= 2) {
        HdSettings S = {scale, tex, 0};
        hd_configure(1, &S); hd_apply();
        for (int i = 0; i < 4; i++) { frame(.4 + i * .1); hd_wait(); CHECK(fb_hash() == plain[i], "the DS's own picture changed (frame %d)", i); }
        mean = compare(0, &worst);
        CHECK(mean < 9, "the 3D screen is off by %.1f on average (size %d, textures %d)", mean, scale, tex);
        printf("size %d, textures %d: 3D screen off by %.2f on average", scale, tex, mean);
        compare(1, &worst);
        CHECK(worst == 0, "the 2D screen differs by %d", worst);
        printf(", 2D screen the same\n");
        if (scale == 4) picture(names[tex], 0);
    }
    HdSettings S = {4, HD_TEX_PAINTED, 1};
    hd_configure(1, &S); hd_apply();
    for (int i = 0; i < 3; i++) { frame(.7); hd_wait(); }
    picture("build/hd_full.png", 0); picture("build/hd_full_2d.png", 1);
    u32 fr, ns, made, w = 0, h = 0;
    hd_stats(&fr, &ns, &made);
    if (argc > 1) {
        int n = atoi(argv[1]);
        double t0 = secs();
        for (int i = 0; i < n; i++) { frame(.4 + i * .02); hd_wait(); }
        hd_stats(&fr, &ns, &made);
        printf("%.1f ms a frame, the last picture %.1f ms\n", (secs() - t0) * 1000 / n, ns * 1e-6);
    }
    /* a texture painted over by hand: the bricks in one colour */
    { extern u64 hd_tex_key(u32 tex, u32 pltt);
      static u32 red[128 * 128];
      char name[100];
      for (int i = 0; i < 128 * 128; i++) red[i] = 0xFF0000FFu;
      snprintf(name, sizeof name, "build/hd_tex/%016llx.png", (unsigned long long)hd_tex_key(texparam(1, 0, 1), 2));
      hd_wait(); png_write(name, red, 128, 128);
      HdSettings hand = {4, HD_TEX_SMOOTH, 0};
      hd_configure(1, &hand);
      for (int i = 0; i < 4; i++) { frame(.7); hd_wait(); }
      int k, n = 0;
      const u32 *p = hd_acquire(0, &k);
      for (int i = 0; p && i < 1024 * 768; i++) n += (p[i] & 0xFFFF00) == 0 && (p[i] & 255) > 60;
      hd_release();
      CHECK(n > 50000, "the texture painted by hand is not used (%d red pixels)", n); }
    rush(argc > 2 ? atoi(argv[2]) : 150);
    for (int i = 0; i < 40; i++) { textures(); frame(.4); }
    hd_configure(0, 0); hd_apply();
    CHECK(!hd_acquire(0, &worst), "a remastered picture while it is off"); hd_release();
    hd_stop();
    /* its files: one a texture and filter, 4 times as large, and an edited one is used */
    FILE *l = popen("ls build/hd_tex/*-painted.png", "r");
    char path[256], one[256] = "";
    int files = 0;
    while (l && fgets(path, sizeof path, l)) { path[strcspn(path, "\n")] = 0; strcpy(one, path); files++; }
    if (l) pclose(l);
    u32 *px = png_read(one, &w, &h, 4096);
    CHECK(files > 4 && px && w == 256 && h == 256, "%d texture files, the last %ux%u", files, w, h);
    free(px);
    if (!bad) printf("ok: the remastered picture agrees with the DS's own, which it leaves as it was\n");
    return bad;
}
