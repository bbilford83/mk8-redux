// Graphics. Every GX2 call that sets state or draws becomes a command in our
// own format: a header word (operation << 16 | words that follow), then the
// arguments, with anything they point to that the game may reuse copied in.
// A display list is the same thing kept in guest memory. The drawing
// thread (screen.c) gets them with display lists opened up.
#include "runtime.h"
#include "gx2.h"
#include "things.h"
#include "texture.h"
#ifndef NO_SCREEN
#include "screen.h"
#include "render.h"
#include <unistd.h>
#else                                          // builds without a renderer yet
static bool screen_start(u8 *m) { (void)m; return false; }
static void screen_command(const u32 *w, u32 n) { (void)w; (void)n; }
static void screen_swap(void) {}
static u32 screen_waiting(bool frames) { (void)frames; return 0; }
static bool screen_behind(void) { return false; }
#endif
static bool screen;
void gx2_init(void) { screen = screen_start(memory); }
// Lets other threads of the game run while the drawing thread catches up.
static bool screen_is_behind(void) { return screen && screen_behind(); }
static void wait_for_screen(Ctx *c, bool frames, u32 most) {
    static int event = -1; if (event < 0) event = getenv("EVENT") && atoi(getenv("EVENT"));   // TEST
    if (event && !frames && !most) { while (screen && screen_waiting(false)) sleep_for_screen(screen_is_behind); return; }
    while (screen && screen_waiting(frames) > most) sleep_until(c, ticks() + TICKS / 5000);
}
// TEST: WAITS=1 says what the thread that ends a picture does with its time: works, waits for the drawing (twice), for the next turn, for others.
static bool waits_on; static double waits[3];
static double clock_of(clockid_t k) { struct timespec t; clock_gettime(k, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
#define TIMED(k, what) do { const double from = waits_on ? clock_of(CLOCK_MONOTONIC) : 0; what; if (waits_on) waits[k] += clock_of(CLOCK_MONOTONIC) - from; } while (0)
static void waits_say(void) {
    static double at, cpu; static int n = -1;
    if (n < 0) { waits_on = getenv("WAITS") != NULL; n = 0; }
    if (!waits_on || ++n < 150) return;
    const double a = clock_of(CLOCK_MONOTONIC), b = clock_of(CLOCK_THREAD_CPUTIME_ID), all = (a - at) / n, work = (b - cpu) / n;
    if (at) fprintf(stderr, "WAITS a picture: %.1f ms: works %.1f, picture queue %.1f, DrawDone %.1f, turn %.1f, others %.1f\n", all, work, waits[0] / n, waits[1] / n, waits[2] / n, all - work - (waits[0] + waits[1] + waits[2]) / n);
    at = a; cpu = b; n = 0; memset(waits, 0, sizeof waits);
}

KEPT static u64 draws, frames, vertices;
KEPT static s64 last_flip;
void gx2_counts(u64 *f, u64 *d, u64 *v) { *f = frames; *d = draws; *v = vertices; }
static s64 next_vsync(void) { s64 p = TICKS * 1000ll / 59940; return (ticks() / p + 1) * p; }

extern s64 turn_ends;                 // native.c
FN(gx2_GX2WaitForVsync) { (void)m; TIMED(2, sleep_until(c, turn_ends ? turn_ends : next_vsync())); }
void gx2_start(void) { if (screen) screen_waiting(false); }   // the drawing thread starts on what was sent, while the game goes on
// LATER=1 (test): the wait at the end of a picture comes before the next one's lists are sent; until then the game leaves
// nearly all of what the drawing thread reads alone, as it keeps two of everything.
bool drawing_later; static bool owed;
void gx2_wait_owed(Ctx *c) { if (owed) { owed = false; TIMED(1, wait_for_screen(c, false, 0)); } }
FN(gx2_GX2DrawDone) { (void)m; if (drawing_later) owed = true; else { owed = false; TIMED(1, wait_for_screen(c, false, 0)); } RET(1); }
FN(gx2_GX2GetSwapStatus) {
    if (A(0)) S32(A(0), (u32)frames);
    if (A(1)) S32(A(1), (u32)frames);
    if (A(2)) put_64(m, A(2), (u64)last_flip);
    if (A(3)) put_64(m, A(3), (u64)ticks());
}
FN(gx2_GX2TempGetGPUVersion) { (void)m; RET(2); }

// Bytes a block and block width of each hardware format.
static u32 format_bits(u32 format) {
    static const u8 bits[64] = {0, 8, 8, 0, 0, 16, 16, 16, 16, 0, 16, 16, 16, 32, 32, 32, 32, 32, 0, 32, 0, 0, 32, 0, 0, 32, 32, 0, 64, 64, 64, 64,
                                64, 0, 128, 128, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 96, 96, 64, 128, 128, 64, 128};
    return bits[format & 63];
}
// GX2Surface: dim, width, height, depth, mips, format, aa, use, image size, image, mip size, mips, tile mode, swizzle, alignment, pitch, offsets[13]
FN(gx2_GX2CalcSurfaceSizeAndAlignment) {
    u32 s = A(0), format = L32(s + 0x14), tile = L32(s + 0x30), mips = L32(s + 0x10), bits = format_bits(format), bytes = bits / 8;
    bool blocks = (format & 63) >= 49 && (format & 63) <= 53;
    if (tile == 0) { tile = L32(s) == 2 ? 7 : 4; S32(s + 0x30, tile); }
    if (!mips) { mips = 1; S32(s + 0x10, 1); }
    u32 top = 0;
    u32 samples = 1u << (L32(s + 0x18) & 3), image = 0, rest = 0;
    for (u32 i = 0; i < mips && i < 14; i++) {
        u32 w = L32(s + 4) >> i, h = L32(s + 8) >> i, d = L32(s + 12);
        if (L32(s) == 2) d >>= i;
        if (!w) w = 1;
        if (!h) h = 1;
        if (!d) d = 1;
        if (blocks) { w = (w + 3) / 4; h = (h + 3) / 4; }
        if (i) { while (w & (w - 1)) w += w & -w; while (h & (h - 1)) h += h & -h; }
        u32 mode = tile, pitch_align, height_align; tile_layout(&mode, bytes, w, h, d, i, &pitch_align, &height_align);
        const u32 align = mode == 4 || mode == 7 ? pitch_align * 16 * bytes * samples : 256;
        if (!i) top = align;
        w = (w + pitch_align - 1) & -pitch_align; h = (h + height_align - 1) & -height_align;
        u32 size = w * h * bytes * d * samples;
        size = (size + align - 1) & -align;
        if (!i) { image = size; S32(s + 0x3c, w); }
        else { if (i > 1) S32(s + 0x40 + (i - 1) * 4, rest); else S32(s + 0x40, image); rest += size; }
    }
    S32(s + 0x20, image); S32(s + 0x28, rest); S32(s + 0x38, top);
}
FN(gx2_GX2CalcTVSize) { if (A(3)) S32(A(3), 1920 * 1088 * 4 * A(2)); if (A(4)) S32(A(4), 0); }
FN(gx2_GX2CalcDRCSize) { if (A(3)) S32(A(3), 864 * 480 * 4 * A(2)); if (A(4)) S32(A(4), 0); }
FN(gx2_GX2CalcDepthBufferHiZInfo) { if (A(1)) S32(A(1), 0x10000); if (A(2)) S32(A(2), 2048); }
FN(gx2_GX2CalcColorBufferAuxInfo) { if (A(1)) S32(A(1), 0x10000); if (A(2)) S32(A(2), 2048); }
FN(gx2_GX2CalcFetchShaderSizeEx) { (void)m; RET(A(0) * ATTRIB + 32); }
FN(gx2_GX2CalcGeometryShaderInputRingBufferSize) { (void)m; RET(A(0) * 0x4000); }
FN(gx2_GX2CalcGeometryShaderOutputRingBufferSize) { (void)m; RET(A(0) * 0x4000); }

// --- recording ---

// Where each core's commands go while it builds a display list.
KEPT static struct { u32 at, start, end; } lists[3];

// CAPTURE=<file>:<frame> saves one frame for the renderer's tests: its commands
// with display lists opened up, then every page of guest memory that holds data.
static FILE *capture;
static long capture_at = -1;
static void capture_memory(const u8 *m) {
    static const u8 none[4096];
    u32 end = 0;
    fwrite(&end, 4, 1, capture);
    for (u64 a = 0x10000000; a < 0xf6000000u; a += 4096) {
        if (a == 0x50000000u) a = 0xe0000000u;         // the regions of memory.c
        if (a == 0xe2800000u) a = 0xf4000000u;
        if (!memcmp(m + a, none, 4096)) continue;
        u32 at = (u32)a;
        fwrite(&at, 4, 1, capture); fwrite(m + a, 4096, 1, capture);
    }
    fclose(capture); capture = NULL;
    fprintf(stderr, "frame captured\n");
}
static void capture_frame(const u8 *m) {
    static char path[1024];
    if (capture_at < 0) {
        const char *e = getenv("CAPTURE"), *colon = e ? strrchr(e, ':') : NULL;
        capture_at = colon ? atol(colon + 1) : 0;
        if (colon) snprintf(path, sizeof path, "%.*s", (int)(colon - e), e);
    }
    if (capture) { while (screen && screen_waiting(true)) usleep(1000); capture_memory(m); }
    else if (capture_at && (long)frames == capture_at && !(capture = fopen(path, "wb"))) perror(path);
}

FN(gx2_GX2SwapScanBuffers) {
    if (screen) { screen_swap(); static int most = -1; if (most < 0) most = getenv("WAITING") ? atoi(getenv("WAITING")) : 1; TIMED(0, wait_for_screen(c, true, (u32)most)); waits_say(); }   // TEST
    last_flip = ticks(); frames++; __atomic_fetch_add(&shapes_now, 1, __ATOMIC_RELAXED);
    capture_frame(m);
}

static inline void run_one(const u32 *w, u32 op, void (*command)(const u32 *)) {
    if (op == OP_DrawEx || op == OP_DrawIndexedEx) {   // only for the statistics: several threads at once may lose some
        __atomic_store_n(&draws, draws + 1, __ATOMIC_RELAXED);
        __atomic_store_n(&vertices, vertices + (u64)__builtin_bswap32(w[2]) * __builtin_bswap32(w[op == OP_DrawEx ? 4 : 6]), __ATOMIC_RELAXED);
    }
    command(w);
}
static bool is_call(u32 op) { return op == OP_CallDisplayList || op == OP_DirectCallDisplayList; }
// Hands on a command, or all those of the display lists it calls.
void gx2_run(const u8 *m, const u32 *w, void (*command)(const u32 *)) {   // w: guest order, as in a display list
    u32 op = __builtin_bswap32(w[0]) >> 16;
    if (!is_call(op)) { run_one(w, op, command); return; }
    for (u32 at = __builtin_bswap32(w[1]), end = at + __builtin_bswap32(w[2]), next; at + 4 <= end; at = next) {
        const u32 head = L32(at); next = at + 4 + (head & 0xffff) * 4;
        if (head >> 16 >= OP_COUNT || next > end) { fprintf(stderr, "bad display list word %08x at %08x\n", head, at); break; }
        const u32 *k = (const u32 *)(m + at);
        if (is_call(head >> 16)) gx2_run(m, k, command); else if (head) run_one(k, head >> 16, command);
    }
}
static void send(const u32 *w) {
    const u32 count = (__builtin_bswap32(w[0]) & 0xffff) + 1;
    if (capture) fwrite(w, 4, count, capture);
    if (screen) screen_command(w, count);
}
// The drawing thread reads a called list where it lies, as the console's GPU does:
// the game leaves it alone until the picture is done. Only a capture has them opened up.
static void execute(const u8 *m, const u32 *w) { if (capture || !screen) gx2_run(m, w, send); else send(w); }
// A command as it's written: straight into the open display list, or else into own.
typedef struct { u32 n, *w, own[512]; } Command;
static inline void begin(Command *k, const Ctx *c, u8 *m) {
    const int core = ((Thread *)c->thread)->core;
    k->n = 1; k->w = lists[core].start && lists[core].at + sizeof k->own <= lists[core].end ? (u32 *)(m + lists[core].at) : k->own;
}
static inline void word(Command *k, u32 v) { if (k->n < 512) k->w[k->n++] = __builtin_bswap32(v); }
static inline void real(Command *k, double v) { word(k, stfs_(v)); }
static void copy(Command *k, const u8 *m, u32 from, u32 words) {
    if (k->n + words > 512) { fprintf(stderr, "command too long\n"); words = 512 - k->n; }
    if (from) memcpy(k->w + k->n, m + from, words * 4); else memset(k->w + k->n, 0, words * 4);
    k->n += words;
}
static u32 arg(Ctx *c, const u8 *m, u32 n) { return n < 8 ? c->r[3 + n] : L32(c->r[1] + 8 + (n - 8) * 4); }
static void emit(Ctx *c, u8 *m, u32 op, Command *k) {
    k->w[0] = __builtin_bswap32(op << 16 | (k->n - 1));
    int core = ((Thread *)c->thread)->core;
    // Memory the game wrote for the GPU. A range of everything only empties the GPU's caches.
    if (op == OP_Invalidate && A(0) & 0x40 && A(2) != ~0u) memory_written(A(1), A(2));
    if (!lists[core].start) { execute(m, k->w); return; }
    if (k->w == k->own) {
        if (lists[core].at + k->n * 4 > lists[core].end) { fprintf(stderr, "display list full\n"); return; }
        memcpy(m + lists[core].at, k->w, k->n * 4);
    }
    lists[core].at += k->n * 4;
}
#define WORDS(name, count) FN(gx2_GX2##name) { Command k; begin(&k, c, m); for (u32 i = 0; i < count; i++) word(&k, arg(c, m, i)); emit(c, m, OP_##name, &k); }
#define REALS(name, count) FN(gx2_GX2##name) { Command k; begin(&k, c, m); for (u32 i = 0; i < count; i++) real(&k, c->f[1 + i][0]); emit(c, m, OP_##name, &k); }
// A struct's contents, then the arguments after its pointer.
#define THING(name, size, count) FN(gx2_GX2##name) { Command k; begin(&k, c, m); copy(&k, m, A(0), size); \
    for (u32 i = 0; i < count; i++) word(&k, A(1 + i)); \
    emit(c, m, OP_##name, &k); }
#define UNIFORMS(name) FN(gx2_GX2##name) { Command k; begin(&k, c, m); word(&k, A(0)); word(&k, A(1)); copy(&k, m, A(2), A(1)); emit(c, m, OP_##name, &k); }
#define BORDER(name) FN(gx2_GX2##name) { Command k; begin(&k, c, m); word(&k, A(0)); for (int i = 1; i < 5; i++) real(&k, c->f[i][0]); emit(c, m, OP_##name, &k); }
COMMANDS(WORDS, REALS, THING, UNIFORMS, BORDER)

Shape shapes[SHAPES]; u32 shapes_every, shapes_now = 16, shapes_said[4];
void gx2_shape(Ctx *c, u8 *m, u32 w) { Command k; begin(&k, c, m); word(&k, w); emit(c, m, OP_Shape, &k); }

void gx2_picture(Ctx *c, u8 *m, u32 width, u32 height, const u32 *bc1) {
    static u32 w[3 + 512 * 512 / 8]; const u32 n = width * height / 8;
    if (lists[((Thread *)c->thread)->core].start || n > 512 * 512 / 8) { static bool said; if (!said) fprintf(stderr, "a movie's picture left out\n"); said = true; return; }
    w[0] = __builtin_bswap32((u32)OP_Picture << 16 | (n + 2)); w[1] = __builtin_bswap32(width); w[2] = __builtin_bswap32(height);
    memcpy(w + 3, bc1, n * 4); execute(m, w);
}
FN(gx2_GX2SetAlphaTest) { Command k; begin(&k, c, m); word(&k, A(0)); word(&k, A(1)); real(&k, c->f[1][0]); emit(c, m, OP_SetAlphaTest, &k); }
FN(gx2_GX2ClearColor) { Command k; begin(&k, c, m); copy(&k, m, A(0), COLOR_BUFFER); for (int i = 1; i < 5; i++) real(&k, c->f[i][0]); emit(c, m, OP_ClearColor, &k); }
FN(gx2_GX2ClearDepthStencilEx) {
    Command k; begin(&k, c, m);
    copy(&k, m, A(0), DEPTH_BUFFER); real(&k, c->f[1][0]); word(&k, A(1)); word(&k, A(2));
    emit(c, m, OP_ClearDepthStencilEx, &k);
}
FN(gx2_GX2ClearBuffersEx) {
    Command k; begin(&k, c, m);
    copy(&k, m, A(0), COLOR_BUFFER); copy(&k, m, A(1), DEPTH_BUFFER);
    for (int i = 1; i < 6; i++) real(&k, c->f[i][0]);
    word(&k, A(2)); word(&k, A(3));
    emit(c, m, OP_ClearBuffersEx, &k);
}
// Copies from or to plain rows are the CPU's work: the game uses the result at
// once. It tiles its own textures that way.
FN(gx2_GX2CopySurface) {
    if (L32(A(0) + 0x30) == 16 || L32(A(3) + 0x30) == 16) {
        Surface from, to;
        surface_read(&from, (const u32 *)(m + A(0))); surface_read(&to, (const u32 *)(m + A(3)));
        if (surface_copy(m, &from, A(1), A(2), &to, A(4), A(5))) memory_written(to.image, to.pitch * to.height * format_bytes(to.format));
        else fprintf(stderr, "surface copy from format %x to %x left out\n", from.format, to.format);
        return;
    }
    Command k; begin(&k, c, m);
    copy(&k, m, A(0), SURFACE); word(&k, A(1)); word(&k, A(2));
    copy(&k, m, A(3), SURFACE); word(&k, A(4)); word(&k, A(5));
    emit(c, m, OP_CopySurface, &k);
}

FN(gx2_GX2BeginDisplayListEx) {
    (void)m;
    int core = ((Thread *)c->thread)->core;
    lists[core].at = lists[core].start = A(0); lists[core].end = A(0) + A(1);
}
FN(gx2_GX2EndDisplayList) {
    int core = ((Thread *)c->thread)->core;
    u32 start = lists[core].start;
    while (lists[core].at & 31 && lists[core].at < lists[core].end) { S32(lists[core].at, 0); lists[core].at += 4; }
    lists[core].start = 0;
    RET(lists[core].at - start);
}
FN(gx2_GX2GetCurrentDisplayList) {
    int core = ((Thread *)c->thread)->core;
    if (!lists[core].start) RET(0);
    if (A(0)) S32(A(0), lists[core].start);
    if (A(1)) S32(A(1), lists[core].end - lists[core].start);
    RET(1);
}
// For native.c: a call to a list that is recorded elsewhere, whose length comes later. Returns where that goes, 0: no room.
u32 gx2_call_later(Ctx *c, u8 *m, u32 list) {
    const int core = ((Thread *)c->thread)->core; const u32 at = lists[core].at;
    if (!lists[core].start || at + 12 > lists[core].end) return 0;
    Command k; begin(&k, c, m); word(&k, list); word(&k, 0); emit(c, m, OP_CallDisplayList, &k);
    return at + 8;
}
bool gx2_list_open(Ctx *c, u32 at, u32 size) {
    const int core = ((Thread *)c->thread)->core;
    if (lists[core].start) return false;
    lists[core].at = lists[core].start = at; lists[core].end = at + size;
    return true;
}
u32 gx2_list_at(Ctx *c, u32 *start) { const int core = ((Thread *)c->thread)->core; if (start) *start = lists[core].start; return lists[core].at; }
void gx2_list_close(Ctx *c) { lists[((Thread *)c->thread)->core].start = 0; }
// A context state holds nothing of ours yet; its list is one empty line.
FN(gx2_GX2SetupContextStateEx) { memset(m + A(0), 0, 0xa100); }
FN(gx2_GX2GetContextStateDisplayList) { S32(A(1), A(0) + 0x9804); S32(A(2), 32); }

// --- objects the game fills through us ---

#define GPRS(name) FN(gx2_GX2Get##name##GPRs) { RET(L32(A(0)) & 0xff); } FN(gx2_GX2Get##name##StackEntries) { RET(L32(A(0)) >> 8 & 0xff); }
GPRS(VertexShader) GPRS(PixelShader) GPRS(GeometryShader)

// Samplers are the GPU's own three words.
static void field(u8 *m, u32 at, u32 shift, u32 bits, u32 v) { u32 k = ((1u << bits) - 1) << shift; S32(at, (L32(at) & ~k) | (v << shift & k)); }
static s32 fixed(double v, double lo, double hi) { return (s32)((v < lo ? lo : v > hi ? hi : v) * 64); }
FN(gx2_GX2InitSampler) {
    u32 s = A(0), k = A(1) & 7, f = A(2) & 7;
    S32(s, k | k << 3 | k << 6 | f << 9 | f << 12); S32(s + 4, (14 * 64) << 10); S32(s + 8, 0x80000000u);
}
FN(gx2_GX2InitSamplerClamping) { field(m, A(0), 0, 3, A(1)); field(m, A(0), 3, 3, A(2)); field(m, A(0), 6, 3, A(3)); }
FN(gx2_GX2InitSamplerXYFilter) { field(m, A(0), 9, 3, A(1)); field(m, A(0), 12, 3, A(2)); field(m, A(0), 19, 3, A(3)); }
FN(gx2_GX2InitSamplerZMFilter) { field(m, A(0), 15, 2, A(1)); field(m, A(0), 17, 2, A(2)); }
FN(gx2_GX2InitSamplerBorderType) { field(m, A(0), 22, 2, A(1)); }
FN(gx2_GX2InitSamplerDepthCompare) { field(m, A(0), 26, 3, A(1)); }
FN(gx2_GX2InitSamplerLOD) {
    S32(A(0) + 4, (u32)fixed(F0(1), 0, 15.98) | (u32)fixed(F0(2), 0, 15.98) << 10 | ((u32)fixed(F0(3), -32, 31.98) & 0xfff) << 20);
}
// The renderer works from the surface itself, so the GPU's register copies stay empty.
#define UNUSED(name) FN(gx2_GX2##name) { (void)m; (void)c; }
UNUSED(InitTextureRegs) UNUSED(InitColorBufferRegs) UNUSED(InitDepthBufferRegs) UNUSED(InitDepthBufferHiZEnable) UNUSED(Init)
UNUSED(SetDRCBuffer) UNUSED(SetTVEnable) UNUSED(SetDRCEnable) UNUSED(SetTVScale) UNUSED(SetDRCScale)
UNUSED(SetSwapInterval) UNUSED(SetDRCGamma)

// The TV's picture: buffer, size, mode, format. An sRGB format has the TV
// encoder turn light into the screen's values.
FN(gx2_GX2SetTVBuffer) { tv_srgb = A(3) & 0x400; fprintf(stderr, "TV format %x\n", A(3)); }
FN(gx2_GX2SetTVGamma) { if (F0(1) != 1) fprintf(stderr, "TV gamma %g isn't done\n", F0(1)); }

// A fetch shader's program is a copy of the attributes it fetches.
FN(gx2_GX2InitFetchShaderEx) {
    u32 s = A(0), program = A(1), count = A(2);
    memset(m + s, 0, 32);
    S32(s, A(4)); S32(s + 8, count * ATTRIB + 32); S32(s + 12, program); S32(s + 16, count);
    memcpy(m + program, m + A(3), count * ATTRIB);
}
FN(gx2_GX2SetSurfaceSwizzle) { field(m, A(0) + 0x34, 8, 8, A(1)); }
