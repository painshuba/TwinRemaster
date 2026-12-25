#ifndef A64SIM_H
#define A64SIM_H
#include "../aot/aot.h"
/* Runs generated ARM64 code on another kind of host, for tests. Only the instructions the
 * translator emits exist; anything else aborts. */
u32 sim_call(Cpu *c, u32 pc, const void *code);
GuestFn sim_make_fn(const void *code);      /* a host function that runs `code` in the simulator (x86-64) */
extern u64 sim_insns;
#endif
