#define _GNU_SOURCE
#include "pager.h"
#include "state.h"
#include <errno.h>
#include <glob.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

// The memory is mapped twice: where the game sees it, closed for units that are packed
// or watched, and once more for this file, always open.
bool pager_on;
enum { OPEN, WATCHED, PACKING, OUT };          // OUT with neither: zeros
typedef struct { uint8_t *packed; uint32_t size, since, card, turn; uint8_t state, calm, keep; } Unit;   // card: its place on the card + 1, there instead of in packed; size UNIT: as it is; turn: counts how often its contents may have changed
static uint8_t *base, *alias;
static Unit *units;
static uint32_t count, rounds;
static int file;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint32_t out, zero, back, card, from_card; uint64_t bytes; } held;   // units packed, of zeros, unpacked again, on the card, read from there; packed bytes
static int card = -1; static uint8_t *places; static bool shortage, card_full;
static uint32_t came, touched; static uint64_t waited;   // units that came in since the last second; watched ones touched; ns the game spent on making room
static int room = 1 << 20;                     // units that may still come in before some must go
  // the file for what isn't wanted for longest, which of its places are taken

static void protect(uint32_t u, int how) { if (mprotect(base + (size_t)u * UNIT, UNIT, how)) { perror("pager: mprotect"); _Exit(1); } }
static void punch(uint32_t u, uint32_t n) { if (fallocate(file, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)u * UNIT, (off_t)n * UNIT)) { perror("pager: fallocate"); _Exit(1); } }
static bool zeros(const uint8_t *p) { return !*(const uint64_t *)(const void *)p && !memcmp(p, p + 8, UNIT - 8); }

bool pager_map(uint8_t *at, uint32_t size) {
    const char *want = getenv("PAGER");        // 1, 0, or by the device's memory
    if (want ? !atoi(want) : (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE) >= 2ull << 30) return false;
    file = memfd_create("memory", MFD_CLOEXEC); count = size / UNIT;
    if (file < 0 || ftruncate(file, size) || !(units = calloc(count, sizeof *units))) { perror("pager: no memory file"); return false; }
    alias = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, file, 0);
    if (alias == MAP_FAILED || mmap(at, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED | MAP_NORESERVE, file, 0) != at) { perror("pager: mapping"); exit(1); }
    base = at;
    return pager_on = true;
}
// With the lock. What a unit held is gone.
static void drop(Unit *u) {
    if (u->state == OUT) { if (u->packed) { held.out--; held.bytes -= u->size; } else if (u->card) { held.card--; places[u->card - 1] = 0; } else held.zero--; }
    free(u->packed); u->packed = NULL; u->size = u->card = 0; u->turn++;
}
static bool card_get(const Unit *u, uint8_t *to) { return pread(card, to, u->size, (off_t)(u->card - 1) * UNIT) == (ssize_t)u->size; }
static void open_unit(uint32_t n) {
    static uint8_t part[UNIT]; Unit *u = &units[n]; uint8_t *to = alias + (size_t)n * UNIT;
    if (u->state == OUT) {
        const bool whole = u->size == UNIT; bool good = true;
        if (u->card) { good = card_get(u, whole ? to : part); held.from_card++; }
        if (good && (u->packed || u->card) && !whole) good = lz_unpack(u->packed ? u->packed : part, u->size, to, UNIT);
        if (!good) { static const char text[] = "pager: a page is lost\n"; if (write(2, text, sizeof text - 1)) {} _Exit(1); }
        held.back++;
        // One that is wanted again soon stays longer next time.
        if (u->size) u->keep = rounds - u->since < 6 ? (uint8_t)(u->keep < 7 ? u->keep * 2 + 1 : 14) : u->keep / 2;
        drop(u);
    }
    u->state = OPEN; u->calm = 0; u->turn++;
    protect(n, PROT_READ | PROT_WRITE);
}
static void make_room(void);
bool pager_fault(const uint8_t *at) {
    if (!pager_on || at < base || at >= base + (size_t)count * UNIT) return false;
    const int was = errno; const uint32_t n = (uint32_t)((at - base) / UNIT);
    pthread_mutex_lock(&lock);
    if (units[n].state != OPEN) { if (units[n].state == OUT) { room--; came++; } else touched++; open_unit(n); }   // else another thread was faster
    pthread_mutex_unlock(&lock);
    make_room();
    errno = was;
    return true;
}
void pager_done(const uint8_t *at, uint32_t size) {
    if (!pager_on || at < base || at + size > base + (size_t)count * UNIT) return;
    const uint32_t from = (uint32_t)((at - base + UNIT - 1) / UNIT), to = (uint32_t)((at - base + size) / UNIT);
    if (from >= to) return;
    pthread_mutex_lock(&lock);
    for (uint32_t n = from; n < to; n++) if (units[n].state == OPEN) { protect(n, PROT_NONE); units[n].state = WATCHED; units[n].calm = 14; if (units[n].keep < 15) units[n].keep = 0; }
    pthread_mutex_unlock(&lock);
}
void pager_clear(uint8_t *at, uint32_t size) {
    uint32_t from = (uint32_t)((at - base + UNIT - 1) / UNIT), to = (uint32_t)((at - base + size) / UNIT);
    if (from >= to) { memset(at, 0, size); return; }
    memset(at, 0, (size_t)(base + (size_t)from * UNIT - at));
    memset(base + (size_t)to * UNIT, 0, (size_t)(at + size - (base + (size_t)to * UNIT)));
    pthread_mutex_lock(&lock);
    for (uint32_t n = from; n < to; n++) { drop(&units[n]); units[n].state = OUT; units[n].since = rounds; held.zero++; }
    if (mprotect(base + (size_t)from * UNIT, (size_t)(to - from) * UNIT, PROT_NONE)) { perror("pager: mprotect"); _Exit(1); }
    punch(from, to - from);
    pthread_mutex_unlock(&lock);
}
int pager_state(const uint8_t *at) {
    if (!pager_on || at < base || at >= base + (size_t)count * UNIT) return 0;
    pthread_mutex_lock(&lock);
    const Unit *u = &units[(at - base) / UNIT]; const int is = u->state != OUT ? 0 : u->size ? 1 : 2;
    pthread_mutex_unlock(&lock);
    return is;
}
uint32_t pager_packed(const uint8_t *at, uint8_t *out) {
    if (!pager_on || at < base || at >= base + (size_t)count * UNIT) return 0;
    pthread_mutex_lock(&lock);
    const Unit *u = &units[(at - base) / UNIT]; uint32_t size = u->state == OUT && u->size < UNIT ? u->size : 0;
    if (size && u->packed) memcpy(out, u->packed, size); else if (size && !card_get(u, out)) size = 0;
    pthread_mutex_unlock(&lock);
    return size;
}
bool pager_take(uint8_t *at, const uint8_t *packed, uint32_t size) {
    if (!pager_on || at < base || at >= base + (size_t)count * UNIT) return false;
    uint8_t *own = size < UNIT / 8 * 7 ? malloc(size) : NULL;   // else it goes where it belongs
    if (!own) return false;
    memcpy(own, packed, size);
    const uint32_t n = (uint32_t)((at - base) / UNIT);
    pthread_mutex_lock(&lock);
    Unit *u = &units[n]; drop(u);
    if (u->state != OUT) { protect(n, PROT_NONE); punch(n, 1); }
    *u = (Unit){.packed = own, .size = size, .state = OUT, .since = rounds, .turn = u->turn}; held.out++; held.bytes += size;
    pthread_mutex_unlock(&lock);
    return true;
}

// A unit's packed form, or itself, to the card. With the lock, given up while it's written.
static bool card_put(Unit *u, const uint8_t *from, uint32_t size) {
    static uint8_t copy[UNIT]; uint32_t at = 0;
    while (at < count && places[at]) at++;     // the first, as exFAT keeps room for all before the last
    if (at == count) return false;
    places[at] = 1; memcpy(copy, from, size);
    const uint32_t turn = u->turn;
    pthread_mutex_unlock(&lock);
    static uint32_t since; bool good = pwrite(card, copy, size, (off_t)at * UNIT) == (ssize_t)size;
    if (++since % 64 == 0) { good = !fdatasync(card) && good; posix_fadvise(card, 0, 0, POSIX_FADV_DONTNEED); }   // not kept in memory after all
    pthread_mutex_lock(&lock);
    if (!good || u->turn != turn) { places[at] = 0; if (!good) { perror("pager: the card"); card_full = true; } return false; }   // wanted meanwhile
    u->card = at + 1; u->size = size; held.card++;
    return true;
}
// Goes around all units. Open ones are closed to see whether they're still used; those
// still closed the next time, or after as many times as they've earned, are packed. now: at once.
static pthread_mutex_t visiting = PTHREAD_MUTEX_INITIALIZER;
static uint32_t hand;
static void visit(uint32_t n, bool now) {
    static uint8_t out[UNIT + UNIT / 255 + 32]; Unit *u = &units[n];
    pthread_mutex_lock(&lock);
    if (u->state == OPEN) {
        // Never written at all: nothing to look at.
        protect(n, PROT_NONE);                 // first, or a write in between would count as none
        const off_t data = lseek(file, (off_t)n * UNIT, SEEK_DATA);
        if (data < 0 || data >= (off_t)(n + 1) * UNIT) { if (data >= 0 || errno == ENXIO) { u->state = OUT; held.zero++; } else u->state = WATCHED; }
        else u->state = WATCHED;
    } else if (u->state == WATCHED && (u->calm++ >= u->keep || (now && u->keep < 15))) { u->state = PACKING; u->turn++; }   // not to the card at the same time
    const bool go = u->state == PACKING;
    pthread_mutex_unlock(&lock);
    if (!go) return;
    const bool none = zeros(alias + (size_t)n * UNIT);
    const uint32_t size = none ? 0 : lz_pack(alias + (size_t)n * UNIT, UNIT, out);
    uint8_t *own = !none && size < UNIT / 8 * 7 ? malloc(size) : NULL;
    if (own) memcpy(own, out, size);
    pthread_mutex_lock(&lock);
    if (u->state != PACKING) free(own);        // it was wanted meanwhile
    else if (!none && !own) { u->state = WATCHED; u->calm = 0; u->keep = 15; }   // it doesn't get smaller
    else { u->state = OUT; u->packed = own; u->size = size; u->since = rounds; if (own) { held.out++; held.bytes += size; } else held.zero++; punch(n, 1); }
    pthread_mutex_unlock(&lock);
}
static long code_reads(void) {                 // pages of files that had to be read again, since the start
    FILE *f = fopen("/proc/vmstat", "r"); char line[128]; long n = 0;
    while (f && fgets(line, sizeof line, f)) if (sscanf(line, "pgmajfault %ld", &n) == 1) break;
    if (f) fclose(f);
    return n;
}
static int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000ll + t.tv_nsec / 1000000; }
static long free_mb, truly;                    // with what is reserved; and without, whatever PAGER=2 pretends
// Pages that Mali's own kernel driver has back and keeps for the next time, up to 64 MiB for the device and as many for
// each program. Linux gets them when it's short, but doesn't count them.
static long pooled(void) {
    static char of[2][160] = {"/sys/class/misc/mali0/device/mem_pool_size"}; static int64_t looked; long pages = 0;
    if (!looked || now_ms() - looked > 2000) {     // ours, which is there once the GPU is in use
        glob_t g; char ours[80]; looked = now_ms(); snprintf(ours, sizeof ours, "/sys/kernel/debug/mali0/ctx/%d_*/mem_pool_size", (int)getpid());
        if (!glob(ours, 0, NULL, &g)) { snprintf(of[1], sizeof of[1], "%s", g.gl_pathv[0]); globfree(&g); }
    }
    for (int i = 0; i < 2; i++) { FILE *f = of[i][0] ? fopen(of[i], "r") : NULL; long n = 0; if (f) { if (fscanf(f, "%ld", &n) == 1) pages += n; fclose(f); } }
    return pages / 256;
}
static long available(void) {                  // MiB, for the GPU too: its driver can't have what is reserved for movable pages (CMA)
    FILE *f = fopen("/proc/meminfo", "r"); char line[128]; long all = 0, reserved = 0;
    while (f && fgets(line, sizeof line, f)) if (sscanf(line, "MemAvailable: %ld", &all) != 1) sscanf(line, "CmaFree: %ld", &reserved);
    if (f) fclose(f);
    const long more = pooled();
    free_mb = (all >> 10) + more;
    return truly = ((all - reserved) >> 10) + more;
}
static void visit_next(bool now) { visit(hand, now); if (++hand == count) { hand = 0; rounds++; } }
// Whoever wants more than there is packs something first. Loading a course would otherwise
// be far ahead of the thread below.
// What was wanted least lately, to the card: what is packed for long, and what doesn't get
// smaller. By one thread, and it holds nobody up. Not while the game loads from the card.
static uint32_t hard;                          // units inside that don't get smaller and only wait for the card
static int64_t loading;                        // when it last did, in ms
static void spill(uint32_t n) {
    Unit *u = &units[n];
    pthread_mutex_lock(&lock);
    if (u->state == WATCHED && u->keep == 15 && u->calm >= 1) { if (card_put(u, alias + (size_t)n * UNIT, UNIT)) { u->state = OUT; u->since = rounds; punch(n, 1); } }
    else if (u->state == OUT && u->packed && rounds - u->since > 3 && hard < 8 * 16) {
        uint8_t *was = u->packed; const uint32_t size = u->size;
        if (card_put(u, was, size)) { free(was); u->packed = NULL; held.out--; held.bytes -= size; }
    }
    pthread_mutex_unlock(&lock);
}
static void *spills(void *unused) {
    (void)unused;
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    for (uint32_t n = 0; !card_full; nanosleep(&(struct timespec){0, 20000000}, NULL)) {
        if (!shortage || now_ms() - __atomic_load_n(&loading, __ATOMIC_RELAXED) < 1500) continue;
        for (uint32_t k = 0, was = held.card; k < 256 && held.card < was + 4; k++) { spill(n); n = (n + 1) % count; }
    }
    return NULL;
}
static uint32_t inside(void) { return count - held.out - held.zero - held.card - hard; }
enum { FLOOR = 130 * 16 };                     // a race uses about 100 MiB; with less it would only pack and unpack
static long left;                              // MiB, at the last look
static void make_room(void) {
    // In a race a few come in now and then, which the thread below can deal with.
    if (__atomic_load_n(&room, __ATOMIC_RELAXED) > 0 || __atomic_load_n(&came, __ATOMIC_RELAXED) < 100 || inside() < (left > 40 ? FLOOR : FLOOR / 3)) return;
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    pthread_mutex_lock(&visiting);
    for (uint32_t k = 0, was = held.out + held.zero + held.card; k < count / 4 && held.out + held.zero + held.card < was + 2; k++) visit_next(true);
    pthread_mutex_unlock(&visiting);
    clock_gettime(CLOCK_MONOTONIC, &b); __atomic_fetch_add(&waited, (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + b.tv_nsec - a.tv_nsec), __ATOMIC_RELAXED);
}
extern uint32_t course_loads;                  // native.c
static void *around(void *unused) {
    (void)unused; const bool always = getenv("PAGER") && atoi(getenv("PAGER")) > 1;   // 2: for tests
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    for (uint32_t step = 0;; step++) {
        static uint32_t at_once;
        // What a course draws of itself while it loads takes the GPU 100 MiB more for some seconds, at once, about 15 s
        // after the order. Room for that is made from the order on.
        static uint32_t loads; static int64_t until; const uint32_t orders = __atomic_load_n(&course_loads, __ATOMIC_ACQUIRE);
        if (orders != loads) { loads = orders; until = now_ms() + 25000; }
        // Once around in 10 s; in 3 s when memory gets short.
        if (step % 50 == 0 || shortage) { left = available() - (now_ms() < until ? 100 : 0); if (always && left > 120) left = 120; uint32_t is = 0; for (uint32_t n = 0; n < count; n++) is += units[n].state == WATCHED && units[n].keep == 15; hard = is; __atomic_store_n(&room, (int)(left - 140) * 16, __ATOMIC_RELAXED); at_once = count / (inside() > FLOOR && (left < 40 || (left < 200 && came >= 100)) ? 150 : 500) + 1; shortage = always || left < 300; }
        for (uint32_t k = 0; k < at_once; k++) { pthread_mutex_lock(&visiting); visit_next(false); pthread_mutex_unlock(&visiting); }
        // With nothing left, Linux throws programs' own code out and reads it again and again,
        // and the whole device stands still for minutes. Better to end the game. Other programs starting read much too,
        // so only when memory is short in fact.
        static int64_t looked; static long was; static int bad;
        if (now_ms() - looked >= 1000) {
            __atomic_store_n(&came, 0, __ATOMIC_RELAXED);
            const int64_t t = now_ms(); const long n = code_reads();
            bad = looked && shortage && truly < 100 && (n - was) * 1000 / (t - looked) > 200 ? bad + 1 : 0; looked = t; was = n;
            if (bad == 5) { fprintf(stderr, "pager: the device ran out of memory (%ld MB free, %ld for the GPU), so the game ends here\n", free_mb, left); _exit(3); }
        }
        static uint32_t trimmed; if (shortage && rounds != trimmed) { trimmed = rounds; malloc_trim(0); }   // what went to the card, back to the system
        nanosleep(&(struct timespec){0, 20000000}, NULL);
    }
    return NULL;
}
void pager_start(const char *folder) {
    pthread_t t; char path[700]; snprintf(path, sizeof path, "%s/memory.tmp", folder);
    if (pager_on && (places = calloc(count, 1)) && (card = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)) < 0) { perror(path); card_full = true; }
    if (card >= 0) unlink(path);               // nothing is left of it when the game ends
    if (pager_on && (pthread_create(&t, NULL, around, NULL) || pthread_create(&t, NULL, spills, NULL))) perror("pager: thread");
}
void pager_report(char *out, size_t size) {
    pthread_mutex_lock(&lock);
    snprintf(out, size, "%u MiB open, %u MiB packed in %llu, %u unpacked again, %u MiB on the card, %u read from there; %u touched, waited %u ms", (count - held.out - held.zero - held.card) / 16, held.out / 16, (unsigned long long)(held.bytes >> 20), held.back, held.card / 16, held.from_card, touched, (unsigned)(waited / 1000000));
    pthread_mutex_unlock(&lock);
}

static bool fill_unit(uint8_t *at, const uint8_t *from) {
    if (at < base || at >= base + (size_t)count * UNIT) return false;
    const uint32_t n = (uint32_t)((at - base) / UNIT); Unit *u = &units[n];
    pthread_mutex_lock(&lock);
    if (u->state == OUT) { room--; came++; }
    drop(u); memcpy(alias + (size_t)n * UNIT, from, UNIT);
    if (u->state != OPEN) protect(n, PROT_READ | PROT_WRITE);
    u->state = OPEN; u->calm = 0;
    pthread_mutex_unlock(&lock);
    make_room();
    return true;
}
size_t file_read(uint8_t *to, size_t size, size_t n, FILE *f) {
    if (!pager_on) return fread(to, size, n, f);
    uint8_t *part = malloc(UNIT); size_t done = 0, all = size * n;
    if (!part || !size) { free(part); return 0; }
    if (all >= 4 * UNIT) __atomic_store_n(&loading, now_ms(), __ATOMIC_RELAXED);   // not for the music, read bit by bit
    while (done < all) {                       // by units; whole new ones needn't be unpacked first
        const size_t left = UNIT - (uintptr_t)(to + done) % UNIT, want = all - done < left ? all - done : left, got = fread(part, 1, want, f);
        if (got < UNIT || !fill_unit(to + done, part)) memcpy(to + done, part, got);
        done += got;
        if (got < want) break;
    }
    free(part);
    return done / size;
}
size_t file_write(const uint8_t *from, size_t size, size_t n, FILE *f) {
    if (!pager_on) return fwrite(from, size, n, f);
    uint8_t *part = malloc(UNIT); size_t done = 0, all = size * n;
    if (!part || !size) { free(part); return 0; }
    while (done < all) { const size_t want = all - done < UNIT ? all - done : UNIT; memcpy(part, from + done, want); const size_t put = fwrite(part, 1, want, f); done += put; if (put < want) break; }
    free(part);
    return done / size;
}
