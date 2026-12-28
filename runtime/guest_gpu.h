// What both renderers share: the GPU's state as the game sets it, which guest
// memory means which image, program or buffer, and what needn't be drawn again.
// render_gl.c and render_vk.c each include this and define the half that talks
// to the GPU. They say first what an image and a program are to them, as Name
// and Linked. Formats go by their OpenGL names in both.
#pragma once
#include "pager.h"
#include "state.h"
#include "render.h"
#include "gx2.h"
#include "things.h"
#include "texture.h"
#include "texts.h"
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static u8 *m;
static float scale, tall = 1;              // tall: how much higher than 16:9 the TV's picture is, for 4:3 screens; native.c widens the view to match
static u32 reflect_drop, shine = 256;           // reflections: levels left out, 14 for all but the last; how bright, of 256
static u32 tex_max;                           // TEX_MAX: the most pixels kept of a game texture's side
static struct { u32 draws, skipped, programs, textures, uploads, buffers, binds, reused; } count;

static bool steady = true;                     // NO_STEADY=1, to compare: looks again at what can't have changed
static u32 be(const u32 *p) { return __builtin_bswap32(*p); }
static float real(const u32 *p) { u32 v = be(p); float f; memcpy(&f, &v, 4); return f; }
static u32 guest(u32 at) { return be((const u32 *)(m + at)); }
static u32 mixed(u32 a, u32 b) { return (a ^ b * 0x85ebca6bu) * 0x9e3779b1u; }   // for tables: addresses are too regular as they are
static u32 part(u32 v, int at, int n) { return v >> at & ((1u << n) - 1); }

// What lookups walk through starts a cache line of its own and has first what they compare: the
// handhelds' CPUs wait for memory more than they compute. Zeros; free() takes it back.
#define LINE __attribute__((aligned(64)))
// Fetches what a later step will need, while this one goes on.
static void soon(const void *p) { __builtin_prefetch(p); }
static void *lines(size_t size) { void *p = aligned_alloc(64, (size + 63) & ~(size_t)63); return memset(p, 0, size); }

// --- state ---

typedef struct { u32 w[TEXTURE]; } Bound;
typedef struct { u32 at, size, stride; } Buffer;
KEPT static struct {
    u32 vertex_shader, pixel_shader, fetch_shader;
    Bound textures[2][16]; u32 samplers[2][16][3]; bool has_texture[2][16]; u8 dims[2][16];   // dims: key_dim of each + 1; 0: none set
    Buffer attributes[16], blocks[2][16];
    u32 constants[2][256][4]; bool constants_new[2];
    u32 color[8][COLOR_BUFFER], depth[DEPTH_BUFFER]; bool has_color[8], has_depth;
    u32 blend[8], color_control, depth_control, stencil[2], polygon, masks, alpha_control;
    float alpha, blend_color[4], viewport[6], offset[4];
    u32 scissor[4];
    bool rasterize, stream_out, restart;
    u32 restart_index;
} S;

static void defaults(void) {
    for (int i = 0; i < 8; i++) S.blend[i] = 1 | 0 << 8;
    S.color_control = 0xcc0000; S.depth_control = 2 | 4 | 1 << 4; S.masks = ~0u; S.rasterize = true; S.alpha_control = 7;
}

// --- textures and targets ---

typedef struct Image {
    struct Image *next;
    GLenum target, internal;
    bool drawn, missing;
    u32 age, checked, used;                    // checked: write clock of the last look; used: frame
    Surface s;                                 // up to its address in the first cache line
    u32 hw, layers, width, height;             // width and height as made, with the scale
    u32 drop, bytes;                           // levels left out; what it takes at the game's
    Name name;                                 // what the GPU side keeps of it
    u32 version;                               // moves with every draw into it
    u32 number;                                // counts up, so that work can be spread over frames
    u32 asked, since;                          // the last frame it was to be drawn as a light, and the first of those in a row
    u64_t made[14];                            // per level: the one draw that made it, if it was one
    u32 back;                                  // levels to write to guest memory when the frame ends
    u32 select, first, count;                  // what's set on the GL texture
    u64_t content;
    u32 found, parked_size, parked_of; u8 *parked;   // put away: the frame of the last look, packed bytes, plain bytes
    struct Size { Name name; u32 width, height; } *sizes;   // of the scene's targets: one for each step, made together
    u32 step;                                  // which of them name, width and height are now
    bool halved;                               // the shadows on the scene, at half its size: see shadow_picture
    bool tv;                                   // shown as it is, with the menus and the race's numbers on it
    u8 averaged;                               // the game has one level, the smaller ones are ours: 1 the average, 2 its square; see averages
} LINE Image;
// The 3D scene can be drawn smaller while the GPU can't keep up (DYNRES, see
// render_vk.c). Every target as big as the screen has a smaller twin for each
// step, and changes to it when it is next drawn to; until then it is read as it
// is. The TV's picture never changes: the race's last filter enlarges the scene
// into it, and what comes on top stays sharp.
enum { STEPS = 3 };
static float step_size[STEPS] = {1, 0.85f, 0.7f};   // SMALLER=0.85,0.7: the menu has others for bigger screens
static bool stepping;
static u32 step, full_until;                   // full_until: a frame; menus put the TV's picture behind their 3D models, so they stay at full size
static struct { Image i; const Image *of; u32 version; bool on, direct; } shot;   // a copy of the depth buffer, see shot_take
static bool can_look;                          // a pass that only tests against the depth buffer may read it too, without a copy
static Image *images[1024];
static u32 numbers;
static u32 pictures = 1;                       // the TV's that the game finished; frame also counts a full buffer in the middle of one
static u32 now, frame = 1;
static u32 epoch = 1;                          // moves when a surface may mean another image than before
static bool have_blocks, have_rgtc, have_float_filter;
static bool blocks_due;                        // some image has levels to write back

// --- the half that talks to the GPU, in the file that includes this one ---

static void image_create(Image *i, u32 levels);
static void image_upload(Image *i, u32 level, u32 layer, u32 width, u32 height, u32 bytes, const u8 *p);   // p: tight rows
static void image_destroy(Image *i);
static void image_wanted(Image *i);            // back if it was put away; not put away now
static void image_gone(Image *i);              // its packed form too

static const struct { GLenum internal, srgb, format, type; } formats[64] = {
    [0x01] = {GL_R8, 0, GL_RED, GL_UNSIGNED_BYTE}, [0x05] = {GL_DEPTH_COMPONENT16, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT},
    [0x06] = {GL_R16F, 0, GL_RED, GL_HALF_FLOAT}, [0x07] = {GL_RG8, 0, GL_RG, GL_UNSIGNED_BYTE},
    [0x08] = {GL_RGB565, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5}, [0x0a] = {GL_RGB5_A1, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1},
    [0x0b] = {GL_RGBA4, 0, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4}, [0x0e] = {GL_R32F, 0, GL_RED, GL_FLOAT},
    [0x10] = {GL_RG16F, 0, GL_RG, GL_HALF_FLOAT}, [0x11] = {GL_DEPTH24_STENCIL8, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8},
    [0x16] = {GL_R11F_G11F_B10F, 0, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV}, [0x19] = {GL_RGB10_A2, 0, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV},
    [0x1a] = {GL_RGBA8, GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE}, [0x1e] = {GL_RG32F, 0, GL_RG, GL_FLOAT},
    [0x20] = {GL_RGBA16F, 0, GL_RGBA, GL_HALF_FLOAT}, [0x22] = {GL_RGBA32UI, 0, GL_RGBA_INTEGER, GL_UNSIGNED_INT}, [0x23] = {GL_RGBA32F, 0, GL_RGBA, GL_FLOAT},
    [0x31] = {GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT, 0, 0},
    [0x32] = {GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT, 0, 0},
    [0x33] = {GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT, 0, 0},
    [0x34] = {GL_COMPRESSED_RED_RGTC1_EXT, 0, 0, 0}, [0x35] = {GL_COMPRESSED_RED_GREEN_RGTC2_EXT, 0, 0, 0},
};
static bool is_depth(const Surface *s) { return s->use & 4; }
static GLenum internal_of(const Surface *s) {
    u32 f = s->format & 63;
    if (is_depth(s)) return f == 5 ? GL_DEPTH_COMPONENT16 : f == 0x11 ? GL_DEPTH24_STENCIL8 : f == 0x1c ? GL_DEPTH32F_STENCIL8 : GL_DEPTH_COMPONENT32F;
    if (f == 5) return GL_R16F;
    { static int vsm = -1; if (vsm < 0) vsm = getenv("VSM") ? atoi(getenv("VSM")) : 0; if (vsm && f == 0x1e && s->width == 1024 && s->height == 1024) return vsm == 1 ? 0x822C : GL_RG16F; }   // TEST: GL_RG16
    if (f >= 0x31 && f <= 0x33 && !have_blocks) return s->format & 0x400 ? GL_SRGB8_ALPHA8 : GL_RGBA8;
    if (f >= 0x34 && f <= 0x35 && !have_rgtc) return s->format & 0x200 ? (f == 0x34 ? GL_R8_SNORM : GL_RG8_SNORM) : f == 0x34 ? GL_R8 : GL_RG8;
    if (s->format == 0x234) return GL_COMPRESSED_SIGNED_RED_RGTC1_EXT;
    if (s->format == 0x235) return GL_COMPRESSED_SIGNED_RED_GREEN_RGTC2_EXT;
    if (s->format == 0x21a) return GL_RGBA8_SNORM;
    if (s->format == 0x207) return GL_RG8_SNORM;
    return (s->format & 0x400) && formats[f].srgb ? formats[f].srgb : formats[f].internal;
}
static u32 layers_of(const Surface *s) { return s->dim == 2 || s->dim == 5 || s->dim == 3 ? (s->depth ? s->depth : 1) : 1; }
static GLenum target_of(const Surface *s) { return s->dim == 2 ? GL_TEXTURE_3D : s->dim == 3 ? (s->depth > 6 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_CUBE_MAP) : s->dim == 5 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D; }
static u32 at_least(u32 v, u32 low) { return v < low ? low : v; }
static u32 bits_of(u32 v) { return 32 - (u32)__builtin_clz(v | 1); }
static u32 levels_of(const Surface *s) {
    const u32 n = bits_of(s->width > s->height ? s->width : s->height);
    return s->mips < 1 ? 1 : s->mips > n ? n : s->mips;
}

// Compressed textures the GPU can't read are decoded, without their biggest
// level: these screens don't show it, and it takes three quarters of the memory.
static bool decoded(const Surface *s) { u32 f = s->format & 63; return f >= 0x31 && f <= 0x35 && !(f < 0x34 ? have_blocks : have_rgtc); }
static bool unpacked(const Image *i) { return decoded(&i->s) || (i->averaged && (i->s.format & 63) > 0x33); }   // the averaged ones' smaller levels are ours, and we don't pack
static u32 image_slot(u32 at) { return at * 2654435761u >> 22; }   // addresses are too regular to use as they are
static bool halve;
static Image *image_make(const Surface *s, u32 hw, bool drawn) {
    Image *i = lines(sizeof *i);
    *i = (Image){.s = *s, .hw = hw, .layers = layers_of(s), .target = target_of(s), .internal = internal_of(s), .drawn = drawn, .age = now, .checked = write_clock, .used = frame, .number = numbers++, .halved = drawn && halve};
    float k = drawn && s->width >= 256 && (s->dim == 1 || (s->dim == 5 && !is_depth(s))) ? i->halved ? scale / 2 : scale : 1;   // lighting is an array of two; shadows stay
    if (k != 1 && s->width == 854) k = fminf(k * 1.5f, fmaxf(k, 1));   // the GamePad's: as wide on its screen as the TV's 1280 on theirs
    i->width = at_least((u32)((float)s->width * k + 0.5f), 1); i->height = at_least((u32)((float)s->height * (drawn && s->width == 1280 && s->height == 720 ? k * tall : k) + 0.5f), 1);
    i->bytes = i->layers * format_bytes(s->format) * s->pitch * s->height / (format_blocks(s->format) ? 4 : 1);
    u32 levels = levels_of(s);
    if (decoded(s) && levels > 1 && s->width >= 64 && s->height >= 64) i->drop = 1;
    // Small screens can't show big textures either: their biggest levels go too.
    while (!drawn && i->target == GL_TEXTURE_2D && levels - i->drop > 1 && (s->width > s->height ? s->width : s->height) >> i->drop > tex_max) i->drop++;
    if (!drawn && s->dim == 3) i->drop = levels - i->drop > reflect_drop ? i->drop + reflect_drop : levels - 1;
    levels -= i->drop; i->width = at_least(i->width >> i->drop, 1); i->height = at_least(i->height >> i->drop, 1);
    i->select = i->first = i->count = ~0u; epoch++;
    while (levels > 1 && !((i->width > i->height ? i->width : i->height) >> (levels - 1))) levels--;
    if (!i->internal) { fprintf(stderr, "render: no format %x\n", s->format); i->internal = GL_RGBA8; i->missing = true; }
    if (stepping && drawn && (s->dim == 1 || (s->dim == 5 && !is_depth(s))) && s->width == 1280 && s->height == 720 && levels == 1) {
        i->sizes = calloc(STEPS, sizeof *i->sizes);
        const u32 w = i->width, h = i->height;
        for (int n = STEPS; n--;) {
            i->width = (u32)((float)w * step_size[n] + 0.5f); i->height = (u32)((float)h * step_size[n] + 0.5f);
            image_create(i, 1); i->sizes[n] = (struct Size){i->name, i->width, i->height};
        }
    } else image_create(i, levels);
    Image **head = &images[image_slot(s->image)];
    i->next = *head; *head = i;
    count.textures++;
    return i;
}
// Reflections less bright. In blocks the two colors that the others are mixed from.
static void image_dim(u32 format, bool plain, u8 *p, u32 bytes) {
    if (plain) { if (format < 0x34) for (u32 k = 0; k < bytes; k++) if (k % 4 < 3) p[k] = (u8)(p[k] * shine >> 8); }
    else if (format == 0x32 || format == 0x33) for (u32 k = 8; k < bytes; k += 16) for (u32 c = 0; c < 2; c++) {
        uint16_t *v = (uint16_t *)(p + k) + c; *v = (uint16_t)((*v >> 11) * shine >> 8 << 11 | (*v >> 5 & 63) * shine >> 8 << 5 | (*v & 31) * shine >> 8);
    }
}
static void image_load(Image *i) {
    u32 levels = levels_of(&i->s);
    if (i->missing || is_depth(&i->s)) return;
    bool decode = unpacked(i);
    u8 *data = malloc(surface_level_bytes(&i->s, 0) + 16), *pixels = decode ? malloc((size_t)(i->width + 3) * (i->height + 3) * 4 + 64) : NULL;
    for (u32 l = i->drop; l < levels; l++) {
        u32 w = at_least(i->s.width >> l, 1), h = at_least(i->s.height >> l, 1), f = i->s.format & 63;
        u32 bytes = decode ? w * h * (f < 0x34 ? 4 : f - 0x33) : surface_level_bytes(&i->s, l);
        u32 slices = i->target == GL_TEXTURE_3D ? at_least(i->layers >> l, 1) : i->target == GL_TEXTURE_CUBE_MAP ? 6 : i->layers;
        for (u32 z = 0; z < slices; z++) {
            if (!surface_untile(m, &i->s, l, z, data)) { fprintf(stderr, "render: tile mode %u, format %x\n", i->s.tile, i->s.format); free(data); free(pixels); return; }
            if (decode) blocks_decode(i->s.format, data, w, h, pixels);
            // These start with red in the low bits, unlike ours.
            uint16_t *p = (uint16_t *)data;
            if (f == 8) for (u32 k = 0; k < bytes / 2; k++) p[k] = (uint16_t)(p[k] << 11 | (p[k] & 0x7e0) | p[k] >> 11);
            else if (f == 0xa) for (u32 k = 0; k < bytes / 2; k++) p[k] = (uint16_t)(p[k] << 11 | (p[k] & 0x3e0) << 1 | (p[k] >> 9 & 0x3e) | p[k] >> 15);
            else if (f == 0xb) for (u32 k = 0; k < bytes / 2; k++) p[k] = (uint16_t)(p[k] << 12 | (p[k] & 0xf0) << 4 | (p[k] >> 4 & 0xf0) | p[k] >> 12);
            if (i->s.dim == 3 && shine < 256) image_dim(f, decode, decode ? pixels : data, bytes);
            image_upload(i, l - i->drop, z, w, h, bytes, decode ? pixels : data);
            if (i->averaged) {
                u8 *at = decode ? pixels : data; const u32 n = bytes / (w * h);
                for (u32 k = 1, a = w, b = h; a > 1 || b > 1; k++) {
                    const u32 to_a = at_least(a / 2, 1), to_b = at_least(b / 2, 1), x = a > 1 ? n : 0, y = b > 1 ? a * n : 0; u8 *to = at;   // smaller than what is still to be read
                    for (u32 v = 0; v < to_b; v++) for (u32 u = 0; u < to_a; u++) for (u32 c = 0; c < n; c++) { const u8 *q = at + (v * 2 * a + u * 2) * n + c; *to++ = (u8)((q[0] + q[x] + q[y] + q[x + y] + 2) / 4); }
                    a = to_a; b = to_b; if (i->averaged == 1) { image_upload(i, k, z, a, b, a * b * n, at); continue; }
                    u8 *square = malloc(a * b * n); for (u32 c = 0; c < a * b * n; c++) square[c] = (u8)((at[c] * at[c] + 127) / 255);
                    image_upload(i, k, z, a, b, a * b * n, square); free(square);
                }
            }
        }
    }
    free(data); free(pixels);
    count.uploads++;
    if (!is_depth(&i->s)) { pager_done(m + i->s.image, i->bytes); if (i->s.mip_image) pager_done(m + i->s.mip_image, i->bytes / 3); }   // the GPU has it now
}
// The image at an address. Of several that fit, the one drawn to last.
static Image *image_find(const Surface *s, bool drawn) {
    Image *best = NULL;
    for (Image *i = images[image_slot(s->image)]; i; i = i->next) {
        if (i->s.image != s->image || i->s.width != s->width || i->s.height != s->height) continue;
        bool same = (i->s.format & 63) == (s->format & 63) && (i->s.use & 4) == (s->use & 4);
        // A depth target is read back as a color format of the same size.
        if (!same && !(!drawn && is_depth(&i->s) && !is_depth(s) && format_bytes(i->s.format) == format_bytes(s->format))) continue;
        if (drawn && i->internal != internal_of(s) && !same) continue;
        if (!i->drawn && (i->target != target_of(s) || (i->averaged ? i->s.format != s->format : i->internal != internal_of(s)))) continue;
        if (i->s.dim == 3 && s->dim == 3 && i->layers != layers_of(s)) continue;   // where the last course's reflections were, the next one may have more of them
        if (!best || i->age > best->age) best = i;
    }
    if (best && pager_on) { best->found = frame; image_wanted(best); }
    return best;
}
static void image_free(Image *i) {
    Image **at = &images[image_slot(i->s.image)];
    while (*at != i) at = &(*at)->next;
    *at = i->next;
    if (shot.of == i) { shot.of = NULL; shot.on = false; }
    if (pager_on) image_gone(i);
    image_destroy(i);
    if (i->sizes) for (u32 n = 0; n < STEPS; n++) if (n != i->step) { i->name = i->sizes[n].name; image_destroy(i); }
    free(i->sizes); free(i); epoch++;
}
// A look costs a pass over the page stamps, so once a frame.
static Image *texture_get(const Surface *s) {
    Image *i = image_find(s, false);
    // Another texture in the same place, laid out in another way.
    if (i && !i->drawn && (i->s.swizzle != s->swizzle || i->s.tile != s->tile || i->s.pitch != s->pitch || i->s.mip_image != s->mip_image)) {
        image_free(i); i = NULL;
    }
    if (i && i->used == frame) return i;
    if (i && i->drawn) {
        // Written by the game since: something else lives here now.
        if (i->bytes < 12288 || !written_since(i->s.image + i->bytes / 2, 1, i->checked)) { i->used = frame; return i; }
        image_free(i); i = NULL;
    }
    u32 clock = __atomic_load_n(&write_clock, __ATOMIC_ACQUIRE);
    if (!i) { i = image_make(s, s->format & 63, false); i->content = hash(m + s->image, i->bytes, 5); image_load(i); }
    // Linear ones are drawn by the CPU: the font's sheet, whose new letters the game never
    // reports (the console's cache writes them back by itself sooner or later).
    else if (written_since(i->s.image, i->bytes, i->checked) || (frame % 8 == 0 && i->s.tile == 1)) {
        u64_t h = hash(m + s->image, i->bytes, 5);
        if (h != i->content) { i->content = h; image_load(i); }
    }
    i->checked = clock; i->used = frame;
    return i;
}
static void image_copy(const Image *a, u32 level, u32 layer, Image *b, u32 to_level, u32 to_layer);
static void image_step(Image *i, u32 to, bool keep) {
    Image was = *i; const struct Size *n = &i->sizes[to];
    i->name = n->name; i->width = n->width; i->height = n->height; i->step = to; i->select = i->first = i->count = ~0u;
    memset(i->made, 0, sizeof i->made); epoch++;
    if (keep && !is_depth(&i->s)) for (u32 z = 0; z < i->layers; z++) image_copy(&was, 0, z, i, 0, z);   // depth is always cleared first
    i->sizes[was.step].name = was.name;
}
static Image *target_get(const Surface *s, bool keep) {   // keep: what it holds matters
    Image *i = image_find(s, true);
    if (i && !i->drawn) i = NULL;
    if (!i) i = image_make(s, s->format & 63, true);
    i->age = ++now; i->used = frame; i->checked = write_clock; epoch++;
    if (i->sizes && i->step != (i->tv ? 0 : step)) image_step(i, i->tv ? 0 : step, keep);
    return i;
}
// For how many pictures something may have gone unused before it is dropped, asked after every picture; 0: nothing to do
// now. 600, looked at every 300. Where memory is short every second what the last four showed: a slow device draws few
// pictures, and while a course loads nearly none, so that by a number the old course would still be here when the new
// one comes. But 8 at least, for what isn't drawn each time.
extern u32 course_loads;                       // native.c counts it up when the game asks for the next course
static u32 idle_most(void) {
    if (!pager_on) return pictures % 300 ? 0 : 600;
    static struct { double at; u32 frame; } seen[4]; static u32 n, loads, asked;
    const u32 now_loads = __atomic_load_n(&course_loads, __ATOMIC_ACQUIRE);
    if (now_loads != loads) { loads = now_loads; asked = frame; }
    if (asked && frame - asked == 3) { asked = 0; return 2; }   // the game waits for these pictures: the old course is no longer in them
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); const double at = (double)t.tv_sec + (double)t.tv_nsec / 1e9;
    if (at - seen[n].at < 1) return 0;
    n = (n + 1) % 4; const u32 most = frame - seen[n].frame; seen[n].at = at; seen[n].frame = frame;   // of four seconds back
    return most < 8 ? 8 : most > 300 ? 300 : most;
}
static bool dims_changed; static u8 key_dim(const u32 *w);
// Other settings for reflections: they are loaded again, from the game's memory.
static void reflections_set(void) {
    const float size = getenv("REFLECTIONS") ? (float)atof(getenv("REFLECTIONS")) : 1, bright = getenv("SHINE") ? (float)atof(getenv("SHINE")) : 1;
    const u32 drop = size <= 0 ? 14 : size < 0.4f ? 2 : size < 0.8f ? 1 : 0, now_shine = size <= 0 ? 0 : (u32)(256 * fminf(fmaxf(bright, 0), 1));
    if (drop == reflect_drop && now_shine == shine) return;
    reflect_drop = drop; shine = now_shine;
    for (int k = 0; k < 1024; k++) for (Image *i = images[k], *next; i; i = next) { next = i->next; if (!i->drawn && i->s.dim == 3) image_free(i); }
    for (int stage = 0; stage < 2; stage++) for (int i = 0; i < 16; i++) if (S.has_texture[stage][i]) S.dims[stage][i] = (u8)(key_dim(S.textures[stage][i].w) + 1);
    dims_changed = true;
}
// Drops what was loaded from memory and not used for so long.
static void images_trim(u32 most) {
    for (int k = 0; k < 1024; k++) for (Image *i = images[k], *next; i; i = next) { next = i->next; if (!i->drawn && frame - i->used > most) image_free(i); }
}

// --- programs ---

typedef struct Program {
    struct Program *next;
    u64_t key;
    Linked name;
    Shader vertex, pixel;
    bool bad;
    u32 waits;                                 // for a shader that is being made: shaders_ended plus one at the last try
    u32 output_to;                             // the target of the pixel shader's output 0
} Program;
static Program *programs[1024];
// A shader that nobody made ahead takes a handheld half a second. What needs it is left out
// of the scene until then, where the draw at hand allows it (leave_out), and the race goes on.
static bool can_wait, leave_out, link_waits; static u32 shaders_ended;

static bool program_link(Program *p);           // from the texts in its shaders
typedef struct { u32 format, kind, location, buffer, offset, swap, divisor; } Attribute;
typedef struct { u32 n; Attribute a[32]; u8 sel[32][4]; } Layout;
// The buffers of a vertex layout: one for each way of swapping and stepping.
typedef struct { u32 n; struct { u32 buffer, swap, divisor; } from[32]; u8 of[32]; } Inputs;

// The fetch shader: ours (a copy of the attributes) or the GPU's own code.
static void layout_key(const Layout *l, ShaderKey *k);
static bool layout_read(Layout *l) {
    u32 s = S.fetch_shader, program = guest(s + 12), n = guest(s + 16);
    const u32 *w = (const u32 *)(m + program);
    l->n = 0;
    if (n > 32) return false;
    if (be(w) == 0x02000000 && w[1] >> 23 & 127) {
        const u32 *p = (const u32 *)(m + program);
        for (u32 at = 0; at < 64; at++) {
            u32 a = p[at * 2], b = p[at * 2 + 1], op = part(b, 23, 7);
            if (op == 2 || op == 3) for (u32 i = 0; i <= part(b, 10, 3) + (part(b, 19, 1) << 3) && l->n < 32; i++) {
                const u32 *f = p + a * 2 + i * 4;
                u32 id = l->n++;
                l->a[id] = (Attribute){.format = part(f[1], 22, 6), .kind = part(f[1], 28, 2) | part(f[1], 30, 1) << 2, .location = part(f[1], 0, 8),
                                       .buffer = part(f[0], 8, 8) - 160, .offset = part(f[2], 0, 16), .swap = part(f[2], 16, 2), .divisor = part(f[0], 5, 2) == 1};
                for (int c = 0; c < 4; c++) l->sel[id][c] = (u8)part(f[1], 9 + c * 3, 3);
            }
            else if (op == 20 || b >> 21 & 1) break;
        }
    } else for (u32 i = 0; i < n; i++, w += 8) {
        static const u8 fmt[] = {1, 2, 5, 6, 7, 0xd, 0xe, 0xf, 0x10, 0x16, 0x1a, 0x19, 0x1d, 0x1e, 0x1f, 0x20, 0x2f, 0x30, 0x22, 0x23};
        u32 f = be(w + 3), sel = be(w + 6);
        if ((f & 63) >= sizeof fmt) return false;
        u32 number = f & 0x100 ? 1 : f & 0x800 ? 2 : 0, swap = be(w + 7);
        if (swap == 3) { u32 h = fmt[f & 63]; swap = h == 1 || h == 2 || h == 7 || h == 0x1a ? 0 : h == 5 || h == 6 || h == 0xf || h == 0x10 || h == 0x1f || h == 0x20 ? 1 : 2; }
        l->a[l->n] = (Attribute){.format = fmt[f & 63], .kind = number | (f & 0x200 ? 4 : 0), .location = be(w), .buffer = be(w + 1), .offset = be(w + 2), .swap = swap, .divisor = be(w + 4) == 1 ? at_least(be(w + 5), 1) : 0};
        for (int c = 0; c < 4; c++) l->sel[l->n][c] = (u8)(sel >> (24 - c * 8) & 7);
        l->n++;
    }
    for (u32 i = 0; i < l->n; i++) if (l->a[i].buffer >= 16) return false;
    return true;
}
static void layout_key(const Layout *l, ShaderKey *k) {
    k->attributes = l->n;
    for (u32 i = 0; i < l->n; i++) {
        memcpy(k->attribute[i].sel, l->sel[i], 4);
        u32 f = l->a[i].format;
        bool floats = f == 6 || f == 0xe || f == 0x10 || f == 0x16 || f == 0x1e || f == 0x20 || f == 0x23 || f == 0x30;
        k->attribute[i].semantic = (u8)l->a[i].location;
        k->attribute[i].kind = !floats && (l->a[i].kind & 3) == 1 ? (l->a[i].kind & 4 ? 2 : 1) : 0;
    }
}

// 9: reflections that are off. Their cubes are the compressed ones; those of the light on the karts aren't.
static u8 key_dim(const u32 *w) { const u32 d = be(w), n = be(w + 3), f = be(w + 5) & 63; return (u8)(d != 3 ? d : reflect_drop == 14 && f >= 0x31 && f <= 0x35 ? 9 : n > 6 ? 8 : d); }

// Programs by the guest addresses of their parts, checked once a frame against
// what the game has written since.
typedef struct Combination {
    struct Combination *next;
    u32 vertex, pixel, fetch, alpha, used, checked;
    u64_t dims;
    u32 textures[2];                           // the units that count for dims
    Program *program, *waits;                  // waits: it will be this one
    u64_t key;                                 // the layout's hash
    u32 code[5];                               // where its programs are, and the vertex and pixel programs' sizes
    u32 buffers, have; Inputs in;              // render_vk.c's, for those buffers of the layout that were set (have; 0: not made yet)
    Layout layout;
} LINE Combination;
static Combination *combinations[1024];
static Program *program_make(const Layout *l), *program_there(Program *p), *waited_for;

static u64_t dims_of(const u32 *textures) {
    u64_t h = 0;
    for (int stage = 0; stage < 2; stage++) for (u32 left = textures[stage]; left; left &= left - 1) {
        int i = __builtin_ctz(left);
        h = h * 31 + S.dims[stage][i];
    }
    return h;
}
static void code_find(const Combination *k, u32 *code) {
    const u32 *v = (const u32 *)(m + k->vertex), *p = (const u32 *)(m + k->pixel);
    code[0] = be(v + 53); code[1] = be(p + 42); code[2] = guest(k->fetch + 12); code[3] = be(v + 52); code[4] = be(p + 41);
}
static bool combination_fresh(const Combination *k) {   // code holds as long as the headers it is from do
    return !written_since(k->vertex, 0xd8, k->checked) && !written_since(k->code[0], k->code[3], k->checked) && !written_since(k->pixel, 0xb0, k->checked) &&
           !written_since(k->code[1], k->code[4], k->checked) && !written_since(k->fetch, 32, k->checked) && !written_since(k->code[2], 256, k->checked);
}
// The game compresses its reflections on the GPU: a pixel of four integers is a block.
static bool raw_target(void) {
    const u32 to = be((const u32 *)(m + S.pixel_shader) + 38) & 255, i = to ? (u32)__builtin_ctz(to) : 0;
    return S.has_color[i] && be(S.color[i] + 5) == 0x122;
}
static Combination **combination_slot(void) { return &combinations[mixed(S.vertex_shader ^ S.fetch_shader >> 5, S.pixel_shader) >> 22]; }
static Combination *combination_get(void) {
    if (!S.vertex_shader || !S.pixel_shader || !S.fetch_shader) return NULL;
    u32 alpha = (S.alpha_control & 8 ? (S.alpha_control & 7) + 1 : 0) | (raw_target() ? 256 : 0);
    Combination **head = combination_slot(), *k;
    for (k = *head; k; k = k->next) if (k->vertex == S.vertex_shader && k->pixel == S.pixel_shader && k->fetch == S.fetch_shader && k->alpha == alpha && k->dims == dims_of(k->textures)) break;
    if (k && k->waits) {
        if (!program_there(k->waits) && k->waits->waits) { k->used = frame; return NULL; }
        k->waits = NULL;
    } else if (k && k->used == frame) return k->program ? k : NULL;
    else if (k && combination_fresh(k)) { k->used = frame; return k->program ? k : NULL; }
    if (!k) { k = lines(sizeof *k); k->next = *head; *head = k; k->vertex = S.vertex_shader; k->pixel = S.pixel_shader; k->fetch = S.fetch_shader; k->alpha = alpha; }
    k->checked = __atomic_load_n(&write_clock, __ATOMIC_ACQUIRE); k->used = frame; code_find(k, k->code);
    waited_for = NULL; k->program = layout_read(&k->layout) ? program_make(&k->layout) : NULL; k->waits = waited_for;
    k->key = hash(k->layout.a, k->layout.n * sizeof k->layout.a[0], 7); k->buffers = k->have = 0;
    if (k->program) for (u32 i = 0; i < k->layout.n; i++) k->buffers |= 1u << k->layout.a[i].buffer;
    k->textures[0] = k->program ? k->program->vertex.textures : 0; k->textures[1] = k->program ? shader_textures(m + k->code[1], k->code[4]) : 0;   // reflections too when they are off
    k->dims = dims_of(k->textures);
    return k->program ? k : NULL;
}

static void program_try(Program *p) {
    link_waits = false; p->bad = !program_link(p);
    if (p->bad && link_waits) { p->bad = false; p->waits = shaders_ended + 1; return; }
    p->waits = 0; free(p->vertex.text); free(p->pixel.text);
}
static void shaders_look(void);                 // which of them are done
static Program *program_there(Program *p) {     // NULL: it can't be, or not yet
    if (p->waits) shaders_look();
    if (p->waits && (!leave_out || p->waits != shaders_ended + 1)) program_try(p);
    if (p->waits) waited_for = p;
    return p->bad || p->waits ? NULL : p;
}
// SHADER_LIST=<file>: what each new program is made from is added there, for tools/listshaders.c. The registers go in as
// they are: the list that ships has only where they are and a checksum, and the player's own game has them.
typedef struct {
    u32 size, cubes; u64_t code[2], regs[2]; u32 bytes[2];   // vertex, pixel
    ShaderKey key[2]; u32 vertex[52], pixel[41], zero;       // the keys before the stages know of each other
} Met;
static void program_met(const u32 *vr, const u32 *pr, const ShaderKey *vk, const ShaderKey *pk) {
    static int to = -2;
    if (to == -2) { const char *name = getenv("SHADER_LIST"); to = name ? open(name, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644) : -1; }
    if (to < 0) return;
    Met e; memset(&e, 0, sizeof e);
    e.size = sizeof e; e.cubes = cube_arrays; e.key[0] = *vk; e.key[1] = *pk;
    e.bytes[0] = be(vr + 52); e.bytes[1] = be(pr + 41);
    e.code[0] = hash(m + be(vr + 53), e.bytes[0], 1); e.code[1] = hash(m + be(pr + 42), e.bytes[1], 1);
    memcpy(e.vertex, vr, sizeof e.vertex); memcpy(e.pixel, pr, sizeof e.pixel);
    e.regs[0] = hash(vr, sizeof e.vertex, 1); e.regs[1] = hash(pr, sizeof e.pixel, 1);
    if (write(to, &e, sizeof e) != sizeof e) perror("SHADER_LIST");   // in one go: several games may write to one file
}
static Program *program_make(const Layout *l) {
    ShaderKey vk = {0}, pk = {0};
    layout_key(l, &vk);
    const u32 *vr = (const u32 *)(m + S.vertex_shader), *pr = (const u32 *)(m + S.pixel_shader);
    u32 vs = be(vr + 52), va = be(vr + 53), ps = be(pr + 41), pa = be(pr + 42);
    if (vs > 0x40000 || ps > 0x40000) return NULL;
    u32 used[2] = {shader_textures(m + va, vs), shader_textures(m + pa, ps)};
    for (int i = 0; i < 16; i++) { if (used[0] >> i & 1 && S.has_texture[0][i]) vk.dim[i] = key_dim(S.textures[0][i].w); if (used[1] >> i & 1 && S.has_texture[1][i]) pk.dim[i] = key_dim(S.textures[1][i].w); }
    if (S.alpha_control & 8) pk.alpha_test = (S.alpha_control & 7) + 1;
    pk.raw = raw_target();
    u64_t h = hash(m + va, vs, 1); h = hash(m + pa, ps, h); h = hash(&vk, sizeof vk, h); h = hash(&pk, sizeof pk, h); h = hash(pr, 41 * 4, h); h = hash(vr, 52 * 4, h);
    for (Program *p = programs[h & 1023]; p; p = p->next) if (p->key == h) return program_there(p);

    Program *p = calloc(1, sizeof *p);
    p->key = h; p->next = programs[h & 1023]; programs[h & 1023] = p;
    count.programs++;
    program_met(vr, pr, &vk, &pk);
    // The pixel shader needs the vertex shader's outputs, which then needs to
    // know which of them aren't interpolated.
    Shader first;
    p->bad = !shader_translate(m + va, vs, vr, false, &vk, &first);
    if (p->bad) return NULL;
    memcpy(pk.semantic, first.semantic, 32); pk.params = first.params;
    free(first.text);
    if (!shader_translate(m + pa, ps, pr, true, &pk, &p->pixel)) { p->bad = true; return NULL; }
    // Outputs count through the targets the shader declares (CB_SHADER_CONTROL): the
    // scene's normals are the only output of most, and go to target 1.
    const u32 declared = be(pr + 38) & 255;
    if (p->pixel.targets == 1 && declared) { p->output_to = (u32)__builtin_ctz(declared); p->pixel.targets = 1u << p->output_to; }
    vk.flat = p->pixel.flat;
    shader_translate(m + va, vs, vr, false, &vk, &p->vertex);
    program_try(p);
    return program_there(p);
}

// --- buffers ---

// Uniforms go through one ring, several frames' worth.
static u8 *ring_open(u32 size, u32 *at);
static void ring_close(void);
static u32 *ring_left;                         // of the space just opened: how far old bytes reach, NULL: all of it
// The compiler only does four at once when told to.
#define FAST __attribute__((optimize("O3")))
FAST static void swap32(u32 *to, const u32 *from, u32 n) { for (u32 i = 0; i < n; i++) to[i] = __builtin_bswap32(from[i]); }
FAST static void swap16(uint16_t *to, const uint16_t *from, u32 n) { for (u32 i = 0; i < n; i++) to[i] = __builtin_bswap16(from[i]); }

// The game swaps what it puts in blocks itself; registers come as it has them.
static u32 uniform_copy(const u32 *from, u32 have, u32 size, bool swap) {
    ring_left = NULL;
    u32 at; u8 *p = ring_open(size, &at);
    if (have > size) have = size;
    const u32 old = ring_left ? *ring_left : size;
    if (p) { if (swap) swap32((u32 *)p, from, have / 4); else memcpy(p, from, have); if (old > have) memset(p + have, 0, old - have); }
    if (ring_left) *ring_left = have;
    ring_close();
    return at;
}
// The game can't change a block while the GPU may still read it, so within a
// frame an address means one content. Many draws share their blocks.
typedef struct { u32 at, size, frame, offset; } Block;
static Block blocks[4096];
static Block *block_get(u32 at, u32 have, u32 size) {
    Block *b = &blocks[(at >> 8) * 0x9e3779b1u >> 20];
    if (b->at == at && b->frame == frame && b->size >= size) return b;
    if (size < have && have <= 16384) size = have;
    *b = (Block){at, size, frame, uniform_copy((const u32 *)(m + at), at ? have : 0, size, false)};
    return b;
}

// Vertices and indices live in a few big buffers: the kernel looks at every
// buffer a pass uses when the pass is sent, so thousands of small ones cost more
// than the drawing. Space is only written while no frame in flight uses it.
typedef struct { u32 buffer, offset, kind; } Place;   // kind: size class, and which arena
typedef struct Free { struct Free *next; Place p; u32 since; } Free;
enum { CHUNK_MOST = 8 << 20 };
#define CHUNK (pager_on ? CHUNK_MOST / 16 : CHUNK_MOST)
static u32 chunk_live[1024];                   // places taken in each
static struct { u32 buffer, used; Free *first[128], *last[128]; } arenas[2];   // vertices, indices
static u32 chunk_make(int arena, u32 size);     // a buffer's name
static void chunk_free(u32 name);
static u8 *place_map(int arena, Place p, u32 size);
static void place_close(int arena);
static u32 class_size(u32 c) { return (4 + (c & 3)) << (c >> 2); }

// Where memory is short the classes above leave too many holes, more than half after a few courses,
// as a hole only takes its own class. There each buffer has a list of its holes in order instead, those
// side by side are one, and a place of any size goes into the first that has room. kind: RANGED + size / 16.
typedef struct Hole { struct Hole *next; u32 at, size; } Hole;
static struct { Hole *first; u32 most, live; int arena; bool is; } holed[1024];   // most: no hole is bigger
static struct { Free *first, *last; } leaving;  // freed, but a frame in flight may still use them
enum { RANGED = 1 << 20 };
static void hole_add(u32 n, u32 at, u32 size) {
    Hole **to = &holed[n].first, *before = NULL, *h;
    while (*to && (*to)->at < at) { before = *to; to = &before->next; }
    if (before && before->at + before->size == at) { h = before; h->size += size; }
    else { h = malloc(sizeof *h); *h = (Hole){*to, at, size}; *to = h; }
    if (h->next && h->at + h->size == h->next->at) { Hole *was = h->next; h->size += was->size; h->next = was->next; free(was); }
    if (h->size > holed[n].most) holed[n].most = h->size;
}
static void holes_settle(void) {
    for (Free *f; (f = leaving.first) && frame - f->since > 4;) {
        const u32 size = (f->p.kind - RANGED) * 16; hole_add(f->p.buffer, f->p.offset, size); holed[f->p.buffer].live -= size;
        if (!(leaving.first = f->next)) leaving.last = NULL;
        free(f);
    }
}
static Place hole_take(int arena, u32 size) {
    holes_settle();
    for (u32 n = 1; n < 1024; n++) if (holed[n].is && holed[n].arena == arena && holed[n].most >= size) {
        u32 most = 0;
        for (Hole **at = &holed[n].first, *h; (h = *at); at = &h->next) {
            if (h->size < size) { most = at_least(h->size, most); continue; }
            const Place p = {n, h->at, RANGED + size / 16};
            h->at += size; h->size -= size; holed[n].live += size;
            if (!h->size) { *at = h->next; free(h); }
            return p;
        }
        holed[n].most = most;
    }
    const u32 n = chunk_make(arena, CHUNK);
    holed[n].is = true; holed[n].arena = arena; holed[n].live = holed[n].most = 0; hole_add(n, 0, CHUNK);
    return hole_take(arena, size);
}
static void *place_open(int arena, u32 size, Place *p) {
    if (pager_on && size <= CHUNK / 2) { *p = hole_take(arena, at_least((size + 15) & ~15u, 16)); return place_map(arena, *p, size); }
    u32 c = 0;
    while (class_size(c) < size || class_size(c) & 15) c++;
    Free *f = arenas[arena].first[c];
    if (f && frame - f->since > 4) {
        *p = f->p;
        if (!(arenas[arena].first[c] = f->next)) arenas[arena].last[c] = NULL;
        free(f);
    } else if (class_size(c) > CHUNK / 2) *p = (Place){chunk_make(arena, class_size(c)), 0, c};   // its own buffer
    else {
        if (!arenas[arena].buffer || arenas[arena].used + class_size(c) > CHUNK) { arenas[arena].buffer = chunk_make(arena, CHUNK); arenas[arena].used = 0; }
        *p = (Place){arenas[arena].buffer, arenas[arena].used, c};
        arenas[arena].used += class_size(c);
    }
    chunk_live[p->buffer & 1023]++;
    return place_map(arena, *p, size);
}
static void place_free(int arena, Place p) {
    if (!p.buffer) return;
    if (p.kind >= RANGED) {
        Free *f = malloc(sizeof *f); *f = (Free){NULL, p, frame};
        if (leaving.last) leaving.last->next = f; else leaving.first = f;
        leaving.last = f; return;
    }
    chunk_live[p.buffer & 1023]--;
    Free *f = malloc(sizeof *f), **last = &arenas[arena].last[p.kind];
    *f = (Free){NULL, p, frame};
    if (*last) (*last)->next = f; else arenas[arena].first[p.kind] = f;
    *last = f;
}

// Where memory is short: buffers nothing is in any more go back, once no frame uses them.
static void places_trim(void) {
    holes_settle();
    for (u32 n = 1; n < 1024; n++) if (holed[n].is && !holed[n].live) { free(holed[n].first); holed[n].first = NULL; holed[n].is = false; chunk_free(n); }
    static bool goes[1024]; bool any = false;
    memset(goes, 0, sizeof goes);
    for (int a = 0; a < 2; a++) for (u32 c = 0; c < 128; c++) for (const Free *f = arenas[a].first[c]; f; f = f->next) if (!chunk_live[f->p.buffer] && f->p.buffer != arenas[a].buffer) any = goes[f->p.buffer] = true;
    if (!any) return;
    for (int a = 0; a < 2; a++) for (u32 c = 0; c < 128; c++) for (const Free *f = arenas[a].first[c]; f; f = f->next) if (frame - f->since <= 4) goes[f->p.buffer] = false;
    for (int a = 0; a < 2; a++) for (u32 c = 0; c < 128; c++) {
        Free **at = &arenas[a].first[c]; arenas[a].last[c] = NULL;
        for (Free *f; (f = *at);) if (goes[f->p.buffer]) { *at = f->next; free(f); } else { arenas[a].last[c] = f; at = &f->next; }
    }
    for (u32 n = 1; n < 1024; n++) if (goes[n]) chunk_free(n);
}

// A guest vertex buffer in our byte order, one copy for each way to swap it.
typedef struct Vertices { struct Vertices *next; u32 at, size, swap; Place place; u64_t content; u32 checked, used, loaded, loads, looks; } LINE Vertices;   // loaded: frame of the last time, of so many; looks: how often its content was looked at
static Vertices vertices[4096];                 // the first of each list; free while it has no loads
// need: how far this draw reads. Effects get 180 KB each, rewritten for every
// picture, and use the first few hundred bytes: of what keeps changing, or being
// said to, only the start is looked at and copied, as an entry of its own.
static Vertices *vertices_get(u32 at, u32 size, u32 swap, u64_t need) {
    Vertices *head = &vertices[mixed(at, size) >> 20], *v;
    for (v = head; v; v = v->next) if (v->at == at && v->size == size && v->swap == swap && v->loads) break;
    if (v && v->used == frame) return v;
    u32 clock = __atomic_load_n(&write_clock, __ATOMIC_ACQUIRE);
    if (v && !written_since(at, size, v->checked)) { v->checked = clock; v->used = frame; return v; }
    if (v && v->looks > 2 && steady) { u32 part = 256; while (part < need && part < size) part *= 2; if (part <= size / 2) return vertices_get(at, part, swap, size); }
    u64_t h = hash(m + at, size, 3);
    if (v) v->looks++;
    if (v && v->content == h) { v->checked = clock; v->used = frame; return v; }
    if (!v) {
        v = head;
        if (head->loads) { v = lines(sizeof *v); v->next = head->next; head->next = v; }
        v->at = at; v->size = size; v->swap = swap;
    }
    v->content = h; v->checked = clock; v->used = v->loaded = frame; v->loads++;
    place_free(0, v->place);
    u8 *t = place_open(0, (size + 3) & ~3u, &v->place);
    if (t) { if (swap == 2) swap32((u32 *)t, (const u32 *)(m + at), size / 4); else if (swap == 1) swap16((uint16_t *)t, (const uint16_t *)(m + at), size / 2); else memcpy(t, m + at, size); }
    place_close(0);
    count.buffers++;
    return v;
}

// Index buffers in our order, with quads as triangles, kept like vertices.
typedef struct Indices { struct Indices *next; u32 at, n, type; uint16_t gl; bool quads, simple; u32 used, loads, low, high, out; Place place; struct Packed *packed; u32 checked; u64_t content; struct Scenery *scenery; } LINE Indices;   // simple: looked at for fewer triangles
static Indices indices[4096];
struct Packed;                                 // a renderer's own, see there
static void packed_free(struct Packed *p);
struct Scenery;
static void scenery_free(struct Scenery *s);
// The GPU's memory is slow to read back, so the list made last is also kept here.
static struct { const Indices *of; void *p; u32 room; } built;
static void *built_open(u32 size) { if (size > built.room) { free(built.p); built.p = malloc(built.room = size); } return built.p; }
static Indices *indices_get(u32 mode, u32 n, u32 type, u32 at) {
    built.of = NULL;                           // only for the draw that made it: later it may be freed
    bool quads = mode == 0x13, plain = type == ~0u, wide = plain || type == 1 || type == 9, swap = type >= 4;
    Indices *head = &indices[mixed(at, n) >> 20], *i;
    for (i = head; i; i = i->next) if (i->at == at && i->n == n && i->type == type && i->quads == quads && i->loads) break;
    if (i && (plain || i->used == frame)) { i->used = frame; return i; }
    u32 clock = __atomic_load_n(&write_clock, __ATOMIC_ACQUIRE), size = plain ? 0 : n * (wide ? 4 : 2);
    if (i && !written_since(at, size, i->checked)) { i->checked = clock; i->used = frame; return i; }
    u64_t h = hash(m + at, size, 9);
    if (i && i->content == h) { i->checked = clock; i->used = frame; return i; }
    if (!i) {
        i = head;
        if (head->loads) { i = lines(sizeof *i); i->next = head->next; head->next = i; }
        i->at = at; i->n = n; i->type = type; i->quads = quads; i->gl = wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
    }
    if (i->packed) { packed_free(i->packed); i->packed = NULL; }
    if (i->scenery) { scenery_free(i->scenery); i->scenery = NULL; }
    i->checked = clock; i->used = frame; i->content = h; i->loads++; i->simple = false; i->out = quads ? n / 4 * 6 : n;
    size = at_least(i->out, 1) * (wide ? 4 : 2);
    place_free(1, i->place);
    void *to = place_open(1, size, &i->place), *p = built_open(size);
    if (!to) { i->out = 0; return i; }
    const u32 *w = (const u32 *)(m + at); const uint16_t *s = (const uint16_t *)(m + at);
    static const u8 corner[] = {0, 1, 2, 0, 2, 3};
    u32 low = ~0u, high = 0;
    for (u32 k = 0; k < i->out; k++) {
        u32 from = quads ? k / 6 * 4 + corner[k % 6] : k;
        u32 v = plain ? from : wide ? swap ? __builtin_bswap32(w[from]) : w[from] : swap ? __builtin_bswap16(s[from]) : s[from];
        if (wide) ((u32 *)p)[k] = v; else ((uint16_t *)p)[k] = (uint16_t)v;
        if (v < low) low = v;
        if (v > high) high = v;
    }
    memcpy(to, p, size); built.of = i;
    i->low = low < high ? low : high; i->high = high;
    place_close(1);
    count.buffers++;
    return i;
}
// The same for vertices and indices.
static void buffers_trim(u32 most) {
    for (int k = 0; k < 4096; k++) for (Vertices *head = &vertices[k], *v = head, *before = NULL, *next; v; v = next) {
        next = v->next;
        if (!v->loads || frame - v->used <= most) { before = v; continue; }
        place_free(0, v->place);
        if (v == head) { *head = (Vertices){.next = next}; before = head; } else { before->next = next; free(v); }
    }
    for (int k = 0; k < 4096; k++) for (Indices *head = &indices[k], *i = head, *before = NULL, *next; i; i = next) {
        next = i->next;
        if (!i->loads || frame - i->used <= most) { before = i; continue; }
        place_free(1, i->place); if (i->packed) packed_free(i->packed); if (i->scenery) scenery_free(i->scenery);
        if (i == head) { *head = (Indices){.next = next}; before = head; } else { before->next = next; free(i); }
    }
    if (pager_on) places_trim();
}

// --- drawing ---

static Image *screen;                          // the last picture for the TV
// What changed since the last draw.
enum { PROGRAM = 1, TARGETS = 2, VIEW = 4, DEPTH = 8, POLYGON = 16, BLEND = 32, VERTICES = 64, OURS = 128, ALL = 255 };
static u32 changed = ALL, units_changed[2] = {0xffff, 0xffff}, blocks_changed[2] = {0xffff, 0xffff};
static bool dims_changed;                      // a texture's kind, which its shader is made for

typedef struct { const Image *image; u32 level, layer; } Target;
// The targets the pixel shader writes; false if there's nothing to draw to.
static struct { float k, ky; u32 width, height; bool good, spare; u32 writes; Target t[9]; Image *into[9]; u32 level[9]; u32 watched[10], n; } view;   // watched: whose reading makes another pass, by address in guest order
static bool pass_open(void);                    // whether there is a pass the next draw could stay in
static void pass_set(const Target t[9]);        // what the next draw draws to
static void shot_copy(const Image *d, bool make); // the depth buffer into shot
// Flares and soft particles read the depth buffer they are tested against. The
// GPU would have to finish the pass for each, so they read a copy of it.
static void shot_take(const Image *d) {
    static struct Size sizes[STEPS];
    if (d->sizes && shot.i.step != d->step) {
        sizes[shot.i.step] = (struct Size){shot.i.name, shot.i.width, shot.i.height};
        const struct Size *n = &sizes[d->step]; shot.i.name = n->name; shot.i.width = n->width; shot.i.height = n->height; epoch++;
    }
    bool make = shot.i.width != d->width || shot.i.height != d->height || shot.i.internal != d->internal;
    if (make) { Name old = shot.i.name; shot.i = *d; shot.i.name = old; shot.i.drop = 0; shot.i.select = ~0u; epoch++; }
    shot.i.step = d->step;
    if (make && d->sizes) for (u32 n = 0; n < STEPS; n++) if (n != d->step && !sizes[n].width) {   // now, not in the middle of a race
        Image i = *d; i.width = d->sizes[n].width; i.height = d->sizes[n].height; image_create(&i, 1); sizes[n] = (struct Size){i.name, i.width, i.height};
    }
    shot.i.s = d->s; shot.of = d; shot.version = d->version;
    shot_copy(d, make);
}
static bool reads(const Program *p, const Image *image) {
    for (int stage = 0; stage < 2; stage++)
        for (u32 left = (stage ? &p->pixel : &p->vertex)->textures; left; left &= left - 1)
            if (be(S.textures[stage][__builtin_ctz(left)].w + 9) == image->s.image) return true;
    return false;
}
// The shadows as the scene shows them, made from its depth and the shadow maps by one draw over all of it. They
// are drawn at half the scene's size: 1.6 ms less on the RG DS. HALF_SHADOWS=0 for all of it.
static bool shadow_picture(const Program *p) {
    static int on = -1; if (on < 0) on = !getenv("HALF_SHADOWS") || setting_on("HALF_SHADOWS");
    if (!on || (p->pixel.targets & 255) != 1 || !S.has_color[0] || be(S.color[0] + 1) != 1280 || be(S.color[0] + 2) != 720 || S.depth_control & 6) return false;
    for (u32 left = p->pixel.textures; left; left &= left - 1) {
        const u32 *w = S.textures[1][__builtin_ctz(left)].w;   // a shadow map: square, a slice for near and one for far
        if (be(w) == 5 && be(w + 3) == 2 && be(w + 1) == be(w + 2) && be(w + 1) >= 1024) return true;
    }
    return false;
}
static bool depth_written(void) { return (S.depth_control & 6) == 6 || S.depth_control & 1; }
static bool reads_watched(const Program *p) {
    for (int stage = 0; stage < 2; stage++)
        for (u32 left = (stage ? &p->pixel : &p->vertex)->textures; left; left &= left - 1) {
            const u32 at = S.textures[stage][__builtin_ctz(left)].w[9];
            for (u32 i = 0; i < view.n; i++) if (view.watched[i] == at) return true;
        }
    return false;
}
static bool spots = true;                      // setting: light spots of karts, sparks and headlights
// At half the scene's size, without its depth: they fade out with the distance from it all the same. 2.2 ms less in a
// picture with 28 of them on the RG DS. HALF_SPOTS=0 for all of it.
static bool spot_picture(void) {
    static int on = -1; if (on < 0) on = !getenv("HALF_SPOTS") || setting_on("HALF_SPOTS");
    const u32 *c = S.color[0]; return on && S.has_color[0] && S.masks & 0xff && be(c) == 5 && be(c + 1) == 1280 && be(c + 2) == 720 && be(c + 3) == 2 && (be(c + 5) & 63) == 0x16;
}
// Draws of the depth pass write normals to the second target alone. Only the light spots read those.
static bool normals_only(const Program *p) { return p->pixel.targets & 2 && S.has_color[1] && S.masks & 0xf0 && !(p->pixel.targets & 1 && S.has_color[0] && S.masks & 15) && S.has_depth && S.depth_control & 4; }
// Attaches what the next draw writes. Every other set of attachments is another
// pass to the GPU, so what a pass has attached already stays, with its writes
// masked off, while draws of the same pass leave it out.
static void targets_bind(const Program *p) {
    Target t[9] = {{0}};
    u32 width = ~0u, height = ~0u, writes = 0;
    float k = 1, ky = 1; const bool spot = spot_picture(), half = spot || shadow_picture(p);
    if (stepping && screen && be(S.color[0] + 1) == 1280 && be(S.color[0] + 9) != screen->s.image && reads(p, screen)) full_until = frame + 60;
    for (u32 i = 0; i < 8; i++) {
        if (!(p->pixel.targets >> i & 1) || !S.has_color[i] || !(S.masks >> (i * 4) & 15)) continue;
        if (!spots && i == 1 && normals_only(p)) continue;
        Surface s; surface_read(&s, S.color[i]);
        if (!s.image) continue;
        if (half) { Image *old = image_find(&s, true); if (old && !old->halved) image_free(old); }
        halve = half; Image *image = target_get(&s, true); halve = false;
        t[i] = (Target){image, be(S.color[i] + 29), be(S.color[i] + 30)};
        writes |= 1u << i;
        if (image->internal == GL_RGBA32UI) { image->back |= 1u << t[i].level; blocks_due = true; }
        k = (float)image->width / (float)s.width; ky = (float)image->height / (float)s.height;
        u32 w = at_least(image->width >> t[i].level, 1), h = at_least(image->height >> t[i].level, 1);
        if (w < width) width = w;
        if (h < height) height = h;
    }
    Surface s; surface_read(&s, S.depth);
    if (S.has_depth && s.image && S.depth_control & 3 && !spot) {
        Image *image = target_get(&s, true);
        if (width == ~0u || (image->width >= width && image->height >= height)) {
            t[8] = (Target){image, 0, be(S.depth + 30)};
            if (width == ~0u) { k = (float)image->width / (float)s.width; ky = (float)image->height / (float)s.height; width = image->width; height = image->height; }
        } else if (image->sizes) full_until = frame + 60;   // the scene's depth, for something at full size
    }
    bool shared = false, other = !pass_open() || width != view.width || height != view.height || k != view.k;
    for (int i = 0; i < 9; i++) if (t[i].image && view.t[i].image) { if (memcmp(&t[i], &view.t[i], sizeof t[i])) other = true; else shared = true; }
    view.spare = false;
    const Image *d = shared && !other && view.t[8].image && view.t[8].image->target == GL_TEXTURE_2D ? view.t[8].image : NULL;
    bool copied = d && ((shot.on && shot.of == d) || reads(p, d));
    if (copied && reads(p, d)) {
        const bool direct = can_look && !depth_written();
        if (direct != shot.direct) { shot.direct = direct; epoch++; }
        if (!direct && (shot.of != d || shot.version != d->version)) shot_take(d);
        else if (shot.of != d) { shot.of = d; shot.version = d->version - 1; }
    }
    if (shot.on != copied) { shot.on = copied; epoch++; }
    if (shared && !other) for (int i = 0; i < 9; i++) if (!t[i].image && view.t[i].image && ((i == 8 && copied) || !reads(p, view.t[i].image))) { t[i] = view.t[i]; view.spare = true; }
    if (writes != view.writes) changed |= BLEND;
    view.writes = writes; view.k = k; view.ky = ky; view.width = width; view.height = height;
    memcpy(view.t, t, sizeof t);
    for (int i = 0; i < 9; i++) { view.into[i] = i == 8 || writes >> i & 1 ? (Image *)t[i].image : NULL; view.level[i] = t[i].level; }
    // The depth, what is only attached, and for the steps the TV's picture.
    view.n = 0;
    for (int i = 0; i < 9; i++) if (t[i].image && (i == 8 || !(writes >> i & 1))) view.watched[view.n++] = be(&t[i].image->s.image);
    if (stepping && screen) view.watched[view.n++] = be(&screen->s.image);
    view.good = width != ~0u;
    if (view.good) pass_set(t);
}

// Filters of reflections and the like run every frame but often on the same
// input. What a draw without blending or depth would put there, if it is there
// already: the hash of all that goes into it. 0: it has to be drawn.
static u64_t draw_signature(const Combination *k, u32 mode, u32 n, u32 type, u32 from, u32 base) {
    const Program *p = k->program;
    if (n > 6 || type == ~0u || S.depth_control & 3 || S.color_control >> 8 & 255) return 0;
    const u32 words[] = {mode, n, type, base, S.masks, S.polygon & 7, S.alpha_control};
    u64_t h = hash(words, sizeof words, p->key);
    h = hash(m + from, n * (type == 1 || type == 9 ? 4 : 2), h);
    h = hash(S.viewport, sizeof S.viewport, h); h = hash(S.scissor, sizeof S.scissor, h); h = hash(&S.alpha, 4, h);
    for (u32 i = 0; i < 8; i++) if (p->pixel.targets >> i & 1 && S.has_color[i]) h = hash(S.color[i] + 29, 8, h);
    for (u32 i = 0; i < k->layout.n; i++) {
        const Buffer *b = &S.attributes[k->layout.a[i].buffer];
        if (b->size > 1024) return 0;
        h = hash(m + b->at, b->size, h);
    }
    for (int stage = 0; stage < 2; stage++) {
        const Shader *s = stage ? &p->pixel : &p->vertex;
        for (u32 left = s->blocks; left; left &= left - 1) {
            int i = __builtin_ctz(left);
            const Buffer *b = &S.blocks[stage][i];
            u32 size = s->block_size[i] * 16;
            if (b->at) h = hash(m + b->at, size < b->size ? size : b->size, h);
        }
        if (s->constants) h = hash(S.constants[stage], s->constants * 16, h);
        for (u32 left = s->textures; left; left &= left - 1) {
            int i = __builtin_ctz(left);
            Surface t; surface_read(&t, S.textures[stage][i].w);
            if (!S.has_texture[stage][i] || !t.image) return 0;
            const Image *image = texture_get(&t);
            const u64_t source[] = {(u64_t)(uintptr_t)image, image->version, image->content};
            h = hash(source, sizeof source, h); h = hash(S.textures[stage][i].w + 29, 20, h); h = hash(S.samplers[stage][s->sampler[i] & 15], 12, h);
        }
    }
    return h ? h : 1;
}
// Every kart has two tiny pictures of the light around it, drawn anew each frame:
// 48 passes. LIGHTS_EVERY=n draws each only every n-th frame, for weak devices.
// Menus draw theirs just once, so the first of a row is never left out.
static u32 lights_every = 1;
static bool light_waits(const Program *p) {
    if (lights_every <= 1 || (p->pixel.targets != 1 && p->pixel.targets != 0x3f) || !S.has_color[0]) return false;   // one side, or a cube at once
    Surface s; surface_read(&s, S.color[0]);
    if (s.width > 32 || s.height > 32 || !s.image) return false;
    Image *image = image_find(&s, true);
    u32 level = be(S.color[0] + 29);
    if (!image || !image->drawn) return false;
    if (image->asked + 1 < frame) image->since = frame;
    image->asked = frame;
    if (image->since == frame || level >= 14 || !image->made[level] || !((frame + image->number) % lights_every)) return false;
    image->checked = write_clock;              // see already_drawn
    return true;
}
// Whether every color target holds the result of exactly this draw.
static bool already_drawn(const Program *p, u64_t signature) {
    bool any = false;
    for (u32 i = 0; i < 8; i++) {
        if (!(p->pixel.targets >> i & 1) || !S.has_color[i] || !(S.masks >> (i * 4) & 15)) continue;
        Surface s; surface_read(&s, S.color[i]);
        const Image *image = s.image ? image_find(&s, true) : NULL;
        u32 level = be(S.color[i] + 29);
        if (!image || !image->drawn || level >= 14 || image->made[level] != signature) return false;
        any = true;
    }
    // As good as drawn now: what the game wrote there before, as when it clears the light's for the next character, doesn't count.
    for (u32 i = 0; i < 8; i++) if (p->pixel.targets >> i & 1 && S.has_color[i] && S.masks >> (i * 4) & 15) { Surface s; surface_read(&s, S.color[i]); if (s.image) image_find(&s, true)->checked = write_clock; }
    return any;
}

// BOTTOM=<n>: the GamePad's picture is drawn all the same, every nth time, for the lower of two screens.
static u32 bottom_every; static Image *bottom; static bool bottom_drew, bottom_fresh, bottom_tv, bottom_menu;   // tv: it was drawn over the TV's picture, as the menus do
static u32 gamepad;                            // the target shown on the GamePad, which we leave out
static void draw_now(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances);
static int scenery_draw(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances);   // how many parts it drew; -1: draw it as it is
static bool draw_join(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances);   // whether it could be added to the draws before it, which wait
static void joined_draw(void);                 // draws those that wait
// The game's shape these draws are (things.h), and how many of them the first pass left out.
static Shape *shape; static u32 shape_word, shape_draws, shape_left, shape_nothing;
static void shape_set(u32 w) {
    if (shape && shape_draws) {
        const u32 kind = (shape_word >> 16 & 255) + 1;
        if (shape_left + shape_nothing == shape_draws) { __atomic_store_n(&shape->left_marks, shape_left, __ATOMIC_RELAXED); __atomic_store_n(&shape->left_until, __atomic_load_n(&shapes_now, __ATOMIC_RELAXED) + 60 + (u32)(shape->key >> 12) % 30, __ATOMIC_RELAXED); __atomic_store_n(&shape->left, kind, __ATOMIC_RELEASE); }
        else if (shape->left == kind) __atomic_store_n(&shape->left, 0, __ATOMIC_RELAXED);
    }
    shape = w & 0xffff ? &shapes[(w & 0xffff) - 1] : NULL; shape_word = w; shape_draws = shape_left = shape_nothing = 0;
    if (w & SHAPE_LEFT) { shape->left_at = pictures; shape = NULL; }
}
// The model file an address is in, by looking back for its header; what was found is kept.
static const char *model_of(u32 at) {
    static struct { u32 at, size; char name[32]; } known[512]; static u32 many;
    static u32 looked[1 << 18];   // by 4 KiB page of the game's first GiB
    for (u32 i = 0; i < many; i++) if (at - known[i].at < known[i].size) {
        if (guest(known[i].at) == 0x46524553) return known[i].name;
        known[i] = known[--many]; i--;
    }
    u32 page = (at - 0x10000000) >> 12;
    if (page >= 1 << 18 || (looked[page] && frame - looked[page] < 300)) return "";
    looked[page] = frame;
    const char *name = "";
    if (many == 512) many = 0;
    for (u32 h = at & ~255u, k = 0; k < 24576 && h > 0x10000000; k++, h -= 256) if (guest(h) == 0x46524553) {   // "FRES"
        if (at - h < guest(h + 12)) { known[many].at = h; known[many].size = guest(h + 12); snprintf(known[many].name, 32, "%s", (const char *)m + h + 0x14 + guest(h + 0x14)); name = known[many++].name; }
        break;
    }
    return name;
}
extern bool background; bool only_background(const char *name);   // native.c
static u32 shadows = 2, glow_every = 1; static bool glow = true;       // settings
static void target_clear(Image *i, u32 level, u32 layer, const float *rgba, float z, u32 stencil, u32 what);   // what: 1 depth, 2 stencil
static void draw(u32 mode, u32 n, u32 type, u32 from, u32 base, u32 instances) {
    count.draws++; shape_draws++;
    soon(&indices[mixed(from, n) >> 20]);
    const bool pad = gamepad && be(S.color[0] + 9) == gamepad, pad_out = pad && (!bottom_every || pictures % bottom_every); bottom_drew |= pad && !pad_out;
    if (!S.rasterize || S.stream_out || pad_out || !((mode >= 1 && mode <= 6) || (mode >= 0x12 && mode <= 0x14)) || !n) { count.skipped++; return; }
    static Combination *k; static const Program *current;
    if (changed & PROGRAM || !k || k->used != frame || (steady ? dims_changed : (units_changed[0] & k->textures[0]) | (units_changed[1] & k->textures[1]))) { Combination *was = k; dims_changed = false; leave_out = can_wait && (n == 4 || n > 6) && (!S.has_color[0] || be(S.color[0] + 1) >= 1280); k = combination_get(); leave_out = false; if (k != was) changed |= VERTICES; }
    if (!k) { count.skipped++; return; }
    const Program *p = k->program;
    if (pad) for (u32 left = p->pixel.textures; left; left &= left - 1) { const u32 *w = S.textures[1][__builtin_ctz(left)].w; bottom_tv |= be(w + 1) == 1280 && be(w + 2) == 720; }
    u64_t signature = draw_signature(k, mode, n, type, from, base);
    if (signature && (already_drawn(p, signature) || light_waits(p))) { count.reused++; return; }
    if (!(changed & TARGETS) && (p != current || units_changed[0] | units_changed[1]) && reads_watched(p)) changed |= TARGETS;
    if (shot.on && shot.direct && depth_written()) changed |= TARGETS;
    if (p != current) { if (!current || current->pixel.targets != p->pixel.targets) changed |= TARGETS; blocks_changed[0] = blocks_changed[1] = 0x1ffff; current = p; }
    if (changed & TARGETS) { float was = view.k, wy = view.ky; u32 w = view.width, h = view.height; targets_bind(p); changed |= view.k != was || view.ky != wy ? VIEW | OURS : w != view.width || h != view.height ? VIEW : 0; }
    if (!view.good) { changed &= ~PROGRAM; count.skipped++; return; }
    static u32 last_frame;
    if (last_frame != frame) { last_frame = frame; blocks_changed[0] = blocks_changed[1] = 0x1ffff; changed |= OURS | VERTICES; }
    if (!background && only_background(model_of(from))) return;
    // The game draws most things twice: depth and normals first, then only what is at that very
    // depth. Small things are left out of the first; they write their depth in the second.
    static int few = -1; if (few < 0) few = getenv("PRE") ? atoi(getenv("PRE")) : 3000;
    const u32 depth = S.depth_control;
    if (!(view.writes & 255) && !(depth & 5)) { shape_nothing++; count.skipped++; return; }   // no color, depth or stencil written
    const bool first_missing = shape && shape->left_at == pictures;   // not recorded: whatever its size now, a kart that came closer is a bigger model
    if (((int)n < few || first_missing) && view.width > 400) {
        static u64_t skipped[512]; static u32 many, of;
        const u64_t key = (u64_t)from << 32 ^ (u64_t)n << 20 ^ base ^ (u64_t)S.attributes[0].at << 8;
        if (of != pictures) { of = pictures; many = 0; }
        if ((view.writes & 255) == 2 || (!spots && !(view.writes & 255) && normals_only(p))) {
            if ((int)n < few && many < 512 && !p->pixel.discards && !(S.alpha_control & 8) && strcmp(model_of(from), "course_model")) { skipped[many++] = key; shape_left++; return; }
        } else if ((view.writes & 255) == 1 && (depth & 0x77) == 0x22) for (u32 i = 0; i < many || first_missing; i++) if (first_missing || skipped[i] == key) {
            S.depth_control = (depth & ~0x77u) | 0x36; changed |= DEPTH; break;
        }
    }
    // The shadow maps: one near the camera, one for the distance. What isn't drawn into them casts no shadow.
    if (shadows < 2 && !(view.writes & 255) && view.t[8].image && view.t[8].image->s.width == view.t[8].image->s.height && view.t[8].layer >= shadows) return;
    // Light spots of karts, sparks and headlights: volumes that add to a picture of two slices, the size of the scene.
    if (!spots && view.writes & 3 && view.width > 320 && view.t[0].image && view.t[0].image->layers == 2 && (view.t[0].image->s.format & 63) == 0x16) return;
    // The glow around bright things: small pictures of the scene, blurred. Black ones add nothing.
    if (!glow && (view.writes & 255) == 1 && view.t[0].image && view.t[0].image->s.width <= 320 && view.t[0].image->s.width > 32 && (view.t[0].image->s.format & 63) == 0x16) {
        Image *t = (Image *)view.t[0].image; const u32 level = view.t[0].level; static const float black[4];
        if (level < 14 && t->made[level] != 1) { target_clear(t, level, view.t[0].layer, black, 0, 0, 0); changed |= TARGETS; t->version = ++now; t->made[level] = 1; }
        return;
    }
    // GLOW_EVERY=2 leaves its whole chain as it was in every other picture, right after one that drew it.
    if (glow_every > 1 && (view.writes & 255) == 1 && view.t[0].image && view.t[0].image->s.width <= 320 && view.t[0].image->s.width > 32 && view.t[0].image->s.width != view.t[0].image->s.height && (view.t[0].image->s.format & 63) == 0x16) {
        static u32 decided, drew; static bool rests;
        if (decided != pictures) { decided = pictures; rests = drew && pictures - drew < glow_every; if (!rests) drew = pictures; }
        if (rests && view.t[0].image->drawn) { count.reused++; return; }   // all of it: some steps start anew what later ones add to
    }
    { static int note = -1; if (note < 0) note = getenv("TEXLOG") != NULL;   // TEST
      if (note && view.t[0].image && (view.t[0].image->s.format & 63) == 0x1e) { static u64_t seen[64]; static u32 many, times; times++; u32 k = 0; while (k < many && seen[k] != p->key) k++;
          if (k == many && many < 64) { seen[many++] = p->key; fprintf(stderr, "INTO %08x %ux%u by %016llx picture %u n %u\n", view.t[0].image->s.image, view.width, view.height, (unsigned long long)p->key, pictures, n); }
          if (!(times % 200)) fprintf(stderr, "INTO times %u picture %u\n", times, pictures); } }
    if (!(view.writes & 255) && view.t[8].image) {
        const Image *d = view.t[8].image; static u32 seen[16], many;
        u32 id = d->s.width << 16 | d->s.height, i = 0; while (i < many && seen[i] != id) i++;
        if (i == many && many < 16) { seen[many++] = id; fprintf(stderr, "depth only: %ux%u, %u slices, drawn at %ux%u\n", d->s.width, d->s.height, d->layers, d->width, d->height); }
    }
    { static int every = -1; static const char *skip; if (every < 0) { every = getenv("COST") ? atoi(getenv("COST")) : 0; skip = getenv("SKIP"); }   // TEST
      static u32 f = ~0u; static bool on; if (every && f != frame) { f = frame; on = frame % (u32)every == 0; }
      if ((every && on) || skip) {
          const char *name = model_of(from);
          if (skip && *name && strstr(skip, name)) return;
          if (every && on) fprintf(stderr, "COST %u %016llx %u %u %u %ux%u %u %s\n", frame, (unsigned long long)p->key, n, at_least(instances, 1), mode, view.width, view.height, view.writes & 255, *name ? name : "-");
      } }
    const Indices *i = indices_get(mode, n, type, from);
    const bool joined = !signature && draw_join(k, i, mode, base, at_least(instances, 1));   // then what changed since the first of them stays so
    int parts = joined ? 1 : scenery_draw(k, i, mode, base, at_least(instances, 1));
    if (!parts) { S.depth_control = depth; return; }   // out of view: what changed still has to reach the GPU
    if (parts < 0) draw_now(k, i, mode, base, at_least(instances, 1));
    if (!joined) changed = 0;
    if (S.depth_control != depth) { S.depth_control = depth; changed |= DEPTH; }
    for (int t = 0; t < 9; t++) if (view.into[t] && (t < 8 || S.depth_control & 4)) { view.into[t]->version = ++now; if (view.level[t] < 14) view.into[t]->made[view.level[t]] = signature; }
}

static void gpu_trim(void);                     // now and then, after the images and buffers
static void written(Image *i) { i->version = ++now; memset(i->made, 0, sizeof i->made); }
static void clear(const u32 *color, const float *rgba, const u32 *depth, float z, u32 stencil, u32 what) {
    Surface s;
    if (color) { surface_read(&s, color); Image *t = target_get(&s, false); written(t); target_clear(t, be(color + 29), be(color + 30), rgba, 0, 0, 0); }
    if (depth && what & 3) { surface_read(&s, depth); Image *t = target_get(&s, false); written(t); target_clear(t, 0, be(depth + 30), NULL, z, stencil, what); }
}
static void copy(const u32 *w) {
    Surface from, to;
    surface_read(&from, w); surface_read(&to, w + 31);
    Image *a = image_find(&from, false);
    if (!a) a = texture_get(&from);
    Image *b = target_get(&to, false);
    written(b);
    image_copy(a, be(w + 29), be(w + 30), b, be(w + 60), be(w + 61));
}

static void picture_draw(u32 width, u32 height, const u32 *bc1) {   // a movie's, onto the first color buffer
    static Image movie; static u8 *pixels;
    Surface s; surface_read(&s, S.color[0]);
    if (!S.has_color[0] || !s.image) return;
    Image *t = target_get(&s, false); written(t);
    if (!width) { static const float black[4] = {0, 0, 0, 1}; target_clear(t, be(S.color[0] + 29), be(S.color[0] + 30), black, 0, 0, 0); return; }
    if (movie.width != width || movie.height != height) {
        if (movie.width) image_destroy(&movie);
        movie = (Image){.s = s, .layers = 1, .target = GL_TEXTURE_2D, .internal = GL_RGBA8, .width = width, .height = height, .select = ~0u, .first = ~0u, .count = ~0u};
        image_create(&movie, 1); pixels = realloc(pixels, width * height * 4);
    }
    blocks_decode(0x31, (const u8 *)bc1, width, height, pixels);
    image_upload(&movie, 0, 0, width, height, width * height * 4, pixels);
    image_copy(&movie, 0, 0, t, be(S.color[0] + 29), be(S.color[0] + 30));
}

// --- commands ---

static u32 blend_bits(const u32 *w) { return be(w) | be(w + 2) << 5 | be(w + 1) << 8 | be(w + 4) << 16 | be(w + 6) << 21 | be(w + 5) << 24 | (be(w + 3) ? 1u << 29 : 0); }
// memcmp for the few words of a command, without the call.
static inline bool same_words(const u32 *a, const u32 *b, u32 n) {
    for (; n >= 2; a += 2, b += 2, n -= 2) { u64_t x, y; memcpy(&x, a, 8); memcpy(&y, b, 8); if (x != y) return false; }
    return !n || *a == *b;
}
static void constants_set(int stage, const u32 *w) {
    u32 at = be(w) & 0x7fff, n = be(w + 1);
    if (at + n <= 1024 && !same_words(&S.constants[stage][0][0] + at, w + 2, n)) { memcpy(&S.constants[stage][0][0] + at, w + 2, n * 4); blocks_changed[stage] |= 1u << 16; }
}

// Whether the last command of a kind was the last word on what it sets: the
// register forms and the plain ones set the same things.
static bool repeats(u32 op) {
    static u32 owner[8];
    static const u8 thing[OP_COUNT] = {[OP_SetBlendControl] = 1, [OP_SetBlendControlReg] = 1, [OP_SetColorControl] = 2, [OP_SetColorControlReg] = 2, [OP_SetDepthOnlyControl] = 3, [OP_SetDepthStencilControl] = 3,
        [OP_SetDepthStencilControlReg] = 3, [OP_SetStencilMask] = 4, [OP_SetStencilMaskReg] = 4, [OP_SetCullOnlyControl] = 5, [OP_SetPolygonControl] = 5, [OP_SetPolygonControlReg] = 5,
        [OP_SetTargetChannelMasks] = 6, [OP_SetTargetChannelMasksReg] = 6, [OP_SetAlphaTest] = 7, [OP_SetAlphaTestReg] = 7};
    if (!thing[op]) return true;
    bool same = owner[thing[op]] == op;
    owner[thing[op]] = op;
    return same;
}

static void render_command(const u32 *words) {
    const u32 *w = words + 1;
    u32 op = be(words) >> 16, v = be(words) & 0xffff ? be(w) : 0;
    // The game repeats itself a lot: the same words again change nothing.
    static u32 last[OP_COUNT][14];
    static const u8 group[OP_COUNT] = {
        [OP_SetBlendControl] = BLEND,        [OP_SetBlendControlReg] = BLEND,        [OP_SetColorControl] = BLEND,
        [OP_SetColorControlReg] = BLEND,        [OP_SetDepthOnlyControl] = DEPTH | TARGETS,        [OP_SetDepthStencilControl] = DEPTH | TARGETS,
        [OP_SetDepthStencilControlReg] = DEPTH | TARGETS,        [OP_SetStencilMask] = DEPTH,        [OP_SetStencilMaskReg] = DEPTH,
        [OP_SetCullOnlyControl] = POLYGON,        [OP_SetPolygonControl] = POLYGON,        [OP_SetPolygonControlReg] = POLYGON,
        [OP_SetPolygonOffset] = POLYGON,        [OP_SetPolygonOffsetReg] = POLYGON,        [OP_SetTargetChannelMasks] = BLEND | TARGETS,
        [OP_SetTargetChannelMasksReg] = BLEND | TARGETS,        [OP_SetAlphaTest] = PROGRAM | OURS,        [OP_SetAlphaTestReg] = PROGRAM | OURS,
        [OP_SetBlendConstantColor] = BLEND,        [OP_SetViewport] = VIEW,        [OP_SetScissor] = VIEW,

    };
    u32 n = be(words) & 0xffff;
    if (op < OP_COUNT && group[op]) {
        // Blend controls differ by target, so they only count as the same for target 0.
        const bool ours = repeats(op);         // also when the words differ: it notes who set the thing last
        if (ours && n <= 14 && !((op == OP_SetBlendControl || op == OP_SetBlendControlReg) && v) && same_words(last[op], w, n)) return;
        memcpy(last[op], w, (n < 14 ? n : 14) * 4);
        changed |= group[op];
    }
    switch (op) {
    case OP_DrawEx: draw(v, be(w + 1), ~0u, 0, be(w + 2), be(w + 3)); break;
    case OP_DrawIndexedEx: draw(v, be(w + 1), be(w + 2), be(w + 3), be(w + 4), be(w + 5)); break;
    case OP_SetAttribBuffer: if (v < 16) { const Buffer b = {be(w + 3), be(w + 1), be(w + 2)}; if (steady && !memcmp(&S.attributes[v], &b, sizeof b)) break; S.attributes[v] = b; changed |= VERTICES; soon(&vertices[mixed(b.at, b.size) >> 20]); } break;
    case OP_SetVertexUniformBlock: case OP_SetPixelUniformBlock: if (v < 16) { int stage = op == OP_SetPixelUniformBlock; if (steady && S.blocks[stage][v].at == be(w + 2) && S.blocks[stage][v].size == be(w + 1)) break; S.blocks[stage][v] = (Buffer){be(w + 2), be(w + 1), 0}; blocks_changed[stage] |= 1u << v; soon(m + be(w + 2)); } break;
    case OP_SetVertexUniformReg: constants_set(0, w); break;
    case OP_SetPixelUniformReg: constants_set(1, w); break;
    case OP_SetFetchShader: if (S.fetch_shader != v || !steady) { S.fetch_shader = v; changed |= PROGRAM; soon(*combination_slot()); } break;
    case OP_SetVertexShader: if (S.vertex_shader != v || !steady) { S.vertex_shader = v; changed |= PROGRAM; soon(*combination_slot()); } break;
    case OP_SetPixelShader: if (S.pixel_shader != v || !steady) { S.pixel_shader = v; changed |= PROGRAM; soon(m + v + 38 * 4); soon(*combination_slot()); } break;
    case OP_SetVertexTexture: case OP_SetPixelTexture: {
        u32 unit = be(w + TEXTURE); int stage = op == OP_SetPixelTexture;
        if (unit < 16 && (!S.has_texture[stage][unit] || memcmp(S.textures[stage][unit].w, w, TEXTURE * 4))) { const u8 dim = (u8)(key_dim(w) + 1); if (S.dims[stage][unit] != dim) { S.dims[stage][unit] = dim; dims_changed = true; } memcpy(S.textures[stage][unit].w, w, TEXTURE * 4); S.has_texture[stage][unit] = true; units_changed[stage] |= 1u << unit; soon(images[image_slot(be(w + 9))]); }
        break;
    }
    case OP_SetVertexSampler: case OP_SetPixelSampler: if (be(w + 3) < 16) { int stage = op == OP_SetPixelSampler; u32 *to = S.samplers[stage][be(w + 3)]; if (memcmp(to, w, 12)) { memcpy(to, w, 12); units_changed[stage] = 0xffff; } } break;
    case OP_SetColorBuffer: { u32 i = be(w + COLOR_BUFFER); if (i < 8 && (!S.has_color[i] || memcmp(S.color[i], w, COLOR_BUFFER * 4))) { memcpy(S.color[i], w, COLOR_BUFFER * 4); S.has_color[i] = true; changed |= TARGETS; } break; }
    case OP_SetDepthBuffer: if (!S.has_depth || memcmp(S.depth, w, DEPTH_BUFFER * 4)) { memcpy(S.depth, w, DEPTH_BUFFER * 4); S.has_depth = true; changed |= TARGETS; } break;
    case OP_SetBlendControl: if (v < 8) S.blend[v] = blend_bits(w + 1); break;
    case OP_SetBlendControlReg: if (v < 8) S.blend[v] = be(w + 1); break;
    case OP_SetColorControl: S.color_control = v << 16 | be(w + 1) << 8 | (be(w + 3) ? 0 : 1 << 4); break;
    case OP_SetColorControlReg: S.color_control = v; break;
    case OP_SetDepthOnlyControl: S.depth_control = (S.depth_control & ~0x77u & ~1u) | (v ? 2 : 0) | (be(w + 1) ? 4 : 0) | be(w + 2) << 4; break;
    case OP_SetDepthStencilControl:
        S.depth_control = (be(w + 3) ? 1 : 0) | (v ? 2 : 0) | (be(w + 1) ? 4 : 0) | be(w + 2) << 4 | (be(w + 4) ? 1 << 7 : 0) | be(w + 5) << 8 | be(w + 8) << 11 | be(w + 6) << 14 |
                          be(w + 7) << 17 | be(w + 9) << 20 | be(w + 12) << 23 | be(w + 10) << 26 | be(w + 11) << 29; break;
    case OP_SetDepthStencilControlReg: S.depth_control = v; break;
    case OP_SetStencilMask: S.stencil[0] = be(w + 2) | v << 8 | be(w + 1) << 16; S.stencil[1] = be(w + 5) | be(w + 3) << 8 | be(w + 4) << 16; break;
    case OP_SetStencilMaskReg: S.stencil[0] = v; S.stencil[1] = be(w + 1); break;
    case OP_SetCullOnlyControl: S.polygon = (S.polygon & ~7u) | (be(w + 1) ? 1 : 0) | (be(w + 2) ? 2 : 0) | v << 2; break;
    case OP_SetPolygonControl: S.polygon = (be(w + 1) ? 1 : 0) | (be(w + 2) ? 2 : 0) | v << 2 | (be(w + 6) ? 1 << 11 : 0) | (be(w + 7) ? 1 << 12 : 0); break;
    case OP_SetPolygonControlReg: S.polygon = v; break;
    case OP_SetPolygonOffset: S.offset[0] = real(w + 1) * 16; S.offset[1] = real(w); break;
    case OP_SetPolygonOffsetReg: S.offset[0] = real(w); S.offset[1] = real(w + 1); break;
    case OP_SetTargetChannelMasks: S.masks = 0; for (int i = 0; i < 8; i++) S.masks |= (be(w + i) & 15) << (i * 4); break;
    case OP_SetTargetChannelMasksReg: S.masks = v; break;
    case OP_SetAlphaTest: S.alpha_control = (v ? 8 : 0) | (be(w + 1) & 7); S.alpha = real(w + 2); break;
    case OP_SetAlphaTestReg: S.alpha_control = v; S.alpha = real(w + 1); break;
    case OP_SetBlendConstantColor: case OP_SetBlendConstantColorReg: for (int i = 0; i < 4; i++) S.blend_color[i] = real(w + i); break;
    case OP_SetViewport: for (int i = 0; i < 6; i++) S.viewport[i] = real(w + i); break;
    case OP_SetScissor: for (int i = 0; i < 4; i++) S.scissor[i] = be(w + i); break;
    case OP_SetRasterizerClipControl: S.rasterize = v; break;
    case OP_SetStreamOutEnable: S.stream_out = v; break;
    case OP_ClearColor: { float c[4]; for (int i = 0; i < 4; i++) c[i] = real(w + COLOR_BUFFER + i); clear(w, c, NULL, 0, 0, 0); break; }
    case OP_ClearDepthStencilEx: clear(NULL, NULL, w, real(w + DEPTH_BUFFER), be(w + DEPTH_BUFFER + 1), be(w + DEPTH_BUFFER + 2)); break;
    case OP_ClearBuffersEx: {
        const u32 *e = w + COLOR_BUFFER + DEPTH_BUFFER;
        float c[4]; for (int i = 0; i < 4; i++) c[i] = real(e + i);
        clear(w, c, w + COLOR_BUFFER, real(e + 4), be(e + 5), be(e + 6)); break;
    }
    case OP_CopySurface: copy(w); break;
    case OP_Shape: shape_set(v); break;
    case OP_Picture: picture_draw(v, be(w + 1), w + 2); break;
    case OP_CopyColorBufferToScanBuffer: { joined_draw(); Surface s; surface_read(&s, w); if (be(w + COLOR_BUFFER) == 4) { gamepad = s.image; if (bottom_drew) { bottom = image_find(&s, true); bottom_fresh = bottom; bottom_menu = bottom_tv; bottom_drew = bottom_tv = false; } } else if (be(w + COLOR_BUFFER) == 1) { screen = image_find(&s, true); epoch++; pictures++; if (screen) screen->tv = true; frame++; const u32 most = idle_most(); if (most) { images_trim(most); buffers_trim(most); } if (pictures % 300 == 0) gpu_trim(); } break; }
    }
}

static void state_init(u8 *memory, float size) {
    m = memory; scale = size; if (getenv("TALL")) tall = (float)atof(getenv("TALL")); steady = !getenv("NO_STEADY");
    if (getenv("SMALLER")) sscanf(getenv("SMALLER"), "%f,%f", &step_size[1], &step_size[2]);
    // At 640x360 textures over 256 look the same and take a third more memory.
    tex_max = getenv("TEX_MAX") ? (u32)atoi(getenv("TEX_MAX")) : size < 1 ? (u32)(2048 * size) : ~0u; reflections_set();
    if (getenv("LIGHTS_EVERY")) lights_every = at_least((u32)atoi(getenv("LIGHTS_EVERY")), 1);
    defaults();
}
static void render_stats(char *out, size_t size) {
    snprintf(out, size, "%u draws, %u left out, %u programs, %u images, %u loaded, %u vertex buffers, %u textures bound, %u passes reused", count.draws, count.skipped, count.programs, count.textures, count.uploads, count.buffers, count.binds, count.reused);
    memset(&count, 0, sizeof count);
}
