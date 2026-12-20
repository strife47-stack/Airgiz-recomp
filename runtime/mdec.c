/* MDEC: the PS1's movie decoder. The game's own code (libpress) unpacks the
 * bitstream into run-length coefficients; the MDEC does dequantization,
 * inverse DCT and YUV->RGB, producing 16x16 pixel macroblocks. */
#include "gpu.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

extern int psx_trace_hw;

static const uint8_t zigzag[64] = {
    0, 1, 5, 6, 14, 15, 27, 28, 2, 4, 7, 13, 16, 26, 29, 42, 3, 8, 12, 17, 25, 30, 41, 43, 9, 11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60, 21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63};
static uint8_t zagzig[64];

static uint8_t qt_y[64], qt_uv[64];
static int16_t scale[64];

/* input: current command and its parameter words */
static uint32_t cur_cmd;
static uint32_t in_words[0x10000 * 2];
static uint32_t in_need, in_have;
static int busy;

/* output: decoded words waiting for DMA1 / CPU reads */
static uint32_t out_words[0x40000];
static uint32_t out_n, out_pos;
static uint32_t control;

static int s10(uint32_t v) { return ((int32_t)(v << 22)) >> 22; }

static void idct(int32_t *blk) {
    int64_t tmp[64];
    int32_t *src = blk;
    /* two 1-D passes, as the hardware does (columns then rows) */
    for (int pass = 0; pass < 2; pass++) {
        for (int x = 0; x < 8; x++)
            for (int y = 0; y < 8; y++) {
                int64_t sum = 0;
                for (int z = 0; z < 8; z++) sum += (int64_t)src[y + z * 8] * (scale[x + z * 8] / 8);
                tmp[x + y * 8] = (sum + 0xFFF) / 0x2000;
            }
        for (int i = 0; i < 64; i++) src[i] = (int32_t)tmp[i];
    }
}

/* Decode one 8x8 block from run-length halfwords. Returns 0 at end of data. */
static int block(int32_t *blk, const uint16_t **p, const uint16_t *end, const uint8_t *qt) {
    memset(blk, 0, 64 * sizeof *blk);
    uint16_t n;
    do { if (*p >= end) return 0; n = *(*p)++; } while (n == 0xFE00);
    int k = 0, q = (n >> 10) & 63;
    int val = s10(n) * qt[0];
    for (;;) {
        if (q == 0) val = s10(n) * 2;
        val = val < -0x400 ? -0x400 : val > 0x3FF ? 0x3FF : val;
        if (q > 0) blk[zagzig[k]] = val; else blk[k] = val;
        if (*p >= end) break;
        n = *(*p)++;
        k += ((n >> 10) & 63) + 1;
        if (k > 63) break;
        val = (s10(n) * qt[k] * q + 4) / 8;
    }
    idct(blk);
    return 1;
}

static void emit_rgb(int32_t *cr, int32_t *cb, int32_t *ys[4], int depth, int sign, int bit15) {
    uint8_t rgb[16 * 16 * 3];
    for (int by = 0; by < 2; by++)
        for (int bx = 0; bx < 2; bx++) {
            int32_t *yb = ys[by * 2 + bx];
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++) {
                    int px = bx * 8 + x, py = by * 8 + y;
                    int R = cr[(px / 2) + (py / 2) * 8], B = cb[(px / 2) + (py / 2) * 8];
                    int G = (int)(-0.3437 * B - 0.7143 * R);
                    R = (int)(1.402 * R); B = (int)(1.772 * B);
                    int Y = yb[x + y * 8];
                    int r = Y + R, g = Y + G, b = Y + B;
                    r = r < -128 ? -128 : r > 127 ? 127 : r;
                    g = g < -128 ? -128 : g > 127 ? 127 : g;
                    b = b < -128 ? -128 : b > 127 ? 127 : b;
                    if (!sign) { r ^= 0x80; g ^= 0x80; b ^= 0x80; }
                    uint8_t *o = &rgb[(px + py * 16) * 3];
                    o[0] = (uint8_t)r; o[1] = (uint8_t)g; o[2] = (uint8_t)b;
                }
        }
    if (depth == 2) {                           /* 24-bit: 768 bytes */
        for (int i = 0; i < 768; i += 4)
            out_words[out_n++] = rgb[i] | rgb[i + 1] << 8 | rgb[i + 2] << 16 | (uint32_t)rgb[i + 3] << 24;
    } else {                                    /* 15-bit: 512 bytes */
        for (int i = 0; i < 256; i += 2) {
            uint32_t p[2];
            for (int j = 0; j < 2; j++) {
                const uint8_t *c = &rgb[(i + j) * 3];
                p[j] = (uint32_t)((c[0] >> 3) | (c[1] >> 3) << 5 | (c[2] >> 3) << 10 | (bit15 ? 0x8000 : 0));
            }
            out_words[out_n++] = p[0] | p[1] << 16;
        }
    }
}

static void run_command(void) {
    uint32_t op = cur_cmd >> 29;
    if (op == 1) {                              /* decode macroblocks */
        int depth = (cur_cmd >> 27) & 3, sign = (cur_cmd >> 26) & 1, bit15 = (cur_cmd >> 25) & 1;
        const uint16_t *p = (const uint16_t *)in_words, *end = p + in_have * 2;
        out_n = out_pos = 0;
        static int32_t cr[64], cb[64], y[4][64];
        int32_t *ys[4] = {y[0], y[1], y[2], y[3]};
        while (p < end && out_n < sizeof out_words / 4 - 256) {
            if (depth >= 2) {
                if (!block(cr, &p, end, qt_uv) || !block(cb, &p, end, qt_uv)) break;
                if (!block(y[0], &p, end, qt_y) || !block(y[1], &p, end, qt_y) ||
                    !block(y[2], &p, end, qt_y) || !block(y[3], &p, end, qt_y)) break;
                emit_rgb(cr, cb, ys, depth == 2 ? 2 : 3, sign, bit15);
            } else {                            /* monochrome 8x8 */
                if (!block(y[0], &p, end, qt_y)) break;
                uint8_t px[64];
                for (int i = 0; i < 64; i++) { int v = y[0][i]; v = v < -128 ? -128 : v > 127 ? 127 : v; px[i] = (uint8_t)(sign ? v : v ^ 0x80); }
                if (depth == 1) for (int i = 0; i < 64; i += 4) out_words[out_n++] = px[i] | px[i+1] << 8 | px[i+2] << 16 | (uint32_t)px[i+3] << 24;
                else for (int i = 0; i < 64; i += 8) { uint32_t w = 0; for (int j = 0; j < 8; j++) w |= (uint32_t)(px[i + j] >> 4) << (j * 4); out_words[out_n++] = w; }
            }
        }
        if (getenv("AIRGIZ_MDECDBG")) {
            static int n; n++; if (n < 40) fprintf(stderr, "[mdec] decode cmd=%08X words=%u -> %u out words (%u macroblocks), qt0=%d sc0=%d\n",
                cur_cmd, in_have, out_n, out_n / (depth == 2 ? 192 : 128), qt_y[0], scale[0]);
            if (n % 25 == 0) { uint64_t s = 0; for (uint32_t i = 0; i < out_n; i++) s += (out_words[i] & 0xFF) + ((out_words[i] >> 8) & 0xFF); fprintf(stderr, "[mdec] decode #%d avg=%u\n", n, (unsigned)(s / (out_n * 2 + 1))); }
        }
    } else if (op == 2) {                       /* quantization tables */
        memcpy(qt_y, in_words, 64);
        if (cur_cmd & 1) memcpy(qt_uv, (uint8_t *)in_words + 64, 64);
    } else if (op == 3) {                       /* IDCT scale table */
        memcpy(scale, in_words, 128);
    }
    busy = 0;
}

void mdec_write_data(uint32_t w) {
    if (getenv("AIRGIZ_MDECDBG") && !busy) { static int n; if (n++ < 10) fprintf(stderr, "[mdec] command %08X\n", w); }
    if (!busy) {                                /* new command */
        cur_cmd = w; in_have = 0; busy = 1;
        uint32_t op = w >> 29;
        if (op == 1) in_need = w & 0xFFFF;
        else if (op == 2) in_need = (w & 1) ? 32 : 16;
        else if (op == 3) in_need = 32;
        else { busy = 0; return; }
        if (in_need == 0) run_command();
        return;
    }
    if (in_have < sizeof in_words / 4) in_words[in_have] = w;
    in_have++;
    if (in_have >= in_need) run_command();
}

int mdec_busy(void) { return busy; }
uint32_t mdec_available(void) { return out_n - out_pos; }
uint32_t mdec_read_data(void) { return out_pos < out_n ? out_words[out_pos++] : 0; }

void mdec_write_control(uint32_t v) {
    if (v & 0x80000000) { busy = 0; out_n = out_pos = 0; in_have = 0; }
    control = v & 0x60000000;
}

uint32_t mdec_status(void) {
    uint32_t s = 0;
    if (out_pos >= out_n) s |= 1u << 31;        /* output empty */
    if (busy) s |= 1u << 29;
    if ((control & 0x40000000) && busy) s |= 1u << 28;          /* wants input */
    if ((control & 0x20000000) && out_pos < out_n) s |= 1u << 27; /* has output */
    s |= ((cur_cmd >> 25) & 0xF) << 23;
    s |= busy ? ((in_need - in_have - 1) & 0xFFFF) : 0xFFFF;
    return s;
}

void mdec_init(void) { for (int i = 0; i < 64; i++) zagzig[zigzag[i]] = (uint8_t)i; }
