#include <stdio.h>
#include <stdlib.h>
#include <zlib.h>
#include "hd_png.h"

static void be32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
static u32 png32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static const u8 sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};

static int chunk(FILE *f, const char *type, const u8 *d, u32 n) {
    u8 h[8], t[4];
    be32(h, n); memcpy(h + 4, type, 4);
    u32 c = (u32)crc32(0, h + 4, 4);
    if (n) c = (u32)crc32(c, d, n);
    be32(t, c);
    return fwrite(h, 1, 8, f) == 8 && (!n || fwrite(d, 1, n, f) == n) && fwrite(t, 1, 4, f) == 4;
}

int png_write(const char *path, const u32 *px, u32 w, u32 h) {
    size_t row = (size_t)w * 4, len = (row + 1) * h;
    uLongf zn = compressBound((uLong)len);
    u8 *raw = malloc(len), *z = malloc(zn);
    char tmp[600];
    int ok = 0;
    if (raw && z) {
        for (u32 y = 0; y < h; y++) {       /* each row as the difference from the one above: smooth pictures pack better */
            u8 *o = raw + (row + 1) * y;
            const u8 *a = (const u8 *)(px + (size_t)y * w), *b = y ? a - row : 0;
            *o++ = 2;
            for (size_t i = 0; i < row; i++) o[i] = (u8)(a[i] - (b ? b[i] : 0));
        }
        if (compress2(z, &zn, raw, (uLong)len, 3) == Z_OK) {
            snprintf(tmp, sizeof tmp, "%s.tmp", path);
            FILE *f = fopen(tmp, "wb");
            if (f) {
                u8 ih[13] = {0};
                be32(ih, w); be32(ih + 4, h); ih[8] = 8; ih[9] = 6;
                ok = fwrite(sig, 1, 8, f) == 8 && chunk(f, "IHDR", ih, 13) && chunk(f, "IDAT", z, (u32)zn) && chunk(f, "IEND", 0, 0);
                ok = !fclose(f) && ok;
                if (ok) ok = !rename(tmp, path);
                if (!ok) remove(tmp);
            }
        }
    }
    free(raw); free(z);
    return !ok;
}

u32 *png_read(const char *path, u32 *wo, u32 *ho, u32 max_side) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *d = n > 45 && n < 64 << 20 ? malloc((size_t)n) : 0, *raw = 0;
    u32 *out = 0;
    int got = d && fread(d, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if (!got || memcmp(d, sig, 8) || png32(d + 8) != 13 || memcmp(d + 12, "IHDR", 4)) goto end;
    u32 w = png32(d + 16), h = png32(d + 20), type = d[25];
    u32 bpp = type == 6 ? 4 : type == 2 ? 3 : type == 4 ? 2 : type == 0 || type == 3 ? 1 : 0;
    if (!w || !h || w > max_side || h > max_side || d[24] != 8 || !bpp || d[28]) goto end;
    size_t row = (size_t)w * bpp, len = (row + 1) * h;
    u32 pal[256];
    for (int i = 0; i < 256; i++) pal[i] = 0xFF000000u;
    if (!(raw = malloc(len))) goto end;
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit(&z) != Z_OK) goto end;
    z.next_out = raw; z.avail_out = (uInt)len;
    for (size_t at = 33; at + 12 <= (size_t)n;) {
        u32 cn = png32(d + at);
        const u8 *c = d + at + 8;
        if (cn > (size_t)n - at - 12) break;
        if (!memcmp(d + at + 4, "PLTE", 4)) for (u32 i = 0; i < cn / 3 && i < 256; i++) pal[i] = (pal[i] & 0xFF000000u) | c[i * 3] | (u32)c[i * 3 + 1] << 8 | (u32)c[i * 3 + 2] << 16;
        if (!memcmp(d + at + 4, "tRNS", 4) && type == 3) for (u32 i = 0; i < cn && i < 256; i++) pal[i] = (pal[i] & 0xFFFFFF) | (u32)c[i] << 24;
        if (!memcmp(d + at + 4, "IDAT", 4)) { z.next_in = (Bytef *)c; z.avail_in = cn; int r = inflate(&z, Z_NO_FLUSH); if (r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR) break; }
        at += (size_t)cn + 12;
    }
    int whole = z.avail_out == 0;
    inflateEnd(&z);
    if (!whole || !(out = malloc((size_t)w * h * 4))) goto end;
    for (u32 y = 0; y < h; y++) {
        u8 *a = raw + (row + 1) * y, ft = *a++;
        const u8 *b = y ? a - row - 1 : 0;
        for (size_t i = 0; i < row; i++) {
            int l = i >= bpp ? a[i - bpp] : 0, u = b ? b[i] : 0, ul = b && i >= bpp ? b[i - bpp] : 0, p = 0;
            if (ft == 1) p = l;
            else if (ft == 2) p = u;
            else if (ft == 3) p = (l + u) / 2;
            else if (ft == 4) { int q = l + u - ul, dl = abs(q - l), du = abs(q - u), dul = abs(q - ul); p = dl <= du && dl <= dul ? l : du <= dul ? u : ul; }
            a[i] = (u8)(a[i] + p);
        }
        for (u32 x = 0; x < w; x++) {
            const u8 *q = a + (size_t)x * bpp;
            out[(size_t)y * w + x] = bpp == 4 ? q[0] | (u32)q[1] << 8 | (u32)q[2] << 16 | (u32)q[3] << 24 : bpp == 3 ? q[0] | (u32)q[1] << 8 | (u32)q[2] << 16 | 0xFF000000u
                : bpp == 2 ? q[0] * 0x10101u | (u32)q[1] << 24 : type == 3 ? pal[q[0]] : q[0] * 0x10101u | 0xFF000000u;
        }
    }
    *wo = w; *ho = h;
end:
    free(raw); free(d);
    return out;
}
