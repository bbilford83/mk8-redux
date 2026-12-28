// The list of the game's shaders, assets/shaders.list: where each one is in the game's own files and what else its text
// depends on. No code and no registers of the game are in it, only places, sizes and checksums. tools/listshaders.c makes
// the list, once; tools/makeshaders.c makes the shaders with it. All numbers are little endian.
#pragma once
#define _GNU_SOURCE
#include "../runtime/texts.h"
#include <fcntl.h>
#ifndef _WIN32                                 // there scripts/build-makeshaders.sh puts windows.h before it all
#include <pthread.h>
#include <sys/mman.h>
#endif
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { LIST_MAGIC = 0x4c534b4d, LIST_VERSION = 1, VERTEX_WORDS = 52, PIXEL_WORDS = 41 };
// In the file one after the other: Head, files, stages, keys, programs.
typedef struct {
    u32 magic, version, files, stages, vertices, keys, programs;   // the first stages are vertex shaders
    u32 first;                                 // so many programs are the menus' and the first cup's
    u32 texts, all;                            // how many shaders that makes: what a handheld uses; with the forms only a PC does
    u32 cubes, zero;                           // cube_arrays
} Head;
typedef struct { char name[60]; u32 size; } Source;   // in content/, or image.bin; size: unpacked
// Offsets in the unpacked file. little: the registers are in this byte order there. check: of the code, then of the registers from there.
typedef struct { u64_t check; u32 file, code, bytes, regs, little, zero; } Stage;
typedef struct { uint16_t vertex, pixel, key[2]; u32 check, check_all; } Which;   // checks: of its shaders' names, see texts_check

static MAYBE double seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void *need(void *p) { if (!p) { perror("shaders"); exit(1); } return p; }
static MAYBE void *whole_file(const char *path, size_t *size) {   // mapped
    struct stat s; const int f = open(path, O_RDONLY | O_CLOEXEC); void *p = NULL; *size = 0;
    if (f >= 0 && !fstat(f, &s) && s.st_size > 0) { p = mmap(NULL, (size_t)s.st_size, PROT_READ, MAP_PRIVATE, f, 0); if (p == MAP_FAILED) p = NULL; else *size = (size_t)s.st_size; }
    if (f >= 0) close(f);
    return p;
}

// The console's packed files, Yaz0. Unpacks up to `until` without keeping more than what it may refer back to, 4 KB;
// take gets each piece in order. False: the file is damaged.
typedef void Take(void *to, u32 at, const u8 *from, u32 n);
static u32 packed_size(const u8 *p, size_t size) { return size >= 16 && !memcmp(p, "Yaz0", 4) ? (u32)p[4] << 24 | (u32)p[5] << 16 | (u32)p[6] << 8 | p[7] : 0; }
static MAYBE bool unpack(const u8 *p, size_t size, u32 until, Take *take, void *to) {
    enum { BACK = 4096, MOST = 273, ROOM = 1 << 16 };
    u8 *w = need(malloc(BACK + ROOM + MOST * 8)), *const from = w + BACK, *o = from, *const full = from + ROOM;   // eight steps fit after full
    memset(w, 0, BACK);
    const u8 *i = p + 16, *const end = p + size; u32 at = 0; bool good = true;
    const u32 all = packed_size(p, size); if (until > all) until = all;
    while (good && at + (u32)(o - from) < until) {
        if (i >= end) { good = false; break; }
        u32 how = *i++;
        for (int k = 0; k < 8; k++, how <<= 1) {
            if (how & 128) { if (i >= end) break; *o++ = *i++; continue; }
            if (end - i < 2) break;
            const u32 v = (u32)i[0] << 8 | i[1]; i += 2;
            u32 n = v >> 12; const u8 *was = o - (v & 4095) - 1;
            if (n) n += 2; else { if (i >= end) break; n = *i++ + 18u; }
            while (n--) *o++ = *was++;
        }
        if (o >= full) { const u32 n = (u32)(o - from); take(to, at, from, n); at += n; memmove(w, o - BACK, BACK); o = from; }
    }
    take(to, at, from, (u32)(o - from));
    free(w);
    return good;
}

// --- texts ---

typedef struct { char *text; u64_t name; bool pixel, spare; } Made;   // spare: only PCs and phones use it, whose drivers can't push as much
enum { MADE_MOST = 8 };
static void made_add(Made *made, u32 *n, const char *text, bool pixel, bool spare) {
    const u64_t name = hash(text, strlen(text), 21);
    for (u32 i = 0; i < *n; i++) if (made[i].name == name) return;
    made[(*n)++] = (Made){need(strdup(text)), name, pixel, spare};
    char *other = pixel ? fading(text) : NULL;
    if (other) made[(*n)++] = (Made){other, hash(other, strlen(other), 21), pixel, spare};
}
// All texts of a program, as program_make in guest_gpu.h and program_link in render_vk.c do it. The caller frees them.
// room: 1 MB for each thread.
enum { ROOM = 1 << 20 };
static MAYBE u32 program_texts(const u8 *const code[2], const u32 bytes[2], const u32 *const regs[2], const ShaderKey key[2], char *room, Made *made) {
    ShaderKey vk = key[0], pk = key[1]; Shader first, v, p; u32 n = 0;
    if (!shader_translate(code[0], bytes[0], regs[0], false, &vk, &first)) return 0;
    memcpy(pk.semantic, first.semantic, 32); pk.params = first.params; free(first.text);
    if (!shader_translate(code[1], bytes[1], regs[1], true, &pk, &p)) return 0;
    vk.flat = p.flat; shader_translate(code[0], bytes[0], regs[0], false, &vk, &v);
    char *few[2] = {NULL, NULL}; const Shader *const both[2] = {&v, &p};
    const bool joined = shaders_join(&v, &p, few);
    for (int i = 1; i >= 0; i--) {
        const char *plain = joined ? few[i] : both[i]->text; u8 from[32], at[32]; u32 count, ringed;
        const char *text = pushed(plain, both, i ? 0 : 32, from, at, &count, &ringed, room, ROOM);
        made_add(made, &n, text, i, false);
        if (text != plain && (i ? 0 : 32) + count > 8) made_add(made, &n, plain, i, true);   // 128 bytes are what every driver pushes
    }
    free(few[0]); free(few[1]); free(v.text); free(p.text);
    return n;
}
static MAYBE u32 texts_check(const Made *made, u32 n, bool spare) {
    u64_t h = 0;
    for (u32 i = 0; i < n; i++) if (spare || !made[i].spare) h += made[i].name * 0x9e3779b97f4a7c15u ^ made[i].name >> 32;
    return (u32)(h ^ h >> 32);
}
enum { OWN = BETWEENS + 1 };
static MAYBE const char *own_text(int i) { return i ? between_text[i - 1] : flat_vertex; }   // the first is a vertex shader
