/* The compiler as a command: compile <game.nds> <out.twp> [learned.txt]. The app runs the same code. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../aot/aot.h"

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s game.nds out.twp [learned.txt]\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *d = xmalloc((size_t)n);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) { perror(argv[1]); return 1; }
    fclose(f);
    PackStats st; char err[200];
    clock_t t = clock();
    if (pack_build(d, (u32)n, argv[2], argc > 3 ? argv[3] : 0, &st, err, sizeof err)) { fprintf(stderr, "%s\n", err); return 1; }
    printf("%.12s: %u code segments, %u blocks, %u instructions compiled, %u left to the interpreter, %u KB of ARM64 code, %.2f s\n",
           (char *)d, st.segments, st.blocks, st.native, st.stepped, st.code_bytes / 1024, (double)(clock() - t) / CLOCKS_PER_SEC);
    free(d);
    return 0;
}
