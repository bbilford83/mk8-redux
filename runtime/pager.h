// Packs the game's memory where it hasn't been touched for a while, for devices with
// little of it. A race touches about 50 of its 520 MiB in ten seconds.
// All of this does nothing, and pager_on is false, where there's enough memory.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
extern bool pager_on;
bool pager_map(uint8_t *at, uint32_t size);    // the game's memory, instead of mprotect; false if it's not needed or can't be
void pager_start(const char *folder);          // once the fault handler is there; folder: for a file, when memory is very short
bool pager_fault(const uint8_t *at);           // whether it was one of ours, and is there now
void pager_clear(uint8_t *at, uint32_t size);  // zeros
void pager_done(const uint8_t *at, uint32_t size); // it won't be read again soon, so it goes first
void pager_report(char *out, size_t size);
// Reading and writing files straight from and to the game's memory: the system wouldn't wait for a page.
size_t file_read(uint8_t *to, size_t size, size_t n, FILE *f);
size_t file_write(const uint8_t *from, size_t size, size_t n, FILE *f);
// For save states, by whole units.
int pager_state(const uint8_t *at);           // 0: look yourself, 1: packed, 2: zeros
enum { UNIT = 1 << 16 };
uint32_t pager_packed(const uint8_t *at, uint8_t *out); // its packed form, or 0 if it's not packed now
bool pager_take(uint8_t *at, const uint8_t *packed, uint32_t size);
