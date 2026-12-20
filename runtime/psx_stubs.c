/* System coprocessor (COP0) and breakpoints. */
#include "psx_runtime.h"
#include <stdio.h>

extern int psx_trace_hw;

uint32_t psx_mfc0(CPU *c, int reg) { return c->cop0[reg]; }
void psx_mtc0(CPU *c, int reg, uint32_t v) { c->cop0[reg] = v; if (reg == 12) psx_poll(c); }
void psx_rfe(CPU *c) { uint32_t sr = c->cop0[12]; c->cop0[12] = (sr & ~0xFu) | ((sr >> 2) & 0xF); }
void psx_break(CPU *c, uint32_t pc) { (void)c; fprintf(stderr, "[cpu] break at %08X\n", pc); }

