// Surfaces as the console stores them.
#pragma once
#include "shader.h"
typedef struct {
    u32 dim, width, height, depth, mips, format, use, image, mip_image, tile, swizzle, pitch, offsets[13];
} Surface;
void surface_read(Surface *s, const u32 *words);          // the first 29 words of any GX2 surface, in guest order
bool format_blocks(u32 format);
void tile_layout(u32 *mode, u32 bytes, u32 width, u32 height, u32 depth, bool below, u32 *pitch_align, u32 *height_align);                           // 4x4 compressed
u32 format_bytes(u32 format);                             // a pixel or a block
// One slice of one level, in rows without padding. out: format_bytes * columns * rows.
bool surface_untile(const u8 *memory, const Surface *s, u32 level, u32 slice, u8 *out);
bool surface_tile(u8 *memory, const Surface *s, u32 level, u32 slice, const u8 *rows);   // and back
bool surface_copy(u8 *memory, const Surface *from, u32 level, u32 slice, const Surface *to, u32 to_level, u32 to_slice);
// Compressed blocks as RGBA, R or RG bytes; signed ones stay signed.
void blocks_decode(u32 format, const u8 *from, u32 width, u32 height, u8 *to);
u32 surface_level_bytes(const Surface *s, u32 level);     // one slice, without padding

// When each page of guest memory was last written, as far as the game said so.
extern u32 write_clock;
void memory_written(u32 at, u32 size);                    // any thread
bool written_since(u32 at, u32 size, u32 clock);          // after the clock said so
