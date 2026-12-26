// Runs the translated instructions over the same records as ppc.s does.
// With WRITTEN the recompiler's own machine code: `mk8-redux native-words`.
#ifdef WRITTEN
#include "runtime.h"
#else
#include "ppc.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#ifndef WRITTEN
extern Fn *const tests[];
extern const int test_count;
#endif
Fn *lookup(u32 a) { (void)a; abort(); }
void unsupported(Ctx *c, u32 a, u32 w) { (void)c; (void)a; (void)w; abort(); }
void spinning(Ctx *c) { (void)c; }
FN(f_02000000) { (void)c; (void)m; abort(); }
#ifdef WRITTEN
const u32 hook_count = 0; void *const hooks[] = {0};
bool code_moves(uintptr_t low, size_t size, size_t used) { (void)low; (void)size; (void)used; return false; }
#endif
void trap(Ctx *c) { (void)c; abort(); }
int main(int argc, char **argv) {
#ifdef WRITTEN
    if (argc != 5 || !written_load(argv[3], 0, 0)) return 2;
    const u32 kind = (u32)atoi(argv[4]);       // 0: registers in the Ctx, 4: in the host's
    FILE *in = fopen(argv[1], "rb");
    if (!in || fseek(in, 0, SEEK_END)) return perror(argv[1]), 1;
    const int test_count = (int)(ftell(in) / 1024);
    fclose(in);
#else
    if (argc != 3) return 2;
#endif
    u8 *m = mmap(0, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return perror("mmap"), 1;
    size_t size = (size_t)test_count * 1024;
    FILE *f = fopen(argv[1], "rb");
    if (!f || fread(m + 0x20000000, 1, size, f) != size) return perror(argv[1]), 1;
    fclose(f);
    for (int i = 0; i < test_count; i++) {
        u32 t = 0x20000000 + i * 1024u;
        Ctx c = {.reserved = 1};
        for (u32 r = 0; r < 32; r++) {
            c.r[r] = get_32(m, t + r * 4);
            c.f[r][0] = FROMBITS(get_64(m, t + 128 + r * 8));
            c.f[r][1] = FROMBITS(get_64(m, t + 768 + r * 8));
        }
        u32 cr = get_32(m, t + 384);
        for (int k = 0; k < 8; k++) c.cr[k] = cr >> (28 - k * 4) & 15;
        c.ca = get_32(m, t + 388) >> 29 & 1;
#ifdef WRITTEN
        Fn *f = written_at((u32)i * 8 + kind);
        if (!f) { put_32(m, t + 392, 1); continue; }
        f(&c, m);
#else
        tests[i](&c, m);
#endif
        for (u32 r = 0; r < 32; r++) {
            put_32(m, t + r * 4, c.r[r]);
            put_64(m, t + 128 + r * 8, BITS(c.f[r][0]));
            put_64(m, t + 768 + r * 8, BITS(c.f[r][1]));
        }
        put_32(m, t + 384, mfcr_(c.cr));
        put_32(m, t + 388, c.ca << 29);
    }
    f = fopen(argv[2], "wb");
    return !f || fwrite(m + 0x20000000, 1, size, f) != size || fclose(f);
}
