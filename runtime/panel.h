// The handheld's own screen; see panel.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
// Two pictures are being drawn, one waits to be shown and one is shown.
enum { PANEL_BUFFERS = 5, PANEL_MADE = 12, BOTTOM_FIRST = PANEL_BUFFERS + PANEL_MADE, BOTTOM_BUFFERS = 4, PANEL_ALL = BOTTOM_FIRST + BOTTOM_BUFFERS };   // made: at most, for pictures between two of the game's
typedef struct { u32 width, height, pitch; uint64_t size; int fd[PANEL_ALL]; uint8_t *at[PANEL_ALL]; u32 turn; double hertz; } Panel;   // 4 bytes a pixel, red first; fd: dma-bufs, or -1: then at has to be set to the picture's memory; turn: quarter turns clockwise from the picture to how the panel is mounted
bool panel_look(u32 *width, u32 *height);      // its size as the player sees it, before it is ours
bool panel_open(Panel *p);
bool panel_buffer_open(Panel *p, int buffer);  // one more, after the first PANEL_BUFFERS
void panel_buffer_close(int buffer);
void panel_show(int buffer);                   // from the next refresh on; settle comes before the next
void panel_settle(void);
extern bool panel_two;                         // after look: whether it has two screens of one size
bool panel_second(void);                       // after open: whether there is a second screen of the same size
void panel_second_show(int buffer);            // not waited for: left out while the last one isn't up yet
u32 panel_next(void);                          // after settle: how many refreshes after the last picture the next one can be up
void panel_hold(u32 steps);                    // after settle: until the last picture was up for so many of the game's steps
