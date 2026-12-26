#define _GNU_SOURCE
// Guest memory, the code lookup and the system's heaps.
#include "runtime.h"
#include "pager.h"
#include <sys/mman.h>
#include <unistd.h>

u8 *memory;
bool verbose;
extern const u32 entry_count;
extern const struct { u32 address; Fn *code; } entries[];
extern const u32 hand_count; extern const u64 hand_sum;
extern const struct { u32 address; Fn *game; } hand[];   // functions done by hand; an odd address stands for the game's own
extern const struct { u32 address; const char *library, *name; } import_names[];

// One bit per code word, with a running count, finds an entry's index.
enum { CODE_BASE = 0x02000000 };
static u32 code_words;                         // a whole number of 64s
static u64 *present;
static u32 *before;
static u32 first_import;
FN(runtime_alarm_thread);
FN(runtime_ax_thread);
FN(runtime_nothing);
FN(runtime_error_show);
FN(runtime_error_hide);
FN(runtime_error_shown);
FN(runtime_error_state);
FN(runtime_movie_open);
FN(runtime_movie_seek);
FN(runtime_movie_time);
FN(runtime_movie_close);

static void map(u32 at, u32 size) {
    if (mprotect(memory + at, size, PROT_READ | PROT_WRITE)) { perror("mprotect"); exit(1); }
}

KEPT static u32 system_next = 0xe8000000u;
u32 system_alloc(u32 size, u32 align) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    u32 at = (system_next + align - 1) & -align;
    system_next = at + size;
    pthread_mutex_unlock(&lock);
    if (system_next > 0xec000000u) { fprintf(stderr, "out of system memory\n"); exit(1); }
    return at;
}

u32 import_address(const char *name) {
    for (int i = 0; import_names[i].address; i++)
        if (!strcmp(import_names[i].name, name)) return import_names[i].address;
    return 0;
}

#ifdef CALL_PROFILE
enum { NOTES = 1 << 20 };
static struct { u64 key, n; } notes[NOTES];
void call_notes_write(void) {
    FILE *f = fopen("calls.txt", "w");
    for (u32 i = 0; f && i < NOTES; i++) if (notes[i].n) fprintf(f, "%08x %08x %llu\n", (u32)(notes[i].key >> 32) - 4, (u32)notes[i].key, (unsigned long long)notes[i].n);
    if (f) fclose(f);
}
void call_note(u32 site, u32 to) {
    u64 key = (u64)site << 32 | to;
    for (u32 i = (u32)(key * 0x9e3779b97f4a7c15u >> 44);; i = (i + 1) % NOTES) {
        u64 k = __atomic_load_n(&notes[i].key, __ATOMIC_RELAXED);
        if (!k && __atomic_compare_exchange_n(&notes[i].key, &k, key, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) k = key;
        if (k == key) { __atomic_fetch_add(&notes[i].n, 1, __ATOMIC_RELAXED); return; }
    }
}
#endif
static Fn *code_at(u32 a) {
    Fn *written = written_at(a);
    if (written) return written;
    u32 word = (a - CODE_BASE) / 4;
    if (word < code_words && present[word / 64] >> (word % 64) & 1)
        return entries[before[word / 64] + (u32)__builtin_popcountll(present[word / 64] & ((1ull << word % 64) - 1))].code;
    if (a == 0xfffffff0u) return runtime_alarm_thread;
    if (a == 0xfffffff4u) return runtime_ax_thread;
    if (a == 0xfffffff8u) return runtime_nothing;
    if (a == 0xffffffd0u) return runtime_error_show;
    if (a == 0xffffffd4u) return runtime_error_hide;
    if (a == 0xffffffd8u) return runtime_error_shown;
    if (a == 0xffffffdcu) return runtime_error_state;
    if (a == 0xffffffe0u) return runtime_movie_open;
    if (a == 0xffffffe4u) return runtime_movie_seek;
    if (a == 0xffffffe8u) return runtime_movie_time;
    if (a == 0xffffffecu) return runtime_movie_close;
    if (a >= 0xc0000000u)
        for (u32 lo = first_import, hi = entry_count; lo < hi;) {
            u32 mid = (lo + hi) / 2;
            if (entries[mid].address == a) return entries[mid].code;
            if (entries[mid].address < a) lo = mid + 1; else hi = mid;
        }
    fprintf(stderr, "call to %08x, which is not a function\n", a);
    __builtin_trap();                          // the fault handler prints where from
}
// A picture makes over 20,000 of these calls, mostly to the same functions. Their
// addresses are kept with where the code is from here, in one word so that threads can share it.
Fn *lookup(u32 a) {
    static u64 known[4096];
    u64 *at = &known[(a >> 2 ^ a >> 14) & 4095], k = __atomic_load_n(at, __ATOMIC_RELAXED);
    if (k && k >> 32 == a) return (Fn *)((intptr_t)lookup + (s32)k);
    Fn *f = code_at(a);
    __atomic_store_n(at, (u64)a << 32 | (u32)((intptr_t)f - (intptr_t)lookup), __ATOMIC_RELAXED);
    return f;
}

// --- heaps: blocks are kept here, not in guest memory ---

typedef struct Block { u32 at, size; struct Block *next; } Block;
typedef struct Heap {
    struct Heap *next;
    u32 base, size, used, peak;
    bool frame;
    u32 head, tail;                            // frame heaps
    Block *blocks;                             // expanded heaps, by address
} Heap;
KEPT static Heap *heaps;
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
KEPT static u32 default_heap, mem1_heap, foreground_heap;

static Heap *find(u32 handle) {
    for (Heap *h = heaps; h; h = h->next) if (h->base == handle) return h;
    return NULL;
}
static u32 create(u32 base, u32 size, bool frame) {
    u32 end = (base + size) & ~3u;
    base = (base + 3) & ~3u;
    Heap *h = kept_alloc(sizeof *h);
    *h = (Heap){heaps, base, end - base, 0, 0, frame, base + 64, end, NULL};
    heaps = h;
    return base;
}
static u32 up(u32 v, u32 a) { return (v + a - 1) & -a; }
static void took(Heap *h, u32 size) { h->used += size; if (h->used > h->peak) h->peak = h->used; }

// Finds room for `size`; returns its address and the block before it.
static u32 place(Heap *h, u32 size, s32 align, Block ***link) {
    bool from_top = align < 0;
    u32 a = (u32)(from_top ? -align : align), found = 0;
    if (a < 4) a = 4;
    u32 at = h->base + 64;                     // where the console keeps the heap's header
    for (Block **l = &h->blocks;; l = &(*l)->next) {
        u32 end = *l ? (*l)->at : h->base + h->size;
        u32 p = from_top ? (end - size) & -a : up(at, a);
        if (end >= size && p >= at && p <= end && end - p >= size) {
            found = p; *link = l;
            if (!from_top) return found;
        }
        if (!*l) return found;
        at = (*l)->at + (*l)->size;
    }
}
static u32 heap_alloc(u32 handle, u32 size, s32 align) {
    pthread_mutex_lock(&heap_lock);
    Heap *h = find(handle);
    u32 at = 0;
    size = up(size ? size : 1, 4);
    if (h && h->frame) {
        u32 a = (u32)(align < 0 ? -align : align);
        if (a < 4) a = 4;
        if (align >= 0) {
            u32 p = up(h->head, a);
            if (p <= h->tail && h->tail - p >= size) { at = p; h->head = p + size; }
        } else if (h->tail - h->head >= size && ((h->tail - size) & -a) >= h->head)
            at = h->tail = (h->tail - size) & -a;
        h->used = h->size - (h->tail - h->head);
        took(h, 0);
    } else if (h) {
        Block **link;
        at = place(h, size, align, &link);
        if (at) {
            Block *b = kept_alloc(sizeof *b);
            *b = (Block){at, size, *link};
            *link = b;
            took(h, size);
        }
    }
    pthread_mutex_unlock(&heap_lock);
    if (!at) fprintf(stderr, "heap %08x: no room for %u bytes\n", handle, size);
    return at;
}
static void heap_free(u32 handle, u32 p) {
    if (!p) return;
    pthread_mutex_lock(&heap_lock);
    Heap *h = find(handle);
    for (Block **l = h ? &h->blocks : NULL; l && *l; l = &(*l)->next)
        if ((*l)->at == p) {
            Block *b = *l;
            *l = b->next; h->used -= b->size;
            kept_free(b, sizeof *b);
            break;
        }
    pthread_mutex_unlock(&heap_lock);
}
static void destroy(u32 handle) {
    pthread_mutex_lock(&heap_lock);
    for (Heap **l = &heaps; *l; l = &(*l)->next)
        if ((*l)->base == handle) {
            Heap *h = *l;
            *l = h->next;
            for (Block *b = h->blocks, *n; b; b = n) { n = b->next; kept_free(b, sizeof *b); }
            kept_free(h, sizeof *h);
            break;
        }
    pthread_mutex_unlock(&heap_lock);
}
u32 default_alloc(u32 size, s32 align) { return heap_alloc(default_heap, size, align); }
void default_free(u32 p) { heap_free(default_heap, p); }

void heaps_report(void) {
    pthread_mutex_lock(&heap_lock);
    fprintf(stderr, "heaps (MiB):\n");
    for (Heap *h = heaps; h; h = h->next)
        fprintf(stderr, "  %08x %s size %7.1f used %7.1f peak %7.1f\n", h->base, h->frame ? "frame" : "exp  ",
                h->size / 1048576., h->used / 1048576., h->peak / 1048576.);
    pthread_mutex_unlock(&heap_lock);
}

FN(coreinit_MEMAllocFromDefaultHeap) { (void)m; RET(heap_alloc(default_heap, A(0), 64)); }
FN(coreinit_MEMAllocFromDefaultHeapEx) { (void)m; RET(heap_alloc(default_heap, A(0), (s32)A(1))); }
FN(coreinit_MEMFreeToDefaultHeap) { (void)m; heap_free(default_heap, A(0)); }
FN(coreinit_MEMGetBaseHeapHandle) { (void)m; RET(A(0) == 0 ? mem1_heap : A(0) == 1 ? default_heap : A(0) == 8 ? foreground_heap : 0); }
FN(coreinit_MEMCreateExpHeapEx) { (void)m; pthread_mutex_lock(&heap_lock); u32 h = create(A(0), A(1), false); pthread_mutex_unlock(&heap_lock); RET(h); }
FN(coreinit_MEMCreateFrmHeapEx) { (void)m; pthread_mutex_lock(&heap_lock); u32 h = create(A(0), A(1), true); pthread_mutex_unlock(&heap_lock); RET(h); }
FN(coreinit_MEMDestroyExpHeap) { (void)m; destroy(A(0)); }
FN(coreinit_MEMDestroyFrmHeap) { (void)m; destroy(A(0)); }
FN(coreinit_MEMAllocFromExpHeapEx) { (void)m; RET(heap_alloc(A(0), A(1), (s32)A(2))); }
FN(coreinit_MEMAllocFromFrmHeapEx) { (void)m; RET(heap_alloc(A(0), A(1), (s32)A(2))); }
FN(coreinit_MEMFreeToExpHeap) { (void)m; heap_free(A(0), A(1)); }
FN(coreinit_MEMGetTotalFreeSizeForExpHeap) {
    (void)m;
    pthread_mutex_lock(&heap_lock);
    Heap *h = find(A(0));
    u32 left = h ? h->size - 64 - h->used : 0;
    pthread_mutex_unlock(&heap_lock);
    RET(left);
}
FN(coreinit_MEMGetAllocatableSizeForExpHeapEx) {
    (void)m;
    pthread_mutex_lock(&heap_lock);
    Heap *h = find(A(0));
    s32 align = (s32)A(1);
    u32 a = (u32)(align < 0 ? -align : align), best = 0;
    if (a < 4) a = 4;
    if (h) {
        u32 at = h->base + 64;
        for (Block *b = h->blocks;; b = b->next) {
            u32 end = b ? b->at : h->base + h->size, p = up(at, a);
            if (p < end && end - p > best) best = end - p;
            if (!b) break;
            at = b->at + b->size;
        }
    }
    pthread_mutex_unlock(&heap_lock);
    RET(best & ~3u);
}

// MiB of a range in pages that hold anything but zeros.
double memory_in_use(u32 at, u32 size) {
    FILE *f = fopen("/proc/self/pagemap", "rb");
    static u64 page[4096];
    u64 n = 0;
    if (!f) return 0;
    fseeko(f, (off_t)((uintptr_t)(memory + at) / 4096 * 8), SEEK_SET);
    for (u32 left = size / 4096; left;) {
        size_t want = left < 4096 ? left : 4096, got = fread(page, 8, want, f);
        if (!got) break;
        for (size_t i = 0; i < got; i++) {
            if (!(page[i] >> 62)) continue;
            const u64 *w = (const u64 *)(memory + at + ((size / 4096 - left) + i) * 4096);
            size_t k = 0;
            while (k < 512 && !w[k]) k++;
            n += k < 512;
        }
        left -= (u32)got;
    }
    fclose(f);
    return (double)n * 4096 / 1048576;
}

enum { FONT = 0xf8000000u, FONT_MOST = 0x01000000 };
static u32 font_size;
FN(coreinit_OSGetSharedData) {                 // which of four fonts, 0, where to put its address and size
    if (A(0) > 3 || !font_size) { RET(0); return; }
    S32(A(2), FONT); S32(A(3), font_size);
    RET(1);
}
static Fn *entry_code(u32 i, u32 *address) {
    const bool own = i >= entry_count;
    *address = own ? hand[i - entry_count].address | 1 : entries[i].address;
    return own ? hand[i - entry_count].game : entries[i].code;
}
static void written_init(const char *path, const char *image) {
    FILE *f = fopen(image, "rb");
    if (!f || fseek(f, 0, SEEK_END)) { perror(image); exit(1); }
    const size_t size = (size_t)ftell(f); u8 *all = malloc(size);
    rewind(f);
    if (!all || fread(all, 1, size, f) != size) { perror(image); exit(1); }
    fclose(f);
    if (written_load(path, sum(all, size), hand_sum)) { written_join(entry_count + hand_count, entry_code); if (large_pages()) written_pages(); }
#ifdef WRITTEN_ONLY
    else { fprintf(stderr, "This program has none of the game's code in it and needs that file: `mk8-redux setup` makes it.\n"); exit(1); }
    for (u32 i = 0; i < first_import; i++) if (!written_at(entries[i].address) && !written_at(entries[i].address | 1)) { fprintf(stderr, "written code %s: lacks %08x, which this program hasn't got either\n", path, entries[i].address); exit(1); }
#endif
    free(all);
}
void memory_init(const char *path) {
    memory = mmap((void *)0x1000000000, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);   // always there, for states
    if (memory != (u8 *)0x1000000000) { perror("reserving 4 GiB of address space"); exit(1); }
    // 2 MiB pages: 3 % faster on the RG DS, but 150 MiB more that a 1 GiB device hasn't got.
    madvise(memory, 1ull << 32, (u64)sysconf(_SC_PHYS_PAGES) * (u64)sysconf(_SC_PAGESIZE) >= 2ull << 30 ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
    if (!pager_map(memory + 0x10000000, 0x40000000)) map(0x10000000, 0x40000000);               // the game's 1 GiB
    map(0xc0000000, 0x00020000);               // imported data
    map(0xe0000000, 0x02800000);               // foreground heap
    map(0xe8000000, 0x04000000);               // the runtime's own
    map(0xf4000000, 0x02000000);               // MEM1

    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    u32 head[3], end = 0x10000000;
    while (fread(head, 4, 3, f) == 3) {
        if (head[0] < 0x10000000) map(head[0] & ~0xfffu, up((head[0] & 0xfff) + head[1], 0x1000));   // code, read as data in places
        if (head[2] && file_read(memory + head[0], 1, head[2], f) != head[2]) { fprintf(stderr, "%s: cut short\n", path); exit(1); }
        if (head[0] >= 0x10000000 && head[0] < 0x50000000 && head[0] + head[1] > end) end = head[0] + head[1];
    }
    fclose(f);
    for (u32 i = 0; i < entry_count && entries[i].address < 0x10000000; i++) code_words = up((entries[i].address - CODE_BASE) / 4 + 1, 64);
    present = calloc(code_words / 64, sizeof *present);
    before = calloc(code_words / 64, sizeof *before);
    if (!present || !before) { perror("calloc"); exit(1); }
    for (u32 i = 0; i < entry_count; i++) {
        u32 word = (entries[i].address - CODE_BASE) / 4;
        if (word < code_words) { present[word / 64] |= 1ull << word % 64; first_import = i + 1; }
    }
    for (u32 i = 1; i < code_words / 64; i++) before[i] = before[i - 1] + (u32)__builtin_popcountll(present[i - 1]);

    const char *slash = strrchr(path, '/'), *written = getenv("WRITTEN");
#ifdef WRITTEN_ONLY
    char beside[4096]; snprintf(beside, sizeof beside, "%.*swritten.bin", slash ? (int)(slash + 1 - path) : 0, path);
    if (!written) written = beside;
#endif
    if (written) written_init(written, path);

    // The console's own font, which messages are written in; ours is any TrueType
    // font, next to the image.
    char font[4096];
    snprintf(font, sizeof font, "%.*sfont.ttf", slash ? (int)(slash + 1 - path) : 0, path);
    if ((f = fopen(font, "rb"))) { map(FONT, FONT_MOST); font_size = (u32)fread(memory + FONT, 1, FONT_MOST, f); fclose(f); }
    if (!font_size) fprintf(stderr, "%s: no font, so messages will be empty\n", font);

    // Imported variables that hold functions point at the import itself.
    for (const char *const *n = (const char *const[]){"MEMAllocFromDefaultHeap", "MEMAllocFromDefaultHeapEx", "MEMFreeToDefaultHeap", 0}; *n; n++)
        put_32(memory, import_address(*n), import_address(*n));
    put_32(memory, import_address("__gh_FOPEN_MAX"), 100);

    end = up(end, 0x1000);
    default_heap = create(end, 0x50000000 - end, false);
    mem1_heap = create(0xf4000000, 0x02000000, true);
    foreground_heap = create(0xe0000000, 0x02800000, true);
}
