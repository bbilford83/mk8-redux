// The shader translator: GPU code in, GLSL ES 3.10 out.
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64_t;

// What the GLSL depends on besides the program itself. Cleared before it's
// filled, so that it can be compared and hashed as bytes.
typedef struct {
    u8 dim[16];                                // GX2 dimension of each texture; 8: an array of cubes, 9: not looked up, black
    u8 semantic[32]; u32 params, flat;         // the other stage's outputs or flat inputs
    u32 alpha_test;                            // 0 off, else the compare function + 1
    u32 raw;                                   // output 0 goes to a target of integers, as its bits
    u32 attributes;
    struct { u8 semantic, kind, sel[4], pad[2]; } attribute[32];   // kind: 0 float, 1 unsigned, 2 signed
} ShaderKey;

typedef struct {
    char *text;                                // the caller frees it
    u32 gprs, blocks, block_size[16], constants;   // sizes in vec4
    u32 textures, compares, params, flat, targets, semantics;
    u8 sampler[16], semantic[32];
    bool discards, writes_depth, streams;
    bool numbered;             // a vertex shader that may read the number of its vertex
} Shader;

extern bool cube_arrays;                       // the renderer binds arrays of cubes as such, not as plain layers
// The same two texts, but the vertex shader sends only what the pixel shader reads, in few outputs. False: not these.
bool shaders_join(const Shader *vertex, const Shader *pixel, char *joined[2]);   // the caller frees them
bool shader_translate(const void *code, u32 bytes, const u32 *regs, bool pixel, const ShaderKey *key, Shader *out);
u32 shader_textures(const void *code, u32 bytes); // the texture units a program reads
