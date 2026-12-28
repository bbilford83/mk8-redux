#define _GNU_SOURCE
// The smaller system libraries, and the program's start.
#include "runtime.h"
#include "screen.h"
#include "pager.h"
void gx2_counts(u64 *f, u64 *d, u64 *v);
#include <signal.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <ucontext.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

extern const u32 program_entry;
extern const struct { u32 address; const char *library, *name; } import_names[];
void kernel_init(void);
void kernel_start_alarms(u32 address);
void fs_init(const char *content, const char *save);

void missing_import(Ctx *c, const char *library, const char *name) {
    static const char *seen[2048];
    static int count;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    bool found = false;
    for (int i = 0; i < count && !found; i++) found = seen[i] == name;
    if (!found && count < 2048) { seen[count++] = name; fprintf(stderr, "not written yet: %s %s (from %08x)\n", library, name, c->lr); }
    pthread_mutex_unlock(&lock);
    c->r[3] = 0;
}
void unsupported(Ctx *c, u32 at, u32 word) { (void)c; fprintf(stderr, "unsupported instruction %08x at %08x\n", word, at); __builtin_trap(); }
void trap(Ctx *c) { (void)c; fprintf(stderr, "the game stopped itself\n"); __builtin_trap(); }

// printf with the arguments in registers, then the caller's stack (or a va_list).
void format_guest(char *out, size_t size, Ctx *c, u8 *m, u32 fmt, int next, u32 va) {
    u32 gpr = va ? m[va] : (u32)next, fpr = va ? m[va + 1] : 0;
    u32 stack = va ? L32(va + 4) : c->r[1] + 8, saved = va ? L32(va + 8) : 0;
    size_t n = 0;
    for (const char *p = STR(fmt); *p && n + 1 < size; p++) {
        if (*p != '%') { out[n++] = *p; continue; }
        char spec[32]; int k = 0, longs = 0;
        spec[k++] = *p++;
        while (*p && k < 20 && strchr("-+ #0123456789.*lhzjt", *p)) {
            if (*p == 'l') longs++;
            else if (*p == '*') {
                s32 v = (s32)(gpr < 8 ? (va ? L32(saved + gpr * 4) : c->r[3 + gpr]) : L32(stack));
                if (gpr < 8) gpr++; else stack += 4;
                k += snprintf(spec + k, 11, "%d", v);
            } else if (!strchr("hzjt", *p)) spec[k++] = *p;
            p++;
        }
        if (!*p) break;
        char kind = *p, piece[1024] = "";
        if (kind == '%') { out[n++] = '%'; continue; }
        if (strchr("fFeEgGaA", kind)) {
            double v;
            if (fpr < 8) { v = va ? LFD(saved + 32 + fpr * 8) : c->f[1 + fpr][0]; fpr++; }
            else { stack = (stack + 7) & ~7u; v = LFD(stack); stack += 8; }
            spec[k++] = kind; spec[k] = 0;
            snprintf(piece, sizeof piece, spec, v);
        } else {
            u64 v;
            if (longs > 1) {
                gpr = (gpr + 1) & ~1u;
                if (gpr < 8) { v = va ? get_64(m, saved + gpr * 4) : (u64)c->r[3 + gpr] << 32 | c->r[4 + gpr]; gpr += 2; }
                else { stack = (stack + 7) & ~7u; v = get_64(m, stack); stack += 8; }
            } else if (gpr < 8) { v = va ? L32(saved + gpr * 4) : c->r[3 + gpr]; gpr++; }
            else { v = L32(stack); stack += 4; }
            if (kind == 's') {
                spec[k++] = 's'; spec[k] = 0;
                snprintf(piece, sizeof piece, spec, v ? STR((u32)v) : "(null)");
            } else if (kind == 'c') { piece[0] = (char)v; piece[1] = 0; }
            else {
                if (longs > 1) { spec[k++] = 'l'; spec[k++] = 'l'; }
                spec[k++] = kind == 'p' ? 'x' : kind; spec[k] = 0;
                if (longs > 1) snprintf(piece, sizeof piece, spec, v); else snprintf(piece, sizeof piece, spec, (u32)v);
            }
        }
        n += (size_t)snprintf(out + n, size - n, "%s", piece);
        if (n >= size) n = size - 1;
    }
    out[n] = 0;
}

#define ZERO(name) FN(name) { (void)m; RET(0); }
#define ONE(name) FN(name) { (void)m; RET(1); }
#define NOTHING(name) FN(name) { (void)m; (void)c; }

FN(coreinit_OSReport) { char s[2048]; format_guest(s, sizeof s, c, m, A(0), 1, 0); fprintf(stderr, "[game] %s", s); }
FN(coreinit_OSVReport) { char s[2048]; format_guest(s, sizeof s, c, m, A(0), 1, A(1)); fprintf(stderr, "[game] %s", s); }
FN(coreinit_OSConsoleWrite) { fprintf(stderr, "[game] %.*s", (int)A(1), STR(A(0))); }
FN(coreinit_OSPanic) {
    char s[2048];
    format_guest(s, sizeof s, c, m, A(2), 3, 0);
    fprintf(stderr, "[game] PANIC %s:%u: %s\n", STR(A(0)), A(1), s);
    __builtin_trap();
}
FN(coreinit_exit) { (void)m; fprintf(stderr, "the game exited with %d\n", (s32)A(0)); heaps_report(); _Exit((int)A(0)); }
FN(coreinit__Exit) { coreinit_exit(c, m); }
NOTHING(coreinit___gh_set_errno)

FN(coreinit_memcpy) { memmove(m + A(0), m + A(1), A(2)); }
FN(coreinit_memmove) { memmove(m + A(0), m + A(1), A(2)); }
// Big clears give the pages back to the system, which hands them out again
// zeroed when they're next used. The game clears its whole gigabyte at start.
static void fill(u8 *at, int v, size_t size) {
    if (pager_on && !(v & 0xff) && at >= memory + 0x10000000 && at + size <= memory + 0x50000000) { pager_clear(at, (u32)size); return; }
    u8 *from = (u8 *)(((uintptr_t)at + 4095) & ~(uintptr_t)4095), *to = (u8 *)((uintptr_t)(at + size) & ~(uintptr_t)4095);
    if (v & 0xff || size < 0x10000 || madvise(from, (size_t)(to - from), MADV_DONTNEED)) { memset(at, v, size); return; }
    memset(at, 0, (size_t)(from - at));
    memset(to, 0, (size_t)(at + size - to));
}
FN(coreinit_memset) { fill(m + A(0), (int)A(1), A(2)); }
FN(coreinit_OSBlockMove) { memmove(m + A(0), m + A(1), A(2)); memory_written(A(0), A(2)); }
FN(coreinit_OSBlockSet) { fill(m + A(0), (int)A(1), A(2)); }
FN(coreinit_DCZeroRange) { u32 at = A(0) & ~31u; fill(m + at, 0, (A(0) + A(1) + 31 - at) & ~31u); }
// The game makes what it wrote visible to the GPU with these.
#define WRITTEN(name) FN(coreinit_DC##name) { (void)m; memory_written(A(0), A(1)); }
WRITTEN(FlushRange) WRITTEN(FlushRangeNoSync) NOTHING(coreinit_DCInvalidateRange)
NOTHING(coreinit_OSCoherencyBarrier) NOTHING(coreinit_OSMemoryBarrier) NOTHING(coreinit_OSEnforceInorderIO)
ONE(coreinit_OSIsAddressRangeDCValid)

// The locked cache: fast scratch memory, 16 KiB a core.
KEPT static u32 cache_base, cache_used;
FN(coreinit_LCAlloc) { (void)m; u32 n = (A(0) + 511) & ~511u, at = __atomic_fetch_add(&cache_used, n, __ATOMIC_RELAXED); RET(at + n <= 0xc000 ? cache_base + at : 0); }
NOTHING(coreinit_LCDealloc)
FN(coreinit_LCGetUnallocated) { (void)m; RET(cache_used < 0xc000 ? 0xc000 - cache_used : 0); }
ONE(coreinit_LCHardwareIsAvailable) ONE(coreinit_LCEnableDMA) NOTHING(coreinit_LCDisableDMA) ONE(coreinit_LCIsDMAEnabled) NOTHING(coreinit_LCWaitDMAQueue)
FN(coreinit_LCLoadDMABlocks) { memcpy(m + A(0), m + A(1), (A(2) ? A(2) : 128) * 32); }
FN(coreinit_LCStoreDMABlocks) { memcpy(m + A(0), m + A(1), (A(2) ? A(2) : 128) * 32); }

ZERO(coreinit_OSIsDebuggerPresent) ZERO(coreinit_OSIsDebuggerInitialized) ZERO(coreinit_ENVGetEnvironmentVariable)
ONE(coreinit_OSEnableHomeButtonMenu) ONE(coreinit_OSIsHomeButtonMenuEnabled)
NOTHING(coreinit_OSEnableOverlayArena) NOTHING(coreinit_OSDisableOverlayArena) ZERO(coreinit_OSIsEnabledOverlayArena)
NOTHING(coreinit_OSSavesDone_ReadyToRelease)
KEPT static u32 system_info;
FN(coreinit_OSGetSystemInfo) { (void)m; RET(system_info); }
ONE(coreinit_MCP_Open) ZERO(coreinit_MCP_Close)
FN(coreinit_MCP_GetSysProdSettings) { memset(m + A(1), 0, 0x46); S32(A(1), 2); S32(A(1) + 12, 2); RET(0); }
ONE(coreinit_UCOpen) ZERO(coreinit_UCClose)
FN(coreinit_UCReadSysConfig) {
    u32 count = A(1), s = A(2);
    for (u32 i = 0; i < count; i++, s += 0x54) {
        u32 data = L32(s + 0x50), size = L32(s + 0x4c);
        u32 v = !strcmp(STR(s), "cafe.language") ? 1 : !strcmp(STR(s), "cafe.cntry_reg") ? 49 : 0;
        S32(s + 0x48, 0);
        if (verbose) fprintf(stderr, "setting %s\n", STR(s));
        if (!data) continue;
        memset(m + data, 0, size);
        if (size == 4) S32(data, v); else if (size) m[data + size - 1] = (u8)v;
    }
    RET(0);
}
FN(coreinit_OSDynLoad_SetAllocator) { (void)m; RET(0); }
FN(coreinit_OSDynLoad_GetAllocator) { if (A(0)) S32(A(0), 0); if (A(1)) S32(A(1), 0); RET(0); }
FN(coreinit_OSDynLoad_Acquire) { if (verbose) fprintf(stderr, "library %s\n", STR(A(0))); S32(A(1), 0x1000); RET(0); }
// The console's own error window, a library the game only loads by name. Ours is
// never seen: its button counts as pressed as soon as it's up, so the game goes back.
KEPT static bool error_up;
FN(runtime_error_show) { (void)m; error_up = true; RET(1); }
FN(runtime_error_hide) { (void)m; error_up = false; RET(1); }
FN(runtime_error_shown) { (void)m; RET(error_up); }
FN(runtime_error_state) { (void)m; RET(error_up ? 2 : 0); }      // 0 hidden, 2 fully up
FN(coreinit_OSDynLoad_FindExport) {
    static const struct { const char *name; u32 at; } errors[] = {{"ErrEulaAppearError_", 0xffffffd0u}, {"ErrEulaDisappearError_", 0xffffffd4u}, {"ErrEulaIsDecideSelectButtonError_", 0xffffffd8u}, {"ErrEulaGetStateErrorViewer_", 0xffffffdcu}, {"ErrEula", 0xfffffff8u}};
    u32 at = import_address(STR(A(2)));
    for (int i = 0; i < 5 && !at; i++) if (!strncmp(STR(A(2)), errors[i].name, strlen(errors[i].name))) at = errors[i].at;
    if (!at) fprintf(stderr, "the game looked up %s, which isn't there\n", STR(A(2)));
    S32(A(3), at);
    RET(at ? 0 : 0xbad10001u);
}
ZERO(coreinit_OSDynLoad_Release)

// Foreground, forever.
NOTHING(proc_ui_ProcUIInit) ZERO(proc_ui_ProcUIProcessMessages) ZERO(proc_ui_ProcUIInShutdown) NOTHING(proc_ui_ProcUIDrawDoneRelease)
NOTHING(proc_ui_ProcUIRegisterCallback) NOTHING(proc_ui_ProcUIShutdown)

// The GamePad, with the handheld's buttons and sticks (pad.c).
// MASH=1 taps A about once a second instead, for tests.
u32 pad_read(float sticks[4]); bool pad_touch(u32 *x, u32 *y);
FN(vpad_VPADRead) {
    KEPT static u32 held;
    u32 out = A(1), error = A(3), hold = 0;
    if (error) S32(error, 0);
    if (!A(2)) RET(0);
    memset(m + out, 0, 0xac);
    lag_read = lag_clock();
    static int mash = -1;
    if (mash < 0) mash = getenv("MASH") != NULL;
    static const char *keys; if (mash && !keys) keys = getenv("KEYS") ? getenv("KEYS") : "";   // TEST: a button a tap instead, one every 0.8 s from picture KEYS_FROM on, then A again; '.' is none
    if (mash && *keys) {
        static u64 from; u64 f, d, v; gx2_counts(&f, &d, &v); const u64 now = ticks() / (TICKS / 10);
        if (!from && f >= (u64)atoi(getenv("KEYS_FROM"))) from = now;
        const u64 n = from ? (now - from) / 8 : 0, long_ = strlen(keys);
        if (from && n < long_) { static const char known[] = "ABXYLRUD"; const char *at = strchr(known, keys[n]); if (at && (now - from) % 8 < 3) hold = (u32[]){0x8000, 0x4000, 0x2000, 0x1000, 0x800, 0x400, 0x200, 0x100}[at - known]; static u64 said; if (said != n) { said = n; fprintf(stderr, "KEY %c after picture %llu\n", keys[n], (unsigned long long)f); } }
        else hold = now % 10 < 2 ? 0x8000 : 0;
    } else if (mash) hold = ticks() / (TICKS / 10) % 10 < 2 ? 0x8000 : 0;
    else {
        union { float f[4]; u32 bits[4]; } sticks;
        hold = pad_read(sticks.f);
        for (u32 i = 0; i < 4; i++) S32(out + 0xc + i * 4, sticks.bits[i]);
    }
    { static int say = -1; if (say < 0) say = getenv("PRESSES") != NULL; u64 f, d, v; if (say && hold != held) { gx2_counts(&f, &d, &v); fprintf(stderr, "PRESS %x after picture %llu\n", hold, (unsigned long long)f); } }   // TEST
    S32(out, hold); S32(out + 4, hold & ~held); S32(out + 8, held & ~hold);
    held = hold;
    static int touch = -1; if (touch < 0) touch = setting_on("BOTTOM");
    if (touch) {                               // as it is, and twice smoothed: x, y, down, what isn't valid
        u32 x, y; bool down = pad_touch(&x, &y);
        static int tx = -1, ty; if (tx < 0 && (!getenv("TOUCH_TEST") || sscanf(getenv("TOUCH_TEST"), "%d,%d", &tx, &ty) != 2)) tx = 0;   // TEST: a tap there every 8 s
        if (tx > 0) { x = (u32)tx; y = (u32)ty; down = ticks() / (TICKS / 10) % 80 < 2; }
        for (u32 k = out + 0x52; k < out + 0x6a; k += 8) { S16(k, (u16)x); S16(k + 2, (u16)y); S16(k + 4, down); S16(k + 6, down ? 0 : 3); }
    }
    RET(1);
}
// We give it in the picture's 1280x720 already.
FN(vpad_VPADGetTPCalibratedPoint) { memmove(m + A(1), m + A(2), 8); }
FN(padscore_WPADProbe) { if (A(1)) S32(A(1), 0xfd); RET(-1); }
FN(padscore_KPADReadEx) { if (A(3)) S32(A(3), (u32)-2); RET(0); }

// One local user, no network account.
ONE(nn_act_GetSlotNo__Q2_2nn3actFv) ONE(nn_act_GetNumOfAccounts__Q2_2nn3actFv)
FN(nn_act_IsSlotOccupied__Q2_2nn3actFUc) { (void)m; RET(A(0) == 1); }

// No network: these fail, and the game says so itself. With success it would wait
// for a login's answer for ever, as when posting to Miiverse after a cup.
#define FAILS(name) FN(name) { (void)m; RET(0x80000000u); }
// The number is what it shows, and any but 0 will do: 0 means no error to it.
FN(nn_ac_GetLastErrorCode__Q2_2nn2acFPUi) { S32(A(0), 1010102); RET(0); }
FAILS(nn_ac_Connect__Q2_2nn2acFv) FAILS(nn_fp_LoginAsync__Q2_2nn2fpFPFQ2_2nn6ResultPv_vPv)

// The movie player: an object whose methods return 0 but for those in movie.c.
FN(runtime_nothing) { (void)m; RET(0); }
FN(mvplayer_Create__8MVPlayerSFv) {
    KEPT static u32 player;
    if (!player) {
        u32 table = system_alloc(0x400, 8);
        player = system_alloc(0x1000, 8);
        for (u32 i = 0; i < 0x400; i += 4) S32(table + i, 0xfffffff8u);
        S32(table + 12, 0xffffffe0u); S32(table + 60, 0xffffffecu); S32(table + 68, 0xffffffe4u); S32(table + 84, 0xffffffe8u);   // open, close, seek, time
        for (u32 i = 0; i < 0x1000; i += 4) S32(player + i, table);
    }
    RET(player);
}

// The sound mixer's 3 ms beat; the rest is in sound.c.
void sound_mix(u8 *m);
KEPT static u32 ax_frame[4], ax_app_frame[4];
static void add(u32 *list, u32 f) { for (int i = 0; i < 4; i++) if (!list[i] || list[i] == f) { list[i] = f; return; } }
FN(snd_core_AXRegisterAppFrameCallback) { (void)m; add(ax_app_frame, A(0)); RET(0); }
FN(snd_core_AXRegisterFrameCallback) { (void)m; ax_frame[0] = A(0); RET(0); }
FN(runtime_ax_thread) {
    (void)m;
    for (s64 next = ticks();;) {
        static int shared = -1; if (shared < 0) shared = getenv("SOUND_CORE") != NULL;   // TEST: SOUND_CORE=1 as it was
        thread_apart(c->thread, !shared);
        next += TICKS / 1000 * 3;
        sleep_until(c, next);
        for (int i = 0; i < 4; i++) if (ax_app_frame[i]) lookup(ax_app_frame[i])(c, memory);
        if (ax_frame[0]) lookup(ax_frame[0])(c, memory);
        sound_mix(memory);
    }
}

static void fault(int sig, siginfo_t *info, void *context) {
    ucontext_t *u = context;
#ifdef __aarch64__
    u64 pc = u->uc_mcontext.pc, from = u->uc_mcontext.regs[30];
#else
    u64 pc = (u64)u->uc_mcontext.gregs[REG_RIP], from = 0;
#endif
    u8 *at = info->si_addr;
    static int once;
    if (sig == SIGSEGV && pager_fault(at)) return;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_SEQ_CST)) for (;;) {}
    if (sig == SIGSEGV && at >= memory && at < memory + (1ull << 32)) fprintf(stderr, "bad guest address %08x\n", (u32)(at - memory));
    else fprintf(stderr, "signal %d at %p\n", sig, (void *)at);
    // Where in the program, as nm lists it: main's address there + what is printed.
    extern int main(int, char **);
    fprintf(stderr, "at main%+lld, called from main%+lld\n", (long long)(pc - (u64)(uintptr_t)main), (long long)(from - (u64)(uintptr_t)main));
    threads_report();
    heaps_report();
    _Exit(1);
}
// PROFILE=file samples where CPU time goes from 30 s on; scripts/profile.py reads it.
static u64 samples[1 << 16], callers[1 << 16];   // callers: for time in a library, where we called it
static u32 sample_count;
static void sample(int sig, siginfo_t *info, void *context) {
    (void)sig; (void)info;
    ucontext_t *u = context;
#ifdef __aarch64__
    u64 pc = u->uc_mcontext.pc;
#else
    u64 pc = (u64)u->uc_mcontext.gregs[REG_RIP];
#endif
    u32 i = __atomic_fetch_add(&sample_count, 1, __ATOMIC_RELAXED);
    if (i >= 1 << 16) return;
    samples[i] = pc | (u64)(syscall(SYS_gettid) & 0xffff) << 48;       // and which thread
#if defined(__aarch64__)
    extern char __executable_start, etext;
    ucontext_t *x = context;
    u64 fp = x->uc_mcontext.regs[29], low = x->uc_mcontext.sp, at = pc;
    for (int k = 0; k < 64 && (at < (u64)(uintptr_t)&__executable_start || at >= (u64)(uintptr_t)&etext); k++) {
        if (fp < low || fp > x->uc_mcontext.sp + (1 << 18) || fp & 15) return;
        at = ((const u64 *)(uintptr_t)fp)[1]; low = fp + 16; fp = ((const u64 *)(uintptr_t)fp)[0];
    }
    callers[i] = at;
#endif
}
static void profile_start(void) {
    struct sigaction s = {.sa_sigaction = sample, .sa_flags = SA_SIGINFO | SA_RESTART};
    sigaction(SIGPROF, &s, NULL);
    struct itimerval every = {{0, 1000}, {0, 1000}};
    setitimer(ITIMER_PROF, &every, NULL);
}
int main(int argc, char **argv);
static void profile_write(const char *path) {
    setitimer(ITIMER_PROF, &(struct itimerval){0}, NULL);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return; }
    fprintf(f, "main %p\n", (void *)main);
    for (u32 i = 0; i < sample_count && i < 1 << 16; i++) fprintf(f, "%llx %llx\n", (unsigned long long)samples[i], (unsigned long long)callers[i]);
    char line[512];
    FILE *maps = fopen("/proc/self/maps", "r");
    while (maps && fgets(line, sizeof line, maps)) if (strstr(line, "r-x")) fprintf(f, "map %s", line);
    if (maps) fclose(maps);
    fclose(f);
}

// Every five seconds: how fast it runs and what it costs.
// There only in a build that trains the compiler (make train).
extern int __llvm_profile_write_file(void) __attribute__((weak));
static void *watch(void *p) {
    extern void gx2_counts(u64 *frames, u64 *draws, u64 *vertices);
    extern double memory_in_use(u32 at, u32 size);
    int limit = atoi(p);
    u64 f0, d0, v0; gx2_counts(&f0, &d0, &v0);   // not 0 after loading a state
    double cpu0 = 0, used1 = 0, used2 = 0;
    for (int s = 5; s <= limit; s += 5) {
        struct timespec t = {5, 0}, used;
        nanosleep(&t, NULL);
        u64 f, d, v;
        gx2_counts(&f, &d, &v);
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &used);
        if (s == 30 && getenv("PROFILE")) profile_start();
        if (!pager_on && (s % 60 == 5 || s == limit)) { used1 = memory_in_use(0x10000000, 0x40000000); used2 = memory_in_use(0xf4000000, 0x02000000); }   // 40 ms on the RG DS
        double cpu = (double)used.tv_sec + used.tv_nsec / 1e9, n = f > f0 ? (double)(f - f0) : 1;
        extern u32 game_steps; static u32 steps0;
        fprintf(stderr, "@%3d s: %5.1f fps, cpu %5.2f ms a frame, %5.0f draws, %7.0f vertices, in use %.0f MiB + MEM1 %.0f, game speed %.0f %%\n", s, (double)(f - f0) / 5,
                (cpu - cpu0) * 1000 / n, (double)(d - d0) / n, (double)(v - v0) / n, used1, used2, (double)(game_steps - steps0) / 5 / .5994); steps0 = game_steps;
        if (pager_on) { char text[160]; pager_report(text, sizeof text); fprintf(stderr, "pager: %s\n", text); }
        f0 = f; d0 = d; v0 = v; cpu0 = cpu;
    }
    fprintf(stderr, "--- stopping after %d s\n", limit);
    if (getenv("PROFILE")) profile_write(getenv("PROFILE"));
    threads_report(); heaps_report();
    if (__llvm_profile_write_file) __llvm_profile_write_file();
    extern void call_notes_write(void) __attribute__((weak));   // a CALL_PROFILE build's
    if (call_notes_write) call_notes_write();
    _Exit(0);
}

FN(runtime_alarm_thread);
// The program's code in 2 MiB pages: 20 MB of it in 4 KiB ones are more than the CPU keeps the addresses of. A copy takes the
// place of what the file was mapped to, so all addresses stay. Costs its size in memory, so not on a 1 GiB device. CODE_PAGES=0: not.
static int code_place(struct dl_phdr_info *p, size_t n, void *to) {   // where it lies, and where what follows it begins
    (void)n; uintptr_t *at = to;
    for (int i = 0; i < p->dlpi_phnum; i++) {
        const ElfW(Phdr) *h = &p->dlpi_phdr[i]; const uintptr_t start = p->dlpi_addr + h->p_vaddr;
        if (h->p_type != PT_LOAD) continue;
        if (h->p_flags & PF_X) { at[0] = start; at[1] = start + h->p_memsz; } else if (at[1] && !at[2]) at[2] = start;
    }
    return 1;                                  // the first is the program itself
}
bool large_pages(void) { return !(getenv("CODE_PAGES") && !atoi(getenv("CODE_PAGES"))) && (u64)sysconf(_SC_PHYS_PAGES) * (u64)sysconf(_SC_PAGESIZE) >= 2ull << 30; }
// Whole large pages from low on, of which `used` bytes hold something.
bool code_moves(uintptr_t low, size_t size, size_t used) {
    const size_t big = 2u << 20; u8 *all = mmap(NULL, size + big, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (all == MAP_FAILED) return false;
    u8 *copy = (u8 *)(((uintptr_t)all + big - 1) & -big);
    madvise(copy, size, MADV_HUGEPAGE); memcpy(copy, (const void *)low, used);
    __builtin___clear_cache((char *)copy, (char *)copy + size);
    if (mprotect(copy, size, PROT_READ | PROT_EXEC) || mremap(copy, size, size, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)low) == MAP_FAILED) { munmap(all, size + big); return false; }
    if (copy > all) munmap(all, (size_t)(copy - all));
    if (copy + size < all + size + big) munmap(copy + size, (size_t)(all + size + big - (copy + size)));
    fprintf(stderr, "code: %zu MB in large pages, from %zx\n", size >> 20, (size_t)low);
    return true;
}
static void code_pages(void) {
    const size_t big = 2u << 20, page = (size_t)sysconf(_SC_PAGESIZE); uintptr_t at[3] = {0};
    if (!large_pages()) return;
    dl_iterate_phdr(code_place, at);
    const uintptr_t low = (at[0] + big - 1) & -big, end = (at[1] + page - 1) & -page; uintptr_t high = (end + big - 1) & -big;
    if (high > (at[2] & -page)) high = end & -big;   // something else is in its last piece
    if (!at[1] || high <= low) return;
    code_moves(low, high - low, (end < high ? end : high) - low);
}
// The first time, and with other shaders, another driver or another handheld, a process of its own fills the driver's cache: its memory and
// the screen are free again after it. If it fails the game does without, and makes them as it meets them.
// With spirv.list no PC made the shaders ahead: then the handheld does that too, from the game's files (tools/makeshaders.c).
static void prepare(char **argv) {
    const char *cache = getenv("MESA_SHADER_CACHE_DIR"), *driver = getenv("VULKAN"), *spirv = getenv("SPIRV");
    char recipes[600], list[600], pack[600], mark[600], now[100], was[100] = ""; struct stat r, d;
    if (!spirv) spirv = "spirv";
    snprintf(recipes, sizeof recipes, "%s.recipes", spirv); snprintf(list, sizeof list, "%s.list", spirv); snprintf(pack, sizeof pack, "%s.pack", spirv);
    if (!cache || !driver || stat(recipes, &r) || stat(driver, &d)) return;
    if (getenv("PREPARE")) {                    // under the game's name, for the start script, and it ends with the game
        prctl(PR_SET_NAME, "mk8"); prctl(PR_SET_PDEATHSIG, SIGKILL);
        char *const make[] = {"makeshaders", "-progress", list, argv[1], argv[2], pack, NULL};
        _exit(!shaders_prepare(memory, recipes, atoi(getenv("PREPARE")) > 1 ? make : NULL, prepare_picture));
    }
    snprintf(mark, sizeof mark, "%s/prepared", cache);
    // Another handheld's GPU needs its own, also when the whole folder came from one that had them ready.
    u32 model = 0; int c; FILE *f = fopen("/proc/device-tree/compatible", "r"); if (f) { while ((c = fgetc(f)) != EOF) model = model * 31 + (u32)c; fclose(f); }
    snprintf(now, sizeof now, "%lld %lld %lld %lld %x", (long long)r.st_size, (long long)r.st_mtime, (long long)d.st_size, (long long)d.st_mtime, model);
    f = fopen(mark, "r"); if (f) { if (!fgets(was, sizeof was, f)) *was = 0; fclose(f); }
    const bool same = !strcmp(was, now), make = !access(list, R_OK) && (!same || access(pack, R_OK));
    if (same && !make) return;
    pid_t p; int status = 1; extern char **environ; const time_t from = time(NULL);
    setenv("PREPARE", make ? "2" : "1", 1);
    if (!posix_spawn(&p, "/proc/self/exe", NULL, NULL, argv, environ)) waitpid(p, &status, 0);
    unsetenv("PREPARE");
    if (status) fprintf(stderr, "shaders: getting them ready failed (%x)\n", status);
    if (status && time(NULL) - from < 20) return;   // it never began: try again next time
    if ((f = fopen(mark, "w"))) { fputs(now, f); fclose(f); }
}
int main(int argc, char **argv) {
    code_pages();
    if (argc < 3) { fprintf(stderr, "usage: %s <image.bin> <content folder> [save folder]\n  SECONDS_MAX=n stops after n seconds, VERBOSE=1 logs files\n", argv[0]); return 2; }
    verbose = getenv("VERBOSE") != NULL;
    menu_words(argv);
    settings_load(argv[1], argc > 3 ? argv[3] : "save");
    states_init();
    memory_init(argv[1]);
    prepare(argv);
    fs_init(argv[2], argc > 3 ? argv[3] : "save");
    native_settings(); sound_settings();
    kernel_init();
    gx2_init();
    cache_base = system_alloc(0xc000, 0x1000);
    system_info = system_alloc(0x20, 8);
    put_32(memory, system_info, TICKS * 4);
    put_32(memory, system_info + 4, 1243125000);
    static u8 alternate[65536];
    sigaltstack(&(stack_t){.ss_sp = alternate, .ss_size = sizeof alternate}, NULL);
    struct sigaction s = {.sa_sigaction = fault, .sa_flags = SA_SIGINFO};
    sigaction(SIGSEGV, &s, NULL); sigaction(SIGILL, &s, NULL); sigaction(SIGTRAP, &s, NULL); sigaction(SIGBUS, &s, NULL); sigaction(SIGFPE, &s, NULL);
    pager_start(argc > 3 ? argv[3] : "save");
    pthread_t w;
    const char *state = getenv("LOAD_STATE");
    if (state) {
        const bool good = state_load(state); unsetenv("LOAD_STATE");
        if (!good) { execv("/proc/self/exe", argv); return 1; }   // memory is half overwritten: a plain start
    }
    if (getenv("SECONDS_MAX")) pthread_create(&w, NULL, watch, getenv("SECONDS_MAX"));
    if (state) { world_resume(); return 0; }
    kernel_start_alarms(0xfffffff0u);
    thread_resume(thread_create(0xfffffff4u, 0, 0, system_alloc(0x10000, 64) + 0x10000, 0, 2, 0));
    thread_main(program_entry);
    fprintf(stderr, "main returned\n");
    return 0;
}
