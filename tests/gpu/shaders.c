// Translates every shader given (<name> and <name>.hdr) and writes <name>.vert or .frag.
#include "../../runtime/shader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void *load(const char *path, long *size) {
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); *size = ftell(f); rewind(f);
    void *p = malloc((size_t)*size + 16); if (fread(p, 1, (size_t)*size, f) != (size_t)*size) exit(1);
    fclose(f); return p;
}
int main(int argc, char **argv) {
    int bad = 0;
    for (int i = 1; i < argc; i++) {
        char path[1024]; long n, h;
        void *code = load(argv[i], &n); snprintf(path, sizeof path, "%s.hdr", argv[i]);
        const u32 *regs = load(path, &h);
        bool pixel = strrchr(argv[i], '/')[1] == 'p';
        ShaderKey k = {0}; Shader s;
        for (int d = 0; d < 16; d++) k.dim[d] = 1;
        
        if (pixel) { k.params = ~0u; for (int p = 0; p < 32; p++) k.semantic[p] = p < (int)__builtin_bswap32(regs[4]) ? (u8)__builtin_bswap32(regs[5 + p]) : 255; }
        if (!shader_translate(code, (u32)n, regs, pixel, &k, &s)) { printf("failed: %s\n", argv[i]); bad++; continue; }
        snprintf(path, sizeof path, "%s.%s", argv[i], pixel ? "frag" : "vert");
        FILE *f = fopen(path, "w"); fputs(s.text, f); fclose(f); free(s.text); free(code); free((void *)regs);
    }
    printf("%d shaders, %d not translated\n", argc - 1, bad);
    return bad != 0;
}
