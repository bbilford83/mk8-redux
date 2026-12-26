#define _GNU_SOURCE
// WRITTEN=<file>: the game's functions as `mk8-redux native` wrote them, in place of the C compiler's.
// The file: a Head; for each function its address and where its code starts, by address; the addresses of what
// it calls outside the file; from a page's start on, the code. It's a part of the program's own memory that the
// file is mapped to: the program always lies at the same place, so the code does too, which states need.
// The file's form and its check are after Pocket Native's recompiler/abi/src/pieces.rs (MIT).
#include "runtime.h"
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

extern const u32 hook_count; extern void *const hooks[];   // what written code calls for native.h, after HOOKS
FN(f_02000000);                                // the debugger calls' stub, which no pointer leads to
u64 written_sum;                               // of the file in use; 0: none
#ifdef __aarch64__
typedef struct { char magic[8]; u64 version, sum, stamp, hand, size, functions, ways, code; } Head;
typedef struct { u32 address, at; } Entry;
enum { VERSION = 4, WAYS = 0x80000, HOOKS = 16, LARGE = 2 << 20, ROOM = 48 << 20 };   // as src/written.rs and native.rs have them
_Static_assert(offsetof(Ctx, lr) == 128 && offsetof(Ctx, cr) == 136 && offsetof(Ctx, ca) == 144 && offsetof(Ctx, reserved) == 148 && offsetof(Ctx, spins) == 156 && offsetof(Ctx, f) == 160 && offsetof(Ctx, core) == 680, "native.rs has these");
static u8 room[ROOM] __attribute__((aligned(LARGE)));    // where the ways go, at the end of its first large page, then the code
#define CODE (room + LARGE)
static size_t code_size;
static Entry *functions;
static u32 count;

Fn *written_at(u32 a) {
    for (u32 lo = 0, hi = count; lo < hi;) {
        const u32 mid = (lo + hi) / 2;
        if (functions[mid].address == a) return (Fn *)(void *)(CODE + functions[mid].at);
        if (functions[mid].address < a) lo = mid + 1; else hi = mid;
    }
    return NULL;
}
static const char *take(int file, u64 stamp, u64 hand) {
    struct stat s; Head h;
    if (fstat(file, &s)) return strerror(errno);
    if (pread(file, &h, sizeof h, 0) != sizeof h || memcmp(h.magic, "MK8WRITE", 8)) return "not a file of written code";
    if (h.version != VERSION) return "made for another version of this program";
    if (h.size != (u64)s.st_size) return "cut short";
    if (h.functions > 1 << 20 || h.ways > WAYS / 8 || h.code > h.size || h.code % 4 || sizeof h + h.functions * sizeof(Entry) + h.ways * 4 > h.code) return "damaged";
    if (h.size - h.code > ROOM - LARGE) return "too large";
    const u8 *all = mmap(NULL, h.size, PROT_READ, MAP_PRIVATE, file, 0);
    if (all == MAP_FAILED) return strerror(errno);
    const char *why = sum(all + 24, h.size - 24) != h.sum ? "damaged" : h.stamp != stamp ? "from another version of the game" : h.hand != hand ? "made for another version of this program: other functions are done by hand" : NULL;
    const Entry *list = (const Entry *)(const void *)(all + sizeof h);
    for (u32 i = 0; i < h.functions && !why; i++) if (list[i].at >= h.size - h.code || (i && list[i].address <= list[i - 1].address)) why = "damaged";
    if (!why && !(functions = malloc(h.functions * sizeof *functions))) why = "not enough memory";
    if (!why) {
        memcpy(functions, list, h.functions * sizeof *functions);
        const u32 *ways = (const u32 *)(const void *)(list + h.functions);
        for (u32 i = 0; i < h.ways; i++) ((void **)(void *)(CODE - WAYS))[i] = ways[i] == 1 ? (void *)lookup : ways[i] == 2 ? (void *)spinning : ways[i] == 3 ? (void *)trap : ways[i] >= HOOKS && ways[i] - HOOKS < hook_count ? hooks[ways[i] - HOOKS] : ways[i] == 0x02000000 ? (void *)f_02000000 : (void *)lookup(ways[i]);
        if (mprotect(room, LARGE, PROT_READ) || mmap(CODE, h.size - h.code, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, file, (off_t)h.code) == MAP_FAILED) { perror("written code"); exit(1); }   // the room may be gone
        count = (u32)h.functions; written_sum = h.sum; code_size = h.size - h.code;
    }
    munmap((void *)(uintptr_t)all, h.size);
    return why;
}
bool written_load(const char *path, u64 stamp, u64 hand) {
    const int file = open(path, O_RDONLY | O_CLOEXEC);
    const char *why = file < 0 ? strerror(errno) : take(file, stamp, hand);
    if (file >= 0) close(file);
    if (why) fprintf(stderr, "written code %s: %s\n", path, why); else fprintf(stderr, "written code: %u functions\n", count);
    return !why;
}
void written_pages(void) { code_moves((uintptr_t)CODE, (code_size + LARGE - 1) & -(size_t)LARGE, code_size); }
// The compiler's code calls its functions directly. So the first instruction of each that's written becomes a jump there,
// in a copy of the pages that then takes their place: none can be written to while it runs.
void written_join(u32 n, Fn *(*entry)(u32 i, u32 *address)) {
    const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t low = UINTPTR_MAX, high = 0; u32 address;
    for (u32 i = 0; i < n; i++) { const uintptr_t f = (uintptr_t)entry(i, &address); if (written_at(address)) { if (f < low) low = f; if (f > high) high = f; } }
    if (!high) return;
    low &= -page; high = (high + page) & -page;
    u8 *copy = mmap(NULL, high - low, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (copy == MAP_FAILED) { perror("written code"); exit(1); }
    memcpy(copy, (const void *)low, high - low);
    for (u32 i = 0; i < n; i++) {
        const uintptr_t f = (uintptr_t)entry(i, &address), to = (uintptr_t)written_at(address);
        const intptr_t way = (intptr_t)(to - f);
        if (!to) continue;
        if (way < -(1 << 27) || way >= 1 << 27) { fprintf(stderr, "written code: too far away\n"); exit(1); }
        *(u32 *)(void *)(copy + (f - low)) = 0x14000000 | ((u32)(way >> 2) & 0x3ffffff);
    }
    if (mprotect(copy, high - low, PROT_READ | PROT_EXEC) || mremap(copy, high - low, high - low, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)low) == MAP_FAILED) { perror("written code"); exit(1); }
    __builtin___clear_cache((char *)low, (char *)high);
}
#else
Fn *written_at(u32 a) { (void)a; return NULL; }
bool written_load(const char *path, u64 stamp, u64 hand) { (void)stamp; (void)hand; fprintf(stderr, "written code %s: only for ARM64\n", path); return false; }
void written_join(u32 n, Fn *(*entry)(u32 i, u32 *address)) { (void)n; (void)entry; }
void written_pages(void) {}
#endif
