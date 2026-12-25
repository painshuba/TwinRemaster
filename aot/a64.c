/* DS code (ARMv5TE and ARMv4T, ARM and Thumb) to ARM64 machine code.
 *
 * A block is the code from one label to the next jump or label. Every label can be entered from the
 * dispatcher (runtime/cpu.c): its entry stub sets up the registers below and jumps into the block. A block
 * leaves by returning the next guest address, or jumps straight to another block of the same segment
 * when the branch is direct and the time slice is not over. No guest frame is on the host stack.
 *
 *   x19        Cpu *                     x26  helper table
 *   x27 x28 x29  write, read and byte-write page tables
 *   x20-x25, x4-x7, x13-x15              guest registers, loaded on first use, written back at a block's end
 *   x0-x3, x8-x12, x16, x17              scratch
 *
 * Guest flags stay in the host's NZCV for as long as possible (ARM64 defines them as ARM does, carry on
 * subtraction included) and go to memory only when something may read them there. Loads and stores call
 * short routines at the start of the code, which index the page tables and fall back to the C runtime;
 * they keep NZCV and the cached registers.
 *
 * Anything without a translation here is run by the interpreter's own code, one instruction at a time
 * (dsr_step), so the semantics are always complete. tests/difftest.c compares the two. */
#include <stdio.h>
#include <stdlib.h>
#include "aot.h"

enum { FN = 1, FZ = 2, FC = 4, FV = 8, FALL = 15 };
enum { EQ, NE, CS, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };
#define ZR 31
#define OFF(f) ((u32)offsetof(Cpu, f))
#define NPOOL 13
static const u8 pool[NPOOL] = {20, 21, 22, 23, 24, 25, 4, 5, 6, 7, 13, 14, 15};

typedef struct {
    s8 slot[16];            /* guest register -> pool index, -1: not cached */
    s8 guest[NPOOL];        /* pool index -> guest register, -1: free */
    u32 stamp[NPOOL];
    u16 dirty;              /* guest registers newer than memory */
} Cache;

typedef struct { u32 at, label; } Fix;      /* a branch to patch: code word, target halfword index */

typedef struct {
    Code *out;
    Seg *s;
    int arch;
    Cache k;
    u32 pin, clock;         /* pool slots the current instruction uses */
    u32 hf, df;             /* guest flags valid in NZCV; of those, not in memory yet */
    u32 live;               /* flags read after the current instruction */
    int in_cond;            /* inside a conditional body: no new register may be loaded */
    u32 thunk[16], prologue, epilogue, call_common, mptr_r, mptr_w;
    u32 *blk[2];            /* per state: code word of each label's block, 0: none */
    Fix *fix; size_t nfix, cfix;
} T;

/* ---- the emitter ---- */
static u32 here(T *t) { return (u32)(t->out->code.n / 4); }
static void e(T *t, u32 w) { buf_put(&t->out->code, &w, 4); }
static u32 *at(T *t, u32 i) { return (u32 *)t->out->code.p + i; }

static void rrr(T *t, u32 op, int d, int n, int m) { e(t, op | (u32)m << 16 | (u32)n << 5 | (u32)d); }
static void mov(T *t, int d, int m) { if (d != m) rrr(t, 0x2A000000, d, ZR, m); }
static void konst(T *t, int d, u32 v) {
    if (!(v >> 16)) e(t, 0x52800000 | v << 5 | (u32)d);
    else if (!(~v >> 16)) e(t, 0x12800000 | (~v & 0xFFFF) << 5 | (u32)d);
    else if (!(v & 0xFFFF)) e(t, 0x52A00000 | (v >> 16) << 5 | (u32)d);
    else { e(t, 0x52800000 | (v & 0xFFFF) << 5 | (u32)d); e(t, 0x72A00000 | (v >> 16) << 5 | (u32)d); }
}
static void ldrw(T *t, int d, int n, u32 off) { e(t, 0xB9400000 | off / 4 << 10 | (u32)n << 5 | (u32)d); }
static void strw(T *t, int d, int n, u32 off) { e(t, 0xB9000000 | off / 4 << 10 | (u32)n << 5 | (u32)d); }
static void ldrx(T *t, int d, int n, u32 off) { e(t, 0xF9400000 | off / 8 << 10 | (u32)n << 5 | (u32)d); }
static void pairx(T *t, int load, int a, int b, int n, int off) { e(t, (load ? 0xA9400000u : 0xA9000000u) | ((u32)(off / 8) & 127) << 15 | (u32)b << 10 | (u32)n << 5 | (u32)a); }
static void pairw(T *t, int load, int a, int b, int n, int off) { e(t, (load ? 0x29400000u : 0x29000000u) | ((u32)(off / 4) & 127) << 15 | (u32)b << 10 | (u32)n << 5 | (u32)a); }
static void lsl_i(T *t, int d, int n, u32 a) { e(t, 0x53000000 | ((32 - a) & 31) << 16 | (31 - a) << 10 | (u32)n << 5 | (u32)d); }
static void lsr_i(T *t, int d, int n, u32 a) { e(t, 0x53000000 | a << 16 | 31u << 10 | (u32)n << 5 | (u32)d); }
static void asr_i(T *t, int d, int n, u32 a) { e(t, 0x13000000 | a << 16 | 31u << 10 | (u32)n << 5 | (u32)d); }
static void ror_i(T *t, int d, int n, u32 a) { e(t, 0x13800000 | (u32)n << 16 | a << 10 | (u32)n << 5 | (u32)d); }
static void bit(T *t, int d, int n, u32 b) { e(t, 0x53000000 | b << 16 | b << 10 | (u32)n << 5 | (u32)d); }

/* a 32-bit logical immediate (one run of ones, rotated): immr:imms, or -1 */
static int logimm(u32 v) {
    if (!v || v == 0xFFFFFFFFu) return -1;
    u32 r = 0, x = v;
    while (!((x & 1) && !(x >> 31))) { x = ror32(x, 1); r++; }      /* the run now starts at bit 0 */
    u32 ones = (u32)__builtin_ctz(~x);
    if (x != (1u << ones) - 1) return -1;
    return (int)(((32 - r) & 31) << 6 | (ones - 1));
}
static void and_i(T *t, int d, int n, u32 v) {
    int m = logimm(v);
    if (m < 0) { fprintf(stderr, "a64: bad mask %08x\n", v); abort(); }
    e(t, 0x12000000 | (u32)m << 10 | (u32)n << 5 | (u32)d);
}
/* add or subtract a constant; no flags. tmp may be used when it doesn't fit. */
static void add_i(T *t, int d, int n, u32 v, int tmp) {
    u32 op = 0x11000000, neg = 0u - v;
    if (!v) { mov(t, d, n); return; }
    if (v >= 0x1000000 && neg < 0x1000000) { op = 0x51000000; v = neg; }
    else if (v > 0xFFF && (v & 0xFFF) && neg <= 0xFFF) { op = 0x51000000; v = neg; }
    if (v <= 0xFFF) e(t, op | v << 10 | (u32)n << 5 | (u32)d);
    else if (!(v & 0xFFF) && v < 0x1000000) e(t, op | 1u << 22 | (v >> 12) << 10 | (u32)n << 5 | (u32)d);
    else { konst(t, tmp, v); rrr(t, op == 0x11000000 ? 0x0B000000 : 0x4B000000, d, n, tmp); }
}
static void jump_to(T *t, u32 op, u32 target) { e(t, op | ((target - here(t)) & 0x3FFFFFF)); }     /* b, bl */
static u32 hole(T *t, u32 op) { e(t, op); return here(t) - 1; }
static void land(T *t, u32 h) {             /* a forward branch lands here: b, b.cond/cbz, tbz */
    u32 d = here(t) - h, *w = at(t, h);
    if ((*w & 0x7C000000) == 0x14000000) *w |= d & 0x3FFFFFF;
    else if ((*w & 0x7E000000) == 0x36000000) *w |= (d & 0x3FFF) << 5;
    else *w |= (d & 0x7FFFF) << 5;
}

/* ---- the shared routines ---- */
static void emit_shared(T *t) {
    e(t, 0xD4200000);           /* offset 0 is never a block: brk */
    /* prologue: x0 Cpu *, x17 the block. Entered from C. */
    t->prologue = here(t);
    e(t, 0xA9800000 | ((u32)-14 & 127) << 15 | 30u << 10 | 31u << 5 | 29);      /* stp x29, x30, [sp, #-112]! */
    for (int i = 0; i < 5; i++) pairx(t, 0, 19 + 2 * i, 20 + 2 * i, 31, 16 + 16 * i);
    e(t, 0xAA0003F3);           /* mov x19, x0 */
    ldrx(t, 26, 19, OFF(aot));
    static const int base[3] = {28, 27, 29};
    const u32 off[3] = {OFF(rp), OFF(wp), OFF(wp8)};
    for (int i = 0; i < 3; i++) {
        e(t, 0x91000000 | 1u << 22 | (off[i] >> 12) << 10 | 19u << 5 | (u32)base[i]);
        e(t, 0x91000000 | (off[i] & 0xFFF) << 10 | (u32)base[i] << 5 | (u32)base[i]);
    }
    e(t, 0xD61F0220);           /* br x17 */
    t->epilogue = here(t);      /* w0: the next guest address */
    for (int i = 0; i < 5; i++) pairx(t, 1, 19 + 2 * i, 20 + 2 * i, 31, 16 + 16 * i);
    e(t, 0xA8C00000 | 14u << 15 | 30u << 10 | 31u << 5 | 29);   /* ldp x29, x30, [sp], #112 */
    e(t, 0xD65F03C0);
    /* a C helper (x11) from inside a block: keeps the cached registers, x8 and NZCV */
    t->call_common = here(t);
    e(t, 0xD10203FF);           /* sub sp, sp, #128 */
    pairx(t, 0, 30, 8, 31, 0); pairx(t, 0, 4, 5, 31, 16); pairx(t, 0, 6, 7, 31, 32); pairx(t, 0, 13, 14, 31, 48);
    e(t, 0xD53B4209);           /* mrs x9, nzcv */
    pairx(t, 0, 15, 9, 31, 64);
    e(t, 0xAA1303E0);           /* mov x0, x19 */
    e(t, 0xD63F0160);           /* blr x11 */
    pairx(t, 1, 15, 9, 31, 64);
    e(t, 0xD51B4209);           /* msr nzcv, x9 */
    pairx(t, 1, 13, 14, 31, 48); pairx(t, 1, 6, 7, 31, 32); pairx(t, 1, 4, 5, 31, 16); pairx(t, 1, 30, 8, 31, 0);
    e(t, 0x910203FF);           /* add sp, sp, #128 */
    e(t, 0xD65F03C0);
    /* memory: w1 address, w2 value; the result in w0; x9-x11 are lost, and x0-x3, x9-x12, x16, x17 on the slow way */
    static const struct { int id, base; u32 mask, op; } m[9] = {
        {H_RD8, 28, 0, 0x38606800}, {H_RD16, 28, 1, 0x78606800}, {H_RD32, 28, 3, 0xB8606800},
        {H_LDR32, 28, 3, 0xB8606800}, {H_LDRH, 28, 1, 0x78606800}, {H_LDRSH, 28, 1, 0x78E06800},
        {H_WR8, 29, 0, 0x38206800}, {H_WR16, 27, 1, 0x78206800}, {H_WR32, 27, 3, 0xB8206800}};
    for (int i = 0; i < 9; i++) {
        u32 h[3]; int nh = 0;
        t->thunk[m[i].id] = here(t);
        lsr_i(t, 9, 1, 28); h[nh++] = hole(t, 0x35000009);          /* cbnz w9 */
        lsr_i(t, 9, 1, 12);
        rrr(t, 0xF8607800, 10, m[i].base, 9);                       /* ldr x10, [table, x9, lsl #3] */
        h[nh++] = hole(t, 0xB400000A);                              /* cbz x10 */
        if (m[i].mask) { and_i(t, 9, 1, m[i].mask); h[nh++] = hole(t, 0x35000009); }
        and_i(t, 9, 1, 0xFFF);
        rrr(t, m[i].op, i < 6 ? 0 : 2, 10, 9);
        e(t, 0xD65F03C0);
        while (nh) land(t, h[--nh]);
        ldrx(t, 11, 26, 8 * (u32)m[i].id);
        jump_to(t, 0x14000000, t->call_common);
    }
    /* a run of words: w1 address, w2 its length less 4; x0 a host pointer, or 0 when it crosses a page or is no plain memory */
    for (int i = 0; i < 2; i++) {
        *(i ? &t->mptr_w : &t->mptr_r) = here(t);
        lsr_i(t, 9, 1, 28); u32 a = hole(t, 0x35000009);
        and_i(t, 10, 1, 0xFFF); rrr(t, 0x0B000000, 9, 10, 2); u32 b = hole(t, 0x37000009 | 12u << 19);     /* tbnz w9, #12 */
        lsr_i(t, 9, 1, 12); rrr(t, 0xF8607800, 0, i ? 27 : 28, 9); u32 c = hole(t, 0xB4000000);     /* cbz x0 */
        rrr(t, 0x8B000000, 0, 0, 10);
        land(t, c); e(t, 0xD65F03C0);
        land(t, a); land(t, b); e(t, 0xD2800000); e(t, 0xD65F03C0);
    }
}
static void mem(T *t, int id) { jump_to(t, 0x94000000, t->thunk[id]); }

/* ---- guest registers ---- */
static void cache_reset(T *t) { memset(&t->k, 0, sizeof t->k); memset(t->k.slot, -1, 16); memset(t->k.guest, -1, NPOOL); }

static int slot_for(T *t, int r, int load) {
    Cache *k = &t->k;
    int i = k->slot[r];
    if (i < 0) {
        if (t->in_cond) { fprintf(stderr, "a64: register r%d not loaded before a conditional body\n", r); abort(); }
        for (int j = 0; j < NPOOL && i < 0; j++) if (k->guest[j] < 0) i = j;
        if (i < 0) {
            u32 best = 0xFFFFFFFFu;
            for (int j = 0; j < NPOOL; j++) if (!(t->pin >> j & 1) && k->stamp[j] < best) { best = k->stamp[j]; i = j; }
            if (i < 0) { fprintf(stderr, "a64: out of registers\n"); abort(); }
            int g = k->guest[i];
            if (k->dirty >> g & 1) { strw(t, pool[i], 19, OFF(r) + 4 * (u32)g); k->dirty &= (u16)~(1u << g); }
            k->slot[g] = -1;
        }
        k->slot[r] = (s8)i; k->guest[i] = (s8)r;
        if (load) ldrw(t, pool[i], 19, OFF(r) + 4 * (u32)r);
    }
    t->pin |= 1u << i;
    k->stamp[i] = ++t->clock;
    return pool[i];
}
static int get(T *t, int r) { return slot_for(t, r, 1); }
static int def(T *t, int r) { int h = slot_for(t, r, 0); t->k.dirty |= (u16)(1u << r); return h; }
static int src(T *t, int r, u32 pcv, int tmp) { if (r == 15) { konst(t, tmp, pcv); return tmp; } return get(t, r); }

static void flush_regs(T *t) {
    Cache *k = &t->k;
    for (int r = 0; r < 15; r++) {
        if (!(k->dirty >> r & 1)) continue;
        if (r < 14 && (k->dirty >> (r + 1) & 1)) { pairw(t, 0, pool[k->slot[r]], pool[k->slot[r + 1]], 19, (int)OFF(r) + 4 * r); r++; }
        else strw(t, pool[k->slot[r]], 19, OFF(r) + 4 * (u32)r);
    }
    k->dirty = 0;
}

/* ---- flags ---- */
static const u32 foff[4] = {offsetof(Cpu, fn), offsetof(Cpu, fz), offsetof(Cpu, fc), offsetof(Cpu, fv)};
static void cset(T *t, int d, int cc) { e(t, 0x1A9F07E0 | (u32)(cc ^ 1) << 12 | (u32)d); }
static void spill_flags(T *t, u32 mask) {       /* host flags to memory; NZCV is kept */
    static const int cc[4] = {MI, EQ, CS, VS};
    mask &= t->df;
    for (int i = 0; i < 4; i++) if (mask >> i & 1) { cset(t, 9, cc[i]); strw(t, 9, 19, foff[i]); }
    t->df &= ~mask;
}
static void lose_nzcv(T *t) { spill_flags(t, FALL); t->hf = 0; }
static void need_flags(T *t, u32 need) {        /* brings them into NZCV */
    if ((t->hf & need) == need) return;
    lose_nzcv(t);
    pairw(t, 1, 9, 10, 19, (int)OFF(fn)); pairw(t, 1, 11, 12, 19, (int)OFF(fc));    /* fn, fz, fc, fv lie together */
    lsl_i(t, 9, 9, 31);
    e(t, 0x2A000000 | 10u << 16 | 30u << 10 | 9u << 5 | 9); e(t, 0x2A000000 | 11u << 16 | 29u << 10 | 9u << 5 | 9);
    e(t, 0x2A000000 | 12u << 16 | 28u << 10 | 9u << 5 | 9);
    e(t, 0xD51B4209);
    t->hf = FALL;
}
static void need_carry(T *t) {
    if (t->hf & FC) return;
    lose_nzcv(t);
    ldrw(t, 9, 19, OFF(fc));
    e(t, 0x7100041F | 9u << 5);     /* cmp w9, #1: carry is w9 != 0 */
    t->hf = FC;
}
static u32 cond_flags(u32 cc) {
    static const u8 m[8] = {FZ, FC, FN, FV, FC | FZ, FN | FV, FN | FV | FZ, 0};
    return m[cc >> 1];
}

/* ---- leaving a block ---- */
static void write_back(T *t) { flush_regs(t); spill_flags(t, FALL); }
static void leave_dyn(T *t) { write_back(t); jump_to(t, 0x14000000, t->epilogue); }     /* to w0 */
static void set_t(T *t, int v) { if (v) { konst(t, 9, 1); strw(t, 9, 19, OFF(t)); } else strw(t, ZR, 19, OFF(t)); }
static void leave_to(T *t, u32 a) { konst(t, 0, a); leave_dyn(t); }
/* w0 is a BX target: bit 0 selects the state */
static void leave_bx(T *t) {
    and_i(t, 9, 0, 1); strw(t, 9, 19, OFF(t));
    and_i(t, 0, 0, 0xFFFFFFFE);
    e(t, 0x52000000 | (u32)logimm(1) << 10 | 9u << 5 | 9);              /* eor w9, w9, #1 */
    e(t, 0x0A200000 | 9u << 16 | 1u << 10 | 0u << 5 | 0);               /* bic w0, w0, w9, lsl #1 */
    leave_dyn(t);
}
/* w0 was loaded to the PC: ARMv5 changes state, ARMv4 does not */
static void leave_ldpc(T *t, int thumb) {
    if (t->arch >= 5) leave_bx(t);
    else { and_i(t, 0, 0, thumb ? 0xFFFFFFFE : 0xFFFFFFFC); leave_dyn(t); }
}
static int label_at(T *t, u32 a, int th) {
    if (a < t->s->addr || a - t->s->addr >= t->s->len) return -1;
    u32 i = (a - t->s->addr) / 2;
    return t->s->mark[i] & (th ? M_LABEL_T : M_LABEL_A) ? (int)i : -1;
}
static void to_block(T *t, u32 label) {
    if (t->nfix == t->cfix) { t->cfix = t->cfix ? t->cfix * 2 : 256; t->fix = realloc(t->fix, t->cfix * sizeof *t->fix); if (!t->fix) abort(); }
    t->fix[t->nfix++] = (Fix){here(t), label};
    e(t, 0x14000000);
}
/* a direct branch, registers and flags already written back */
static void branch(T *t, u32 a, int th) {
    int l = label_at(t, a, th);
    if (l >= 0) {
        ldrw(t, 9, 19, OFF(budget));
        e(t, 0x7100001F | 9u << 5);             /* cmp w9, #0 */
        u32 h = hole(t, 0x54000000 | LE);
        to_block(t, (u32)l);
        land(t, h);
    }
    konst(t, 0, a);
    jump_to(t, 0x14000000, t->epilogue);
}

/* ---- the interpreter runs one instruction ---- */
/* goes_on: the block continues when control simply moves to the next instruction */
static void step(T *t, u32 pc, u32 w, int goes_on) {
    write_back(t);
    cache_reset(t); t->hf = 0;
    e(t, 0xAA1303E0);
    konst(t, 1, pc); konst(t, 2, w);
    ldrx(t, 11, 26, 8 * H_STEP);
    e(t, 0xD63F0160);
    t->out->n_step++;
    if (!goes_on) { jump_to(t, 0x14000000, t->epilogue); return; }
    u32 h = hole(t, 0xB6000000);                /* tbz x0, #32 */
    jump_to(t, 0x14000000, t->epilogue);
    land(t, h);
}

/* ---- arithmetic and logic, for both states ---- */
typedef struct { int imm; u32 v; int r, sh; u32 amt; } Op2;     /* a constant, or a host register shifted by a constant */

static int op2_reg(T *t, Op2 o, int tmp) {
    if (o.imm) { konst(t, tmp, o.v); return tmp; }
    if (!o.amt) return o.r;
    switch (o.sh) {
    case 0: lsl_i(t, tmp, o.r, o.amt); break;
    case 1: lsr_i(t, tmp, o.r, o.amt); break;
    case 2: asr_i(t, tmp, o.r, o.amt); break;
    default: ror_i(t, tmp, o.r, o.amt); break;
    }
    return tmp;
}

/* sets N and Z from host register r; sc: what C becomes (-1: unchanged, -2: in w16, else its value) */
static void logic_flags(T *t, int r, int sc, int x64) {
    if (sc != -1) {
        if (t->live & FC) {
            if (sc >= 0) konst(t, 16, (u32)sc);
            strw(t, 16, 19, OFF(fc));
        }
        t->hf &= ~(u32)FC; t->df &= ~(u32)FC;
    }
    if (t->live & (FN | FZ)) {
        t->df &= ~(u32)(FN | FZ);
        spill_flags(t, FALL);
        rrr(t, x64 ? 0xEA000000 : 0x6A000000, ZR, r, r);
        t->hf = FN | FZ; t->df = t->live & (FN | FZ);
    } else {
        t->hf &= ~(u32)(FN | FZ); t->df &= ~(u32)(FN | FZ);
    }
}

/* op: the ARM data-processing opcode; rd: a guest register, or -1 to leave the result in w0 (a write to the PC) */
static void alu(T *t, u32 op, int rd, int a, Op2 o, int s, int sc) {
    int writes = !(op >= 8 && op <= 11);
#define DST() (!writes ? ZR : rd < 0 ? 0 : def(t, rd))
    if ((op >= 2 && op <= 7) || op == 10 || op == 11) {
        int fl = s && t->live;
        if (!writes && !fl) return;
        if (op >= 5 && op <= 7) {
            need_carry(t);
            int b = op2_reg(t, o, 12);
            if (fl) t->df = 0;
            static const u32 base[2][2] = {{0x1A000000, 0x3A000000}, {0x5A000000, 0x7A000000}};
            u32 w = base[op != 5][fl];
            int d = DST();
            if (op == 7) rrr(t, w, d, b, a); else rrr(t, w, d, a, b);
        } else {
            int sub = op == 2 || op == 3 || op == 10;
            if (fl) t->df = 0;
            if (op == 3) {
                int b = op2_reg(t, o, 12), d = DST();
                rrr(t, fl ? 0x6B000000 : 0x4B000000, d, b, a);
            } else if (o.imm && !fl) {
                int d = DST();
                add_i(t, d, a, sub ? 0u - o.v : o.v, 12);
            } else if (o.imm && (o.v <= 0xFFF || (!(o.v & 0xFFF) && o.v < 0x1000000))) {
                int d = DST();
                e(t, (sub ? 0x71000000u : 0x31000000u) | (o.v > 0xFFF ? 1u << 22 | (o.v >> 12) << 10 : o.v << 10) | (u32)a << 5 | (u32)d);
            } else {
                u32 w = sub ? (fl ? 0x6B000000 : 0x4B000000) : (fl ? 0x2B000000 : 0x0B000000);
                if (o.imm || (o.amt && o.sh == 3)) { int b = op2_reg(t, o, 12); int d = DST(); rrr(t, w, d, a, b); }
                else { int d = DST(); rrr(t, w | (u32)o.sh << 22 | o.amt << 10, d, a, o.r); }
            }
        }
        if (fl) { t->hf = FALL; t->df = t->live; }
        return;
    }
    if (s && !writes && !(t->live & (FN | FZ | (sc != -1 ? FC : 0)))) return;
    int d;
    static const u32 lop[16] = {[0] = 0x0A000000, [1] = 0x4A000000, [8] = 0x0A000000, [9] = 0x4A000000, [12] = 0x2A000000,
                                [13] = 0x2A000000, [14] = 0x0A200000, [15] = 0x2A200000};
    static const u32 iop[16] = {[0] = 0x12000000, [1] = 0x52000000, [8] = 0x12000000, [9] = 0x52000000, [12] = 0x32000000, [14] = 0x12000000};
    int n = op == 13 || op == 15 ? ZR : a;
    int li = -1;
    if (o.imm && iop[op]) li = logimm(op == 14 ? ~o.v : o.v);
    if (op == 13 && o.imm) { d = DST(); konst(t, d, o.v); }
    else if (op == 15 && o.imm) { d = DST(); konst(t, d, ~o.v); }
    else if (li >= 0) { d = writes ? DST() : 12; e(t, iop[op] | (u32)li << 10 | (u32)n << 5 | (u32)d); }
    else if (o.imm) { int b = op2_reg(t, o, 12); d = writes ? DST() : 12; rrr(t, lop[op], d, n, b); }
    else { d = writes ? DST() : 12; rrr(t, lop[op] | (u32)o.sh << 22 | o.amt << 10, d, n, o.r); }
    if (s) logic_flags(t, d, sc, 0);
#undef DST
}

/* An immediate shift as an operand. The carry out goes to w16 when it is wanted: *sc is then -2. */
static Op2 shifted(T *t, u32 kind, u32 n, int r, int want_carry, int *sc) {
    Op2 o = {0, 0, r, (int)kind, n};
    *sc = -1;
    if (kind == 0 && !n) return o;
    if (want_carry) {
        u32 b = kind == 0 ? 32 - n : kind == 3 && !n ? 0 : (n ? n - 1 : 31);
        bit(t, 16, r, b);
    }
    *sc = -2;
    if (n) return o;
    if (kind == 1) return (Op2){1, 0, 0, 0, 0};             /* LSR #32 */
    if (kind == 2) { o.amt = 31; return o; }                /* ASR #32 */
    /* RRX */
    if (t->hf & t->df & FC) spill_flags(t, FC);
    ldrw(t, 9, 19, OFF(fc));
    e(t, 0x13800000 | (u32)r << 16 | 1u << 10 | 9u << 5 | 12);      /* extr w12, w9, wr, #1 */
    return (Op2){0, 0, 12, 0, 0};
}

/* a shift by a register, amounts of 32 and more included; the result in w12. No carry out. */
static void shift_reg(T *t, u32 kind, int v, int by) {
    e(t, 0x53001C00 | (u32)by << 5 | 9);                                    /* uxtb w9, by */
    if (kind == 3) { rrr(t, 0x1AC02C00, 12, v, 9); return; }
    if (kind == 2) {
        lsr_i(t, 10, 9, 5); u32 h = hole(t, 0x3400000A); konst(t, 9, 31); land(t, h);
        rrr(t, 0x1AC02800, 12, v, 9);
        return;
    }
    if (kind == 1) rrr(t, 0x9AC02400, 12, v, 9);        /* 64-bit: right for amounts up to 63 */
    else rrr(t, 0x9AC02000, 12, v, 9);
    mov(t, 12, 12);
    if (kind == 0) rrr(t, 0x2A000000, 12, ZR, 12);      /* drop the high half */
    lsr_i(t, 10, 9, 6); u32 h = hole(t, 0x3400000A); konst(t, 12, 0); land(t, h);
}

/* ---- blocks of registers: LDM, STM, PUSH, POP ---- */
static int block_ok(int arch, u32 rn, u32 list, int s, int wb, int l) {
    if (!list || s || rn == 15 || __builtin_popcount(list) > 9) return 0;
    if ((list >> rn & 1) && wb && (l || (arch < 5 && (int)rn != __builtin_ctz(list)))) return 0;
    return 1;
}
static void block(T *t, u32 rn, u32 list, int p, int u, int wb, int l, u32 pc_store, int thumb) {
    u32 n = (u32)__builtin_popcount(list);
    int base = get(t, (int)rn), h[16], c = 0;
    u32 off = u ? (p ? 4 : 0) : (p ? 0u - 4 * n : 4 - 4 * n);
    add_i(t, 8, base, off, 9);
    and_i(t, 1, 8, 0xFFFFFFFC);
    konst(t, 2, 4 * n - 4);
    for (int r = 0; r < 16; r++) {
        if (!(list >> r & 1)) continue;
        if (r == 15) { h[c++] = l ? 3 : 2; continue; }
        h[c++] = l ? def(t, r) : get(t, r);
    }
    jump_to(t, 0x94000000, l ? t->mptr_r : t->mptr_w);
    if (!l && (list >> 15 & 1)) konst(t, 2, pc_store);
    u32 slow = hole(t, 0xB4000000);
    for (int i = 0; i < c; i++) {
        if (i + 1 < c) { pairw(t, l, h[i], h[i + 1], 0, 4 * i); i++; }
        else if (l) ldrw(t, h[i], 0, 4 * (u32)i);
        else strw(t, h[i], 0, 4 * (u32)i);
    }
    u32 done = hole(t, 0x14000000);
    land(t, slow);
    for (int i = 0; i < c; i++) {
        add_i(t, 1, 8, 4 * (u32)i, 9);
        if (l) { mem(t, H_RD32); mov(t, h[i], 0); }
        else {
            if (h[i] == 2) konst(t, 2, pc_store); else mov(t, 2, h[i]);
            mem(t, H_WR32);
        }
    }
    land(t, done);
    if (wb) { int d = def(t, (int)rn); add_i(t, d, d, u ? 4 * n : 0u - 4 * n, 9); }
    if (l && (list >> 15 & 1)) { mov(t, 0, 3); leave_ldpc(t, thumb); }
}

/* ---- ARM ---- */
enum { K_STEP, K_NOP, K_BX, K_BLX, K_CLZ, K_MUL, K_MULL, K_SMUL, K_HALF, K_DP, K_SINGLE, K_BLOCK, K_B };

/* what there is a translation for; the order is interp.c's arm_class */
static int arm_kind(int arch, u32 w) {
    int v5 = arch >= 5;
    if ((w >> 28) == 15) return v5 && (w & 0x0E000000) == 0x0A000000 ? K_B : v5 && (w & 0x0D70F000) == 0x0550F000 ? K_NOP : K_STEP;
    u32 rd = (w >> 12) & 15, rn = (w >> 16) & 15;
    switch ((w >> 25) & 7) {
    case 0:
        if ((w & 0x0FFFFFF0) == 0x012FFF10) return K_BX;
        if ((w & 0x0FFFFFF0) == 0x012FFF30) return v5 ? K_BLX : K_STEP;
        if ((w & 0x0FFF0FF0) == 0x016F0F10) return v5 && rd != 15 && (w & 15) != 15 ? K_CLZ : K_STEP;
        if ((w & 0x0F900FF0) == 0x01000050 || (w & 0x0FF000F0) == 0x01200070 || (w & 0x0FBF0FFF) == 0x010F0000 ||
            (w & 0x0FB0FFF0) == 0x0120F000) return K_STEP;
        if ((w & 0x0F900090) == 0x01000080) {
            u32 op = (w >> 21) & 3;
            if (!v5 || op == 2 || (op == 1 && !(w & 0x20)) || rn == 15 || (w & 15) == 15 || ((w >> 8) & 15) == 15 || (op == 0 && rd == 15)) return K_STEP;
            return K_SMUL;
        }
        if ((w & 0x0FC000F0) == 0x90) return rn == 15 || (w & 15) == 15 || ((w >> 8) & 15) == 15 || ((w & (1u << 21)) && rd == 15) ? K_STEP : K_MUL;
        if ((w & 0x0F8000F0) == 0x00800090) return rn == 15 || rd == 15 || (w & 15) == 15 || ((w >> 8) & 15) == 15 ? K_STEP : K_MULL;
        if ((w & 0x0FB00FF0) == 0x01000090) return K_STEP;
        if ((w & 0x0E000090) == 0x90) {
            u32 sh = (w >> 5) & 3, l = (w >> 20) & 1;
            if (!sh || (!l && sh != 1) || (l && rd == 15) || (!(w & (1u << 22)) && (w & 15) == 15)) return K_STEP;
            return K_HALF;
        }
        if (((w >> 23) & 3) == 2 && !(w & (1u << 20))) return K_STEP;
        break;
    case 1:
        if ((w & 0x0FB0F000) == 0x0320F000 || (((w >> 23) & 3) == 2 && !(w & (1u << 20)))) return K_STEP;
        break;
    case 2: return K_SINGLE;
    case 3: return w & 0x10 ? K_STEP : K_SINGLE;
    case 4: return block_ok(arch, rn, w & 0xFFFF, (w >> 22) & 1, (w >> 21) & 1, (w >> 20) & 1) ? K_BLOCK : K_STEP;
    case 5: return K_B;
    default: return K_STEP;
    }
    if (rd == 15 && (w & (1u << 20))) return K_STEP;        /* an exception return, or a compare's old P form */
    return K_DP;
}

/* the flags an instruction reads and (always) replaces */
static void arm_flags(int arch, u32 w, u32 *use, u32 *set) {
    int k = arm_kind(arch, w);
    u32 cc = w >> 28, op = (w >> 21) & 15, s = (w >> 20) & 1;
    *use = 0; *set = 0;
    if (cc == 15) { if (k == K_B || k == K_STEP) *use = FALL; return; }
    switch (k) {
    case K_STEP: case K_BX: case K_BLX: case K_B: *use = FALL; return;
    case K_MUL: case K_MULL: if (s) *set = FN | FZ; break;
    case K_SINGLE:
        if ((w & 0x02000000) && (w & 0xFE0) == 0x60) *use = FC;
        if (s && ((w >> 12) & 15) == 15) *use = FALL;
        break;
    case K_BLOCK: if (s && (w & 0x8000)) *use = FALL; break;
    case K_DP: {
        int reg = !(w & (1u << 25)), byreg = reg && (w & 0x10);
        if (((w >> 12) & 15) == 15 && !(op >= 8 && op <= 11)) { *use = FALL; return; }
        if (op >= 5 && op <= 7) *use = FC;
        if (reg && !byreg && (w & 0xFE0) == 0x60) *use |= FC;       /* RRX */
        if (!s) break;
        if ((op >= 2 && op <= 7) || op == 10 || op == 11) *set = FALL;
        else {
            *set = FN | FZ;
            if (byreg) *use |= FC;                                  /* an amount of zero keeps C */
            else if (reg ? (w & 0xFE0) != 0 : (w & 0xF00) != 0) *set |= FC;
        }
        break;
    }
    }
    if (cc < 14) { *use |= cond_flags(cc); *set = 0; }
}

static u32 arm_regs(int k, u32 w) {
    u32 rn = 1u << ((w >> 16) & 15), rd = 1u << ((w >> 12) & 15), rs = 1u << ((w >> 8) & 15), rm = 1u << (w & 15), m = 0;
    switch (k) {
    case K_BX: m = rm; break;
    case K_BLX: m = rm | 1u << 14; break;
    case K_CLZ: m = rd | rm; break;
    case K_MUL: case K_MULL: case K_SMUL: m = rn | rs | rm | rd; break;
    case K_HALF: m = rn | rd | (w & (1u << 22) ? 0 : rm); break;
    case K_DP: m = rn | rd | (w & (1u << 25) ? 0 : rm | (w & 0x10 ? rs : 0)); break;
    case K_SINGLE: m = rn | rd | (w & (1u << 25) ? rm : 0); break;
    case K_BLOCK: m = rn | (w & 0xFFFF); break;
    case K_B: m = w & (1u << 24) ? 1u << 14 : 0; break;
    }
    return m & 0x7FFF;
}

static void arm_body(T *t, int k, u32 pc, u32 w) {
    u32 rn = (w >> 16) & 15, rd = (w >> 12) & 15, rs = (w >> 8) & 15, rm = w & 15, s = (w >> 20) & 1;
    switch (k) {
    case K_NOP: return;
    case K_BX: { int r = src(t, (int)rm, pc + 8, 0); mov(t, 0, r); leave_bx(t); return; }
    case K_BLX: { int r = src(t, (int)rm, pc + 8, 0); mov(t, 0, r); konst(t, def(t, 14), pc + 4); leave_bx(t); return; }
    case K_CLZ: { int m = get(t, (int)rm); rrr(t, 0x5AC01000, def(t, (int)rd), m, 0); return; }
    case K_MUL: {
        int m = get(t, (int)rm), x = get(t, (int)rs), a = w & (1u << 21) ? get(t, (int)rd) : ZR, d = def(t, (int)rn);
        rrr(t, 0x1B000000 | (u32)a << 10, d, m, x);
        if (s) logic_flags(t, d, -1, 0);
        return;
    }
    case K_MULL: {
        int m = get(t, (int)rm), x = get(t, (int)rs), acc = ZR;
        if (w & (1u << 21)) { int lo = get(t, (int)rd), hi = get(t, (int)rn); e(t, 0xAA000000 | (u32)hi << 16 | 32u << 10 | (u32)lo << 5 | 9); acc = 9; }
        rrr(t, (w & (1u << 22) ? 0x9B200000 : 0x9BA00000) | (u32)acc << 10, 10, m, x);
        int lo = def(t, (int)rd); mov(t, lo, 10);
        int hi = def(t, (int)rn); e(t, 0xD360FC00 | 10u << 5 | (u32)hi);     /* lsr x, x10, #32 */
        if (s) logic_flags(t, 10, -1, 1);
        return;
    }
    case K_SMUL: {
        u32 op = (w >> 21) & 3;
        int m = get(t, (int)rm), x = get(t, (int)rs);
        if (w & 0x40) asr_i(t, 10, x, 16); else e(t, 0x13003C00 | (u32)x << 5 | 10);
        if (op == 1) {          /* SMULWy */
            rrr(t, 0x9B200000 | 31u << 10, 9, m, 10);
            e(t, 0x9350FC00 | 9u << 5 | (u32)def(t, (int)rn));      /* asr x, x9, #16 */
            mov(t, 9, def(t, (int)rn)); rrr(t, 0x2A000000, def(t, (int)rn), ZR, 9);     /* clear the high half */
            return;
        }
        if (w & 0x20) asr_i(t, 9, m, 16); else e(t, 0x13003C00 | (u32)m << 5 | 9);
        if (op == 3) { rrr(t, 0x1B000000 | 31u << 10, def(t, (int)rn), 9, 10); return; }
        int a = get(t, (int)rd);                                    /* SMLAxy: Q when the sum overflows */
        e(t, 0x93407C00 | (u32)a << 5 | 11);                        /* sxtw x11, a */
        rrr(t, 0x9B200000 | 11u << 10, 10, 9, 10);
        e(t, 0x93407C00 | 10u << 5 | 11);
        rrr(t, 0xCA000000, 11, 11, 10);
        u32 h = hole(t, 0xB400000B);
        konst(t, 9, 1); strw(t, 9, 19, OFF(fq));
        land(t, h);
        mov(t, def(t, (int)rn), 10);
        return;
    }
    case K_HALF: case K_SINGLE: {
        int half = k == K_HALF, up = (w >> 23) & 1, pre = (w >> 24) & 1, wb = (!pre || ((w >> 21) & 1)) && rn != 15;
        int base = src(t, (int)rn, pc + 8, 1), ea = 1;
        int isreg = half ? !(w & (1u << 22)) : (w >> 25) & 1;
        u32 imm = half ? ((w >> 4) & 0xF0) | (w & 15) : w & 0xFFF;
        int wbreg = !pre && wb ? 8 : 1;             /* where base + offset goes */
        if (!isreg) { if (!up) imm = 0u - imm; if (pre || wb) { ea = wbreg; add_i(t, ea, base, imm, 9); } }
        else {
            int sc;
            int m = src(t, (int)rm, pc + 8, 11);
            Op2 o = half ? (Op2){0, 0, m, 0, 0} : shifted(t, (w >> 5) & 3, (w >> 7) & 31, m, 0, &sc);
            ea = wbreg;
            if (o.imm || (o.amt && o.sh == 3)) { int b = op2_reg(t, o, 12); rrr(t, up ? 0x0B000000 : 0x4B000000, ea, base, b); }
            else rrr(t, (up ? 0x0B000000u : 0x4B000000u) | (u32)o.sh << 22 | o.amt << 10, ea, base, o.r);
        }
        if (pre && wb) mov(t, 8, 1);
        if (!pre) mov(t, 1, base);
        if (s) {
            int id = half ? (((w >> 5) & 3) == 1 ? H_LDRH : ((w >> 5) & 3) == 2 ? H_RD8 : H_LDRSH) : (w & (1u << 22) ? H_RD8 : H_LDR32);
            mem(t, id);
            if (wb) mov(t, def(t, (int)rn), 8);
            if (rd == 15) { leave_ldpc(t, 0); return; }
            int d = def(t, (int)rd);
            if (half && ((w >> 5) & 3) == 2) e(t, 0x13001C00 | (u32)d); else mov(t, d, 0);
        } else {
            int v = src(t, (int)rd, pc + 12, 2);
            mov(t, 2, v);
            mem(t, half ? H_WR16 : w & (1u << 22) ? H_WR8 : H_WR32);
            if (wb) mov(t, def(t, (int)rn), 8);
        }
        return;
    }
    case K_BLOCK: block(t, rn, w & 0xFFFF, (w >> 24) & 1, (w >> 23) & 1, (w >> 21) & 1, (int)s, pc + 12, 0); return;
    case K_DP: {
        u32 op = (w >> 21) & 15, pcv = pc + 8;
        int sc = -1, logic = !((op >= 2 && op <= 7) || op == 10 || op == 11), want = s && logic && (t->live & FC);
        int wr_pc = rd == 15 && !(op >= 8 && op <= 11);
        Op2 o;
        if (w & (1u << 25)) {
            u32 rot = ((w >> 8) & 15) * 2;
            o = (Op2){1, ror32(w & 0xFF, rot), 0, 0, 0};
            if (rot) sc = (int)(o.v >> 31);
        } else if (w & 0x10) {
            int v = src(t, (int)rm, pc + 12, 11), by = src(t, (int)rs, pc + 12, 10);
            shift_reg(t, (w >> 5) & 3, v, by);
            o = (Op2){0, 0, 12, 0, 0};
            pcv = pc + 12;
        } else {
            o = shifted(t, (w >> 5) & 3, (w >> 7) & 31, src(t, (int)rm, pc + 8, 11), want, &sc);
        }
        int a = op == 13 || op == 15 ? ZR : src(t, (int)rn, pcv, 3);
        alu(t, op, wr_pc ? -1 : (int)rd, a, o, (int)s, sc);
        if (wr_pc) { and_i(t, 0, 0, 0xFFFFFFFC); leave_dyn(t); }
        return;
    }
    }
}

/* returns 1 when the block goes on after it */
static int arm_insn(T *t, u32 pc, const Ins *in) {
    u32 w = in->w, cc = w >> 28;
    int k = arm_kind(t->arch, w);
    if (k == K_DP && !(w & (1u << 25)) && (w & 0x10) && (w & (1u << 20)) && (t->live & FC)) {
        u32 op = (w >> 21) & 15;            /* the carry out of a shift by a register */
        if (!((op >= 2 && op <= 7) || op == 10 || op == 11)) k = K_STEP;
    }
    u32 regs = arm_regs(k, w);
    if (cc < 14 && __builtin_popcount(regs) > 11) k = K_STEP;
    if (k == K_STEP) {
        int more = in->flow == FLOW_SEQ || in->flow == FLOW_SPLIT || (in->cond && in->flow != FLOW_STOP);
        step(t, pc, w, more);
        return more;
    }
    t->out->n_native++;
    if (k == K_NOP) return 1;
    if (cc == 15) {                         /* BLX to Thumb */
        konst(t, def(t, 14), pc + 4); set_t(t, 1); leave_to(t, in->target);
        return 0;
    }
    int leaves = in->flow != FLOW_SEQ;
    if (cc == 14) {
        if (k == K_B) {
            if (in->flow == FLOW_CALL) { konst(t, def(t, 14), pc + 4); leave_to(t, in->target); }
            else { write_back(t); branch(t, in->target, 0); }
            return 0;
        }
        arm_body(t, k, pc, w);
        return !leaves;
    }
    /* conditional: whatever the body uses is loaded first, so both ways out agree on what is cached */
    if (k == K_B) write_back(t);
    for (int r = 0; r < 15; r++) if (regs >> r & 1) get(t, r);
    need_flags(t, cond_flags(cc));
    spill_flags(t, FALL);
    u32 skip = hole(t, 0x54000000 | (cc ^ 1));
    Cache saved = t->k;
    u32 hf = t->hf;
    t->in_cond = 1;
    if (k == K_B) {
        if (in->flow == FLOW_CALL) { konst(t, def(t, 14), pc + 4); leave_to(t, in->target); }
        else branch(t, in->target, 0);
    } else {
        arm_body(t, k, pc, w);
    }
    if (leaves) { t->k = saved; t->hf = hf; t->df = 0; }
    else { if (t->df || t->hf != hf) { spill_flags(t, FALL); t->hf = 0; } }
    t->in_cond = 0;
    land(t, skip);
    return 1;
}

/* ---- Thumb ---- */
static void thumb_flags(u32 hw, u32 *use, u32 *set) {
    *use = 0; *set = 0;
    switch (hw >> 13) {
    case 0: *set = ((hw >> 11) & 3) == 3 ? FALL : FN | FZ | ((hw >> 6) & 63 ? FC : 0); return;      /* LSL #0 keeps C */
    case 1: *set = ((hw >> 11) & 3) ? FALL : FN | FZ; return;
    case 2:
        if ((hw >> 10) == 0x10) {
            u32 o = (hw >> 6) & 15;
            *set = o == 5 || o == 6 || (o >= 9 && o <= 11) ? FALL : FN | FZ;
            if ((o >= 2 && o <= 7)) *use = FC;
        } else if ((hw >> 10) == 0x11) {
            u32 o = (hw >> 8) & 3, rd = (hw & 7) | ((hw >> 4) & 8);
            if (o == 1) *set = FALL; else if (o == 3 || rd == 15) *use = FALL;
        }
        return;
    case 5: if ((hw >> 8) != 0xB0 && (hw & 0x1000)) { if ((hw & 0x900) == 0x900 || ((hw >> 9) & 3) != 2) *use = FALL; } return;
    case 6: if (hw & 0x1000) *use = FALL; else if (!(hw & 0xFF)) *use = FALL; return;
    case 7: *use = FALL; return;
    default: return;
    }
}

static int thumb_insn(T *t, u32 pc, const Ins *in) {
    u32 hw = in->w, pcv = pc + 4;
    int lo = (int)(hw & 7), m3 = (int)((hw >> 3) & 7), n3 = (int)((hw >> 6) & 7), r8 = (int)((hw >> 8) & 7), sc;
    int more = in->flow == FLOW_SEQ || in->flow == FLOW_SPLIT;
#define STEP() do { step(t, pc, hw, more); return more; } while (0)
#define LOAD(id, d) do { mem(t, id); mov(t, def(t, d), 0); } while (0)
#define STORE(id, r) do { mov(t, 2, get(t, r)); mem(t, id); } while (0)
    t->out->n_native++;
    switch (hw >> 13) {
    case 0:
        if (((hw >> 11) & 3) != 3) {
            Op2 o = shifted(t, (hw >> 11) & 3, (hw >> 6) & 31, get(t, m3), (t->live & FC) != 0, &sc);
            alu(t, 13, lo, ZR, o, 1, sc);
        } else {
            int a = get(t, m3);
            Op2 o = hw & 0x400 ? (Op2){1, (u32)n3, 0, 0, 0} : (Op2){0, 0, get(t, n3), 0, 0};
            alu(t, hw & 0x200 ? 2 : 4, lo, a, o, 1, -1);
        }
        return 1;
    case 1: {
        Op2 o = {1, hw & 0xFF, 0, 0, 0};
        static const u8 ops[4] = {13, 10, 4, 2};
        u32 op = ops[(hw >> 11) & 3];
        alu(t, op, r8, op == 13 ? ZR : get(t, r8), o, 1, -1);
        return 1;
    }
    case 2:
        if ((hw >> 10) == 0x10) {
            u32 o4 = (hw >> 6) & 15;
            if (o4 == 2 || o4 == 3 || o4 == 4 || o4 == 7) {
                if (t->live & FC) { t->out->n_native--; STEP(); }
                shift_reg(t, o4 == 7 ? 3 : o4 - 2, get(t, lo), get(t, m3));
                mov(t, def(t, lo), 12);
                logic_flags(t, get(t, lo), -1, 0);
                return 1;
            }
            if (o4 == 13) {
                int a = get(t, lo), b = get(t, m3), d = def(t, lo);
                rrr(t, 0x1B000000 | 31u << 10, d, a, b);
                logic_flags(t, d, -1, 0);
                return 1;
            }
            static const u8 ops[16] = {0, 1, 0, 0, 0, 5, 6, 0, 8, 3, 10, 11, 12, 0, 14, 15};
            u32 op = ops[o4];
            int b = get(t, m3);
            if (o4 == 9) alu(t, 3, lo, b, (Op2){1, 0, 0, 0, 0}, 1, -1);
            else alu(t, op, lo, op == 15 ? ZR : get(t, lo), (Op2){0, 0, b, 0, 0}, 1, -1);
            return 1;
        }
        if ((hw >> 10) == 0x11) {
            u32 o2 = (hw >> 8) & 3;
            int rs = (int)((hw >> 3) & 15), rd = (int)((hw & 7) | ((hw >> 4) & 8));
            if (o2 == 3) {
                if (hw & 0x80) {
                    if (t->arch < 5) { t->out->n_native--; STEP(); }
                    int r = src(t, rs, pcv, 0); mov(t, 0, r); konst(t, def(t, 14), (pc + 2) | 1); leave_bx(t);
                } else if (rs == 15) {
                    set_t(t, 0); leave_to(t, (pc + 4) & ~3u);
                } else { mov(t, 0, get(t, rs)); leave_bx(t); }
                return 0;
            }
            int b = src(t, rs, pcv, 11);
            if (o2 == 1) { alu(t, 10, 0, src(t, rd, pcv, 3), (Op2){0, 0, b, 0, 0}, 1, -1); return 1; }
            if (rd == 15) {
                if (o2 == 0) { int a = src(t, 15, pcv, 3); rrr(t, 0x0B000000, 0, a, b); } else mov(t, 0, b);
                and_i(t, 0, 0, 0xFFFFFFFE); leave_dyn(t);
                return 0;
            }
            if (o2 == 0) { int a = get(t, rd); rrr(t, 0x0B000000, def(t, rd), a, b); } else mov(t, def(t, rd), b);
            return 1;
        }
        if ((hw >> 11) == 9) { konst(t, 1, (pcv & ~3u) + (hw & 0xFF) * 4); LOAD(H_RD32, r8); return 1; }
        {
            int a = get(t, m3), b = get(t, n3);
            rrr(t, 0x0B000000, 1, a, b);
            static const u8 id[8] = {H_WR32, H_WR8, H_LDR32, H_RD8, H_WR16, H_RD8, H_LDRH, H_LDRSH};
            u32 o3 = ((hw >> 10) & 3) | ((hw >> 7) & 4);
            if (o3 == 0 || o3 == 1 || o3 == 4) STORE(id[o3], lo);
            else if (o3 == 5) { mem(t, H_RD8); e(t, 0x13001C00 | (u32)def(t, lo)); }
            else LOAD(id[o3], lo);
        }
        return 1;
    case 3: {
        u32 b = (hw >> 12) & 1, off = ((hw >> 6) & 31) << (b ? 0 : 2);
        add_i(t, 1, get(t, m3), off, 9);
        if (hw & 0x800) LOAD(b ? H_RD8 : H_LDR32, lo); else STORE(b ? H_WR8 : H_WR32, lo);
        return 1;
    }
    case 4:
        if (!(hw & 0x1000)) {
            add_i(t, 1, get(t, m3), ((hw >> 6) & 31) * 2, 9);
            if (hw & 0x800) LOAD(H_LDRH, lo); else STORE(H_WR16, lo);
        } else {
            add_i(t, 1, get(t, 13), (hw & 0xFF) * 4, 9);
            if (hw & 0x800) LOAD(H_LDR32, r8); else STORE(H_WR32, r8);
        }
        return 1;
    case 5:
        if (!(hw & 0x1000)) {
            u32 imm = (hw & 0xFF) * 4;
            if (hw & 0x800) { int a = get(t, 13); add_i(t, def(t, r8), a, imm, 9); } else konst(t, def(t, r8), (pcv & ~3u) + imm);
            return 1;
        }
        if ((hw >> 8) == 0xB0) { u32 imm = (hw & 0x7F) * 4; int d = get(t, 13); def(t, 13); add_i(t, d, d, hw & 0x80 ? 0u - imm : imm, 9); return 1; }
        if (((hw >> 9) & 3) == 2) {
            u32 l = (hw >> 11) & 1, list = hw & 0xFF;
            if (hw & 0x100) list |= l ? 1u << 15 : 1u << 14;
            if (block_ok(t->arch, 13, list, 0, 1, (int)l)) { block(t, 13, list, !l, (int)l, 1, (int)l, 0, 1); return more; }
        }
        t->out->n_native--;
        STEP();
    case 6:
        if (!(hw & 0x1000)) {
            u32 l = (hw >> 11) & 1;
            if (block_ok(t->arch, (u32)r8, hw & 0xFF, 0, 1, (int)l)) { block(t, (u32)r8, hw & 0xFF, 0, 1, 1, (int)l, pc + 6, 1); return more; }
        } else if (in->flow == FLOW_JUMP) {
            u32 cc = (hw >> 8) & 15;
            write_back(t);
            need_flags(t, cond_flags(cc));
            u32 skip = hole(t, 0x54000000 | (cc ^ 1));
            branch(t, in->target, 1);
            land(t, skip);
            return 1;
        }
        t->out->n_native--;
        STEP();
    default:
        if (in->flow == FLOW_JUMP) { write_back(t); branch(t, in->target, 1); return 0; }
        if (in->pair) {
            konst(t, def(t, 14), (pc + 4) | 1);
            if (!in->target_t) set_t(t, 0);
            leave_to(t, in->target);
            return 0;
        }
        t->out->n_native--;
        step(t, pc, hw, more);
        return more;
    }
#undef STEP
#undef LOAD
#undef STORE
}

/* ---- blocks ---- */
#define MAX_BLOCK 160

static void one_block(T *t, int si, u32 label, int th) {
    Seg *s = t->s;
    Ins in[MAX_BLOCK];
    u32 live[MAX_BLOCK], a = s->addr + 2 * label, pc = a;
    int n = 0, ends = 0;
    u8 lab = th ? M_LABEL_T : M_LABEL_A;
    while (n < MAX_BLOCK) {
        if (n && (s->mark[(a - s->addr) / 2] & lab)) break;
        if (!decode_flow(s, t->arch, a, th, &in[n])) break;
        a += (u32)in[n].len;
        n++;
        Ins *l = &in[n - 1];
        if (l->flow == FLOW_STOP || l->flow == FLOW_CALL || l->flow == FLOW_ICALL || l->flow == FLOW_SPLIT ||
            (!l->cond && (l->flow == FLOW_JUMP || l->flow == FLOW_RET))) { ends = 1; break; }
        if (a - s->addr + (th ? 2 : 4) > s->len) break;
    }
    if (!n) return;
    /* a long block, or one that runs into a label: go on with a block of its own */
    if (n == MAX_BLOCK && !ends && (a - s->addr) < s->len) s->mark[(a - s->addr) / 2] |= lab;
    u32 lv = FALL;
    for (int i = n - 1; i >= 0; i--) {
        u32 use, set;
        if (th) thumb_flags(in[i].w, &use, &set); else arm_flags(t->arch, in[i].w, &use, &set);
        live[i] = lv;
        lv = (lv & ~set) | use;
    }
    /* the entry stub */
    Entry en = {pc | (u32)th, here(t) * 4, si};
    buf_put(&t->out->entries, &en, sizeof en);
    e(t, 0x10000000 | 2u << 5 | 17);            /* adr x17, #8 */
    jump_to(t, 0x14000000, t->prologue);
    t->blk[th][label] = here(t);
    t->out->n_blocks++;
    cache_reset(t); t->hf = t->df = 0;
    ldrw(t, 9, 19, OFF(budget)); e(t, 0x51000000 | (u32)n << 10 | 9u << 5 | 9); strw(t, 9, 19, OFF(budget));
    a = pc;
    int more = 1;
    for (int i = 0; i < n; i++) {
        t->pin = 0;
        t->live = live[i];
        more = th ? thumb_insn(t, a, &in[i]) : arm_insn(t, a, &in[i]);
        a += (u32)in[i].len;
    }
    if (more) {         /* runs on into the next block */
        write_back(t);
        int l = label_at(t, a, th);
        if (l >= 0) to_block(t, (u32)l);
        else { konst(t, 0, a); jump_to(t, 0x14000000, t->epilogue); }
    }
}

void a64_translate(Rom *r, int cpu, Code *out) {
    T *t = xcalloc(1, sizeof *t);
    memset(out, 0, sizeof *out);
    t->out = out; t->arch = cpu == 9 ? 5 : 4;
    emit_shared(t);
    for (int i = 0; i < r->nseg; i++) {
        Seg *s = &r->seg[i];
        if (s->cpu != cpu) continue;
        t->s = s;
        t->nfix = 0;
        u32 nh = s->len / 2;
        for (int th = 0; th < 2; th++) t->blk[th] = xcalloc(nh + 1, 4);
        for (int th = 0; th < 2; th++) {
            size_t first = t->nfix;
            for (u32 l = 0; l < nh; l++) if (s->mark[l] & (th ? M_LABEL_T : M_LABEL_A)) one_block(t, i, l, th);
            for (size_t f = first; f < t->nfix; f++) {
                u32 to = t->blk[th][t->fix[f].label], from = t->fix[f].at;
                if (!to) { fprintf(stderr, "a64: %s: branch to %08x, which has no block\n", s->name, s->addr + 2 * t->fix[f].label); abort(); }
                *at(t, from) = 0x14000000 | ((to - from) & 0x3FFFFFF);
            }
        }
        for (int th = 0; th < 2; th++) { free(t->blk[th]); t->blk[th] = 0; }
    }
    free(t->fix);
    free(t);
}
