/* Airgiz runtime: replaces the PlayStation hardware for recompiled code. */
#pragma once
#include <stdint.h>

typedef struct CPU {
    uint32_t r[32];
    uint32_t hi, lo;
    uint32_t cop0[32];
    uint32_t gte_data[32];
    uint32_t gte_ctrl[32];
    uint32_t pend_r, pend_v;   /* load in a branch delay slot, lands one instruction late */
} CPU;

static inline void psx_apply_pending(CPU *c, uint32_t written) {
    if (c->pend_r) { if (c->pend_r != written) c->r[c->pend_r] = c->pend_v; c->pend_r = 0; }
}

typedef void (*PsxFn)(CPU *c);
typedef struct { uint32_t addr; PsxFn fn; } PsxFunc;
typedef struct {
    const char *name;
    uint32_t text_start, text_end, entry, gp;
    const PsxFunc *funcs;
    uint32_t count;
} PsxModule;

/* Memory map: 2MB main RAM, 1KB scratchpad, hardware registers. */
extern uint8_t psx_ram[0x200000];
extern uint8_t psx_scratch[0x400];

#ifndef PSX_GAME_DLL
uint8_t  mem_r8 (CPU *c, uint32_t a);
uint16_t mem_r16(CPU *c, uint32_t a);
uint32_t mem_r32(CPU *c, uint32_t a);
void mem_w8 (CPU *c, uint32_t a, uint8_t v);
void mem_w16(CPU *c, uint32_t a, uint16_t v);
void mem_w32(CPU *c, uint32_t a, uint32_t v);

uint32_t psx_lwl(CPU *c, uint32_t a, uint32_t old);
uint32_t psx_lwr(CPU *c, uint32_t a, uint32_t old);
void psx_swl(CPU *c, uint32_t a, uint32_t v);
void psx_swr(CPU *c, uint32_t a, uint32_t v);

#endif

static inline void psx_mult(CPU *c, uint32_t a, uint32_t b) {
    int64_t r = (int64_t)(int32_t)a * (int64_t)(int32_t)b;
    c->lo = (uint32_t)r; c->hi = (uint32_t)((uint64_t)r >> 32);
}
static inline void psx_multu(CPU *c, uint32_t a, uint32_t b) {
    uint64_t r = (uint64_t)a * b;
    c->lo = (uint32_t)r; c->hi = (uint32_t)(r >> 32);
}
static inline void psx_div(CPU *c, uint32_t a, uint32_t b) {
    int32_t n = (int32_t)a, d = (int32_t)b;
    if (d == 0) { c->hi = a; c->lo = n >= 0 ? 0xFFFFFFFF : 1; }
    else if (n == INT32_MIN && d == -1) { c->lo = 0x80000000; c->hi = 0; }
    else { c->lo = (uint32_t)(n / d); c->hi = (uint32_t)(n % d); }
}
static inline void psx_divu(CPU *c, uint32_t a, uint32_t b) {
    if (b == 0) { c->hi = a; c->lo = 0xFFFFFFFF; }
    else { c->lo = a / b; c->hi = a % b; }
}

#ifdef PSX_GAME_DLL
/* game.dll (built on the player's PC): the runtime lives in airgiz.exe and is
 * reached through this table, filled in by psx_game_modules(). */
#include "psx_api.h"
extern const PsxApi *psx_api;
#define mem_r8 psx_api->mem_r8
#define mem_r16 psx_api->mem_r16
#define mem_r32 psx_api->mem_r32
#define mem_w8 psx_api->mem_w8
#define mem_w16 psx_api->mem_w16
#define mem_w32 psx_api->mem_w32
#define psx_lwl psx_api->lwl
#define psx_lwr psx_api->lwr
#define psx_swl psx_api->swl
#define psx_swr psx_api->swr
#define psx_mfc0 psx_api->mfc0
#define psx_mtc0 psx_api->mtc0
#define psx_rfe psx_api->rfe
#define psx_syscall psx_api->syscall
#define psx_break psx_api->brk
#define gte_mfc2 psx_api->mfc2
#define gte_cfc2 psx_api->cfc2
#define gte_mtc2 psx_api->mtc2
#define gte_ctc2 psx_api->ctc2
#define gte_cmd psx_api->cmd
#define psx_call psx_api->call
#define psx_jump psx_api->jump
#define psx_fallthrough psx_api->fallthrough
#define psx_bad psx_api->bad
#define psx_budget (*psx_api->budget)
#define psx_poll_cycles psx_api->poll_cycles
#define psx_bios_a0 psx_api->bios_a0
#define psx_bios_b0 psx_api->bios_b0
#define psx_bios_c0 psx_api->bios_c0
#define airgiz_hook_play_movie psx_api->hook_play_movie
#define airgiz_hook_syserror psx_api->hook_syserror
#else
/* System coprocessor and exceptions */
uint32_t psx_mfc0(CPU *c, int reg);
void psx_mtc0(CPU *c, int reg, uint32_t v);
void psx_rfe(CPU *c);
void psx_syscall(CPU *c, uint32_t pc);
void psx_break(CPU *c, uint32_t pc);

/* GTE (geometry coprocessor) */
uint32_t gte_mfc2(CPU *c, int reg);
uint32_t gte_cfc2(CPU *c, int reg);
void gte_mtc2(CPU *c, int reg, uint32_t v);
void gte_ctc2(CPU *c, int reg, uint32_t v);
void gte_cmd(CPU *c, uint32_t cmd);

/* Control flow that can't be resolved statically */
void psx_call(CPU *c, uint32_t addr);      /* call through pointer */
void psx_jump(CPU *c, uint32_t addr);      /* jr to unknown target */
void psx_fallthrough(CPU *c, uint32_t addr);
void psx_bad(CPU *c, uint32_t pc, uint32_t insn);

/* Interrupts and time: delivered at safe points */
extern int psx_budget;
void psx_poll(CPU *c);
void psx_poll_cycles(CPU *c, uint32_t n);
void psx_irq_check(CPU *c);
/* Loop back-edges charge roughly what the loop body costs on a real PS1
 * (about 2 cycles per instruction); time is settled every PSX_SLICE cycles. */
#endif
#define PSX_SLICE 32768
static inline void psx_loop(CPU *c, int cycles) {
    psx_budget -= cycles;
    if (psx_budget <= 0) psx_poll_cycles(c, (uint32_t)(PSX_SLICE - psx_budget));
}

#ifndef PSX_GAME_DLL
/* BIOS function tables (called via jumps to 0xA0/0xB0/0xC0, number in t1) */
void psx_bios_a0(CPU *c);
void psx_bios_b0(CPU *c);
void psx_bios_c0(CPU *c);

/* Hooks: runtime code that can take over game functions (tools/hooks.txt) */
int airgiz_hook_play_movie(CPU *c);
int airgiz_hook_syserror(CPU *c);
#endif
