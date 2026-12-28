// Draws the recorded commands. One thread calls all of this.
#pragma once
#include "shader.h"
#include <stddef.h>
typedef struct {
    // Says what it draws with, or NULL if it can't here. scale: size of 3D
    // targets against the console's. OpenGL wants its context current.
    const char *(*init)(u8 *memory, float scale);
    void (*command)(const u32 *words);         // one command, in guest order; display lists already opened
    void (*show)(int width, int height);       // ends a frame: its picture on the window, if width isn't 0
    u32 *(*read)(u32 *width, u32 *height);     // the last picture, 10 bits a color, red lowest; the caller frees it
    void (*keep)(void);                        // writes what was drawn back to guest memory, for captures
    void (*finish)(void);                      // waits for the GPU
    void (*stats)(char *out, size_t size);
    void (*picture)(const u32 *pixels, u32 width, u32 height);   // the menu's instead of the game's, on the screen; NULL if it can't
    void (*settings)(void);                    // reads those again that may change while it runs
    void (*corner)(int left, const u32 *pixels, u32 width, u32 height);   // over the game's from now on; NULL: none
    bool (*state)(bool save);                  // writes the drawn pictures to a state, or reads them; NULL if it can't
    void (*begin)(void);                       // after show, before anything else: may wait for the GPU
} Renderer;
extern const Renderer render_gl, render_vk;
// Whether the TV takes the picture's numbers as light and makes the screen's
// values from them itself (an sRGB scan buffer), as Mario Kart 8 asks for.
extern bool tv_srgb;
u8 picture_value(u32 v);                       // the screen's value of 10 bits that read gave
bool picture_save(const char *path, const u32 *p, u32 width, u32 height);   // what read gave, as a PPM with the screen's values
