// What the runtime needs of Android: the screen (as panel.c has it for the handhelds), sound, the pad, and starting
// and ending from Game.java. The panel's buffers are hardware buffers on a surface of our own over the window's, which
// Android scales to it: the presenter in render_vk.c then paces pictures as on a handheld.
#include "../runtime/panel.h"
#undef exit
#undef _exit
#include <aaudio/AAudio.h>
#include <android/hardware_buffer.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <linux/input.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

// <android/surface_control.h> is only for C++: what is used of it.
typedef struct ASurfaceControl ASurfaceControl; typedef struct ASurfaceTransaction ASurfaceTransaction; typedef struct ASurfaceTransactionStats ASurfaceTransactionStats;
ASurfaceControl *ASurfaceControl_createFromWindow(ANativeWindow *parent, const char *name);
void ASurfaceControl_release(ASurfaceControl *);
ASurfaceTransaction *ASurfaceTransaction_create(void);
void ASurfaceTransaction_delete(ASurfaceTransaction *), ASurfaceTransaction_apply(ASurfaceTransaction *);
void ASurfaceTransaction_reparent(ASurfaceTransaction *, ASurfaceControl *, ASurfaceControl *parent);
void ASurfaceTransaction_setBuffer(ASurfaceTransaction *, ASurfaceControl *, AHardwareBuffer *, int fence);
void ASurfaceTransaction_setGeometry(ASurfaceTransaction *, ASurfaceControl *, const ARect *from, const ARect *to, int32_t transform);
void ASurfaceTransaction_setBufferTransparency(ASurfaceTransaction *, ASurfaceControl *, int8_t);   // 2: opaque
void ASurfaceTransaction_setOnComplete(ASurfaceTransaction *, void *with, void (*)(void *with, ASurfaceTransactionStats *));
int64_t ASurfaceTransactionStats_getLatchTime(ASurfaceTransactionStats *);

static JavaVM *vm;
static jobject game; static jmethodID ends, seconds, refresh;   // the activity, its ended(int code, String state), second() and refreshAt(float)

// --- the screen ---

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t taken = PTHREAD_COND_INITIALIZER;
static ANativeWindow *window; static ASurfaceControl *surface;
static u32 wide, tall;                         // the buffers' size
static double rate = 60;
static AHardwareBuffer *buffers[PANEL_ALL];
static int shown = -1;                         // the buffer that is up, for a new window
static bool waiting; static u32 asked;         // for Android to take the picture asked for last; asked: its number
static double taken_at;                        // when it did, in microseconds
static u32 held[4], count;

static double micros(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3; }
static void on_taken(void *number, ASurfaceTransactionStats *stats) {
    const double at = (double)ASurfaceTransactionStats_getLatchTime(stats) / 1e3;
    pthread_mutex_lock(&lock);
    if ((u32)(uintptr_t)number == asked) {
        const double up = taken_at ? (at - taken_at) * rate / 1e6 : 0;
        if (up > 0.5) held[up > 3.5 ? 3 : (int)(up + 0.5) - 1]++;
        if (at > 0) taken_at = at;
        waiting = false; pthread_cond_broadcast(&taken);
        if (++count % 300 == 0) { fprintf(stderr, "panel: pictures up for 1/2/3/4+ refreshes: %u/%u/%u/%u\n", held[0], held[1], held[2], held[3]); memset(held, 0, sizeof held); }
    }
    pthread_mutex_unlock(&lock);
}
static void put_on(ASurfaceTransaction *t, ANativeWindow *on, ASurfaceControl *s, int i) {
    const int32_t w = ANativeWindow_getWidth(on), h = ANativeWindow_getHeight(on);
    const int32_t across = w * (int32_t)tall < h * (int32_t)wide ? w : h * (int32_t)wide / (int32_t)tall, down = across * (int32_t)tall / (int32_t)wide;
    const ARect from = {0, 0, (int32_t)wide, (int32_t)tall}, to = {(w - across) / 2, (h - down) / 2, (w - across) / 2 + across, (h - down) / 2 + down};
    ASurfaceTransaction_setBuffer(t, s, buffers[i], -1);   // the GPU is done with it
    ASurfaceTransaction_setGeometry(t, s, &from, &to, 0);
    ASurfaceTransaction_setBufferTransparency(t, s, 2);
}
static void put(int i) {                       // with the lock
    shown = i;
    if (!surface || i < 0) return;
    ASurfaceTransaction *t = ASurfaceTransaction_create();
    put_on(t, window, surface, i);
    ASurfaceTransaction_setOnComplete(t, (void *)(uintptr_t)++asked, on_taken);
    waiting = true;
    ASurfaceTransaction_apply(t); ASurfaceTransaction_delete(t);
}
bool panel_two;
bool panel_look(u32 *width, u32 *height) { panel_two = getenv("PANEL_TWO"); *width = wide; *height = tall; return wide && tall; }
bool panel_buffer_open(Panel *p, int i) {
    (void)p;
    const AHardwareBuffer_Desc d = {.width = wide, .height = tall, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM, .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY};
    const int e = AHardwareBuffer_allocate(&d, &buffers[i]);
    if (e) fprintf(stderr, "panel: no buffer (%d)\n", e);
    return !e;
}
void panel_buffer_close(int i) { AHardwareBuffer_release(buffers[i]); buffers[i] = NULL; }
AHardwareBuffer *panel_hardware(int i) { return buffers[i]; }
bool panel_open(Panel *p) {
    p->width = wide; p->height = tall; p->hertz = rate;
    for (int i = 0; i < PANEL_BUFFERS; i++) if (!panel_buffer_open(p, i)) return false;
    fprintf(stderr, "panel: %ux%u at %.2f Hz\n", wide, tall, rate);
    return true;
}
// The second screen, for the GamePad's picture: SecondScreen.java's window, its size its own.
static ANativeWindow *window_two; static ASurfaceControl *surface_two; static int shown_two = -1; static u32 asked_two, taken_two;
static void *second_ask(void *there) {
    JNIEnv *env;
    if (!(*vm)->AttachCurrentThread(vm, &env, NULL)) { *(bool *)there = (*env)->CallBooleanMethod(env, game, seconds); (*vm)->DetachCurrentThread(vm); }
    return NULL;
}
static void *fast_ask(void *on) {
    JNIEnv *env;
    if (!(*vm)->AttachCurrentThread(vm, &env, NULL)) { (*env)->CallVoidMethod(env, game, refresh, on ? 120.0 : 60.0); (*vm)->DetachCurrentThread(vm); }
    return NULL;
}
void panel_fast(bool on) { pthread_t t; if (!pthread_create(&t, NULL, fast_ask, on ? game : NULL)) pthread_join(t, NULL); }
double panel_rate(void) { pthread_mutex_lock(&lock); const double r = rate; pthread_mutex_unlock(&lock); return r; }
bool panel_second(void) { bool there = false; pthread_t t; if (!pthread_create(&t, NULL, second_ask, &there)) pthread_join(t, NULL); return there; }
static void on_taken_two(void *number, ASurfaceTransactionStats *stats) { (void)stats; pthread_mutex_lock(&lock); taken_two = (u32)(uintptr_t)number; pthread_mutex_unlock(&lock); }
static void put_two(int i) {                   // with the lock
    shown_two = i;
    if (!surface_two || i < 0) return;
    ASurfaceTransaction *t = ASurfaceTransaction_create();
    put_on(t, window_two, surface_two, i);
    ASurfaceTransaction_setOnComplete(t, (void *)(uintptr_t)++asked_two, on_taken_two);
    ASurfaceTransaction_apply(t); ASurfaceTransaction_delete(t);
}
void panel_second_show(int i) { pthread_mutex_lock(&lock); if (asked_two == taken_two) put_two(i); pthread_mutex_unlock(&lock); }
static void second_gone(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    pthread_mutex_lock(&lock);
    if (surface_two) {
        ASurfaceTransaction *t = ASurfaceTransaction_create();
        ASurfaceTransaction_reparent(t, surface_two, NULL); ASurfaceTransaction_apply(t); ASurfaceTransaction_delete(t);
        ASurfaceControl_release(surface_two); ANativeWindow_release(window_two); surface_two = NULL; window_two = NULL;
    }
    asked_two = taken_two = 0;
    pthread_mutex_unlock(&lock);
}
static void second_ready(JNIEnv *env, jclass c, jobject from) {
    second_gone(env, c);
    pthread_mutex_lock(&lock);
    if ((window_two = ANativeWindow_fromSurface(env, from)) && !(surface_two = ASurfaceControl_createFromWindow(window_two, "MK8 Redux GamePad"))) { ANativeWindow_release(window_two); window_two = NULL; }
    put_two(shown_two);
    pthread_mutex_unlock(&lock);
}
void pad_touched(bool down, u32 x, u32 y);     // of 1280x720, as the GamePad's picture
static void second_touched(JNIEnv *env, jclass c, jboolean down, jfloat x, jfloat y, jint w, jint h) {
    (void)env; (void)c;
    const float across = (float)w * 9 < (float)h * 16 ? (float)w : (float)h * 16 / 9, tall_two = across * 9 / 16;   // where put_on has it
    const float at = (x - ((float)w - across) / 2) * 1280 / across, of = (y - ((float)h - tall_two) / 2) * 720 / tall_two;
    const bool on = down && at >= 0 && at < 1280 && of >= 0 && of < 720;
    pad_touched(on, on ? (u32)at : 0, on ? (u32)of : 0);
}
void panel_show(int i) { pthread_mutex_lock(&lock); put(i); pthread_mutex_unlock(&lock); }
void panel_settle(void) {
    struct timespec until; clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += 100000000; if (until.tv_nsec >= 1000000000) { until.tv_nsec -= 1000000000; until.tv_sec++; }
    pthread_mutex_lock(&lock);
    while (waiting && !pthread_cond_timedwait(&taken, &lock, &until)) {}
    waiting = false;
    pthread_mutex_unlock(&lock);
}
u32 panel_next(void) {
    const double since = micros() + 500 - taken_at;
    return !taken_at || since < 0 ? 1 : (u32)(since * rate / 1e6) + 1;
}
void panel_hold(u32 steps) {
    const double period = 1e6 / rate, left = taken_at + 2 * 1001000 / 60. - period + 1000 - micros();
    if (steps >= 2 && taken_at && left > 0 && left < 4 * period) usleep((useconds_t)left);
}
// The window came, changed or went. The first one decides the buffers' size: up to 1080 lines, no wider than 16:9.
static void window_set(JNIEnv *env, jclass c, jobject from, jfloat hertz) {
    (void)c;
    pthread_mutex_lock(&lock);
    if (surface) {
        ASurfaceTransaction *t = ASurfaceTransaction_create();
        ASurfaceTransaction_reparent(t, surface, NULL); ASurfaceTransaction_apply(t); ASurfaceTransaction_delete(t);
        ASurfaceControl_release(surface); ANativeWindow_release(window); surface = NULL; window = NULL;
    }
    if (from && (window = ANativeWindow_fromSurface(env, from))) {
        surface = ASurfaceControl_createFromWindow(window, "MK8 Redux");
        if (!surface) { ANativeWindow_release(window); window = NULL; }
        rate = hertz > 1 ? hertz : 60; taken_at = 0;
        if (!wide && window) {
            const u32 w = (u32)ANativeWindow_getWidth(window), h = (u32)ANativeWindow_getHeight(window);
            tall = h > 1080 ? 1080 : h; wide = w * tall / h; if (wide > tall * 16 / 9) wide = tall * 16 / 9;
            wide &= ~1u;
        }
        put(shown);
    }
    pthread_mutex_unlock(&lock);
}

// --- sound: what sound.c wants of ALSA, by AAudio ---

static AAudioStream *stream; static int stream_rate;
static int stream_open(void) {
    AAudioStreamBuilder *b;
    if (AAudio_createStreamBuilder(&b)) return -1;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16); AAudioStreamBuilder_setChannelCount(b, 2); AAudioStreamBuilder_setSampleRate(b, stream_rate);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY); AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setBufferCapacityInFrames(b, stream_rate / 10);
    const aaudio_result_t e = AAudioStreamBuilder_openStream(b, &stream); AAudioStreamBuilder_delete(b);
    if (e) { stream = NULL; return e; }
    AAudioStream_setBufferSizeInFrames(stream, stream_rate * 6 / 100);   // 60 ms, as with ALSA
    return AAudioStream_requestStart(stream);
}
int snd_pcm_open(void **pcm, const char *name, int kind, int mode) { (void)name; (void)kind; (void)mode; *pcm = &stream; return 0; }
int snd_pcm_set_params(void *pcm, int format, int access, unsigned channels, unsigned hertz, int resample, unsigned latency) {
    (void)pcm; (void)format; (void)access; (void)channels; (void)resample; (void)latency; stream_rate = (int)hertz; return stream_open();
}
long snd_pcm_writei(void *pcm, const void *from, unsigned long frames) { (void)pcm; return stream ? AAudioStream_write(stream, from, (int32_t)frames, 1000000000) : -1; }
int snd_pcm_recover(void *pcm, int e, int quiet) {   // headphones came or went
    (void)pcm; (void)e; (void)quiet;
    if (stream) AAudioStream_close(stream);
    stream = NULL;
    while (stream_open()) { if (stream) AAudioStream_close(stream); stream = NULL; sleep(1); }
    return 0;
}

// --- the pad: Game.java's events go to pad.c through a pipe, numbered as on the RK3566 handhelds ---

static int pad = -1;
static void event(JNIEnv *env, jclass c, jint type, jint code, jint value) {
    (void)env; (void)c;
    const struct input_event e = {.type = (uint16_t)type, .code = (uint16_t)code, .value = value};
    if (pad >= 0 && write(pad, &e, sizeof e) < 0) {}   // full: nobody reads it yet
}

// --- starting and ending ---

const char *app_program(void) { Dl_info i; return dladdr((const void *)app_program, &i) ? i.dli_fname : ""; }
static jmethodID battery;
int app_battery(void) {                        // for the menu's thread, which stays attached
    static _Thread_local JNIEnv *env;
    return env || !(*vm)->AttachCurrentThread(vm, &env, NULL) ? (*env)->CallIntMethod(env, game, battery) : -1;
}
static int end_code;
static void *end(void *unused) {               // a thread of its own: the game's have stacks Java wouldn't expect
    JNIEnv *env; const char *state = getenv("LOAD_STATE");
    if (!(*vm)->AttachCurrentThread(vm, &env, NULL)) (*env)->CallVoidMethod(env, game, ends, end_code, state ? (*env)->NewStringUTF(env, state) : NULL);
    return unused;
}
void app_exit(int code) {
    static bool once;
    if (__atomic_exchange_n(&once, true, __ATOMIC_SEQ_CST)) for (;;) pause();
    pthread_t t; end_code = code; fflush(NULL);
    if (!pthread_create(&t, NULL, end, NULL)) pthread_join(t, NULL);
    _Exit(code);                               // the app's other parts have processes of their own
}
enum { AGAIN = 100 };                          // as in Game.java
int app_execv(const char *path, char *const *words) { (void)path; (void)words; app_exit(AGAIN); }

extern int main(int argc, char **argv);
static char *words[8]; static int word_count;
static void *run(void *unused) { (void)unused; app_exit(main(word_count, words)); }
static char *text(JNIEnv *env, jobjectArray from, jsize i) {
    jstring s = (*env)->GetObjectArrayElement(env, from, i); const char *c = (*env)->GetStringUTFChars(env, s, NULL); char *own = strdup(c);
    (*env)->ReleaseStringUTFChars(env, s, c); (*env)->DeleteLocalRef(env, s);
    return own;
}
// In folder, with what is said going to log.
static void start(JNIEnv *env, jobject self, jstring folder, jstring log, jobjectArray settings, jobjectArray arguments) {
    const char *f = (*env)->GetStringUTFChars(env, folder, NULL), *l = (*env)->GetStringUTFChars(env, log, NULL);
    const int to = open(l, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (to >= 0) { dup2(to, 1); dup2(to, 2); close(to); }
    if (chdir(f)) perror(f);
    (*env)->ReleaseStringUTFChars(env, folder, f); (*env)->ReleaseStringUTFChars(env, log, l);
    for (jsize i = 0; i < (*env)->GetArrayLength(env, settings); i++) putenv(text(env, settings, i));
    words[word_count++] = "mk8";
    for (jsize i = 0; i < (*env)->GetArrayLength(env, arguments) && word_count < 7; i++) words[word_count++] = text(env, arguments, i);
    int ends_of[2]; char path[40];
    if (!pipe2(ends_of, O_CLOEXEC)) { pad = ends_of[1]; fcntl(pad, F_SETFL, O_NONBLOCK); snprintf(path, sizeof path, "/proc/self/fd/%d", ends_of[0]); setenv("PAD", path, 1); }
    game = (*env)->NewGlobalRef(env, self); ends = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, self), "ended", "(ILjava/lang/String;)V"); seconds = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, self), "second", "()Z"); refresh = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, self), "refreshAt", "(F)V"); battery = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, self), "battery", "()I");
    pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 8 << 20);   // as the first thread of a program has
    if (pthread_create(&t, &a, run, NULL)) perror("start");
}
// start.c calls it.
__attribute__((visibility("default"))) jint app_load(JavaVM *from, JNIEnv *env) {
    static const JNINativeMethod natives[] = {{"start", "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[Ljava/lang/String;)V", (void *)start},
        {"window", "(Landroid/view/Surface;F)V", (void *)window_set}, {"event", "(III)V", (void *)event}};
    vm = from;
    jclass c = (*env)->FindClass(env, "io/github/mk8redux/Game");
    static const JNINativeMethod of_second[] = {{"surfaceReady", "(Landroid/view/Surface;)V", (void *)second_ready}, {"surfaceGone", "()V", (void *)second_gone}, {"touched", "(ZFFII)V", (void *)second_touched}};
    if (!c || (*env)->RegisterNatives(env, c, natives, 3)) return JNI_ERR;
    c = (*env)->FindClass(env, "io/github/mk8redux/SecondScreen");
    return c && !(*env)->RegisterNatives(env, c, of_second, 3) ? JNI_VERSION_1_6 : JNI_ERR;
}
