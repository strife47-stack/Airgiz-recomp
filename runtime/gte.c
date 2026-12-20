/* GTE: the PlayStation's geometry coprocessor (COP2).
 * Fixed-point 3D math: perspective transforms, lighting, color interpolation,
 * Z averaging, and a leading-zero counter. Follows the hardware's
 * saturation and flag behavior. */
#include "psx_runtime.h"
#include <stdio.h>
#include <string.h>

/* data registers */
#define VX(n)  ((int16_t)(c->gte_data[(n) * 2] & 0xFFFF))
#define VY(n)  ((int16_t)(c->gte_data[(n) * 2] >> 16))
#define VZ(n)  ((int16_t)(c->gte_data[(n) * 2 + 1] & 0xFFFF))
#define D(i)   c->gte_data[i]
#define CR(i)  c->gte_ctrl[i]

static int32_t ir[4];           /* IR0..IR3 kept as int */
static int64_t mac[4];
static uint32_t flag;
static int sf, lm;

static uint8_t unr_table[257];

void gte_init(void) {
    for (int i = 0; i < 257; i++) {
        int v = (0x40000 / (i + 0x100) + 1) / 2 - 0x101;
        unr_table[i] = (uint8_t)(v < 0 ? 0 : v);
    }
}

/* ------------------------------------------------------------ register file */
static void load_ir(CPU *c) {
    ir[0] = (int16_t)D(8); ir[1] = (int16_t)D(9); ir[2] = (int16_t)D(10); ir[3] = (int16_t)D(11);
    mac[0] = (int32_t)D(24); mac[1] = (int32_t)D(25); mac[2] = (int32_t)D(26); mac[3] = (int32_t)D(27);
}
static void store_ir(CPU *c) {
    D(8) = (uint32_t)(int16_t)ir[0]; D(9) = (uint32_t)(int16_t)ir[1];
    D(10) = (uint32_t)(int16_t)ir[2]; D(11) = (uint32_t)(int16_t)ir[3];
    D(24) = (uint32_t)(int32_t)mac[0]; D(25) = (uint32_t)(int32_t)mac[1];
    D(26) = (uint32_t)(int32_t)mac[2]; D(27) = (uint32_t)(int32_t)mac[3];
}

static uint32_t lzc(uint32_t v) {
    if (v & 0x80000000u) v = ~v;
    if (!v) return 32;
    uint32_t n = 0;
    while (!(v & 0x80000000u)) { v <<= 1; n++; }
    return n;
}

uint32_t gte_mfc2(CPU *c, int reg) {
    switch (reg) {
    case 1: case 3: case 5: case 8: case 9: case 10: case 11:
        return (uint32_t)(int32_t)(int16_t)D(reg);
    case 7: case 16: case 17: case 18: case 19:
        return D(reg) & 0xFFFF;
    case 15: return D(14);
    case 28: case 29: {
        int r = (int16_t)D(9) >> 7, g = (int16_t)D(10) >> 7, b = (int16_t)D(11) >> 7;
        r = r < 0 ? 0 : r > 31 ? 31 : r; g = g < 0 ? 0 : g > 31 ? 31 : g; b = b < 0 ? 0 : b > 31 ? 31 : b;
        return (uint32_t)(r | g << 5 | b << 10);
    }
    default: return D(reg);
    }
}

void gte_mtc2(CPU *c, int reg, uint32_t v) {
    switch (reg) {
    case 15: D(12) = D(13); D(13) = D(14); D(14) = v; D(15) = v; break;  /* SXYP pushes */
    case 28:
        D(28) = v & 0x7FFF;
        D(9) = (v & 31) << 7; D(10) = ((v >> 5) & 31) << 7; D(11) = ((v >> 10) & 31) << 7;
        break;
    case 29: break;                                                        /* ORGB read-only */
    case 30: D(30) = v; D(31) = lzc(v); break;                             /* leading zeros */
    case 31: break;
    default: D(reg) = v;
    }
}

uint32_t gte_cfc2(CPU *c, int reg) {
    switch (reg) {
    case 4: case 12: case 20: case 26: case 27: case 29: case 30:
        return (uint32_t)(int32_t)(int16_t)CR(reg);
    case 31: return CR(31);
    default: return CR(reg);
    }
}

void gte_ctc2(CPU *c, int reg, uint32_t v) {
    if (reg == 31) {
        v &= 0x7FFFF000;
        if (v & 0x7F87E000) v |= 0x80000000u;
    }
    CR(reg) = v;
}

/* ------------------------------------------------------------ math helpers */
static int64_t check_mac(int i, int64_t v) {          /* 44-bit overflow flags */
    if (v > 0x7FFFFFFFFFFll) flag |= 1u << (31 - i);
    else if (v < -0x80000000000ll) flag |= 1u << (28 - i);
    return (v << 20) >> 20;                            /* wrap to 44 bits */
}

static int32_t sat_ir(int i, int64_t v, int lm_) {
    int32_t lo = lm_ ? 0 : -0x8000;
    if (v < lo) { flag |= 1u << (25 - i); return lo; }
    if (v > 0x7FFF) { flag |= 1u << (25 - i); return 0x7FFF; }
    return (int32_t)v;
}

static void set_mac_ir(int i, int64_t v, int lm_) {   /* MACi = v >> sf; IRi = saturate */
    v = check_mac(i, v);
    mac[i] = v >> (sf * 12);
    ir[i] = sat_ir(i, mac[i], lm_);
}

static int64_t mac0_check(int64_t v) {
    if (v > 0x7FFFFFFFll) flag |= 1u << 16;
    else if (v < -0x80000000ll) flag |= 1u << 15;
    return v;
}

static uint32_t sat_sz(int64_t v) {
    if (v < 0) { flag |= 1u << 18; return 0; }
    if (v > 0xFFFF) { flag |= 1u << 18; return 0xFFFF; }
    return (uint32_t)v;
}

int gte_widescreen;   /* setting */
static int32_t sat_sxy(int axis, int64_t v) {
    if (v < -0x400) { flag |= 1u << (14 - axis); return -0x400; }
    if (v > 0x3FF) { flag |= 1u << (14 - axis); return 0x3FF; }
    return (int32_t)v;
}

static int32_t sat_ir0(int64_t v) {
    if (v < 0) { flag |= 1u << 12; return 0; }
    if (v > 0x1000) { flag |= 1u << 12; return 0x1000; }
    return (int32_t)v;
}

static uint32_t divide(uint32_t h, uint32_t sz3) {
    if (h >= sz3 * 2) { flag |= 1u << 17; return 0x1FFFF; }
    int z = 0; uint32_t d = sz3;
    while (d && !(d & 0x8000)) { d <<= 1; z++; }       /* leading zeros in 16 bits */
    uint32_t n = h << z;
    uint32_t u = unr_table[(d - 0x7FC0) >> 7] + 0x101;
    d = (0x2000080 - (d * u)) >> 8;
    d = (0x0000080 + (d * u)) >> 8;
    uint32_t q = (uint32_t)(((uint64_t)n * d + 0x8000) >> 16);
    return q > 0x1FFFF ? 0x1FFFF : q;
}

static void push_sz(CPU *c, int64_t v) { D(16) = D(17); D(17) = D(18); D(18) = D(19); D(19) = sat_sz(v); }

static void push_color(CPU *c) {
    int r = (int)(mac[1] >> 4), g = (int)(mac[2] >> 4), b = (int)(mac[3] >> 4);
    if (r < 0) { r = 0; flag |= 1u << 21; } else if (r > 255) { r = 255; flag |= 1u << 21; }
    if (g < 0) { g = 0; flag |= 1u << 20; } else if (g > 255) { g = 255; flag |= 1u << 20; }
    if (b < 0) { b = 0; flag |= 1u << 19; } else if (b > 255) { b = 255; flag |= 1u << 19; }
    D(20) = D(21); D(21) = D(22);
    D(22) = (uint32_t)(r | g << 8 | b << 16) | (D(6) & 0xFF000000u);
}

/* matrices: 0 = rotation, 1 = light, 2 = light color */
static int16_t mtx(CPU *c, int m, int r, int col) {
    int idx = r * 3 + col, base = m * 8;
    uint32_t w = CR(base + idx / 2);
    return (int16_t)((idx & 1) ? (w >> 16) : (w & 0xFFFF));
}

/* MAC = (T*0x1000 + M*V) >> sf for i=1..3 */
static void mat_vec(CPU *c, int m, const int32_t v[3], const int64_t t[3], int lm_) {
    for (int i = 0; i < 3; i++) {
        int64_t s = check_mac(i + 1, t[i] * 0x1000 + (int64_t)mtx(c, m, i, 0) * v[0]);
        s = check_mac(i + 1, s + (int64_t)mtx(c, m, i, 1) * v[1]);
        s = check_mac(i + 1, s + (int64_t)mtx(c, m, i, 2) * v[2]);
        set_mac_ir(i + 1, s, lm_);
    }
}

static void rtp(CPU *c, int n, int last) {
    int32_t v[3] = {VX(n), VY(n), VZ(n)};
    int64_t t[3] = {(int32_t)CR(5), (int32_t)CR(6), (int32_t)CR(7)};
    int64_t raw3 = 0;
    for (int i = 0; i < 3; i++) {
        int64_t s = check_mac(i + 1, t[i] * 0x1000 + (int64_t)mtx(c, 0, i, 0) * v[0]);
        s = check_mac(i + 1, s + (int64_t)mtx(c, 0, i, 1) * v[1]);
        s = check_mac(i + 1, s + (int64_t)mtx(c, 0, i, 2) * v[2]);
        if (i == 2) raw3 = s;
        mac[i + 1] = s >> (sf * 12);
        if (i < 2) ir[i + 1] = sat_ir(i + 1, mac[i + 1], lm);
    }
    /* IR3: saturates normally, but the flag test uses MAC3 >> 12 when sf = 0 */
    {
        int64_t v3 = mac[3];
        int32_t lo = lm ? 0 : -0x8000;
        ir[3] = (int32_t)(v3 < lo ? lo : v3 > 0x7FFF ? 0x7FFF : v3);
        int64_t f = raw3 >> 12;
        if (f < -0x8000 || f > 0x7FFF) flag |= 1u << 22;
    }
    push_sz(c, raw3 >> 12);
    uint32_t div = divide(CR(26) & 0xFFFF, D(19));
    /* widescreen: squeeze 3D horizontally by 3/4 so a 16:9 display shows a wider view */
    int64_t x = mac0_check((gte_widescreen ? ((int64_t)div * ir[1]) * 3 / 4 : (int64_t)div * ir[1]) + (int32_t)CR(24));
    int64_t y = mac0_check((int64_t)div * ir[2] + (int32_t)CR(25));
    int32_t sx = sat_sxy(0, x >> 16), sy = sat_sxy(1, y >> 16);
    D(12) = D(13); D(13) = D(14); D(14) = (uint32_t)(sx & 0xFFFF) | (uint32_t)sy << 16; D(15) = D(14);
    if (last) {
        int64_t m0 = mac0_check((int64_t)div * (int16_t)CR(27) + (int32_t)CR(28));
        mac[0] = (int32_t)m0;
        ir[0] = sat_ir0(m0 >> 12);
    }
}

/* depth cue: MAC = MAC + (FC - MAC) * IR0 (input MAC is unshifted, 'pre') */
static void depth_cue(CPU *c, const int64_t pre[3]) {
    int64_t fc[3] = {(int32_t)CR(21), (int32_t)CR(22), (int32_t)CR(23)};
    int32_t tmp[3];
    for (int i = 0; i < 3; i++) {
        int64_t d = check_mac(i + 1, fc[i] * 0x1000 - pre[i]) >> (sf * 12);
        tmp[i] = sat_ir(i + 1, d, 0);
    }
    for (int i = 0; i < 3; i++) set_mac_ir(i + 1, (int64_t)tmp[i] * ir[0] + pre[i], lm);
}

static void color_from_light(CPU *c, int depth, int color_mul) {
    /* (BK*0x1000 + LCM*IR) >> sf */
    int32_t v[3] = {ir[1], ir[2], ir[3]};
    int64_t bk[3] = {(int32_t)CR(13), (int32_t)CR(14), (int32_t)CR(15)};
    mat_vec(c, 2, v, bk, lm);
    if (color_mul) {
        int rgb[3] = {D(6) & 0xFF, (D(6) >> 8) & 0xFF, (D(6) >> 16) & 0xFF};
        int64_t pre[3];
        for (int i = 0; i < 3; i++) pre[i] = ((int64_t)rgb[i] * ir[i + 1]) << 4;
        if (depth) depth_cue(c, pre);
        else for (int i = 0; i < 3; i++) set_mac_ir(i + 1, pre[i], lm);
    }
    push_color(c);
}

static void normal_color(CPU *c, int n, int depth, int color_mul) {
    int32_t v[3] = {VX(n), VY(n), VZ(n)};
    int64_t zero[3] = {0, 0, 0};
    mat_vec(c, 1, v, zero, lm);
    color_from_light(c, depth, color_mul);
}

static void dpc_from(CPU *c, uint32_t rgbc) {
    int rgb[3] = {rgbc & 0xFF, (rgbc >> 8) & 0xFF, (rgbc >> 16) & 0xFF};
    int64_t pre[3];
    for (int i = 0; i < 3; i++) pre[i] = (int64_t)rgb[i] << 16;
    depth_cue(c, pre);
    push_color(c);
}

void gte_cmd(CPU *c, uint32_t cmd) {
    sf = (cmd >> 19) & 1;
    lm = (cmd >> 10) & 1;
    flag = 0;
    load_ir(c);
    switch (cmd & 0x3F) {
    case 0x01: rtp(c, 0, 1); break;                                   /* RTPS */
    case 0x30: rtp(c, 0, 0); rtp(c, 1, 0); rtp(c, 2, 1); break;      /* RTPT */
    case 0x06: {                                                      /* NCLIP */
        int64_t x0 = (int16_t)D(12), y0 = (int16_t)(D(12) >> 16), x1 = (int16_t)D(13), y1 = (int16_t)(D(13) >> 16);
        int64_t x2 = (int16_t)D(14), y2 = (int16_t)(D(14) >> 16);
        mac[0] = (int32_t)mac0_check(x0 * y1 + x1 * y2 + x2 * y0 - x0 * y2 - x1 * y0 - x2 * y1);
        break;
    }
    case 0x0C: {                                                      /* OP: cross product */
        int64_t d1 = (int16_t)CR(0), d2 = (int16_t)CR(2), d3 = (int16_t)CR(4);
        int64_t a = ir[1], b = ir[2], cc = ir[3];
        set_mac_ir(1, d2 * cc - d3 * b, lm);
        set_mac_ir(2, d3 * a - d1 * cc, lm);
        set_mac_ir(3, d1 * b - d2 * a, lm);
        break;
    }
    case 0x10: dpc_from(c, D(6)); break;                              /* DPCS */
    case 0x2A: for (int i = 0; i < 3; i++) dpc_from(c, D(20)); break; /* DPCT */
    case 0x11: {                                                      /* INTPL */
        int64_t pre[3] = {(int64_t)ir[1] << 12, (int64_t)ir[2] << 12, (int64_t)ir[3] << 12};
        depth_cue(c, pre); push_color(c); break;
    }
    case 0x12: {                                                      /* MVMVA */
        int mx = (cmd >> 17) & 3, vv = (cmd >> 15) & 3, cv = (cmd >> 13) & 3;
        int32_t v[3];
        if (vv < 3) { v[0] = VX(vv); v[1] = VY(vv); v[2] = VZ(vv); }
        else { v[0] = ir[1]; v[1] = ir[2]; v[2] = ir[3]; }
        int64_t t[3] = {0, 0, 0};
        if (cv == 0) { t[0] = (int32_t)CR(5); t[1] = (int32_t)CR(6); t[2] = (int32_t)CR(7); }
        else if (cv == 1) { t[0] = (int32_t)CR(13); t[1] = (int32_t)CR(14); t[2] = (int32_t)CR(15); }
        else if (cv == 2) { t[0] = (int32_t)CR(21); t[1] = (int32_t)CR(22); t[2] = (int32_t)CR(23); }
        if (mx == 3) {                                                /* garbage matrix (hardware quirk) */
            int64_t zero[3] = {0, 0, 0};
            mat_vec(c, 0, v, zero, lm);
        } else if (cv == 2) {                                         /* FC vector is bugged: only last column counts */
            for (int i = 0; i < 3; i++) {
                int64_t s = check_mac(i + 1, (int64_t)mtx(c, mx, i, 1) * v[1]);
                s = check_mac(i + 1, s + (int64_t)mtx(c, mx, i, 2) * v[2]);
                set_mac_ir(i + 1, s, lm);
            }
        } else mat_vec(c, mx, v, t, lm);
        break;
    }
    case 0x13: normal_color(c, 0, 1, 1); break;                       /* NCDS */
    case 0x14: {                                                      /* CDP */
        color_from_light(c, 1, 1); break;
    }
    case 0x16: for (int n = 0; n < 3; n++) normal_color(c, n, 1, 1); break; /* NCDT */
    case 0x1B: normal_color(c, 0, 0, 1); break;                       /* NCCS */
    case 0x1C: color_from_light(c, 0, 1); break;                      /* CC */
    case 0x1E: normal_color(c, 0, 0, 0); break;                       /* NCS */
    case 0x20: for (int n = 0; n < 3; n++) normal_color(c, n, 0, 0); break; /* NCT */
    case 0x28: for (int i = 1; i <= 3; i++) set_mac_ir(i, (int64_t)ir[i] * ir[i], lm); break; /* SQR */
    case 0x29: {                                                      /* DCPL */
        int rgb[3] = {D(6) & 0xFF, (D(6) >> 8) & 0xFF, (D(6) >> 16) & 0xFF};
        int64_t pre[3];
        for (int i = 0; i < 3; i++) pre[i] = ((int64_t)rgb[i] * ir[i + 1]) << 4;
        depth_cue(c, pre); push_color(c); break;
    }
    case 0x2D: {                                                      /* AVSZ3 */
        int64_t s = (int64_t)(int16_t)CR(29) * ((D(17) & 0xFFFF) + (D(18) & 0xFFFF) + (D(19) & 0xFFFF));
        mac[0] = (int32_t)mac0_check(s); D(7) = sat_sz(s >> 12); break;
    }
    case 0x2E: {                                                      /* AVSZ4 */
        int64_t s = (int64_t)(int16_t)CR(30) * ((D(16) & 0xFFFF) + (D(17) & 0xFFFF) + (D(18) & 0xFFFF) + (D(19) & 0xFFFF));
        mac[0] = (int32_t)mac0_check(s); D(7) = sat_sz(s >> 12); break;
    }
    case 0x3D: for (int i = 1; i <= 3; i++) set_mac_ir(i, (int64_t)ir[0] * ir[i], lm); push_color(c); break; /* GPF */
    case 0x3E: for (int i = 1; i <= 3; i++) set_mac_ir(i, (mac[i] << (sf * 12)) + (int64_t)ir[0] * ir[i], lm); push_color(c); break; /* GPL */
    case 0x3F: for (int n = 0; n < 3; n++) normal_color(c, n, 0, 1); break; /* NCCT */
    default: {
        static int warned;
        if (warned++ < 5) fprintf(stderr, "[gte] unknown command %02X\n", cmd & 0x3F);
    }
    }
    store_ir(c);
    if (flag & 0x7F87E000) flag |= 0x80000000u;
    CR(31) = flag;
}
