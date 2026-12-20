/* PS1 GPU: command parsing, VRAM, and a software rasterizer that draws
 * exactly what the hardware would at native resolution. The window code
 * (platform.c) shows the display area each frame. */
#include "gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint16_t gpu_vram[512][1024];
uint32_t gpu_draw_count, gpu_frames;

/* ------------------------------------------------------------------ state */
static uint32_t cmd[16]; static int ncmd, need;
static uint32_t read_latch;
static int display_disabled = 1;
static uint32_t disp_x, disp_y, disp_mode, disp_x1 = 0x260, disp_x2 = 0x260 + 2560, disp_y1 = 16, disp_y2 = 256;

static int tp_x, tp_y, tp_semi, tp_depth, dither, draw_to_display, tex_disable;
static int tw_mask_x, tw_mask_y, tw_off_x, tw_off_y;
static int da_x1, da_y1, da_x2 = 1023, da_y2 = 511, off_x, off_y;
static int mask_set, mask_check;

/* VRAM transfers */
static int xfer_dir, xfer_x, xfer_y, xfer_w, xfer_h, xfer_i;

/* polyline state */
static int pl_active, pl_gouraud, pl_semi, pl_have_prev, pl_expect_color;
static uint32_t pl_color, pl_prev_color; static int pl_px, pl_py;

static int sx11(uint32_t v) { return ((int32_t)(v << 21)) >> 21; }

/* ------------------------------------------------------------------ pixels */
static inline uint16_t blend(uint16_t back, uint16_t front, int mode) {
    int br = back & 31, bg = (back >> 5) & 31, bb = (back >> 10) & 31;
    int fr = front & 31, fg = (front >> 5) & 31, fb = (front >> 10) & 31;
    int r, g, b;
    switch (mode) {
    case 0: r = (br + fr) >> 1; g = (bg + fg) >> 1; b = (bb + fb) >> 1; break;
    case 1: r = br + fr; g = bg + fg; b = bb + fb; break;
    case 2: r = br - fr; g = bg - fg; b = bb - fb; break;
    default: r = br + (fr >> 2); g = bg + (fg >> 2); b = bb + (fb >> 2); break;
    }
    r = r < 0 ? 0 : r > 31 ? 31 : r; g = g < 0 ? 0 : g > 31 ? 31 : g; b = b < 0 ? 0 : b > 31 ? 31 : b;
    return (uint16_t)(r | g << 5 | b << 10 | (front & 0x8000));
}

static inline void plot(int x, int y, uint16_t c, int semi) {
    if (x < da_x1 || x > da_x2 || y < da_y1 || y > da_y2) return;
    uint16_t *p = &gpu_vram[y & 511][x & 1023];
    if (mask_check && (*p & 0x8000)) return;
    if (semi) c = blend(*p, c, tp_semi);
    *p = c | (uint16_t)(mask_set << 15);
}

/* Fetch a texel; 0x0000 means transparent. */
static inline uint16_t texel(int u, int v, int clut_x, int clut_y, int depth, int tx, int ty) {
    u &= 255; v &= 255;
    u = (u & ~(tw_mask_x * 8)) | ((tw_off_x & tw_mask_x) * 8);
    v = (v & ~(tw_mask_y * 8)) | ((tw_off_y & tw_mask_y) * 8);
    if (depth == 0) {
        uint16_t w = gpu_vram[(ty + v) & 511][(tx + u / 4) & 1023];
        int idx = (w >> ((u & 3) * 4)) & 15;
        return gpu_vram[clut_y & 511][(clut_x + idx) & 1023];
    }
    if (depth == 1) {
        uint16_t w = gpu_vram[(ty + v) & 511][(tx + u / 2) & 1023];
        int idx = (w >> ((u & 1) * 8)) & 255;
        return gpu_vram[clut_y & 511][(clut_x + idx) & 1023];
    }
    return gpu_vram[(ty + v) & 511][(tx + u) & 1023];
}

static const int dither_tab[4][4] = {{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};

/* Combine texel and vertex color (128 = 1.0) into a 15-bit pixel. */
static inline uint16_t shade(int x, int y, uint16_t t, int r, int g, int b, int textured, int raw, int dith) {
    int cr, cg, cb;
    if (textured) {
        if (raw) return t;
        cr = (t & 31) * r / 16; cg = ((t >> 5) & 31) * g / 16; cb = ((t >> 10) & 31) * b / 16;
    } else { cr = r; cg = g; cb = b; }
    if (dith) { int d = dither_tab[y & 3][x & 3]; cr += d; cg += d; cb += d; }
    cr = cr < 0 ? 0 : cr > 255 ? 255 : cr; cg = cg < 0 ? 0 : cg > 255 ? 255 : cg; cb = cb < 0 ? 0 : cb > 255 ? 255 : cb;
    return (uint16_t)((cr >> 3) | (cg >> 3) << 5 | (cb >> 3) << 10 | (textured ? (t & 0x8000) : 0));
}

/* ------------------------------------------------------------------ triangles */
typedef struct { int x, y, r, g, b, u, v; } Vtx;

static void triangle(Vtx a, Vtx b, Vtx c, int textured, int gouraud, int semi, int raw,
                     int clut_x, int clut_y, int depth, int tx, int ty) {
    int minx = a.x < b.x ? a.x : b.x; minx = minx < c.x ? minx : c.x;
    int maxx = a.x > b.x ? a.x : b.x; maxx = maxx > c.x ? maxx : c.x;
    int miny = a.y < b.y ? a.y : b.y; miny = miny < c.y ? miny : c.y;
    int maxy = a.y > b.y ? a.y : b.y; maxy = maxy > c.y ? maxy : c.y;
    if (maxx - minx >= 1024 || maxy - miny >= 512) return;   /* hardware rejects huge polys */
    long area = (long)(b.x - a.x) * (c.y - a.y) - (long)(b.y - a.y) * (c.x - a.x);
    if (area == 0) return;
    if (area < 0) { Vtx t = b; b = c; c = t; area = -area; }
    if (minx < da_x1) minx = da_x1;
    if (maxx > da_x2) maxx = da_x2;
    if (miny < da_y1) miny = da_y1;
    if (maxy > da_y2) maxy = da_y2;
    int dith = dither && (gouraud || (textured && !raw));
    gpu_draw_count++;
    for (int y = miny; y <= maxy; y++) {
        for (int x = minx; x <= maxx; x++) {
            long w0 = (long)(c.x - b.x) * (y - b.y) - (long)(c.y - b.y) * (x - b.x);
            long w1 = (long)(a.x - c.x) * (y - c.y) - (long)(a.y - c.y) * (x - c.x);
            long w2 = (long)(b.x - a.x) * (y - a.y) - (long)(b.y - a.y) * (x - a.x);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            /* top-left fill rule: pixels exactly on right/bottom edges aren't drawn */
            if (w0 == 0 && !((c.y > b.y) || (c.y == b.y && c.x < b.x))) continue;
            if (w1 == 0 && !((a.y > c.y) || (a.y == c.y && a.x < c.x))) continue;
            if (w2 == 0 && !((b.y > a.y) || (b.y == a.y && b.x < a.x))) continue;
            int r = a.r, g = a.g, bl = a.b;
            if (gouraud) {
                r = (int)((w0 * a.r + w1 * b.r + w2 * c.r) / area);
                g = (int)((w0 * a.g + w1 * b.g + w2 * c.g) / area);
                bl = (int)((w0 * a.b + w1 * b.b + w2 * c.b) / area);
            }
            uint16_t t = 0;
            if (textured) {
                int u = (int)((w0 * a.u + w1 * b.u + w2 * c.u) / area);
                int v = (int)((w0 * a.v + w1 * b.v + w2 * c.v) / area);
                t = texel(u, v, clut_x, clut_y, depth, tx, ty);
                if (t == 0) continue;
            }
            plot(x, y, shade(x, y, t, r, g, bl, textured, raw, dith), semi && (!textured || (t & 0x8000)));
        }
    }
}

static void polygon(void) {
    uint32_t op = cmd[0] >> 24;
    int gouraud = op & 0x10, quad = op & 8, tex = (op & 4) && !tex_disable, semi = op & 2, raw = op & 1;
    int nv = quad ? 4 : 3, k = 0;
    Vtx v[4]; int clut_x = 0, clut_y = 0, depth = tp_depth, tx = tp_x, ty = tp_y;
    uint32_t color = cmd[0];
    for (int i = 0; i < nv; i++) {
        if (i > 0 && gouraud) color = cmd[k];
        if (i == 0 || gouraud) k++;
        uint32_t xy = cmd[k++];
        v[i].x = sx11(xy) + off_x; v[i].y = sx11(xy >> 16) + off_y;
        v[i].r = color & 0xFF; v[i].g = (color >> 8) & 0xFF; v[i].b = (color >> 16) & 0xFF;
        v[i].u = v[i].v = 0;
        if (op & 4) {
            uint32_t uv = cmd[k++];
            v[i].u = uv & 0xFF; v[i].v = (uv >> 8) & 0xFF;
            if (i == 0) { clut_x = ((uv >> 16) & 0x3F) * 16; clut_y = (uv >> 22) & 0x1FF; }
            if (i == 1) {
                uint32_t tp = uv >> 16;
                tx = (tp & 15) * 64; ty = ((tp >> 4) & 1) * 256;
                depth = (tp >> 7) & 3; if (depth == 3) depth = 2;
                tp_x = tx; tp_y = ty; tp_semi = (tp >> 5) & 3; tp_depth = depth;
            }
        }
    }
    if (!gouraud) for (int i = 1; i < nv; i++) { v[i].r = v[0].r; v[i].g = v[0].g; v[i].b = v[0].b; }
    triangle(v[0], v[1], v[2], tex, gouraud, semi, raw, clut_x, clut_y, depth, tx, ty);
    if (quad) triangle(v[1], v[2], v[3], tex, gouraud, semi, raw, clut_x, clut_y, depth, tx, ty);
}

/* ------------------------------------------------------------------ rectangles */
static void rectangle(void) {
    uint32_t op = cmd[0] >> 24;
    int size = (op >> 3) & 3, tex = (op & 4) && !tex_disable, semi = op & 2, raw = op & 1, k = 1;
    int r = cmd[0] & 0xFF, g = (cmd[0] >> 8) & 0xFF, b = (cmd[0] >> 16) & 0xFF;
    uint32_t xy = cmd[k++];
    int x0 = sx11(xy) + off_x, y0 = sx11(xy >> 16) + off_y;
    int u0 = 0, v0 = 0, clut_x = 0, clut_y = 0;
    if (op & 4) {
        uint32_t uv = cmd[k++];
        u0 = uv & 0xFF; v0 = (uv >> 8) & 0xFF;
        clut_x = ((uv >> 16) & 0x3F) * 16; clut_y = (uv >> 22) & 0x1FF;
    }
    int w, h;
    if (size == 0) { w = cmd[k] & 0x3FF; h = (cmd[k] >> 16) & 0x1FF; }
    else if (size == 1) w = h = 1; else if (size == 2) w = h = 8; else w = h = 16;
    gpu_draw_count++;
    for (int y = 0; y < h; y++) {
        int py = y0 + y;
        if (py < da_y1 || py > da_y2) continue;
        for (int x = 0; x < w; x++) {
            int px = x0 + x;
            if (px < da_x1 || px > da_x2) continue;
            uint16_t t = 0;
            if (tex) { t = texel(u0 + x, v0 + y, clut_x, clut_y, tp_depth, tp_x, tp_y); if (!t) continue; }
            plot(px, py, shade(px, py, t, r, g, b, tex, raw, 0), semi && (!tex || (t & 0x8000)));
        }
    }
}

/* ------------------------------------------------------------------ lines */
static void line(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int gouraud, int semi) {
    int dx = abs(x1 - x0), dy = abs(y1 - y0), n = dx > dy ? dx : dy;
    if (dx >= 1024 || dy >= 512) return;
    gpu_draw_count++;
    for (int i = 0; i <= n; i++) {
        int x = n ? x0 + (x1 - x0) * i / n : x0, y = n ? y0 + (y1 - y0) * i / n : y0;
        int r = c0 & 0xFF, g = (c0 >> 8) & 0xFF, b = (c0 >> 16) & 0xFF;
        if (gouraud && n) {
            r += (((int)(c1 & 0xFF)) - r) * i / n;
            g += (((int)((c1 >> 8) & 0xFF)) - g) * i / n;
            b += (((int)((c1 >> 16) & 0xFF)) - b) * i / n;
        }
        plot(x, y, shade(x, y, 0, r, g, b, 0, 0, dither && gouraud), semi);
    }
}

/* ------------------------------------------------------------------ commands */
static int cmd_len(uint32_t w) {
    uint8_t op = w >> 24;
    if (op >= 0x20 && op < 0x40) {
        int quad = op & 8, tex = op & 4, gour = op & 16, verts = quad ? 4 : 3;
        return 1 + verts * (1 + (tex ? 1 : 0)) + (gour ? verts - 1 : 0);
    }
    if (op >= 0x40 && op < 0x60) return (op & 8) ? -1 : ((op & 16) ? 4 : 3);
    if (op >= 0x60 && op < 0x80) { int size = (op >> 3) & 3; return 2 + ((op & 4) ? 1 : 0) + (size == 0 ? 1 : 0); }
    if (op == 0x02) return 3;
    if (op >= 0x80 && op < 0xA0) return 4;
    if (op >= 0xA0 && op < 0xE0) return 3;
    return 1;
}

static void execute(void) {
    uint8_t op = cmd[0] >> 24;
    if (op >= 0x20 && op < 0x40) { polygon(); return; }
    if (op >= 0x40 && op < 0x60) {             /* single line */
        int g = op & 0x10;
        uint32_t c0 = cmd[0], c1 = g ? cmd[2] : cmd[0];
        uint32_t p0 = cmd[1], p1 = g ? cmd[3] : cmd[2];
        line(sx11(p0) + off_x, sx11(p0 >> 16) + off_y, c0, sx11(p1) + off_x, sx11(p1 >> 16) + off_y, c1, g, op & 2);
        return;
    }
    if (op >= 0x60 && op < 0x80) { rectangle(); return; }
    switch (op) {
    case 0x02: {                                /* fill (ignores draw area and mask) */
        uint16_t c = (uint16_t)(((cmd[0] >> 3) & 31) | ((cmd[0] >> 11) & 31) << 5 | ((cmd[0] >> 19) & 31) << 10);
        int x = cmd[1] & 0x3F0, y = (cmd[1] >> 16) & 0x1FF;
        int w = ((cmd[2] & 0x3FF) + 15) & ~15, h = (cmd[2] >> 16) & 0x1FF;
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) gpu_vram[(y + j) & 511][(x + i) & 1023] = c;
        return;
    }
    case 0x80: {                                /* VRAM -> VRAM copy */
        int sx = cmd[1] & 0x3FF, sy = (cmd[1] >> 16) & 0x1FF, dx = cmd[2] & 0x3FF, dy = (cmd[2] >> 16) & 0x1FF;
        int w = ((cmd[3] & 0xFFFF) - 1) % 1024 + 1, h = (((cmd[3] >> 16) - 1) & 0x1FF) + 1;
        static uint16_t tmp[1024];
        for (int j = 0; j < h; j++) {
            for (int i = 0; i < w; i++) tmp[i] = gpu_vram[(sy + j) & 511][(sx + i) & 1023];
            for (int i = 0; i < w; i++) {
                uint16_t *p = &gpu_vram[(dy + j) & 511][(dx + i) & 1023];
                if (mask_check && (*p & 0x8000)) continue;
                *p = tmp[i] | (uint16_t)(mask_set << 15);
            }
        }
        return;
    }
    case 0xE1:
        tp_x = (cmd[0] & 15) * 64; tp_y = ((cmd[0] >> 4) & 1) * 256; tp_semi = (cmd[0] >> 5) & 3;
        tp_depth = (cmd[0] >> 7) & 3; if (tp_depth == 3) tp_depth = 2;
        dither = (cmd[0] >> 9) & 1; draw_to_display = (cmd[0] >> 10) & 1; tex_disable = 0;
        return;
    case 0xE2:
        tw_mask_x = cmd[0] & 31; tw_mask_y = (cmd[0] >> 5) & 31;
        tw_off_x = (cmd[0] >> 10) & 31; tw_off_y = (cmd[0] >> 15) & 31; return;
    case 0xE3: da_x1 = cmd[0] & 0x3FF; da_y1 = (cmd[0] >> 10) & 0x1FF; return;
    case 0xE4: da_x2 = cmd[0] & 0x3FF; da_y2 = (cmd[0] >> 10) & 0x1FF; return;
    case 0xE5: off_x = sx11(cmd[0]); off_y = sx11(cmd[0] >> 11); return;
    case 0xE6: mask_set = cmd[0] & 1; mask_check = (cmd[0] >> 1) & 1; return;
    default: return;
    }
}

static void put_pixel(uint16_t v) {
    int px = xfer_i % xfer_w, py = xfer_i / xfer_w;
    uint16_t *p = &gpu_vram[(xfer_y + py) & 511][(xfer_x + px) & 1023];
    if (!(mask_check && (*p & 0x8000))) *p = v | (uint16_t)(mask_set << 15);
    xfer_i++;
}

static void polyline_word(uint32_t w) {
    if (ncmd == 0) {                            /* first word: command + color */
        pl_gouraud = (w >> 24) & 0x10; pl_semi = (w >> 24) & 2;
        pl_color = w; pl_have_prev = 0; pl_expect_color = 0; ncmd = 1;
        return;
    }
    if ((w & 0xF000F000) == 0x50005000 && pl_have_prev) { pl_active = 0; ncmd = 0; return; }
    if (pl_expect_color) { pl_color = w; pl_expect_color = 0; return; }
    int x = sx11(w) + off_x, y = sx11(w >> 16) + off_y;
    if (pl_have_prev) line(pl_px, pl_py, pl_prev_color, x, y, pl_color, pl_gouraud, pl_semi);
    pl_px = x; pl_py = y; pl_prev_color = pl_color; pl_have_prev = 1;
    if (pl_gouraud) pl_expect_color = 1;
}

void gpu_gp0(uint32_t w) {
    if (xfer_dir == 1) {
        put_pixel((uint16_t)w);
        if (xfer_i < xfer_w * xfer_h) put_pixel((uint16_t)(w >> 16));
        if (xfer_i >= xfer_w * xfer_h) xfer_dir = 0;
        return;
    }
    if (pl_active) { polyline_word(w); return; }
    if (ncmd == 0) {
        need = cmd_len(w);
        if (need == -1) { pl_active = 1; polyline_word(w); return; }
    }
    cmd[ncmd++] = w;
    if (ncmd < need) return;
    ncmd = 0;
    uint8_t op = cmd[0] >> 24;
    if (op >= 0xA0 && op < 0xE0) {
        xfer_x = cmd[1] & 0x3FF; xfer_y = (cmd[1] >> 16) & 0x1FF;
        xfer_w = ((cmd[2] & 0xFFFF) - 1) % 1024 + 1; xfer_h = (((cmd[2] >> 16) - 1) & 0x1FF) + 1;
        xfer_i = 0; xfer_dir = op < 0xC0 ? 1 : 2;
        return;
    }
    execute();
}

uint32_t gpu_display_info(char *out, int n) {
    static const int widths[] = {256, 320, 512, 640};
    int w = (disp_mode & 0x40) ? 368 : widths[disp_mode & 3], h = (disp_mode & 4) ? 480 : 240;
    return (uint32_t)snprintf(out, (size_t)n, "display %s %dx%d from vram (%u,%u)", display_disabled ? "off" : "on", w, h, disp_x, disp_y);
}

void gpu_gp1(uint32_t w) {
    switch (w >> 24) {
    case 0x00: ncmd = 0; xfer_dir = 0; pl_active = 0; display_disabled = 1; break;
    case 0x01: ncmd = 0; xfer_dir = 0; pl_active = 0; break;
    case 0x03: display_disabled = w & 1; break;
    case 0x05: disp_x = w & 0x3FE; disp_y = (w >> 10) & 0x1FF; break;
    case 0x06: disp_x1 = w & 0xFFF; disp_x2 = (w >> 12) & 0xFFF; break;
    case 0x07: disp_y1 = w & 0x3FF; disp_y2 = (w >> 10) & 0x3FF; break;
    case 0x08: disp_mode = w & 0xFF; break;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F:
        switch (w & 7) {
        case 2: read_latch = (uint32_t)(tw_mask_x | tw_mask_y << 5 | tw_off_x << 10 | tw_off_y << 15); break;
        case 3: read_latch = (uint32_t)(da_x1 | da_y1 << 10); break;
        case 4: read_latch = (uint32_t)(da_x2 | da_y2 << 10); break;
        case 5: read_latch = (uint32_t)((off_x & 0x7FF) | (off_y & 0x7FF) << 11); break;
        case 7: read_latch = 2; break;
        }
        break;
    default: break;
    }
}

uint32_t gpu_read(void) {
    if (xfer_dir == 2) {
        int px = xfer_i % xfer_w, py = xfer_i / xfer_w;
        uint32_t lo = gpu_vram[(xfer_y + py) & 511][(xfer_x + px) & 1023]; xfer_i++;
        px = xfer_i % xfer_w; py = xfer_i / xfer_w;
        uint32_t hi = gpu_vram[(xfer_y + py) & 511][(xfer_x + px) & 1023]; xfer_i++;
        if (xfer_i >= xfer_w * xfer_h) xfer_dir = 0;
        return lo | hi << 16;
    }
    return read_latch;
}

uint32_t gpu_status(uint32_t frame) {
    uint32_t s = 0x1C000000 | (display_disabled ? 0x00800000 : 0);
    s |= (uint32_t)(tp_x / 64) | (uint32_t)(tp_y / 256) << 4 | (uint32_t)tp_semi << 5 | (uint32_t)tp_depth << 7;
    s |= (uint32_t)dither << 9 | (uint32_t)draw_to_display << 10 | (uint32_t)mask_set << 11 | (uint32_t)mask_check << 12;
    s |= (disp_mode & 0x3F) << 17 | ((disp_mode >> 6) & 1) << 16;
    if (xfer_dir == 2) s |= 0x08000000;
    if (frame & 1) s |= 0x80000000;
    return s;
}

/* ------------------------------------------------------------------ output */
/* Convert the visible display area to 32-bit RGB (0x00RRGGBB). */
void gpu_frame_rgb(uint32_t *out, int *w_out, int *h_out) {
    static const int widths[] = {256, 320, 512, 640};
    int w = (disp_mode & 0x40) ? 368 : widths[disp_mode & 3];
    int h = (disp_mode & 4) ? 480 : 240;
    int lines = (int)disp_y2 - (int)disp_y1;
    if (disp_mode & 4) lines *= 2;
    if (lines > 0 && lines < h) h = lines;
    *w_out = w; *h_out = h;
    if (display_disabled) { memset(out, 0, (size_t)w * h * 4); return; }
    int rgb24 = (disp_mode >> 4) & 1;
    for (int y = 0; y < h; y++) {
        uint32_t *o = out + y * w;
        int vy = (disp_y + y) & 511;
        if (!rgb24) {
            for (int x = 0; x < w; x++) {
                uint16_t p = gpu_vram[vy][(disp_x + x) & 1023];
                uint32_t r = (p & 31) << 3, g = ((p >> 5) & 31) << 3, b = ((p >> 10) & 31) << 3;
                o[x] = (r | r >> 5) << 16 | (g | g >> 5) << 8 | (b | b >> 5);
            }
        } else {                                /* 24-bit mode (movies) */
            const uint8_t *row = (const uint8_t *)&gpu_vram[vy][0];
            for (int x = 0; x < w; x++) {
                int byte = (int)disp_x * 2 + x * 3;
                uint32_t r = row[byte % 2048], g = row[(byte + 1) % 2048], b = row[(byte + 2) % 2048];
                o[x] = r << 16 | g << 8 | b;
            }
        }
    }
}

void gpu_dump_vram(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n1024 512\n255\n");
    for (int y = 0; y < 512; y++)
        for (int x = 0; x < 1024; x++) {
            uint16_t p = gpu_vram[y][x];
            uint8_t rgb[3] = {(uint8_t)((p & 31) << 3), (uint8_t)(((p >> 5) & 31) << 3), (uint8_t)(((p >> 10) & 31) << 3)};
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

extern void platform_present(void);
void gpu_vblank(void) {
    gpu_frames++;
    static const char *dump = (const char *)1;
    if (dump == (const char *)1) dump = getenv("AIRGIZ_VRAMDUMP");
    if (dump && gpu_frames % 60 == 0) {
        char path[256]; snprintf(path, sizeof path, "%s/vram_%04u.ppm", dump, gpu_frames / 60);
        gpu_dump_vram(path);
    }
    platform_present();
}
