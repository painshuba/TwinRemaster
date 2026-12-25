/* Overlays that share an address and begin alike: the one in memory must be the one that runs, and
 * code changed at run time must fall to the interpreter. Also how long a big game takes to compile. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "a64sim.h"
static u8 *rom; static u32 len;
static void p32(u32 o, u32 v) { memcpy(rom + o, &v, 4); }
static void seal(void) { u32 c = 0xFFFF; for (int b = 0; b < 0x15E; b++) { c ^= rom[b]; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xA001 : c >> 1; } rom[0x15E] = (u8)c; rom[0x15F] = (u8)(c >> 8); }
static u8 ram[0x400000];
static void build(u32 a9len, u32 nov, u32 ovlen) {      /* the header, one ARM9 image at 4000h, an ARM7 stub, overlays at 02100000h */
    u32 tab = 0x4000 + a9len + 16, fat = tab + 32 * nov, dat = fat + 8 * nov;
    len = dat + nov * ovlen; rom = calloc(1, len); memcpy(rom, "OVERLAYTEST", 11);
    p32(0x20, 0x4000); p32(0x24, 0x02000000); p32(0x28, 0x02000000); p32(0x2C, a9len);
    p32(0x30, 0x4000 + a9len); p32(0x34, 0x02380000); p32(0x38, 0x02380000); p32(0x3C, 4); p32(0x4000 + a9len, 0xEAFFFFFE);
    p32(0x48, fat); p32(0x4C, 8 * nov); p32(0x50, tab); p32(0x54, 32 * nov);
    for (u32 i = 0; i < nov; i++) { p32(tab + 32 * i, i); p32(tab + 32 * i + 4, 0x02100000); p32(tab + 32 * i + 8, ovlen); p32(tab + 32 * i + 24, i); p32(fat + 8 * i, dat + i * ovlen); p32(fat + 8 * i + 4, dat + (i + 1) * ovlen); }
}
int main(int argc, char **argv) {
    char err[200]; PackStats st; Pack p; int bad = 0;
#ifndef __aarch64__
    pack_make_fn = sim_make_fn;     /* on ARM64 the code runs for real */
#endif
    build(0x40, 3, 0x40);
    /* ldr r3, =02100000h; blx r3; stop */
    p32(0x4000, 0xE59F3004); p32(0x4004, 0xE12FFF33); p32(0x4008, 0xEAFFFFFE); p32(0x400C, 0x02100000);
    u32 dat = 0x4000 + 0x40 + 16 + 3 * 40;
    for (u32 i = 0; i < 3; i++) {           /* 24 equal bytes, then mov r0, #i + 1; bx lr */
        u32 o = dat + i * 0x40; for (u32 k = 0; k < 6; k++) p32(o + 4 * k, 0xE2811001); p32(o + 24, 0xE3A00001 + i); p32(o + 28, 0xE12FFF1E);
    }
    seal();
    if (pack_build(rom, len, "build/ov.twp", 0, &st, err, sizeof err) || pack_load(&p, "build/ov.twp", rom, len, err, sizeof err)) { printf("FAILED: %s\n", err); return 1; }
    Cpu *c = calloc(1, sizeof *c), *c7 = calloc(1, sizeof *c7);
    for (u32 a = 0; a < 0x400; a++) c->rp[0x2000 + a] = c->wp[0x2000 + a] = c->wp8[0x2000 + a] = ram + a * 0x1000;
    for (u32 pass = 0; pass < 5; pass++) {
        u32 i = pass % 3, want = i + 1;
        memcpy(ram, rom + 0x4000, 0x40); memcpy(ram + 0x100000, rom + dat + i * 0x40, 0x40);
        if (pass == 4) { u32 w = 0xE3A00063; memcpy(ram + 0x100018, &w, 4); want = 99; }        /* patched in RAM after loading */
        dsr_reset(c, 5, 0x02000000); pack_attach(&p, c, c7); c->budget = 0; c->interp_insns = 0; c->exit_pc = 0x02000008; c->stop = 0;
        dsr_run(c, 1000);
        int interp = c->interp_insns != 0;
        if (c->r[0] != want || interp != (pass == 4)) { printf("FAILED: pass %u returned %u, wanted %u%s\n", pass, c->r[0], want, interp ? " (interpreted)" : ""); bad = 1; }
    }
    pack_free(&p); u8 *rom0 = rom; u32 len0 = len;
    /* as much code as a large game: 340 overlays, 64 KB each, from the test ROM's own code */
    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb"); static u8 a9[0x8000]; if (!f) return 1; u32 n = (u32)fread(a9, 1, sizeof a9, f); fclose(f); n &= ~3u;
        build(0x40, 340, 0x10000); u32 d = 0x4000 + 0x40 + 16 + 340 * 40;
        p32(0x4000, 0xE59F3004); p32(0x4004, 0xE12FFF33); p32(0x4008, 0xEAFFFFFE); p32(0x400C, 0x02100000);
        for (u32 i = 0; i < 340; i++) for (u32 o = 0; o < 0x10000; o += 4) {
            u32 w; memcpy(&w, a9 + (o + 64 * i) % n, 4); if (w >> 16 == 0x0200) w += 0x100000;      /* move its pointers */
            p32(d + i * 0x10000 + o, w);
        }
        seal(); struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        if (pack_build(rom, len, "build/big.twp", 0, &st, err, sizeof err)) { printf("FAILED: %s\n", err); return 1; }
        clock_gettime(CLOCK_MONOTONIC, &b);
        printf("%u instructions in %u overlays compiled in %.1f s, %u MB of code\n", st.native + st.stepped, 340, (double)(b.tv_sec - a.tv_sec) + 1e-9 * (double)(b.tv_nsec - a.tv_nsec), st.code_bytes >> 20);
    }
    /* crash reports: the block a code address belongs to */
    pack_make_fn = pack_plain_fn;
    if (pack_load(&p, "build/ov.twp", rom0, len0, err, sizeof err)) { printf("FAILED: %s\n", err); return 1; }
    for (u32 i = 0; i < p.n9; i++) { uintptr_t f; u32 key = 0; int cpu = 0; memcpy(&f, &p.t9[i].fn, sizeof f); if (!pack_where(&p, (void *)(f + 4), &key, &cpu) || key != p.t9[i].key || cpu != 9) { printf("FAILED: address of block %08x not found\n", p.t9[i].key); bad = 1; } }
    { u32 k; int c; if (pack_where(&p, &p, &k, &c)) { printf("FAILED: a stack address is not code\n"); bad = 1; } }
    if (!bad) printf("ok: overlays that begin alike are told apart, patched code is interpreted\n");
    return bad;
}
