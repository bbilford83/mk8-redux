// The window and the thread that draws. The game's side only fills a queue.
#pragma once
#include <stdbool.h>
#include <stdint.h>
// For the menu, with the game stopped: the last picture as the screen has it, red
// lowest, which the caller frees; and a picture of its own on the screen. False
// where only a window is drawn to.
uint32_t *screen_grab(uint32_t *width, uint32_t *height);
bool screen_picture(const uint32_t *pixels, uint32_t width, uint32_t height);
void screen_settings(void);
bool screen_state(bool save);                  // the pictures only the GPU has, to or from a state
// Fills the driver's cache from <recipes>, see render_vk.c, and shows what picture_of gives, 640x480, meanwhile.
bool shaders_prepare(uint8_t *guest, const char *recipes, char *const *make, const uint32_t *(*picture_of)(uint32_t done, uint32_t all));
// For the picture's bottom right or left corner, as on a screen of 640x480, colors times alpha; NULL: none.
void screen_corner(int left, const uint32_t *pixels, uint32_t width, uint32_t height);
#include <stdbool.h>
#include <stdint.h>
bool screen_start(uint8_t *memory);            // false: no picture, for tests
void gx2_run(const uint8_t *m, const uint32_t *w, void (*command)(const uint32_t *));   // gx2.c: a command, or those of the lists it calls
void screen_command(const uint32_t *words, uint32_t count);
void screen_swap(void);
uint32_t screen_waiting(bool frames);          // frames, or words, sent and not yet drawn
bool screen_behind(void);                       // words sent and not yet read; sends nothing itself
// From a button's reading to the screen, for LAG=1: when each picture passed each point (ms).
enum { LAG_READ, LAG_SENT, LAG_STEPS, LAG_TAKEN, LAG_DRAWN, LAG_POINTS };   // steps: not a time, see picture_steps in native.c
extern double lag_read, lag_now[LAG_POINTS];
double lag_clock(void);
