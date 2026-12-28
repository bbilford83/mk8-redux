#define _GNU_SOURCE
#include "runtime.h"
#include "state.h"
#include "pager.h"
#include "screen.h"
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <unistd.h>

// --- places ---

#ifdef __aarch64__
__asm__(".text\n.global place_note\n.type place_note, %function\nplace_note:\n"
    "stp x19,x20,[x0]\nstp x21,x22,[x0,#16]\nstp x23,x24,[x0,#32]\nstp x25,x26,[x0,#48]\nstp x27,x28,[x0,#64]\nstp x29,x30,[x0,#80]\n"
    "mov x1,sp\nstr x1,[x0,#96]\nstp d8,d9,[x0,#104]\nstp d10,d11,[x0,#120]\nstp d12,d13,[x0,#136]\nstp d14,d15,[x0,#152]\nmov w0,#0\nret\n"
    ".global place_go\n.type place_go, %function\nplace_go:\n"
    "ldp x19,x20,[x0]\nldp x21,x22,[x0,#16]\nldp x23,x24,[x0,#32]\nldp x25,x26,[x0,#48]\nldp x27,x28,[x0,#64]\nldp x29,x30,[x0,#80]\n"
    "ldr x1,[x0,#96]\nmov sp,x1\nldp d8,d9,[x0,#104]\nldp d10,d11,[x0,#120]\nldp d12,d13,[x0,#136]\nldp d14,d15,[x0,#152]\nmov w0,#1\nret\n");
enum { P_CODE = 11, P_STACK = 12, STACK_OFF = 0 };
#else
__asm__(".text\n.global place_note\n.type place_note, @function\nplace_note:\n"
    "mov (%rsp),%rax\nmov %rax,(%rdi)\nlea 8(%rsp),%rax\nmov %rax,8(%rdi)\nmov %rbx,16(%rdi)\nmov %rbp,24(%rdi)\nmov %r12,32(%rdi)\nmov %r13,40(%rdi)\nmov %r14,48(%rdi)\nmov %r15,56(%rdi)\nxor %eax,%eax\nret\n"
    ".global place_go\n.type place_go, @function\nplace_go:\n"
    "mov 16(%rdi),%rbx\nmov 24(%rdi),%rbp\nmov 32(%rdi),%r12\nmov 40(%rdi),%r13\nmov 48(%rdi),%r14\nmov 56(%rdi),%r15\nmov 8(%rdi),%rsp\nmov $1,%eax\njmp *(%rdi)\n");
enum { P_CODE = 0, P_STACK = 1, STACK_OFF = 8 };   // as after a call
#endif
__asm__(".section .note.GNU-stack,\"\",%progbits\n.text\n");
u64 place_stack(const Spot *p) { return p->w[P_STACK]; }
void place_new(Spot *p, void *top, void (*begin)(void)) {
    memset(p, 0, sizeof *p);
    p->w[P_CODE] = (u64)(uintptr_t)begin; p->w[P_STACK] = ((u64)(uintptr_t)top & ~15ull) - STACK_OFF;
}

// --- memory at fixed addresses ---

#define STACKS ((u8 *)0x2000000000)            // memory.c has guest memory at 0x1000000000
#define SMALL ((u8 *)0x1800000000)
enum { SMALL_ROOM = 1 << 24 };
KEPT static u32 small_used;
KEPT static void *small_free[17];              // by size in 16s
static pthread_mutex_t small_lock = PTHREAD_MUTEX_INITIALIZER;
static void fixed(void *at, size_t size, int prot) {
    if (mmap(at, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0) != at) { perror("memory at a fixed address"); exit(1); }
}
u8 *stack_slot(u32 n) {
    u8 *at = STACKS + (size_t)n * STACK_SLOT + (STACK_SLOT - STACK_ROOM);
    if (mprotect(at, STACK_ROOM, PROT_READ | PROT_WRITE)) { perror("a thread's stack"); exit(1); }
    return at;
}
void *kept_alloc(size_t size) {
    const size_t k = (size + 15) / 16;
    if (k > 16) { fprintf(stderr, "kept_alloc: %zu bytes\n", size); exit(1); }
    pthread_mutex_lock(&small_lock);
    void *p = small_free[k];
    if (p) small_free[k] = *(void **)p; else { p = SMALL + small_used; small_used += (u32)k * 16; }
    pthread_mutex_unlock(&small_lock);
    if (small_used > SMALL_ROOM) { fprintf(stderr, "kept_alloc: full\n"); exit(1); }
    return memset(p, 0, k * 16);
}
void kept_free(void *p, size_t size) {
    if (!p) return;
    pthread_mutex_lock(&small_lock);
    void **head = &small_free[(size + 15) / 16];
    *(void **)p = *head; *head = p;
    pthread_mutex_unlock(&small_lock);
}
void states_init(void) {
    fixed(STACKS, (size_t)STACK_SLOTS * STACK_SLOT, PROT_NONE);
    fixed(SMALL, SMALL_ROOM, PROT_READ | PROT_WRITE);
}

// --- packing: LZ4's block format, 64 KiB at a time ---

enum { PIECE = 1 << 16, PACKED = PIECE + PIECE / 255 + 32 };
static u32 word_at(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u8 *length_put(u8 *o, u32 n) { for (n -= 15; n >= 255; n -= 255) *o++ = 255; *o++ = (u8)n; return o; }
static u8 *run_put(u8 *o, const u8 *from, u32 plain, u32 match, u32 back) {   // match 0: the last run
    u8 *token = o++; const u32 more = match ? match - 4 : 0;
    *token = (u8)((plain < 15 ? plain : 15) << 4 | (more < 15 ? more : 15));
    if (plain >= 15) o = length_put(o, plain);
    memcpy(o, from, plain); o += plain;
    if (match) { *o++ = (u8)back; *o++ = (u8)(back >> 8); if (more >= 15) o = length_put(o, more); }
    return o;
}
u32 lz_pack(const u8 *in, u32 size, u8 *out) {
    u16 seen[1 << 14] = {0}; u8 *o = out; u32 from = 0, at = 1;
    while (size > 16 && at < size - 12) {
        const u32 v = word_at(in + at), h = v * 2654435761u >> 18, was = seen[h]; seen[h] = (u16)at;
        if (was >= at || word_at(in + was) != v) { at += 1 + ((at - from) >> 6); continue; }
        u32 n = 4; while (at + n < size - 5 && in[was + n] == in[at + n]) n++;
        o = run_put(o, in + from, at - from, n, at - was);
        at += n; from = at;
    }
    return (u32)(run_put(o, in + from, size - from, 0, 0) - out);
}
bool lz_unpack(const u8 *in, u32 size, u8 *out, u32 room) {
    const u8 *end = in + size; u32 at = 0;
    while (in < end) {
        const u32 token = *in++; u32 n = token >> 4, b;
        if (n == 15) do { if (in == end) return false; n += b = *in++; } while (b == 255);
        if (n > (u32)(end - in) || n > room - at) return false;
        memcpy(out + at, in, n); in += n; at += n;
        if (in == end) return at == room;
        if (end - in < 2) return false;
        const u32 back = in[0] | (u32)in[1] << 8; in += 2;
        n = token & 15; if (n == 15) do { if (in == end) return false; n += b = *in++; } while (b == 255);
        n += 4;
        if (!back || back > at || n > room - at) return false;
        if (back >= n) memcpy(out + at, out + at - back, n); else for (u32 i = 0; i < n; i++) out[at + i] = out[at + i - back];
        at += n;
    }
    return false;
}

// --- the file: pieces packed on all cores, written in order ---

typedef struct { u8 *p; u32 size, packed; u64 sum; } Job;
enum { BATCH = 256 };
static FILE *file; static bool failed;
static Job jobs[BATCH]; static u32 many, next_job; static bool unpacking;
static u8 (*room)[PACKED];
static void *work(void *unused) {
    (void)unused;
    for (u32 i; (i = __atomic_fetch_add(&next_job, 1, __ATOMIC_RELAXED)) < many;) {
        Job *j = &jobs[i];
        if (!unpacking) { if (j->size != UNIT || !(j->packed = pager_packed(j->p, room[i]))) j->packed = lz_pack(j->p, j->size, room[i]); j->sum = sum(room[i], j->packed); }
        else if (sum(room[i], j->packed) != j->sum || (!(j->size == UNIT && pager_take(j->p, room[i], j->packed)) && !lz_unpack(room[i], j->packed, j->p, j->size))) __atomic_store_n(&failed, true, __ATOMIC_RELAXED);
    }
    return NULL;
}
static void work_all(void) {
    pthread_t t[8]; int n = 0; const long cores = sysconf(_SC_NPROCESSORS_ONLN);
    next_job = 0;
    while (n < 7 && n < cores - 1 && (u32)n + 1 < many && !pthread_create(&t[n], NULL, work, NULL)) n++;
    work(NULL);
    while (n) pthread_join(t[--n], NULL);
}
static void batch(void) {
    if (!many || failed) { many = 0; return; }
    if (unpacking) {
        for (u32 i = 0; i < many && !failed; i++)
            if (fread(&jobs[i].packed, 4, 1, file) != 1 || fread(&jobs[i].sum, 8, 1, file) != 1 || jobs[i].packed > PACKED || fread(room[i], 1, jobs[i].packed, file) != jobs[i].packed) failed = true;
        if (!failed) work_all();
    } else {
        work_all();
        for (u32 i = 0; i < many && !failed; i++)
            if (fwrite(&jobs[i].packed, 4, 1, file) != 1 || fwrite(&jobs[i].sum, 8, 1, file) != 1 || fwrite(room[i], 1, jobs[i].packed, file) != jobs[i].packed) failed = true;
    }
    many = 0;
}
static void piece(void *p, size_t size) {
    for (u8 *at = p; size;) {
        const u32 n = size < PIECE ? (u32)size : PIECE;
        jobs[many++] = (Job){.p = at, .size = n}; at += n; size -= n;
        if (many == BATCH) batch();
    }
}
bool state_put(const void *p, size_t size) { piece((void *)(uintptr_t)p, size); batch(); return !failed; }
bool state_get(void *p, size_t size) { piece(p, size); batch(); return !failed; }

// --- all of it ---

extern u8 __start_kept[], __stop_kept[];
typedef struct { char magic[8]; u64 program, lies; s64 clock; u32 kept, small, chunks, threads; } Head;
#ifndef THIS_FILE
#define THIS_FILE "/proc/self/exe"
#endif
static u64 program(void) {                     // tells builds apart
    static u64 is;
    FILE *f = is ? NULL : fopen(THIS_FILE, "rb");
    u8 *b = f ? malloc(1 << 20) : NULL;
    for (size_t n; b && (n = fread(b, 1, 1 << 20, f));) is = is * 31 + sum(b, n);
    free(b); if (f) fclose(f);
    return is ^ written_sum;                   // stacks hold addresses in it too
}
static const struct { u32 at, size; } regions[] = {{0x10000000, 0x40000000}, {0xc0000000, 0x20000}, {0xe0000000, 0x02800000}, {0xe8000000, 0x04000000}, {0xf4000000, 0x02000000}};   // of memory.c
static bool zeros(const u8 *p) { const u64 *w = (const u64 *)(const void *)p; for (u32 i = 0; i < PIECE / 8; i += 8) if (w[i] | w[i + 1] | w[i + 2] | w[i + 3] | w[i + 4] | w[i + 5] | w[i + 6] | w[i + 7]) return false; return true; }
static bool files(void) { return (room || (room = malloc(BATCH * sizeof *room))); }

// Getting it all onto the card takes the longest, so the game goes on meanwhile. The
// slot's old file stays until then.
#define UNWRITTEN "The file couldn't be written. Is the card full?"
static struct { pthread_t thread; bool on, failed, memory; FILE *file; char path[640]; } settling;
static void *settle_file(void *unused) {
    (void)unused; const s64 began = host_ns();
    char part[700]; snprintf(part, sizeof part, "%s.new", settling.path);
    bool bad = false;
    if (settling.memory) {                     // packed in memory: out to the file with it, giving it back as it goes
        const int from = fileno(settling.file), to = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        const off_t size = lseek(from, 0, SEEK_END); off_t at = 0;
        if (to < 0) bad = true;
        while (!bad && at < size) {
            const off_t was = at;
            // Small steps, each down before the next, so that the game's own reads get their turn.
            if (sendfile(to, from, &at, 1 << 20) <= 0 || fdatasync(to)) bad = true;
            else fallocate(from, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, was, at - was);
        }
        if (to >= 0) { if (fsync(to)) bad = true; if (close(to)) bad = true; }
    } else bad = fsync(fileno(settling.file));
    if (fclose(settling.file)) bad = true;
    if (bad || rename(part, settling.path)) { perror(part); unlink(part); settling.failed = true; }
    fprintf(stderr, "state: on the card after %.1f s\n", (double)(host_ns() - began) / 1e9);
    return NULL;
}
const char *state_settle(void) {
    if (settling.on) { pthread_join(settling.thread, NULL); settling.on = false; }
    const bool bad = settling.failed; settling.failed = false;
    return bad ? UNWRITTEN : NULL;
}
const char *state_save(const char *path) {
    state_settle();
    const s64 began = host_ns(); char part[700]; snprintf(part, sizeof part, "%s.new", path);
    u32 *chunks = malloc(sizeof *chunks << 16);
    if (!chunks || !files()) { free(chunks); return "Not enough memory"; }
    // A slow card would hold up the writing itself. So it goes to memory first, where there is enough.
    settling.memory = (u64)sysconf(_SC_PHYS_PAGES) * (u64)sysconf(_SC_PAGESIZE) >= 2ull << 30;
    const int fd = settling.memory ? memfd_create("state", MFD_CLOEXEC) : -1;
    file = fd >= 0 ? fdopen(fd, "wb") : NULL;
    if (!file) { settling.memory = false; if (fd >= 0) close(fd); file = fopen(part, "wb"); }
    if (!file) { perror(part); free(chunks); return "Can't write the file"; }
    failed = unpacking = false; many = 0;
    Head h = {"MK8STATE", program(), (u64)(uintptr_t)__start_kept, 0, (u32)(__stop_kept - __start_kept), small_used, 0, 0};
    for (u32 r = 0; r < sizeof regions / sizeof *regions; r++) for (u32 a = 0; a < regions[r].size; a += PIECE) { const int is = pager_state(memory + regions[r].at + a); if (is ? is == 1 : !zeros(memory + regions[r].at + a)) chunks[h.chunks++] = regions[r].at + a; }
    files_note();
    h.threads = threads_hold(&h.clock);
    if (fwrite(&h, sizeof h, 1, file) != 1) failed = true;
    state_put(chunks, h.chunks * 4);
    for (u32 i = 0; i < h.chunks; i++) piece(memory + chunks[i], PIECE);
    batch();
    state_put(__start_kept, h.kept); state_put(SMALL, small_used);
    threads_put();
    threads_let();
    const long most = ftell(file); const s64 then = host_ns();
    if (!screen_state(true)) failed = true;
    if (fflush(file)) failed = true;
    fprintf(stderr, "state: %u MiB of memory in %ld MB, pictures in %ld MB; %.1f + %.1f s\n", h.chunks / 16, most / 1000000, (ftell(file) - most) / 1000000, (double)(then - began) / 1e9, (double)(host_ns() - then) / 1e9);
    free(chunks);
    if (failed) { perror(part); fclose(file); unlink(part); return UNWRITTEN; }
    snprintf(settling.path, sizeof settling.path, "%s", path); settling.file = file; settling.failed = false;
    settling.on = !pthread_create(&settling.thread, NULL, settle_file, NULL);
    if (!settling.on) settle_file(NULL);
    return settling.on ? NULL : state_settle();
}
static bool head_read(const char *path, Head *h, const char **why) {
    file = fopen(path, "rb");
    if (!file) { *why = "Empty"; return false; }
    *why = fread(h, sizeof *h, 1, file) != 1 || memcmp(h->magic, "MK8STATE", 8) ? "Damaged" : h->program != program() || h->lies != (u64)(uintptr_t)__start_kept || h->kept != (u32)(__stop_kept - __start_kept) ? "From another version" : NULL;
    if (*why) { fclose(file); file = NULL; }
    return !*why;
}
const char *state_problem(const char *path) { Head h; const char *why; if (head_read(path, &h, &why)) { fclose(file); file = NULL; } return why; }
bool state_load(const char *path) {
    Head h; const char *why;
    if (!files() || !head_read(path, &h, &why)) { fprintf(stderr, "state %s: %s\n", path, room ? why : "no memory"); return false; }
    failed = false; unpacking = true; many = 0; const s64 began = host_ns();
    u32 *chunks = malloc(sizeof *chunks << 16);
    if (!chunks || h.chunks > 1 << 16 || h.small > SMALL_ROOM || !state_get(chunks, h.chunks * 4)) failed = true;
    for (u32 r = 0; r < sizeof regions / sizeof *regions && !failed; r++) if (pager_on && !r) pager_clear(memory + regions[r].at, regions[r].size); else if (madvise(memory + regions[r].at, regions[r].size, MADV_DONTNEED)) failed = true;
    for (u32 i = 0; i < h.chunks && !failed; i++) {
        bool good = false;
        for (u32 r = 0; r < sizeof regions / sizeof *regions; r++) if (chunks[i] % PIECE == 0 && chunks[i] >= regions[r].at && chunks[i] - regions[r].at < regions[r].size) good = true;
        if (good) piece(memory + chunks[i], PIECE); else failed = true;
    }
    batch(); free(chunks);
    bool ok = !failed && state_get(__start_kept, h.kept) && state_get(SMALL, h.small) && threads_get(h.threads, h.clock) && screen_state(false);
    fclose(file); file = NULL;
    if (!ok) { fprintf(stderr, "state %s: damaged\n", path); return false; }
    files_again();
    fprintf(stderr, "state: loaded in %.1f s\n", (double)(host_ns() - began) / 1e9);
    return true;
}
