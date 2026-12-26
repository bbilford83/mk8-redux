// listshaders <out.list> <image.bin> <content folder> <met>...: the list that ships, from what the game met with
// SHADER_LIST=<met>. Looks through all of the game's files for where each shader is. Only for us, once for a version of the
// game: see tools/shaders.py. Programs come in the order of the files <met>; those of the first file are "first" in the list.
#define _DEFAULT_SOURCE
#include "shaders.h"
#include <ftw.h>

typedef struct {                               // Met in guest_gpu.h
    u32 size, cubes; u64_t code[2], regs[2]; u32 bytes[2];
    ShaderKey key[2]; u32 vertex[VERTEX_WORDS], pixel[PIXEL_WORDS], zero;
} Met;
typedef struct { u32 file, code, regs, little; } At;
typedef struct { u64_t code, regs; u32 bytes, n, place, id; const u32 *words; At *at; bool pixel, whole; } Wanted;   // whole: its place is known
static Wanted *wanted; static u32 wanted_n;
typedef struct { u32 v, p, key[2]; } Pair;
static Pair *pairs; static u32 pairs_n; static ShaderKey *keys; static u32 keys_n;
static Source *files; static u32 files_n;
static u32 table[1 << 16];                     // the wanted by their registers' first two words, chained by next
static u32 *next;
static u32 spot(u32 a, u32 b) { return (a * 0x9e3779b1u ^ b * 0x85ebca6bu) >> 16; }
static u32 be32(const u8 *p) { u32 v; memcpy(&v, p, 4); return __builtin_bswap32(v); }

static u32 want(const Met *e, int pixel) {
    for (u32 i = 0; i < wanted_n; i++) if (wanted[i].pixel == pixel && wanted[i].code == e->code[pixel] && wanted[i].regs == e->regs[pixel]) return i;
    if (!(wanted_n & 1023)) wanted = need(realloc(wanted, (wanted_n + 1024) * sizeof *wanted));
    wanted[wanted_n] = (Wanted){.code = e->code[pixel], .regs = e->regs[pixel], .bytes = e->bytes[pixel], .words = pixel ? e->pixel : e->vertex, .pixel = pixel};
    return wanted_n++;
}
static u32 key_of(const ShaderKey *k) {
    for (u32 i = 0; i < keys_n; i++) if (!memcmp(&keys[i], k, sizeof *k)) return i;
    if (!(keys_n & 255)) keys = need(realloc(keys, (keys_n + 256) * sizeof *keys));
    keys[keys_n] = *k; return keys_n++;
}
static void found(Wanted *w, u32 file, u32 code, u32 regs, u32 little) {
    if (!(w->n & 15)) w->at = need(realloc(w->at, (w->n + 16) * sizeof *w->at));
    w->at[w->n++] = (At){file, code, regs, little};
}
// The registers are the start of the console's own record of a shader; the size of its code and where that is follow. In
// models the place counts from itself, in our image it is an address, and in .gsh files the code has a block of its own.
static void look(const u8 *p, u32 size, const char *name) {
    const u32 file = files_n; bool any = false;
    for (u32 at = 0; at + PIXEL_WORDS * 4 + 8 <= size; at += 4) {
        u32 a[2]; memcpy(a, p + at, 8);
        for (u32 i = table[spot(a[0], a[1])]; i; i = next[i - 1]) {
            Wanted *w = &wanted[i - 1]; const u32 n = (w->pixel ? PIXEL_WORDS : VERTEX_WORDS) * 4;
            if (at + n + 8 > size || memcmp(p + at, w->words, n)) continue;
            if (be32(p + at + n) != w->bytes) continue;
            const u32 to = be32(p + at + n + 4), here = at + n + 4;
            if (to && to < size - here) {
                if (w->bytes <= size - here - to && hash(p + here + to, w->bytes, 1) == w->code) { found(w, file, here + to, at, 0); any = true; }
                continue;
            }
            bool good = w->n;                  // else the nearest place after it, or any
            for (u32 k = 0; !good && k < size; k += 4) {
                const u32 c = (at + k) % size & ~3u;
                if (w->bytes <= size - c && hash(p + c, w->bytes, 1) == w->code) { found(w, file, c, at, 0); any = good = true; }
            }
        }
    }
    // The engine's own shaders are in files with the other byte order, at any place, and the code counts from the registers.
    if (memmem(p, size, "BAHS", 4)) for (u32 at = 0; at + PIXEL_WORDS * 4 + 8 <= size; at++) {
        u32 a[2]; memcpy(a, p + at, 8);
        for (u32 i = table[spot(__builtin_bswap32(a[0]), __builtin_bswap32(a[1]))]; i; i = next[i - 1]) {
            Wanted *w = &wanted[i - 1]; const u32 n = w->pixel ? PIXEL_WORDS : VERTEX_WORDS; u32 v, k = 0, to[2];
            if (at + n * 4 + 8 > size) continue;
            while (k < n && (memcpy(&v, p + at + k * 4, 4), v == __builtin_bswap32(w->words[k]))) k++;
            memcpy(to, p + at + n * 4, 8);
            if (k < n || to[0] != w->bytes || to[1] > size - at || w->bytes > size - at - to[1] || hash(p + at + to[1], w->bytes, 1) != w->code) continue;
            found(w, file, at + to[1], at, 1); any = true;
        }
    }
    if (!any) return;
    if (!(files_n & 255)) files = need(realloc(files, (files_n + 256) * sizeof *files));
    memset(&files[files_n], 0, sizeof *files);
    if (strlen(name) >= sizeof files->name) { fprintf(stderr, "%s: too long a name\n", name); exit(1); }
    strcpy(files[files_n].name, name); files[files_n++].size = size;
}
static void put(void *to, u32 at, const u8 *from, u32 n) { const struct { u8 *p; u32 size; } *o = to; if (at < o->size) memcpy(o->p + at, from, n < o->size - at ? n : o->size - at); }
static size_t root;
static u32 inner;
static int each(const char *path, const struct stat *s, int kind, struct FTW *at) {
    (void)s; (void)at; size_t size; u8 *p = kind == FTW_F ? whole_file(path, &size) : NULL;
    const char *end = strrchr(path, '.');
    if (!p) return 0;
    if (!end || (strcmp(end, ".bars") && strcmp(end, ".bfstm") && strcmp(end, ".mp4"))) {   // not in sound and film
        const u32 n = packed_size(p, size);
        if (n) {
            struct { u8 *p; u32 size; } all = {need(malloc(n)), n};
            if (!unpack(p, size, n, put, &all)) fprintf(stderr, "%s is damaged\n", path);
            for (u32 i = 0; i + 4 < n; i += 4) inner += !memcmp(all.p + i, "Yaz0", 4);
            look(all.p, n, path + root); free(all.p);
        } else look(p, (u32)size, path + root);
    }
    munmap(p, size);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "listshaders <out.list> <image.bin> <content folder> <met>...\n"); return 2; }
    u32 first = 0, cubes = 0;
    for (int f = 4; f < argc; f++) {
        size_t size; const Met *e = whole_file(argv[f], &size);
        if (!e || e->size != sizeof *e) { fprintf(stderr, "%s: not of this version\n", argv[f]); return 1; }
        for (size_t i = 0; i < size / sizeof *e; i++, e++) {
            const Pair a = {want(e, 0), want(e, 1), {key_of(&e->key[0]), key_of(&e->key[1])}}; u32 k = 0;
            if (pairs_n && cubes != e->cubes) { fprintf(stderr, "%s: met with other settings for cubes\n", argv[f]); return 1; }
            cubes = e->cubes;
            while (k < pairs_n && memcmp(&pairs[k], &a, sizeof a)) k++;
            if (k < pairs_n) continue;
            if (!(pairs_n & 1023)) pairs = need(realloc(pairs, (pairs_n + 1024) * sizeof *pairs));
            pairs[pairs_n++] = a;
        }
        if (f == 4) first = pairs_n;
    }
    next = need(calloc(wanted_n, sizeof *next));
    for (u32 i = 0; i < wanted_n; i++) { u32 *t = &table[spot(wanted[i].words[0], wanted[i].words[1])]; next[i] = *t; *t = i + 1; }
    printf("%u programs, %u of them first, of %u shaders of the game with %u keys\n", pairs_n, first, wanted_n, keys_n);

    size_t size; const u8 *image = whole_file(argv[2], &size);
    if (image) look(image, (u32)size, "image.bin");
    const char *content = need(realpath(argv[3], NULL)); root = strlen(content) + 1;
    if (nftw(content, each, 32, FTW_PHYS)) { perror(content); return 1; }
    printf("in %u files; %u more packed files are inside of others\n", files_n, inner);

    // Few files, and small ones, that together have all: each time the one that brings the most for its size.
    u32 left = 0, lost = 0; bool *take = need(calloc(files_n + 1, 1));
    for (u32 i = 0; i < wanted_n; i++) if (wanted[i].n) left++; else {
        lost++; printf("not found: %s shader %016llx, %u bytes\n", wanted[i].pixel ? "pixel" : "vertex", (unsigned long long)wanted[i].code, wanted[i].bytes); }
    while (left) {
        u32 best = 0; double most = -1; u32 *brings = need(calloc(files_n, sizeof *brings));
        for (u32 i = 0; i < wanted_n; i++) if (wanted[i].n && !wanted[i].whole) for (u32 k = 0; k < wanted[i].n; k++) if (!k || wanted[i].at[k].file != wanted[i].at[k - 1].file) brings[wanted[i].at[k].file]++;
        for (u32 f = 0; f < files_n; f++) if (brings[f] && brings[f] / (files[f].size + 1e5) > most) { most = brings[f] / (files[f].size + 1e5); best = f; }
        free(brings); take[best] = true;
        for (u32 i = 0; i < wanted_n; i++) if (!wanted[i].whole) for (u32 k = 0; k < wanted[i].n; k++) if (wanted[i].at[k].file == best) { wanted[i].whole = true; wanted[i].place = k; left--; break; }
    }
    u32 *number = need(calloc(files_n + 1, sizeof *number)); Head h = {LIST_MAGIC, LIST_VERSION, 0, 0, 0, keys_n, 0, 0, 0, 0, cubes, 0};
    FILE *o = need(fopen(argv[1], "wb")); fwrite(&h, sizeof h, 1, o);
    double sum = 0;
    for (u32 f = 0; f < files_n; f++) if (take[f]) { number[f] = h.files++; fwrite(&files[f], sizeof *files, 1, o); sum += files[f].size; }
    for (int pixel = 0; pixel < 2; pixel++) for (u32 i = 0; i < wanted_n; i++) {
        Wanted *w = &wanted[i]; if (w->pixel != pixel || !w->whole) continue;
        const At *a = &w->at[w->place];
        const Stage s = {hash(w->words, (pixel ? PIXEL_WORDS : VERTEX_WORDS) * 4, w->code), number[a->file], a->code, w->bytes, a->regs, a->little};
        fwrite(&s, sizeof s, 1, o); w->id = h.stages++; if (!pixel) h.vertices++;
    }
    fwrite(keys, sizeof *keys, keys_n, o);
    for (u32 i = 0; i < pairs_n; i++) {
        const Pair *a = &pairs[i]; if (!wanted[a->v].whole || !wanted[a->p].whole) continue;
        const Which w = {(uint16_t)wanted[a->v].id, (uint16_t)wanted[a->p].id, {(uint16_t)a->key[0], (uint16_t)a->key[1]}, 0, 0};
        fwrite(&w, sizeof w, 1, o); h.programs++; if (i < first) h.first = h.programs;
    }
    rewind(o); fwrite(&h, sizeof h, 1, o);
    if (fclose(o)) { perror(argv[1]); return 1; }
    printf("%u shaders of the game in %u files (%.0f MB unpacked), %u programs; %u not found. Next: makeshaders -learn\n", h.stages, h.files, sum / 1e6, h.programs, lost);
    return lost != 0;
}
