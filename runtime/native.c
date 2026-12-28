// Game functions done by hand: each FN(f_<address>) here stands in for the
// game's function there, which stays callable as o_<address>.
// (make train leaves this file out of the profile: next to the waiting in
// here, the whole rest of the game would look cold.)
#include "runtime.h"
#include <unistd.h>
#include "code.h"
#include "things.h"
#include "native.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// A worker's mark: 1 woken, 2 at work, 0 asleep. It starts only if nobody called it off meanwhile.
static bool worker_mark(u8 *m, u32 w, u32 from, u32 to) {
    u32 was = __builtin_bswap32(from);
    return __atomic_compare_exchange_n((u32 *)(m + w + 0x9c), &was, __builtin_bswap32(to), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

// The main thread's list of the scene (02712e78) is the longest job of a picture: it goes on for 2 ms after the workers
// are done. A quarter of it is the walk over the shapes for the colors (027b20fc), which makes its own state. So the main thread
// writes a call to another list for that walk and goes on, and a worker with nothing left to do records that list. What nobody
// took by the end the main thread does itself. Only walks for the colors: they share no shape with each other, but need
// what the depth pass before them noted at each shape. A walk gives the next one only the kind of model it ended with; 3 is
// what a new state starts with. OWN_WALKS=1: as before. WALK_CHECK=<file> (test): both ways, for scripts/walkcheck.py.
u32 gx2_call_later(Ctx *c, u8 *m, u32 list);
bool gx2_list_open(Ctx *c, u32 at, u32 size);
u32 gx2_list_at(Ctx *c, u32 *start);
void gx2_list_close(Ctx *c);
enum { WALKS = 3, WALK_ROOM = 1 << 20, WALK_PICTURES = 4, WALK_SHAPES = 24, SCENE = 0x3800, NEW_KIND = 3, W_POSTED = 1, W_TAKEN, W_DONE };
KEPT static struct { u32 state, list, size_at, size, r[8]; } walks[WALKS];
KEPT static u32 walk_lists, walk_count, walk_picture;      // of this picture: posted so far
KEPT static u32 walk_turn;                                // whose lists are next; shapes_now starts anew when a state is loaded, whose last lists aren't drawn yet
KEPT static u32 walks_open;                               // the main thread is at that list
static u32 walks_by[2];                                   // done by the main thread, by workers (statistics)
static FILE *walk_check;
static double ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static double list_ms, sync_ms;                           // WAITS=1: spent by the main thread at that list, and in all batches of jobs
static void list_say(double from) {
    static u32 n, picture; list_ms += ms_now() - from;
    const u32 now = __atomic_load_n(&shapes_now, __ATOMIC_RELAXED); if (now == picture) return;   // it is called for small lists too
    picture = now;
    if (!(++n % 300)) { fprintf(stderr, "walks: %u by the main thread, %u by workers; list %.3f ms, batches %.3f ms a picture\n", walks_by[0], walks_by[1], list_ms / 300, sync_ms / 300); list_ms = sync_ms = 0; }
}
static bool walk_take(u32 k) { u32 was = W_POSTED; return __atomic_compare_exchange_n(&walks[k].state, &was, W_TAKEN, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED); }
static void walk_do(Ctx *c, u8 *m, u32 k) {
    const u32 sp = R(1), lr = LR;
    R(1) = sp - 64; S32(R(1), sp); S32(R(1) + 8, NEW_KIND);
    for (u32 i = 0; i < 8; i++) R(3 + i) = walks[k].r[i];
    walks[k].size = 0;
    if (gx2_list_open(c, walks[k].list, WALK_ROOM - SCENE)) { LR = 0x275dee0; o_027b20fc(c, m); walks[k].size = gx2_list_at(c, NULL) - walks[k].list; gx2_list_close(c); }
    else fprintf(stderr, "walk: a list is open already\n");
    R(1) = sp; LR = lr;
    __atomic_store_n(&walks[k].state, W_DONE, __ATOMIC_RELEASE);
}
static int far_less = -1; static u32 shadow_walks;         // TEST: FAR_LESS=1 leaves out the walk for the far shadow map
FN(f_027b20fc) {
    if (far_less > 0 && ((Thread *)c->thread)->core == 1) {
        u32 r[8]; for (u32 i = 0; i < 8; i++) r[i] = R(3 + i);
        R(3) = L32(r[0] + 13576); R(4) = r[5]; LR = 0x2745598; f_027beafc(c, m);
        const u32 pass = R(3) & 0xff; for (u32 i = 0; i < 8; i++) R(3 + i) = r[i];
        if (pass == 12 && ++shadow_walks == 2) { R(3) = NEW_KIND; return; }
    }
    if (((Thread *)c->thread)->core != 1 || !walks_open || !(L32(R(5) + 20) & R(6)) || L32(R(5) + 32) < WALK_SHAPES || walk_count == WALKS) { o_027b20fc(c, m); return; }
    u32 r[8]; for (u32 i = 0; i < 8; i++) r[i] = R(3 + i);
    R(3) = L32(r[0] + 13576); R(4) = r[5]; LR = 0x2745598; f_027beafc(c, m);
    const u32 pass = R(3) & 0xff; for (u32 i = 0; i < 8; i++) R(3 + i) = r[i];
    if (pass) { o_027b20fc(c, m); return; }
    const u32 k = walk_count; u32 start, from = gx2_list_at(c, &start);
    walks[k].list = walk_lists + (walk_turn % WALK_PICTURES * WALKS + k) * WALK_ROOM;
    for (u32 i = 0; i < 8; i++) walks[k].r[i] = R(3 + i);
    walks[k].r[0] = walks[k].list + WALK_ROOM - SCENE; memcpy(m + walks[k].r[0], m + R(3), SCENE);   // the scene's settings change on the way
    if (walk_check) {
        o_027b20fc(c, m);
        const u32 head[4] = {start, from, gx2_list_at(c, NULL), k};
        if (start) { fwrite(head, 4, 4, walk_check); fwrite(m + start, 1, head[2] - start, walk_check); walks[k].state = W_POSTED; walk_count++; }
        return;
    }
    if (!(walks[k].size_at = gx2_call_later(c, m, walks[k].list))) { o_027b20fc(c, m); return; }
    __atomic_store_n(&walks[k].state, W_POSTED, __ATOMIC_RELEASE);
    __atomic_store_n(&walk_count, k + 1, __ATOMIC_RELEASE);
    R(3) = NEW_KIND;
}
FN(f_02712e78) {
    static int own = -1; if (own < 0) { own = getenv("OWN_WALKS") != NULL; const char *f = getenv("WALK_CHECK"); if (f) walk_check = fopen(f, "wb"); }   // TEST
    static int say = -1; if (say < 0) { say = getenv("WAITS") != NULL; far_less = getenv("FAR_LESS") != NULL; }   // TEST
    if (((Thread *)c->thread)->core == 1 && !walks_open) shadow_walks = 0;
    const bool ours = ((Thread *)c->thread)->core == 1 && !walks_open; const double from = say && ours ? ms_now() : 0;
    if (own || !ours) { o_02712e78(c, m); if (from) list_say(from); return; }
    if (!walk_lists) walk_lists = system_alloc(WALK_ROOM * WALKS * WALK_PICTURES, 64);
    const u32 now = __atomic_load_n(&shapes_now, __ATOMIC_RELAXED);
    if (now != walk_picture) { walk_picture = now; walk_turn++; walk_count = 0; }
    const u32 first = walk_count;
    __atomic_store_n(&walks_open, 1, __ATOMIC_RELEASE);
    o_02712e78(c, m);
    for (u32 k = walk_count; k-- > first;) if (walk_take(k)) { walk_do(c, m, k); walks_by[0]++; }
    for (u32 k = first; k < walk_count; k++) {
        while (__atomic_load_n(&walks[k].state, __ATOMIC_ACQUIRE) != W_DONE) SPIN();
        if (walk_check) { fwrite(&walks[k].size, 4, 1, walk_check); fwrite(m + walks[k].list, 1, walks[k].size, walk_check); }
        else S32(walks[k].size_at, walks[k].size);
    }
    __atomic_store_n(&walks_open, 0, __ATOMIC_RELEASE);
    if (from) list_say(from);
}
// A worker that is done with its jobs, while the main thread is at its list.
static void walks_help(Ctx *c, u8 *m) {
    while (!walk_check && __atomic_load_n(&walks_open, __ATOMIC_ACQUIRE)) {
        const u32 n = __atomic_load_n(&walk_count, __ATOMIC_ACQUIRE);
        for (u32 k = 0; k < n; k++) if (walk_take(k)) { walk_do(c, m, k); __atomic_fetch_add(&walks_by[1], 1, __ATOMIC_RELAXED); }
        if (n == WALKS) break;
        sleep_until(c, ticks() + TICKS / 20000);
    }
}
// BATCHES=1 (test): what each place that gives the workers jobs has to do, by its address, a picture.
typedef struct { uintptr_t lr; u32 times; bool alone; float work; u32 n, woken, alones; double at, wake, own, tail, wait, worked, late, all; } Batch;
static u32 taken; static Batch batches[32]; static int batches_said = -1, batch_now; static pthread_mutex_t batch_lock = PTHREAD_MUTEX_INITIALIZER;
static void batches_say(void) {
    static u32 from; if (!from) from = shapes_now;
    const u32 n = shapes_now - from; if (n < 300) return;
    pthread_mutex_lock(&batch_lock);
    for (int i = 0; i < 32 && batches[i].lr; i++) { Batch *b = &batches[i]; const double k = 1000. / n;
        if (b->n) fprintf(stderr, "BATCH %zx: %.2f a picture; us a picture: all %.0f, waking %.0f, own jobs %.0f, for theirs %.0f, wait %.0f; workers %.0f in %.2f wakes, first %.0f us late; alone %.2f, work %.0f\n", (size_t)b->lr, (double)b->n / n, b->all * k, b->wake * k, (b->own - b->tail) * k, b->tail * k, b->wait * k, b->worked * k, (double)b->woken / n, b->woken ? b->late * 1000 / b->woken : 0, (double)b->alones / n, b->work);
        *b = (Batch){.lr = b->lr, .at = b->at, .times = b->times, .alone = b->alone, .work = b->work}; }
    fprintf(stderr, "TAKEN %.2f a picture\n", (double)taken / n); taken = 0;
    pthread_mutex_unlock(&batch_lock); from = shapes_now;
}
// Some batches hold less work than it takes to wake the workers and to wait for them. SOLO=<us>: the main thread does those with less
// than that by itself. Each place's work is measured as it goes, and every 64th time the workers are asked again, as it may have grown.
static double solo; static bool helps; static double batch_worked;           // us the workers spent on this batch
static void batches_start(void) { batches_said = getenv("BATCHES") != NULL; solo = getenv("SOLO") ? atof(getenv("SOLO")) : 0; helps = getenv("HELPS") && atoi(getenv("HELPS")); if (batches_said || solo > 0 || helps) batches_said |= 2; }
FN(f_02680d58) {                                          // wakes the workers for a batch
    if (batches_said < 0) batches_start();
    const u32 self = R(3);
    if (!batches_said || ((Thread *)c->thread)->core != 1) { o_02680d58(c, m); return; }
    const uintptr_t by = (uintptr_t)__builtin_return_address(0) - (uintptr_t)f_02680d58;
    int i = 0; while (i < 31 && batches[i].lr && batches[i].lr != by) i++;
    Batch *b = &batches[i]; b->lr = by; __atomic_store_n(&batch_now, i, __ATOMIC_RELAXED);
    const double t = b->at = ms_now(); b->n++; b->times++;
    b->alone = solo > 0 && !L8(self + 84) && b->times > 8 && b->times % 64 && b->work < (float)solo;
    if (b->alone) {                                       // the same, but for the waking
        const u32 workers = L32(self + 64);
        S32(self + 64, 0); o_02680d58(c, m); S32(self + 64, workers); b->alones++;
    } else o_02680d58(c, m);
    b->wake += ms_now() - t;
}
FN(f_0269ec5c) {
    const u32 worker = L32(R(3) + 0x98);                  // number 0 is the main thread, which isn't woken
    static int slow = -1; if (slow < 0) slow = getenv("SLOW_WORKERS") ? atoi(getenv("SLOW_WORKERS")) : 0;   // TEST: up to that many us late
    if (slow && worker) { static __thread u32 x = 77; x = x * 1103515245 + 12345; if ((x >> 16) % 4 == 0) usleep((x >> 8) % (u32)slow); }
    if (worker && !worker_mark(m, R(3), 1, 2)) return;
    const double from = batches_said > 0 && worker ? ms_now() : 0; const int site = __atomic_load_n(&batch_now, __ATOMIC_RELAXED);
    o_0269ec5c(c, m);
    if (from) { const double t = ms_now(); pthread_mutex_lock(&batch_lock); batches[site].worked += t - from; batch_worked += (t - from) * 1000; batches[site].woken++; batches[site].late += from - batches[site].at; pthread_mutex_unlock(&batch_lock); }
    if (worker) walks_help(c, m);
}

// The wait for the workers. While a queue isn't done, the main thread takes the turn of a worker that hasn't started or
// wasn't woken: some jobs are for one certain worker. Once all are done, a worker that was woken but hasn't started is called
// off. The game's function does the rest; native.h says where in it these are called.
static double sync_from, sync_tail, sync_tails, sync_did;  // when it began, when the main thread's share was done, what went on waiting, when all jobs were done
static bool batches_on(Ctx *c) { return batches_said > 0 && ((Thread *)c->thread)->core == 1; }
static u32 worker_at(u8 *m, u32 self, u32 k) { return L32(L32(self + 0x44) + 4 * k); }
static void worker_forgets(Ctx *c, u8 *m, u32 worker) { R(3) = worker; LR = 0x2680e7c; f_0269eac8(c, m); }   // its list of queues, or it fills up
void jobs_look(Ctx *c) { if (batches_on(c) && !sync_tail) sync_tail = ms_now(); }
void jobs_queue_done(Ctx *c) {
    SYNC();                                                // ARM may otherwise read what the jobs made too early
    if (batches_on(c) && sync_tail) { const double t = ms_now() - sync_tail; batches[batch_now].tail += t; sync_tails += t; sync_tail = 0; }
}
void jobs_help(Ctx *c, u8 *m, u32 self) {
    const bool alone = batches_on(c) && batches[batch_now].alone; bool took = false;
    if (alone || (helps && batches_on(c))) for (u32 k = 1; k < L32(self + 0x40) && k < 3; k++) {
        const u32 w = worker_at(m, self, k);
        if (!(alone && worker_mark(m, w, 0, 2)) && !worker_mark(m, w, 1, 2)) continue;
        says_core(c, k == 1 ? 0 : 2); R(3) = w; LR = 0x2680e7c; o_0269ec5c(c, m); says_core(c, -1);
        took = true; taken++;
    }
    if (!took) SPIN();
}
void jobs_ending(Ctx *c, u8 *m, u32 self) {
    static int call_off = -1; if (call_off < 0) call_off = !getenv("ALL_WORKERS");   // TEST: none is called off
    const bool first = batches_on(c) && !sync_did, alone = first && batches[batch_now].alone;
    if (first) sync_did = ms_now();
    for (u32 k = 0; k < L32(self + 0x40); k++) {
        const u32 w = worker_at(m, self, k);
        if ((alone && k) || (call_off && !L8(self + 0x54) && worker_mark(m, w, 1, 0))) worker_forgets(c, m, w);
    }
}
FN(f_02680f98) {
    static int say = -1; if (say < 0) say = getenv("WAITS") != NULL;   // TEST
    const double from = say ? ms_now() : 0; const bool on = batches_on(c);
    if (on) { sync_from = ms_now(); sync_tail = sync_tails = sync_did = 0; }
    o_02680f98(c, m);
    SYNC();
    if (from) sync_ms += ms_now() - from;
    if (on) { Batch *b = &batches[batch_now]; const double t = ms_now(); b->wait += t - sync_did; b->own += sync_did - sync_from; b->all += t - b->at;
        pthread_mutex_lock(&batch_lock); const float work = (float)((sync_did - sync_from - sync_tails) * 1000 + batch_worked); batch_worked = 0; pthread_mutex_unlock(&batch_lock);
        b->work += (work - b->work) / (b->times < 8 ? (float)b->times : 8);
        if (batches_said & 1) batches_say(); }
}

// Once a picture every core turns over its small scratch memory. The game gives each core that job in turn and
// waits for it, which took 3.6 % of the main thread for next to no work. Nobody else works then, and the job only
// asks which core it is on: the main thread does all three. (The first time, with the memory not there yet: as before.)
FN(f_027be3a4) {
    static int before = -1; if (before < 0) before = getenv("EACH_CORE") != NULL;   // TEST: as before
    const u32 self = R(3);
    if (before || !R(4) || (L32(self + 20) & 0x380) != 0x380) { o_027be3a4(c, m); return; }
    for (int core = 0; core < 3; core++) { says_core(c, core); R(3) = self + 0xb4; LR = 0x27be450; f_027be32c(c, m); }
    says_core(c, -1);
}

// Where the game sets the frame rate its screens want (30 fps when byte 264 or
// 265 is set, as in split screen) once byte 266 says it changed. FRAME_CAP=30
// asks for 30 fps here, the way split screen does, once at start. Other caps
// are the main loop's, below.
static int half_rate; static u32 frame_cap = 60; static bool between_too;   // between_too: INTERPOLATE=1, see render_vk.c
bool background = true;
static u32 racers = 12, steps_most = 4, kart_every = 2; static float kart_far;   // RACERS, STEPS_MOST, KART_EVERY and KART_FAR, each where it's used
static u32 number(const char *name, u32 usual, u32 low, u32 high) { const char *v = getenv(name); const int n = v ? atoi(v) : (int)usual; return n < (int)low ? low : n > (int)high ? high : (u32)n; }
void native_settings(void) {
    racers = number("RACERS", 12, 2, 12); steps_most = number("STEPS_MOST", 4, 2, 8); kart_every = number("KART_EVERY", 2, 1, 8);
    kart_far = getenv("KART_FAR") ? (float)atof(getenv("KART_FAR")) : 0;
    if (kart_every > 2 && kart_far > 0) kart_far = 600;   // every third step: from nearer they fall behind, from 1000 it saves next to nothing more
    const int cap = getenv("FRAME_CAP") ? atoi(getenv("FRAME_CAP")) : 60; frame_cap = cap < 30 ? 30 : cap > 60 ? 60 : (u32)cap;
    between_too = setting_on("INTERPOLATE"); half_rate = frame_cap == 30; background = !getenv("BACKGROUND") || setting_on("BACKGROUND");
}
FN(f_02472494) {
    KEPT static int is = -1; const int want = half_rate;
    if (want != is && (want || is >= 0)) { S8(R(3) + 266, 1); S8(R(3) + 265, want); }
    else if (want) S8(R(3) + 265, 1);
    is = want;
    const u32 at = L32(0x101a2448) + 116, now = L32(at);   // it looks at the mode; ours changes from turn to turn
    S32(at, (now & ~1u) | (L32(L32(0x1015dff0) + 752) & 1));
    o_02472494(c, m);
    S32(at, now);
}

// Unpacks the next r5 bytes at r4 of a Yaz0 file into the unpacker at r3: 0 where
// to, 4 bytes left to make, 12 mask, 13 flags, 16 step, 22 header bytes to come.
// The last bytes of a piece or a file are left to the game's function.
FN(f_026882fc) {
    u32 self = R(3), left = R(5), room = L32(self + 4), mask = L8(self + 12), flags = L8(self + 13);
    if (!L8(self + 22) && !L32(self + 16)) {
        const u8 *from = m + R(4); u8 *to = m + L32(self);
        while (left > 9 && (s32)room > 0x111 + 16) {
            if (!mask) { flags = *from++; left--; mask = 0x80; }
            if (flags == 0xff && mask == 0x80) { memcpy(to, from, 8); to += 8; from += 8; left -= 8; room -= 8; mask = 0; continue; }
            if (flags & mask) { *to++ = *from++; left--; room--; }
            else {
                u32 a = *from++, back = ((a & 15) << 8 | *from++) + 1, n = (a >> 4 ? a >> 4 : *from++ + 16u) + 2;
                left -= a >> 4 ? 2 : 3; room -= n;
                if (back >= 16) for (u32 i = 0; i < n; i += 16) memcpy(to + i, to + i - back, 16);
                else for (u32 i = 0; i < n; i++) to[i] = (to - back)[i];
                to += n;
            }
            mask >>= 1;
        }
        R(4) = (u32)(from - m); R(5) = left;
        S32(self, (u32)(to - m)); S32(self + 4, room); S8(self + 12, mask); S8(self + 13, flags);
    }
    o_026882fc(c, m);
}

// A manager of things that load in the background has 12 lists, walked by the
// main thread each frame (f_02318d6c). Another thread sets a list up
// (f_023185a0) or takes it down (f_02318930), and the game shows a new list
// before it has cleared it: on the RG DS 3 % of all starts crashed on what was in
// that memory before. So nobody walks the lists while one of them changes.
KEPT static u32 changing, walkers;
static void lists_change(Ctx *c, u8 *m, Fn *change) {
    __atomic_fetch_add(&changing, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&walkers, __ATOMIC_SEQ_CST)) SPIN();
    change(c, m);
    __atomic_fetch_sub(&changing, 1, __ATOMIC_SEQ_CST);
}
FN(f_023185a0) { lists_change(c, m, o_023185a0); }
FN(f_02318930) { lists_change(c, m, o_02318930); }
FN(f_02318d6c) {
    __atomic_fetch_add(&walkers, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&changing, __ATOMIC_SEQ_CST)) o_02318d6c(c, m);
    __atomic_fetch_sub(&walkers, 1, __ATOMIC_SEQ_CST);
}

// A music stream whose header can't be read (left again at once, say): the game
// tells its sound thread so without having written whose it is, and that thread
// then used player 0. So the player and its number are written first.
FN(f_025ffe10) {
    S32(A(1) + 16, L32(A(0) + 16)); S16(A(1) + 88, L16(A(0) + 52));
    o_025ffe10(c, m);
}

// Draws a Mii's face into a picture. A Grand Prix does so for 7 Miis, but none is ever
// made here (the console's own Mii data isn't there): what it would draw is whatever was
// in that memory, zeros at first and after a few races garbage. So no face, and the
// answer the game gets when there's nothing to draw.
FN(f_029d211c) { (void)m; RET(1); }
// Sets such a face's expression, with a number from the same memory: this crashed after every cup.
FN(f_029d0e30) { (void)c; (void)m; }

// sead::PerspectiveProjection's and OrthoProjection's matrices. TALL=1.3333
// shows more above and below on a 4:3 screen: the TV's pictures are made that
// much higher (guest_gpu.h) and what fills them sees that much more.
static __thread bool for_pad;                  // the GamePad's own screen is being laid out or drawn: that stays 16:9
static float taller(void) { static float k; if (!k) k = getenv("TALL") ? (float)atof(getenv("TALL")) : 1; return for_pad ? 1 : k; }
static float real_at(const u8 *m, u32 a) { union { u32 u; float f; } v = {L32(a)}; return v.f; }
static void real_to(u8 *m, u32 a, float f) { union { float f; u32 u; } v = {f}; S32(a, v.u); }
FN(f_02677aa8) {                               // 168: the tangent of half the height, 172: the aspect
    const u32 p = R(3); const float k = taller(), t = real_at(m, p + 168), a = real_at(m, p + 172);
    const bool tv = k != 1 && fabsf(a - 16.f / 9) < 0.0008f;            // the GamePad's is 854x480
    if (tv) { real_to(m, p + 168, t * k); real_to(m, p + 172, a / k); }
    o_02677aa8(c, m);
    if (tv) { real_to(m, p + 168, t); real_to(m, p + 172, a); }
}
// The same camera as the shadows and lights know it, which find each pixel's place
// again from its depth. f3: the angle of view, f4: the aspect.
FN(f_026b5440) {
    const float k = taller();
    if (k != 1 && fabs(c->f[4][0] - 16. / 9) < 0.0008) { c->f[3][0] = 2 * atanf(tanf((float)c->f[3][0] / 2) * k); c->f[4][0] = (float)c->f[4][0] / k; }
    o_026b5440(c, m);
}
FN(f_02677edc) {                               // 156 to 168: top, bottom, left, right
    const u32 p = R(3); const float k = taller(), top = real_at(m, p + 156), bottom = real_at(m, p + 160), wide = fabsf(real_at(m, p + 168) - real_at(m, p + 164)), high = fabsf(top - bottom);
    const bool copy = wide > 853 && wide < 855;   // the TV's picture on the GamePad, 854x480
    const bool tv = k != 1 && !copy && high > 0 && wide / high > 1.7f && wide / high < 1.8f;
    if (tv) { const float mid = (top + bottom) / 2, half = (top - bottom) / 2 * k; real_to(m, p + 156, mid + half); real_to(m, p + 160, mid - half); }
    o_02677edc(c, m);
    if (tv) { real_to(m, p + 156, top); real_to(m, p + 160, bottom); }
}

// nw::lyt's panes: 12 parent, 32 height above the middle, 60 size, 72 matrix on
// the screen, 128 name. The menus and the race's numbers are laid out for
// 1280x720: what covers all of that is drawn taller, and what sits near its top
// or bottom moves out to the edge of the taller picture.
static bool named(const u8 *m, u32 pane, const char *name) { return pane && !strcmp(STR(pane + 128), name); }
static void backdrop(Ctx *c, u8 *m, Fn *draw) {
    const u32 p = R(3); const float k = taller(), wide = real_at(m, p + 60) * fabsf(real_at(m, p + 72)), high = real_at(m, p + 64) * fabsf(real_at(m, p + 92)), y = real_at(m, p + 100);
    const bool shade = named(m, p, "P_Border_T");   // the menus': 600 high, from the top edge to P_Border_B, which moves to the bottom one
    if (k == 1 || (!shade && (high < 700 || fabsf(y) > 40)) || strstr(STR(p + 128), "Logo")) { draw(c, m); return; }
    u32 was[8]; memcpy(was, m + p + 72, 32);
    const bool picture = k > 1.5f || (wide < 1270 && !strncmp(STR(p + 128), "P_", 2));   // keeps its shape: a figure, and on a square screen everything, with the sides cut off
    for (u32 i = 0; i < 4; i++) { if (picture && i < 3) real_to(m, p + 72 + 4 * i, real_at(m, p + 72 + 4 * i) * k); if (i < 3 || !shade) real_to(m, p + 88 + 4 * i, real_at(m, p + 88 + 4 * i) * (shade ? 1 + (k - 1) * 720 / high : k)); }
    draw(c, m);
    memcpy(m + p + 72, was, 32);
}
FN(f_02498f2c) { backdrop(c, m, o_02498f2c); }
FN(f_02499154) { backdrop(c, m, o_02499154); }
FN(f_025d812c) {                               // a pane's matrix, then its children's
    const u32 p = R(3), over = L32(p + 12); const float k = taller(), y = real_at(m, p + 32);
    const bool group = k != 1 && fabsf(y) > 150 && (named(m, over, "RootPane") || named(m, over, "N_All_00"));
    if (group) { const float far = fabsf(y) > 210 ? 1 : (fabsf(y) - 150) / 60; real_to(m, p + 32, y + copysignf(far * 360 * (k - 1), y)); }
    o_025d812c(c, m);
    if (group) real_to(m, p + 32, y);
}

// A panel's animations, one after the other, then those of the panels in it. While none of a panel's own has moved
// since they were last put on, putting them on again ends in what is there already, so native.h leaves that out.
// PANELS=1 (test): as the game does it.
static KEPT uint32_t panel_binds = 1;              // changes when an animation gets other things to move, so that memory used again isn't mistaken
FN(f_025d39b0) { __atomic_add_fetch(&panel_binds, 1, __ATOMIC_ACQ_REL); o_025d39b0(c, m); }
FN(f_025d3b30) { __atomic_add_fetch(&panel_binds, 1, __ATOMIC_ACQ_REL); o_025d3b30(c, m); }
FN(f_025d3b6c) { __atomic_add_fetch(&panel_binds, 1, __ATOMIC_ACQ_REL); o_025d3b6c(c, m); }
static __thread bool in_panel;
FN(f_025d38f0) { if (!in_panel) __atomic_add_fetch(&panel_binds, 1, __ATOMIC_ACQ_REL); o_025d38f0(c, m); }   // put on from elsewhere: it may have moved what another one holds
static __thread bool panel_still;
bool panel_stands(u8 *m, u32 animation) {
    if (panel_still) S32(animation + 44, L32(animation + 44) & ~7u);   // what moving on by nothing does
    return panel_still;
}
FN(f_025e2648) {
    static int how = -1; if (how < 0) how = getenv("PANELS") ? atoi(getenv("PANELS")) : 0;
    static KEPT struct { u32 at, binds; uint64_t key; } seen[1 << 11];
    const u32 p = R(3), list = p + 4, h = p * 2654435761u >> 21, binds = __atomic_load_n(&panel_binds, __ATOMIC_ACQUIRE);
    uint64_t key = 1; bool stands = true;
    for (u32 a = L32(list); a != list; a = L32(a)) {
        const u32 v[] = {a, L32(a + 12), L8(a + 16), L32(a + 28), L16(a + 32), L32(a + 20)};
        for (u32 i = 0; i < 6; i++) key = (key ^ v[i]) * 0x9e3779b97f4a7c15ull, key ^= key >> 29;
        if (L32(a + 36) << 1) stands = false;                 // its speed
    }
    const bool same = stands && seen[h].at == p && seen[h].binds == binds && seen[h].key == key;
    seen[h].at = p; seen[h].binds = binds; seen[h].key = key;
    const bool was_in = in_panel; in_panel = true;
    panel_still = how != 1 && same;                        // the panels in it come after its own animations
    o_025e2648(c, m);
    in_panel = was_in; panel_still = false;
}

// Gets a model ready for a picture: seen or not, and its matrices, in one of two copies the GPU reads. CROWD=1 (a test):
// spectators and flags only every second picture, half of them in each; between, their matrices
// stay as they were (R(4): which parts to do). Whether they are seen is worked out each time, or they'd be gone for that picture.
static bool only_looks_on(const char *name) {
    static const char *const those[] = {"CmnToad", "CmnGroup", "CmnYoshi", "CmnHeyho", "CmnNokonoko", "CmnPatapata", "CmnBros", "CmnHawk", "PitToad", "SnorkelToad", "SpaceToad", "FcGallery", "Flag"};
    for (u32 i = 0; i < sizeof those / sizeof *those; i++) if (!strncmp(name, those[i], strlen(those[i]))) return true;
    return false;
}
// What the "Crowd" setting leaves out: only to look at, and many small draws each.
bool only_background(const char *name) {
    static const char *const names[] = {"FcGallery", "FcClown", "CmnGroupAndience", "CmnGroupToad", "CmnToad", "CmnYoshi", "CmnHeyho", "CmnNokonoko", "PitToad", "PitToadW", "PitToadWro", "SnorkelToad", "SpaceToad", "RelayCar", "JugemObj"};
    for (u32 i = 0; *name && i < sizeof names / sizeof *names; i++) if (!strcmp(name, names[i])) return true;
    return false;
}
// Whether a model is one of those, by the name of the file it's in, found by looking back for its header. Lakitu isn't:
// he carries karts. Several threads ask; how far back the header is stays known, and is checked each time.
static bool crowd_model(u8 *m, u32 at) {
    static u64 known[1 << 10];                             // model << 32 | how far back, 1 without a header
    if (at < 0x10000000u || at >= 0x50000000u || L32(at) != 0x464d444cu) return false;
    u64 *k = &known[at * 2654435761u >> 22], was = __atomic_load_n(k, __ATOMIC_RELAXED); u32 back = (u32)was, h = at - back;
    if (was >> 32 != at || (back != 1 && (L32(h) != 0x46524553u || L32(h + 12) <= back))) {
        h = at & ~255u; for (u32 i = 0; i < 24576 && h > 0x10000000u && L32(h) != 0x46524553u; i++) h -= 256;
        back = L32(h) == 0x46524553u && L32(h + 12) > at - h ? at - h : 1;
        __atomic_store_n(k, (u64)at << 32 | back, __ATOMIC_RELAXED);
    }
    if (back == 1) return false;
    const char *name = STR(h + 0x14 + L32(h + 0x14)); return strcmp(name, "JugemObj") && only_background(name);
}
FN(f_02729eb4) {
    if (!background && crowd_model(m, L32(R(3) + 108))) return;   // not got ready is not seen, so it isn't recorded either
    static int on = -1, say; if (on < 0) { say = getenv("WAITS") != NULL; on = getenv("CROWD") ? atoi(getenv("CROWD")) : 0; }
    static struct { u32 at, file, done; bool looks_on; } seen[1 << 12]; static uint32_t all, left;
    if (!on) { o_02729eb4(c, m); return; }
    const u32 p = R(3), h = p * 2654435761u >> 20, file = L32(p + 108), now = __atomic_load_n(&shapes_now, __ATOMIC_RELAXED);
    if (seen[h].at != p || seen[h].file != file) {
        seen[h].at = p; seen[h].file = file; seen[h].done = 0;
        seen[h].looks_on = file >= 0x10000000u && file < 0x50000000u && L32(file) == 0x464d444cu && only_looks_on(STR(file + 4 + L32(file + 4)));
    }
    if (say && __atomic_add_fetch(&all, 1, __ATOMIC_RELAXED) % 60000 == 0) fprintf(stderr, "crowd: %u of 60000 models left as they were\n", __atomic_exchange_n(&left, 0, __ATOMIC_RELAXED));
    if (seen[h].looks_on && seen[h].done == now - 1 && (now + h) & 1) { __atomic_fetch_add(&left, 1, __ATOMIC_RELAXED); R(4) &= ~(u32)on; o_02729eb4(c, m); return; }
    o_02729eb4(c, m); seen[h].done = now;
}

// KartDirector's step for the karts the computer drives. AUTO=1, for tests: the player's kart
// becomes one of them, by the call the game makes for it past the finish line.
FN(f_02182fd8) {
    static int by_itself = -1;
    if (by_itself < 0) by_itself = getenv("AUTO") != NULL;
    if (by_itself) { const u32 self = R(3), lr = LR; R(4) = 0; R(5) = 1; LR = 0x2182fd8; f_02181578(c, m); R(3) = self; LR = lr; }
    o_02182fd8(c, m);
}

// Karts far from the player's cost as much as near ones. KART_FAR=<distance>, a test: every other step, those
// the computer drives and that are further away only move on as fast and as turned as they were (job 0, 021a7e34);
// forces, collisions, the driver and the models (jobs 1 and 2) wait for the next step. Off without it.
// KART_EVERY=<steps>: they get those only every so many steps, 2 without it. With 4 they fall behind on some courses.
enum { KARTS = 16 };
static struct { u32 kart; bool waits; } kart_waits[KARTS];   // set by the main thread before the step's jobs
static u32 kart_n, karts_waited, karts_all;
static bool kart_waiting(u32 k) { for (u32 i = 0; i < kart_n; i++) if (kart_waits[i].kart == k) return kart_waits[i].waits; return false; }
static u32 kart_parts[3];                                 // recorded, axles left out, wheels' shadows left out (WAITS=1)
FN(f_021830e0) {                                          // all karts' step
    const float far = kart_far; const u32 every = kart_every;
    KEPT static u32 step; step++; kart_n = 0;
    const u32 n = L32(R(3) + 52), list = L32(R(3) + 56);
    if (far > 0 && n <= KARTS) {
        const u8 *body[KARTS]; bool near[KARTS];
        for (u32 i = 0; i < n; i++) { const u32 k = L32(list + i * 4), v = L32(k + 4); kart_waits[i].kart = k; body[i] = m + L32(v + 20); near[i] = !i || !L8(v + 102); }   // the first is the player's, also when the computer takes over
        for (u32 i = 0; i < n; i++) {
            bool close = near[i];
            for (u32 j = 0; j < n && !close; j++) if (near[j]) {
                float d = 0; for (u32 x = 0x24; x < 0x30; x += 4) { const float e = real_at((u8 *)body[i], x) - real_at((u8 *)body[j], x); d += e * e; }
                close = !(d > far * far);
            }
            kart_waits[i].waits = !close && (step + i) % every; karts_waited += kart_waits[i].waits;
        }
        kart_n = n; karts_all += n;
        if (!(step % 600) && getenv("WAITS")) { fprintf(stderr, "karts: %u of %u steps left out\n", karts_waited, karts_all); karts_waited = karts_all = 0; }
    }
    static int say = -1; if (say < 0) say = getenv("WAITS") != NULL;   // TEST
    if (say && !(step % 600)) { fprintf(stderr, "kart parts: %u recorded, %u axles and %u wheels' shadows left out\n", kart_parts[0], kart_parts[1], kart_parts[2]); memset(kart_parts, 0, sizeof kart_parts); }
    o_021830e0(c, m);
    kart_n = 0;                                           // the jobs may run from elsewhere too
    static FILE *log; static int on = -1; if (on < 0) { const char *f = getenv("KART_LOG"); on = f != NULL; if (f) log = fopen(f, "wb"); }   // TEST
    if (log && !(step % 6)) for (u32 i = 0; i < n; i++) {
        const u32 k = L32(list + i * 4), b = L32(L32(k + 4) + 20); const float w[6] = {(float)step, (float)i, real_at(m, b + 0x24), real_at(m, b + 0x28), real_at(m, b + 0x2c), kart_waits[i].waits};
        fwrite(w, 4, 6, log);
    }
}
FN(f_021a7f1c) { if (!kart_waiting(R(3))) o_021a7f1c(c, m); }
FN(f_021a8058) { if (!kart_waiting(R(3))) o_021a8058(c, m); }

// The loader's orders. The game gives one while the last picture of the course before is recorded but not
// yet sent, and the new course goes where the old one lay: a console is quick enough, here it was drawn from
// what had already been overwritten. So first three more pictures, or a second if the game waits for the loader.
// Order 1 loads a course; 10 comes 18 times in a row at the start and replaces nothing.
void gx2_counts(u64 *f, u64 *d, u64 *v);
u32 course_loads;
FN(f_02427e64) {
    u64 from, now, draws, vertices; const s64 late = ticks() + TICKS;
    if (R(4) == 1) __atomic_add_fetch(&course_loads, 1, __ATOMIC_RELEASE);   // see idle_most
    gx2_counts(&from, &draws, &vertices); now = from;
    while (R(4) != 10 && now - from < 3 && ticks() < late) { sleep_until(c, ticks() + TICKS / 1000); gx2_counts(&now, &draws, &vertices); }
    o_02427e64(c, m);
}

// The main loop: a step of 1/59.94 s each turn. A turn can do two things for the picture: send the lists the
// turn before recorded, then show a picture and record the next one's. In the game's 60 fps mode (bit 0 at 116
// is 0) every turn does both, in its 30 fps mode bit 1 says which of the two. Here the clock chooses for each
// turn: both while the game keeps up (unless 30 fps is asked for), one after the other when it is behind, and
// between sending and showing up to two turns with neither. Nowhere else: lists that are recorded and not
// sent next leave the world black. So the game keeps its speed at any frame rate, down to four steps a
// picture, or STEPS_MOST; a device too slow for that slows down. After a load or a pause it starts afresh.
// Under a frame cap some pictures get two steps though there is time: every second at 40, every fifth at 50.
u32 game_steps;
static u32 recorded[2];                                   // the steps the last pictures show, the newest first
// How many steps the picture shown now is after the one before it, for the screen to keep them as far apart. 0: no cap, as they come, unless pictures are made in between.
u32 picture_steps(void) { return frame_cap < 60 || between_too ? recorded[0] - recorded[1] : 0; }
s64 turn_ends;                                            // for GX2WaitForVsync: the turn's end by the clock
KEPT static bool extra, unsent;                           // in save states: the lists would be out of turn
void gx2_start(void);
void gx2_wait_owed(Ctx *c);
extern bool drawing_later;
static u32 turn_flags = 3;                                 // this turn's: 0 sends one picture and records the next
FN(f_026754ac) {                                          // sends a picture's lists
    if (extra) return;
    gx2_wait_owed(c);
    o_026754ac(c, m);
    static int late = -1; if (late < 0) late = getenv("LATE") != NULL;   // TEST
    if (!late) gx2_start();
}
FN(f_0243a2e4) {
    if (extra) return;
    static int later = -1; if (later < 0) later = getenv("LATER") && atoi(getenv("LATER"));   // TEST
    drawing_later = later && !(turn_flags & 3);
    o_0243a2e4(c, m);
    drawing_later = false;
}          // shows it
FN(f_0243a0cc) {                                          // ends a turn, and waits for the screen
    static s64 due; static u32 extras;
    const s64 step = TICKS * 1000ll / 59940, now = ticks(); const u32 at = R(3) + 116, flags = L32(at);
    game_steps++; due += step;
    if (now - due > TICKS / 4 || due - now > 2 * step) due = now;
    const bool behind = now - due >= step, half = L32(L32(0x1015dff0) + 752) & 1;   // the mode the game asked for
    if (!extra) unsent = (flags & 3) != 1;                // bit 1 is the next turn's already
    static u32 early;                                     // how far the pictures are ahead of the cap, in steps / frame_cap
    if (unsent) {                                         // this turn recorded one
        const u32 took = (game_steps - recorded[0]) * frame_cap;
        early = took > early + 60 ? 0 : early + 60 - took;
        recorded[1] = recorded[0]; recorded[0] = game_steps;
    }
    const bool spare = early + 60 >= 2 * frame_cap;
    extra = !unsent && behind && extras + 2 < steps_most;
    extras = extra ? extras + 1 : 0;
    S32(at, (flags & ~3u) | (!unsent ? extra ? 3 : 1 : half || behind || spare ? 3 : 0));
    turn_flags = L32(at); turn_ends = due;
    o_0243a0cc(c, m);
    turn_ends = 0;
}

// A shape is recorded into a list (r3 the shape, r4 the state: 2050 its view, 2051 the kind of pass: 2 depth and
// normals, 0 the colors where the depth is that, 12 the shadow maps, near and far).
// See things.h. Several threads record at once, also the same shape for two passes.
static Shape *shape_get(u64 key, u32 now) {
    const u32 h = (u32)((key * 0x9e3779b97f4a7c15u) >> 51);
    for (u32 i = 0; i < 8; i++) {
        Shape *s = &shapes[(h + i) % SHAPES]; u64 was = __atomic_load_n(&s->key, __ATOMIC_ACQUIRE);
        if (was == key) return s;
        if (was && now - (__atomic_load_n(&s->plan, __ATOMIC_RELAXED) >> 2) < 200) continue;
        if (__atomic_compare_exchange_n(&s->key, &was, key, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || was == key) return s;   // plan is old: it starts anew
    }
    return NULL;
}
// A model has for each view (at 60, 0x18 bytes) the sizes on screen, as parts of its height, at which it changes to
// its first and second simpler version and vanishes; 20 points to the level in use, which a kart's parts share.
// Karts, wheels and axles have a second version, but the size for it is 0.001: never. KART_LOD=<size>, a test:
// from that size on they use it, drivers too, and axles and the wheels' shadows are left out. Off without it.
static bool kart_part_left(u8 *m, u32 shape, u32 state, u32 pass, u32 level) {
    static float size = -1; static bool say; if (size < 0) { say = getenv("WAITS") != NULL; size = getenv("KART_LOD") ? (float)atof(getenv("KART_LOD")) : 0; }   // TEST
    if (size <= 0) return false;
    const u32 model = L32(shape), v = L32(model + 60) + L8(state + 2050) * 0x18u, second = L32(v + 4);
    const bool kart = second == 0x3a83126f || (real_at(m, v + 4) == size && !L32(v + 8)), driver = L32(v) == 0x3d656042 || L32(v) == 0x3db851ec;
    if (!kart && !driver) return false;
    const char *name = (const char *)m + L32(model + 108) + 4 + L32(L32(model + 108) + 4);
    const bool arm = !strncmp(name, "Arm", 3), tire = !strncmp(name, "Tire", 4);
    if (kart && (arm || tire || !strncmp(name, "Body", 4) || !strncmp(name, "Wing", 4)) && real_at(m, v + 4) < size) real_to(m, v + 4, size);
    if (!kart && real_at(m, v + 4) > 0.02f && real_at(m, v + 4) < size && real_at(m, v) > size) real_to(m, v + 4, size);
    const bool small = level >= 2, axle = small && arm, shadow = small && tire && pass == 12;
    if (say) { if (axle) kart_parts[1]++; else if (shadow) kart_parts[2]++; else kart_parts[0]++; }
    return axle || shadow;
}
FN(f_02739678) {
    const u32 every = shapes_every, now = __atomic_load_n(&shapes_now, __ATOMIC_RELAXED) & 0x3fffffff, state = R(4), pass = L8(state + 2051);
    Shape *s = every && (pass == 0 || pass == 2 || pass == 12) ? shape_get((u64)R(3) << 8 | L8(state + 2050) << 1 | (pass == 12), now) : NULL;
    if (s && kart_part_left(m, R(3), state, pass, R(5))) return;
    if (!s) { o_02739678(c, m); return; }
    u32 plan = __atomic_load_n(&s->plan, __ATOMIC_RELAXED);
    if (plan >> 2 != now) {
        if (now - (plan >> 2) > 8) { __atomic_store_n(&s->hidden, 0, __ATOMIC_RELAXED); __atomic_store_n(&s->left, 0, __ATOMIC_RELAXED); s->next = 0; }
        const u32 hidden = __atomic_load_n(&s->hidden, __ATOMIC_RELAXED), next = __atomic_load_n(&s->next, __ATOMIC_RELAXED);
        const bool out = hidden >= 2 && now < next, ask = !out && (hidden || now >= next);
        const u32 mine = now << 2 | (u32)ask << 1 | out;
        if (__atomic_compare_exchange_n(&s->plan, &plan, mine, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            plan = mine;
            if (ask) __atomic_store_n(&s->next, now + (hidden >= 2 ? every : hidden ? 1 : 8 + (u32)(s->key >> 12) % 4), __ATOMIC_RELAXED);
        }
    }
    if (plan & 1) {
        shapes_said[1]++;
        static int check = -1; if (check < 0) check = getenv("HIDE_CHECK") != NULL;   // TEST: draw it all the same, and count what would be missing
        if (check) { gx2_shape(c, m, (u32)(s - shapes) + 1 | pass << 16 | SHAPE_ASK | SHAPE_CHECK); o_02739678(c, m); gx2_shape(c, m, 0); }
        return;
    }
    const u32 word = (u32)(s - shapes) + 1 | pass << 16;
    if (__atomic_load_n(&s->left, __ATOMIC_ACQUIRE) == pass + 1 && now < s->left_until) { shapes_said[2]++; if (s->left_marks) gx2_shape(c, m, word | SHAPE_LEFT); return; }
    shapes_said[0]++; if (plan & 2) shapes_said[3]++;
    gx2_shape(c, m, word | (plan & 2 ? SHAPE_ASK : 0));
    o_02739678(c, m);
    gx2_shape(c, m, 0);
}

// The panels of a layer (r4), recorded by a worker. 8 and 9 are the GamePad's own screen, in menus and races
// alike (the map, who is where). Nobody sees it, and guest_gpu.h leaves its draws out: 190 a picture that needn't be recorded.
enum { PAD_LAYERS = 1 << 8 | 1 << 9 };
static bool pad_screen(void) { static int all = -1; if (all < 0) all = getenv("PAD_SCREEN") || setting_on("BOTTOM"); return all; }   // TEST: as the game does it
FN(f_0249d4e4) {
    const bool pad = R(4) < 32 && 1u << R(4) & PAD_LAYERS; if (pad && !pad_screen()) return;
    for_pad = pad; o_0249d4e4(c, m); for_pad = false;
}
// Works out where a panel's parts are (12: it says itself which layers it is on, or else 16: a bit for each).
// Its animations have run by then, so the game sees them end all the same.
FN(f_024952f8) {
    const u32 p = R(3), layers = L32(p + 16);
    const bool pad = !L32(p + 12) && layers && !(layers & ~PAD_LAYERS); if (pad && !pad_screen()) return;
    for_pad = pad; o_024952f8(c, m); for_pad = false;
}

// The settings of the next race become the current ones: 12 places of 28 bytes from 28 on, one a kart: body, tires,
// glider, driver, a word, who drives (0 the player, 1 the computer, 4 nobody), team; then the numbers of karts, players
// and computer drivers. RACERS=<number> leaves computer drivers out, from the last place on. An empty place is as in the title's races of four.
FN(f_02451834) {
    const u32 self = R(3); o_02451834(c, m);
    const u32 now = L32(self + 328), info = now + 28, few = racers, all = L32(info + 380);
    if (L32(info + 344) >= 5 || all != 12 || few >= all) return;
    u32 left = 0; for (u32 i = 0; i < 12; i++) if (i < few) left++; else { const u32 p = info + i * 28; for (u32 k = 0; k < 4; k++) S32(p + k * 4, ~0u); S32(p + 16, 0); S32(p + 20, 4); S32(p + 24, 2); }
    S32(info + 380, left); S32(info + 388, left - L32(info + 384));
    fprintf(stderr, "race: %u karts\n", left);
}
