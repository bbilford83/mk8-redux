// Shapes that need not be recorded. The game leaves out what its boxes and
// spheres say is outside the view; half of what's left still shows no pixel
// (behind the track, or just beside the picture), and small shapes are recorded
// twice, though the renderer leaves out the first (guest_gpu.h, PRE). native.c tells the
// renderer which shape a draw belongs to, the GPU counts its pixels now and
// then, and what doesn't show isn't recorded, but for one look every few pictures.
#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { SHAPES = 1 << 13, SHAPE_CHECK = 1 << 29, SHAPE_ASK = 1 << 30, SHAPE_LEFT = 1u << 31 };   // the word of OP_Shape: number + 1, kind of pass << 16, flags
typedef struct {
    uint64_t key;           // the shape and the view
    uint32_t plan;          // picture << 2 | asked << 1 | left out: decided once a picture
    uint32_t next;          // when to count again
    uint32_t hidden;        // counts without a pixel in a row; the renderer's
    uint32_t left;          // kind of pass + 1 that the renderer leaves out; the renderer's
    uint32_t left_marks;    // the second pass has to know
    uint32_t left_until;    // when to have it recorded again, to be sure
    uint32_t pixels, forced, left_at;   // the renderer's own
} Shape;
extern Shape shapes[SHAPES];
extern uint32_t shapes_every, shapes_now;       // pictures between two looks at what's hidden, 0: all this off; the picture being recorded
extern uint32_t shapes_said[4];                 // recorded, left out as hidden, first passes left out, asked (statistics)
