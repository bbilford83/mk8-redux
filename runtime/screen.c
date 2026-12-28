// The window and the thread that draws.
//   HEADLESS=1         no picture at all
//   HIDDEN=1           draws, but shows no window
//   SCALE=0.5          size of the 3D picture against the console's 1280x720
//   VULKAN=<driver>    draws with Vulkan, so far only with HIDDEN=1 or PANEL=1; else OpenGL
//   PANEL=1            shows it on a handheld's own screen (panel.c)
//   SHOT=<name>:<n>    saves every nth frame as <name>-<frame>.ppm
#define _GNU_SOURCE
#include "screen.h"
#include "gx2.h"
#include "render.h"
#include "pager.h"
#ifndef __ANDROID__
#include <SDL2/SDL.h>
#endif
#include <EGL/egl.h>
#include <pthread.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static u32 SIZE = 1 << 22; enum { ASK = 0xfff0 };   // words, fewer where memory is short; ASK: a command of our own, see screen_ask
static u32 *queue, written, read_to, frames_sent, frames_drawn;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t more = PTHREAD_COND_INITIALIZER;
static u8 *guest;
static u32 published;
static const Renderer *render = &render_gl;

// With the capture in gx2.c, which waits for this frame before it saves memory.
static void keep(int frame) {
    static long at = -1;
    if (at < 0) { const char *e = getenv("CAPTURE"), *colon = e ? strrchr(e, ':') : NULL; at = colon ? atol(colon + 1) + 1 : 0; }
    if (at && frame == at) render->keep();
}
static void shot(int frame) {
    static char name[512]; static int every = -1;
    if (every < 0) {
        const char *e = getenv("SHOT"), *colon = e ? strrchr(e, ':') : NULL;
        every = colon ? atoi(colon + 1) : 0;
        if (colon) snprintf(name, sizeof name, "%.*s", (int)(colon - e), e);
    }
    u32 w, h, *p;
    if (every < 1 || (frame % every && !(frame >> 20)) || !(p = render->read(&w, &h))) return;
    char path[600]; snprintf(path, sizeof path, "%s-%d.ppm", name, frame);
    if (!picture_save(path, p, w, h)) perror(path);
    free(p);
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }

// A picture in memory only: for HIDDEN=1, and all there is on Android without an app.
static bool hidden = true;
static void memory_open(void) {
#ifdef __ANDROID__
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#else
    setenv("EGL_PLATFORM", "surfaceless", 1);
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#endif
    const EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE}, size[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE}, version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig config; EGLint n = 0;
    eglInitialize(d, NULL, NULL); eglBindAPI(EGL_OPENGL_ES_API); eglChooseConfig(d, want, &config, 1, &n);
    EGLSurface surface = n ? eglCreatePbufferSurface(d, config, size) : EGL_NO_SURFACE;
    if (!n || !eglMakeCurrent(d, surface, surface, eglCreateContext(d, config, EGL_NO_CONTEXT, version))) { fprintf(stderr, "screen: EGL error %x\n", eglGetError()); exit(1); }
}
#ifdef __ANDROID__
static void window_open(void) { if (getenv("PANEL")) { fprintf(stderr, "screen: this device's Vulkan driver can't draw the game\n"); exit(1); } memory_open(); }
static void window_show(void) { render->show(0, 0); }
#else
static SDL_Window *window;
static void window_open(void) {
    hidden = getenv("HIDDEN") != NULL;
    if (hidden) { memory_open(); return; }
    if (SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "screen: %s\n", SDL_GetError()); exit(1); }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3); SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    window = SDL_CreateWindow("MK8 Redux", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if (!window || !SDL_GL_CreateContext(window)) { fprintf(stderr, "screen: %s\n", SDL_GetError()); exit(1); }
    SDL_GL_SetSwapInterval(0);                 // the game keeps its own time
}
static void window_show(void) {
    if (hidden) { render->show(0, 0); return; }
    int width, height;
    SDL_GL_GetDrawableSize(window, &width, &height);
    render->show(width, height); SDL_GL_SwapWindow(window);
    for (SDL_Event e; SDL_PollEvent(&e);) if (e.type == SDL_QUIT) exit(0);
}
#endif

double lag_read, lag_now[LAG_POINTS];
static double lag_sent[8][3];
double lag_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }

// The menu's thread has the drawing thread do something, once the game is stopped.
typedef void Job(void *);
static Job *asked; static struct { u32 *pixels, width, height; } grab;
static int menu_pictures;
static void *draw_thread(void *unused) {
    (void)unused; prctl(PR_SET_NAME, "draw");
    const float scale = getenv("SCALE") ? (float)atof(getenv("SCALE")) : 1;
    const char *with = getenv("VULKAN") && (getenv("HIDDEN") || getenv("PANEL")) ? render_vk.init(guest, scale) : NULL;
    if (with) render = &render_vk; else { window_open(); with = render->init(guest, scale); }
    if (!with) { fprintf(stderr, "screen: nothing to draw with\n"); exit(1); }
    fprintf(stderr, "drawing with %s\n", with);
    if (getenv("NICE_DRAW")) setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), atoi(getenv("NICE_DRAW")));   // TEST   // here: threads made above would get it too
    // busy: time not spent waiting for commands; shown: the part of it spent on the GPU and screen.
    double busy = 0, shown = 0;
    // The game waits until its lists are read, so a picture's end counts as read before the wait for the GPU.
    static int early = -1; if (early < 0) early = getenv("BEGIN") != NULL;   // TEST: BEGIN=1 as it was
    bool ended = false;
    #define BEGIN_NOW() do { ended = false; if (render->begin) render->begin(); __atomic_add_fetch(&frames_drawn, 1, __ATOMIC_RELEASE); } while (0)
    for (int frame = 0;;) {
        if (ended) BEGIN_NOW();
        pthread_mutex_lock(&lock);
        while (read_to == published) pthread_cond_wait(&more, &lock);
        u32 until = published;
        pthread_mutex_unlock(&lock);
        double start = now();
        while (read_to != until) {
            const u32 *w = queue + read_to % SIZE;
            u32 head = __builtin_bswap32(*w);
            if (ended) BEGIN_NOW();
            if (head >> 16 == OP_COUNT) {
                shot(++frame); keep(frame);
                memcpy(lag_now, lag_sent[(frame - 1) % 8], sizeof *lag_sent); lag_now[LAG_DRAWN] = lag_clock();
                double before = now();
                window_show(); lag_now[LAG_TAKEN] = lag_clock();
                shown += now() - before;
                ended = true; if (early) BEGIN_NOW();
                if (frame % 300 == 0) {
                    char stats[800]; render->stats(stats, sizeof stats);
                    fprintf(stderr, "300 frames, drawing thread %.2f ms each and %.2f ms on the GPU: %s\n", (busy + now() - start - shown) / 300, shown / 300, stats);
                    busy = shown = 0; start = now();
                }
            } else if (head >> 16 == ASK) asked(NULL);
            else if (head) gx2_run(guest, w, render->command);
            __atomic_store_n(&read_to, read_to + (head == ~0u ? SIZE - read_to % SIZE : (head & 0xffff) + 1), __ATOMIC_RELEASE);
        }
        screen_caught_up();
        busy += now() - start;
    }
    return NULL;
}

// While a course loads, threads on other cores send commands too. Without this one could be lost, and
// what lay in its place since the queue's last lap was drawn again: a list of a course long gone.
static pthread_mutex_t writing = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static void publish(void) {
    pthread_mutex_lock(&writing); pthread_mutex_lock(&lock);
    published = written;
    pthread_cond_signal(&more);
    pthread_mutex_unlock(&lock); pthread_mutex_unlock(&writing);
}
void screen_command(const uint32_t *words, uint32_t count) {
    pthread_mutex_lock(&writing);
    u32 left = SIZE - written % SIZE, need = count + (left < count ? left : 0);
    while (written + need - __atomic_load_n(&read_to, __ATOMIC_ACQUIRE) > SIZE) { publish(); usleep(1000); }
    if (left < count) { queue[written % SIZE] = ~0u; written += left; }
    memcpy(queue + written % SIZE, words, count * 4);
    written += count;
    if (written - published > 512) publish();        // few words: most call a display list
    pthread_mutex_unlock(&writing);
}
void screen_swap(void) {
    extern u32 picture_steps(void); lag_sent[frames_sent % 8][LAG_STEPS] = picture_steps();
    lag_sent[frames_sent % 8][LAG_READ] = lag_read; lag_sent[frames_sent % 8][LAG_SENT] = lag_clock();
    const u32 head = __builtin_bswap32((u32)OP_COUNT << 16);
    screen_command(&head, 1);
    frames_sent++;
    publish();
}
uint32_t screen_waiting(bool frames) {
    if (frames) return frames_sent - __atomic_load_n(&frames_drawn, __ATOMIC_ACQUIRE);
    if (published != written) publish();
    return written - __atomic_load_n(&read_to, __ATOMIC_ACQUIRE);
}
bool screen_behind(void) { return __atomic_load_n(&written, __ATOMIC_ACQUIRE) != __atomic_load_n(&read_to, __ATOMIC_SEQ_CST); }   // sends nothing
bool screen_start(uint8_t *memory) {
    if (getenv("HEADLESS")) return false;
    if (pager_on) SIZE = 1 << 20;
    guest = memory; queue = malloc(SIZE * 4);
    pthread_t t;
    return queue && !pthread_create(&t, NULL, draw_thread, NULL);
}

static void ask(Job *job) {
    const u32 head = __builtin_bswap32((u32)ASK << 16);
    asked = job; screen_command(&head, 1); publish();
    while (__atomic_load_n(&read_to, __ATOMIC_ACQUIRE) != written) usleep(500);
}
static void do_grab(void *unused) { (void)unused; grab.pixels = render->read(&grab.width, &grab.height); }
static void do_picture(void *unused) {
    (void)unused; render->picture(grab.pixels, grab.width, grab.height);
    window_show(); if (render->begin) render->begin();
    shot(1 << 20 | ++menu_pictures);
}
static void do_settings(void *unused) { (void)unused; if (render->settings) render->settings(); }
uint32_t *screen_grab(uint32_t *width, uint32_t *height) {
    if (!queue || !render->picture) return NULL;
    ask(do_grab);
    for (u32 i = 0; grab.pixels && i < grab.width * grab.height; i++) { u32 p = grab.pixels[i]; grab.pixels[i] = picture_value(p & 1023) | (u32)picture_value(p >> 10 & 1023) << 8 | (u32)picture_value(p >> 20 & 1023) << 16 | 255u << 24; }
    *width = grab.width; *height = grab.height;
    return grab.pixels;
}
bool screen_picture(const uint32_t *pixels, uint32_t width, uint32_t height) {
    if (!queue || !render->picture) return false;
    grab.pixels = (u32 *)(uintptr_t)pixels; grab.width = width; grab.height = height;
    ask(do_picture);
    return true;
}
static bool state_saves, state_good;
static void do_state(void *unused) { (void)unused; state_good = render->state(state_saves); }
bool screen_state(bool save) { if (!queue) return true; if (!render->state) return false; state_saves = save; ask(do_state); return state_good; }
void screen_settings(void) { if (queue) ask(do_settings); }
void screen_corner(int left, const uint32_t *pixels, uint32_t width, uint32_t height) { if (render->corner) render->corner(left, pixels, width, height); }
uint32_t screen_frames(void) { return __atomic_load_n(&frames_drawn, __ATOMIC_ACQUIRE); }
