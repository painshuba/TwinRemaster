/* A game whose save chip nobody listed: each family must be recognised, keep its data, and be found again. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../runtime/nds.h"
static Nds *s;
static u8 spi(u8 v, int hold) { u32 r; save_io_write(s, 0, 0x1A0, 2, 0xA000u | (hold ? 0x40 : 0)); save_io_write(s, 0, 0x1A2, 2, v); save_io_read(s, 0, 0x1A2, 2, &r); return (u8)r; }
static void cmd(u8 op) { spi(op, 0); }
static void wr(u8 op, int ab, u32 a, int n, u8 x) { cmd(6); if (ab == 1) op |= (a >> 8 & 1) << 3; spi(op, 1); for (int i = ab; i--;) spi((u8)(a >> 8 * i), 1); for (int i = 0; i < n; i++) spi((u8)(x + i), i < n - 1); }
static int rd(int ab, u32 a, int n, u8 x) { spi((u8)(3 | (ab == 1 ? (a >> 8 & 1) << 3 : 0)), 1); for (int i = ab; i--;) spi((u8)(a >> 8 * i), 1); int ok = 1; for (int i = 0; i < n; i++) ok &= spi(0, i < n - 1) == (u8)(x + i); return ok; }
int main(void) {
    static const struct { const char *name; u8 op; int ab, n; u32 a, size; } t[] = {
        {"eeprom 512 B", 2, 1, 16, 0x110, 512}, {"eeprom 512 B, short", 2, 1, 4, 0x20, 512}, {"eeprom 8 KB", 2, 2, 32, 0x1FE0, 65536}, {"eeprom 64 KB", 2, 2, 128, 0xFF80, 65536},
        {"fram", 2, 2, 512, 0x100, 32768}, {"eeprom 128 KB", 2, 3, 256, 0x1FF00, 131072}, {"flash", 10, 3, 256, 0x7FF00, 1048576}, {"flash, short", 10, 3, 4, 0x40, 1048576}};
    int bad = 0; static u8 rom[0x200] = "UNLISTEDGAMEQZZE"; const char *path = "build/tw_save.sav";
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        unlink(path); s = calloc(1, sizeof *s); s->rom = rom; s->rom_size = sizeof rom; save_option(s, "--save", path);
        int ok = spi(3, 1) == 0xFF; for (int k = 0; k < 40; k++) ok &= spi(0, k < 39) == 0xFF;          /* it looks for a save first: blank */
        cmd(6); spi(5, 1); ok &= (spi(0, 0) & 3) == 2;
        wr(t[i].op, t[i].ab, t[i].a, t[i].n, 0x31); ok &= rd(t[i].ab, t[i].a, t[i].n, 0x31);
        wr(t[i].op, t[i].ab, 0, 4, 0x77); ok &= rd(t[i].ab, 0, 4, 0x77) && rd(t[i].ab, t[i].a, t[i].n, 0x31);
        save_shutdown(s);
        FILE *f = fopen(path, "rb"); long n = 0; if (f) { fseek(f, 0, SEEK_END); n = ftell(f); fclose(f); }
        s = calloc(1, sizeof *s); s->rom = rom; s->rom_size = sizeof rom; save_option(s, "--save", path); ok &= rd(t[i].ab, t[i].a, t[i].n, 0x31) && n == (long)t[i].size;
        if (!ok) { printf("FAILED: %s (file of %ld bytes)\n", t[i].name, n); bad = 1; }
    }
    if (!bad) printf("ok: 8 kinds of save access recognised, kept and reloaded\n");
    return bad;
}
