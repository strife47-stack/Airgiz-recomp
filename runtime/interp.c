/* Fallback MIPS R3000 interpreter.
 *
 * Runs code that wasn't recompiled: overlays the game loads into RAM at run
 * time (practice mode, etc.) and anything the recompiler missed. Calls into
 * recompiled functions run natively; the interpreted call returns when
 * execution comes back to the caller's return address at the same stack
 * level. Branch and load delay slots behave like the real CPU. */
#include "psx_runtime.h"
#include <stdio.h>
#include <stdlib.h>

extern const PsxModule *psx_current;
PsxFn psx_lookup(uint32_t addr);
extern int psx_bios_rom_call(CPU *c, uint32_t addr);

static int s16(uint32_t v) { return (int16_t)(v & 0xFFFF); }

/* Call a native (recompiled/BIOS) target if there is one. */
static int native_call(CPU *c, uint32_t addr) {
    if (addr == 0xA0) { psx_bios_a0(c); return 1; }
    if (addr == 0xB0) { psx_bios_b0(c); return 1; }
    if (addr == 0xC0) { psx_bios_c0(c); return 1; }
    if (psx_bios_rom_call(c, addr)) return 1;
    PsxFn f = psx_lookup(addr);
    if (f) { f(c); return 1; }
    return 0;
}

uint64_t interp_steps;   /* instructions run by the interpreter (stats) */
void psx_interpret(CPU *c, uint32_t entry) {
    uint32_t exit_ra = c->r[31], exit_sp = c->r[29];
    uint32_t pc = entry, npc = entry + 4;
    int pend_r = 0; uint32_t pend_v = 0;
    int jump_state = 0, jump_call = 0;      /* 1 = in delay slot, 2 = at target */
    uint32_t jump_ret = 0;
    static int announced;
    if (announced++ < 4)
        fprintf(stderr, "[interp] running non-recompiled code at %08X (called from %08X)\n", entry, exit_ra);

    for (int budget = 0;; budget++) {
        if (pc == exit_ra && c->r[29] == exit_sp) break;
        if ((budget & 1023) == 1023) psx_poll_cycles(c, 2048);

        uint32_t i = mem_r32(c, pc);
        interp_steps++;
        uint32_t op = i >> 26, rs = (i >> 21) & 31, rt = (i >> 16) & 31, rd = (i >> 11) & 31;
        uint32_t sa = (i >> 6) & 31, fn = i & 63, imm = i & 0xFFFF;
        int32_t simm = s16(i);
        uint32_t *R = c->r;
        uint32_t cur = pc;
        pc = npc; npc += 4;

        int wr = -1; uint32_t wv = 0;          /* register write by this instruction */
        int new_pend = 0; uint32_t new_v = 0;  /* load issued by this instruction */
        int is_call = 0;

        switch (op) {
        case 0x00:
            switch (fn) {
            case 0x00: wr = rd; wv = R[rt] << sa; break;
            case 0x02: wr = rd; wv = R[rt] >> sa; break;
            case 0x03: wr = rd; wv = (uint32_t)((int32_t)R[rt] >> sa); break;
            case 0x04: wr = rd; wv = R[rt] << (R[rs] & 31); break;
            case 0x06: wr = rd; wv = R[rt] >> (R[rs] & 31); break;
            case 0x07: wr = rd; wv = (uint32_t)((int32_t)R[rt] >> (R[rs] & 31)); break;
            case 0x08: npc = R[rs]; break;
            case 0x09: wr = rd; wv = cur + 8; is_call = 1; npc = R[rs]; break;
            case 0x0C: psx_syscall(c, cur); break;
            case 0x0D: psx_break(c, cur); break;
            case 0x10: wr = rd; wv = c->hi; break;
            case 0x11: c->hi = R[rs]; break;
            case 0x12: wr = rd; wv = c->lo; break;
            case 0x13: c->lo = R[rs]; break;
            case 0x18: psx_mult(c, R[rs], R[rt]); break;
            case 0x19: psx_multu(c, R[rs], R[rt]); break;
            case 0x1A: psx_div(c, R[rs], R[rt]); break;
            case 0x1B: psx_divu(c, R[rs], R[rt]); break;
            case 0x20: case 0x21: wr = rd; wv = R[rs] + R[rt]; break;
            case 0x22: case 0x23: wr = rd; wv = R[rs] - R[rt]; break;
            case 0x24: wr = rd; wv = R[rs] & R[rt]; break;
            case 0x25: wr = rd; wv = R[rs] | R[rt]; break;
            case 0x26: wr = rd; wv = R[rs] ^ R[rt]; break;
            case 0x27: wr = rd; wv = ~(R[rs] | R[rt]); break;
            case 0x2A: wr = rd; wv = (int32_t)R[rs] < (int32_t)R[rt]; break;
            case 0x2B: wr = rd; wv = R[rs] < R[rt]; break;
            default: psx_bad(c, cur, i);
            }
            break;
        case 0x01: {
            int take = (rt & 1) ? (int32_t)R[rs] >= 0 : (int32_t)R[rs] < 0;
            if (rt & 0x10) { wr = 31; wv = cur + 8; }
            if (take) npc = cur + 4 + ((uint32_t)simm << 2);
            break;
        }
        case 0x02: npc = (cur & 0xF0000000) | ((i & 0x3FFFFFF) << 2); break;
        case 0x03: wr = 31; wv = cur + 8; npc = (cur & 0xF0000000) | ((i & 0x3FFFFFF) << 2);
                   is_call = 1; break;
        case 0x04: if (R[rs] == R[rt]) npc = cur + 4 + ((uint32_t)simm << 2); break;
        case 0x05: if (R[rs] != R[rt]) npc = cur + 4 + ((uint32_t)simm << 2); break;
        case 0x06: if ((int32_t)R[rs] <= 0) npc = cur + 4 + ((uint32_t)simm << 2); break;
        case 0x07: if ((int32_t)R[rs] > 0) npc = cur + 4 + ((uint32_t)simm << 2); break;
        case 0x08: case 0x09: wr = rt; wv = R[rs] + (uint32_t)simm; break;
        case 0x0A: wr = rt; wv = (int32_t)R[rs] < simm; break;
        case 0x0B: wr = rt; wv = R[rs] < (uint32_t)simm; break;
        case 0x0C: wr = rt; wv = R[rs] & imm; break;
        case 0x0D: wr = rt; wv = R[rs] | imm; break;
        case 0x0E: wr = rt; wv = R[rs] ^ imm; break;
        case 0x0F: wr = rt; wv = imm << 16; break;
        case 0x10:
            if (rs == 0) { new_pend = rt; new_v = psx_mfc0(c, (int)rd); }
            else if (rs == 4) psx_mtc0(c, (int)rd, R[rt]);
            else if (rs == 16 && fn == 16) psx_rfe(c);
            break;
        case 0x12:
            if (rs == 0) { new_pend = rt; new_v = gte_mfc2(c, (int)rd); }
            else if (rs == 2) { new_pend = rt; new_v = gte_cfc2(c, (int)rd); }
            else if (rs == 4) gte_mtc2(c, (int)rd, R[rt]);
            else if (rs == 6) gte_ctc2(c, (int)rd, R[rt]);
            else if (rs & 16) gte_cmd(c, i & 0x1FFFFFF);
            break;
        case 0x20: new_pend = rt; new_v = (uint32_t)(int8_t)mem_r8(c, R[rs] + (uint32_t)simm); break;
        case 0x21: new_pend = rt; new_v = (uint32_t)(int16_t)mem_r16(c, R[rs] + (uint32_t)simm); break;
        case 0x22: {
            uint32_t old = (pend_r == (int)rt) ? pend_v : R[rt];
            new_pend = rt; new_v = psx_lwl(c, R[rs] + (uint32_t)simm, old); break;
        }
        case 0x23: new_pend = rt; new_v = mem_r32(c, R[rs] + (uint32_t)simm); break;
        case 0x24: new_pend = rt; new_v = mem_r8(c, R[rs] + (uint32_t)simm); break;
        case 0x25: new_pend = rt; new_v = mem_r16(c, R[rs] + (uint32_t)simm); break;
        case 0x26: {
            uint32_t old = (pend_r == (int)rt) ? pend_v : R[rt];
            new_pend = rt; new_v = psx_lwr(c, R[rs] + (uint32_t)simm, old); break;
        }
        case 0x28: mem_w8(c, R[rs] + (uint32_t)simm, (uint8_t)R[rt]); break;
        case 0x29: mem_w16(c, R[rs] + (uint32_t)simm, (uint16_t)R[rt]); break;
        case 0x2A: psx_swl(c, R[rs] + (uint32_t)simm, R[rt]); break;
        case 0x2B: mem_w32(c, R[rs] + (uint32_t)simm, R[rt]); break;
        case 0x2E: psx_swr(c, R[rs] + (uint32_t)simm, R[rt]); break;
        case 0x32: gte_mtc2(c, (int)rt, mem_r32(c, R[rs] + (uint32_t)simm)); break;
        case 0x3A: mem_w32(c, R[rs] + (uint32_t)simm, gte_mfc2(c, (int)rt)); break;
        default: psx_bad(c, cur, i);
        }

        /* retire: the previous load lands now unless this instruction wrote it */
        if (pend_r && pend_r != wr) R[pend_r] = pend_v;
        if (wr > 0) R[wr] = wv;
        pend_r = new_pend; pend_v = new_v;
        R[0] = 0;

        /* jumps take effect after the delay slot: remember them */
        if (jump_state == 2) jump_state = 0;
        if (npc != pc + 4 || is_call) {
            if (jump_state == 0) { jump_state = 1; jump_call = is_call; }
        } else if (jump_state == 1) {
            jump_state = 2;                     /* delay slot just ran */
        }
        if (jump_state == 2) {
            /* arriving at a jump/call target: native code runs natively */
            uint32_t target = pc;
            if (!(target == exit_ra && c->r[29] == exit_sp)) {
                if (pend_r) { c->r[pend_r] = pend_v; pend_r = 0; }
                if (native_call(c, target)) {
                    /* call: continue after it. jump: behaves like a tail call */
                    pc = jump_call ? jump_ret : c->r[31];
                    npc = pc + 4;
                }
            }
            jump_state = 0;
        }
        if (jump_state == 1 && is_call) jump_ret = cur + 8;
    }
    if (pend_r) c->r[pend_r] = pend_v;
}
