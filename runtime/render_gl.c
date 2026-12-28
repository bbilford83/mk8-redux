// The GPU side in OpenGL ES 3.1, for devices without a good Vulkan driver.
#include <math.h>
#include <GLES3/gl32.h>
#include <EGL/egl.h>
typedef GLuint Name, Linked;
#include <time.h>
static double clock_ms(void) { return 0; }
#include <stdbool.h>
bool setting_on(const char *name);
#include "guest_gpu.h"

enum { SCRATCH = 47 };                         // the texture unit for loading; ES 3.1 has at least 48
static void framebuffers_forget(void);
static void image_create(Image *i, u32 levels) {
    glGenTextures(1, &i->name);
    glActiveTexture(GL_TEXTURE0 + SCRATCH); glBindTexture(i->target, i->name);
    if (i->target == GL_TEXTURE_2D || i->target == GL_TEXTURE_CUBE_MAP) glTexStorage2D(i->target, (GLsizei)levels, i->internal, (GLsizei)i->width, (GLsizei)i->height);
    else glTexStorage3D(i->target, (GLsizei)levels, i->internal, (GLsizei)i->width, (GLsizei)i->height, (GLsizei)i->layers);
}
static void image_upload(Image *i, u32 level, u32 z, u32 width, u32 height, u32 size, const u8 *p) {
    GLint to = (GLint)level; GLsizei w = (GLsizei)width, h = (GLsizei)height, bytes = (GLsizei)size;
    u32 f = i->s.format & 63;
    bool decode = decoded(&i->s), blocks = format_blocks(i->s.format) && !decode;
    GLenum format = decode ? f < 0x34 ? GL_RGBA : f == 0x34 ? GL_RED : GL_RG : formats[f].format, type = decode ? f >= 0x34 && i->s.format & 0x200 ? GL_BYTE : GL_UNSIGNED_BYTE : formats[f].type;
    glActiveTexture(GL_TEXTURE0 + SCRATCH); glBindTexture(i->target, i->name);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (i->target == GL_TEXTURE_2D || i->target == GL_TEXTURE_CUBE_MAP) {
        GLenum t = i->target == GL_TEXTURE_2D ? GL_TEXTURE_2D : GL_TEXTURE_CUBE_MAP_POSITIVE_X + z;
        if (blocks) glCompressedTexSubImage2D(t, to, 0, 0, w, h, i->internal, bytes, p);
        else glTexSubImage2D(t, to, 0, 0, w, h, format, type, p);
    } else if (blocks) glCompressedTexSubImage3D(i->target, to, 0, 0, (GLint)z, w, h, 1, i->internal, bytes, p);
    else glTexSubImage3D(i->target, to, 0, 0, (GLint)z, w, h, 1, format, type, p);
}
static void image_wanted(Image *i) { (void)i; }   // only Vulkan puts any away
static void image_gone(Image *i) { (void)i; }
static void image_destroy(Image *i) {
    if (i->drawn) framebuffers_forget();
    glDeleteTextures(1, &i->name);
}

// Texture units and uniform bindings are the same in every program, so that what
// is bound stays bound: pixel textures 0-15, vertex textures 16-31; our own
// block 0, then each stage's 16 blocks and its registers.
enum { VERTEX_UNITS = 16 };
static GLuint block_binding(int stage, int i) { return (GLuint)(1 + stage * 17 + i); }
static GLuint compile(GLenum stage, const char *text) {
    GLuint s = glCreateShader(stage);
    glShaderSource(s, 1, &text, NULL); glCompileShader(s);
    GLint ok; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, NULL, log); fprintf(stderr, "render: shader: %s\n", log); }
    return s;
}
static void shaders_look(void) {}               // here a program is always waited for
static GLint targets_most = 8;                 // Arm's own driver for the G31 has 4: what goes to further ones isn't kept
static bool program_link(Program *p) {
    for (int i = targets_most; i < 8; i++) { char out[24]; char *at = strstr(p->pixel.text, (sprintf(out, "layout(location=%d) out", i), out)); if (at) memset(at, ' ', strlen(out)); }
    GLuint v = compile(GL_VERTEX_SHADER, p->vertex.text), f = compile(GL_FRAGMENT_SHADER, p->pixel.text);
    p->name = glCreateProgram();
    glAttachShader(p->name, v); glAttachShader(p->name, f); glLinkProgram(p->name);
    glDeleteShader(v); glDeleteShader(f);
    GLint ok; glGetProgramiv(p->name, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(p->name, sizeof log, NULL, log); fprintf(stderr, "render: program: %s\n", log); return false; }
    glUseProgram(p->name);
    u32 b = glGetUniformBlockIndex(p->name, "KB");
    if (b != GL_INVALID_INDEX) glUniformBlockBinding(p->name, b, 0);
    for (int stage = 0; stage < 2; stage++) {
        const Shader *s = stage ? &p->pixel : &p->vertex;
        char n[16];
        for (int i = 0; i < 17; i++) {
            if (i < 16 ? !(s->blocks >> i & 1) : !s->constants) continue;
            sprintf(n, i < 16 ? "%cB%d" : "%cC", stage ? 'P' : 'V', i);
            b = glGetUniformBlockIndex(p->name, n);
            if (b != GL_INVALID_INDEX) glUniformBlockBinding(p->name, b, block_binding(stage, i));
        }
        for (int i = 0; i < 16; i++) if (s->textures >> i & 1) {
            sprintf(n, "%cT%d", stage ? 'P' : 'V', i);
            glUniform1i(glGetUniformLocation(p->name, n), stage ? i : VERTEX_UNITS + i);
        }
    }
    return true;
}

// --- buffers ---

// Uniforms go through one ring, several frames' worth. Where the driver lets it
// stay mapped, nothing is called per upload.
enum { RING = 16 << 20 };
static GLuint ring;
static u32 ring_at;
static u8 *ring_memory;
static GLint uniform_align;
static u8 *ring_open(u32 size, u32 *at) {
    ring_at = (ring_at + (u32)uniform_align - 1) / (u32)uniform_align * (u32)uniform_align;
    if (ring_at + size > RING) { ring_at = 0; if (!ring_memory) { glBindBuffer(GL_UNIFORM_BUFFER, ring); glBufferData(GL_UNIFORM_BUFFER, RING, NULL, GL_STREAM_DRAW); } }
    *at = ring_at; ring_at += size;
    if (ring_memory) return ring_memory + *at;
    glBindBuffer(GL_UNIFORM_BUFFER, ring);
    return glMapBufferRange(GL_UNIFORM_BUFFER, *at, size, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
}
static void ring_close(void) { if (!ring_memory) glUnmapBuffer(GL_UNIFORM_BUFFER); }

static const GLenum arena_target[] = {GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER};
static GLuint indices_bound;                   // the index buffer of the bound vertex array
static void chunk_free(u32 name) { (void)name; }   // only where the pager is on, with Vulkan
static u32 chunk_make(int arena, u32 size) {
    GLuint b; glGenBuffers(1, &b); glBindBuffer(arena_target[arena], b); glBufferData(arena_target[arena], size, NULL, GL_STATIC_DRAW);
    return b;
}
static u8 *place_map(int arena, Place p, u32 size) {
    glBindBuffer(arena_target[arena], p.buffer);
    if (arena) indices_bound = 0;
    return glMapBufferRange(arena_target[arena], p.offset, size, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
}
static void place_close(int arena) { glUnmapBuffer(arena_target[arena]); }
static bool attribute_bind(GLuint i, const Attribute *a, Vertices **from) {
    static const struct { u8 n, bytes; GLenum type, with_sign; } kinds[64] = {
        [1] = {1, 1, GL_UNSIGNED_BYTE, GL_BYTE}, [5] = {1, 2, GL_UNSIGNED_SHORT, GL_SHORT}, [6] = {1, 2, GL_HALF_FLOAT, 0}, [7] = {2, 2, GL_UNSIGNED_BYTE, GL_BYTE},
        [0xd] = {1, 4, GL_UNSIGNED_INT, GL_INT}, [0xe] = {1, 4, GL_FLOAT, 0}, [0xf] = {2, 4, GL_UNSIGNED_SHORT, GL_SHORT}, [0x10] = {2, 4, GL_HALF_FLOAT, 0},
        [0x19] = {4, 4, GL_UNSIGNED_INT_2_10_10_10_REV, GL_INT_2_10_10_10_REV}, [0x1b] = {4, 4, GL_UNSIGNED_INT_2_10_10_10_REV, GL_INT_2_10_10_10_REV},
        [0x1a] = {4, 4, GL_UNSIGNED_BYTE, GL_BYTE}, [0x1d] = {2, 8, GL_UNSIGNED_INT, GL_INT}, [0x1e] = {2, 8, GL_FLOAT, 0},
        [0x1f] = {4, 8, GL_UNSIGNED_SHORT, GL_SHORT}, [0x20] = {4, 8, GL_HALF_FLOAT, 0}, [0x22] = {4, 16, GL_UNSIGNED_INT, GL_INT}, [0x23] = {4, 16, GL_FLOAT, 0},
        [0x2f] = {3, 12, GL_UNSIGNED_INT, GL_INT}, [0x30] = {3, 12, GL_FLOAT, 0}};
    const Buffer *b = &S.attributes[a->buffer];
    u32 f = a->format & 63;
    if (!kinds[f].n || !b->at || !b->size) return false;
    *from = vertices_get(b->at, b->size, a->swap, b->size);
    glBindBuffer(GL_ARRAY_BUFFER, (*from)->place.buffer);
    GLenum type = kinds[f].with_sign && a->kind & 4 ? kinds[f].with_sign : kinds[f].type;
    const void *offset = (const void *)(uintptr_t)((*from)->place.offset + a->offset);
    if (kinds[f].with_sign && (a->kind & 3) == 1) glVertexAttribIPointer(i, kinds[f].n, type, (GLsizei)b->stride, offset);
    else glVertexAttribPointer(i, kinds[f].n, type, kinds[f].with_sign && (a->kind & 3) == 0, (GLsizei)b->stride, offset);
    glVertexAttribDivisor(i, a->divisor);
    glEnableVertexAttribArray(i);
    return true;
}

// Vertex array objects by layout and buffers.
typedef struct Array { struct Array *next; u64_t key; GLuint name; u32 used, n; Vertices *from[32]; Place place[32]; } Array;
static Array *arrays[1024];
static GLuint array_bound;
static void array_bind(GLuint name) { if (array_bound != name) glBindVertexArray(array_bound = name); }
static void array_get(const Combination *k) {
    const Layout *l = &k->layout;
    u64_t h = hash(l->a, l->n * sizeof l->a[0], 7);
    u32 seen = 0;
    for (u32 i = 0; i < l->n; i++) if (!(seen >> l->a[i].buffer & 1)) { seen |= 1u << l->a[i].buffer; h = hash(&S.attributes[l->a[i].buffer], sizeof(Buffer), h); }
    Array **head = &arrays[h & 1023], *a;
    for (a = *head; a; a = a->next) if (a->key == h) break;
    if (!a) {
        a = calloc(1, sizeof *a);
        a->next = *head; *head = a; a->key = h; a->n = l->n;
        glGenVertexArrays(1, &a->name);
    }
    array_bind(a->name);
    if (a->used == frame) return;
    a->used = frame;
    for (GLuint i = 0; i < l->n; i++) {
        const Buffer *b = &S.attributes[l->a[i].buffer];   // from[i] itself may be freed by now
        const Vertices *v = a->from[i] ? vertices_get(b->at, b->size, l->a[i].swap, b->size) : NULL;
        if (v && v->place.buffer == a->place[i].buffer && v->place.offset == a->place[i].offset) continue;
        if (attribute_bind(i, &l->a[i], &a->from[i])) a->place[i] = a->from[i]->place;
    }
}

// Frees what wasn't used for ten seconds.
static void arrays_trim(void) {
    for (int k = 0; k < 1024; k++) for (Array **at = &arrays[k], *a; (a = *at);)
        if (frame - a->used > 600) { *at = a->next; if (array_bound == a->name) array_bound = 0; glDeleteVertexArrays(1, &a->name); free(a); } else at = &a->next;
}

// --- drawing ---

static GLuint framebuffer, copies[2], samplers[32];

static void attach(GLenum point, const Image *i, u32 level, u32 layer) {
    if (i->target == GL_TEXTURE_2D) glFramebufferTexture2D(GL_FRAMEBUFFER, point, GL_TEXTURE_2D, i->name, (GLint)level);
    else if (i->target == GL_TEXTURE_CUBE_MAP) glFramebufferTexture2D(GL_FRAMEBUFFER, point, GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, i->name, (GLint)level);
    else glFramebufferTextureLayer(GL_FRAMEBUFFER, point, i->name, (GLint)level, (GLint)layer);
}
static void detach(GLenum point) { glFramebufferTexture2D(GL_FRAMEBUFFER, point, GL_TEXTURE_2D, 0, 0); }
static GLenum depth_point(const Image *i) { return i->internal == GL_DEPTH24_STENCIL8 || i->internal == GL_DEPTH32F_STENCIL8 ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT; }

// Framebuffers by what they hold. Changing one is slow, above all on the tiled
// GPUs of the handhelds.
typedef struct Frame { struct Frame *next; Target t[9]; GLuint name; } Frame;
static Frame *framebuffers[64];
static GLuint frame_bound;
static void framebuffers_forget(void) {
    for (int k = 0; k < 64; k++) for (Frame *f = framebuffers[k], *next; f; f = next) { next = f->next; glDeleteFramebuffers(1, &f->name); free(f); framebuffers[k] = NULL; }
    frame_bound = 0; changed |= TARGETS;
}
static void framebuffer_get(const Target t[9]) {
    Frame **head = &framebuffers[hash(t, 9 * sizeof *t, 11) & 63], *f;
    for (f = *head; f; f = f->next) if (!memcmp(f->t, t, sizeof f->t)) break;
    if (f) { if (frame_bound != f->name) glBindFramebuffer(GL_FRAMEBUFFER, frame_bound = f->name); return; }
    f = calloc(1, sizeof *f);
    memcpy(f->t, t, sizeof f->t); f->next = *head; *head = f;
    glGenFramebuffers(1, &f->name); glBindFramebuffer(GL_FRAMEBUFFER, frame_bound = f->name);
    GLenum buffers[8]; int n = 1;
    for (int i = 0; i < targets_most; i++) {
        buffers[i] = t[i].image ? GL_COLOR_ATTACHMENT0 + (GLenum)i : GL_NONE;
        if (t[i].image) { attach(buffers[i], t[i].image, t[i].level, t[i].layer); n = i + 1; }
    }
    if (t[8].image) attach(depth_point(t[8].image), t[8].image, 0, t[8].layer);
    glDrawBuffers(n, buffers);
}

static bool pass_open(void) { return frame_bound; }
static void pass_set(const Target t[9]) { framebuffer_get(t); }
static void shot_copy(const Image *d, bool make) {
    if (make) {
        glDeleteTextures(1, &shot.i.name);
        glGenTextures(1, &shot.i.name); glActiveTexture(GL_TEXTURE0 + SCRATCH); glBindTexture(GL_TEXTURE_2D, shot.i.name);
        glTexStorage2D(GL_TEXTURE_2D, 1, d->internal, (GLsizei)d->width, (GLsizei)d->height);
    }
    for (int i = 0; i < 2; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, copies[i]);
        detach(GL_COLOR_ATTACHMENT0); detach(GL_DEPTH_STENCIL_ATTACHMENT);
        attach(depth_point(d), i ? &shot.i : d, 0, 0);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, copies[0]); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copies[1]);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, (GLint)d->width, (GLint)d->height, 0, 0, (GLint)d->width, (GLint)d->height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    frame_bound = 0; changed |= VIEW;
}

static void sampler_set(u32 unit, const u32 *w, bool compare, bool mips, bool filter) {
    static const GLenum wrap[] = {GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_BORDER_OES, GL_CLAMP_TO_BORDER_OES};
    static const GLenum tests[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    static u32 last[32][4];
    GLuint s = samplers[unit];
    u32 a = be(w), b = be(w + 1), kind = (u32)compare << 1 | mips | 4 | (u32)filter << 3;
    if (last[unit][0] == a && last[unit][1] == b && last[unit][2] == kind) return;
    last[unit][0] = a; last[unit][1] = b; last[unit][2] = kind;
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, (GLint)wrap[part(a, 0, 3)]); glSamplerParameteri(s, GL_TEXTURE_WRAP_T, (GLint)wrap[part(a, 3, 3)]); glSamplerParameteri(s, GL_TEXTURE_WRAP_R, (GLint)wrap[part(a, 6, 3)]);
    bool mag = filter && part(a, 9, 3) & 1, min = filter && part(a, 12, 3) & 1;
    u32 mip = !mips ? 0 : filter ? part(a, 17, 2) : part(a, 17, 2) ? 1 : 0;
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, mag ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, mip == 2 ? (min ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR) : mip == 1 ? (min ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST) : min ? GL_LINEAR : GL_NEAREST);
    glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, (float)part(b, 0, 10) / 64); glSamplerParameterf(s, GL_TEXTURE_MAX_LOD, (float)part(b, 10, 10) / 64);
    glSamplerParameteri(s, GL_TEXTURE_COMPARE_MODE, compare ? GL_COMPARE_REF_TO_TEXTURE : GL_NONE);
    glSamplerParameteri(s, GL_TEXTURE_COMPARE_FUNC, (GLint)tests[part(a, 26, 3)]);
    static const float white[] = {1, 1, 1, 1}, black[] = {0, 0, 0, 1}, clear[] = {0, 0, 0, 0};
    u32 border = part(a, 22, 2);
    glSamplerParameterfv(s, GL_TEXTURE_BORDER_COLOR_OES, border == 2 ? white : border == 1 ? black : clear);
}

static void textures_bind(const Program *p) {
    static u32 looked[2][16], compares[2], sampler_of[2][16];
    static struct { GLenum target; GLuint name; } bound[32];
    for (int stage = 0; stage < 2; stage++) {
        const Shader *s = stage ? &p->pixel : &p->vertex;
        for (u32 left = s->textures; left; left &= left - 1) {
            int i = __builtin_ctz(left);
            bool compare = s->compares >> i & 1;
            if (!(units_changed[stage] >> i & 1) && looked[stage][i] == epoch && (compares[stage] >> i & 1) == compare && sampler_of[stage][i] == s->sampler[i]) continue;
            GLuint unit = (GLuint)(stage ? i : VERTEX_UNITS + i);
            const u32 *w = S.textures[stage][i].w;
            Surface t; surface_read(&t, w);
            if (!S.has_texture[stage][i] || !t.image || !t.width) { glActiveTexture(GL_TEXTURE0 + unit); glBindTexture(GL_TEXTURE_2D, 0); bound[unit].name = 0; continue; }
            Image *image = texture_get(&t);
            if (shot.on && image == shot.of) image = &shot.i;
            u32 sel = be(w + 33), first = be(w + 29), levels = at_least(be(w + 30), 1);
            bool set = image->select != sel || image->first != first || image->count != levels;
            if (set || bound[unit].name != image->name || bound[unit].target != image->target) {
                glActiveTexture(GL_TEXTURE0 + unit); glBindTexture(image->target, image->name);
                bound[unit].name = image->name; bound[unit].target = image->target;
                count.binds++;
            }
            if (set) {
                static const GLint from[] = {GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA, GL_ZERO, GL_ONE, GL_ZERO, GL_ZERO};
                for (int c = 0; c < 4; c++) glTexParameteri(image->target, GL_TEXTURE_SWIZZLE_R + (GLenum)c, from[sel >> (24 - c * 8) & 7]);
                u32 low = first > image->drop ? first - image->drop : 0, high = first + levels - 1 > image->drop ? first + levels - 1 - image->drop : 0;
                glTexParameteri(image->target, GL_TEXTURE_BASE_LEVEL, (GLint)low); glTexParameteri(image->target, GL_TEXTURE_MAX_LEVEL, (GLint)high);
                image->select = sel; image->first = first; image->count = levels;
            }
            u32 f = image->s.format & 63;
            bool filter = is_depth(&image->s) ? compare : have_float_filter || !(f == 0xe || f == 0x1e || f == 0x23);
            sampler_set(unit, S.samplers[stage][s->sampler[i] & 15], compare, levels > 1, filter);
            looked[stage][i] = epoch; sampler_of[stage][i] = s->sampler[i];
            compares[stage] = (compares[stage] & ~(1u << i)) | (u32)compare << i;
            units_changed[stage] &= ~(1u << i);
        }
    }
}

static void state_set(void) {
    const float k = view.k, ky = view.ky; u32 width = view.width, height = view.height;
    static const GLenum tests[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    static const GLenum ops[] = {GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
    static const GLenum factors[32] = {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA,
        GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR,
        GL_ONE, GL_ONE, GL_ONE, GL_ONE, GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA};
    static const GLenum combine[] = {GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_MIN, GL_MAX, GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_ADD};
    if (changed & VIEW) {
    // Rows run down in our targets too, since the shaders turn y around.
    float h = S.viewport[3] * ky, y = S.viewport[1] * ky;
    glViewport((GLint)(S.viewport[0] * k), (GLint)y, (GLsizei)(S.viewport[2] * k + 0.5f), (GLsizei)(h + 0.5f));
    glDepthRangef(S.viewport[4], S.viewport[5]);
    u32 sw = (u32)((float)S.scissor[2] * k + 0.5f), sh = (u32)((float)S.scissor[3] * ky + 0.5f);
    glEnable(GL_SCISSOR_TEST);
    glScissor((GLint)((float)S.scissor[0] * k), (GLint)((float)S.scissor[1] * ky), (GLsizei)(sw > width ? width : sw), (GLsizei)(sh > height ? height : sh));
    }
    if (changed & DEPTH) {
    u32 d = S.depth_control;
    if (d >> 1 & 1) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    glDepthMask(d >> 2 & 1); glDepthFunc(tests[part(d, 4, 3)]);
    if (d & 1) {
        glEnable(GL_STENCIL_TEST);
        u32 back = d >> 7 & 1, b = back ? S.stencil[1] : S.stencil[0];
        glStencilFuncSeparate(GL_FRONT, tests[part(d, 8, 3)], (GLint)part(S.stencil[0], 0, 8), part(S.stencil[0], 8, 8));
        glStencilOpSeparate(GL_FRONT, ops[part(d, 11, 3)], ops[part(d, 17, 3)], ops[part(d, 14, 3)]);
        glStencilFuncSeparate(GL_BACK, tests[part(d, back ? 20 : 8, 3)], (GLint)part(b, 0, 8), part(b, 8, 8));
        glStencilOpSeparate(GL_BACK, ops[part(d, back ? 23 : 11, 3)], ops[part(d, back ? 29 : 17, 3)], ops[part(d, back ? 26 : 14, 3)]);
        glStencilMaskSeparate(GL_FRONT, part(S.stencil[0], 16, 8)); glStencilMaskSeparate(GL_BACK, part(b, 16, 8));
    } else glDisable(GL_STENCIL_TEST);
    }
    if (changed & POLYGON) {
    u32 q = S.polygon;
    if (q & 3) { glEnable(GL_CULL_FACE); glCullFace((q & 3) == 3 ? GL_FRONT_AND_BACK : q & 1 ? GL_FRONT : GL_BACK); } else glDisable(GL_CULL_FACE);
    glFrontFace(q >> 2 & 1 ? GL_CCW : GL_CW);  // turned around with y
    if (q >> 11 & 3) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(S.offset[0] / 16, S.offset[1]); } else glDisable(GL_POLYGON_OFFSET_FILL);
    }
    if (!(changed & BLEND)) return;
    bool on = part(S.color_control, 4, 3) == 0;
    for (GLuint i = 0; i < 8; i++) {
        u32 b = S.blend[i], w = on && view.writes >> i & 1 ? S.masks >> (i * 4) & 15 : 0;
        glColorMaski(i, w & 1, w >> 1 & 1, w >> 2 & 1, w >> 3 & 1);
        if (!(S.color_control >> (8 + i) & 1)) { glDisablei(GL_BLEND, i); continue; }
        glEnablei(GL_BLEND, i);
        bool apart = b >> 29 & 1;
        u32 a = apart ? b >> 16 : b;
        glBlendFuncSeparatei(i, factors[part(b, 0, 5)], factors[part(b, 8, 5)], factors[part(a, 0, 5)], factors[part(a, 8, 5)]);
        glBlendEquationSeparatei(i, combine[part(b, 5, 3)], combine[part(a, 5, 3)]);
    }
    glBlendColor(S.blend_color[0], S.blend_color[1], S.blend_color[2], S.blend_color[3]);
}

static PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXEXTPROC draw_elements;
static PFNGLDRAWRANGEELEMENTSBASEVERTEXEXTPROC draw_range;
static bool draw_join(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances) { (void)k; (void)i; (void)mode; (void)base; (void)instances; return false; }
static void joined_draw(void) {}
static void draw_now(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances) {
    static const GLenum modes[32] = {0, GL_POINTS, GL_LINES, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_FAN, GL_TRIANGLE_STRIP, [0x12] = GL_LINE_LOOP, [0x13] = GL_TRIANGLES, [0x14] = GL_TRIANGLE_STRIP};
    static const Program *current;
    const Program *p = k->program;
    if (p != current) { glUseProgram(p->name); current = p; }
    textures_bind(p);
    if (changed & (VIEW | DEPTH | POLYGON | BLEND)) state_set();
    if (changed & OURS) {
        const struct { float view[4], depth[4], alpha, pad[3]; } ours = {{1 / view.k, 1 / view.ky, 0, 0}, {1, 0, 0, 0}, S.alpha, {0}};
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, ring, uniform_copy((const u32 *)&ours, sizeof ours, sizeof ours, false), sizeof ours);
    }
    for (int stage = 0; stage < 2; stage++) {
        const Shader *s = stage ? &p->pixel : &p->vertex;
        for (u32 left = s->blocks & blocks_changed[stage]; left; left &= left - 1) {
            int i = __builtin_ctz(left);
            const Buffer *b = &S.blocks[stage][i];
            u32 size = (s->block_size[i] > 1024 ? 1024 : s->block_size[i]) * 16;
            glBindBufferRange(GL_UNIFORM_BUFFER, block_binding(stage, i), ring, block_get(b->at, b->size, size)->offset, size);
        }
        if (s->constants && blocks_changed[stage] >> 16 & 1) glBindBufferRange(GL_UNIFORM_BUFFER, block_binding(stage, 16), ring, uniform_copy(S.constants[stage][0], sizeof S.constants[stage], s->constants * 16, true), s->constants * 16);
        blocks_changed[stage] &= ~(s->blocks | 1u << 16);
    }
    if (changed & VERTICES) array_get(k);
    static GLuint of_array;
    if (of_array != array_bound || indices_bound != i->place.buffer) { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices_bound = i->place.buffer); of_array = array_bound; }
    const void *at = (const void *)(uintptr_t)i->place.offset;
    // With the range given, the driver needn't read the indices to find it.
    if (instances <= 1 && !base) glDrawRangeElements(modes[mode], i->low, i->high, (GLsizei)i->out, i->gl, at);
    else if (instances <= 1 && draw_range) draw_range(modes[mode], i->low, i->high, (GLsizei)i->out, i->gl, at, (GLint)base);
    else draw_elements(modes[mode], (GLsizei)i->out, i->gl, at, (GLsizei)at_least(instances, 1), (GLint)base);
}

static void target_clear(Image *t, u32 level, u32 layer, const float *rgba, float z, u32 stencil, u32 what) {
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer); frame_bound = framebuffer;
    changed |= TARGETS | VIEW | DEPTH | BLEND;
    glDisable(GL_SCISSOR_TEST);
    detach(GL_COLOR_ATTACHMENT0); detach(GL_DEPTH_STENCIL_ATTACHMENT);
    GLenum into = rgba ? GL_COLOR_ATTACHMENT0 : GL_NONE;
    attach(rgba ? into : depth_point(t), t, level, layer); glDrawBuffers(1, &into);
    if (rgba) { glColorMaski(0, 1, 1, 1, 1); glClearBufferfv(GL_COLOR, 0, rgba); return; }
    glDepthMask(1); glStencilMask(255); glClearDepthf(z); glClearStencil((GLint)stencil);
    glClear((what & 1 ? GL_DEPTH_BUFFER_BIT : 0) | (what & 2 ? GL_STENCIL_BUFFER_BIT : 0));
}
static void image_copy(const Image *a, u32 la, u32 za, Image *b, u32 lb, u32 zb) {
    bool depth = is_depth(&a->s);
    for (int i = 0; i < 2; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, copies[i]);
        detach(GL_COLOR_ATTACHMENT0); detach(GL_DEPTH_STENCIL_ATTACHMENT);
        const Image *t = i ? b : a;
        attach(depth ? depth_point(t) : GL_COLOR_ATTACHMENT0, t, i ? lb : la, i ? zb : za);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, copies[0]); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copies[1]);
    frame_bound = 0; changed |= TARGETS | VIEW;
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, (GLint)at_least(a->width >> la, 1), (GLint)at_least(a->height >> la, 1), 0, 0, (GLint)at_least(b->width >> lb, 1), (GLint)at_least(b->height >> lb, 1),
                      depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, GL_NEAREST);
}
static void gpu_trim(void) { arrays_trim(); }
static void packed_free(struct Packed *p) { (void)p; }
static void scenery_free(struct Scenery *s) { (void)s; }
static int scenery_draw(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances) { (void)k; (void)i; (void)mode; (void)base; (void)instances; return -1; }

// With a window that picture onto it; without one waits for the GPU two frames
// back, as showing it would.
KEPT bool tv_srgb = true;
u8 picture_value(u32 v) { double d = v / 1023.0; if (tv_srgb) d = d <= 0.0031308 ? d * 12.92 : 1.055 * pow(d, 1 / 2.4) - 0.055; return (u8)(d * 255 + 0.5); }
bool picture_save(const char *path, const u32 *p, u32 width, u32 height) {
    u8 value[1024];
    for (u32 i = 0; i < 1024; i++) value[i] = picture_value(i);
    FILE *o = fopen(path, "wb");
    if (!o) return false;
    fprintf(o, "P6 %u %u 255\n", width, height);
    for (u32 i = 0; i < width * height; i++) { u8 rgb[3] = {value[p[i] & 1023], value[p[i] >> 10 & 1023], value[p[i] >> 20 & 1023]}; fwrite(rgb, 3, 1, o); }
    return !fclose(o);
}
// Pictures of our own, with the screen's values: the menu's, which takes the game's place, and what lies over its corners.
static Image menu; static struct { const u32 *pixels; u32 width, height; bool fresh; GLuint name; } in_corner[2];
static void own_picture(GLuint *name, const u32 *pixels, u32 width, u32 height) {
    if (!*name) glGenTextures(1, name);
    glActiveTexture(GL_TEXTURE0 + SCRATCH); glBindTexture(GL_TEXTURE_2D, *name); glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)width, (GLsizei)height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}
// The program that puts a picture on the window: the game's for either kind of TV, or our own.
static GLuint window_program(bool own) {
    static GLuint both[3]; GLuint *const made = own ? &both[2] : &both[tv_srgb];
    if (*made) return *made;
    const char *text[2] = {"#version 310 es\nout highp vec2 at; void main() { vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0; at = vec2(p.x, 1.0 - p.y); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }",
        own ? "#version 310 es\nprecision highp float; in vec2 at; out vec4 o; uniform sampler2D s; void main() { o = texture(s, at); }"
            : tv_srgb ? "#version 310 es\nprecision highp float; in vec2 at; out vec4 o; uniform sampler2D s; void main() { vec3 c = clamp(texture(s, at).rgb, 0.0, 1.0); o = vec4(mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThan(c, vec3(0.0031308))), 1.0); }"
                : "#version 310 es\nprecision highp float; in vec2 at; out vec4 o; uniform sampler2D s; void main() { o = vec4(texture(s, at).rgb, 1.0); }"};
    GLuint p = glCreateProgram();
    for (int i = 0; i < 2; i++) { GLuint s = compile(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER, text[i]); glAttachShader(p, s); glDeleteShader(s); }
    glLinkProgram(p);
    GLint good; glGetProgramiv(p, GL_LINK_STATUS, &good);
    if (!good) { char log[512] = ""; glGetProgramInfoLog(p, sizeof log, NULL, log); fprintf(stderr, "render: the window's program: %s\n", log); exit(1); }
    glProgramUniform1i(p, glGetUniformLocation(p, "s"), SCRATCH);
    return *made = p;
}
static void window_part(GLuint picture, bool own, int x, int y, int w, int h) {
    glBindTexture(GL_TEXTURE_2D, picture); glViewport(x, y, w, h); glUseProgram(window_program(own)); glDrawArrays(GL_TRIANGLES, 0, 3);
}
static void gl_show(int width, int height) {
    if (!width) {
        static GLsync sent[2]; static int at;
        if (sent[at]) { glClientWaitSync(sent[at], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000); glDeleteSync(sent[at]); }
        sent[at] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0); at ^= 1;
        glFlush();
        return;
    }
    frame_bound = 0; changed |= TARGETS | VIEW | BLEND;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    if (!screen) return;
    const int high = width * (int)screen->height / (int)screen->width, h = high < height ? high : height, w = high < height ? width : height * (int)screen->width / (int)screen->height, x = (width - w) / 2, y = (height - h) / 2;
    static GLuint array, sampler;
    if (!array) { glGenVertexArrays(1, &array); glGenSamplers(1, &sampler); glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE); }
    GLint was; glGetIntegerv(GL_CURRENT_PROGRAM, &was);
    glActiveTexture(GL_TEXTURE0 + SCRATCH); glBindSampler(SCRATCH, sampler);
    glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_BLEND);
    changed |= DEPTH | POLYGON | VERTICES;
    array_bind(array); window_part(screen->name, screen == &menu, x, y, w, h);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); glBlendEquation(GL_FUNC_ADD);
    const float s = fminf((float)width / 640, (float)height / 480); const int off = (int)(8 * s + 0.5f);
    for (int i = 0; i < 2; i++) if (in_corner[i].pixels && screen != &menu) {
        const int cw = (int)((float)in_corner[i].width * s + 0.5f), ch = (int)((float)in_corner[i].height * s + 0.5f);
        if (cw + off > w || ch + off > h) continue;
        if (in_corner[i].fresh) { in_corner[i].fresh = false; own_picture(&in_corner[i].name, in_corner[i].pixels, in_corner[i].width, in_corner[i].height); }
        window_part(in_corner[i].name, true, i ? x + off : x + w - cw - off, y + off, cw, ch);
    }
    glUseProgram((GLuint)was); glBindSampler(SCRATCH, 0);
}

static u32 *gl_read(u32 *width, u32 *height) {
    if (!screen) return NULL;
    GLuint f; glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, screen->name, 0);
    u32 *p = malloc(screen->width * screen->height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, (GLsizei)screen->width, (GLsizei)screen->height, GL_RGBA, screen == &menu ? GL_UNSIGNED_BYTE : GL_UNSIGNED_INT_2_10_10_10_REV, p);
    if (screen == &menu) {                     // from the screen's values back to the game's 10 bits
        u32 ten[256]; for (u32 v = 0, i = 0; i < 256; i++) { while (v < 1023 && picture_value(v) < i) v++; ten[i] = v; }
        for (u32 i = 0; i < screen->width * screen->height; i++) p[i] = ten[p[i] & 255] | ten[p[i] >> 8 & 255] << 10 | ten[p[i] >> 16 & 255] << 20 | 3u << 30;
    }
    glDeleteFramebuffers(1, &f); frame_bound = 0; changed |= TARGETS;
    *width = screen->width; *height = screen->height;
    return p;
}
// Only what is in use: other memory has long become something else. Depth and
// what SCALE has made smaller stays out: a frame draws those itself.
static void gl_keep(void) {
    GLuint b; glGenFramebuffers(1, &b); glBindFramebuffer(GL_FRAMEBUFFER, b); frame_bound = 0; changed |= TARGETS;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int k = 0; k < 1024; k++) for (Image *i = images[k]; i; i = i->next) {
        if (!i->drawn || frame - i->used > 2 || !i->s.image || i->missing || is_depth(&i->s) || i->width != i->s.width) continue;
        u8 *rows = malloc(surface_level_bytes(&i->s, 0) * 4);
        for (u32 l = 0; l < (i->s.mip_image ? levels_of(&i->s) : 1); l++) for (u32 z = 0; z < (i->target == GL_TEXTURE_3D ? at_least(i->layers >> l, 1) : i->layers); z++) {
            attach(GL_COLOR_ATTACHMENT0, i, l, z);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) continue;
            GLint format, type; glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &format); glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &type);
            if ((GLenum)format != formats[i->s.format & 63].format || (GLenum)type != formats[i->s.format & 63].type) { fprintf(stderr, "render: can't keep format %x: %x %x\n", i->s.format, format, type); break; }
            glReadPixels(0, 0, (GLsizei)at_least(i->width >> l, 1), (GLsizei)at_least(i->height >> l, 1), (GLenum)format, (GLenum)type, rows);
            if (!surface_tile(m, &i->s, l, z, rows)) fprintf(stderr, "render: can't keep tile mode %u\n", i->s.tile);
        }
        free(rows);
    }
    glDeleteFramebuffers(1, &b);
}
static void gl_finish(void) { glFinish(); }
static void gl_picture(const u32 *pixels, u32 width, u32 height) {   // stays the screen until the game's next
    if (screen) { own_picture(&menu.name, pixels, width, height); menu.width = width; menu.height = height; screen = &menu; }
}
static void gl_corner(int left, const u32 *pixels, u32 width, u32 height) { in_corner[left].pixels = pixels; in_corner[left].width = width; in_corner[left].height = height; in_corner[left].fresh = true; }
static void gl_settings(void) {
    lights_every = getenv("LIGHTS_EVERY") ? at_least((u32)atoi(getenv("LIGHTS_EVERY")), 1) : 1;
    shadows = getenv("SHADOWS") ? (u32)atoi(getenv("SHADOWS")) : 2; glow = !getenv("GLOW") || setting_on("GLOW");
    glow_every = getenv("GLOW_EVERY") ? at_least((u32)atoi(getenv("GLOW_EVERY")), 1) : 1; spots = !getenv("SPOTS") || setting_on("SPOTS");
}

static const char *gl_init(u8 *memory, float size) {
    state_init(memory, size);
    glGenFramebuffers(1, &framebuffer); glGenFramebuffers(2, copies); glGenSamplers(32, samplers);
    const char *have = (const char *)glGetString(GL_EXTENSIONS);
    have_blocks = strstr(have, "GL_EXT_texture_compression_s3tc") && !getenv("NO_BLOCKS"); have_rgtc = strstr(have, "GL_EXT_texture_compression_rgtc") && !getenv("NO_BLOCKS");
    have_float_filter = strstr(have, "GL_OES_texture_float_linear");
    for (GLuint i = 0; i < 32; i++) glBindSampler(i, samplers[i]);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniform_align); glGetIntegerv(GL_MAX_DRAW_BUFFERS, &targets_most); if (targets_most > 8) targets_most = 8;
    glGenBuffers(1, &ring); glBindBuffer(GL_UNIFORM_BUFFER, ring);
    PFNGLBUFFERSTORAGEEXTPROC storage = strstr(have, "GL_EXT_buffer_storage") ? (PFNGLBUFFERSTORAGEEXTPROC)eglGetProcAddress("glBufferStorageEXT") : NULL;
    if (storage) {
        GLbitfield keep = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
        storage(GL_UNIFORM_BUFFER, RING, NULL, keep);
        ring_memory = glMapBufferRange(GL_UNIFORM_BUFFER, 0, RING, keep);
    } else glBufferData(GL_UNIFORM_BUFFER, RING, NULL, GL_STREAM_DRAW);
    draw_elements = (PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXEXTPROC)eglGetProcAddress("glDrawElementsInstancedBaseVertex");
    draw_range = (PFNGLDRAWRANGEELEMENTSBASEVERTEXEXTPROC)eglGetProcAddress("glDrawRangeElementsBaseVertex");
    if (!draw_range) draw_range = (PFNGLDRAWRANGEELEMENTSBASEVERTEXEXTPROC)eglGetProcAddress("glDrawRangeElementsBaseVertexEXT");
    if (!draw_elements) draw_elements = (PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXEXTPROC)eglGetProcAddress("glDrawElementsInstancedBaseVertexEXT");
    static char name[256];
    snprintf(name, sizeof name, "%s, %s", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    return name;
}
const Renderer render_gl = {gl_init, render_command, gl_show, gl_read, gl_keep, gl_finish, render_stats, gl_picture, gl_settings, gl_corner, NULL, NULL};
