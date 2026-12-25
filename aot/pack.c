/* The pack: a game's compiled code in one file, and how it becomes executable memory. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include "aot.h"

#define MAGIC 0x31505754u       /* "TWP1" */
#define VERSION 1u              /* raise it when the generated code or Cpu's layout changes */

typedef struct {
    u32 magic, version, layout, rom_len, rom_hash;
    u32 arm9_off, arm9_len;
    u32 seg_off, seg_len;           /* segment images: what overlay code is compared with */
    struct { u32 code_off, code_len, ent_off, ent_n; } cpu[2];
} Head;
typedef struct { u32 key, check_len, check_off, code_off; } FileEntry;

GuestFn pack_plain_fn(const void *code) { GuestFn f; memcpy(&f, &code, sizeof f); return f; }
GuestFn (*pack_make_fn)(const void *code) = pack_plain_fn;

static u32 fnv32(const u8 *p, size_t n, u32 h) { while (n--) h = (h ^ *p++) * 16777619u; return h; }
/* the header and both programs identify a ROM well enough, without reading 512 MB */
static u32 rom_hash(const u8 *d, u32 len) {
    u32 h = fnv32(d, 0x200, 2166136261u), v[6];
    memcpy(v, d + 0x20, 4); memcpy(v + 1, d + 0x2C, 4); memcpy(v + 2, d + 0x30, 4); memcpy(v + 3, d + 0x3C, 4);
    memcpy(v + 4, d + 0x50, 4); memcpy(v + 5, d + 0x54, 4);
    for (int i = 0; i < 6; i += 2) if (v[i] <= len && v[i + 1] <= len - v[i]) h = fnv32(d + v[i], v[i + 1], h);
    return h;
}
/* generated code holds offsets into Cpu: a build with another layout must not run it */
static u32 layout(void) {
    u32 v[8] = {sizeof(Cpu), offsetof(Cpu, fn), offsetof(Cpu, t), offsetof(Cpu, budget), offsetof(Cpu, aot), offsetof(Cpu, rp), offsetof(Cpu, wp8), H_COUNT};
    return fnv32((const u8 *)v, sizeof v, 2166136261u);
}

#define CHECK_MIN 16u
#define CHECK_MAX 4096u
static Rom *sort_rom;

static const u8 *entry_bytes(const Entry *e, u32 *room) {
    const Seg *s = &sort_rom->seg[e->seg];
    u32 o = (e->key & ~1u) - s->addr;
    *room = s->len - o < CHECK_MAX ? s->len - o : CHECK_MAX;
    return s->data + o;
}
/* by address, and candidates for one address by their bytes: those most alike end up side by side */
static int by_key(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    u32 m, n;
    const u8 *p = entry_bytes(x, &m), *q = entry_bytes(y, &n);
    int c = memcmp(p, q, m < n ? m : n);
    return c ? c : m != n ? (m > n ? -1 : 1) : x->seg - y->seg;     /* a longer one first: it is the better match */
}

/* Bytes to compare before running code whose address other code can have: at least 16, and enough
 * to tell every candidate at the address from the others (overlays often start a function alike). */
static u32 check_len(const Entry *en, u32 n, u32 i) {
    if (!sort_rom->seg[en[i].seg].shared) return 0;
    u32 room, need;
    const u8 *p = entry_bytes(&en[i], &room);
    need = room < CHECK_MIN ? room : CHECK_MIN;
    for (int side = 0; side < 2; side++) {
        u32 j = side ? i + 1 : i - 1, m, d = 0;
        if (j >= n || en[j].key != en[i].key) continue;     /* i - 1 of the first one wraps past n */
        const u8 *q = entry_bytes(&en[j], &m);
        if (m > room) m = room;
        while (d < m && p[d] == q[d]) d++;
        if (d < m) { if (d + 1 > need) need = d + 1; }
        else if (room > m) need = room;                     /* the other is a prefix of this one */
    }
    return need;
}

static int read_learned(const char *path, Extra **out, int cpu) {
    FILE *f = path ? fopen(path, "r") : 0;
    int n = 0, cap = 0, c; unsigned a; char t;
    *out = 0;
    if (!f) return 0;
    while (fscanf(f, "%d %x %c", &c, &a, &t) == 3) {
        if (c != cpu) continue;
        if (n == cap) { cap = cap ? cap * 2 : 64; *out = realloc(*out, (size_t)cap * sizeof **out); if (!*out) abort(); }
        (*out)[n++] = (Extra){a, t == 't'};
    }
    fclose(f);
    return n;
}

int pack_build(const u8 *d, u32 len, const char *path, const char *learned, PackStats *st, char *err, size_t err_len) {
    Rom r;
    PackStats z = {0};
    if (rom_parse(&r, d, len)) { snprintf(err, err_len, "%s", r.err); rom_free(&r); return -1; }
    Head h = {MAGIC, VERSION, layout(), len, rom_hash(d, len), 0, 0, 0, 0, {{0}}};
    Buf out = {0}, segs = {0};
    buf_put(&out, &h, sizeof h);
    h.arm9_off = (u32)out.n; h.arm9_len = r.arm9_stored_len;
    buf_put(&out, r.arm9_stored, r.arm9_stored_len);
    static const u8 pad[16] = {0};
#define ALIGN() buf_put(&out, pad, (0u - out.n) & 15)
    ALIGN();
    u32 *segpos = xcalloc((size_t)r.nseg, 4);
    for (int i = 0; i < r.nseg; i++) {
        segpos[i] = (u32)segs.n;
        if (r.seg[i].shared) buf_put(&segs, r.seg[i].data, r.seg[i].len);
    }
    h.seg_off = (u32)out.n; h.seg_len = (u32)segs.n;
    buf_put(&out, segs.p, segs.n);
    ALIGN();
    for (int k = 0; k < 2; k++) {
        int cpu = k ? 7 : 9;
        Extra *ex; int nex = read_learned(learned, &ex, cpu);
        discover(&r, cpu, ex, nex);
        free(ex);
        Code c;
        a64_translate(&r, cpu, &c);
        z.blocks += c.n_blocks; z.native += c.n_native; z.stepped += c.n_step; z.code_bytes += (u32)c.code.n; z.funcs_extra += (u32)nex;
        Entry *en = (Entry *)(void *)c.entries.p;
        u32 n = (u32)(c.entries.n / sizeof *en);
        sort_rom = &r;
        if (n) qsort(en, n, sizeof *en, by_key);
        h.cpu[k].code_off = (u32)out.n; h.cpu[k].code_len = (u32)c.code.n;
        buf_put(&out, c.code.p, c.code.n);
        ALIGN();
        h.cpu[k].ent_off = (u32)out.n; h.cpu[k].ent_n = n;
        for (u32 i = 0; i < n; i++) {
            FileEntry f = {en[i].key, check_len(en, n, i), 0, en[i].off};
            if (f.check_len) f.check_off = segpos[en[i].seg] + ((en[i].key & ~1u) - r.seg[en[i].seg].addr);
            buf_put(&out, &f, sizeof f);
        }
        ALIGN();
        buf_free(&c.code); buf_free(&c.entries);
    }
    z.segments = (u32)r.nseg;
    memcpy(out.p, &h, sizeof h);
    /* a new file first, then renamed: an interrupted build must not leave half a pack */
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(out.p, 1, out.n, f) == out.n;
    if (f && fclose(f)) ok = 0;
    if (ok && rename(tmp, path)) ok = 0;
    if (!ok) { snprintf(err, err_len, "cannot write the compiled game: %s", strerror(errno)); unlink(tmp); }
    buf_free(&out); buf_free(&segs); free(segpos); rom_free(&r);
    if (st) *st = z;
    return ok ? 0 : -1;
}

static int inside(size_t len, u32 off, u64 n) { return off <= len && n <= len - off; }

int pack_load(Pack *p, const char *path, const u8 *rom, u32 rom_len, char *err, size_t err_len) {
    memset(p, 0, sizeof *p);
#define FAIL(...) do { snprintf(err, err_len, __VA_ARGS__); pack_free(p); return -1; } while (0)
    FILE *f = fopen(path, "rb");
    if (!f) FAIL("this game is not compiled yet");
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < (long)sizeof(Head)) { fclose(f); FAIL("the compiled game is damaged"); }
    p->file = xmalloc((size_t)n); p->file_len = (size_t)n;
    size_t got = fread(p->file, 1, (size_t)n, f);
    fclose(f);
    Head h;
    memcpy(&h, p->file, sizeof h);
    if (got != (size_t)n || h.magic != MAGIC) FAIL("the compiled game is damaged");
    if (h.version != VERSION || h.layout != layout()) FAIL("compiled by another version of the app");
    if (h.rom_len != rom_len || rom_len < 0x200 || h.rom_hash != rom_hash(rom, rom_len)) FAIL("compiled from another ROM");
    if (!inside(p->file_len, h.arm9_off, h.arm9_len) || !inside(p->file_len, h.seg_off, h.seg_len)) FAIL("the compiled game is damaged");
    size_t page = (size_t)sysconf(_SC_PAGESIZE), total = 0, base[2];
    for (int k = 0; k < 2; k++) {
        if (!inside(p->file_len, h.cpu[k].code_off, h.cpu[k].code_len) || !inside(p->file_len, h.cpu[k].ent_off, (u64)h.cpu[k].ent_n * sizeof(FileEntry))) FAIL("the compiled game is damaged");
        base[k] = total;
        total += (h.cpu[k].code_len + page - 1) / page * page;
    }
    void *x = mmap(0, total ? total : page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (x == MAP_FAILED) FAIL("no memory for the compiled code: %s", strerror(errno));
    p->exec = x; p->exec_len = total ? total : page;
    for (int k = 0; k < 2; k++) memcpy((u8 *)x + base[k], p->file + h.cpu[k].code_off, h.cpu[k].code_len);
    /* written, then executable: never both at once */
    if (mprotect(x, p->exec_len, PROT_READ | PROT_EXEC)) FAIL("the system refused to run compiled code: %s", strerror(errno));
    __builtin___clear_cache((char *)x, (char *)x + p->exec_len);
    for (int k = 0; k < 2; k++) {
        u32 cnt = h.cpu[k].ent_n;
        DispatchEntry *t = xcalloc((size_t)cnt + 1, sizeof *t);
        if (k) { p->t7 = t; p->n7 = cnt; } else { p->t9 = t; p->n9 = cnt; }
        for (u32 i = 0; i < cnt; i++) {
            FileEntry fe;
            memcpy(&fe, p->file + h.cpu[k].ent_off + i * sizeof fe, sizeof fe);
            if (fe.code_off >= h.cpu[k].code_len || (fe.check_len && !inside(h.seg_len, fe.check_off, fe.check_len))) FAIL("the compiled game is damaged");
            t[i] = (DispatchEntry){fe.key, fe.check_len, pack_make_fn((u8 *)x + base[k] + fe.code_off), fe.check_len ? p->file + h.seg_off + fe.check_off : 0};
        }
    }
    p->arm9 = p->file + h.arm9_off; p->arm9_len = h.arm9_len;
    return 0;
}

void pack_attach(const Pack *p, Cpu *c9, Cpu *c7) {
    c9->table = p->t9; c9->table_len = p->n9; c9->aot = aot_helpers;
    c7->table = p->t7; c7->table_len = p->n7; c7->aot = aot_helpers;
}

void pack_free(Pack *p) {
    if (p->exec) munmap(p->exec, p->exec_len);
    free(p->file); free(p->t9); free(p->t7);
    memset(p, 0, sizeof *p);
}

int pack_where(const Pack *p, const void *pc, u32 *key, int *cpu) {
    uintptr_t at = (uintptr_t)pc, lo = (uintptr_t)p->exec, best = 0;
    if (!p->exec || at < lo || at - lo >= p->exec_len) return 0;
    for (int k = 0; k < 2; k++) {
        const DispatchEntry *t = k ? p->t7 : p->t9;
        for (u32 i = 0, n = k ? p->n7 : p->n9; i < n; i++) {
            uintptr_t f;
            memcpy(&f, &t[i].fn, sizeof f);
            if (f <= at && f > best) { best = f; *key = t[i].key; *cpu = k ? 7 : 9; }
        }
    }
    return best != 0;
}
