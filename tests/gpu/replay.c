// replay <capture> <out.ppm> [scale] [draws]: draws a captured frame without a window,
// with OpenGL, or with Vulkan if VULKAN names a driver.
#include "../../runtime/render.h"
#include "../../runtime/gx2.h"
#include "../../runtime/things.h"
Shape shapes[SHAPES]; uint32_t shapes_every, shapes_now = 16, shapes_said[4];
#include "../../runtime/texture.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
static void GL_APIENTRY complain(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei n, const GLchar *text, const void *user) {
    (void)source; (void)id; (void)n; (void)user;
    static int left = 30;
    if (type == GL_DEBUG_TYPE_ERROR && severity != GL_DEBUG_SEVERITY_NOTIFICATION && left-- > 0) fprintf(stderr, "gl: %s\n", text);
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
// DUMP=<folder>: the first target after every pass of the last round.
static void dump(const char *folder, int pass, int draws) {
    GLint v[4], type = 0, bits = 0; glGetIntegerv(GL_VIEWPORT, v);
    int w = v[0] + v[2], h = v[1] + v[3];
    if (w < 1 || h < 1 || w > 4096 || h > 4096) return;
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
    (void)bits;
    if (!type) { fprintf(stderr, "pass %d (to draw %d): depth only %dx%d\n", pass, draws, w, h); return; }
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    float *p = calloc((size_t)(w * h), 16);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, p);
    if (glGetError()) {                        // not a float target
        u32 *q = calloc((size_t)(w * h), 4);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, q);
        if (glGetError()) { glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, q); for (int i = 0; i < w * h; i++) for (int c = 0; c < 3; c++) p[i * 4 + c] = (float)(q[i] >> (c * 8) & 255) / 255; }
        else for (int i = 0; i < w * h; i++) for (int c = 0; c < 3; c++) p[i * 4 + c] = (float)(q[i] >> (c * 10) & 1023) / 1023;
        free(q);
    }
    char name[300]; snprintf(name, sizeof name, "%s/%03d_%04d.ppm", folder, pass, draws);
    FILE *o = fopen(name, "wb");
    fprintf(o, "P6 %d %d 255\n", w, h);
    for (int i = 0; i < w * h; i++) for (int c = 0; c < 3; c++) { float f = p[i * 4 + c]; fputc(f >= 1 ? 255 : f > 0 ? (int)(f * 255) : 0, o); }
    fclose(o); free(p);
}
static bool gl_open(void) {
    setenv("EGL_PLATFORM", "surfaceless", 1);
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    const char *quiet = getenv("QUIET");       // a debug context slows some drivers down
    EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE}, version[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, quiet ? EGL_NONE : EGL_CONTEXT_OPENGL_DEBUG, EGL_TRUE, EGL_NONE}, configs;
    EGLConfig config;
    if (!eglInitialize(display, NULL, NULL) || !eglChooseConfig(display, want, &config, 1, &configs)) { fprintf(stderr, "no EGL\n"); return false; }
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) { fprintf(stderr, "no context\n"); return false; }
    if (!quiet) { glEnable(GL_DEBUG_OUTPUT); glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS); glDebugMessageCallback(complain, NULL); }
    return true;
}
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    u8 *memory = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    u32 *commands = malloc(64 << 20), n = 0, head;
    while (fread(&head, 4, 1, f) == 1 && head) {
        u32 size = __builtin_bswap32(head) & 0xffff;
        commands[n] = head;
        if (fread(commands + n + 1, 4, size, f) != size) return 1;
        n += size + 1;
    }
    for (u32 at; fread(&at, 4, 1, f) == 1;) if (fread(memory + at, 4096, 1, f) != 1) break;
    // The colour table is made by the GPU once as a course loads, so no capture has it and the picture would be black
    // but for the HUD: one that changes nothing takes its place.
    for (u32 at = 0; at < n; at += (__builtin_bswap32(commands[at]) & 0xffff) + 1) {
        Surface t; if (__builtin_bswap32(commands[at]) >> 16 != OP_SetPixelTexture) continue;
        surface_read(&t, commands + at + 1);
        if (t.format != 0x816 || t.width != 8 || t.height != 8 || t.depth != 8) continue;
        for (u32 z = 0; z < 8; z++) {
            u32 rows[64]; for (u32 i = 0; i < 64; i++) { const float c[3] = {(float)(i & 7) / 7, (float)(i >> 3) / 7, (float)z / 7}; u32 v = 0;
                for (int k = 0; k < 3; k++) { union { float f; u32 u; } b = {c[k]}; const u32 e = b.u >> 23, m = b.u >> (k == 2 ? 18 : 17) & (k == 2 ? 31 : 63); v |= e < 113 ? 0 : (((e - 112) << (k == 2 ? 5 : 6)) | m) << k * 11; }
                rows[i] = v; }
            surface_tile(memory, &t, 0, z, (const u8 *)rows);
        }
        break;
    }

    const Renderer *render = getenv("VULKAN") ? &render_vk : &render_gl;
    if (render == &render_gl && !gl_open()) return 1;
    const char *with = render->init(memory, argc > 3 ? (float)atof(argv[3]) : 1);
    if (!with) return 1;
    fprintf(stderr, "%s\n", with);
    int limit = argc > 4 ? atoi(argv[4]) : 1 << 30;
    for (int round = 0, rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 3; round < rounds; round++) {
        // Preloaded by whoever wants samples of the frames after the first few.
        extern void sampler_on(void) __attribute__((weak));
        if (round == 3 && sampler_on) sampler_on();
        double start = now();
        int draws = 0, before = 0, pass = 0;
        bool timed = round == rounds - 1 && getenv("PASSES");
        if (timed) render->finish();
        double pass_start = now();
        const char *folder = render == &render_gl && round == rounds - 1 ? getenv("DUMP") : NULL;
        for (u32 at = 0; at < n; at += (__builtin_bswap32(commands[at]) & 0xffff) + 1) {
            u32 op = __builtin_bswap32(commands[at]) >> 16;
            // PASSES=1: what every pass costs with the GPU finished in between.
            if (timed && (op == OP_SetColorBuffer || op == OP_SetDepthBuffer) && draws > before) {
                double sent = now(); render->finish(); double done = now();
                fprintf(stderr, "pass to draw %4d: %4d draws, %6.2f ms sending, %6.2f ms GPU\n", draws, draws - before, sent - pass_start, done - sent);
                before = draws; pass_start = done;
            }
            if (folder && (op == OP_SetColorBuffer || op == OP_SetDepthBuffer) && draws > before) { dump(folder, pass++, draws); before = draws; }
            if ((op == OP_DrawEx || op == OP_DrawIndexedEx) && ++draws > limit) continue;
            render->command(commands + at);
        }
        double cpu = now() - start;
        render->finish();
        char stats[512]; render->stats(stats, sizeof stats);
        fprintf(stderr, "%.2f ms sending, %.2f ms in all: %s\n", cpu, now() - start, stats);
    }
    u32 w, h, *p = render->read(&w, &h);
    if (!p) { fprintf(stderr, "no picture\n"); return 1; }
    if (!picture_save(argv[2], p, w, h)) { perror(argv[2]); return 1; }
    return 0;
}
