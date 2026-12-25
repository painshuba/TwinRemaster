/* TwinNative: ahead-of-time compiler from DS code (ARMv5TE / ARMv4T) to ARM64 machine code.
 *
 *   rom.c       the ROM: header, compressed ARM9 image, autoload segments, overlays
 *   discover.c  finds the code by walking it from the entry points
 *   a64.c       translates it to ARM64
 *   pack.c      writes the result to a pack file, and loads one back as executable memory
 *   helpers.c   the C functions the generated code calls
 *
 * Plain C11, no dependencies: it runs on the handheld itself. */
#ifndef AOT_H
#define AOT_H
#include <stddef.h>
#include "../runtime/dsr.h"

/* ---- growable arrays ---- */
typedef struct { u8 *p; size_t n, cap; } Buf;
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void buf_put(Buf *b, const void *d, size_t n);
void buf_free(Buf *b);

/* ---- rom.c ---- */
enum { SEG_STATIC, SEG_AUTOLOAD, SEG_STUB, SEG_OVERLAY };

typedef struct {
    char name[32];
    int cpu;            /* 9 or 7 */
    int kind;
    u32 addr, len;
    u8 *data;           /* owned */
    int shared;         /* other segments use some of its addresses: check memory before running */
    u8 *mark;           /* one byte per halfword, discover.c */
} Seg;

typedef struct {
    const u8 *d; u32 len;
    char title[13], code[5];
    u32 entry9, entry7, ram9, ram7;
    u8 *arm9_stored; u32 arm9_stored_len;       /* what the machine boots: as the cartridge has it */
    Seg *seg; int nseg;
    char err[160];
} Rom;

int rom_parse(Rom *r, const u8 *data, u32 len);     /* 0, or -1 with err set */
void rom_free(Rom *r);
u8 *blz_decompress(const u8 *in, u32 n, u32 *out_len);

/* ---- discover.c ---- */
enum { FLOW_SEQ, FLOW_JUMP, FLOW_CALL, FLOW_RET, FLOW_ICALL, FLOW_SPLIT, FLOW_STOP };

typedef struct {
    u32 w, w2;          /* the instruction; w2: the second half of a Thumb BL pair */
    int len;            /* bytes */
    int flow, cond;     /* cond: it may not happen (the next instruction can follow) */
    u32 target; int target_t, has_target;
    int pair;           /* Thumb BL/BLX pair */
} Ins;

enum { M_VISIT_A = 1, M_VISIT_T = 2, M_LABEL_A = 4, M_LABEL_T = 8, M_SURE = 16 };

int decode_flow(const Seg *s, int arch, u32 pc, int thumb, Ins *in);    /* 0: outside the segment */
typedef struct { u32 addr; int thumb; } Extra;
void discover(Rom *r, int cpu, const Extra *extra, int nextra);

/* ---- a64.c ---- */
typedef struct { u32 key, off; int seg; } Entry;    /* a label, and where its code starts */
typedef struct {
    Buf code;           /* u32 words */
    Buf entries;        /* Entry */
    u32 n_native, n_step, n_blocks;
} Code;
void a64_translate(Rom *r, int cpu, Code *out);

/* ---- helpers.c: indexes into the table in Cpu.aot ---- */
enum { H_RD8, H_RD16, H_RD32, H_LDR32, H_LDRH, H_LDRSH, H_WR8, H_WR16, H_WR32, H_STEP, H_COUNT };
extern const void *const aot_helpers[H_COUNT];

/* ---- pack.c ---- */
typedef struct {
    u32 blocks, native, stepped, code_bytes, segments;
    u32 funcs_extra;
} PackStats;

/* Compile a ROM to a pack file. `learned` may name a list of addresses an earlier run missed
 * (missing.txt) or be NULL. progress may be NULL. 0 on success, else err holds a message. */
int pack_build(const u8 *rom, u32 rom_len, const char *out_path, const char *learned,
               PackStats *st, char *err, size_t err_len);

typedef struct {
    u8 *file; size_t file_len;
    void *exec; size_t exec_len;
    DispatchEntry *t9, *t7; u32 n9, n7;
    const u8 *arm9; u32 arm9_len;       /* the ARM9 image to boot */
} Pack;

/* Loads a pack and makes its code executable. Fails when it belongs to another ROM or version. */
int pack_load(Pack *p, const char *path, const u8 *rom, u32 rom_len, char *err, size_t err_len);
void pack_attach(const Pack *p, Cpu *arm9, Cpu *arm7);
void pack_free(Pack *p);
/* Which block a host address inside the compiled code belongs to, for crash reports: its key (the guest
 * address, bit 0 for Thumb) and CPU (9 or 7). 0 when the address is not compiled code. */
int pack_where(const Pack *p, const void *pc, u32 *key, int *cpu);
/* How a code address becomes something the dispatcher can call. The default is a plain cast;
 * the host tests replace it to run the code in a simulator. */
GuestFn pack_plain_fn(const void *code);
extern GuestFn (*pack_make_fn)(const void *code);
#endif
