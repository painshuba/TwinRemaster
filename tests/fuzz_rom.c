/* Damaged ROMs and packs must give an error message, never a crash: build with -fsanitize=address,undefined. */
#include <stdio.h>
#include <stdlib.h>
#include "a64sim.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); if (!f) return 1;
    static u8 d[1 << 20], e[1 << 20]; u32 n = (u32)fread(d, 1, sizeof d, f); fclose(f);
    int rounds = argc > 2 ? atoi(argv[2]) : 200, ok = 0, okp = 0; char err[200]; srand(1);
#ifndef __aarch64__
    pack_make_fn = sim_make_fn;     /* on ARM64 the code runs for real */
#endif
    if (pack_build(d, n, "build/fuzz.good", 0, 0, err, sizeof err)) return 1;
    f = fopen("build/fuzz.good", "rb"); static u8 g[1 << 22]; size_t gn = fread(g, 1, sizeof g, f); fclose(f);
    for (int i = 0; i < rounds; i++) {
        memcpy(e, d, n);
        for (int k = 0; k < 1 + rand() % 6; k++) { u32 a = rand() % 3 ? (u32)(rand() % 0x90) : 0x4000 + (u32)rand() % (n - 0x4000); if (rand() % 4) e[a] = (u8)rand(); else memset(e + a, 0xFF, 4); }
        u32 c = 0xFFFF; for (int b = 0; b < 0x15E; b++) { c ^= e[b]; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xA001 : c >> 1; } e[0x15E] = (u8)c; e[0x15F] = (u8)(c >> 8);
        ok += !pack_build(e, rand() % 5 ? n : 0x200 + (u32)rand() % n % (n - 0x200), "build/fuzz.twp", 0, 0, err, sizeof err);
        f = fopen("build/fuzz.bad", "wb"); size_t a = (size_t)rand() % (rand() % 2 ? 100 : gn); u8 was = g[a]; g[a] ^= (u8)(1 + rand() % 255); fwrite(g, 1, rand() % 4 ? gn : (size_t)rand() % gn, f); fclose(f); g[a] = was;
        Pack p; if (!pack_load(&p, "build/fuzz.bad", d, n, err, sizeof err)) { okp++; pack_free(&p); }
    }
    printf("ok: %d damaged ROMs (%d still compiled), %d damaged packs (%d still loaded), no crash\n", rounds, ok, rounds, okp);
    return 0;
}
