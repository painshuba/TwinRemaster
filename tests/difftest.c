/* Random code, compiled (and run in the simulator) against interpreted: registers, flags, mode,
 * memory, the order of slow accesses and the address left for must be equal.
 *     difftest [cases] [seed] [dump] */
#include <stdio.h>
#include <stdlib.h>
#include "a64sim.h"

#define BASE 0x02000000u
#define DATA 0x02010000u
#define DLEN 0x4000u
static u8 ram[2][DLEN];
static Cpu *cpu[2];
static u64 slow_log[2]; static u32 slow_n[2];
static u64 rs;
static u32 rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (u32)(rs * 0x2545F4914F6CDD1Dull >> 32); }
static u32 below(u32 n) { return rnd() % n; }
static void note(Cpu *c, u32 a, u32 v, u32 k) { int i = c == cpu[1]; slow_log[i] = (slow_log[i] ^ a ^ ((u64)v << 32) ^ k) * 0x100000001B3ull; slow_n[i]++; }
static u32 rslow(Cpu *c, u32 a, int size) { u32 v = (a * 2654435761u ^ 0x9E3779B9u) >> (size == 4 ? 0 : 32 - 8 * size); note(c, a, 0, (u32)size); return v; }
static void wslow(Cpu *c, u32 a, u32 v, int size) { note(c, a, v, 8 + (u32)size); }

static u32 reg(void) { return below(12) ? below(15) : 15; }
static u32 low(void) { return below(8); }
static u32 basereg(void) { return 8 + below(5); }       /* r8-r12 hold data addresses at the start */

static u32 gen_arm(int arch, int i, int n) {
    u32 cc = below(3) ? 14 : below(14), w;
    switch (below(16)) {
    case 0: case 1: case 2: case 3: w = below(16) << 21 | below(2) << 20 | reg() << 16 | reg() << 12 | below(0x1000) | (below(2) ? 1u << 25 : 0); if (!(w >> 25 & 1) && (w & 0x90) == 0x90) w &= ~0x80u; break;
    case 4: w = 0x90 | below(4) << 20 | below(15) << 16 | below(15) << 12 | below(15) << 8 | below(15); break;
    case 5: w = 0x00800090 | below(8) << 20 | below(15) << 16 | below(15) << 12 | below(15) << 8 | below(15); break;
    case 6: w = 0x01000080 | below(4) << 21 | below(4) << 5 | below(15) << 16 | below(15) << 12 | below(15) << 8 | below(15); break;
    case 7: case 8: case 9: w = 0x04000000 | below(32) << 20 | basereg() << 16 | reg() << 12 | (below(4) ? below(0x100) : below(0x1000)); if (!below(6)) w |= 0x02000000, w &= ~0x10u; break;
    case 10: case 11: w = 0x90 | (1 + below(3)) << 5 | below(32) << 20 | basereg() << 16 | reg() << 12 | below(8) << 8 | below(16); break;
    case 12: case 13: w = 0x08000000 | below(32) << 20 | (below(5) ? basereg() : below(16)) << 16 | (below(2) ? rnd() & 0xFFFF : 1u << below(16) | 1u << below(16)); if (below(8)) w &= ~(1u << 22); break;
    case 14: w = below(3) ? 0x0A000000 : 0x012FFF10 | below(2) << 5 | below(15);
        if ((w >> 25 & 7) == 5) w = 0x0A000000 | (below(8) ? 0 : 1u << 24) | (below((u32)(n - i)) & 0xFFFFFF);
        break;
    default: { static const u32 m[8] = {0x016F0F10, 0x01000050, 0x01200050, 0x01400050, 0x01600050, 0x010F0000, 0x01000090, 0x0128F000};
        w = m[below(8)]; if (w == 0x010F0000) w |= below(15) << 12; else if (w == 0x0128F000) w |= below(15); else w |= below(15) << 12 | below(15) | ((w & 0xF0000) ? 0 : below(15) << 16); } break;
    }
    (void)arch;
    return cc << 28 | (w & 0x0FFFFFFF);
}
static u32 gen_thumb(int i, int n) {
    switch (below(14)) {
    case 0: return below(3) << 11 | below(32) << 6 | low() << 3 | low();
    case 1: return 0x1800 | below(0x800);
    case 2: return 0x2000 | below(0x2000);
    case 3: case 4: return 0x4000 | below(0x400);
    case 5: { u32 w = 0x4400 | below(0x300) ; return w; }
    case 6: return 0x4800 | low() << 8 | below(16);
    case 7: return 0x5000 | below(0x1000);
    case 8: return 0x6000 | below(0x2000);
    case 9: return 0x8000 | below(0x2000);
    case 10: return below(2) ? 0xA000 | below(0x1000) : 0xB000 | below(256);
    case 11: return 0xB400 | below(2) << 11 | below(0x200);
    case 12: return 0xC000 | below(0x1000);
    default: return below(4) ? 0xD000 | below(14) << 8 | below((u32)(n - i)) : below(4) ? 0xE000 | below((u32)(n - i)) : 0x4700 | below(15) << 3;
    }
}

int main(int argc, char **argv) {
    u32 cases = argc > 1 ? (u32)atoi(argv[1]) : 20000; u64 seed = argc > 2 ? (u64)atoll(argv[2]) : 1, nat = 0, stp = 0, ran = 0;
    FILE *dump = argc > 3 ? fopen(argv[3], "wb") : 0;       /* the code, for check_encoding.py */
    for (int i = 0; i < 2; i++) cpu[i] = calloc(1, sizeof(Cpu));
    for (u32 k = 0; k < cases; k++) {
        rs = (seed << 32 | k) * 0x9E3779B97F4A7C15ull | 1; for (int i = 0; i < 4; i++) rnd();
        int arch = below(4) ? 5 : 4, th = (int)below(2), n = 1 + (int)below(20);
        u8 code[256]; u32 len = 0;
        for (int i = 0; i < n; i++) {
            Seg one = {0}; Ins in; u8 b[8] = {0};
            one.addr = BASE + len; one.len = 4; one.data = b;
            for (;;) {
                u32 w = th ? gen_thumb(i, n) : gen_arm(arch, i, n);
                memcpy(b, &w, 4); one.len = th ? 2 : 4;
                if (!decode_flow(&one, arch, one.addr, th, &in) || in.flow == FLOW_STOP) continue;
                if (th ? (w >> 8) == 0xDF : ((w >> 25) & 7) == 7 && (w >> 28) != 15) continue;
                break;
            }
            memcpy(code + len, b, one.len); len += one.len;
        }
        u32 tail = th ? 0xE000 | 100 : 0xEA000100u;             /* out of the segment */
        memcpy(code + len, &tail, th ? 2 : 4); len += th ? 2 : 4;
        Seg s = {0}; s.cpu = arch == 5 ? 9 : 7; s.addr = BASE; s.len = len; s.data = calloc(len + 4, 1); memcpy(s.data, code, len); s.mark = calloc(len / 2 + 2, 1);
        Rom r = {0}; r.seg = &s; r.nseg = 1; r.entry9 = r.entry7 = th ? 0 : BASE;
        Extra ex = {BASE, th};
        discover(&r, s.cpu, &ex, 1);
        Code c; a64_translate(&r, s.cpu, &c);
        nat += c.n_native; stp += c.n_step;
        /* one random machine state, twice */
        u8 page0[DLEN]; for (u32 i = 0; i < DLEN; i++) page0[i] = (u8)rnd();
        u32 regs[15], fl[5], mode = below(3) ? MODE_SYS : MODE_IRQ;
        for (int i = 0; i < 15; i++) regs[i] = below(3) ? rnd() : below(2) ? below(40) : 0u - below(3);
        for (int i = 0; i < 15; i++) if (i >= 8 || below(2)) regs[i] = below(12) ? DATA + below(DLEN) : rnd();
        if (below(4)) for (int i = 8; i < 15; i++) regs[i] &= ~3u;
        for (int i = 0; i < 5; i++) fl[i] = below(2);
        u32 at[2], got[2][24]; int endless = 0;
        for (int i = 0; i < 2; i++) {
            Cpu *q = cpu[i];
            memcpy(ram[i], page0, DLEN);
            q->arch = (u32)arch; q->read_slow = rslow; q->write_slow = wslow; q->aot = aot_helpers; q->mode = mode; q->irq_off = q->fiq_off = 0; q->stop = q->halted = 0; q->spsr = 0x5000001F;
            for (int b = 0; b < 8; b++) { q->bank_r13[b] = 0x100u * (u32)b; q->bank_r14[b] = 0x101u * (u32)b; q->bank_spsr[b] = 0x1F; }
            memcpy(q->r, regs, sizeof regs); q->fn = fl[0]; q->fz = fl[1]; q->fc = fl[2]; q->fv = fl[3]; q->fq = fl[4]; q->t = (u32)th; q->budget = 1000;
            for (u32 p = 0; p < 4; p++) { q->rp[(DATA >> 12) + p] = p == 2 ? 0 : ram[i] + p * 0x1000; q->wp[(DATA >> 12) + p] = p == 2 ? 0 : ram[i] + p * 0x1000; q->wp8[(DATA >> 12) + p] = p >= 1 ? 0 : ram[i] + p * 0x1000; }
            slow_log[i] = 0; slow_n[i] = 0;
            u32 pc = BASE;
            /* code may be read by the program (literals): both read it from the segment, slowly or not */
            q->rp[BASE >> 12] = 0;
            if (i == 0) {
                for (int fuel = 0; fuel < 2000; fuel++) {
                    if ((int)q->t != th || pc < BASE || pc >= BASE + len) break;
                    u32 w = 0; memcpy(&w, s.data + (pc - BASE), th ? 2 : 4);
                    pc = (u32)dsr_step(q, pc, w); ran++;
                }
            } else {
                Entry *en = (Entry *)(void *)c.entries.p; u32 ne = (u32)(c.entries.n / sizeof *en);
                for (int fuel = 0; fuel < 2000; fuel++) {
                    if ((int)q->t != th || pc < BASE || pc >= BASE + len) break;
                    u32 j = 0; while (j < ne && en[j].key != (pc | (u32)th)) j++;
                    if (j < ne) pc = sim_call(q, pc, c.code.p + en[j].off);
                    else { u32 w = 0; memcpy(&w, s.data + (pc - BASE), th ? 2 : 4); pc = (u32)dsr_step(q, pc, w); }    /* jumped to the middle of a block */
                }
            }
            if ((int)q->t == th && pc >= BASE && pc < BASE + len) endless = 1;      /* it jumped into itself and never left: nothing to compare */
            at[i] = pc;
            memcpy(got[i], q->r, 60);
            u32 f[8] = {q->fn, q->fz, q->fc, q->fv, q->fq, q->t, q->mode, slow_n[i]};
            memcpy(got[i] + 15, f, 32);
        }
        if (!endless && (at[0] != at[1] || memcmp(got[0], got[1], 23 * 4) || memcmp(ram[0], ram[1], DLEN) || slow_log[0] != slow_log[1])) {
            printf("FAILED: case %u seed %llu, ARMv%d %s\n", k, (unsigned long long)seed, arch, th ? "Thumb" : "ARM");
            for (u32 i = 0; i < len; i += th ? 2 : 4) { u32 w = 0; memcpy(&w, code + i, th ? 2 : 4); printf("  %08x: %0*x\n", BASE + i, th ? 4 : 8, w); }
            static const char *nm[] = {"r0","r1","r2","r3","r4","r5","r6","r7","r8","r9","r10","r11","r12","r13","r14","N","Z","C","V","Q","T","mode","slow accesses"};
            for (int i = 0; i < 23; i++) if (got[0][i] != got[1][i]) printf("  %s: interpreted %08x, compiled %08x (started as %08x)\n", nm[i], got[0][i], got[1][i], i < 15 ? regs[i] : i < 20 ? fl[i - 15] : 0);
            printf("  next: interpreted %08x, compiled %08x; memory %s\n", at[0], at[1], memcmp(ram[0], ram[1], DLEN) ? "differs" : "equal");
            FILE *f = fopen("build/fail.bin", "wb"); fwrite(c.code.p, 1, c.code.n, f); fclose(f);
            return 1;
        }
        if (dump) fwrite(c.code.p, 1, c.code.n, dump);
        buf_free(&c.code); buf_free(&c.entries); free(s.data); free(s.mark);
    }
    if (dump) fclose(dump);
    printf("ok: %u random snippets (seed %llu), %llu instructions compared, %.1f%% translated natively\n", cases, (unsigned long long)seed, (unsigned long long)ran, 100.0 * (double)nat / (double)(nat + stp));
    return 0;
}
