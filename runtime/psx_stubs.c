/* Placeholders for hardware the later phases implement. Each logs what the
 * game asked for so we can see what's needed next. */
#include "psx_runtime.h"
#include <stdio.h>

uint32_t hw_read(uint32_t addr, int size) {
    fprintf(stderr, "[hw] read%d %08X\n", size * 8, addr);
    return 0;
}
void hw_write(uint32_t addr, uint32_t v, int size) {
    fprintf(stderr, "[hw] write%d %08X = %08X\n", size * 8, addr, v);
}

uint32_t psx_mfc0(CPU *c, int reg) { return c->cop0[reg]; }
void psx_mtc0(CPU *c, int reg, uint32_t v) { c->cop0[reg] = v; }
void psx_rfe(CPU *c) { uint32_t sr = c->cop0[12]; c->cop0[12] = (sr & ~0xFu) | ((sr >> 2) & 0xF); }
void psx_syscall(CPU *c, uint32_t pc) { fprintf(stderr, "[cpu] syscall a0=%X at %08X\n", c->r[4], pc); }
void psx_break(CPU *c, uint32_t pc) { (void)c; fprintf(stderr, "[cpu] break at %08X\n", pc); }

uint32_t gte_mfc2(CPU *c, int reg) { return c->gte_data[reg]; }
uint32_t gte_cfc2(CPU *c, int reg) { return c->gte_ctrl[reg]; }
void gte_mtc2(CPU *c, int reg, uint32_t v) { c->gte_data[reg] = v; }
void gte_ctc2(CPU *c, int reg, uint32_t v) { c->gte_ctrl[reg] = v; }
void gte_cmd(CPU *c, uint32_t cmd) { (void)c; fprintf(stderr, "[gte] cmd %07X (not implemented)\n", cmd); }

void psx_bios_a0(CPU *c) { fprintf(stderr, "[bios] A(%02X)\n", c->r[9] & 0xFF); c->r[2] = 0; }
void psx_bios_b0(CPU *c) { fprintf(stderr, "[bios] B(%02X)\n", c->r[9] & 0xFF); c->r[2] = 0; }
void psx_bios_c0(CPU *c) { fprintf(stderr, "[bios] C(%02X)\n", c->r[9] & 0xFF); c->r[2] = 0; }
