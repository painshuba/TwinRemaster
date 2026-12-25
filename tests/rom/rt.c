/* The compiler support routines (__aeabi_*) the test ROM needs, for toolchains without libgcc:
 * plain C, correct rounding, no denormal shortcuts beyond what the test uses. */
typedef unsigned int u32; typedef int s32; typedef unsigned long long u64; typedef long long s64;
u64 __aeabi_llsl(u64 v, int n) { u32 l = (u32)v, h = (u32)(v >> 32); if (n >= 32) { h = l << (n - 32); l = 0; } else if (n) { h = h << n | l >> (32 - n); l <<= n; } return (u64)h << 32 | l; }
u64 __aeabi_llsr(u64 v, int n) { u32 l = (u32)v, h = (u32)(v >> 32); if (n >= 32) { l = n == 64 ? 0 : h >> (n - 32); h = 0; } else if (n) { l = l >> n | h << (32 - n); h >>= n; } return (u64)h << 32 | l; }
s64 __aeabi_lasr(s64 v, int n) { u32 l = (u32)v; s32 h = (s32)(v >> 32); if (n >= 32) { l = (u32)(h >> (n - 32)); h >>= 31; } else if (n) { l = l >> n | (u32)h << (32 - n); h >>= n; } return (s64)((u64)(u32)h << 32 | l); }
static u64 mul32(u32 a, u32 b) { u32 al = a & 0xFFFF, ah = a >> 16, bl = b & 0xFFFF, bh = b >> 16, ll = al * bl, m = ah * bl + (ll >> 16), n = al * bh + (m & 0xFFFF); return (u64)(ah * bh + (m >> 16) + (n >> 16)) << 32 | (n << 16 | (ll & 0xFFFF)); }
u64 __aeabi_lmul(u64 a, u64 b) { u32 al = (u32)a, bl = (u32)b, ah = (u32)(a >> 32), bh = (u32)(b >> 32); u64 r = mul32(al, bl); u32 h = (u32)(r >> 32) + ah * bl + al * bh; return (u64)h << 32 | (u32)r; }
u64 __aeabi_uidivmod(u32 n, u32 d) { u32 q = 0, r = 0; if (d) for (int i = 31; i >= 0; i--) { u32 c = r >> 31; r = r << 1 | (n >> i & 1); if (c || r >= d) { r -= d; q |= 1u << i; } } return (u64)r << 32 | q; }
u32 __aeabi_uidiv(u32 n, u32 d) { return (u32)__aeabi_uidivmod(n, d); }
u64 __aeabi_idivmod(s32 n, s32 d) { u32 un = n < 0 ? 0u - (u32)n : (u32)n, ud = d < 0 ? 0u - (u32)d : (u32)d; u64 x = __aeabi_uidivmod(un, ud); u32 q = (u32)x, r = (u32)(x >> 32); if ((n ^ d) < 0) q = 0u - q; if (n < 0) r = 0u - r; return (u64)r << 32 | q; }
s32 __aeabi_idiv(s32 n, s32 d) { return (s32)__aeabi_idivmod(n, d); }
void udiv64(u64 n, u64 d, u64 *qr) { u64 q = 0, r = 0; if (d) for (int i = 0; i < 64; i++) { int c = (s64)r < 0; r = r << 1 | (n >> 32 >> 31); n <<= 1; q <<= 1; if (c || r >= d) { r -= d; q |= 1; } } qr[0] = q; qr[1] = r; }
void sdiv64(s64 n, s64 d, u64 *qr) { udiv64(n < 0 ? 0 - (u64)n : (u64)n, d < 0 ? 0 - (u64)d : (u64)d, qr); if ((n ^ d) < 0) qr[0] = 0 - qr[0]; if (n < 0) qr[1] = 0 - qr[1]; }
/* soft float: round to nearest, ties to even */
#define IMP52 (1ull << 52)
static u64 packd(u32 s, int ex, u64 m) {       /* m has 3 guard bits below the 53-bit significand */
    if (!m) return (u64)s << 63;
    while (m >> 32 >> 24) { m = m >> 1 | (m & 1); ex++; }
    while (!(m >> 32 >> 23)) { m <<= 1; ex--; }
    if (ex <= 0) return (u64)s << 63;
    u32 g = (u32)m & 7; m >>= 3; if (g > 4 || (g == 4 && (m & 1))) m++;
    if (m >> 32 >> 21) { m >>= 1; ex++; }
    if (ex >= 2047) return (u64)s << 63 | 2047ull << 52;
    return (u64)s << 63 | (u64)(u32)ex << 52 | (m & (IMP52 - 1));
}
#define EX(a) ((int)((u32)((a) >> 32) >> 20 & 2047))
#define MA(a) (EX(a) ? ((a) & (IMP52 - 1)) | IMP52 : 0)
u64 daddb(u64 a, u64 b) {
    if ((a << 1) < (b << 1)) { u64 t = a; a = b; b = t; }
    int ea = EX(a), d = ea - EX(b); u64 ma = MA(a) << 3, mb = MA(b) << 3; u32 sa = (u32)(a >> 32) >> 31, sb = (u32)(b >> 32) >> 31;
    if (d > 60) mb = mb != 0; else if (d) { u64 lost = mb & ((1ull << d) - 1); mb = mb >> d | (lost != 0); }
    u64 m = sa == sb ? ma + mb : ma - mb; if (!m) return sa == sb ? (u64)sa << 63 : 0; return packd(sa, ea, m);
}
u64 dmulb(u64 a, u64 b) {
    u32 s = (u32)((a ^ b) >> 32) >> 31; u64 x = MA(a), y = MA(b); if (!x || !y) return (u64)s << 63;
    u32 xl = (u32)x, xh = (u32)(x >> 32), yl = (u32)y, yh = (u32)(y >> 32);
    u64 ll = mul32(xl, yl), lh = mul32(xl, yh), hl = mul32(xh, yl), hh = mul32(xh, yh), mid = (ll >> 32) + (u32)lh + (u32)hl;
    u64 lo = mid << 32 | (u32)ll, hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
    u64 m = hi << 14 | lo >> 50; if (lo & ((1ull << 50) - 1)) m |= 1;      /* 2^104 -> bit 54+... */
    return packd(s, EX(a) + EX(b) - 1023 + 1, m);
}
u64 ddivb(u64 a, u64 b) {
    u32 s = (u32)((a ^ b) >> 32) >> 31; u64 x = MA(a), y = MA(b), q = 0; if (!x) return (u64)s << 63; if (!y) return (u64)s << 63 | 2047ull << 52;
    int ex = EX(a) - EX(b) + 1023; if (x < y) { x <<= 1; ex--; }
    for (int i = 0; i < 56; i++) { q <<= 1; if (x >= y) { x -= y; q |= 1; } x <<= 1; }
    return packd(s, ex, q | (x != 0));
}
typedef union { double d; u64 u; } D; typedef union { float f; u32 u; } F;
#define PCS __attribute__((pcs("aapcs")))
PCS double __aeabi_dadd(double a, double b) { D x = {a}, y = {b}, r; r.u = daddb(x.u, y.u); return r.d; }
PCS double __aeabi_dmul(double a, double b) { D x = {a}, y = {b}, r; r.u = dmulb(x.u, y.u); return r.d; }
PCS double __aeabi_ddiv(double a, double b) { D x = {a}, y = {b}, r; r.u = ddivb(x.u, y.u); return r.d; }
static u64 fromu(u32 s, u32 v) { if (!v) return (u64)s << 63; int k = 31; while (!(v >> k)) k--; return (u64)s << 63 | (u64)(u32)(1023 + k) << 52 | (((u64)v << (52 - k)) & (IMP52 - 1)); }
PCS double __aeabi_ui2d(u32 v) { D r; r.u = fromu(0, v); return r.d; }
PCS double __aeabi_i2d(s32 v) { D r; r.u = fromu(v < 0, v < 0 ? 0u - (u32)v : (u32)v); return r.d; }
static u32 tou(u64 a) { int k = EX(a) - 1023; if (k < 0) return 0; if (k > 31) return ~0u; return (u32)(MA(a) >> (52 - k)); }
u32 __aeabi_d2uiz(double a) { D x = {a}; return (s64)x.u < 0 ? 0 : tou(x.u); }
s32 __aeabi_d2iz(double a) { D x = {a}; u32 v = tou(x.u); return (s64)x.u < 0 ? (s32)(0u - v) : (s32)v; }
int __aeabi_dcmpgt(double a, double b) { D x = {a}, y = {b}; s64 p = (s64)x.u, q = (s64)y.u; if (p < 0) p = (s64)((1ull << 63) - (u64)p); if (q < 0) q = (s64)((1ull << 63) - (u64)q); return p > q; }
/* floats through doubles: the 53-bit result of one operation rounds again without error */
static u64 f2d(u32 a) { u32 e = a >> 23 & 255; if (!e) return (u64)(a >> 31) << 63; return (u64)(a >> 31) << 63 | (u64)(e - 127 + 1023) << 52 | (u64)(a & 0x7FFFFF) << 29; }
static u32 d2f(u64 a) { u32 s = (u32)(a >> 32) >> 31; int e = EX(a); if (!e) return s << 31; u64 m = MA(a); u32 g = (u32)m & 0x1FFFFFFF, r = (u32)(m >> 29); if (g > 0x10000000 || (g == 0x10000000 && (r & 1))) r++; e += 127 - 1023; if (r >> 24) { r >>= 1; e++; } if (e <= 0) return s << 31; return s << 31 | (u32)e << 23 | (r & 0x7FFFFF); }
#define FOP(n, op) float n(float a, float b) { F x = {a}, y = {b}, r; r.u = d2f(op(f2d(x.u), f2d(y.u))); return r.f; }
FOP(__aeabi_fadd, daddb) FOP(__aeabi_fmul, dmulb) FOP(__aeabi_fdiv, ddivb)
float __aeabi_i2f(s32 v) { F r; r.u = d2f(fromu(v < 0, v < 0 ? 0u - (u32)v : (u32)v)); return r.f; }
s32 __aeabi_f2iz(float a) { F x = {a}; D d; d.u = f2d(x.u); return __aeabi_d2iz(d.d); }
int __clzsi2(u32 v) { int n = 0; while (n < 32 && !(v & 0x80000000u)) { v <<= 1; n++; } return n; }
