/* Hardware registers: interrupt controller, DMA, root counters (timers),
 * GPU ports. Interrupts are delivered at "safe points" (hardware accesses,
 * BIOS calls, and loop back-edges in recompiled code). */
#include "psx_runtime.h"
#include "gpu.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

int psx_budget = PSX_SLICE;
int psx_trace_hw = 0;
int psx_stats = 0;

static uint32_t i_stat, i_mask;
static uint32_t dma_madr[7], dma_bcr[7], dma_chcr[7], dpcr = 0x07654321, dicr;
static uint16_t tmr_mode[3], tmr_target[3];
static uint64_t start_ns, next_vblank_ns;
static uint32_t frame_count;
static const uint64_t VBLANK_NS = 16683333; /* NTSC ~59.94 Hz */

/* Virtual clock: native code is far faster than a PS1, so time advances by
 * estimated work (loop iterations, hardware accesses) and is paced to real
 * time once per frame. Everything timing-related reads this clock. */
static uint64_t cycles;
static uint64_t real_start_ns;
#define PSX_HZ 33868800ull

static uint64_t real_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

uint64_t psx_now_ns(void) { return cycles * 1000000000ull / PSX_HZ; }

void hw_init(void) {
    start_ns = 0;
    next_vblank_ns = VBLANK_NS;
    real_start_ns = real_ns();
    mdec_init();
}

int psx_unthrottled = 0;
static void pace_frame(void) {
    if (psx_unthrottled) return;
    uint64_t target = real_start_ns + (uint64_t)frame_count * VBLANK_NS, now = real_ns();
    if (now < target) {
        struct timespec ts = { (time_t)((target - now) / 1000000000ull), (long)((target - now) % 1000000000ull) };
        nanosleep(&ts, NULL);
    } else if (now > target + 100000000ull) {
        real_start_ns = now - (uint64_t)frame_count * VBLANK_NS;   /* fell behind: resync */
    }
}

/* how far real time is ahead of the game's schedule (positive = running late) */
int64_t psx_lateness_ns(void) { return (int64_t)real_ns() - (int64_t)(real_start_ns + (uint64_t)frame_count * VBLANK_NS); }

/* restart real-time pacing from now (after a pause) */
void psx_resync_clock(void) { real_start_ns = real_ns() - (uint64_t)frame_count * VBLANK_NS; }

void psx_raise_irq(int n) { i_stat |= 1u << n; }

/* Called at safe points: advance time-based events and take pending IRQs. */
void psx_poll_cycles(CPU *c, uint32_t n) {
    cycles += n + (uint32_t)(PSX_SLICE - (psx_budget > 0 ? psx_budget : PSX_SLICE));
    psx_budget = PSX_SLICE;
    uint64_t now = psx_now_ns();
    if (now >= next_vblank_ns) {
        next_vblank_ns += VBLANK_NS;
        frame_count++;
        gpu_vblank();
        { extern void bios_pad_vblank(void); bios_pad_vblank(); }
        psx_raise_irq(0);
        pace_frame();
        if (psx_stats && frame_count % 60 == 0) {
            extern uint32_t gpu_draw_count, cd_sectors_read, gpu_display_info(char *, int);
            extern const PsxModule *psx_current;
            char d[96]; gpu_display_info(d, sizeof d);
            extern uint32_t spu_xa_count;
            extern uint32_t gpu_flips;
            extern uint64_t interp_steps; static uint64_t last_is;
            extern unsigned gl_stat_flushes, gl_stat_jobs, gl_stat_syncs, gl_stat_rows; extern int gl_active;
            static uint64_t last_real; uint64_t rn = real_ns();
            int speed = last_real ? (int)(1000000000000ull / ((rn - last_real) ? (rn - last_real) : 1) / 10) : 100; last_real = rn;
            fprintf(stderr, "[stats] %3us  %-6s speed=%3d%%  draws/s=%-6u interp/s=%-7llu", frame_count / 60,
                    psx_current ? psx_current->name : "?", speed, gpu_draw_count, (unsigned long long)(interp_steps - last_is));
            if (gl_active) fprintf(stderr, "  gpu: flushes/s=%-5u jobs/s=%-6u syncs/s=%-5u upload-rows/s=%-6u", gl_stat_flushes, gl_stat_jobs, gl_stat_syncs, gl_stat_rows);
            fprintf(stderr, "  cd=%u xa=%u  %s\n", cd_sectors_read, spu_xa_count, d);
            gl_stat_flushes = gl_stat_jobs = gl_stat_syncs = gl_stat_rows = 0;
            gpu_draw_count = 0; gpu_flips = 0; last_is = interp_steps;
        }
    }
    cd_tick(now);
    { extern void pad_tick(uint64_t); pad_tick(now); }
    psx_irq_check(c);
}

void psx_poll(CPU *c) { psx_poll_cycles(c, 40); }

uint32_t hw_istat(void) { return i_stat; }
uint32_t hw_imask(void) { return i_mask; }

int psx_irq_line(void) { return (i_stat & i_mask) != 0; }

/* Root counters: counter 0 = dot clock-ish, 1 = hblank, 2 = sysclock/8.
 * Derived from wall time so busy-wait loops on them make progress. */
static uint32_t timer_value(int n) {
    uint64_t ns = psx_now_ns() - start_ns;
    uint64_t ticks;
    if (n == 1 && (tmr_mode[1] & 0x100)) ticks = ns / 63556;          /* hblank ~15.7kHz */
    else if (n == 2 && (tmr_mode[2] & 0x200)) ticks = ns * 33868800ull / 8 / 1000000000ull;
    else ticks = ns * 33868800ull / 1000000000ull;                    /* system clock */
    if ((tmr_mode[n] & 8) && tmr_target[n]) ticks %= (uint32_t)tmr_target[n] + 1;
    return (uint32_t)(ticks & 0xFFFF);
}

extern uint32_t hw_dbg_ra;
static void dma_run(int ch) {
    uint32_t madr = dma_madr[ch] & 0x1FFFFC, bcr = dma_bcr[ch], chcr = dma_chcr[ch];
    int mode = (chcr >> 9) & 3;
    if (ch == 6) { /* OTC: build reverse-linked empty ordering table */
        uint32_t n = bcr & 0xFFFF ? bcr & 0xFFFF : 0x10000;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t v = (i == n - 1) ? 0x00FFFFFF : ((madr - 4) & 0x1FFFFC);
            memcpy(&psx_ram[madr], &v, 4);
            madr = (madr - 4) & 0x1FFFFC;
        }
    } else if (ch == 2) { /* GPU */
        if (mode == 2) { /* linked list */
            { extern uint32_t gpu_flips; gpu_flips++; }
            uint32_t addr = madr, guard = 0;
            while (guard++ < 0x100000) {
                uint32_t hdr; memcpy(&hdr, &psx_ram[addr & 0x1FFFFC], 4);
                uint32_t words = hdr >> 24;
                for (uint32_t k = 0; k < words; k++) {
                    uint32_t w; memcpy(&w, &psx_ram[(addr + 4 + k * 4) & 0x1FFFFC], 4);
                    gpu_gp0(w);
                }
                if (hdr & 0x800000) break; /* end marker */
                addr = hdr & 0x1FFFFC;
            }
        } else {
            uint32_t n = (bcr & 0xFFFF) * ((bcr >> 16) ? (bcr >> 16) : 1);
            for (uint32_t k = 0; k < n; k++) {
                uint32_t a = (madr + k * 4) & 0x1FFFFC;
                if (chcr & 1) { uint32_t w; memcpy(&w, &psx_ram[a], 4); gpu_gp0(w); }
                else { uint32_t w = gpu_read(); memcpy(&psx_ram[a], &w, 4); }
            }
        }
    } else if (ch == 0 || ch == 1) { /* MDEC in / out */
        uint32_t n = (bcr & 0xFFFF) * ((bcr >> 16) ? (bcr >> 16) : 1);
        if (psx_trace_hw) fprintf(stderr, "[dma] %8.3fms mdec ch%d start %u words (avail %u) madr=%08X\n", psx_now_ns() / 1e6, ch, n, mdec_available(), madr);
        /* output waits for the decoder; once a (possibly short) frame is done,
         * deliver what exists rather than hanging */
        if (ch == 1 && mdec_available() < n && (mdec_busy() || mdec_available() == 0)) return;
        for (uint32_t k = 0; k < n; k++) {
            uint32_t a = (madr + k * 4) & 0x1FFFFC, w;
            if (ch == 0) { memcpy(&w, &psx_ram[a], 4); mdec_write_data(w); }
            else { w = mdec_read_data(); memcpy(&psx_ram[a], &w, 4); }
        }
        if (ch == 0 && (dma_chcr[1] & 0x01000000)) { dma_chcr[0] &= ~0x01000000u; dma_run(1); }
    } else if (ch == 3) { /* CD-ROM -> RAM */
        uint32_t n = (bcr & 0xFFFF) * ((bcr >> 16) ? (bcr >> 16) : 1);
        if (psx_trace_hw) fprintf(stderr, "[dma] cd -> %08X, %u bytes\n", madr, n * 4);
        { static int dbg = -1; if (dbg < 0) dbg = getenv("AIRGIZ_STRDBG") != NULL;
          if (dbg) { extern void cd_dbg_fifo(uint32_t *, int *, int *, int *); uint32_t l; int f, sc, pos; cd_dbg_fifo(&l, &f, &sc, &pos);
                     fprintf(stderr, "[str] %9.3fms dma3 lba=%u frame=%d sec=%d pos=%d -> %06X len=%u ra=%08X\n", psx_now_ns() / 1e6, l, f, sc, pos, madr, n * 4, hw_dbg_ra); } }
        cd_dma(&psx_ram[madr], n * 4);
    } else if (ch == 4) { /* SPU */
        uint32_t n = (bcr & 0xFFFF) * ((bcr >> 16) ? (bcr >> 16) : 1);
        spu_dma(&psx_ram[madr], n * 4, chcr & 1);
    } else if (psx_trace_hw) {
        fprintf(stderr, "[dma] channel %d mode %d not implemented\n", ch, mode);
    }
    dma_chcr[ch] &= ~0x01000000u;
    /* completion interrupt */
    if (dicr & (1u << (16 + ch))) {
        dicr |= 1u << (24 + ch);
        if ((dicr & 0x00800000) && (dicr & 0x7F000000)) { dicr |= 0x80000000; psx_raise_irq(3); }
    }
}

uint32_t hw_read(CPU *c, uint32_t addr, int size) {
    uint32_t p = addr & 0x1FFFFFFF, v = 0;
    if (p == 0x1F801070) v = i_stat;
    else if (p == 0x1F801074) v = i_mask;
    else if (p >= 0x1F801080 && p < 0x1F801100) {
        /* DMA registers; byte/halfword reads see the matching part of the word */
        uint32_t w = p & ~3u;
        if (w < 0x1F8010F0) { int ch = (w - 0x1F801080) >> 4, r = w & 0xF;
                              v = r == 0 ? dma_madr[ch] : r == 4 ? dma_bcr[ch] : dma_chcr[ch]; }
        else v = w == 0x1F8010F0 ? dpcr : w == 0x1F8010F4 ? dicr : 0;
        v >>= (p & 3) * 8;
    }
    else if (p >= 0x1F801100 && p < 0x1F801130) {
        int n = (p >> 4) & 3, r = p & 0xF;
        v = r == 0 ? timer_value(n) : r == 4 ? tmr_mode[n] : tmr_target[n];
    }
    else if (p == 0x1F801820) v = mdec_read_data();
    else if (p == 0x1F801824) v = mdec_status();
    else if (p == 0x1F801810) v = gpu_read();
    else if (p == 0x1F801814) v = gpu_status(frame_count);
    else if (p >= 0x1F801800 && p < 0x1F801804) v = cd_read(p & 3);
    else if (p >= 0x1F801040 && p < 0x1F801050) v = pad_read(p & 0xF, size);
    else if (p >= 0x1F801C00 && p < 0x1F802000) v = spu_read(p, size);
    else if (psx_trace_hw) fprintf(stderr, "[hw] read%d %08X\n", size * 8, addr);
    if (size == 1) v &= 0xFF; else if (size == 2) v &= 0xFFFF;
    psx_poll(c);
    return v;
}

uint32_t hw_dbg_ra;
void hw_write(CPU *c, uint32_t addr, uint32_t v, int size) {
    hw_dbg_ra = c->r[31];
    uint32_t p = addr & 0x1FFFFFFF;
    if (p == 0x1F801070) i_stat &= v;                       /* write 0 to ack */
    else if (p == 0x1F801074) i_mask = v & 0x7FF;
    else if (p >= 0x1F801080 && p < 0x1F801100) {
        /* DMA registers. Byte/halfword writes change only their part of the word:
         * libcd turns the CD channel's completion interrupt on and off with a single
         * byte write to DICR (bits 16-23), once per streamed movie sector. */
        uint32_t w = p & ~3u, sh = (p & 3) * 8;
        uint32_t m = (size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh, val = v << sh;
        if (w < 0x1F8010F0) {
            int ch = (w - 0x1F801080) >> 4, r = w & 0xF;
            uint32_t *reg = r == 0 ? &dma_madr[ch] : r == 4 ? &dma_bcr[ch] : &dma_chcr[ch];
            *reg = (*reg & ~m) | (val & m);
            if (r == 8 && (m & 0x01000000) && (*reg & 0x01000000)) dma_run(ch);
        } else if (w == 0x1F8010F0) dpcr = (dpcr & ~m) | (val & m);
        else if (w == 0x1F8010F4) {
            uint32_t ctl = 0x00FF803F & m;
            dicr = (dicr & ~ctl) | (val & ctl);                     /* enables, master enable, force */
            dicr &= ~(val & m & 0x7F000000);                       /* flags: write 1 to acknowledge */
            if ((dicr & 0x00800000) && (((dicr >> 16) & (dicr >> 24) & 0x7F) || (dicr & 0x8000))) dicr |= 0x80000000u;
            if (!(dicr & 0x7F000000) && !(dicr & 0x8000)) dicr &= ~0x80000000u;
        }
    }
    else if (p >= 0x1F801100 && p < 0x1F801130) {
        int n = (p >> 4) & 3, r = p & 0xF;
        if (r == 4) tmr_mode[n] = (uint16_t)v; else if (r == 8) tmr_target[n] = (uint16_t)v;
    }
    else if (p == 0x1F801820) mdec_write_data(v);
    else if (p == 0x1F801824) mdec_write_control(v);
    else if (p == 0x1F801810) gpu_gp0(v);
    else if (p == 0x1F801814) gpu_gp1(v);
    else if (p >= 0x1F801800 && p < 0x1F801804) cd_write(p & 3, (uint8_t)v);
    else if (p >= 0x1F801040 && p < 0x1F801050) pad_write(p & 0xF, v, size);
    else if (p >= 0x1F801C00 && p < 0x1F802000) spu_write(p, v, size);
    else if (psx_trace_hw) fprintf(stderr, "[hw] write%d %08X = %08X\n", size * 8, addr, v);
    psx_poll(c);
}
