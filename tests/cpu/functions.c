// Whole functions of the game: the compiler's version against the written one, for functions.py.
// Each starts from the same made-up registers and memory. What it calls is a stand-in that notes all
// registers and gives back made-up results. Compared: every call with its registers, then all registers,
// flags and every page of memory that was touched. Also that a written function keeps what the host expects.
// In every second state no word looks like a not-a-number to begin with, and the processor makes only one kind
// of those (FPCR.DN), so that it doesn't matter which operand it came from; see `only_nan`.
#define _GNU_SOURCE
#include "runtime.h"
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct { u32 address; Fn *code; } Entry;
extern const Entry stand_ins[], tested[];      // by address, a zero at the end; written by functions.py
extern const u32 stand_in_count;
u64 host_call(Fn *f, Ctx *c, u8 *m);           // below: 0 if f kept the registers it has to
void found(void);
FN(indirect);

enum { PAGES = (1 << 20) + 16, MOST_PAGES = 2400, MOST_CALLS = 400, LAST = 24 };
enum { ENDED, MANY_PAGES, MANY_CALLS, LONG, STOPPED, WAITS, FAULT };
static const char *const ends[] = {"ended", "many pages", "many calls", "long", "trap", "waits", "fault"};
static u8 *memory_;
static u8 *image[0x20000];                     // the game's own contents, by page
static u64 seed;
static u32 touched[MOST_PAGES], pages, page_limit;
static bool clean;
static u8 seen[PAGES / 8];
static u32 calls, target;
typedef struct { u32 address; u64 sum; Ctx c; } Call;
static Call log_[2][LAST];                     // the last ones
static Call *noted;
static u64 all_calls;
static sigjmp_buf out;

static u64 mix(u64 v) { v = (v ^ v >> 30) * 0xbf58476d1ce4e5b9ull; v = (v ^ v >> 27) * 0x94d049bb133111ebull; return v ^ v >> 31; }
static u32 float_bits(u64 r) {
    static const u32 usual[] = {0, 0x80000000, 0x3f800000, 0xbf800000, 0x3f000000, 0x40000000, 0x7f800000, 0x00000001};
    if (r % 8 == 0) return usual[r >> 8 & 7];
    return (u32)(r >> 32 & 0x807fffff) | (u32)(100 + (r >> 8) % 50) << 23;
}
// What a word may hold: mostly pointers into a few pages and small numbers.
static u32 any_value(u64 r) {
    const u64 q = mix(r);
    switch (r % 16) {
    case 0: case 1: case 2: case 3: case 4: case 5: return 0x20000000 + (u32)(q % 0x8000 & ~3ull);
    case 6: case 7: case 8: return (u32)(q % 9);
    case 9: return (u32)(q % 256) - 128;
    case 10: return 0;
    case 11: return 0x02000000 + (u32)(q % 0xa00000 & ~3ull);
    case 12: return (u32)q;
    default: return float_bits(q);
    }
}
static u32 tame(u32 v) { return clean && (v & 0x7f800000) == 0x7f800000 ? v ^ 0x40000000 : v; }
static u32 value(u64 r) { return tame(any_value(r)); }
static void fill(u8 *at, u32 page) {
    if (page < 0x20000 && image[page]) { memcpy(at, image[page], 4096); return; }
    for (u32 i = 0; i < 1024; i++) put_32(at, i * 4, value(mix(seed ^ ((u64)page << 10 | i))));
}
// The Ctx from before a function that stands in another one. When it stops in there, that's what the Ctx holds.
Ctx *before;
static Ctx *current;
static void stop(int why) {
    if (before) { Ctx was = *before; was.r[1] = current->r[1]; was.reserved = current->reserved; was.reserved_value = current->reserved_value; *current = was; before = NULL; }
    siglongjmp(out, why);
}
static void on_fault(int sig, siginfo_t *info, void *context) {
    (void)context;
    const u64 at = (u64)((u8 *)info->si_addr - memory_);
    if (sig != SIGSEGV || at >= (u64)PAGES << 12 || seen[at >> 15] >> (at >> 12 & 7) & 1) stop(FAULT);
    if (pages == page_limit) stop(MANY_PAGES);
    const u32 page = (u32)(at >> 12);
    if (mprotect(memory_ + ((u64)page << 12), 4096, PROT_READ | PROT_WRITE)) stop(FAULT);
    fill(memory_ + ((u64)page << 12), page);
    seen[page / 8] |= (u8)(1 << page % 8); touched[pages++] = page;
}
static void on_time(int sig) { (void)sig; stop(LONG); }
static void forget(void) {
    for (u32 i = 0; i < pages; i++) { mprotect(memory_ + ((u64)touched[i] << 12), 4096, PROT_NONE); seen[touched[i] / 8] = 0; }
    pages = 0;
}

Fn *lookup(u32 a) {
    for (u32 lo = 0, hi = stand_in_count; lo < hi;) {
        const u32 mid = (lo + hi) / 2;
        if (stand_ins[mid].address == a) return stand_ins[mid].code;
        if (stand_ins[mid].address < a) lo = mid + 1; else hi = mid;
    }
    target = a;
    return indirect;
}
void trap(Ctx *c) { (void)c; stop(STOPPED); }
void unsupported(Ctx *c, u32 a, u32 w) { (void)c; (void)a; (void)w; stop(STOPPED); }
static double made_up(u64 r) { if (r % 32 == 0 && !clean) return NAN; return r % 4 ? lfs_(tame(float_bits(mix(r)))) : (double)(s64)mix(r) * 0x1p-40; }
static u32 waited;
// What every call reaches.
void stand_in(Ctx *c, u8 *m, u32 address) {
    if (address == 2) { if (++waited == 2) stop(WAITS); return; }   // spinning
    if (address == 1) address = target;
    Ctx now = *c; now.thread = NULL;
    const u64 s = sum((const u8 *)&now, sizeof now) ^ address;
    noted[calls % LAST] = (Call){address, s, now};
    all_calls = mix(all_calls ^ s);
    if (++calls == MOST_CALLS) stop(MANY_CALLS);
    const u64 r = mix(seed + calls * 0x9e3779b97f4a7c15ull);
    for (u32 i = 3; i < 7; i++) if (c->r[i] >> 16 == 0x2000 || c->r[i] >> 16 == 0x3000) put_32(m, (c->r[i] & ~3u) + (u32)(mix(r + i) % 16) * 4, value(mix(r + i + 8)));
    for (u32 i = 0; i < 13; i++) if (i != 1 && i != 2) c->r[i] = value(mix(r + 32 + i));
    for (u32 i = 0; i < 14; i++) { c->f[i][0] = made_up(mix(r + 64 + i)); c->f[i][1] = made_up(mix(r + 96 + i)); }
    for (u32 i = 0; i < 8; i++) if (i < 2 || i > 4) c->cr[i] = (u8)(8 >> mix(r + 128 + i) % 3);
    c->ctr = (u32)r; c->ca = r >> 40 & 1;
}
// What native.h puts into the game's functions; functions.py makes `hooks`, which written code goes by. It notes and changes
// all that a call does, and says yes or no.
bool code_moves(uintptr_t low, size_t size, size_t used) { (void)low; (void)size; (void)used; return false; }
void spoil(void);
static bool hooked(u32 which, u64 v) { stand_in(current, memory_, 16 + which); const bool r = mix(all_calls = mix(all_calls ^ v)) & 1; spoil(); return r; }
void jobs_look(Ctx *c) { hooked(0, c != current); }
void jobs_help(Ctx *c, u8 *m, u32 self) { hooked(1, (u64)(c != current || m != memory_) << 32 | self); }
void jobs_queue_done(Ctx *c) { hooked(2, c != current); }
void jobs_ending(Ctx *c, u8 *m, u32 self) { hooked(3, (u64)(c != current || m != memory_) << 32 | self); }
bool panel_stands(u8 *m, u32 animation) { return hooked(4, (u64)(m != memory_) << 32 | animation); }
#define V8(F) F(0) F(1) F(2) F(3) F(4) F(5) F(6) F(7)
__asm__(".text\n.global spinning\nspinning:\nmov w17,#2\nb stub\n.global indirect\nindirect:\nmov w17,#1\n.global stub\nstub:\n"
    "stp x29,x30,[sp,#-16]!\nmov w2,w17\nbl stand_in\nldr x17,=0xdeadbeefdeadbeef\n"
    // All that a call may change does.
    ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16\nmov x\\n,x17\n.endr\n"
    ".irp n,0,1,2,3,4,5,6,7,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\nfmov d\\n,x17\n.endr\n"
    "cmp x17,#0\nldp x29,x30,[sp],#16\nret\n.ltorg\n"
    ".global spoil\nspoil:\nldr x17,=0xdeadbeefdeadbeef\n.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16\nmov x\\n,x17\n.endr\n"
    ".irp n,0,1,2,3,4,5,6,7,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\nfmov d\\n,x17\n.endr\nret\n.ltorg\n"
    ".global found\nfound:\nstp x29,x30,[sp,#-32]!\nstp x0,x1,[sp,#16]\nmov w0,w16\nbl lookup\nmov x16,x0\nldp x0,x1,[sp,#16]\nldp x29,x30,[sp],#32\nbr x16\n"
    ".global host_call\nhost_call:\n"
    "stp x29,x30,[sp,#-176]!\nstp x19,x20,[sp,#16]\nstp x21,x22,[sp,#32]\nstp x23,x24,[sp,#48]\nstp x25,x26,[sp,#64]\nstp x27,x28,[sp,#80]\n"
    "stp d8,d9,[sp,#96]\nstp d10,d11,[sp,#112]\nstp d12,d13,[sp,#128]\nstp d14,d15,[sp,#144]\nmov x3,x0\nmov x29,sp\nstr x29,[sp,#160]\n"
    ".irp n,19,20,21,22,23,24,25,26,27,28\nmov x\\n,#\\n\n.endr\n.irp n,8,9,10,11,12,13,14,15\nfmov d\\n,#\\n\n.endr\n"
    "mov x0,x1\nmov x1,x2\nblr x3\n"
    "mov x0,sp\neor x0,x0,x29\nldr x1,[sp,#160]\neor x1,x1,x29\norr x0,x0,x1\n"
    ".irp n,19,20,21,22,23,24,25,26,27,28\nsub x1,x\\n,#\\n\norr x0,x0,x1\n.endr\n"
    ".irp n,8,9,10,11,12,13,14,15\nfmov d0,#\\n\nfmov x1,d0\nfmov x2,d\\n\neor x1,x1,x2\norr x0,x0,x1\n.endr\n"
    "ldp d8,d9,[sp,#96]\nldp d10,d11,[sp,#112]\nldp d12,d13,[sp,#128]\nldp d14,d15,[sp,#144]\n"
    "ldp x19,x20,[sp,#16]\nldp x21,x22,[sp,#32]\nldp x23,x24,[sp,#48]\nldp x25,x26,[sp,#64]\nldp x27,x28,[sp,#80]\nldp x29,x30,[sp],#176\nret\n");

typedef struct { Ctx c; int end; u64 broken, calls_sum; u32 calls, pages, touched[MOST_PAGES]; u8 memory[MOST_PAGES][4096]; } Run;
// The written one gets more room: the compiler may leave out or move a load, so the two needn't reach a limit together.
static void run(Run *r, Fn *f, u32 room) {
    page_limit = MOST_PAGES / 4 * room;
    memset(&r->c, 0, sizeof r->c);
    Ctx *c = &r->c; c->reserved = 1; c->core = (u32)(seed % 3);
    for (u32 i = 0; i < 32; i++) {
        c->r[i] = value(mix(seed + 1000 + i));
        c->f[i][0] = made_up(mix(seed + 1100 + i)); c->f[i][1] = made_up(mix(seed + 1200 + i));
        if (i > 2 && i < 6 && seed % 4) c->r[i] = 0x20000000 + (u32)(mix(seed + 1300 + i) % 0x8000 & ~15ull);
    }
    c->r[1] = 0x30008000;
    for (u32 i = 0; i < 8; i++) c->cr[i] = (u8)(8 >> mix(seed + 1400 + i) % 3);
    c->ca = seed >> 20 & 1; c->lr = 0x02001234; c->ctr = (u32)(mix(seed + 1500) % 5);
    c->spins = seed >> 21 & 1 ? 1023 : 0;                    // the first one waits
    calls = 0; waited = 0; all_calls = 0; r->broken = 0; before = NULL; current = c;
    const struct itimerval on = {{0, 0}, {room / 4, room == 4 ? 0 : 200000}}, off = {{0, 0}, {0, 0}};
    r->end = sigsetjmp(out, 1);
    if (!r->end) { setitimer(ITIMER_REAL, &on, NULL); r->broken = host_call(f, c, memory_); }
    setitimer(ITIMER_REAL, &off, NULL);
    r->calls = calls; r->calls_sum = all_calls; r->pages = pages;
    memcpy(r->touched, touched, pages * 4);
    for (u32 i = 0; i < pages; i++) memcpy(r->memory[i], memory_ + ((u64)touched[i] << 12), 4096);
    forget();
}
static const u8 *page_of(const Run *r, u32 page) {
    static u8 first[4096];
    for (u32 i = 0; i < r->pages; i++) if (r->touched[i] == page) return r->memory[i];
    fill(first, page);
    return first;
}
static Run a, b;
static u32 differences(const Ctx *x, const Ctx *y, bool say) {
    u32 n = 0;
#define DIFF(name, i, p, q) if ((p) != (q)) { n++; if (say) printf("    %s%u: %llx, written %llx\n", name, i, (unsigned long long)(p), (unsigned long long)(q)); }
    for (u32 i = 0; i < 32; i++) { DIFF("r", i, x->r[i], y->r[i]) DIFF("f", i, BITS(x->f[i][0]), BITS(y->f[i][0])) DIFF("ps", i, BITS(x->f[i][1]), BITS(y->f[i][1])) }
    for (u32 i = 0; i < 8; i++) DIFF("cr", i, x->cr[i], y->cr[i])
    DIFF("lr", 0, x->lr, y->lr) DIFF("ctr", 0, x->ctr, y->ctr) DIFF("ca", 0, x->ca, y->ca) DIFF("spins", 0, x->spins, y->spins) DIFF("reserved", 0, x->reserved, y->reserved) DIFF("reserved", 1, x->reserved_value, y->reserved_value)
    return n;
}
// Whether all that differs is which not-a-number came out: the compiler may swap the operands of a sum,
// and its sign and digits come from the first one.
static bool nan32(u32 v) { return (v & 0x7fffffff) > 0x7f800000; }
static bool nan64(u64 v) { return (v & ~0ull >> 1) > 0x7ffull << 52; }
static u32 other(const Ctx *x, const Ctx *y) {
    Ctx p = *x, q = *y;
    for (u32 i = 0; i < 32; i++) if (nan32(p.r[i]) && nan32(q.r[i])) p.r[i] = q.r[i] = 0;   // read back from memory
    for (u32 i = 0; i < 64; i++) if (nan64(BITS(p.f[i / 2][i % 2])) && nan64(BITS(q.f[i / 2][i % 2]))) p.f[i / 2][i % 2] = q.f[i / 2][i % 2] = 0;
    return differences(&p, &q, false);
}
static bool only_nan(void) {
    if (a.end != b.end || b.broken || a.calls != b.calls) return false;
    if (a.calls_sum != b.calls_sum) {
        if (a.calls > LAST) return false;
        for (u32 i = 0; i < a.calls; i++) if (log_[0][i].address != log_[1][i].address || other(&log_[0][i].c, &log_[1][i].c)) return false;
    }
    if (other(&a.c, &b.c)) return false;
    for (const Run *r = &a; r; r = r == &a ? &b : NULL)
        for (u32 i = 0; i < r->pages; i++) {
            static u8 p[4096]; memcpy(p, page_of(&a, r->touched[i]), 4096); const u8 *q = page_of(&b, r->touched[i]);
            for (u32 k = 0; k < 4096; k += 4) if (memcmp(p + k, q + k, 4) && !(nan32(get_32(p, k)) && nan32(get_32(q, k))) && !(nan64(get_64(p, k & ~7u)) && nan64(get_64(q, k & ~7u)))) return false;
        }
    return true;
}
// Whether both did the same; prints what not.
static bool same(u32 address, bool say) {
    bool good = true;
#define BAD(...) do { good = false; if (!say) return false; printf(__VA_ARGS__); } while (0)
    if (a.end != b.end) BAD("  %08x seed %llu: %s after %u calls, written %s after %u\n", address, (unsigned long long)seed, ends[a.end], a.calls, ends[b.end], b.calls);
    if (b.broken) BAD("  %08x seed %llu: the host's registers aren't kept\n", address, (unsigned long long)seed);
    if (a.calls_sum != b.calls_sum) {
        BAD("  %08x seed %llu: %u calls, written %u, or with other registers\n", address, (unsigned long long)seed, a.calls, b.calls);
        const u32 n = a.calls < b.calls ? a.calls : b.calls;
        for (u32 i = n > LAST ? n - LAST : 0; i < n; i++) if (log_[0][i % LAST].sum != log_[1][i % LAST].sum) { printf("    call %u to %08x, written %08x\n", i, log_[0][i % LAST].address, log_[1][i % LAST].address); differences(&log_[0][i % LAST].c, &log_[1][i % LAST].c, true); break; }
    }
    if (differences(&a.c, &b.c, false)) { BAD("  %08x seed %llu: registers, %s\n", address, (unsigned long long)seed, ends[a.end]); differences(&a.c, &b.c, true); }
    for (const Run *r = &a; r; r = r == &a ? &b : NULL)
        for (u32 i = 0; i < r->pages; i++) {
            const u8 *p = page_of(&a, r->touched[i]), *q = page_of(&b, r->touched[i]);
            if (!memcmp(p, q, 4096)) continue;
            BAD("  %08x seed %llu: memory\n", address, (unsigned long long)seed);
            for (u32 k = 0, n = 0; k < 4096 && n < 6; k += 4) if (memcmp(p + k, q + k, 4)) { printf("    %08x: %08x, written %08x\n", r->touched[i] << 12 | k, get_32(p, k), get_32(q, k)); n++; }
            return false;
        }
    return good;
}

// Written functions call each other directly. Here all of those calls go to the stand-ins.
typedef struct { u32 address, at; } Start;
static int by_place(const void *p, const void *q) { const u32 x = ((const Start *)p)->at, y = ((const Start *)q)->at; return x < y ? -1 : x > y; }
static void cut(const char *path) {
    u64 h[9]; FILE *f = fopen(path, "rb");
    if (!f || fread(h, 8, 9, f) != 9) exit(1);
    const u32 n = (u32)h[6]; Start *s = malloc(n * sizeof *s);
    if (fread(s, sizeof *s, n, f) != n) exit(1);
    fclose(f);
    qsort(s, n, sizeof *s, by_place);
    const u32 size = (u32)(h[5] - h[8]);
    u8 *code = (u8 *)(uintptr_t)written_at(s[0].address) - s[0].at;
    if (mprotect(code, size, PROT_READ | PROT_WRITE)) { perror("mprotect"); exit(1); }
    for (u32 i = 0, own = 0; i < size; i += 4) {
        while (own + 1 < n && s[own + 1].at <= i) own++;
        u32 *w = (u32 *)(void *)(code + i);
        if (*w >> 26 != 5 && *w >> 26 != 0x25) continue;
        const Start key = {0, i + (u32)((s32)(*w << 6) >> 4)}, *to = bsearch(&key, s, n, sizeof *s, by_place);
        if (!to || (to == &s[own] && *w >> 26 == 5)) continue;                 // a loop to its own start
        const intptr_t way = (intptr_t)lookup(to->address & ~1u) - (intptr_t)w;
        *w = (*w & 0xfc000000) | ((u32)(way >> 2) & 0x3ffffff);
    }
    // What finds a function by its address stands before the first one.
    // Its table stays empty, for those that look in it themselves.
    if (s[0].at) {
        const u32 *w = (const u32 *)(void *)code;
        const u32 pages = (w[0] >> 29 & 3) | (w[0] >> 5 & 0x7ffff) << 2, table = (pages << 12) + (w[1] >> 10 & 0xfff);
        memset(code + table + 8, 0, size - table - 8);
    }
    if (s[0].at) *(u32 *)(void *)code = 0x14000000 | ((u32)(((intptr_t)found - (intptr_t)code) >> 2) & 0x3ffffff);
    if (mprotect(code, size, PROT_READ | PROT_EXEC)) { perror("mprotect"); exit(1); }
    __builtin___clear_cache((char *)code, (char *)code + size);
}

int main(int argc, char **argv) {
    if (argc < 5) return fprintf(stderr, "usage: %s <written code> <image.bin> <first seed> <seeds> [function]\n", argv[0]), 2;
    FILE *f = fopen(argv[2], "rb");
    u32 h[3]; static u8 whole[16 << 20]; const size_t size = f ? fread(whole, 1, sizeof whole, f) : 0;
    u64 head[5]; FILE *file = fopen(argv[1], "rb");
    if (!size || !file || fread(head, 8, 5, file) != 5 || !written_load(argv[1], sum(whole, size), head[4])) return 2;   // any list of those done by hand
    fclose(file);
    cut(argv[1]);
    for (size_t at = 0; at + 12 <= size; at += h[2]) {
        memcpy(h, whole + at, 12); at += 12;
        for (u32 i = 0; i < h[2]; i++) { u8 **p = &image[(h[0] + i) >> 12]; if (!*p) *p = calloc(1, 4096); (*p)[(h[0] + i) & 4095] = whole[at + i]; }
    }
    memory_ = mmap((void *)0x1000000000, (u64)PAGES << 12, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (memory_ == MAP_FAILED) return perror("mmap"), 1;
    static u8 alternate[1 << 16];
    sigaltstack(&(stack_t){.ss_sp = alternate, .ss_size = sizeof alternate}, NULL);
    struct sigaction s = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigaction(SIGSEGV, &s, NULL); sigaction(SIGBUS, &s, NULL); sigaction(SIGILL, &s, NULL); sigaction(SIGTRAP, &s, NULL);
    signal(SIGALRM, on_time);
    const u64 first = strtoull(argv[3], NULL, 0), seeds = strtoull(argv[4], NULL, 0);
    const u32 only = argc > 5 ? (u32)strtoul(argv[5], NULL, 16) : 0;
    u32 functions = 0, left = 0, wrong = 0, in_nan = 0, states = 0, by_end[7] = {0}, ended = 0;
    for (const Entry *t = tested; t->code; t++) {
        if (only && t->address != only) continue;
        Fn *g = written_at(t->address);
        if (!g) g = written_at(t->address | 1);
        if (!g) { left++; continue; }
        functions++;
        bool bad = false, worse = false, whole_run = false;
        for (seed = first; seed < first + seeds; seed++) {
            const u64 mine = seed; clean = mine & 1; seed = mix(mine * 0x10001 + t->address) >> 8;
            noted = log_[0]; run(&a, t->code, 1);
            noted = log_[1]; run(&b, g, 4);
            states++; by_end[a.end]++;
            if (a.end == MANY_PAGES || a.end == LONG) { seed = mine; continue; }   // cut anywhere: nothing to compare
            if (a.end == ENDED) whole_run = true;
            if (!same(t->address, false)) {
                const bool nan = only_nan();
                if (!bad || (!worse && !nan)) { printf("%smismatch %08x, %sstate %llu\n", nan ? "NaN " : "", t->address, clean ? "clean " : "", (unsigned long long)mine); same(t->address, true); }
                bad = true; if (!nan) worse = true;
            }
            seed = mine;
        }
        wrong += bad; in_nan += bad && !worse; ended += whole_run;
    }
    printf("functions %u, not written %u, wrong %u, of those only in a NaN %u, ran to their end in some state %u, states %u:", functions, left, wrong, in_nan, ended, states);
    for (u32 i = 0; i < 7; i++) printf(" %s %u%s", ends[i], by_end[i], i < 6 ? "," : "\n");
    return 0;
}
