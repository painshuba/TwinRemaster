/* A small ARM64 simulator, written from the architecture manual and independent of aot/a64.c.
 * Encodings are matched in full, so a wrongly built instruction aborts instead of half working. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "a64sim.h"

u64 sim_insns;
typedef struct { u64 x[32]; u64 sp; u32 n, z, c, v; } S;
#define MASK(hi, lo) ((hi) - (lo) == 31 ? 0xFFFFFFFFu : ((1u << ((hi) - (lo) + 1)) - 1))
#define F(hi, lo) ((w >> (lo)) & MASK(hi, lo))
static s64 sxt(u64 v, int bits) { return (s64)(v << (64 - bits)) >> (64 - bits); }
static u64 X(S *s, u32 r) { return r == 31 ? 0 : s->x[r]; }
static u32 W(S *s, u32 r) { return (u32)X(s, r); }
static void setx(S *s, u32 r, u64 v) { if (r != 31) s->x[r] = v; }
static void setw(S *s, u32 r, u32 v) { setx(s, r, v); }
static u32 addf(S *s, u32 a, u32 b, u32 ci, int f) {
    u64 u = (u64)a + b + ci; s64 g = (s64)(s32)a + (s32)b + ci; u32 r = (u32)u;
    if (f) { s->n = r >> 31; s->z = !r; s->c = (u32)(u >> 32) & 1; s->v = g != (s32)r; }
    return r;
}
static int cond(S *s, u32 cc) {
    int r;
    switch (cc >> 1) {
    case 0: r = s->z; break; case 1: r = s->c; break; case 2: r = s->n; break; case 3: r = s->v; break;
    case 4: r = s->c && !s->z; break; case 5: r = s->n == s->v; break; case 6: r = s->n == s->v && !s->z; break; default: return 1;
    }
    return cc & 1 ? !r : r;
}
static u32 shift32(u32 v, u32 t, u32 a) { return !a ? v : t == 0 ? v << a : t == 1 ? v >> a : t == 2 ? (u32)((s32)v >> a) : v >> a | v << (32 - a); }
static void die(const u32 *pc, u32 w, const char *why) { fprintf(stderr, "a64sim: %s: %08x at %p\n", why, w, (const void *)pc); abort(); }

u32 sim_call(Cpu *c, u32 gpc, const void *code) {
    static u64 stack[4096];
    S st, *s = &st;
    for (int i = 0; i < 32; i++) s->x[i] = 0xDEAD000000000000ull + (u64)i * 0x01010101u;
    u64 keep[32], top;
    s->sp = top = (u64)(uintptr_t)(stack + 4096);
    s->n = s->c = 1; s->z = s->v = 0;
    s->x[0] = (u64)(uintptr_t)c; s->x[1] = gpc; s->x[30] = 0;
    memcpy(keep, s->x, sizeof keep);
    const u32 *pc = code;
    for (u64 fuel = 0;; fuel++) {
        if (fuel > 100000000) die(pc, *pc, "runs forever");
        u32 w = *pc, d = F(4, 0), n = F(9, 5), m = F(20, 16);
        const u32 *next = pc + 1;
        sim_insns++;
#define SPX(r) ((r) == 31 ? s->sp : s->x[r])
        if ((w & 0x7F800000) == 0x52800000) setw(s, d, F(20, 5) << (16 * F(22, 21)));                         /* movz */
        else if ((w & 0xFFE00000) == 0xD2800000) setx(s, d, F(20, 5));
        else if ((w & 0xFF800000) == 0x12800000) setw(s, d, ~(F(20, 5) << (16 * F(22, 21))));
        else if ((w & 0xFF800000) == 0x72800000) { u32 h = 16 * F(22, 21); setw(s, d, (W(s, d) & ~(0xFFFFu << h)) | F(20, 5) << h); }
        else if ((w & 0x1F800000) == 0x11000000) {                                                            /* add/sub immediate */
            u64 imm = (u64)F(21, 10) << (F(22, 22) * 12);
            int sub = (int)F(30, 30), fl = (int)F(29, 29);
            if (F(31, 31)) { if (fl) die(pc, w, "x flags"); u64 v = SPX(n) + (sub ? 0 - imm : imm); if (d == 31) s->sp = v; else s->x[d] = v; }
            else {
                if (n == 31 || (!fl && d == 31)) die(pc, w, "wsp");
                u32 r = sub ? addf(s, W(s, n), ~(u32)imm, 1, fl) : addf(s, W(s, n), (u32)imm, 0, fl);
                setw(s, d, r);
            }
        }
        else if ((w & 0x1F200000) == 0x0B000000) {                                                            /* add/sub shifted register */
            u32 sh = F(23, 22), a = F(15, 10);
            int sub = (int)F(30, 30), fl = (int)F(29, 29);
            if (sh == 3) die(pc, w, "ror in add");
            if (F(31, 31)) { if (fl || sub || sh || a) die(pc, w, "x add form"); setx(s, d, X(s, n) + X(s, m)); }
            else { if (a > 31) die(pc, w, "shift"); u32 b = shift32(W(s, m), sh, a); setw(s, d, sub ? addf(s, W(s, n), ~b, 1, fl) : addf(s, W(s, n), b, 0, fl)); }
        }
        else if ((w & 0x1F000000) == 0x0A000000) {                                                            /* logical shifted register */
            u32 op = F(30, 29), a = F(15, 10), sh = F(23, 22);
            if (F(31, 31)) {
                if (sh) die(pc, w, "x logical");
                u64 b = X(s, m) << a, r; if (F(21, 21)) b = ~b;
                r = op == 1 ? X(s, n) | b : op == 2 ? X(s, n) ^ b : X(s, n) & b;
                if (op == 3) { s->n = (u32)(r >> 63); s->z = !r; s->c = s->v = 0; }
                setx(s, d, r);
            } else {
                if (a > 31) die(pc, w, "shift");
                u32 b = shift32(W(s, m), sh, a), r; if (F(21, 21)) b = ~b;
                r = op == 1 ? W(s, n) | b : op == 2 ? W(s, n) ^ b : W(s, n) & b;
                if (op == 3) { s->n = r >> 31; s->z = !r; s->c = s->v = 0; }
                setw(s, d, r);
            }
        }
        else if ((w & 0x9F800000) == 0x12000000) {                                                            /* logical immediate, 32-bit */
            u32 op = F(30, 29), r = F(21, 16), ones = F(15, 10) + 1;
            if (F(22, 22) || r > 31 || ones > 31 || op == 3 || d == 31) die(pc, w, "logical immediate");
            u32 v = (1u << ones) - 1; v = r ? v >> r | v << (32 - r) : v;
            setw(s, d, op == 1 ? W(s, n) | v : op == 2 ? W(s, n) ^ v : W(s, n) & v);
        }
        else if ((w & 0x1FE0FC00) == 0x1A000000 && !F(31, 31)) {                                              /* adc, sbc */
            u32 b = W(s, m); setw(s, d, addf(s, W(s, n), F(30, 30) ? ~b : b, s->c, (int)F(29, 29)));
        }
        else if ((w & 0xFFC00000) == 0x53000000 || (w & 0xFFC00000) == 0x13000000) {                          /* ubfm, sbfm */
            u32 r = F(21, 16), i = F(15, 10), v = W(s, n), sg = !F(30, 30), o;
            if (r > 31 || i > 31) die(pc, w, "bfm");
            if (i >= r) { u32 len = i - r + 1; o = v >> r; if (len < 32) { o &= (1u << len) - 1; if (sg) o = (u32)sxt(o, (int)len); } else if (sg) o = (u32)((s32)v >> r); }
            else { u32 len = i + 1; o = v & (len < 32 ? (1u << len) - 1 : ~0u); if (sg) o = (u32)sxt(o, (int)len); o <<= 32 - r; }
            setw(s, d, o);
        }
        else if ((w & 0xFF800000) == 0xD3000000 || (w & 0xFF800000) == 0x93000000) {
            u32 r = F(21, 16), i = F(15, 10); u64 v = X(s, n);
            if (!F(22, 22)) die(pc, w, "x bfm");
            if (i == 63) setx(s, d, F(30, 30) ? v >> r : (u64)((s64)v >> r));
            else if (i == 31 && !r && !F(30, 30)) setx(s, d, (u64)(s64)(s32)v);
            else die(pc, w, "x bfm form");
        }
        else if ((w & 0xFFE08000) == 0x13800000) { u32 a = F(14, 10); u64 v = (u64)W(s, n) << 32 | W(s, m); setw(s, d, (u32)(v >> a)); }    /* extr */
        else if ((w & 0x7FE0F000) == 0x1AC02000) {                                                            /* shift by register */
            u32 k = F(11, 10);
            if (F(31, 31)) { u32 a = (u32)X(s, m) & 63; if (k > 1) die(pc, w, "x shift"); setx(s, d, k ? X(s, n) >> a : X(s, n) << a); }
            else setw(s, d, shift32(W(s, n), k, W(s, m) & 31));
        }
        else if ((w & 0xFFFFFC00) == 0x5AC01000) setw(s, d, W(s, n) ? (u32)__builtin_clz(W(s, n)) : 32);
        else if ((w & 0xFFE0FC1F) == 0x1A800400 || (w & 0xFFFF0FE0) == 0x1A9F07E0) setw(s, d, cond(s, F(15, 12)) ? 0 : 1);     /* cset */
        else if ((w & 0xFFE08000) == 0x1B000000) setw(s, d, W(s, n) * W(s, m) + W(s, F(14, 10)));
        else if ((w & 0xFFE08000) == 0x9B200000) setx(s, d, (u64)((s64)(s32)W(s, n) * (s32)W(s, m)) + X(s, F(14, 10)));
        else if ((w & 0xFFE08000) == 0x9BA00000) setx(s, d, (u64)W(s, n) * W(s, m) + X(s, F(14, 10)));
        else if ((w & 0xBF800000) == 0xB9000000 || (w & 0xBF800000) == 0xB9800000) {                          /* ldr, str, unsigned offset */
            u32 x = F(30, 30); u64 a = SPX(n) + ((u64)F(21, 10) << (x ? 3 : 2));
            if (F(23, 23)) die(pc, w, "ldrsw");
            u8 *p = (u8 *)(uintptr_t)a;
            if (F(22, 22)) { if (x) { u64 v; memcpy(&v, p, 8); setx(s, d, v); } else { u32 v; memcpy(&v, p, 4); setw(s, d, v); } }
            else if (x) { u64 v = X(s, d); memcpy(p, &v, 8); } else { u32 v = W(s, d); memcpy(p, &v, 4); }
        }
        else if ((w & 0x3F20EC00) == 0x38206800) {                                                            /* register offset, lsl */
            u32 sz = F(31, 30), opc = F(23, 22); u8 *p = (u8 *)(uintptr_t)(SPX(n) + (X(s, m) << (F(12, 12) ? sz : 0)));
            u32 v = 0; u64 q;
            if (opc == 0) { if (sz == 3) die(pc, w, "str x"); v = W(s, d); memcpy(p, &v, 1u << sz); }
            else if (sz == 3 && opc == 1) { memcpy(&q, p, 8); setx(s, d, q); }
            else if (sz < 3 && (opc == 1 || (opc == 3 && sz < 2))) { memcpy(&v, p, 1u << sz); setw(s, d, opc == 3 ? (u32)sxt(v, 8 << sz) : v); }
            else die(pc, w, "load form");
        }
        else if ((w & 0x7C000000) == 0x28000000) {                                                            /* ldp, stp */
            u32 x = F(31, 31), mode = F(25, 23), l = F(22, 22), t2 = F(14, 10); s64 off = sxt(F(21, 15), 7) * (x ? 8 : 4);
            u64 b = SPX(n);
            if (l && d == t2) die(pc, w, "ldp twice into one register");
            if (mode != 2 && n != 31) die(pc, w, "ldp writeback");
            u64 a = mode == 1 ? b : b + (u64)off;
            if (n == 31 && (b & 15)) die(pc, w, "sp alignment");
            for (int i = 0; i < 2; i++) {
                u32 r = i ? t2 : d; u8 *p = (u8 *)(uintptr_t)(a + (u64)i * (x ? 8 : 4));
                if (l) { if (x) { u64 v; memcpy(&v, p, 8); setx(s, r, v); } else { u32 v; memcpy(&v, p, 4); setw(s, r, v); } }
                else if (x) { u64 v = X(s, r); memcpy(p, &v, 8); } else { u32 v = W(s, r); memcpy(p, &v, 4); }
            }
            if (mode == 1) s->sp = b + (u64)off; else if (mode == 3) s->sp = a; else if (mode != 2) die(pc, w, "ldp mode");
        }
        else if ((w & 0x7C000000) == 0x14000000) { if (F(31, 31)) s->x[30] = (u64)(uintptr_t)next; next = pc + sxt(F(25, 0), 26); }
        else if ((w & 0xFF000010) == 0x54000000) { if (cond(s, F(3, 0))) next = pc + sxt(F(23, 5), 19); }
        else if ((w & 0x7E000000) == 0x34000000) { u64 v = F(31, 31) ? X(s, d) : W(s, d); if ((v == 0) == !F(24, 24)) next = pc + sxt(F(23, 5), 19); }
        else if ((w & 0x7E000000) == 0x36000000) { u32 b = F(31, 31) << 5 | F(23, 19); if ((X(s, d) >> b & 1) == F(24, 24)) next = pc + sxt(F(18, 5), 14); }
        else if ((w & 0x9F000000) == 0x10000000) setx(s, d, (u64)(uintptr_t)pc + (u64)sxt(F(23, 5) << 2 | F(30, 29), 21));
        else if ((w & 0xFFFFFC1F) == 0xD61F0000) next = (const u32 *)(uintptr_t)s->x[n];
        else if (w == 0xD65F03C0) {
            if (!s->x[30]) {
                for (int i = 19; i < 30; i++) if (s->x[i] != keep[i]) die(pc, w, "callee-saved register lost");
                if (s->sp != top) die(pc, w, "stack pointer lost");
                return (u32)s->x[0];
            }
            next = (const u32 *)(uintptr_t)s->x[30];
        }
        else if (w == 0xD63F0160) {                                                                           /* blr x11: a C helper */
            u32 id = 0;
            while (id < H_COUNT && (u64)(uintptr_t)aot_helpers[id] != s->x[11]) id++;
            if (id == H_COUNT || s->x[0] != (u64)(uintptr_t)c || (s->sp & 15)) die(pc, w, "bad helper call");
            u32 a = W(s, 1), v = W(s, 2);
            u64 r = 0x5555555566666666ull;
            if (id == H_STEP) r = ((u64 (*)(Cpu *, u32, u32))aot_helpers[id])(c, a, v);
            else if (id >= H_WR8) ((void (*)(Cpu *, u32, u32))aot_helpers[id])(c, a, v);
            else r = ((u32 (*)(Cpu *, u32))aot_helpers[id])(c, a) | 0x7777777700000000ull;      /* the high half is junk, by the ABI */
            for (int i = 0; i < 19; i++) s->x[i] = 0xBAD0BAD0BAD00000ull + (u64)i;               /* C may use all of these */
            s->x[0] = r; s->n = s->z = s->c = s->v = 1;
            s->x[30] = (u64)(uintptr_t)next;
        }
        else if ((w & 0xFFFFFFE0) == 0xD53B4200) setx(s, d, s->n << 31 | s->z << 30 | s->c << 29 | s->v << 28);
        else if ((w & 0xFFFFFFE0) == 0xD51B4200) { u32 v = W(s, d); s->n = v >> 31; s->z = v >> 30 & 1; s->c = v >> 29 & 1; s->v = v >> 28 & 1; }
        else die(pc, w, "unknown instruction");
        pc = next;
    }
}

GuestFn sim_make_fn(const void *code) {
    static u8 *mem; static size_t left;
    if (left < 32) {
        mem = mmap(0, 1 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem == MAP_FAILED) abort();
        left = 1 << 20;
    }
    u8 *p = mem;
    u64 a = (u64)(uintptr_t)code, f = (u64)(uintptr_t)sim_call;
    p[0] = 0x48; p[1] = 0xBA; memcpy(p + 2, &a, 8);         /* mov rdx, code */
    p[10] = 0x48; p[11] = 0xB8; memcpy(p + 12, &f, 8);      /* mov rax, sim_call */
    p[20] = 0xFF; p[21] = 0xE0;                             /* jmp rax */
    mem += 32; left -= 32;
    GuestFn g; memcpy(&g, &p, sizeof g);
    return g;
}
