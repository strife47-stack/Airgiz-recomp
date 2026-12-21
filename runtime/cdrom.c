/* CD-ROM controller (high level): answers libcd's commands and streams
 * sectors from the disc image with the timing it expects. */
#include "psx_runtime.h"
#include "gpu.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

extern int psx_trace_hw;

typedef struct { uint8_t irq; uint8_t resp[16]; int n; uint64_t at; } CdEvent;

static int index_reg;
static uint8_t params[16]; static int nparams;
static uint8_t resp[16]; static int resp_n, resp_pos;
static uint8_t int_enable = 0x1F, int_flag;
static CdEvent queue[8]; static int qn;
static uint8_t mode, stat = 0x02; /* motor on */
static uint8_t filt_file, filt_chan; static int cd_muted;
static uint32_t setloc_lba, read_lba;
static int reading;
static uint64_t next_sector_ns;
static uint8_t sector[2352]; static int sector_ready;
static uint8_t data[2352]; static int data_n, data_pos;

uint32_t cd_sectors_read;
static uint8_t bcd2bin(uint8_t b) { return (b >> 4) * 10 + (b & 15); }
static uint8_t bin2bcd(uint8_t b) { return (uint8_t)((b / 10) << 4 | (b % 10)); }

static void push(uint8_t irq, const uint8_t *r, int n, uint64_t delay_ns) {
    if (qn == 8) return;
    CdEvent *e = &queue[qn++];
    e->irq = irq; e->n = n; memcpy(e->resp, r, n);
    e->at = psx_now_ns() + delay_ns;
}

static void ack1(uint64_t d) { uint8_t s = stat; push(3, &s, 1, d); }

int cd_fast_load;   /* setting: data reads at ~16x speed (streamed audio/movies stay real-time) */
static uint64_t real_sector_ns(void) { return (mode & 0x80) ? 13333333 / 2 : 13333333; }
static int next_is_data = 1;   /* fast mode: the upcoming sector is not streamed audio */
static int fast_now(void) { return cd_fast_load && next_is_data; }
static uint64_t sector_ns(void) {
    if (fast_now()) return 13333333 / 16;
    return (mode & 0x80) ? 13333333 / 2 : 13333333;           /* 150 / 75 sectors per second */
}

uint32_t cd_last_read_start;
static void command(uint8_t cmd) {
    if (psx_trace_hw) fprintf(stderr, "[cd] cmd %02X params %02X %02X %02X (%d)\n", cmd, params[0], params[1], params[2], nparams);
    uint8_t s = stat;
    switch (cmd) {
    case 0x01: ack1(50000); break;                                     /* Getstat */
    case 0x02:                                                         /* Setloc */
        setloc_lba = (bcd2bin(params[0]) * 60 + bcd2bin(params[1])) * 75 + bcd2bin(params[2]) - 150;
        ack1(50000); break;
    case 0x03: case 0x06: case 0x1B:                                   /* Play/ReadN/ReadS */
        read_lba = setloc_lba; reading = (cmd != 0x03); cd_last_read_start = setloc_lba;
        stat = (stat & ~0xE0) | (reading ? 0x20 : 0x80);
        ack1(50000); next_sector_ns = psx_now_ns() + sector_ns(); break;
    case 0x08: case 0x09:                                              /* Stop/Pause */
        ack1(50000); reading = 0; stat &= ~0xE0; s = stat;
        push(2, &s, 1, 2000000); break;
    case 0x0A:                                                         /* Init */
        ack1(50000); mode = 0; reading = 0; stat = 0x02; s = stat;
        push(2, &s, 1, 2000000); break;
    case 0x0B: cd_muted = 1; ack1(50000); break;                      /* Mute */
    case 0x0C: cd_muted = 0; ack1(50000); break;                      /* Demute */
    case 0x0D: filt_file = params[0]; filt_chan = params[1]; ack1(50000); break; /* Setfilter */
    case 0x0E: mode = params[0]; ack1(50000); break;                   /* Setmode */
    case 0x10: { uint8_t r[8]; memcpy(r, sector + 12, 4); memcpy(r + 4, sector + 16, 4); push(3, r, 8, 50000); break; } /* GetlocL */
    case 0x11: { uint32_t l = read_lba + 150; uint8_t r[8] = {1, 1, bin2bcd(0), bin2bcd(0), 0,
                 bin2bcd(l / 75 / 60), bin2bcd(l / 75 % 60), bin2bcd(l % 75)}; push(3, r, 8, 50000); break; }
    case 0x13: { uint8_t r[3] = {stat, 1, 1}; push(3, r, 3, 50000); break; } /* GetTN */
    case 0x14: { uint8_t r[3] = {stat, 0, 2}; push(3, r, 3, 50000); break; } /* GetTD */
    case 0x15: case 0x16:                                              /* SeekL/SeekP */
        read_lba = setloc_lba; ack1(50000); s = stat; push(2, &s, 1, 1000000); break;
    case 0x19: { uint8_t r[4] = {0x97, 0x01, 0x10, 0xC2}; push(3, r, 4, 50000); break; } /* Test: version */
    case 0x1A: {                                                       /* GetID: licensed, SCEA */
        ack1(50000); uint8_t r[8] = {0x02, 0x00, 0x20, 0x00, 'S', 'C', 'E', 'A'}; push(2, r, 8, 2000000); break; }
    case 0x1E: ack1(50000); s = stat; push(2, &s, 1, 2000000); break;  /* ReadTOC */
    default:
        if (psx_trace_hw) fprintf(stderr, "[cd] unhandled command %02X\n", cmd);
        { uint8_t r[2] = {stat | 1, 0x40}; push(5, r, 2, 50000); }
    }
    nparams = 0;
}

/* Deliver queued responses / new sectors when the previous IRQ was acked. */
void cd_tick(uint64_t now) {
    /* Next sector only once the previous one's interrupt was acknowledged,
     * so a slow reader never sees sectors overwritten under it. */
    if (reading && now >= next_sector_ns && int_flag == 0 && qn == 0 &&
        (!sector_ready || now >= next_sector_ns + 4 * real_sector_ns())) {
        /* fixed cadence like a real drive: delays don't accumulate */
        next_sector_ns += sector_ns();
        if (next_sector_ns + 8 * sector_ns() < now) next_sector_ns = now;
        disc_read_raw(read_lba++, sector); cd_sectors_read++;
        if (cd_fast_load) {   /* peek ahead: streamed audio/movie sectors keep real-time pacing */
            static uint8_t peek[2352];
            int was = next_is_data;
            int ok = disc_read_raw(read_lba, peek);
            int audio = (peek[18] & 0x04) && (mode & 0x40);                 /* XA audio being played */
            int video = (peek[18] & 0x02) || (peek[24] == 0x60 && peek[25] == 0x01 && peek[27] == 0x80); /* STR movie frame (many discs mark these as plain data) */
            next_is_data = !(ok && (audio || video));
            if (next_is_data) next_sector_ns = now + sector_ns();          /* steady gap, never a burst */
            else if (was) next_sector_ns = now + real_sector_ns();
        }
        /* Mode bit 6: XA-ADPCM audio sectors go to the SPU, not to the CPU */
        int audio = (mode & 0x40) && (sector[18] & 0x04);
        if (audio && !cd_muted && (!(mode & 0x08) || (sector[16] == filt_file && sector[17] == filt_chan)))
            { if (getenv("AIRGIZ_XADBG")) { static int n; if (n++ < 40) fprintf(stderr, "[xa] lba %u mode %02X filter %d/%d sector file %d chan %d coding %02X\n", read_lba - 1, mode, filt_file, filt_chan, sector[16], sector[17], sector[19]); }
              spu_xa_sector(sector); }
        if (!audio) {
            if (psx_trace_hw) fprintf(stderr, "[cd] %8.3fms sector %u ready (mode %02X)\n", now / 1e6, read_lba - 1, mode);
            sector_ready = 1; uint8_t s = stat; push(1, &s, 1, 0);
        }
    }
    if (int_flag == 0 && qn && now >= queue[0].at) {
        CdEvent e = queue[0];
        memmove(queue, queue + 1, sizeof(CdEvent) * --qn);
        int_flag = e.irq;
        if (psx_trace_hw) fprintf(stderr, "[cd] %8.3fms irq %d\n", now / 1e6, e.irq);
        memcpy(resp, e.resp, e.n); resp_n = e.n; resp_pos = 0;
        if (int_flag & int_enable) psx_raise_irq(2);
    }
}

static void load_data(void) {
    if (psx_trace_hw) fprintf(stderr, "[cd] %8.3fms data request (ready=%d)\n", psx_now_ns() / 1e6, sector_ready);
    if (!sector_ready) return;
    if (mode & 0x20) { memcpy(data, sector + 12, 0x924); data_n = 0x924; }
    else { memcpy(data, sector + 24, 0x800); data_n = 0x800; }
    data_pos = 0; sector_ready = 0;
}

uint8_t cd_read(int reg) {
    switch (reg) {
    case 0: return (uint8_t)(index_reg | (nparams == 0) << 3 | (nparams < 16) << 4 |
                             (resp_pos < resp_n) << 5 | (data_pos < data_n) << 6);
    case 1: return resp_pos < resp_n ? resp[resp_pos++] : 0;
    case 2: return data_pos < data_n ? data[data_pos++] : 0;
    case 3: return (index_reg & 1) ? (0xE0 | int_flag) : (0xE0 | int_enable);
    }
    return 0;
}

void cd_write(int reg, uint8_t v) {
    if (reg == 0) { index_reg = v & 3; return; }
    switch (index_reg << 4 | reg) {
    case 0x01: command(v); break;
    case 0x02: if (nparams < 16) params[nparams++] = v; break;
    case 0x03: if (v & 0x80) load_data(); else data_n = data_pos = 0; break;
    case 0x12: int_enable = v & 0x1F; break;
    case 0x13: if (psx_trace_hw && (v & 0x1F)) fprintf(stderr, "[cd] %8.3fms ack\n", psx_now_ns() / 1e6); int_flag &= ~(v & 0x1F); if (v & 0x40) nparams = 0; break;
    default: break; /* audio volume registers etc. */
    }
}

/* debug (AIRGIZ_STRDBG): which sector and movie frame the data FIFO holds */
void cd_dbg_fifo(uint32_t *lba, int *frame, int *sec, int *pos) {
    *lba = read_lba - 1; *pos = data_pos;
    const uint8_t *u = (mode & 0x20) ? data + 12 : data;
    if (u[0] == 0x60 && u[1] == 0x01) { *sec = u[4] | u[5] << 8; *frame = (int)(u[8] | u[9] << 8 | u[10] << 16 | (uint32_t)u[11] << 24); }
    else { *sec = -1; *frame = -1; }
}
void cd_dma(uint8_t *dst, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; i++) dst[i] = data_pos < data_n ? data[data_pos++] : 0;
}
