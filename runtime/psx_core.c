/* Core runtime: memory, unaligned access, dispatch. Hardware (GPU/SPU/CD/pad)
 * and BIOS calls are stubs for now; they get filled in phase by phase. */
#include "psx_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdlib.h>

uint8_t psx_ram[0x200000];
uint8_t psx_scratch[0x400];

const PsxModule *psx_current; /* module (EXE) currently loaded */

static void *ptr(uint32_t a, int *io) {
    *io = 0;
    uint32_t p = a & 0x1FFFFFFF;
    if (p < 0x800000) return &psx_ram[p & 0x1FFFFF];          /* RAM + mirrors */
    if (p >= 0x1F800000 && p < 0x1F800400) return &psx_scratch[p & 0x3FF];
    *io = 1;
    return NULL;
}

uint32_t hw_read(CPU *c, uint32_t addr, int size);
void hw_write(CPU *c, uint32_t addr, uint32_t v, int size);

uint8_t mem_r8(CPU *c, uint32_t a) { int io; uint8_t *p = ptr(a, &io); return io ? (uint8_t)hw_read(c, a, 1) : *p; }
uint16_t mem_r16(CPU *c, uint32_t a) { int io; uint8_t *p = ptr(a, &io); uint16_t v; if (io) return (uint16_t)hw_read(c, a, 2); memcpy(&v, p, 2); return v; }
uint32_t mem_r32(CPU *c, uint32_t a) { int io; uint8_t *p = ptr(a, &io); uint32_t v; if (io) return hw_read(c, a, 4); memcpy(&v, p, 4); return v; }
void mem_w8(CPU *c, uint32_t a, uint8_t v) { int io; uint8_t *p = ptr(a, &io); if (io) hw_write(c, a, v, 1); else *p = v; }
static uint32_t watch_lo = 1, watch_hi = 0;
static void watch(CPU *c, uint32_t a, uint32_t v, int size) {
    if (watch_lo == 1) {
        const char *w = getenv("AIRGIZ_WATCH");   /* "start-end" physical, hex */
        watch_lo = 0; watch_hi = 0;
        if (w) sscanf(w, "%x-%x", &watch_lo, &watch_hi);
    }
    uint32_t p = a & 0x1FFFFF;
    if (p >= watch_lo && p < watch_hi) {
        static int n, cap = -1; if (cap < 0) cap = getenv("AIRGIZ_WATCH_MAX") ? atoi(getenv("AIRGIZ_WATCH_MAX")) : 40;
        if (n++ < cap) { extern uint64_t psx_now_ns(void); fprintf(stderr, "[watch] %9.3fms write%d %08X = %08X  ra=%08X\n", psx_now_ns() / 1e6, size * 8, a, v, c->r[31]); }
    }
}
void mem_w16(CPU *c, uint32_t a, uint16_t v) { watch(c, a, v, 2); int io; uint8_t *p = ptr(a, &io); if (io) hw_write(c, a, v, 2); else memcpy(p, &v, 2); }
void mem_w32(CPU *c, uint32_t a, uint32_t v) { watch(c, a, v, 4); int io; uint8_t *p = ptr(a, &io); if (io) hw_write(c, a, v, 4); else memcpy(p, &v, 4); }

/* Unaligned loads/stores (little-endian R3000 semantics) */
uint32_t psx_lwl(CPU *c, uint32_t a, uint32_t old) {
    uint32_t w = mem_r32(c, a & ~3u); int s = a & 3;
    return (old & (0x00FFFFFFu >> (s * 8))) | (w << ((3 - s) * 8));
}
uint32_t psx_lwr(CPU *c, uint32_t a, uint32_t old) {
    uint32_t w = mem_r32(c, a & ~3u); int s = a & 3;
    return (old & ~(0xFFFFFFFFu >> (s * 8))) | (w >> (s * 8));
}
void psx_swl(CPU *c, uint32_t a, uint32_t v) {
    uint32_t al = a & ~3u, w = mem_r32(c, al); int s = a & 3;
    mem_w32(c, al, (w & ~(0xFFFFFFFFu >> ((3 - s) * 8))) | (v >> ((3 - s) * 8)));
}
void psx_swr(CPU *c, uint32_t a, uint32_t v) {
    uint32_t al = a & ~3u, w = mem_r32(c, al); int s = a & 3;
    mem_w32(c, al, (w & ~(0xFFFFFFFFu << (s * 8))) | (v << (s * 8)));
}

/* Address -> recompiled function lookup (binary search in module table) */
PsxFn psx_lookup(uint32_t addr) {
    if (!psx_current) return NULL;
    uint32_t lo = 0, hi = psx_current->count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2, m = psx_current->funcs[mid].addr;
        if (m == addr) return psx_current->funcs[mid].fn;
        if (m < addr) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

void psx_call(CPU *c, uint32_t addr) {
    if (addr == 0xA0) { psx_bios_a0(c); return; }
    if (addr == 0xB0) { psx_bios_b0(c); return; }
    if (addr == 0xC0) { psx_bios_c0(c); return; }
    extern int psx_bios_rom_call(CPU *c, uint32_t addr);
    if (psx_bios_rom_call(c, addr)) return;
    PsxFn f = psx_lookup(addr);
    if (f) { f(c); return; }
    /* not recompiled (overlay loaded at run time, or missed): interpret it */
    if ((addr & 3) == 0 && (addr & 0x1FFFFFFF) < 0x200000) {
        extern void psx_interpret(CPU *c, uint32_t entry);
        psx_interpret(c, addr);
        return;
    }
    fprintf(stderr, "[recomp] call to unknown address %08X (ra=%08X sp=%08X)\n", addr, c->r[31], c->r[29]);
    exit(1);
}
int psx_jtrace;
void psx_jump(CPU *c, uint32_t addr) { if (psx_jtrace) fprintf(stderr, "J %08X\n", addr); psx_call(c, addr); }
void psx_fallthrough(CPU *c, uint32_t addr) { psx_call(c, addr); }
void psx_bad(CPU *c, uint32_t pc, uint32_t insn) {
    (void)c;
    fprintf(stderr, "[recomp] unhandled instruction %08X at %08X\n", insn, pc);
    exit(1);
}
