/* Draws a frame that tools/drive.c kept:  hd_view snap screen w h out.png [name=value ...] */
#include <stdio.h>
#include <time.h>
#include "../runtime/hd_int.h"
#include "../runtime/hd_png.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb");
    HdSnap *n = malloc(sizeof *n);
    if (!f || fread(n, sizeof *n, 1, f) != 1) return 1;
    HdTex *was;
    while (fread(&was, sizeof was, 1, f) == 1) {
        HdTex *t = calloc(1, sizeof *t);
        u64 v[6];
        if (fread(v, sizeof v, 1, f) != 1) return 1;
        t->key = v[0]; t->w = (u32)v[1]; t->h = (u32)v[2];  t->cutout = (int)v[4]; t->white = (int)v[5];
        t->raw = malloc(t->w * t->h * 4);
        if (fread(t->raw, 4, t->w * t->h, f) != t->w * t->h) return 1;
        { extern u32 hd_tex_continues(const u32 *, u32, u32); t->wrap = hd_tex_continues(t->raw, t->w, t->h); for (u32 i = 0; i < t->w * t->h && !t->holes; i++) t->holes = !(t->raw[i] >> 24); }
        for (u32 i = 0; i < n->geo.npoly; i++) if (n->geo.tex[i] == was) n->geo.tex[i] = t;
    }
    HdSettings S = {2, HD_TEX_PAINTED, 1, 1, 1, 1, 1, 0};
    hd_profile("ADME", &S);
    for (int i = 6; i < argc; i++) {
        char *v = strchr(argv[i], '='); if (!v) continue; *v++ = 0;
        const char *k = argv[i];
        if (!strcmp(k, "ss")) S.scale = atoi(v) * 2; if (!strcmp(k, "tex")) S.textures = atoi(v); if (!strcmp(k, "smooth")) S.smooth2d = atoi(v); if (!strcmp(k, "ao")) S.shading = atoi(v);
        if (!strcmp(k, "sun")) S.shadows = atoi(v); if (!strcmp(k, "round")) S.round = atoi(v); if (!strcmp(k, "wide")) S.wide = atoi(v); if (!strcmp(k, "orig")) S.original = atoi(v);
        { extern float gl_noise; if (!strcmp(k, "noise")) gl_noise = (float)atof(v); }
        if (!strcmp(k, "nudge")) { double d = atof(v); for (u32 j = 0; j < n->geo.nvtx; j++) { GeoVtx *q = &n->geo.vtx[j]; q->x += (s32)(d * q->w); q->y += (s32)(d * .7 * q->w); } }
        if (!strcmp(k, "crease")) S.crease = (float)atof(v); if (!strcmp(k, "strength")) S.strength = (float)atof(v);
        if (!strcmp(k, "dir")) sscanf(v, "%f,%f,%f", &S.sun[0], &S.sun[1], &S.sun[2]);
    }
    if (gl_open()) return 1;
    int w = atoi(argv[3]), h = atoi(argv[4]), bad = 0;
    u32 *px = malloc((size_t)w * h * 4), *up = malloc((size_t)w * h * 4);
    for (int i = 0; i < 6; i++) bad = gl_grab(n, &S, atoi(argv[2]), w, h, px);      /* until all textures are made */
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    static Mesh m; mesh_build(&n->geo, n->disp3dcnt, &S, &m);
    clock_gettime(CLOCK_MONOTONIC, &b);
    fprintf(stderr, "%u polygons sent, %u triangles drawn in %u runs, %u projections, light %.2f, mesh %.2f ms\n", n->geo.npoly, m.nv / 3, m.nrun, n->geo.nproj, m.light, (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) * 1e-6);
    for (int y = 0; y < h; y++) memcpy(up + (size_t)y * w, px + (size_t)(h - 1 - y) * w, (size_t)w * 4);
    png_write(argv[5], up, (u32)w, (u32)h);
    return bad;
}
