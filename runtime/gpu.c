/* GPU front end: parses GP0/GP1 command streams and keeps VRAM.
 * Phase 3 adds the OpenGL renderer that draws what's queued here. */
#include "gpu.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

uint16_t gpu_vram[512][1024];
uint32_t gpu_draw_count, gpu_frames;

static uint32_t cmd[16]; static int ncmd, need;
static uint32_t read_latch;
static int display_disabled = 1;
/* VRAM transfers */
static int xfer_dir, xfer_x, xfer_y, xfer_w, xfer_h, xfer_i, xfer_n;

/* Number of words for each GP0 command (polygons / lines / rects / misc). */
static int cmd_len(uint32_t w) {
    uint8_t op = w >> 24;
    if (op >= 0x20 && op < 0x40) {           /* polygons */
        int quad = op & 8, tex = op & 4, gour = op & 16, verts = quad ? 4 : 3;
        return 1 + verts * (1 + (tex ? 1 : 0)) + (gour ? verts - 1 : 0);
    }
    if (op >= 0x40 && op < 0x60) return (op & 8) ? -1 : ((op & 16) ? 4 : 3); /* polyline: until terminator */
    if (op >= 0x60 && op < 0x80) {           /* rectangles */
        int size = (op >> 3) & 3;
        return 2 + ((op & 4) ? 1 : 0) + (size == 0 ? 1 : 0);
    }
    if (op == 0x02) return 3;                /* fill */
    if (op >= 0x80 && op < 0xA0) return 4;   /* vram->vram */
    if (op >= 0xA0 && op < 0xE0) return 3;   /* cpu<->vram */
    return 1;
}

static void execute(void) {
    uint8_t op = cmd[0] >> 24;
    if (op >= 0xA0 && op < 0xC0) {           /* CPU -> VRAM upload */
        xfer_dir = 1; xfer_x = cmd[1] & 0x3FF; xfer_y = (cmd[1] >> 16) & 0x1FF;
        xfer_w = ((cmd[2] & 0xFFFF) - 1) % 1024 + 1; xfer_h = (((cmd[2] >> 16) - 1) & 0x1FF) + 1;
        xfer_i = 0; xfer_n = (xfer_w * xfer_h + 1) / 2;
        return;
    }
    if (op >= 0xC0 && op < 0xE0) {           /* VRAM -> CPU readback */
        xfer_dir = 2; xfer_x = cmd[1] & 0x3FF; xfer_y = (cmd[1] >> 16) & 0x1FF;
        xfer_w = ((cmd[2] & 0xFFFF) - 1) % 1024 + 1; xfer_h = (((cmd[2] >> 16) - 1) & 0x1FF) + 1;
        xfer_i = 0; xfer_n = (xfer_w * xfer_h + 1) / 2;
        return;
    }
    if (op >= 0x20 && op < 0x80) gpu_draw_count++;
    /* phase 3: hand cmd[] to the renderer */
}

static void put_pixel(uint16_t v) {
    int px = xfer_i % xfer_w, py = xfer_i / xfer_w;
    gpu_vram[(xfer_y + py) & 511][(xfer_x + px) & 1023] = v;
    xfer_i++;
}

void gpu_gp0(uint32_t w) {
    if (xfer_dir == 1) {
        put_pixel((uint16_t)w);
        if (xfer_i < xfer_w * xfer_h) put_pixel((uint16_t)(w >> 16));
        if (xfer_i >= xfer_w * xfer_h) xfer_dir = 0;
        return;
    }
    if (ncmd == 0) { need = cmd_len(w); }
    if (need == -1) {                         /* polyline: collect until 0x5xxx5xxx */
        if (ncmd > 2 && (w & 0xF000F000) == 0x50005000) { ncmd = 0; gpu_draw_count++; return; }
        if (ncmd < 16) cmd[ncmd] = w;
        ncmd++;
        return;
    }
    cmd[ncmd++] = w;
    if (ncmd >= need) { execute(); ncmd = 0; }
}

static uint32_t disp_x, disp_y, disp_mode;
uint32_t gpu_display_info(char *out, int n) {
    static const int widths[] = {256, 320, 512, 640};
    int w = (disp_mode & 0x40) ? 368 : widths[disp_mode & 3], h = (disp_mode & 4) ? 480 : 240;
    return (uint32_t)snprintf(out, (size_t)n, "display %s %dx%d from vram (%u,%u)", display_disabled ? "off" : "on", w, h, disp_x, disp_y);
}

void gpu_gp1(uint32_t w) {
    switch (w >> 24) {
    case 0x05: disp_x = w & 0x3FF; disp_y = (w >> 10) & 0x1FF; break;
    case 0x08: disp_mode = w & 0xFF; break;
    case 0x00: ncmd = 0; xfer_dir = 0; display_disabled = 1; break;   /* reset */
    case 0x01: ncmd = 0; xfer_dir = 0; break;                          /* reset command buffer */
    case 0x03: display_disabled = w & 1; break;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F:
        read_latch = (w & 7) == 7 ? 2 : 0; break;                      /* GPU info: version 2 */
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
    /* ready for commands, ready to send VRAM, ready for DMA; bit 31 = odd field */
    uint32_t s = 0x1C000000 | (display_disabled ? 0x00800000 : 0);
    if (xfer_dir == 2) s |= 0x08000000;
    if (frame & 1) s |= 0x80000000;
    return s;
}

/* Debug: write all of VRAM (1024x512, 15-bit) to a PPM image */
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

void gpu_vblank(void) {
    gpu_frames++;
    static const char *dump = (const char *)1;
    if (dump == (const char *)1) dump = getenv("AIRGIZ_VRAMDUMP");
    if (dump && gpu_frames % 60 == 0) {
        char path[256]; snprintf(path, sizeof path, "%s/vram_%04u.ppm", dump, gpu_frames / 60);
        gpu_dump_vram(path);
    }
}
