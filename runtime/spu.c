/* SPU: the PlayStation sound chip (24 ADPCM voices, ADSR envelopes, 512 KB
 * sound RAM) plus XA-ADPCM audio streamed from the CD. Produces 44.1 kHz
 * stereo; platform.c sends it to the speakers.
 * Not yet: reverb, noise, pitch modulation, SPU IRQ. */
#include "gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t ram[512 * 1024];
static uint16_t regs[0x200];            /* raw register file (0x1F801C00..0x1F801DFF) */

#define R(off) regs[((off) - 0x1C00) >> 1]

typedef struct {
    uint32_t addr, start, repeat;       /* byte addresses in sound RAM */
    uint32_t counter;                   /* pitch counter, 12-bit fraction */
    int16_t buf[28]; int pos;           /* decoded block */
    int32_t old, older;
    int phase;                          /* 0 off, 1 attack, 2 decay, 3 sustain, 4 release */
    int32_t level; int32_t env_wait;
    int prev, cur;                      /* last two samples for interpolation */
    int on;
} Voice;

static Voice voice[24];
static uint32_t xfer_addr;
static uint32_t endx;

/* ------------------------------------------------------------------ ADPCM */
static const int filt_pos[5] = {0, 60, 115, 98, 122}, filt_neg[5] = {0, 0, -52, -55, -60};

static void decode_block(Voice *v) {
    const uint8_t *b = &ram[v->addr & 0x7FFF0];
    int shift = b[0] & 15, filter = (b[0] >> 4) & 7;
    if (shift > 12) shift = 9;
    if (filter > 4) filter = 4;
    uint8_t flags = b[1];
    if (flags & 4) v->repeat = v->addr;              /* loop start */
    for (int i = 0; i < 28; i++) {
        int nib = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
        int s = ((int16_t)(nib << 12)) >> shift;
        s += (v->old * filt_pos[filter] + v->older * filt_neg[filter] + 32) / 64;
        s = s < -32768 ? -32768 : s > 32767 ? 32767 : s;
        v->older = v->old; v->old = s;
        v->buf[i] = (int16_t)s;
    }
    v->pos = 0;
    /* where to continue after this block */
    if (flags & 1) {                                 /* loop end */
        endx |= 1u << (v - voice);
        v->addr = v->repeat;
        if (!(flags & 2)) { v->phase = 4; v->level = 0; }   /* end without repeat: silence */
    } else v->addr += 16;
}

/* ------------------------------------------------------------------ ADSR */
static void env_step(Voice *v, int exp_, int dec, int shift, int step) {
    if (v->env_wait > 0) { v->env_wait--; return; }
    int cycles = 1 << (shift > 11 ? shift - 11 : 0);
    int s = step << (shift < 11 ? 11 - shift : 0);
    if (exp_ && !dec && v->level > 0x6000) cycles *= 4;
    if (exp_ && dec) s = s * v->level / 32768;
    v->level += s;
    if (v->level < 0) v->level = 0;
    if (v->level > 0x7FFF) v->level = 0x7FFF;
    v->env_wait = cycles - 1;
}

static void envelope(Voice *v, int n) {
    uint16_t lo = R(0x1C08 + n * 16), hi = R(0x1C0A + n * 16);
    switch (v->phase) {
    case 1: {                                        /* attack */
        int rate = (lo >> 8) & 0x7F;
        env_step(v, lo >> 15, 0, rate >> 2, 7 - (rate & 3));
        if (v->level >= 0x7FFF) { v->phase = 2; v->env_wait = 0; }
        break;
    }
    case 2: {                                        /* decay */
        int target = ((lo & 15) + 1) * 0x800;
        env_step(v, 1, 1, (lo >> 4) & 15, -8);
        if (v->level <= target) { v->phase = 3; v->env_wait = 0; }
        break;
    }
    case 3: {                                        /* sustain */
        int rate = (hi >> 6) & 0x7F, dec = (hi >> 14) & 1;
        env_step(v, hi >> 15, dec, rate >> 2, dec ? -8 + (rate & 3) : 7 - (rate & 3));
        break;
    }
    case 4:                                          /* release */
        env_step(v, (hi >> 5) & 1, 1, hi & 31, -8);
        if (v->level <= 0) { v->phase = 0; v->on = 0; }
        break;
    }
    R(0x1C0C + n * 16) = (uint16_t)v->level;
}

static void key_on(uint32_t mask) {
    for (int n = 0; n < 24; n++) if (mask & (1u << n)) {
        Voice *v = &voice[n];
        v->start = (uint32_t)R(0x1C06 + n * 16) * 8;
        v->addr = v->start; v->repeat = (uint32_t)R(0x1C0E + n * 16) * 8;
        v->counter = 0; v->old = v->older = 0; v->prev = v->cur = 0;
        v->phase = 1; v->level = 0; v->env_wait = 0; v->on = 1;
        endx &= ~(1u << n);
        decode_block(v);
    }
}

static void key_off(uint32_t mask) {
    for (int n = 0; n < 24; n++) if ((mask & (1u << n)) && voice[n].phase) { voice[n].phase = 4; voice[n].env_wait = 0; }
}

/* ------------------------------------------------------------------ XA (CD audio) */
#define XA_FIFO 65536
static int16_t xa_l[XA_FIFO], xa_r[XA_FIFO];
static uint32_t xa_w, xa_rd;          /* write/read positions (samples at the XA rate) */
static int xa_rate = 37800;
static uint32_t xa_frac;              /* resampling position, 16.16 */
static int32_t xa_hist[2][2];

static const int xa_pos[4] = {0, 60, 115, 98}, xa_neg[4] = {0, 0, -52, -55};

/* Decode one Form-2 XA audio sector (raw 2352 bytes) into the FIFO. */
uint32_t spu_xa_count;
void spu_xa_sector(const uint8_t *raw) {
    spu_xa_count++;
    uint8_t coding = raw[19];
    int stereo = coding & 1, half = (coding >> 2) & 1, eight = (coding >> 4) & 1;
    if (eight) return;                               /* 8-bit XA: not used by this game */
    xa_rate = half ? 18900 : 37800;
    const uint8_t *data = raw + 24;
    static int16_t out[2][28 * 8 * 18];
    int nl = 0, nr = 0;
    for (int g = 0; g < 18; g++) {
        const uint8_t *grp = data + g * 128;
        for (int u = 0; u < 8; u++) {
            int param = grp[4 + u], shift = param & 15, filter = (param >> 4) & 3;
            if (shift > 12) shift = 9;
            int ch = stereo ? (u & 1) : 0;
            for (int i = 0; i < 28; i++) {
                int byte = grp[16 + i * 4 + u / 2];
                int nib = (u & 1) ? byte >> 4 : byte & 15;
                int s = ((int16_t)(nib << 12)) >> shift;
                s += (xa_hist[ch][0] * xa_pos[filter] + xa_hist[ch][1] * xa_neg[filter] + 32) / 64;
                s = s < -32768 ? -32768 : s > 32767 ? 32767 : s;
                xa_hist[ch][1] = xa_hist[ch][0]; xa_hist[ch][0] = s;
                if (ch == 0) out[0][nl++] = (int16_t)s; else out[1][nr++] = (int16_t)s;
            }
        }
    }
    int n = stereo ? (nl < nr ? nl : nr) : nl;
    for (int i = 0; i < n; i++) {
        if (xa_w - xa_rd >= XA_FIFO - 1) break;      /* full: drop */
        xa_l[xa_w % XA_FIFO] = out[0][i];
        xa_r[xa_w % XA_FIFO] = stereo ? out[1][i] : out[0][i];
        xa_w++;
    }
}

/* ------------------------------------------------------------------ mixing */
static int16_t clamp16(int v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
static int vol(uint16_t v) { return (v & 0x8000) ? 0x3FFF : (int16_t)(v << 1) >> 1; }   /* sweep mode: treat as max */

static int only = -1;   /* debug: AIRGIZ_SPUONLY=voices|xa */
void spu_render(int16_t *out, int frames) {
    if (only < 0) { const char *o = getenv("AIRGIZ_SPUONLY"); only = !o ? 0 : (o[0] == 'v' ? 1 : 2); }
    uint16_t cnt = R(0x1DAA);
    int enabled = (cnt & 0x8000) != 0, unmuted = (cnt & 0x4000) != 0;
    int mvl = vol(R(0x1D80)), mvr = vol(R(0x1D82));
    int cdl = (int16_t)R(0x1DB0), cdr = (int16_t)R(0x1DB2);
    for (int f = 0; f < frames; f++) {
        int32_t l = 0, r = 0;
        if (enabled && only != 2) {
            for (int n = 0; n < 24; n++) {
                Voice *v = &voice[n];
                if (!v->on) continue;
                uint32_t pitch = R(0x1C04 + n * 16);
                if (pitch > 0x4000) pitch = 0x4000;
                /* linear interpolation between the last two samples */
                int s = v->prev + (int)((v->cur - v->prev) * (int)(v->counter & 0xFFF) >> 12);
                v->counter += pitch;
                while (v->counter >= 0x1000) {
                    v->counter -= 0x1000;
                    v->prev = v->cur;
                    v->cur = v->buf[v->pos++];
                    if (v->pos >= 28) decode_block(v);
                }
                envelope(v, n);
                s = s * v->level >> 15;
                l += s * vol(R(0x1C00 + n * 16)) >> 14;
                r += s * vol(R(0x1C02 + n * 16)) >> 14;
            }
        }
        /* CD audio (XA), resampled to 44.1 kHz */
        if ((cnt & 1) && xa_rd < xa_w && only != 1) {
            int xl = xa_l[xa_rd % XA_FIFO], xr = xa_r[xa_rd % XA_FIFO];
            l += xl * cdl >> 15; r += xr * cdr >> 15;
            xa_frac += (uint32_t)((uint64_t)xa_rate * 65536 / 44100);
            xa_rd += xa_frac >> 16; xa_frac &= 0xFFFF;
            if (xa_rd > xa_w) xa_rd = xa_w;
        }
        if (!unmuted) { l = 0; r = 0; }
        out[f * 2] = clamp16(l * mvl >> 14);
        out[f * 2 + 1] = clamp16(r * mvr >> 14);
    }
}

/* ------------------------------------------------------------------ registers & DMA */
uint32_t spu_read(uint32_t addr, int size) {
    uint32_t off = addr & 0x3FE;
    uint32_t a = 0x1C00 + off;
    uint32_t v;
    if (a == 0x1DAE) v = (R(0x1DAA) & 0x3F);                       /* SPUSTAT */
    else if (a == 0x1D9C) v = endx & 0xFFFF;
    else if (a == 0x1D9E) v = endx >> 16;
    else v = R(a);
    if (size == 4) v |= (uint32_t)spu_read(addr + 2, 2) << 16;
    return v;
}

void spu_write(uint32_t addr, uint32_t v, int size) {
    if (size == 4) { spu_write(addr, v & 0xFFFF, 2); spu_write(addr + 2, v >> 16, 2); return; }
    uint32_t a = 0x1C00 + (addr & 0x3FE);
    uint16_t w = (uint16_t)v;
    R(a) = w;
    switch (a) {
    case 0x1D88: key_on(w); break;
    case 0x1D8A: key_on((uint32_t)w << 16); break;
    case 0x1D8C: key_off(w); break;
    case 0x1D8E: key_off((uint32_t)w << 16); break;
    case 0x1DA6: xfer_addr = (uint32_t)w * 8; break;
    case 0x1DA8: ram[xfer_addr & 0x7FFFF] = (uint8_t)w; ram[(xfer_addr + 1) & 0x7FFFF] = (uint8_t)(w >> 8); xfer_addr += 2; break;
    default: break;
    }
}

void spu_dma(uint8_t *mem, uint32_t bytes, int to_spu) {
    for (uint32_t i = 0; i < bytes; i++) {
        if (to_spu) ram[(xfer_addr + i) & 0x7FFFF] = mem[i];
        else mem[i] = ram[(xfer_addr + i) & 0x7FFFF];
    }
    xfer_addr += bytes;
}
