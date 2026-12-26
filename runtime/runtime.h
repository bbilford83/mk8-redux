#pragma once
#include "ppc.h"
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "state.h"

// A system function's arguments and result.
#define A(n) c->r[3 + (n)]
#define A64(n) ((s64)((u64)c->r[3 + (n)] << 32 | c->r[4 + (n)]))
#define RET(v) do { c->r[3] = (u32)(v); return; } while (0)
#define RET64(v) do { u64 v_ = (u64)(v); c->r[3] = (u32)(v_ >> 32); c->r[4] = (u32)v_; return; } while (0)
#define STR(a) ((const char *)m + (a))

enum { TICKS = 62156250 };                     // timer ticks a second

typedef struct Thread {
    struct Thread *next;
    Ctx c;
    u32 guest;                                 // its OSThread
    u32 entry, argc, argv;
    enum { NEW, READY, RUNNING, WAITING, DONE } state;
    int priority, affinity, core, says, interrupts_off;
    s32 turn;                                  // of two with the same priority the one with more goes first
    u32 wait;                                  // guest address it waits on
    bool woken;
    u32 exit_value;
    pthread_cond_t cond;
    pthread_t host;
    Spot parked, outside;                     // where it waits, on its own stack; and the host thread's own, to end there
    bool gone;                                 // its host thread needs none of this any more
    u32 slot;
} Thread;

extern u8 *memory;
extern bool verbose;

void memory_init(const char *image);
u32 system_alloc(u32 size, u32 align);         // never freed; for the runtime's own guest data
u32 import_address(const char *name);
u32 default_alloc(u32 size, s32 align);
void default_free(u32 p);
void heaps_report(void);

s64 ticks(void);
void call_guest(Ctx *c, u32 address, int argc, const u32 *args);
Thread *thread_create(u32 entry, u32 argc, u32 argv, u32 stack_top, int priority, int affinity, u32 guest);
void thread_resume(Thread *t);
void thread_apart(Thread *t, bool on);         // a core of its own
void thread_exit(Ctx *c, u32 value);
void thread_main(u32 entry);
s64 host_ns(void);
bool world_stop(void);
void world_resume(void);                       // runs what state_load brought, until the game ends
u32 threads_hold(s64 *clock);                  // for state.c: they stay where they are until threads_let; how many
void threads_let(void);
void threads_put(void);
bool threads_get(u32 many, s64 clock);
void files_note(void);                         // of open files, where they are; and opens them again
void files_again(void);
void movie_again(void);
void world_go(void);
bool setting_on(const char *name);             // whether it's set, and not to 0
void settings_load(const char *image, const char *save);   // the menu's; menu.c
void menu_words(char **argv);                  // how to start again
const u32 *prepare_picture(u32 done, u32 all);
bool menu_key(u32 code, bool down);            // a button for the menu? pad.c asks first
// pad.c: the key each of the GamePad's buttons is on, for the menu and the settings.
enum { PAD_KEYS = 16 };
const char *pad_shown(int i, const char **key);
bool pad_bind(int i, u32 code);                // false: not a key it can have
void pad_step(int i, int by);                  // the next key, for those that can't be pressed there
void pad_clear(int i);                         // off, or back from it
void pad_defaults(void);
bool pad_word(int i, const char **word, const char **key);   // as the settings keep it; false: the usual one
void pad_load(const char *word, const char *key);
void sound_settings(void);
void native_settings(void);
void sleep_until(Ctx *c, s64 when);
void sleep_for_screen(bool (*behind)(void)); void screen_caught_up(void);
void mutex_lock(Ctx *c, u32 mutex);
void mutex_unlock(Ctx *c, u32 mutex);
void guest_backtrace(const Ctx *c);
void threads_report(void);

bool host_path(char *out, size_t size, const char *path);   // where a file of the game's is here
void gx2_shape(Ctx *c, u8 *m, u32 word);       // which of the game's shapes the draws after this are, see things.h
void says_core(Ctx *c, int core);
void gx2_picture(Ctx *c, u8 *m, u32 width, u32 height, const u32 *bc1);   // onto the color buffer; no size: black
void memory_written(u32 at, u32 size);         // for the GPU: what it made from this is old
void gx2_init(void);

extern u64 written_sum;                        // written.c: machine code from the recompiler itself
bool written_load(const char *path, u64 stamp, u64 hand);
void written_pages(void);                      // puts it into large pages
Fn *written_at(u32 a);                         // or NULL
void written_join(u32 n, Fn *(*entry)(u32 i, u32 *address));
bool large_pages(void);                        // system.c: whether the program's code goes into such
bool code_moves(uintptr_t low, size_t size, size_t used);
// Tells damaged files from good ones. src/written.rs has it too.
INLINE u64 sum(const u8 *p, size_t n) {
    u64 h = n * 0x9e3779b97f4a7c15ull, v;
    for (; n >= 8; n -= 8, p += 8) { memcpy(&v, p, 8); h = (h ^ v) * 0xff51afd7ed558ccdull; h ^= h >> 32; }
    if (n) { v = 0; memcpy(&v, p, n); h = (h ^ v) * 0xff51afd7ed558ccdull; h ^= h >> 32; }
    return h;
}

void format_guest(char *out, size_t size, Ctx *c, u8 *m, u32 fmt, int next_arg, u32 va);
