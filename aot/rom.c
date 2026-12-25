/* The ROM image: which code the two CPUs have, and at which RAM addresses.
 * After dsnative's tools/nds.py (MIT); layouts from GBATEK. */
#include <stdio.h>
#include <stdlib.h>
#include "aot.h"

void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) { fprintf(stderr, "out of memory\n"); abort(); } return p; }
void *xcalloc(size_t n, size_t sz) { void *p = calloc(n ? n : 1, sz ? sz : 1); if (!p) { fprintf(stderr, "out of memory\n"); abort(); } return p; }
void buf_put(Buf *b, const void *d, size_t n) {
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->n + n) cap *= 2;
        b->p = realloc(b->p, cap);
        if (!b->p) { fprintf(stderr, "out of memory\n"); abort(); }
        b->cap = cap;
    }
    if (n) memcpy(b->p + b->n, d, n);
    b->n += n;
}
void buf_free(Buf *b) { free(b->p); memset(b, 0, sizeof *b); }

static u32 g32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static u16 g16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }

/* Backward LZ77, as the SDK compresses the ARM9 image and overlays. NULL when damaged. */
u8 *blz_decompress(const u8 *in, u32 n, u32 *out_len) {
    if (n < 8) return 0;
    u32 inc = g32(in + n - 4);
    if (!inc) { u8 *o = xmalloc(n); memcpy(o, in, n); *out_len = n; return o; }
    u32 hdr = g32(in + n - 8), hlen = hdr >> 24, enc = hdr & 0xFFFFFF;
    if (hlen < 8 || hlen > 11 || enc > n || enc < hlen || inc > 0x1000000) return 0;
    u32 keep = n - enc, pak = n - hlen, rawlen = n + inc, raw = rawlen;
    u8 *o = xcalloc(rawlen, 1);
    memcpy(o, in, keep);
    while (raw > keep && pak > keep) {
        u32 flags = in[--pak];
        for (int i = 0; i < 8 && raw > keep && pak > keep; i++, flags <<= 1) {
            if (flags & 0x80) {
                if (pak < keep + 2) goto bad;
                pak -= 2;
                u32 v = in[pak + 1] << 8 | in[pak], len = (v >> 12) + 3, disp = (v & 0xFFF) + 3;
                for (; len && raw > keep; len--) {
                    raw--;
                    if (raw + disp >= rawlen) goto bad;
                    o[raw] = o[raw + disp];
                }
            } else {
                o[--raw] = in[--pak];
            }
        }
    }
    if (raw != keep) goto bad;
    *out_len = rawlen;
    return o;
bad:
    free(o);
    return 0;
}

static void add_seg(Rom *r, int cpu, int kind, u32 addr, const u8 *d, u32 len, const char *fmt, int id) {
    if (!len) return;
    r->seg = realloc(r->seg, sizeof(Seg) * (size_t)(r->nseg + 1));
    if (!r->seg) abort();
    Seg *s = &r->seg[r->nseg++];
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, fmt, id);
    s->cpu = cpu; s->kind = kind; s->addr = addr; s->len = len;
    s->data = xmalloc(len + 4);         /* padding: reads of a last half instruction stay inside */
    memcpy(s->data, d, len);
    memset(s->data + len, 0, 4);
    s->mark = xcalloc(len / 2 + 2, 1);
}

/* The autoload list: segments (ITCM, DTCM, WRAM) whose data is packed at the end of the image.
 * Entries have three words, or four from SDK 5 on; the size that adds up is the right one. */
static int autoloads(Rom *r, int cpu, const u8 *img, u32 n, u32 ram, const u32 w[3]) {
    u32 lst = w[0] - ram, end = w[1] - ram, src = w[2] - ram;
    if (lst > end || end > n || src > n) return 0;
    u32 step = 12;
    for (u32 k = 12; k <= 16; k += 4) {
        if ((end - lst) % k) continue;
        u64 sum = 0;
        for (u32 o = lst; o < end; o += k) sum += g32(img + o + 4);
        if (src <= lst && sum == lst - src) { step = k; break; }
    }
    int id = 0;
    for (u32 o = lst; o + step <= end; o += step, id++) {
        u32 dest = g32(img + o), size = g32(img + o + 4);
        if (size > 0x400000 || src + size > n) { snprintf(r->err, sizeof r->err, "ARM%d autoload segment %d runs past its image", cpu, id); return -1; }
        add_seg(r, cpu, SEG_AUTOLOAD, dest, img + src, size, cpu == 9 ? "arm9_autoload%d" : "arm7_autoload%d", id);
        src += size;
    }
    return 0;
}

static int find_params(const u8 *img, u32 n, u32 *off) {
    static const u8 sig[8] = {0x21, 0x06, 0xC0, 0xDE, 0xDE, 0xC0, 0x06, 0x21};
    for (u32 o = 0x1C; o + 8 <= n; o += 4) if (!memcmp(img + o, sig, 8)) { *off = o - 0x1C; return 1; }
    return 0;
}

/* SDK 4's ARM7 has the parameters without the signature: see dsnative's _find_params_unsigned. */
static int find_params_unsigned(const u8 *img, u32 n, u32 ram, u32 *off) {
    for (u32 o = 0; o + 4 <= n && o < 0x400; o += 4) {
        u32 q = g32(img + o) - ram;
        if (n < 24 || q > n - 24 || q % 4) continue;
        u32 lst = g32(img + q) - ram, end = g32(img + q + 4) - ram, src = g32(img + q + 8) - ram, comp = g32(img + q + 20);
        if (!src || src > lst || lst >= end || end != n || (end - lst) % 12 || comp) continue;
        u64 sum = 0;
        for (u32 e = lst; e < end; e += 12) sum += g32(img + e + 4);
        if (sum == lst - src) { *off = q; return 1; }
    }
    return 0;
}

/* Code crt0 copies to fast memory and runs before the autoloads replace it. It must be known so
 * the code compiled for the autoload there is checked before it runs. */
static void find_stubs(Rom *r, int cpu, const u8 *img, u32 n, u32 ram) {
    static const u32 loop[4] = {0xE4910004, 0xE4820004, 0xE1520003, 0xBAFFFFFB};
    int id = 0;
    for (u32 i = 12; i + 16 <= n; i += 4) {
        if (g32(img + i) != loop[0] || g32(img + i + 4) != loop[1] || g32(img + i + 8) != loop[2] || g32(img + i + 12) != loop[3]) continue;
        u32 a = g32(img + i - 12), b = g32(img + i - 8), c = g32(img + i - 4);
        if ((a & 0xFFFFF000) != 0xE59F1000 || (b & 0xFFFFF000) != 0xE59F2000 || (c & 0xFFFFFF00) != 0xE2823000) continue;
        u32 la = i - 12 + 8 + (a & 0xFFF), lb = i + (b & 0xFFF);
        if (la + 4 > n || lb + 4 > n) continue;
        u32 src = g32(img + la) - ram, dst = g32(img + lb), len = c & 0xFF;
        if (len % 4 || src > n || len > n - src) continue;
        add_seg(r, cpu, SEG_STUB, dst, img + src, len, "stub%d", id++);
    }
}

static u32 crc16(const u8 *p, u32 n) {
    u32 c = 0xFFFF;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xA001 : c >> 1; }
    return c;
}

static int overlays(Rom *r, int cpu, u32 off, u32 size) {
    const u8 *d = r->d;
    u32 fat = g32(d + 0x48), nfat = g32(d + 0x4C) / 8;
    if (!size) return 0;
    if (off > r->len || size > r->len - off || fat > r->len || nfat > (r->len - fat) / 8) { snprintf(r->err, sizeof r->err, "the overlay table runs past the end of the file"); return -1; }
    for (u32 i = 0; i < size / 32; i++) {
        const u8 *o = d + off + 32 * i;
        u32 id = g32(o), ram = g32(o + 4), fid = g32(o + 24), flags = g32(o + 28);
        if (fid >= nfat) continue;
        u32 a = g32(d + fat + 8 * fid), b = g32(d + fat + 8 * fid + 4);
        if (a >= b || b > r->len) continue;
        u32 n = b - a;
        const char *name = cpu == 9 ? "ov9_%03d" : "ov7_%03d";
        if (flags & 0x01000000) {
            u32 cn = flags & 0xFFFFFF, len;
            if (cn && cn < n) n = cn;
            u8 *p = blz_decompress(d + a, n, &len);
            if (!p) { fprintf(stderr, "overlay %u: damaged or in an unknown format, left to the interpreter\n", id); continue; }
            add_seg(r, cpu, SEG_OVERLAY, ram, p, len, name, (int)id);
            free(p);
        } else {
            add_seg(r, cpu, SEG_OVERLAY, ram, d + a, n, name, (int)id);
        }
    }
    return 0;
}

int rom_parse(Rom *r, const u8 *d, u32 len) {
    memset(r, 0, sizeof *r);
    r->d = d; r->len = len;
#define FAIL(...) do { snprintf(r->err, sizeof r->err, __VA_ARGS__); return -1; } while (0)
    if (len < 0x200) FAIL("this file is too small to be a DS ROM");
    if (crc16(d, 0x15E) != g16(d + 0x15E)) FAIL("this is not a DS ROM, or its header is damaged");
    for (int i = 0; i < 12; i++) r->title[i] = d[i] >= 32 && d[i] < 127 ? (char)d[i] : 0;
    for (int i = 0; i < 4; i++) r->code[i] = d[12 + i] >= 32 && d[12 + i] < 127 ? (char)d[12 + i] : '_';
    if (d[0x12] == 3) FAIL("DSi-only games are not supported");
    u32 o9 = g32(d + 0x20), n9 = g32(d + 0x2C), o7 = g32(d + 0x30), n7 = g32(d + 0x3C);
    r->entry9 = g32(d + 0x24); r->ram9 = g32(d + 0x28); r->entry7 = g32(d + 0x34); r->ram7 = g32(d + 0x38);
    if (o9 > len || n9 > len - o9 || o7 > len || n7 > len - o7) FAIL("the ROM is cut short");
    r->arm9_stored_len = n9;
    r->arm9_stored = xmalloc(n9);
    memcpy(r->arm9_stored, d + o9, n9);

    u8 *img = xmalloc(n9);
    memcpy(img, d + o9, n9);
    u32 n = n9, po;
    if (find_params(img, n, &po)) {
        u32 comp = g32(img + po + 0x14);
        if (comp) {
            u32 end = comp - r->ram9, m;
            if (!end || end > n) { free(img); FAIL("the ARM9 image's compression info is damaged"); }
            u8 *x = blz_decompress(img, end, &m);
            if (!x) { free(img); FAIL("the ARM9 image does not decompress"); }
            u8 *y = xmalloc(m + (n - end));
            memcpy(y, x, m); memcpy(y + m, img + end, n - end);
            n = m + (n - end);
            free(x); free(img); img = y;
        }
        u32 w[3] = {g32(img + po), g32(img + po + 4), g32(img + po + 8)};
        u32 stat = w[2] > r->ram9 && w[2] - r->ram9 <= n ? w[2] - r->ram9 : n;
        add_seg(r, 9, SEG_STATIC, r->ram9, img, stat, "arm9", 0);
        if (autoloads(r, 9, img, n, r->ram9, w)) { free(img); return -1; }
    } else {
        add_seg(r, 9, SEG_STATIC, r->ram9, img, n, "arm9", 0);
    }
    find_stubs(r, 9, img, n, r->ram9);
    free(img);

    const u8 *a7 = d + o7;
    if (find_params(a7, n7, &po) || find_params_unsigned(a7, n7, r->ram7, &po)) {
        u32 w[3] = {g32(a7 + po), g32(a7 + po + 4), g32(a7 + po + 8)};
        u32 stat = w[2] > r->ram7 && w[2] - r->ram7 <= n7 ? w[2] - r->ram7 : n7;
        add_seg(r, 7, SEG_STATIC, r->ram7, a7, stat, "arm7", 0);
        if (autoloads(r, 7, a7, n7, r->ram7, w)) return -1;
    } else {
        add_seg(r, 7, SEG_STATIC, r->ram7, a7, n7, "arm7", 0);
    }
    find_stubs(r, 7, a7, n7, r->ram7);
    if (overlays(r, 9, g32(d + 0x50), g32(d + 0x54)) || overlays(r, 7, g32(d + 0x58), g32(d + 0x5C))) return -1;

    for (int i = 0; i < r->nseg; i++) {
        Seg *a = &r->seg[i];
        if (a->kind == SEG_OVERLAY) a->shared = 1;
        for (int j = 0; j < r->nseg && !a->shared; j++) {
            Seg *b = &r->seg[j];
            if (i != j && a->cpu == b->cpu && a->addr < b->addr + b->len && b->addr < a->addr + a->len) a->shared = 1;
        }
    }
    return 0;
}

void rom_free(Rom *r) {
    for (int i = 0; i < r->nseg; i++) { free(r->seg[i].data); free(r->seg[i].mark); }
    free(r->seg); free(r->arm9_stored);
    memset(r, 0, sizeof *r);
}
