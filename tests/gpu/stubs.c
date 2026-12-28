// What the renderer wants from the rest of the program, for the replay tool.
#include "panel.h"
#include "screen.h"
#include "pager.h"
#include "state.h"
#include <stdlib.h>
#include <time.h>
bool background = true, pager_on; bool only_background(const char *name) { (void)name; return false; }
double lag_now[LAG_POINTS];
uint32_t course_loads;
void pager_done(const uint8_t *at, uint32_t size) { (void)at; (void)size; }
bool state_put(const void *p, size_t size) { (void)p; (void)size; return false; }
bool state_get(void *p, size_t size) { (void)p; (void)size; return false; }
uint32_t lz_pack(const uint8_t *in, uint32_t size, uint8_t *out) { (void)in; (void)size; (void)out; return 0; }
bool lz_unpack(const uint8_t *in, uint32_t size, uint8_t *out, uint32_t room) { (void)in; (void)size; (void)out; (void)room; return false; }
double lag_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
bool setting_on(const char *name) { const char *v = getenv(name); return v && *v != '0'; }
bool panel_open(Panel *p) { (void)p; return false; }
void panel_settle(void) {}
void panel_hold(u32 steps) { (void)steps; }
void panel_show(int buffer) { (void)buffer; }
u32 panel_next(void) { return 1; }
bool panel_buffer_open(Panel *p, int buffer) { (void)p; (void)buffer; return false; }
void panel_buffer_close(int buffer) { (void)buffer; }
bool panel_second(void) { return false; }
void panel_second_show(int buffer) { (void)buffer; }
