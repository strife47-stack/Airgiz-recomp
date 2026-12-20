#pragma once
/* Queued hi-res draws, shared by the CPU (threaded) and GPU (OpenGL) paths. */
#include <stdint.h>

typedef struct { int x, y, r, g, b, u, v; } Vtx;
enum { JOB_TRI, JOB_RECT, JOB_LINE, JOB_SYNC };
typedef struct {
    uint8_t kind, textured, gouraud, semi, raw, depth;
    Vtx v[3];                                   /* tri: 3 vertices (scaled); line: v[0], v[1] */
    int clut_x, clut_y, tx, ty;
    int x0, y0, w, h, u0, v0, r, g, b;          /* rect / sync rectangle (native units) */
    uint32_t c0, c1;                            /* line colors */
    int da[4], tw[4], mset, mcheck, semi_mode;
} Job;

extern int gl_active;
void gl_render_jobs(const Job *jobs, int n);
void gl_set_scale(int scale);
