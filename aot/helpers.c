/* What generated code calls. All take (Cpu *, address[, value]); see a64.c for the glue. */
#include "aot.h"

static u32 h_rd8(Cpu *c, u32 a) { return rd8(c, a); }
static u32 h_rd16(Cpu *c, u32 a) { return rd16(c, a); }
static u32 h_rd32(Cpu *c, u32 a) { return rd32(c, a); }
static u32 h_ldr32(Cpu *c, u32 a) { return ldr32(c, a); }
static u32 h_ldrh(Cpu *c, u32 a) { return ldrh(c, a); }
static u32 h_ldrsh(Cpu *c, u32 a) { return ldrsh(c, a); }
static void h_wr8(Cpu *c, u32 a, u32 v) { wr8(c, a, v); }
static void h_wr16(Cpu *c, u32 a, u32 v) { wr16(c, a, v); }
static void h_wr32(Cpu *c, u32 a, u32 v) { wr32(c, a, v); }

const void *const aot_helpers[H_COUNT] = {
    [H_RD8] = (const void *)h_rd8, [H_RD16] = (const void *)h_rd16, [H_RD32] = (const void *)h_rd32,
    [H_LDR32] = (const void *)h_ldr32, [H_LDRH] = (const void *)h_ldrh, [H_LDRSH] = (const void *)h_ldrsh,
    [H_WR8] = (const void *)h_wr8, [H_WR16] = (const void *)h_wr16, [H_WR32] = (const void *)h_wr32,
    [H_STEP] = (const void *)dsr_step,
};
