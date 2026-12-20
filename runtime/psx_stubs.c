/* GTE (geometry coprocessor): register file only until phase 3. */
#include "psx_runtime.h"
#include <stdio.h>

extern int psx_trace_hw;

uint32_t psx_mfc0(CPU *c, int reg) { return c->cop0[reg]; }
void psx_mtc0(CPU *c, int reg, uint32_t v) { c->cop0[reg] = v; if (reg == 12) psx_poll(c); }
void psx_rfe(CPU *c) { uint32_t sr = c->cop0[12]; c->cop0[12] = (sr & ~0xFu) | ((sr >> 2) & 0xF); }
void psx_break(CPU *c, uint32_t pc) { (void)c; fprintf(stderr, "[cpu] break at %08X\n", pc); }

uint32_t gte_mfc2(CPU *c, int reg) { return c->gte_data[reg]; }
uint32_t gte_cfc2(CPU *c, int reg) { return c->gte_ctrl[reg]; }
void gte_mtc2(CPU *c, int reg, uint32_t v) { c->gte_data[reg] = v; }
void gte_ctc2(CPU *c, int reg, uint32_t v) { c->gte_ctrl[reg] = v; }
void gte_cmd(CPU *c, uint32_t cmd) {
    static int warned;
    (void)c;
    if (!warned++) fprintf(stderr, "[gte] geometry commands not implemented yet (first: %07X)\n", cmd);
}
