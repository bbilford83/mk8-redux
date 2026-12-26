// Save states: the whole game, stopped by world_stop, in a file. It's loaded by a
// new start of the same program, where everything lies at the same address again:
// guest memory, the guest threads' stacks, what is KEPT, and what kept_alloc gave.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define KEPT __attribute__((section("kept")))  // on statics that are the game's state, not this run's
enum { STACK_SLOT = 0x140000, STACK_ROOM = 0x100000, STACK_SLOTS = 512 };   // the rest of a slot stays unmapped, to catch overruns
uint8_t *stack_slot(uint32_t n);               // its lowest usable address
void *kept_alloc(size_t size);                 // zeroed; small things only
void kept_free(void *p, size_t size);
void states_init(void);
const char *state_save(const char *path);      // NULL, or what went wrong, in a few words
const char *state_settle(void);                // waits until the last one is on the card; as above
bool state_load(const char *path);             // before the game starts; false: this file can't be
const char *state_problem(const char *path);   // why it couldn't be loaded, or NULL
// For the parts that save something of their own. False once something failed.
bool state_put(const void *p, size_t size);
bool state_get(void *p, size_t size);
// LZ4's block format; out has room for size + size / 255 + 32 bytes.
uint32_t lz_pack(const uint8_t *in, uint32_t size, uint8_t *out);
bool lz_unpack(const uint8_t *in, uint32_t size, uint8_t *out, uint32_t room);
// Where a thread is, to go on from there, also in a later run. Second time it returns true.
typedef struct { uint64_t w[22]; } Spot;
bool place_note(Spot *p) __attribute__((returns_twice));
void place_go(Spot *p) __attribute__((noreturn));
uint64_t place_stack(const Spot *p);           // its stack pointer there
void place_new(Spot *p, void *stack_top, void (*begin)(void));
