/* What hd_scene.c makes of scenes as games send them: the camera followed while it goes round, the sun staying where it is in the world, a sky that
 * does not put it out and a closed room that does, a camera hidden in the projection, a cut to another place, and two views in turn. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../runtime/hd_int.h"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("FAILED: " __VA_ARGS__); printf("\n"); bad = 1; } } while (0)
static Geo G;
static HdSettings S;
static Mesh M;
static double view[16], proj[16];
static s32 fx(double v) { return (s32)lrint(v * 4096); }
static void mul(const double *a, const double *b, double *o) { double r[16]; for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) { r[i * 4 + k] = 0; for (int j = 0; j < 4; j++) r[i * 4 + k] += a[i * 4 + j] * b[j * 4 + k]; } memcpy(o, r, sizeof r); }

/* scale: some games keep their projections small; hidden: the camera in the projection, the places as in the world */
static void begin(double turn, double tilt, double x, double z, double scale, int hidden) {
    const double f = 1.8, n = .25, far = 400, c = cos(turn), q = sin(turn), ct = cos(tilt), st = sin(tilt);
    const double P[16] = {f * .75 * scale, 0, 0, 0, 0, f * scale, 0, 0, 0, 0, (n + far) / (n - far) * scale, -scale, 0, 0, 2 * n * far / (n - far) * scale, 0};
    const double move[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -x, -3, -z, 1}, look[16] = {c, st * q, -ct * q, 0, 0, ct, st, 0, q, -st * c, ct * c, 0, 0, 0, 0, 1};
    G.npoly = G.nvtx = G.nproj = G.nmtx = 0; G.swap = 2;
    mul(move, look, view);
    if (hidden) { mul(view, P, proj); for (int i = 0; i < 16; i++) view[i] = i % 5 == 0; } else memcpy(proj, P, sizeof proj);
    for (int i = 0; i < 16; i++) G.proj[0][i] = fx(proj[i]);
    G.nproj = 1;
}
static u32 tex_id;
static void part(double x, double y, double z) {
    double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1};
    mul(m, view, m);
    for (int i = 0; i < 16; i++) G.mtx[G.nmtx][i] = fx(m[i]);
    G.nmtx++; tex_id++;
}
static void quad(const double p[4][3]) {
    double m[16], clip[4][4];
    GeoPoly *q = &G.poly[G.npoly];
    for (int i = 0; i < 16; i++) m[i] = G.mtx[G.nmtx - 1][i] / 4096.0;
    mul(m, proj, m);
    *q = (GeoPoly){0x1F00C0u, tex_id * 8 | 2u << 26, 0, 0xBFFF0000u, (u16)G.nvtx, (u16)(G.nmtx - 1), 4, 0, 0};
    for (int i = 0; i < 4; i++) {
        for (int k = 0; k < 4; k++) clip[i][k] = p[i][0] * m[k] + p[i][1] * m[4 + k] + p[i][2] * m[8 + k] + m[12 + k];
        G.vtx[G.nvtx++] = (GeoVtx){fx(clip[i][0]), fx(clip[i][1]), fx(clip[i][2]), fx(clip[i][3]), i * 160, (i & 2) * 80 + (s32)(G.npoly % 5), 50, 50, 50, 0};
    }
    G.tex[G.npoly++] = 0;
}
static void box(double w, double h, int inside) {
    static const int side[6][4] = {{0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}, {4, 5, 6, 7}, {3, 2, 1, 0}};
    for (int i = 0; i < 6; i++) {
        double p[4][3];
        for (int k = 0; k < 4; k++) { int v = side[i][inside ? 3 - k : k]; p[k][0] = (v & 3) == 1 || (v & 3) == 2 ? w : -w; p[k][1] = v > 3 ? h : 0; p[k][2] = v & 2 ? -w : w; }
        quad(p);
    }
}
static void world(int sky, int room, double walk) {
    tex_id = 0;
    part(0, 0, 0);
    for (int x = -6; x < 6; x++) for (int z = -6; z < 6; z++) { const double p[4][3] = {{x * 5., 0, z * 5.}, {x * 5., 0, z * 5. + 5}, {x * 5. + 5, 0, z * 5. + 5}, {x * 5. + 5, 0, z * 5.}}; quad(p); }
    for (int i = 0; i < 9; i++) { part(i % 3 * 9 - 8, 0, i / 3 * 9 - 11); box(1, 2 + i % 4, 0); }
    part(walk, 0, 2); box(.4, 1.2, 0);                  /* someone who walks */
    if (room) { part(0, -.5, 0); box(29, 12, 1); }
    if (sky) {
        part(0, 0, 0);
        for (int i = 0; i < 24; i++) for (int k = 0; k < 4; k++) {
            double p[4][3];
            for (int j = 0; j < 4; j++) { double a = (i + (j == 1 || j == 2)) * M_PI / 12, b = (k + (j > 1)) * M_PI / 8; p[j][0] = 150 * cos(a) * cos(b); p[j][1] = 150 * sin(b); p[j][2] = 150 * sin(a) * cos(b); }
            quad(p);
        }
    }
}
/* a direction in front of the camera, in the world */
static void back(double turn, double tilt, const float *d, double *o) {
    const double c = cos(turn), q = sin(turn), ct = cos(tilt), st = sin(tilt), r[9] = {c, st * q, -ct * q, 0, ct, st, q, -st * c, ct * c};
    for (int i = 0; i < 3; i++) o[i] = d[0] * r[i * 3] + d[1] * r[i * 3 + 1] + d[2] * r[i * 3 + 2];
}
static void look(void) { mesh_build(&G, 1, &S, &M); }

static void round_trip(const char *name, double scale, int hidden, int sky) {
    double first[3] = {0}, worst = 0, up = 1;
    scene_forget(); scene_view(0);
    for (int i = 0; i < 240; i++) {
        double t = i * .03, tilt = .35 + .15 * sin(i * .05);
        begin(t, tilt, 14 * sin(t), 14 * cos(t), scale, hidden); world(sky, 0, i * .05); look();
        CHECK(M.fade > 0, "%s: the sun went out at picture %d", name, i);
        double s[3], u[3];
        back(t, tilt, M.sun, s); back(t, tilt, M.up, u);
        if (!i) memcpy(first, s, sizeof first);
        double d = acos(fmin(1, s[0] * first[0] + s[1] * first[1] + s[2] * first[2]));
        if (d > worst) worst = d;
        if (u[1] < up) up = u[1];
    }
    CHECK(M.fade > .99f, "%s: the sun is not all there (%.2f), dark %.2f", name, M.fade, M.closed);
    CHECK(worst < .01, "%s: the sun moved by %.2f degrees while the camera went round", name, worst * 57.3);
    CHECK(up > .999, "%s: up is %.3f", name, up);
}
int main(void) {
    memset(&S, 0, sizeof S);
    S.scale = 2; S.round = 1; S.shadows = 1;
    hd_profile("????", &S);
    round_trip("a camera that goes round", 1, 0, 0);
    round_trip("a small projection", .0625, 0, 0);
    round_trip("a camera in the projection", 1, 1, 0);
    round_trip("under a painted sky", 1, 0, 1);
    /* indoors the sun is out, and comes back outside, without a jump */
    scene_forget();
    float was = 0, jump = 0;
    for (int i = 0; i < 300; i++) {
        int in = i >= 100 && i < 200;
        begin(i * .01, .4, 14 * sin(i * .01), 14 * cos(i * .01), 1, 0); world(0, in, 0); look();
        if (i > 1 && fabsf(M.fade - was) > jump) jump = fabsf(M.fade - was);
        was = M.fade;
        if (i == 99) CHECK(M.fade > .99f, "outside before: %.2f", M.fade);
        if (i == 199) CHECK(M.fade == 0, "in a closed room the sun shines (%.2f, dark %.2f)", M.fade, M.closed);
    }
    CHECK(was > .99f, "outside again: %.2f", was);
    CHECK(jump < .1f, "shadows jump by %.2f", jump);
    /* a cut: the camera is somewhere else at once, the world is the same */
    scene_forget();
    double s0[3], s1[3];
    for (int i = 0; i < 60; i++) { double t = i < 30 ? .2 : 1.9; begin(t, .4, 14 * sin(t), 14 * cos(t), 1, 0); world(0, 0, 0); look(); back(t, .4, M.sun, i < 30 ? s0 : s1); }
    CHECK(s0[0] * s1[0] + s0[1] * s1[1] + s0[2] * s1[2] > .999, "the sun changed place at a cut");
    /* two views in turn */
    scene_forget();
    double a[2][3];
    for (int i = 0; i < 80; i++) { double t = i & 1 ? 2.5 : .1 + i * .01; scene_view(i & 1); begin(t, .4, 14 * sin(t), 14 * cos(t), 1, 0); world(0, 0, 0); look(); double s[3]; back(t, .4, M.sun, s); if (i < 2) memcpy(a[i], s, sizeof s); else CHECK(s[0] * a[i & 1][0] + s[1] * a[i & 1][1] + s[2] * a[i & 1][2] > .9995 && M.fade > 0, "view %d of two lost its sun at %d", i & 1, i); }
    if (!bad) printf("ok: the camera is followed, the sun stays with the world, and goes out only in closed rooms\n");
    return bad;
}
