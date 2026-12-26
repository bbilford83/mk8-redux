// what the recompiler puts into the game's own functions, each line before the instruction at its address.
// R(n) is that function's register. generate.rs reads the RULE lines; native.c has what they call.
#ifndef NATIVE_H
#define NATIVE_H
#define RULE(at, line)
#include "ppc.h"
#include <stdbool.h>

// sead::JobManager's sync, the main thread waiting for the workers
RULE(0x02681068, jobs_look(c);)                 // looks whether a queue is done
RULE(0x026810f4, jobs_help(c, m, R(30));)       // it isn't yet
RULE(0x02681100, jobs_queue_done(c);)
RULE(0x02681114, jobs_ending(c, m, R(30));)     // looks whether the workers are asleep
void jobs_look(Ctx *c);
void jobs_help(Ctx *c, u8 *m, u32 self);
void jobs_queue_done(Ctx *c);
void jobs_ending(Ctx *c, u8 *m, u32 self);

// a panel's animations: one that stands still needn't move on or be put on again
RULE(0x025e2694, if (panel_stands(m, R(31))) goto L025e26c0;)
bool panel_stands(u8 *m, u32 animation);
#endif
