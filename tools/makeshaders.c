// makeshaders [options] <shaders.list> <image.bin> <content folder> <out.pack>: makes the game's shaders from the
// player's own game files, all that packed() in render_vk.c looks for. The list says where they are: see shaders.h.
//   -small     smaller ones, which take four times as long: what tools/pack.py does
//   -all       also the forms only the drivers of PCs and phones use
//   -first     only the menus' and the first cup's
//   -j <n>     threads (as many as there are cores)
//   -progress  writes "<done> <all>" lines to stdout, for a progress bar
//   -names <file>  writes the shaders' names there
//   -V --quiet -o <out> <text>   makes one shader, as glslangValidator does: the Android app has it under that name too
//   -learn     makes no shaders, but puts their number and checks in the list, for listshaders.c
// Without spirv.cpp (-DSPAWN) it starts glslangValidator, and spirv-opt for -small, for each shader.
#include "shaders.h"
#include <errno.h>
#ifdef SPAWN
#include <spawn.h>
#include <sys/wait.h>
#endif

static Head *head; static const Source *sources; static const Stage *stages; static const ShaderKey *keys; static Which *which;
static u8 **code;                              // of each stage; its registers are after it
static const char *image, *content;
static bool small, all, learn, progress;
static u32 threads, todo, take_file, take_program, bad_files, bad_programs, failed, done;
static int out = -1;
typedef struct { u64_t name; u32 at, bytes; } Entry;   // as in the pack
static Entry *entries; static u32 entries_n, entries_most; static bool *is_pixel;
static uint64_t out_at;
static u32 *table, table_mask;                 // names, to make each once
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

// --- the game's files ---

typedef struct { u32 file; } Taking;
static void part(u8 *to, u32 start, u32 bytes, u32 at, const u8 *from, u32 n) {
    const u32 a = start > at ? start : at, b = start + bytes < at + n ? start + bytes : at + n;
    if (a < b) memcpy(to + (a - start), from + (a - at), b - a);
}
static u32 regs_bytes(u32 stage) { return (stage < head->vertices ? VERTEX_WORDS : PIXEL_WORDS) * 4; }
static void take(void *to, u32 at, const u8 *from, u32 n) {
    const u32 file = ((Taking *)to)->file;
    for (u32 i = 0; i < head->stages; i++) if (stages[i].file == file) {
        part(code[i], stages[i].code, stages[i].bytes, at, from, n);
        part(code[i] + stages[i].bytes, stages[i].regs, regs_bytes(i), at, from, n);
    }
}
static void *files_read(void *unused) {
    for (u32 f; (f = __atomic_fetch_add(&take_file, 1, __ATOMIC_RELAXED)) < head->files;) {
        char path[4096]; size_t size; u32 until = 0;
        if (!strcmp(sources[f].name, "image.bin")) snprintf(path, sizeof path, "%s", image); else snprintf(path, sizeof path, "%s/%s", content, sources[f].name);
        u8 *p = whole_file(path, &size); const u32 unpacked = p ? packed_size(p, size) : 0;
        for (u32 i = 0; i < head->stages; i++) if (stages[i].file == f) {
            const u32 a = stages[i].code + stages[i].bytes, b = stages[i].regs + regs_bytes(i);
            if (until < a) until = a;
            if (until < b) until = b;
        }
        Taking to = {f};
        if (!p) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); __atomic_add_fetch(&bad_files, 1, __ATOMIC_RELAXED); continue; }
        if ((unpacked ? unpacked : size) != sources[f].size || until > sources[f].size) { fprintf(stderr, "%s: not the file of the version this list is for\n", path); __atomic_add_fetch(&bad_files, 1, __ATOMIC_RELAXED); }
        else if (!unpacked) take(&to, 0, p, until);
        else if (!unpack(p, size, until, take, &to)) { fprintf(stderr, "%s is damaged\n", path); __atomic_add_fetch(&bad_files, 1, __ATOMIC_RELAXED); }
        munmap(p, size);
    }
    return unused;
}
// Wrong ones are dropped, so that nothing is made of them.
static u32 stages_check(void) {
    u32 bad = 0;
    for (u32 i = 0; i < head->stages; i++) {
        u32 *r = (u32 *)(void *)(code[i] + stages[i].bytes); const u32 n = regs_bytes(i);
        if (stages[i].little) for (u32 k = 0; k < n / 4; k++) r[k] = __builtin_bswap32(r[k]);
        if (hash(r, n, hash(code[i], stages[i].bytes, 1)) != stages[i].check) { free(code[i]); code[i] = NULL; bad++; }
    }
    return bad;
}

// --- the shaders ---

#ifdef SPAWN
extern char **environ;
static void spirv_start(void) {}
static void spirv_end(void) {}
static bool run(char *const *what) { pid_t p; int status = 1; return !posix_spawnp(&p, what[0], NULL, NULL, what, environ) && waitpid(p, &status, 0) == p && !status; }
static u32 *spirv_make(const char *text, bool pixel, bool less, u32 *bytes) {
    static u32 count; char from[64], to[64], than[64]; const u32 n = __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED); u32 *o = NULL; size_t size;
    snprintf(from, sizeof from, "makeshaders.%d.%u.%s", (int)getpid(), n, pixel ? "frag" : "vert"); snprintf(to, sizeof to, "%s.spv", from); snprintf(than, sizeof than, "%s.opt", from);
    FILE *f = fopen(from, "wb"); if (!f) return NULL;
    fputs(text, f); fclose(f);
    bool good = run((char *const[]){"glslangValidator", "-V", "--quiet", "-o", to, from, NULL});
    if (good && less) good = run((char *const[]){"spirv-opt", "--strip-debug", "-Os", to, "-o", than, NULL}) && !rename(than, to);
    void *p = good ? whole_file(to, &size) : NULL;
    if (p) { o = need(malloc(size)); memcpy(o, p, size); *bytes = (u32)size; munmap(p, size); }
    unlink(from); unlink(to);
    return o;
}
#else
void spirv_start(void);
void spirv_end(void);
u32 *spirv_make(const char *text, bool pixel, bool less, u32 *bytes);
#endif
// Leaves out what is only for debuggers: names and the like.
static u32 bare(u32 *w, u32 bytes) {
    u32 n = 5;
    for (u32 i = 5, l; i < bytes / 4 && (l = w[i] >> 16); i += l) {
        const u32 op = w[i] & 0xffff;
        if ((op >= 2 && op <= 8) || op == 317) continue;   // OpSourceContinued to OpLine, OpNoLine
        memmove(w + n, w + i, l * 4); n += l;
    }
    return n * 4;
}
static bool claim(u64_t name, bool pixel, u32 *entry) {   // false: another program had it
    pthread_mutex_lock(&lock);
    u32 k = (u32)(name >> 20) & table_mask;
    while (table[k] && entries[table[k] - 1].name != name) k = (k + 1) & table_mask;
    const bool fresh = !table[k];
    if (fresh) {
        if (entries_n == entries_most) { fprintf(stderr, "makeshaders: more shaders than the list says\n"); exit(1); }
        entries[entries_n] = (Entry){name, 0, 0}; is_pixel[entries_n] = pixel; *entry = entries_n; table[k] = ++entries_n;
    }
    pthread_mutex_unlock(&lock);
    return fresh;
}
static void shader_make(const char *text, u64_t name, bool pixel) {
    u32 e, bytes;
    if (!claim(name, pixel, &e) || learn) return;
    u32 *w = spirv_make(text, pixel, small, &bytes);
    if (!w) { fprintf(stderr, "%016llx doesn't compile\n", (unsigned long long)name); __atomic_add_fetch(&failed, 1, __ATOMIC_RELAXED); return; }
    if (!small) bytes = bare(w, bytes);
    const uint64_t at = __atomic_fetch_add(&out_at, bytes, __ATOMIC_RELAXED);
    if (at + bytes >> 32 || pwrite(out, w, bytes, (off_t)at) != (ssize_t)bytes) { perror("makeshaders: writing"); exit(1); }
    entries[e].at = (u32)at; entries[e].bytes = bytes;
    __atomic_add_fetch(&done, 1, __ATOMIC_RELAXED);
    free(w);
}
static void *programs_make(void *unused) {
    char *room = need(malloc(ROOM));
    for (u32 i; (i = __atomic_fetch_add(&take_program, 1, __ATOMIC_RELAXED)) < todo + OWN;) {
        if (i < OWN) { shader_make(own_text((int)i), hash(own_text((int)i), strlen(own_text((int)i)), 21), i); continue; }
        Which *w = &which[i - OWN]; const u32 s[2] = {w->vertex, w->pixel}; Made made[MADE_MOST];
        if (!code[s[0]] || !code[s[1]]) { __atomic_add_fetch(&bad_programs, 1, __ATOMIC_RELAXED); continue; }
        const u8 *const c[2] = {code[s[0]], code[s[1]]}; const u32 bytes[2] = {stages[s[0]].bytes, stages[s[1]].bytes};
        const u32 *const regs[2] = {(const u32 *)(const void *)(c[0] + bytes[0]), (const u32 *)(const void *)(c[1] + bytes[1])};
        const ShaderKey key[2] = {keys[w->key[0]], keys[w->key[1]]};
        const u32 n = program_texts(c, bytes, regs, key, room, made);
        if (learn) { w->check = texts_check(made, n, false); w->check_all = texts_check(made, n, true); }
        const bool good = n && w->check == texts_check(made, n, false) && w->check_all == texts_check(made, n, true);
        if (!good) { fprintf(stderr, "program %u: other texts than the list says\n", i - OWN); __atomic_add_fetch(&bad_programs, 1, __ATOMIC_RELAXED); }
        for (u32 k = 0; k < n; k++) { if (good && (all || !made[k].spare)) shader_make(made[k].text, made[k].name, made[k].pixel); free(made[k].text); }
    }
    free(room);
    return unused;
}
static void together(void *(*what)(void *), u32 expected) {
    pthread_t t[64]; u32 n = 0;
    while (n < threads && !pthread_create(&t[n], NULL, what, NULL)) n++;
    if (!n) what(NULL);
    while (progress && expected && __atomic_load_n(&take_program, __ATOMIC_RELAXED) < todo + OWN) {
        printf("%u %u\n", __atomic_load_n(&done, __ATOMIC_RELAXED), expected); fflush(stdout); usleep(200000);
    }
    while (n) pthread_join(t[--n], NULL);
}
static int by_name(const void *a, const void *b) { const u64_t x = ((const Entry *)a)->name, y = ((const Entry *)b)->name; return x < y ? -1 : x > y; }

#ifndef SPAWN
static int one_make(const char *to, const char *from) {
    size_t size; u32 bytes = 0; const u8 *text = whole_file(from, &size); char *ended = need(calloc(1, size + 1));
    if (text) memcpy(ended, text, size);
    spirv_start(); u32 *w = text ? spirv_make(ended, strstr(from, ".frag") != NULL, false, &bytes) : NULL;
    FILE *f = w ? fopen(to, "wb") : NULL; const bool good = f && fwrite(w, 1, bytes, f) == bytes;
    return !(f && !fclose(f) && good);
}
#endif

int main(int argc, char **argv) {
#ifndef SPAWN
    if (argc == 6 && !strcmp(argv[1], "-V")) return one_make(argv[4], argv[5]);
#endif
    const char *names = NULL; bool first = false; const double from = seconds();
    threads = (u32)sysconf(_SC_NPROCESSORS_ONLN);
    for (; argc > 1 && argv[1][0] == '-'; argc--, argv++) {
        const char *o = argv[1];
        if (!strcmp(o, "-small")) small = true; else if (!strcmp(o, "-all")) all = true; else if (!strcmp(o, "-first")) first = true;
        else if (!strcmp(o, "-learn")) learn = all = true; else if (!strcmp(o, "-progress")) progress = true;
        else if (!strcmp(o, "-j") && argc > 2) { threads = (u32)atoi(argv[2]); argc--; argv++; }
        else if (!strcmp(o, "-names") && argc > 2) { names = argv[2]; argc--; argv++; }
        else { argc = 0; break; }
    }
    if (argc < 4 + !learn) { fprintf(stderr, "makeshaders [-small] [-all] [-first] [-j <n>] [-progress] [-names <file>] <shaders.list> <image.bin> <content folder> <out.pack>\n"); return 2; }
    if (threads < 1) threads = 1;
    if (threads > 64) threads = 64;
    size_t size; const u8 *list = whole_file(argv[1], &size); image = argv[2]; content = argv[3];
    head = list && size >= sizeof(Head) ? need(malloc(size)) : NULL;
    if (head) memcpy(head, list, size);
    if (!head || head->magic != LIST_MAGIC || head->version != LIST_VERSION || size != sizeof(Head) + head->files * sizeof(Source) + head->stages * sizeof(Stage) + head->keys * sizeof(ShaderKey) + head->programs * sizeof(Which)) {
        fprintf(stderr, "%s: no list of this version\n", argv[1]); return 1; }
    sources = (const Source *)(head + 1); stages = (const Stage *)(sources + head->files); keys = (const ShaderKey *)(stages + head->stages); which = (Which *)(void *)(ShaderKey *)(uintptr_t)(keys + head->keys);
    cube_arrays = head->cubes; todo = first ? head->first : head->programs;

    code = need(calloc(head->stages + 1, sizeof *code));
    for (u32 i = 0; i < head->stages; i++) code[i] = need(calloc(1, stages[i].bytes + regs_bytes(i)));
    together(files_read, 0);
    const u32 bad = stages_check(); const double read = seconds();

    entries_most = learn ? head->programs * MADE_MOST + OWN : all ? head->all : head->texts;
    entries = need(calloc(entries_most, sizeof *entries)); is_pixel = need(calloc(entries_most, 1));
    for (table_mask = 1023; table_mask < entries_most * 2;) table_mask = table_mask * 2 + 1;
    table = need(calloc(table_mask + 1, sizeof *table));
    char part[4096]; snprintf(part, sizeof part, "%s.part", learn ? argv[1] : argv[4]);
    out = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if (out < 0) { perror(part); return 1; }
    out_at = 8 + (uint64_t)entries_most * sizeof(Entry);
    spirv_start(); together(programs_make, entries_most); spirv_end();
    if (names) {
        FILE *f = fopen(names, "w"); if (!f) { perror(names); return 1; }
        for (u32 i = 0; i < entries_n; i++) fprintf(f, "%016llx.%s\n", (unsigned long long)entries[i].name, is_pixel[i] ? "frag" : "vert");
        fclose(f);
    }
    if (learn) {
        head->all = entries_n;
        // What a handheld uses: once more, only those.
        memset(table, 0, (table_mask + 1) * sizeof *table); entries_n = 0; all = false; take_program = 0; learn = false; done = 0;
        const Which *was = need(malloc(head->programs * sizeof *was)); memcpy((void *)(uintptr_t)was, which, head->programs * sizeof *was);
        learn = true; together(programs_make, 0);
        head->texts = entries_n; memcpy(which, was, head->programs * sizeof *was);
        if (write(out, head, size) != (ssize_t)size || close(out) || rename(part, argv[1])) { perror(part); return 1; }
        printf("%u programs: %u shaders, %u with those only a PC uses; %u programs failed\n", head->programs, head->texts, head->all, bad_programs / 2);
        return bad_programs != 0;
    }
    u32 made = 0;
    for (u32 i = 0; i < entries_n; i++) if (entries[i].bytes) entries[made++] = entries[i];
    qsort(entries, made, sizeof *entries, by_name);
    const u32 begin[2] = {0x4B505653, made};
    if (pwrite(out, begin, 8, 0) != 8 || pwrite(out, entries, made * sizeof *entries, 8) != (ssize_t)(made * sizeof *entries) || close(out) || rename(part, argv[4])) { perror(part); return 1; }
    printf("%u of %u shaders, %.0f MB, in %.1f s, %.1f of them for the game's files\n", made, first ? entries_n : entries_most, (double)out_at / 1e6, seconds() - from, read - from);
    if (bad_files | bad | bad_programs | failed) printf("without %u files, %u of %u shaders of the game, %u programs; %u don't compile\n", bad_files, bad, head->stages, bad_programs, failed);
    return (bad_files | bad | bad_programs | failed) != 0;
}
