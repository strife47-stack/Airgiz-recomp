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

static int da_x1, da_y1, da_x2 = 1023, da_y2 = 511;
static int tp_x, tp_y, tp_depth, dither, draw_to_display, tex_disable;
static __thread int tp_semi;
static __thread int tw_mask_x, tw_mask_y, tw_off_x, tw_off_y;
static int off_x, off_y;
static __thread int mask_set, mask_check;

/* VRAM transfers */
static int xfer_dir, xfer_x, xfer_y, xfer_w, xfer_h, xfer_i;

/* polyline state */
static int pl_active, pl_gouraud, pl_semi, pl_have_prev, pl_expect_color;
static uint32_t pl_color, pl_prev_color; static int pl_px, pl_py;

static int sx11(uint32_t v) { return ((int32_t)(v << 21)) >> 21; }

/* Resolution scaling: everything is drawn into native VRAM (the game reads
 * it back and samples textures from it) and, when scale > 1, a second time
 * into a high-resolution copy that is what the player sees. */
int gpu_scale = 1;                      /* requested by settings */
static int S = 1;                       /* active scale of the hi-res copy */
static uint16_t *hires;                 /* (1024*S) x (512*S) */
static __thread uint16_t *tgt; static __thread int tgt_stride, ts;   /* current draw target (per thread) */
static __thread int tx1, ty1, tx2, ty2;  /* draw area in target pixels */

static void target_native(void) {
    tgt = &gpu_vram[0][0]; tgt_stride = 1024; ts = 1;
    tx1 = da_x1; ty1 = da_y1; tx2 = da_x2; ty2 = da_y2;
}
static void target_hires(void) {
    tgt = hires; tgt_stride = 1024 * S; ts = S;
    tx1 = da_x1 * S; ty1 = da_y1 * S; tx2 = (da_x2 + 1) * S - 1; ty2 = (da_y2 + 1) * S - 1;
}

/* ---- deferred, multi-threaded hi-res drawing ----
 * Hi-res draws are queued with a snapshot of the drawing state and rendered
 * by all CPU cores in horizontal bands before anything needs the result. */
#include <pthread.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "gpu_jobs.h"
#define HIRES_ON (S > 1 && (hires || gl_active))
#define MAX_JOBS 32768
static Job *jobs; static int njobs;
static int nthreads = 1;
static pthread_t workers[32];
static pthread_mutex_t job_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_cv = PTHREAD_COND_INITIALIZER, done_cv = PTHREAD_COND_INITIALIZER;
static int job_gen, jobs_left;

static void triangle(Vtx a, Vtx b, Vtx c, int textured, int gouraud, int semi, int raw,
                     int clut_x, int clut_y, int depth, int tx, int ty);
static void rect_pass(int x0, int y0, int w, int h, int u0, int v0, int clut_x, int clut_y,
                      int r, int g, int b, int tex, int raw, int semi, int depth, int tx, int ty);
static void line1(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int gouraud, int semi);

/* rows of native VRAM changed since the last GPU upload */
uint32_t gpu_flips;   /* display buffer swaps: the game's own frame rate */
int vram_dirty_y0 = 0, vram_dirty_y1 = 511;
static void vram_dirty(int y, int h) {
    if (h <= 0) return;
    if (h >= 512 || y < 0 || y + h > 512) { vram_dirty_y0 = 0; vram_dirty_y1 = 511; return; }
    if (y < vram_dirty_y0) vram_dirty_y0 = y;
    if (y + h - 1 > vram_dirty_y1) vram_dirty_y1 = y + h - 1;
}
static Job *job_new(int kind) {
    extern void gpu_flush(void);
    if (njobs == MAX_JOBS) gpu_flush();
    Job *j = &jobs[njobs++];
    j->kind = (uint8_t)kind;
    if (kind != JOB_SYNC) vram_dirty(da_y1, da_y2 - da_y1 + 1);
    j->da[0] = da_x1; j->da[1] = da_y1; j->da[2] = da_x2; j->da[3] = da_y2;
    j->tw[0] = tw_mask_x; j->tw[1] = tw_mask_y; j->tw[2] = tw_off_x; j->tw[3] = tw_off_y;
    j->mset = mask_set; j->mcheck = mask_check; j->semi_mode = tp_semi;
    return j;
}

static void run_jobs(int band, int bands) {
    int H = 512 * S, lo = H * band / bands, hi = H * (band + 1) / bands - 1;
    for (int k = 0; k < njobs; k++) {
        const Job *j = &jobs[k];
        tw_mask_x = j->tw[0]; tw_mask_y = j->tw[1]; tw_off_x = j->tw[2]; tw_off_y = j->tw[3];
        mask_set = j->mset; mask_check = j->mcheck; tp_semi = j->semi_mode;
        tgt = hires; tgt_stride = 1024 * S; ts = S;
        tx1 = j->da[0] * S; ty1 = j->da[1] * S; tx2 = (j->da[2] + 1) * S - 1; ty2 = (j->da[3] + 1) * S - 1;
        if (ty1 < lo) ty1 = lo;
        if (ty2 > hi) ty2 = hi;
        if (ty1 > ty2) continue;
        if (j->kind == JOB_TRI)
            triangle(j->v[0], j->v[1], j->v[2], j->textured, j->gouraud, j->semi, j->raw, j->clut_x, j->clut_y, j->depth, j->tx, j->ty);
        else if (j->kind == JOB_RECT)
            rect_pass(j->x0, j->y0, j->w, j->h, j->u0, j->v0, j->clut_x, j->clut_y, j->r, j->g, j->b, j->textured, j->raw, j->semi, j->depth, j->tx, j->ty);
        else
            line1(j->v[0].x, j->v[0].y, j->c0, j->v[1].x, j->v[1].y, j->c1, j->gouraud, j->semi);
    }
}

static void *worker_main(void *arg) {
    int band = (int)(intptr_t)arg, seen = 0;
    for (;;) {
        pthread_mutex_lock(&job_mu);
        while (job_gen == seen) pthread_cond_wait(&job_cv, &job_mu);
        seen = job_gen;
        pthread_mutex_unlock(&job_mu);
        run_jobs(band, nthreads);
        pthread_mutex_lock(&job_mu);
        if (--jobs_left == 0) pthread_cond_signal(&done_cv);
        pthread_mutex_unlock(&job_mu);
    }
    return NULL;
}

static void pool_init(void) {
    static int ready;
    if (ready) return;
    ready = 1;
    jobs = malloc(sizeof(Job) * MAX_JOBS);
    int cpus = 1;
#ifdef _WIN32
    SYSTEM_INFO si; GetSystemInfo(&si); cpus = (int)si.dwNumberOfProcessors;
#else
    cpus = (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
    nthreads = cpus < 1 ? 1 : cpus > 16 ? 16 : cpus;
    for (int i = 1; i < nthreads; i++) pthread_create(&workers[i], NULL, worker_main, (void *)(intptr_t)i);
}

/* Render all queued hi-res draws (main thread takes band 0). */
void gpu_flush(void) {
    if (!njobs) return;
    if (gl_active) { gl_render_jobs(jobs, njobs); njobs = 0; return; }
    if (nthreads > 1) {
        pthread_mutex_lock(&job_mu);
        jobs_left = nthreads - 1; job_gen++;
        pthread_cond_broadcast(&job_cv);
        pthread_mutex_unlock(&job_mu);
    }
    /* main thread draws band 0 with its own state saved/restored */
    uint16_t *st = tgt; int sst = tgt_stride, sts = ts, a = tx1, b = ty1, c = tx2, d = ty2;
    int m0 = tw_mask_x, m1 = tw_mask_y, m2 = tw_off_x, m3 = tw_off_y, ms = mask_set, mc = mask_check, sm = tp_semi;
    run_jobs(0, nthreads);
    tgt = st; tgt_stride = sst; ts = sts; tx1 = a; ty1 = b; tx2 = c; ty2 = d;
    tw_mask_x = m0; tw_mask_y = m1; tw_off_x = m2; tw_off_y = m3; mask_set = ms; mask_check = mc; tp_semi = sm;
    if (nthreads > 1) {
        pthread_mutex_lock(&job_mu);
        while (jobs_left) pthread_cond_wait(&done_cv, &job_mu);
        pthread_mutex_unlock(&job_mu);
    }
    njobs = 0;
}

/* copy a native VRAM rectangle into the hi-res copy (nearest neighbour) */
static void hires_sync(int x, int y, int w, int h) {
    if (S > 1 && gl_active) {
        Job *j = job_new(JOB_SYNC);
        j->x0 = x; j->y0 = y; j->w = w; j->h = h; j->c0 = 0;
        return;
    }
    if (S <= 1 || !hires) return;
    gpu_flush();
    for (int j = 0; j < h; j++) {
        int vy = (y + j) & 511;
        for (int i = 0; i < w; i++) {
            int vx = (x + i) & 1023;
            uint16_t v = gpu_vram[vy][vx];
            for (int sy = 0; sy < S; sy++) {
                uint16_t *row = hires + (size_t)(vy * S + sy) * 1024 * S + vx * S;
                for (int sx = 0; sx < S; sx++) row[sx] = v;
            }
        }
    }
}

/* Apply the requested scale (allocates the hi-res copy and fills it). */
void gpu_apply_scale(void) {
    int want = gpu_scale < 1 ? 1 : gpu_scale > 4 ? 4 : gpu_scale;
    if (want == S && (S == 1 || hires || gl_active)) return;
    gpu_flush();
    pool_init();
    free(hires); hires = NULL; S = want;
    if (S > 1 && gl_active) { vram_dirty(0, 512); gl_set_scale(S); return; }
    if (S > 1) {
        hires = malloc((size_t)1024 * S * 512 * S * 2);
        if (!hires) { S = 1; return; }
        hires_sync(0, 0, 1024, 512);
    }
}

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
    if (x < tx1 || x > tx2 || y < ty1 || y > ty2) return;
    uint16_t *p = tgt + (size_t)y * tgt_stride + x;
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

static void triangle(Vtx a, Vtx b, Vtx c, int textured, int gouraud, int semi, int raw,
                     int clut_x, int clut_y, int depth, int tx, int ty) {
    int minx = a.x < b.x ? a.x : b.x; minx = minx < c.x ? minx : c.x;
    int maxx = a.x > b.x ? a.x : b.x; maxx = maxx > c.x ? maxx : c.x;
    int miny = a.y < b.y ? a.y : b.y; miny = miny < c.y ? miny : c.y;
    int maxy = a.y > b.y ? a.y : b.y; maxy = maxy > c.y ? maxy : c.y;
    long area = (long)(b.x - a.x) * (c.y - a.y) - (long)(b.y - a.y) * (c.x - a.x);
    if (area == 0) return;
    if (area < 0) { Vtx t = b; b = c; c = t; area = -area; }
    if ((maxx - minx) / ts >= 1024 || (maxy - miny) / ts >= 512) return;
    if (minx < tx1) minx = tx1;
    if (maxx > tx2) maxx = tx2;
    if (miny < ty1) miny = ty1;
    if (maxy > ty2) maxy = ty2;
    int dith = dither && ts == 1 && (gouraud || (textured && !raw));
    if (ts == 1) gpu_draw_count++;
    if (minx > maxx || miny > maxy) return;

    /* Edge functions w_i(x,y) step by constant amounts per pixel/row, and
     * every attribute is linear in (x,y): no divisions in the pixel loop. */
    long e0x = -(long)(c.y - b.y), e0y = (long)(c.x - b.x);
    long e1x = -(long)(a.y - c.y), e1y = (long)(a.x - c.x);
    long e2x = -(long)(b.y - a.y), e2y = (long)(b.x - a.x);
    long w0r = (long)(c.x - b.x) * (miny - b.y) - (long)(c.y - b.y) * (minx - b.x);
    long w1r = (long)(a.x - c.x) * (miny - c.y) - (long)(a.y - c.y) * (minx - c.x);
    long w2r = (long)(b.x - a.x) * (miny - a.y) - (long)(b.y - a.y) * (minx - a.x);
    /* top-left rule: on an edge that isn't top/left the pixel is excluded */
    int t0 = (c.y > b.y) || (c.y == b.y && c.x < b.x);
    int t1 = (a.y > c.y) || (a.y == c.y && a.x < c.x);
    int t2 = (b.y > a.y) || (b.y == a.y && b.x < a.x);
    double inv = 1.0 / (double)area;
    /* attribute = (w0*A + w1*B + w2*C) / area  ->  gradient per x and per y */
#define GRAD(fa, fb, fc, dx, dy) double dx = (e0x * (double)(fa) + e1x * (double)(fb) + e2x * (double)(fc)) * inv, \
                                        dy = (e0y * (double)(fa) + e1y * (double)(fb) + e2y * (double)(fc)) * inv
    GRAD(a.r, b.r, c.r, drx, dry); GRAD(a.g, b.g, c.g, dgx, dgy); GRAD(a.b, b.b, c.b, dbx, dby);
    GRAD(a.u, b.u, c.u, dux, duy); GRAD(a.v, b.v, c.v, dvx, dvy);
#undef GRAD
    double r0 = (w0r * (double)a.r + w1r * (double)b.r + w2r * (double)c.r) * inv;
    double g0 = (w0r * (double)a.g + w1r * (double)b.g + w2r * (double)c.g) * inv;
    double b0 = (w0r * (double)a.b + w1r * (double)b.b + w2r * (double)c.b) * inv;
    double u0 = (w0r * (double)a.u + w1r * (double)b.u + w2r * (double)c.u) * inv;
    double v0 = (w0r * (double)a.v + w1r * (double)b.v + w2r * (double)c.v) * inv;

    for (int y = miny; y <= maxy; y++) {
        /* exact span on this row: each edge gives w = wr + ex*k >= 0 */
        int k0 = 0, k1 = maxx - minx;
        long ws[3] = {w0r, w1r, w2r}, es[3] = {e0x, e1x, e2x};
        for (int e = 0; e < 3 && k0 <= k1; e++) {
            if (es[e] == 0) { if (ws[e] < 0) k0 = k1 + 1; continue; }
            if (es[e] > 0) { if (ws[e] < 0) { long k = (-ws[e] + es[e] - 1) / es[e]; if (k > k0) k0 = (int)k; } }
            else { long k = ws[e] >= 0 ? ws[e] / -es[e] : -1; if (k < k1) k1 = (int)k; }
        }
        if (k0 > k1) goto next_row;
        {
        long w0 = w0r + e0x * k0, w1 = w1r + e1x * k0, w2 = w2r + e2x * k0;
        double rr = r0 + drx * k0, gg = g0 + dgx * k0, bb = b0 + dbx * k0, uu = u0 + dux * k0, vv = v0 + dvx * k0;
        for (int x = minx + k0; x <= minx + k1; x++, w0 += e0x, w1 += e1x, w2 += e2x,
                                          rr += drx, gg += dgx, bb += dbx, uu += dux, vv += dvx) {
            if ((w0 | w1 | w2) < 0) continue;
            if ((w0 == 0 && !t0) || (w1 == 0 && !t1) || (w2 == 0 && !t2)) continue;
            int r = a.r, g = a.g, bl = a.b;
            if (gouraud) { r = (int)(rr + 1e-6); g = (int)(gg + 1e-6); bl = (int)(bb + 1e-6); }
            uint16_t t = 0;
            if (textured) {
                t = texel((int)(uu + 1e-6), (int)(vv + 1e-6), clut_x, clut_y, depth, tx, ty);
                if (t == 0) continue;
            }
            plot(x, y, shade(x, y, t, r, g, bl, textured, raw, dith), semi && (!textured || (t & 0x8000)));
        }
        }
    next_row:
        w0r += e0y; w1r += e1y; w2r += e2y;
        r0 += dry; g0 += dgy; b0 += dby; u0 += duy; v0 += dvy;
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
    /* hardware rejects polygons spanning >= 1024 x 512 */
    for (int i = 0; i < nv; i++) for (int j = 0; j < nv; j++)
        if (abs(v[i].x - v[j].x) >= 1024 || abs(v[i].y - v[j].y) >= 512) return;
    target_native();
    triangle(v[0], v[1], v[2], tex, gouraud, semi, raw, clut_x, clut_y, depth, tx, ty);
    if (quad) triangle(v[1], v[2], v[3], tex, gouraud, semi, raw, clut_x, clut_y, depth, tx, ty);
    if (HIRES_ON) {
        for (int t = 0; t < (quad ? 2 : 1); t++) {
            Job *j = job_new(JOB_TRI);
            for (int i = 0; i < 3; i++) { j->v[i] = v[t + i]; j->v[i].x *= S; j->v[i].y *= S; }
            j->textured = (uint8_t)tex; j->gouraud = (uint8_t)!!gouraud; j->semi = (uint8_t)!!semi; j->raw = (uint8_t)raw;
            j->clut_x = clut_x; j->clut_y = clut_y; j->depth = (uint8_t)depth; j->tx = tx; j->ty = ty;
        }
    }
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
    target_native();
    rect_pass(x0, y0, w, h, u0, v0, clut_x, clut_y, r, g, b, tex, raw, semi, tp_depth, tp_x, tp_y);
    if (HIRES_ON) {
        Job *j = job_new(JOB_RECT);
        j->x0 = x0; j->y0 = y0; j->w = w; j->h = h; j->u0 = u0; j->v0 = v0; j->clut_x = clut_x; j->clut_y = clut_y;
        j->r = r; j->g = g; j->b = b; j->textured = (uint8_t)tex; j->raw = (uint8_t)raw; j->semi = (uint8_t)!!semi;
        j->depth = (uint8_t)tp_depth; j->tx = tp_x; j->ty = tp_y;
    }
}

/* draw a rectangle into the current target (scaled by ts) */
static void rect_pass(int x0, int y0, int w, int h, int u0, int v0, int clut_x, int clut_y,
                      int r, int g, int b, int tex, int raw, int semi, int depth, int tx, int ty) {
    {
        int ya = ty1 - y0 * ts, yb = ty2 - y0 * ts, xa = tx1 - x0 * ts, xb = tx2 - x0 * ts;
        if (ya < 0) ya = 0;
        if (yb > h * ts - 1) yb = h * ts - 1;
        if (xa < 0) xa = 0;
        if (xb > w * ts - 1) xb = w * ts - 1;
        uint16_t flat = tex ? 0 : shade(0, 0, 0, r, g, b, 0, 0, 0);
        for (int y = ya; y <= yb; y++) {
            int py = y0 * ts + y, tv = v0 + y / ts;
            for (int x = xa; x <= xb; x++) {
                int px = x0 * ts + x;
                if (!tex) { plot(px, py, flat, semi); continue; }
                uint16_t t = texel(u0 + x / ts, tv, clut_x, clut_y, depth, tx, ty);
                if (!t) continue;
                plot(px, py, shade(px, py, t, r, g, b, tex, raw, 0), semi && (t & 0x8000));
            }
        }
    }
}


/* ------------------------------------------------------------------ lines */
static void line(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int gouraud, int semi) {
    if (abs(x1 - x0) >= 1024 || abs(y1 - y0) >= 512) return;
    gpu_draw_count++;
    target_native();
    line1(x0, y0, c0, x1, y1, c1, gouraud, semi);
    if (HIRES_ON) {
        Job *j = job_new(JOB_LINE);
        j->v[0].x = x0 * S; j->v[0].y = y0 * S; j->v[1].x = x1 * S; j->v[1].y = y1 * S;
        j->c0 = c0; j->c1 = c1; j->gouraud = (uint8_t)!!gouraud; j->semi = (uint8_t)!!semi;
    }
}
static void line1(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int gouraud, int semi) {
    int dx = abs(x1 - x0), dy = abs(y1 - y0), n = dx > dy ? dx : dy;
    for (int i = 0; i <= n; i++) {
        int x = n ? x0 + (x1 - x0) * i / n : x0, y = n ? y0 + (y1 - y0) * i / n : y0;
        int r = c0 & 0xFF, g = (c0 >> 8) & 0xFF, b = (c0 >> 16) & 0xFF;
        if (gouraud && n) {
            r += (((int)(c1 & 0xFF)) - r) * i / n;
            g += (((int)((c1 >> 8) & 0xFF)) - g) * i / n;
            b += (((int)((c1 >> 16) & 0xFF)) - b) * i / n;
        }
        uint16_t px = shade(x, y, 0, r, g, b, 0, 0, dither && gouraud && ts == 1);
        for (int by = 0; by < ts; by++) for (int bx = 0; bx < ts; bx++) plot(x + bx, y + by, px, semi);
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
        gpu_flush();
        uint16_t c = (uint16_t)(((cmd[0] >> 3) & 31) | ((cmd[0] >> 11) & 31) << 5 | ((cmd[0] >> 19) & 31) << 10);
        int x = cmd[1] & 0x3F0, y = (cmd[1] >> 16) & 0x1FF;
        int w = ((cmd[2] & 0x3FF) + 15) & ~15, h = (cmd[2] >> 16) & 0x1FF;
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) gpu_vram[(y + j) & 511][(x + i) & 1023] = c;
        vram_dirty(y, h);
        hires_sync(x, y, w, h);
        if (S > 1 && gl_active && njobs) jobs[njobs - 1].c0 = 0x80000000u | c;   /* remember: a fill, and its colour */
        return;
    }
    case 0x80: {                                /* VRAM -> VRAM copy */
        gpu_flush();
        int sx = cmd[1] & 0x3FF, sy = (cmd[1] >> 16) & 0x1FF, dx = cmd[2] & 0x3FF, dy = (cmd[2] >> 16) & 0x1FF;
        int w = ((cmd[3] & 0xFFFF) - 1) % 1024 + 1, h = (((cmd[3] >> 16) - 1) & 0x1FF) + 1;
        static uint16_t tmp[1024];
        vram_dirty(dy, h);
        for (int j = 0; j < h; j++) {
            for (int i = 0; i < w; i++) tmp[i] = gpu_vram[(sy + j) & 511][(sx + i) & 1023];
            for (int i = 0; i < w; i++) {
                uint16_t *p = &gpu_vram[(dy + j) & 511][(dx + i) & 1023];
                if (mask_check && (*p & 0x8000)) continue;
                *p = tmp[i] | (uint16_t)(mask_set << 15);
            }
        }
        if (S > 1 && gl_active) hires_sync(dx, dy, w, h);
        else if (S > 1 && hires) {            /* copy the hi-res pixels too */
            static uint16_t *row; static size_t rowcap;
            size_t need = (size_t)w * S;
            if (need > rowcap) { free(row); row = malloc(need * 2); rowcap = need; }
            for (int j = 0; j < h * S; j++) {
                int syy = ((sy * S + j) % (512 * S)), dyy = ((dy * S + j) % (512 * S));
                for (int i = 0; i < w * S; i++) row[i] = hires[(size_t)syy * 1024 * S + (sx * S + i) % (1024 * S)];
                for (int i = 0; i < w * S; i++) hires[(size_t)dyy * 1024 * S + (dx * S + i) % (1024 * S)] = row[i];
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
        if (xfer_i >= xfer_w * xfer_h) { xfer_dir = 0; hires_sync(xfer_x, xfer_y, xfer_w, xfer_h); }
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
        if (xfer_dir == 1) { gpu_flush(); vram_dirty(xfer_y, xfer_h); } /* draws so far must see the old texture data */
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
    case 0x05: { int nx = w & 0x3FE, ny = (w >> 10) & 0x1FF; disp_x = nx; disp_y = ny; } break;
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
    int rgb24 = (disp_mode >> 4) & 1;
    gpu_flush();
    if (S > 1 && hires && !rgb24) {
        *w_out = w * S; *h_out = h * S;
        if (display_disabled) { memset(out, 0, (size_t)w * S * h * S * 4); return; }
        for (int y = 0; y < h * S; y++) {
            const uint16_t *src = hires + (size_t)((disp_y * S + y) % (512 * S)) * 1024 * S;
            uint32_t *o = out + (size_t)y * w * S;
            for (int x = 0; x < w * S; x++) {
                uint16_t p = src[(disp_x * S + x) % (1024 * S)];
                uint32_t r = (p & 31) << 3, g = ((p >> 5) & 31) << 3, b = ((p >> 10) & 31) << 3;
                o[x] = (r | r >> 5) << 16 | (g | g >> 5) << 8 | (b | b >> 5);
            }
        }
        return;
    }
    *w_out = w; *h_out = h;
    if (display_disabled) { memset(out, 0, (size_t)w * h * 4); return; }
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

/* For the GPU path: the display rectangle, if the hi-res copy should be shown. */
int gpu_hires_display(int *dx, int *dy, int *dw, int *dh) {
    static const int widths[] = {256, 320, 512, 640};
    if (!(S > 1 && gl_active) || display_disabled || ((disp_mode >> 4) & 1)) return 0;
    int w = (disp_mode & 0x40) ? 368 : widths[disp_mode & 3], h = (disp_mode & 4) ? 480 : 240;
    int lines = (int)disp_y2 - (int)disp_y1;
    if (disp_mode & 4) lines *= 2;
    if (lines > 0 && lines < h) h = lines;
    gpu_flush();
    *dx = (int)disp_x; *dy = (int)disp_y; *dw = w; *dh = h;
    return 1;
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
    gpu_apply_scale();
    static const char *dump = (const char *)1;
    if (dump == (const char *)1) dump = getenv("AIRGIZ_VRAMDUMP");
    if (dump && gpu_frames % 60 == 0) {
        char path[256]; snprintf(path, sizeof path, "%s/vram_%04u.ppm", dump, gpu_frames / 60);
        gpu_dump_vram(path);
    }
    platform_present();
}
