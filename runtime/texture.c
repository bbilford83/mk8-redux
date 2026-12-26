// Undoes the GPU's tiling. Small tiles are 8x8 elements; big ones are 4x2 of
// those, spread over two pipes and four banks.
#include "texture.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

__attribute__((optimize("O3")))                // swaps four words at once
void surface_read(Surface *s, const u32 *words) {
    u32 w[29];
    for (int i = 0; i < 29; i++) w[i] = __builtin_bswap32(words[i]);
    *s = (Surface){.dim = w[0], .width = w[1], .height = w[2], .depth = w[3], .mips = w[4], .format = w[5], .use = w[7], .image = w[9],
                   .mip_image = w[11], .tile = w[12], .swizzle = w[13], .pitch = w[15]};
    memcpy(s->offsets, w + 16, sizeof s->offsets);
}
bool format_blocks(u32 format) { return (format & 63) >= 0x31 && (format & 63) <= 0x35; }
u32 format_bytes(u32 format) {
    static const u8 bytes[64] = {[1] = 1, 1, [5] = 2, 2, 2, 2, [0xa] = 2, 2, 2, [0xd] = 4, 4, 4, 4, 4, [0x16] = 4, [0x19] = 4, 4, 4, 8, 8, 8, 8, 8,
                                 [0x22] = 16, 16, [0x31] = 8, 16, 16, 8, 16};
    return bytes[format & 63];
}

static u32 bit(u32 v, int n) { return v >> n & 1; }
static u32 in_small_tile(u32 x, u32 y, u32 z, u32 bytes, bool depth, bool thick) {
    u32 p;
    #define P(a, b, c, d, e, f) (a | b << 1 | c << 2 | d << 3 | e << 4 | f << 5)
    u32 x0 = bit(x, 0), x1 = bit(x, 1), x2 = bit(x, 2), y0 = bit(y, 0), y1 = bit(y, 1), y2 = bit(y, 2);
    if (depth) p = P(x0, y0, x1, y1, x2, y2);
    else switch (bytes) {
    case 1: p = P(x0, x1, x2, y1, y0, y2); break;
    case 2: p = P(x0, x1, x2, y0, y1, y2); break;
    case 4: p = P(x0, x1, y0, x2, y1, y2); break;
    case 8: p = P(x0, y0, x1, x2, y1, y2); break;
    default: p = P(y0, x0, x1, x2, y1, y2);
    }
    return thick ? p | (z & 3) << 6 : p;
}

// How a level is laid out: its tile mode, and what its sides are rounded up to.
// A row of tiles fills whole 256 byte groups, so small elements need longer rows.
// Levels below the top fall back to small tiles once a big one no longer fits.
void tile_layout(u32 *mode, u32 bytes, u32 width, u32 height, u32 depth, bool below, u32 *pitch_align, u32 *height_align) {
    if (!bytes) bytes = 1;                      // a format we don't know
    if (below && depth < 4) { if (*mode == 7) *mode = 4; if (*mode == 3) *mode = 2; }
    u32 layers = *mode == 3 || *mode == 7 ? 4 : 1, group = 256 / (64 * bytes * layers) ? 256 / (64 * bytes * layers) : 1;
    if (below && (*mode == 4 || *mode == 7) && (width < 32 * group || height < 16)) *mode = *mode == 7 ? 3 : 2;
    if (*mode == 4 || *mode == 7) { *pitch_align = 32 * group; *height_align = 16; }
    else if (*mode >= 2) { *pitch_align = 8 * group; *height_align = 8; }
    else { *pitch_align = 256 / bytes > 64 ? 256 / bytes : 64; *height_align = 1; }
}
static u32 up(u32 v) { u32 p = 1; while (p < v) p <<= 1; return p; }
static void level_size(const Surface *s, u32 level, u32 *columns, u32 *rows) {
    u32 w = s->width >> level, h = s->height >> level, b = format_blocks(s->format) ? 4 : 1;
    *columns = ((w ? w : 1) + b - 1) / b; *rows = ((h ? h : 1) + b - 1) / b;
}
u32 surface_level_bytes(const Surface *s, u32 level) { u32 w, h; level_size(s, level, &w, &h); return w * h * format_bytes(s->format); }

static void move(u8 *rows, u8 *tiles, u32 bytes, bool into) { if (into) memcpy(tiles, rows, bytes); else memcpy(rows, tiles, bytes); }
static bool retile(u8 *memory, const Surface *s, u32 level, u32 slice, u8 *out, bool into) {
    u32 bytes = format_bytes(s->format), columns, rows, mode = s->tile, pitch = s->pitch, at = s->image;
    if (!bytes) return false;
    level_size(s, level, &columns, &rows);
    u32 height = rows;
    if (level) {
        // Levels below the top have sides that are powers of two.
        u32 b = format_blocks(s->format) ? 4 : 1;
        pitch = (up(s->width) >> level) / b; height = (up(s->height) >> level) / b;
        if (!pitch) pitch = 1;
        if (!height) height = 1;
        at = level == 1 ? s->mip_image : s->mip_image + s->offsets[level - 1];
    }
    if (mode == 16) mode = 0;                   // rows, with the pitch as given
    if (mode > 4 && mode != 7) return false;
    u32 align, tall; tile_layout(&mode, bytes, pitch, height, s->depth >> level, level, &align, &tall);
    const bool big = mode == 4 || mode == 7, thick = mode == 3 || mode == 7;
    if (level) pitch = (pitch + align - 1) & ~(align - 1);   // the top one's is given
    height = (height + tall - 1) & ~(tall - 1);
    if (big && level == 0) at &= ~0x7ffu;
    u8 *from = memory + at;
    u32 layers = thick ? 4 : 1, tile = 64 * bytes * layers, depth_order = s->use & 4;
    if (mode <= 1) {
        for (u32 y = 0; y < rows; y++) move(out + y * columns * bytes, from + (slice * height + y) * pitch * bytes, columns * bytes, into);
        return true;
    }
    u32 swizzle = big ? (s->swizzle >> 8 & 1) + 2 * (s->swizzle >> 9 & 3) : 0, z = slice / layers;
    u64_t slice_at = (u64_t)pitch * height * bytes * layers * z;
    for (u32 y = 0; y < rows; y++) for (u32 x = 0; x < columns; x++) {
        u32 in = in_small_tile(x & 7, y & 7, slice, bytes, depth_order, thick) * bytes;
        u64_t a;
        if (!big) a = slice_at + (u64_t)(y / 8 * (pitch / 8) + x / 8) * tile + in;
        else {
            u32 pipe = (y >> 3 ^ x >> 3) & 1, bank = ((y >> 5 ^ x >> 3) & 1) | ((y >> 4 ^ x >> 4) & 1) << 1;
            u32 both = ((pipe | bank << 1) ^ (swizzle + z * 2)) & 7;
            u64_t sum = in + ((slice_at + (u64_t)(y / 16 * (pitch / 32) + x / 32) * tile * 8) >> 3);
            a = (sum & ~(u64_t)255) << 3 | (both >> 1) << 9 | (both & 1) << 8 | (sum & 255);
        }
        move(out + (y * columns + x) * bytes, from + a, bytes, into);
    }
    return true;
}

bool surface_untile(const u8 *memory, const Surface *s, u32 level, u32 slice, u8 *out) { return retile((u8 *)(uintptr_t)memory, s, level, slice, out, false); }
bool surface_tile(u8 *memory, const Surface *s, u32 level, u32 slice, const u8 *rows) { return retile(memory, s, level, slice, (u8 *)(uintptr_t)rows, true); }
bool surface_copy(u8 *memory, const Surface *from, u32 level, u32 slice, const Surface *to, u32 to_level, u32 to_slice) {
    u32 size = surface_level_bytes(from, level);
    if (!size || size != surface_level_bytes(to, to_level)) return false;
    u8 *rows = malloc(size);
    bool ok = rows && retile(memory, from, level, slice, rows, false) && retile(memory, to, to_level, to_slice, rows, true);
    free(rows);
    return ok;
}

static void one_channel(const u8 *b, bool sign, u8 *to, u32 step) {
    int v[8], a = sign ? (int8_t)b[0] : b[0], c = sign ? (int8_t)b[1] : b[1];
    v[0] = a; v[1] = c;
    if (a > c) for (int i = 1; i < 7; i++) v[i + 1] = ((7 - i) * a + i * c) / 7;
    else { for (int i = 1; i < 5; i++) v[i + 1] = ((5 - i) * a + i * c) / 5; v[6] = sign ? -127 : 0; v[7] = sign ? 127 : 255; }
    u64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= (u64_t)b[2 + i] << (i * 8);
    for (int i = 0; i < 16; i++, bits >>= 3) to[(u32)i * step] = (u8)v[bits & 7];
}
static void colors(const u8 *b, bool with_hole, u8 *to) {
    u32 c[4][4], p = b[0] | (u32)b[1] << 8, q = b[2] | (u32)b[3] << 8, bits = b[4] | (u32)b[5] << 8 | (u32)b[6] << 16 | (u32)b[7] << 24;
    for (int i = 0; i < 2; i++) { u32 v = i ? q : p, r = v >> 11, g = v >> 5 & 63, l = v & 31; c[i][0] = r << 3 | r >> 2; c[i][1] = g << 2 | g >> 4; c[i][2] = l << 3 | l >> 2; c[i][3] = 255; }
    bool four = !with_hole || p > q;
    for (int k = 0; k < 4; k++) {
        c[2][k] = four ? (2 * c[0][k] + c[1][k]) / 3 : (c[0][k] + c[1][k]) / 2;
        c[3][k] = four ? (c[0][k] + 2 * c[1][k]) / 3 : 0;
    }
    c[2][3] = 255; c[3][3] = four ? 255 : 0;
    for (int i = 0; i < 16; i++, bits >>= 2) for (int k = 0; k < 4; k++) to[i * 4 + k] = (u8)c[bits & 3][k];
}
void blocks_decode(u32 format, const u8 *from, u32 width, u32 height, u8 *to) {
    u32 f = format & 63, size = format_bytes(format), n = f < 0x34 ? 4 : f - 0x33;
    for (u32 y = 0; y < height; y += 4) for (u32 x = 0; x < width; x += 4, from += size) {
        u8 b[64];
        if (f == 0x31) colors(from, true, b);
        else if (f == 0x32) { colors(from + 8, false, b); for (u32 i = 0; i < 16; i++) b[i * 4 + 3] = (u8)((from[i / 2] >> (i & 1) * 4 & 15) * 17); }
        else if (f == 0x33) { colors(from + 8, false, b); one_channel(from, false, b + 3, 4); }
        else for (u32 k = 0; k < n; k++) one_channel(from + k * 8, format & 0x200, b + k, n);
        u32 w = width - x < 4 ? width - x : 4, h = height - y < 4 ? height - y : 4;
        for (u32 r = 0; r < h; r++) memcpy(to + ((y + r) * width + x) * n, b + r * 4 * n, w * n);
    }
}

static u32 pages[1 << 20], groups[1 << 14];     // groups: the newest of 64 pages
u32 write_clock = 1;
void memory_written(u32 at, u32 size) {
    if (!size) return;
    // The clock moves only after the pages have their stamps, one writer at a time.
    // The other way round, who looked in between took the old page for checked at
    // the new time, and never loaded it again: letters were missing.
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&one);
    const u32 last = size - 1 > ~0u - at ? ~0u : at + size - 1, now = write_clock + 1;
    for (u32 p = at >> 12; p <= last >> 12; p++) { __atomic_store_n(&pages[p], now, __ATOMIC_RELEASE); __atomic_store_n(&groups[p >> 6], now, __ATOMIC_RELEASE); }
    __atomic_store_n(&write_clock, now, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&one);
}
bool written_since(u32 at, u32 size, u32 clock) {
    for (u32 p = at >> 12, last = (at + (size ? size - 1 : 0)) >> 12; p <= last; p++) {
        if (__atomic_load_n(&groups[p >> 6], __ATOMIC_ACQUIRE) <= clock) p |= 63;
        else if (__atomic_load_n(&pages[p], __ATOMIC_ACQUIRE) > clock) return true;
    }
    return false;
}
