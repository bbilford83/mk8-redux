#define _GNU_SOURCE
// Threads, locks and time. As on the console there are three cores, each
// running one thread at a time, the one with the lowest priority number.
// Each guest thread is a host thread that runs only while it holds a core.
// A more urgent thread takes over at the other's next system call.
#include "runtime.h"
#include <errno.h>
#include <sched.h>
#include <time.h>

static pthread_mutex_t K = PTHREAD_MUTEX_INITIALIZER;
// Our sound thread has a fourth core to itself (thread_apart). On the console it takes turns with the threads of
// the core the game started it on, here the main thread's, which it held up for a tenth of the time.
enum { CORES = 4, APART = 3 };
KEPT static Thread *threads, *running[CORES];
static __thread Thread *this_thread;
// Asked anew each time: a waiting thread may go on in another host thread, after a
// state is loaded, and the compiler would remember where the old one's was.
static __attribute__((noinline)) Thread *me(void) { __asm__ volatile(""); return this_thread; }
#define self me()

s64 host_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
static s64 start_ns; KEPT static s64 start_ticks;
s64 ticks(void) {
    s64 ns = host_ns() - start_ns;
    return start_ticks + ns / 1000000000 * TICKS + ns % 1000000000 * TICKS / 1000000000;
}
static struct timespec host_time(s64 when) {
    s64 d = when - start_ticks;
    s64 ns = start_ns + d / TICKS * 1000000000 + d % TICKS * 1000000000 / TICKS;
    return (struct timespec){ns / 1000000000, ns % 1000000000};
}

// --- scheduler, all with K held ---

// The ready ones by themselves: some 40 threads lie on their own stacks, all at the
// same place in a page, and looking through them all took 4 % of the main thread.
KEPT static Thread *ready[STACK_SLOTS];
KEPT static int ready_count;
static void make_ready(Thread *t) { t->state = READY; ready[ready_count++] = t; }
// The waiting ones, for the same reason.
KEPT static struct { u32 key; Thread *t; } asleep[STACK_SLOTS];
KEPT static int asleep_count;
static void wake(Thread *t) {
    for (int i = 0; i < asleep_count; i++) if (asleep[i].t == t) { asleep[i] = asleep[--asleep_count]; break; }
    make_ready(t);
}
static bool goes_before(const Thread *a, const Thread *b) { return a->priority < b->priority || (a->priority == b->priority && a->turn > b->turn); }
static Thread *best_ready(int core) {
    Thread *best = NULL;
    for (int i = 0; i < ready_count; i++) {
        Thread *t = ready[i];
        if (t->affinity >> core & 1 && (!best || goes_before(t, best))) best = t;
    }
    return best;
}
static bool stopped;                           // see world_stop
static pthread_cond_t idle = PTHREAD_COND_INITIALIZER;
// The threads that got a core. leave() wakes them after it let go of K, which they need first (LATE_SIGNAL=1).
// Kept on the caller's stack: a thread parked here may go on as another one after a state is loaded, with other thread-local memory.
typedef struct { Thread *t[CORES]; int n; } Chosen;
static void wake_chosen(Chosen *c) { for (int i = 0; i < c->n; i++) pthread_cond_signal(&c->t[i]->cond); c->n = 0; }
static int core_of(const Thread *t) { return t->core == APART ? 1 : t->core; }   // as the game knows it
static void dispatch_to(Chosen *c) {
    if (stopped) return;
    for (int core = 0; core < CORES; core++)
        if (!running[core]) {
            Thread *t = best_ready(core);
            if (!t) continue;
            running[core] = t; t->core = core; t->c.core = t->says ? (u32)t->says - 1 : (u32)core_of(t); t->state = RUNNING;
            for (int i = 0; i < ready_count; i++) if (ready[i] == t) { ready[i] = ready[--ready_count]; break; }
            if (c) c->t[c->n++] = t; else pthread_cond_signal(&t->cond);
        }
}
static void dispatch(void) { dispatch_to(NULL); }
static void let_go(void) { running[self->core] = NULL; if (stopped) pthread_cond_signal(&idle); dispatch(); }
// All waiting of guest threads is here. Noted first, so that a state can go on from it.
static __attribute__((noinline)) int park(Thread *t, const struct timespec *at) {
    if (place_note(&t->parked)) return 0;
    return at ? pthread_cond_timedwait(&t->cond, &K, at) : pthread_cond_wait(&t->cond, &K);
}
static void until_running(void) { while (self->state != RUNNING) park(self, NULL); }
static void enter(void) { pthread_mutex_lock(&K); }
static void leave(void) {
    static int late = -1; if (late < 0) late = getenv("LATE_SIGNAL") != NULL;
    Chosen c = {.n = 0}; dispatch_to(late ? &c : NULL);
    if (!self->interrupts_off) {
        if (stopped) { wake_chosen(&c); make_ready(self); let_go(); until_running(); }
        Thread *t = best_ready(self->core);
        if (t && t->priority < self->priority) { wake_chosen(&c); make_ready(self); let_go(); until_running(); }
    }
    pthread_mutex_unlock(&K);
    if (c.n) wake_chosen(&c);
}
// False when the time ran out first. deadline 0: no limit.
static bool wait_for(u32 key, s64 deadline) {
    self->wait = key; self->woken = false; self->state = WAITING;
    asleep[asleep_count].key = key; asleep[asleep_count++].t = self;
    let_go();
    while (self->state == WAITING) {
        struct timespec at = deadline ? host_time(deadline) : (struct timespec){0};   // later after a stop
        if (!deadline || stopped) park(self, NULL);
        else if (park(self, &at) == ETIMEDOUT && self->state == WAITING && !stopped && ticks() >= deadline) {
            wake(self);
            dispatch();
        }
    }
    until_running();
    return self->woken;
}
static bool wake_one(u32 key) {
    Thread *best = NULL;
    for (int i = 0; i < asleep_count; i++) if (asleep[i].key == key && (!best || goes_before(asleep[i].t, best))) best = asleep[i].t;
    if (best) { best->woken = true; wake(best); }
    return best != NULL;
}
static void wake_all(u32 key) { while (wake_one(key)) {} }

// Holds the whole game still, its clock too, for the menu: every thread stops at
// its next system call or turn of a waiting loop. False if one doesn't within 3 s.
static s64 stop_ns;
bool world_stop(void) {
    pthread_mutex_lock(&K);
    stopped = true;
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 3;
    int e = 0;
    while ((running[0] || running[1] || running[2] || running[APART]) && !e) e = pthread_cond_timedwait(&idle, &K, &t);
    stop_ns = host_ns();
    pthread_mutex_unlock(&K);
    if (e) world_go();
    return !e;
}
void world_go(void) {
    pthread_mutex_lock(&K);
    start_ns += host_ns() - stop_ns; stopped = false;
    for (Thread *t = threads; t; t = t->next) pthread_cond_signal(&t->cond);
    dispatch();
    pthread_mutex_unlock(&K);
}

// --- threads ---

enum { T_TAG = 0x320, T_STATE = 0x324, T_PRIORITY = 0x32c, T_EXIT = 0x334, T_STACK = 0x390, T_SPECIFIC = 0x57c, T_NAME = 0x5c0, T_SIZE = 0x6a0 };

static Thread *of(u32 guest) {
    if (!guest) return self;
    for (Thread *t = threads; t; t = t->next) if (t->guest == guest) return t;
    static Thread none;                        // the game sets up some threads before creating them
    return &none;
}
static Thread *find(u32 guest) { enter(); Thread *t = of(guest); pthread_mutex_unlock(&K); return t; }   // the list changes under a walker otherwise
static void finish(u32 value) {
    enter();
    self->exit_value = value; self->state = DONE;
    put_32(memory, self->guest + T_EXIT, value);
    memory[self->guest + T_STATE] = 8;
    wake_all(self->guest);
    let_go();
    pthread_mutex_unlock(&K);
}
// The game's name for a thread, so tools like top can tell them apart.
static void host_name(Thread *t) {
    u32 at = get_32(memory, t->guest + T_NAME); char n[16] = "";
    if (at) { strncpy(n, (const char *)memory + at, 15); pthread_setname_np(t->host, n); }
}
static void __attribute__((noreturn)) leave_stack(void) { place_go(&self->outside); }
static void begin(void) {                      // on the thread's own stack, with K held
    until_running(); pthread_mutex_unlock(&K);
    Ctx *c = &self->c;
    c->r[3] = self->argc; c->r[4] = self->argv;
    lookup(self->entry)(c, memory);
    finish(c->r[3]);
    leave_stack();
}
static void *start(void *p) {
    Thread *t = p; this_thread = t; host_name(t);
    pthread_mutex_lock(&K);
    if (!place_note(&t->outside)) place_go(&t->parked);
    __atomic_store_n(&((Thread *)p)->gone, true, __ATOMIC_RELEASE);
    return NULL;
}
void thread_exit(Ctx *c, u32 value) { (void)c; finish(value); leave_stack(); }
static void cond_make(Thread *t) {
    pthread_condattr_t clock;
    pthread_condattr_init(&clock); pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
    pthread_cond_init(&t->cond, &clock);
}
// Threads lie at the top of their own stacks, which are at the same place in every run.
KEPT static u32 slots;
static Thread *thread_make(void) {
    pthread_mutex_lock(&K);
    Thread *t = NULL;
    for (Thread **l = &threads; *l; l = &(*l)->next)   // one whose OSThread is another's by now
        if ((*l)->state == DONE && !(*l)->guest && __atomic_load_n(&(*l)->gone, __ATOMIC_ACQUIRE)) { t = *l; *l = t->next; break; }
    const u32 n = t ? t->slot : slots++;
    pthread_mutex_unlock(&K);
    if (n >= STACK_SLOTS) { fprintf(stderr, "too many threads\n"); exit(1); }
    if (!t) t = (Thread *)(void *)(stack_slot(n) + STACK_ROOM - ((sizeof *t + 63) & ~63ul));
    memset(t, 0, sizeof *t); t->slot = n;
    return t;
}

Thread *thread_create(u32 entry, u32 argc, u32 argv, u32 top, int priority, int affinity, u32 guest) {
    Thread *t = thread_make(); const u32 slot = t->slot;
    if (!guest) guest = system_alloc(T_SIZE, 32);
    memset(memory + guest, 0, T_SIZE);
    *t = (Thread){.guest = guest, .entry = entry, .argc = argc, .argv = argv, .state = NEW, .priority = priority,
                  .affinity = affinity & 7 ? affinity & 7 : 7, .slot = slot};
    place_new(&t->parked, t, begin);
    t->c.thread = t; t->c.reserved = 1;
    t->c.r[1] = (top & ~15u) - 16;
    put_32(memory, t->c.r[1], 0); put_32(memory, t->c.r[1] + 4, 0);
    put_32(memory, guest + T_TAG, 0x74487244);
    put_32(memory, guest + T_PRIORITY, (u32)priority);
    put_32(memory, guest + T_STACK, top);
    memory[guest + T_STATE] = 1;
    cond_make(t);
    pthread_mutex_lock(&K);
    // An OSThread can be used again once its thread has ended.
    for (Thread *o = threads; o; o = o->next) if (o->guest == guest) o->guest = 0;
    static KEPT s32 made; t->turn = ++made;
    t->next = threads; threads = t;
    pthread_mutex_unlock(&K);
    return t;
}
static void launch(Thread *t) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 1 << 17);    // it goes to its own at once
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t->host, &a, start, t)) { perror("pthread_create"); exit(1); }
}
void thread_resume(Thread *t) {
    if (self) enter(); else pthread_mutex_lock(&K);
    if (t->state == NEW) { make_ready(t); launch(t); }
    if (self) leave(); else { dispatch(); pthread_mutex_unlock(&K); }
}
void call_guest(Ctx *c, u32 address, int argc, const u32 *args) {
    for (int i = 0; i < argc; i++) c->r[3 + i] = args[i];
    lookup(address)(c, memory);
}

KEPT static Thread *first;
static void until_over(void) {
    Thread *t = first;
    pthread_mutex_lock(&K);
    while (t->state != DONE) { pthread_mutex_unlock(&K); struct timespec d = {0, 50000000}; nanosleep(&d, NULL); pthread_mutex_lock(&K); }
    pthread_mutex_unlock(&K);
}
void thread_main(u32 entry) {
    u32 stack = system_alloc(0x100000, 64);
    first = thread_create(entry, 0, 0, stack + 0x100000, 16, 2, 0);
    thread_resume(first);
    until_over();
}

// --- states ---

// With the world stopped every thread waits in park(). Its registers are noted
// there, and its stack from that place up holds the rest.
static u8 *stack_from(const Thread *t) { return (u8 *)(uintptr_t)place_stack(&t->parked); }
u32 threads_hold(s64 *clock) {
    pthread_mutex_lock(&K);                    // so none of them moves meanwhile
    u32 n = 0; for (Thread *t = threads; t; t = t->next) n++;
    *clock = stop_ns - start_ns;
    return n;
}
void threads_let(void) { pthread_mutex_unlock(&K); }
void threads_put(void) {
    for (Thread *t = threads; t; t = t->next) {
        const u64 at[2] = {(u64)(uintptr_t)t, t->state == DONE ? 0 : (u64)((u8 *)(t + 1) - stack_from(t))};
        if (!state_put(at, sizeof at) || !state_put(t, sizeof *t) || (at[1] && !state_put(stack_from(t), at[1]))) return;
    }
}
bool threads_get(u32 many, s64 clock) {
    for (u32 i = 0; i < many; i++) {
        u64 at[2];
        if (!state_get(at, sizeof at)) return false;
        u32 n = 0; while (n < slots && (u64)(uintptr_t)stack_slot(n) + STACK_ROOM - ((sizeof(Thread) + 63) & ~63ul) != at[0]) n++;
        if (n >= slots || at[1] > STACK_ROOM) return false;
        Thread *t = (Thread *)(uintptr_t)at[0];
        if (!state_get(t, sizeof *t) || (at[1] && !state_get((u8 *)(t + 1) - at[1], at[1]))) return false;
        cond_make(t); t->gone = t->state == DONE;
    }
    stopped = true; stop_ns = host_ns(); start_ns = stop_ns - clock;
    return true;
}
void world_resume(void) {
    for (Thread *t = threads; t; t = t->next) if (t->state != DONE && t->state != NEW) launch(t);
    world_go();
    until_over();
}

// Where stacks are. One that's in use may hold anything by the time it's read.
static bool stack_at(u32 a) { return !(a & 3) && ((a >= 0x10000000u && a < 0x4ffffff8u) || (a >= 0xe8000000u && a < 0xebfffff8u)); }
void guest_backtrace(const Ctx *c) {
    fprintf(stderr, "  lr %08x", c->lr);
    u32 sp = c->r[1];
    for (int i = 0; i < 24 && stack_at(sp); i++) {
        u32 up = get_32(memory, sp);
        if (up <= sp || !stack_at(up)) break;
        fprintf(stderr, " < %08x", get_32(memory, up + 4));
        sp = up;
    }
    fprintf(stderr, "\n");
}
void threads_report(void) {
    static const char *const names[] = {"new", "ready", "running", "waiting", "done"};
    for (Thread *t = threads; t; t = t->next) {
        if (t->state == DONE) continue;
        u32 name = t->guest ? get_32(memory, t->guest + T_NAME) : 0;
        fprintf(stderr, "thread %08x %-24s %-7s core %d priority %d waits on %08x\n", t->guest,
                name ? (char *)memory + name : "?", names[t->state], t->core, t->priority, t->state == WAITING ? t->wait : 0);
        guest_backtrace(&t->c);
    }
}

FN(coreinit_OSCreateThread) {
    (void)m;
    u32 attr = c->r[10];
    thread_create(A(1), A(2), A(3), A(4), (s32)A(6), attr & 7 ? (int)(attr & 7) : 1 << ((Thread *)c->thread)->core, A(0));
    RET(1);
}
FN(coreinit_OSResumeThread) { (void)m; thread_resume(find(A(0))); RET(1); }
FN(coreinit_OSExitThread) { (void)m; thread_exit(c, A(0)); }
FN(coreinit_OSJoinThread) {
    Thread *t = find(A(0));
    u32 out = A(1);
    enter();
    while (t->state != DONE) wait_for(t->guest, 0);
    if (out) S32(out, t->exit_value);
    leave();
    RET(1);
}
FN(coreinit_OSGetCurrentThread) { (void)m; RET(((Thread *)c->thread)->guest); }
void says_core(Ctx *c, int core) { Thread *t = c->thread; t->says = core + 1; c->core = core < 0 ? (u32)core_of(t) : (u32)core; }   // which core to say it is, -1: its own
FN(coreinit_OSGetCoreId) { (void)m; RET(c->core); }
void thread_apart(Thread *t, bool on) { t->affinity = on ? 1 << APART : 2; }   // from its next wait on
FN(coreinit_OSGetThreadPriority) { (void)m; RET(find(A(0))->priority); }
FN(coreinit_OSSetThreadPriority) { (void)m; enter(); of(A(0))->priority = (s32)A(1); leave(); RET(1); }
FN(coreinit_OSSetThreadAffinity) {
    (void)m;
    enter();
    Thread *t = of(A(0));
    t->affinity = A(1) & 7 ? (int)(A(1) & 7) : 7;
    if (t == self && !(t->affinity >> t->core & 1)) { make_ready(t); let_go(); until_running(); }
    leave();
    RET(1);
}
FN(coreinit_OSSetThreadName) { S32(A(0) + T_NAME, A(1)); enter(); Thread *t = of(A(0)); if (t->host) host_name(t); leave(); }
FN(coreinit_OSGetThreadSpecific) { RET(L32(self->guest + T_SPECIFIC + A(0) * 4)); }
FN(coreinit_OSSetThreadSpecific) { S32(self->guest + T_SPECIFIC + A(0) * 4, A(1)); }
FN(coreinit_OSYieldThread) {
    (void)m; (void)c;
    enter();
    Thread *t = best_ready(self->core);
    if (t && t->priority <= self->priority) {
        static KEPT s32 last; self->turn = --last;     // behind the others of the same priority
        make_ready(self); let_go(); until_running();
    }
    leave();
}
// Until the drawing thread says it has caught up (screen_caught_up); behind() is asked with K held, so no word is lost.
static const u32 screen_key = 2; static bool screen_awaited;
void sleep_for_screen(bool (*behind)(void)) {
    enter();
    __atomic_store_n(&screen_awaited, true, __ATOMIC_SEQ_CST);
    if (behind()) wait_for(screen_key, ticks() + TICKS / 1000);
    __atomic_store_n(&screen_awaited, false, __ATOMIC_SEQ_CST);
    leave();
}
void screen_caught_up(void) {                  // from the drawing thread
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&screen_awaited, __ATOMIC_SEQ_CST)) return;
    pthread_mutex_lock(&K); wake_all(screen_key); dispatch(); pthread_mutex_unlock(&K);
}
void sleep_until(Ctx *c, s64 when) { (void)c; enter(); wait_for(0, when); leave(); }
FN(coreinit_OSSleepTicks) { (void)m; s64 t = A64(0); sleep_until(c, ticks() + (t > 0 ? t : 0)); }

FN(coreinit_OSDisableInterrupts) { (void)m; u32 was = !self->interrupts_off; self->interrupts_off = 1; RET(was); }
FN(coreinit_OSRestoreInterrupts) {
    (void)m;
    u32 was = !self->interrupts_off, on = A(0);
    self->interrupts_off = !on;
    if (on) { enter(); leave(); }
    RET(was);
}

// --- locks ---

FN(coreinit_OSInitMutex) { memset(m + A(0), 0, 0x2c); S32(A(0), 0x6d557458); }
void mutex_lock(Ctx *c, u32 p) {
    (void)c;
    enter();
    while (get_32(memory, p + 0x1c) && get_32(memory, p + 0x1c) != self->guest) wait_for(p, 0);
    put_32(memory, p + 0x1c, self->guest);
    put_32(memory, p + 0x20, get_32(memory, p + 0x20) + 1);
    leave();
}
static bool mutex_try(u32 p) {
    enter();
    u32 owner = get_32(memory, p + 0x1c);
    bool ok = !owner || owner == self->guest;
    if (ok) { put_32(memory, p + 0x1c, self->guest); put_32(memory, p + 0x20, get_32(memory, p + 0x20) + 1); }
    leave();
    return ok;
}
static void release_mutex(u32 p) { put_32(memory, p + 0x20, 0); put_32(memory, p + 0x1c, 0); wake_one(p); }
void mutex_unlock(Ctx *c, u32 p) {
    (void)c;
    enter();
    if (get_32(memory, p + 0x1c) == self->guest) {
        u32 n = get_32(memory, p + 0x20);
        if (n > 1) put_32(memory, p + 0x20, n - 1); else release_mutex(p);
    }
    leave();
}
FN(coreinit_OSLockMutex) { (void)m; mutex_lock(c, A(0)); }
FN(coreinit_OSTryLockMutex) { (void)m; RET(mutex_try(A(0))); }
FN(coreinit_OSUnlockMutex) { (void)m; mutex_unlock(c, A(0)); }
FN(coreinit_OSFastMutex_Init) { memset(m + A(0), 0, 0x2c); S32(A(0), 0x664d7458); S32(A(0) + 4, A(1)); }
FN(coreinit_OSFastMutex_Lock) { (void)m; mutex_lock(c, A(0)); }
FN(coreinit_OSFastMutex_TryLock) { (void)m; RET(mutex_try(A(0))); }
FN(coreinit_OSFastMutex_Unlock) { (void)m; mutex_unlock(c, A(0)); }

FN(coreinit_OSInitCond) { memset(m + A(0), 0, 0x1c); S32(A(0), 0x634e6456); }
FN(coreinit_OSWaitCond) {
    u32 cond = A(0), p = A(1);
    enter();
    u32 count = L32(p + 0x20);
    release_mutex(p);
    wait_for(cond, 0);
    while (L32(p + 0x1c)) wait_for(p, 0);
    S32(p + 0x1c, self->guest); S32(p + 0x20, count);
    leave();
}
FN(coreinit_OSSignalCond) { (void)m; enter(); wake_all(A(0)); leave(); }

FN(coreinit_OSInitEvent) { memset(m + A(0), 0, 0x24); S32(A(0), 0x65566e54); S32(A(0) + 0xc, A(1) != 0); S32(A(0) + 0x20, A(2)); }
static bool event_wait(u8 *m, u32 e, s64 deadline) {
    enter();
    bool ok = true;
    if (L32(e + 0xc)) { if (L32(e + 0x20)) S32(e + 0xc, 0); }
    else ok = wait_for(e, deadline);           // an auto-reset event is used up by the thread it wakes
    leave();
    return ok;
}
FN(coreinit_OSWaitEvent) { event_wait(m, A(0), 0); }
FN(coreinit_OSWaitEventWithTimeout) {          // r5:r6, nanoseconds
    s64 ns = A64(2);
    RET(event_wait(m, A(0), ticks() + ns / 1000000000 * TICKS + ns % 1000000000 * TICKS / 1000000000 + 1));
}
FN(coreinit_OSSignalEvent) {
    u32 e = A(0);
    enter();
    if (L32(e + 0x20)) { if (!L32(e + 0xc) && !wake_one(e)) S32(e + 0xc, 1); }
    else { S32(e + 0xc, 1); wake_all(e); }
    leave();
}
FN(coreinit_OSResetEvent) { enter(); S32(A(0) + 0xc, 0); leave(); }

// Senders wait on the queue's address + 0xc, receivers on + 0x1c.
FN(coreinit_OSInitMessageQueue) { u32 q = A(0); memset(m + q, 0, 0x3c); S32(q, 0x6d536751); S32(q + 0x2c, A(1)); S32(q + 0x30, A(2)); }
FN(coreinit_OSSendMessage) {
    u32 q = A(0), message = A(1), flags = A(2);
    enter();
    while (L32(q + 0x38) >= L32(q + 0x30)) {
        if (!(flags & 1)) { leave(); RET(0); }
        wait_for(q + 0xc, 0);
    }
    u32 size = L32(q + 0x30), first = L32(q + 0x34), used = L32(q + 0x38);
    if (flags & 2) { first = (first + size - 1) % size; S32(q + 0x34, first); }
    u32 slot = flags & 2 ? first : (first + used) % size;
    memcpy(m + L32(q + 0x2c) + slot * 16, m + message, 16);
    S32(q + 0x38, used + 1);
    wake_one(q + 0x1c);
    leave();
    RET(1);
}
FN(coreinit_OSReceiveMessage) {
    u32 q = A(0), message = A(1), flags = A(2);
    enter();
    while (!L32(q + 0x38)) {
        if (!(flags & 1)) { leave(); RET(0); }
        wait_for(q + 0x1c, 0);
    }
    u32 first = L32(q + 0x34);
    memcpy(m + message, m + L32(q + 0x2c) + first * 16, 16);
    S32(q + 0x34, (first + 1) % L32(q + 0x30));
    S32(q + 0x38, L32(q + 0x38) - 1);
    wake_one(q + 0xc);
    leave();
    RET(1);
}
FN(coreinit_OSInitThreadQueue) { memset(m + A(0), 0, 16); }
FN(coreinit_OSInitRendezvous) { memset(m + A(0), 0, 16); }
FN(coreinit_OSWaitRendezvous) {
    u32 r = A(0), mask = A(1);
    enter();
    S32(r + (u32)core_of(self) * 4, 1);
    wake_all(r);
    for (;;) {
        bool all = true;
        for (u32 i = 0; i < 3; i++) if (mask >> i & 1 && !L32(r + i * 4)) all = false;
        if (all) break;
        wait_for(r, 0);
    }
    leave();
    RET(1);
}

// Most of these loops are over long before this is called; the rest wait for
// a thread that may need this core or this host CPU.
// That thread may even be behind this one: the main thread waited for a worker, the
// worker for a lock, and the lock's owner for this core, for good. So a long wait
// lets the others run for a moment.
void spinning(Ctx *c) {
    const bool long_ = !(c->spins & 0xffff);
    if (!__atomic_load_n(&ready_count, __ATOMIC_RELAXED) && !__atomic_load_n(&stopped, __ATOMIC_RELAXED)) { if (long_) sched_yield(); return; }   // nobody to let in: leave the lock to others
    enter();
    if (long_ && !self->interrupts_off && best_ready(self->core)) wait_for(0, ticks() + TICKS / 10000);
    leave();
    if (long_) sched_yield();
}

// --- time ---

FN(coreinit_OSGetTime) { (void)m; RET64(ticks()); }
FN(coreinit_OSGetSystemTime) { (void)m; RET64(ticks() - start_ticks); }
FN(coreinit_OSGetTick) { (void)m; RET(ticks()); }
FN(coreinit_OSTicksToCalendarTime) {
    s64 t = A64(0);
    u32 out = A(2);
    time_t s = (time_t)(t / TICKS) + 946684800;
    struct tm d;
    gmtime_r(&s, &d);
    u32 us = (u32)(t % TICKS * 1000000 / TICKS);
    const int v[] = {d.tm_sec, d.tm_min, d.tm_hour, d.tm_mday, d.tm_mon, d.tm_year + 1900, d.tm_wday, d.tm_yday, (int)us / 1000, (int)us % 1000};
    for (u32 i = 0; i < 10; i++) S32(out + i * 4, (u32)v[i]);
}

// An alarm's callback runs on a thread of its own, ahead of all others.
typedef struct Alarm { struct Alarm *next; u32 guest, callback; s64 at, period; int core; } Alarm;
KEPT static Alarm *alarms;
KEPT static u32 alarm_key;
static void alarm_remove(u32 guest) {
    for (Alarm **l = &alarms; *l;) if ((*l)->guest == guest) { Alarm *a = *l; *l = a->next; kept_free(a, sizeof *a); } else l = &(*l)->next;
}
FN(runtime_alarm_thread) {
    for (;;) {
        enter();
        Alarm *due = NULL;
        for (Alarm *a = alarms; a; a = a->next) if (a->core == self->core && (!due || a->at < due->at)) due = a;
        if (!due || due->at > ticks()) { wait_for(alarm_key + (u32)self->core * 4, due ? due->at : 0); leave(); continue; }
        u32 args[2] = {due->guest, self->guest}, callback = due->callback;
        if (due->period) due->at += due->period; else alarm_remove(due->guest);
        leave();
        call_guest(c, callback, 2, args);
    }
    (void)m;
}
static void alarm_set(u32 guest, s64 at, s64 period, u32 callback) {
    enter();
    alarm_remove(guest);
    Alarm *a = kept_alloc(sizeof *a);
    *a = (Alarm){alarms, guest, callback, at, period, core_of(self)};
    alarms = a;
    wake_one(alarm_key + (u32)core_of(self) * 4);
    leave();
}
FN(coreinit_OSCreateAlarm) { memset(m + A(0), 0, 0x58); S32(A(0), 0x614c724d); }
FN(coreinit_OSSetAlarm) { (void)m; alarm_set(A(0), ticks() + A64(2), 0, A(4)); RET(1); }
FN(coreinit_OSSetPeriodicAlarm) { (void)m; alarm_set(A(0), A64(2), A64(4), A(6)); RET(1); }
FN(coreinit_OSCancelAlarm) { (void)m; enter(); alarm_remove(A(0)); leave(); RET(1); }
FN(coreinit_OSCancelAlarms) { (void)m; (void)c; }
FN(coreinit_OSSetAlarmUserData) { S32(A(0) + 0x50, A(1)); }
FN(coreinit_OSGetAlarmUserData) { RET(L32(A(0) + 0x50)); }

// --- the C library's locks ---

KEPT static u32 ghs_lock;
FN(coreinit___ghsLock) { (void)m; mutex_lock(c, ghs_lock); }
FN(coreinit___ghsUnlock) { (void)m; mutex_unlock(c, ghs_lock); }
FN(coreinit___ghs_flock_file) { (void)m; mutex_lock(c, ghs_lock); }
FN(coreinit___ghs_funlock_file) { (void)m; mutex_unlock(c, ghs_lock); }
FN(coreinit___ghs_flock_ptr) { (void)m; RET(ghs_lock); }
FN(coreinit___ghs_mtx_init) { u32 p = system_alloc(0x2c, 4); memset(m + p, 0, 0x2c); S32(A(0), p); }
FN(coreinit___ghs_mtx_dst) { S32(A(0), 0); }
FN(coreinit___ghs_mtx_lock) { mutex_lock(c, L32(A(0))); }
FN(coreinit___ghs_mtx_unlock) { mutex_unlock(c, L32(A(0))); }

void kernel_init(void) {
    start_ns = host_ns();
    start_ticks = (s64)(time(NULL) - 946684800) * TICKS;
    ghs_lock = system_alloc(0x2c, 4);
    alarm_key = system_alloc(12, 4);
}
void kernel_start_alarms(u32 address) {
    for (int core = 0; core < 3; core++) {
        u32 stack = system_alloc(0x10000, 64);
        thread_resume(thread_create(address, 0, 0, stack + 0x10000, -1, 1 << core, 0));
    }
}
