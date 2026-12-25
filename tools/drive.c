/* gcc -O2 -std=gnu11 -w -o build/drive tools/drive.c tests/a64sim.c aot/*.c runtime/*.c -lpthread -lm -lz -l:libEGL.so.1 -l:libGLESv2.so.2
 * Plays a game without a screen from commands on a pipe, for making test scenes:  drive game.nds game.twp < pipe
 *   run N | keys abxylrseUDWE or - | touch X Y | up | png FILE | tap X Y | press KEYS | mash N */
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/nds.h"
#include "../runtime/hd_int.h"
#include "../runtime/hd_png.h"
#include "../aot/aot.h"
static u8 *slurp(const char *p, u32 *n) { FILE *f = fopen(p, "rb"); if (!f) exit(1); fseek(f, 0, SEEK_END); *n = (u32)ftell(f); rewind(f); u8 *b = malloc(*n + 4096); if (fread(b, 1, *n, f) != *n) exit(1); fclose(f); return b; }
static u16 keys_of(const char *t) { static const char k[] = "abesEWUDrlxy"; u16 v = 0; for (; *t; t++) { const char *p = strchr(k, *t); if (p) v |= (u16)(1 << (p - k)); } return v; }
static Nds *s;
static void run(int n) { while (n--) { nds_run_frame(s); s16 b[2048]; while (nds_audio_take(s, b, 1024) == 1024) {} } }
extern const HdSnap *hd_last(void);
/* a frame's notes and textures, for tools/hd_view.c; holds the game's art, so not for passing on */
static void snap(const char *path) {
    hd_wait();
    const HdSnap *n = hd_last();
    FILE *f = fopen(path, "wb");
    if (!n || !f) return;
    fwrite(n, sizeof *n, 1, f);
    for (u32 i = 0; i < n->geo.npoly; i++) {
        const HdTex *t = n->geo.tex[i];
        for (u32 k = 0; k < i && t; k++) if (n->geo.tex[k] == t) t = 0;
        if (t) { fwrite(&t, sizeof t, 1, f); { u64 v[6] = {t->key, t->w, t->h, t->wrap, (u64)t->cutout, (u64)t->white}; fwrite(v, sizeof v, 1, f); } fwrite(t->raw, 4, t->w * t->h, f); }
    }
    fclose(f);
}
static void png(const char *path) { static u32 o[2 * SCREEN_W * SCREEN_H]; for (int i = 0; i < 2 * SCREEN_W * SCREEN_H; i++) { u32 c = s->fb[i / (SCREEN_W * SCREEN_H)][i % (SCREEN_W * SCREEN_H)]; o[i] = 0xFF000000u | (c & 0xFF00) | (c & 255) << 16 | (c >> 16 & 255); } png_write(path, o, SCREEN_W, SCREEN_H * 2); }
int main(int argc, char **argv) {
    u32 n; static Pack pack; char err[200], l[600], a[500]; int x, y;
    u8 *rom = slurp(argv[1], &n);
    if (pack_load(&pack, argv[2], rom, n, err, sizeof err)) { fprintf(stderr, "%s\n", err); return 1; }
    s = nds_create(rom, n);
    for (int i = 3; i + 1 < argc; i += 2) nds_option(s, argv[i], argv[i + 1]);
    pack_attach(&pack, &s->arm9, &s->arm7);
    s->arm9.table_len = s->arm7.table_len = 0;
    nds_direct_boot(s, pack.arm9, pack.arm9_len);
    HdSettings S = {4, HD_TEX_PAINTED, 1, .original = 0};
    hd_want_gl(1); hd_start(0); hd_configure(1, &S); hd_apply();
    if (!hd_gl_active()) return 1;
    while (fgets(l, sizeof l, stdin)) {
        if (sscanf(l, "run %d", &x) == 1) run(x);
        else if (sscanf(l, "keys %499s", a) == 1) s->keys = keys_of(a);
        else if (sscanf(l, "press %499s", a) == 1) { s->keys = keys_of(a); run(6); s->keys = 0; run(10); }
        else if (sscanf(l, "touch %d %d", &x, &y) == 2) { s->touch_down = 1; s->touch_x = x; s->touch_y = y; }
        else if (!strncmp(l, "up", 2)) s->touch_down = 0;
        else if (sscanf(l, "tap %d %d", &x, &y) == 2) { s->touch_down = 1; s->touch_x = x; s->touch_y = y; run(6); s->touch_down = 0; run(10); }
        else if (sscanf(l, "mash %d", &x) == 1) while (x--) { s->keys = 1; run(4); s->keys = 0; run(12); }
        else if (sscanf(l, "png %499s", a) == 1) png(a);
        else if (sscanf(l, "snap %499s", a) == 1) snap(a);
        else if (!strncmp(l, "quit", 4)) break;
        printf("%s @%u\n", strtok(l, "\n"), s->frame); fflush(stdout);
    }
    nds_shutdown(s);
    return 0;
}
