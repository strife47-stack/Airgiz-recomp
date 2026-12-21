/* GPU renderer (OpenGL 3.3): draws the hi-res copy of the PS1 screen on the
 * graphics card. The software renderer still draws native VRAM (the game
 * reads it back); every queued hi-res draw is replayed here, sampling
 * textures and palettes directly from native VRAM in a shader. */
#ifndef AIRGIZ_NO_SDL
#include <SDL.h>
#include <SDL_opengl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_jobs.h"

extern uint16_t gpu_vram[512][1024];

/* ------------------------------------------------------------------ loader */
#define GLF(ret, name, args) typedef ret (APIENTRY *PFN_##name) args; static PFN_##name p_##name;
GLF(void, glGenTextures, (GLsizei, GLuint *))
GLF(void, glDeleteTextures, (GLsizei, const GLuint *))
GLF(void, glBindTexture, (GLenum, GLuint))
GLF(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *))
GLF(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *))
GLF(void, glTexParameteri, (GLenum, GLenum, GLint))
GLF(void, glPixelStorei, (GLenum, GLint))
GLF(void, glActiveTexture, (GLenum))
GLF(void, glGenFramebuffers, (GLsizei, GLuint *))
GLF(void, glDeleteFramebuffers, (GLsizei, const GLuint *))
GLF(void, glBindFramebuffer, (GLenum, GLuint))
GLF(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))
GLF(GLenum, glCheckFramebufferStatus, (GLenum))
GLF(GLuint, glCreateShader, (GLenum))
GLF(void, glShaderSource, (GLuint, GLsizei, const char *const *, const GLint *))
GLF(void, glCompileShader, (GLuint))
GLF(void, glGetShaderiv, (GLuint, GLenum, GLint *))
GLF(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, char *))
GLF(GLuint, glCreateProgram, (void))
GLF(void, glAttachShader, (GLuint, GLuint))
GLF(void, glLinkProgram, (GLuint))
GLF(void, glGetProgramiv, (GLuint, GLenum, GLint *))
GLF(void, glUseProgram, (GLuint))
GLF(GLint, glGetUniformLocation, (GLuint, const char *))
GLF(void, glUniform1i, (GLint, GLint))
GLF(void, glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat))
GLF(void, glGenVertexArrays, (GLsizei, GLuint *))
GLF(void, glBindVertexArray, (GLuint))
GLF(void, glGenBuffers, (GLsizei, GLuint *))
GLF(void, glBindBuffer, (GLenum, GLuint))
GLF(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum))
GLF(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))
GLF(void, glVertexAttribIPointer, (GLuint, GLint, GLenum, GLsizei, const void *))
GLF(void, glEnableVertexAttribArray, (GLuint))
GLF(void, glDrawArrays, (GLenum, GLint, GLsizei))
GLF(void, glViewport, (GLint, GLint, GLsizei, GLsizei))
GLF(void, glScissor, (GLint, GLint, GLsizei, GLsizei))
GLF(void, glEnable, (GLenum))
GLF(void, glDisable, (GLenum))
GLF(void, glBlendFunc, (GLenum, GLenum))
GLF(void, glBlendEquation, (GLenum))
GLF(void, glBlendColor, (GLfloat, GLfloat, GLfloat, GLfloat))
GLF(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))
GLF(void, glClear, (GLbitfield))
GLF(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))
GLF(GLenum, glGetError, (void))

static int load_gl(void) {
#define L(name) if (!(p_##name = (PFN_##name)SDL_GL_GetProcAddress(#name))) { fprintf(stderr, "[gl] missing %s\n", #name); return 0; }
    L(glGenTextures) L(glDeleteTextures) L(glBindTexture) L(glTexImage2D) L(glTexSubImage2D) L(glTexParameteri)
    L(glPixelStorei) L(glActiveTexture) L(glGenFramebuffers) L(glDeleteFramebuffers) L(glBindFramebuffer)
    L(glFramebufferTexture2D) L(glCheckFramebufferStatus) L(glCreateShader) L(glShaderSource) L(glCompileShader)
    L(glGetShaderiv) L(glGetShaderInfoLog) L(glCreateProgram) L(glAttachShader) L(glLinkProgram) L(glGetProgramiv)
    L(glUseProgram) L(glGetUniformLocation) L(glUniform1i) L(glUniform4f) L(glGenVertexArrays) L(glBindVertexArray)
    L(glGenBuffers) L(glBindBuffer) L(glBufferData) L(glVertexAttribPointer) L(glVertexAttribIPointer)
    L(glEnableVertexAttribArray) L(glDrawArrays) L(glViewport) L(glScissor) L(glEnable) L(glDisable)
    L(glBlendFunc) L(glBlendEquation) L(glBlendColor) L(glClearColor) L(glClear) L(glReadPixels) L(glGetError)
#undef L
    return 1;
}

/* ------------------------------------------------------------------ shaders */
static const char *VS_DRAW =
    "#version 330 core\n"
    "layout(location=0) in vec2 a_pos; layout(location=1) in vec3 a_col; layout(location=2) in vec2 a_uv;\n"
    "layout(location=3) in ivec4 a_tex; layout(location=4) in ivec4 a_mode;\n"
    "uniform vec4 u_view;\n"   /* target width, height */
    "out vec3 v_col; out vec2 v_uv; flat out ivec4 v_tex; flat out ivec4 v_mode;\n"
    "void main(){ v_col=a_col; v_uv=a_uv; v_tex=a_tex; v_mode=a_mode;\n"
    "  gl_Position=vec4(a_pos.x/u_view.x*2.0-1.0, a_pos.y/u_view.y*2.0-1.0, 0.0, 1.0); }\n";

static const char *FS_DRAW =
    "#version 330 core\n"
    "uniform usampler2D u_vram;\n"
    "in vec3 v_col; in vec2 v_uv; flat in ivec4 v_tex; flat in ivec4 v_mode;\n"
    "out vec4 o;\n"
    "uint vr(int x,int y){ return texelFetch(u_vram, ivec2(x & 1023, y & 511), 0).r; }\n"
    "vec3 c5(uint t){ return vec3(float(t & 31u), float((t>>5u)&31u), float((t>>10u)&31u)); }\n"
    /* one texel through texture window and CLUT */
    "uint tex(int u,int v){\n"
    "  u&=255; v&=255;\n"
    "  int mx=v_mode.z&255, my=v_mode.z>>8, ox=v_mode.w&255, oy=v_mode.w>>8;\n"
    "  u=(u&~(mx*8))|((ox&mx)*8); v=(v&~(my*8))|((oy&my)*8);\n"
    "  int d=v_mode.x;\n"
    "  if(d==0){ uint w=vr(v_tex.x+u/4, v_tex.y+v); return vr(v_tex.z+int((w>>uint((u&3)*4))&15u), v_tex.w); }\n"
    "  if(d==1){ uint w=vr(v_tex.x+u/2, v_tex.y+v); return vr(v_tex.z+int((w>>uint((u&1)*8))&255u), v_tex.w); }\n"
    "  return vr(v_tex.x+u, v_tex.y+v);\n"
    "}\n"
    "void main(){\n"
    "  int fl=v_mode.y; vec3 c=v_col;\n"
    "  if((fl&32)!=0){ uint t=vr(int(v_uv.x),int(v_uv.y)); vec3 t5=c5(t); o=vec4((t5*8.0+floor(t5/4.0))/255.0,1.0); return; }\n"
    "  if((fl&1)!=0){\n"
    "    uint t=tex(int(floor(v_uv.x+0.0001)), int(floor(v_uv.y+0.0001)));\n"
    "    vec3 t5;\n"
    "    if((fl&64)!=0){\n"     /* bilinear texture filtering: blend the 4 nearest texels, skipping transparent ones */
    "      vec2 f=v_uv-0.5; vec2 b=floor(f); vec2 w=f-b; int bu=int(b.x), bv=int(b.y);\n"
    "      vec4 acc=vec4(0.0); bool anystp=false;\n"
    "      for(int k=0;k<4;k++){ int du=k&1, dv=k>>1; uint q=tex(bu+du,bv+dv);\n"
    "        float wt=(du==1?w.x:1.0-w.x)*(dv==1?w.y:1.0-w.y);\n"
    "        if(q!=0u){ vec3 q5=c5(q); acc+=vec4(q5*wt, wt); } }\n"
    "      if(acc.a<0.5) discard;\n"
    "      t5=acc.rgb/acc.a; if(t==0u) t=0x0001u|(t&0x8000u);\n"
    "    } else {\n"
    "      if(t==0u) discard;\n"
    "      t5=c5(t);\n"
    "    }\n"
    "    bool stp=(t&0x8000u)!=0u;\n"
    "    if((fl&8)!=0 && stp) discard;\n"
    "    if((fl&16)!=0 && !stp) discard;\n"
    "    if((fl&2)!=0) c=t5*8.0+floor(t5/4.0); else c=min(floor(t5*c/16.0), vec3(255.0));\n"
    "  }\n"
    "  o=vec4(c/255.0,1.0);\n"
    "}\n";

static const char *VS_BLIT =
    "#version 330 core\n"
    "layout(location=0) in vec2 a_pos; layout(location=2) in vec2 a_uv; out vec2 v_uv;\n"
    "void main(){ v_uv=a_uv; gl_Position=vec4(a_pos,0.0,1.0); }\n";
static const char *FS_BLIT =
    "#version 330 core\n"
    "uniform sampler2D u_tex; in vec2 v_uv; out vec4 o;\n"
    "void main(){ o=texture(u_tex, v_uv); }\n";

/* ------------------------------------------------------------------ state */
static GLuint prog_draw, prog_blit, vao, vbo, tex_vram, tex_hi, fbo, tex_frame, tex_overlay, tex_i, fbo_i;
static GLint u_view, u_vram, u_blit_tex;
static int S = 1, hiW, hiH;
static int fj_frames;
int gl_active;
int gl_tex_filter;
int gl_widescreen;  /* setting: present at 16:9 */   /* setting: bilinear filtering of 3D textures */

typedef struct { float x, y, r, g, b, u, v; int16_t tex[4]; int16_t mode[4]; } GV;
static GV *verts; static int nverts, capverts;

static GLuint compile(GLenum type, const char *src) {
    GLuint sh = p_glCreateShader(type);
    p_glShaderSource(sh, 1, &src, NULL); p_glCompileShader(sh);
    GLint ok; p_glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; p_glGetShaderInfoLog(sh, sizeof log, NULL, log); fprintf(stderr, "[gl] shader error:\n%s\n", log); return 0; }
    return sh;
}
static GLuint link(const char *vs, const char *fs) {
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 0;
    GLuint p = p_glCreateProgram(); p_glAttachShader(p, v); p_glAttachShader(p, f); p_glLinkProgram(p);
    GLint ok; p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

static void make_tex(GLuint *t, int w, int h, GLint ifmt, GLenum fmt, GLenum type) {
    if (!*t) p_glGenTextures(1, t);
    p_glBindTexture(GL_TEXTURE_2D, *t);
    p_glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, type, NULL);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

int gl_init(void) {
    if (!load_gl()) return 0;
    prog_draw = link(VS_DRAW, FS_DRAW);
    prog_blit = link(VS_BLIT, FS_BLIT);
    if (!prog_draw || !prog_blit) return 0;
    u_view = p_glGetUniformLocation(prog_draw, "u_view");
    u_vram = p_glGetUniformLocation(prog_draw, "u_vram");
    u_blit_tex = p_glGetUniformLocation(prog_blit, "u_tex");
    p_glGenVertexArrays(1, &vao); p_glBindVertexArray(vao);
    p_glGenBuffers(1, &vbo); p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(GV), (void *)offsetof(GV, x));
    p_glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GV), (void *)offsetof(GV, r));
    p_glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GV), (void *)offsetof(GV, u));
    p_glVertexAttribIPointer(3, 4, GL_SHORT, sizeof(GV), (void *)offsetof(GV, tex));
    p_glVertexAttribIPointer(4, 4, GL_SHORT, sizeof(GV), (void *)offsetof(GV, mode));
    for (int i = 0; i < 5; i++) p_glEnableVertexAttribArray((GLuint)i);
    make_tex(&tex_vram, 1024, 512, GL_R16UI, GL_RED_INTEGER, GL_UNSIGNED_SHORT);
    p_glGenFramebuffers(1, &fbo);
    capverts = 1 << 16; verts = malloc(sizeof(GV) * (size_t)capverts);
    gl_active = 1;
    fprintf(stderr, "[gl] GPU renderer ready\n");
    return 1;
}

/* (Re)create the hi-res target and fill it from native VRAM. */
void gl_set_scale(int scale) {
    S = scale; hiW = 1024 * S; hiH = 512 * S;
    make_tex(&tex_hi, hiW, hiH, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_hi, 0);
    if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) fprintf(stderr, "[gl] framebuffer incomplete\n");
    make_tex(&tex_i, hiW, hiH, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    if (!fbo_i) p_glGenFramebuffers(1, &fbo_i);
    p_glBindFramebuffer(GL_FRAMEBUFFER, fbo_i);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_i, 0);
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    fj_frames = 0;
    Job j; memset(&j, 0, sizeof j);
    j.kind = JOB_SYNC; j.x0 = 0; j.y0 = 0; j.w = 1024; j.h = 512;
    gl_render_jobs(&j, 1);
}

/* ------------------------------------------------------------------ batching */
static int cur_blend = -2, cur_sc[4] = {-1, -1, -1, -1};

static void flush_verts(void) {
    if (!nverts) return;
    p_glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(GV) * (size_t)nverts), verts, GL_STREAM_DRAW);
    p_glDrawArrays(GL_TRIANGLES, 0, nverts);
    nverts = 0;
}

static void set_blend(int mode) {   /* -1 none, 0..3 PS1 semi-transparency */
    if (mode == cur_blend) return;
    flush_verts();
    cur_blend = mode;
    if (mode < 0) { p_glDisable(GL_BLEND); return; }
    p_glEnable(GL_BLEND);
    switch (mode) {
    case 0: p_glBlendColor(0.5f, 0.5f, 0.5f, 0.5f); p_glBlendFunc(GL_CONSTANT_COLOR, GL_CONSTANT_COLOR); p_glBlendEquation(GL_FUNC_ADD); break;
    case 1: p_glBlendFunc(GL_ONE, GL_ONE); p_glBlendEquation(GL_FUNC_ADD); break;
    case 2: p_glBlendFunc(GL_ONE, GL_ONE); p_glBlendEquation(GL_FUNC_REVERSE_SUBTRACT); break;
    default: p_glBlendColor(0.25f, 0.25f, 0.25f, 0.25f); p_glBlendFunc(GL_CONSTANT_COLOR, GL_ONE); p_glBlendEquation(GL_FUNC_ADD); break;
    }
}

static void set_scissor(int x1, int y1, int x2, int y2) {
    if (cur_sc[0] == x1 && cur_sc[1] == y1 && cur_sc[2] == x2 && cur_sc[3] == y2) return;
    flush_verts();
    cur_sc[0] = x1; cur_sc[1] = y1; cur_sc[2] = x2; cur_sc[3] = y2;
    p_glScissor(x1, y1, x2 - x1 + 1, y2 - y1 + 1);
}

static GV *push(int n) {
    if (nverts + n > capverts) flush_verts();
    GV *v = &verts[nverts]; nverts += n; return v;
}

static void put(GV *g, float x, float y, int r, int gg, int b, float u, float v, const Job *j, int flags) {
    g->x = x; g->y = y; g->r = (float)r; g->g = (float)gg; g->b = (float)b; g->u = u; g->v = v;
    g->tex[0] = (int16_t)j->tx; g->tex[1] = (int16_t)j->ty; g->tex[2] = (int16_t)j->clut_x; g->tex[3] = (int16_t)j->clut_y;
    g->mode[0] = j->depth; g->mode[1] = (int16_t)flags;
    g->mode[2] = (int16_t)(j->tw[0] | j->tw[1] << 8); g->mode[3] = (int16_t)(j->tw[2] | j->tw[3] << 8);
}

/* emit one primitive's geometry with the given flags */
static void emit(const Job *j, int flags) {
    if (j->kind == JOB_TRI) {
        GV *g = push(3);
        for (int i = 0; i < 3; i++) {
            const Vtx *v = &j->v[i];
            /* PS1 samples at pixel corners; GL at centres: shift by half a native texel */
            put(&g[i], (float)v->x, (float)v->y, v->r, v->g, v->b, (float)v->u, (float)v->v, j, flags);
        }
    } else if (j->kind == JOB_RECT) {
        float x0 = (float)(j->x0 * S), y0 = (float)(j->y0 * S), x1 = x0 + (float)(j->w * S), y1 = y0 + (float)(j->h * S);
        float u0 = (float)j->u0, v0 = (float)j->v0, u1 = u0 + (float)j->w, v1 = v0 + (float)j->h;
        GV *g = push(6);
        put(&g[0], x0, y0, j->r, j->g, j->b, u0, v0, j, flags); put(&g[1], x1, y0, j->r, j->g, j->b, u1, v0, j, flags);
        put(&g[2], x0, y1, j->r, j->g, j->b, u0, v1, j, flags); put(&g[3], x1, y0, j->r, j->g, j->b, u1, v0, j, flags);
        put(&g[4], x1, y1, j->r, j->g, j->b, u1, v1, j, flags); put(&g[5], x0, y1, j->r, j->g, j->b, u0, v1, j, flags);
    } else if (j->kind == JOB_LINE) {
        /* a line as a quad S pixels wide */
        float ax = (float)j->v[0].x, ay = (float)j->v[0].y, bx = (float)j->v[1].x, by = (float)j->v[1].y;
        float dx = bx - ax, dy = by - ay;
        float ox = 0, oy = 0, w = (float)S;
        if ((dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy)) oy = w; else ox = w;
        int r0 = j->c0 & 255, g0 = (j->c0 >> 8) & 255, b0 = (j->c0 >> 16) & 255;
        int r1 = j->gouraud ? (int)(j->c1 & 255) : r0, g1 = j->gouraud ? (int)((j->c1 >> 8) & 255) : g0, b1 = j->gouraud ? (int)((j->c1 >> 16) & 255) : b0;
        GV *g = push(6);
        put(&g[0], ax, ay, r0, g0, b0, 0, 0, j, flags); put(&g[1], bx + ox, by + oy, r1, g1, b1, 0, 0, j, flags);
        put(&g[2], ax + ox, ay + oy, r0, g0, b0, 0, 0, j, flags); put(&g[3], ax, ay, r0, g0, b0, 0, 0, j, flags);
        put(&g[4], bx, by, r1, g1, b1, 0, 0, j, flags); put(&g[5], bx + ox, by + oy, r1, g1, b1, 0, 0, j, flags);
    } else if (j->kind == JOB_SYNC) {          /* copy native pixels (uploads, fills, copies) */
        float x0 = (float)(j->x0 * S), y0 = (float)(j->y0 * S), x1 = (float)((j->x0 + j->w) * S), y1 = (float)((j->y0 + j->h) * S);
        float u0 = (float)j->x0, v0 = (float)j->y0, u1 = (float)(j->x0 + j->w), v1 = (float)(j->y0 + j->h);
        GV *g = push(6);
        put(&g[0], x0, y0, 0, 0, 0, u0, v0, j, 32); put(&g[1], x1, y0, 0, 0, 0, u1, v0, j, 32);
        put(&g[2], x0, y1, 0, 0, 0, u0, v1, j, 32); put(&g[3], x1, y0, 0, 0, 0, u1, v0, j, 32);
        put(&g[4], x1, y1, 0, 0, 0, u1, v1, j, 32); put(&g[5], x0, y1, 0, 0, 0, u0, v1, j, 32);
    }
}

/* ---- frame interpolation: the jobs of the last two game frames ---- */
#define FJ_MAX 32768
static Job *fj_prev, *fj_last, *fj_cur; static int fj_nprev, fj_nlast, fj_ncur;
int gl_frame_interp;
static int present_interp;   /* setting: show a blended frame between game frames (120 fps) */
static void record_jobs(const Job *jobs, int n) {
    if (!gl_frame_interp) return;
    if (!fj_cur) { fj_prev = malloc(sizeof(Job) * FJ_MAX); fj_last = malloc(sizeof(Job) * FJ_MAX); fj_cur = malloc(sizeof(Job) * FJ_MAX); }
    if (fj_ncur + n > FJ_MAX) { fj_ncur = FJ_MAX + 1; return; }    /* too many: skip this frame */
    memcpy(fj_cur + fj_ncur, jobs, sizeof(Job) * (size_t)n); fj_ncur += n;
}
/* called once per game frame, after it is complete */
void gl_frame_end(void) {
    if (!gl_frame_interp || !fj_cur) { fj_frames = 0; return; }
    Job *t = fj_prev; fj_prev = fj_last; fj_nprev = fj_nlast; fj_last = fj_cur; fj_nlast = fj_ncur; fj_cur = t; fj_ncur = 0;
    if (fj_nlast > FJ_MAX) fj_frames = 0; else fj_frames++;
    if (getenv("AIRGIZ_INTERPDBG")) { static int n; if (n++ % 120 == 0) fprintf(stderr, "[fi] frame jobs %d frames %d\n", fj_nlast, fj_frames); }
}

static void render_list(const Job *jobs, int n, int interp);
unsigned gl_stat_flushes, gl_stat_jobs, gl_stat_syncs, gl_stat_rows;   /* per-second stats */
void gl_render_jobs(const Job *jobs, int n) {
    if (!n || !tex_hi) return;
    gl_stat_flushes++; gl_stat_jobs += (unsigned)n;
    for (int k = 0; k < n; k++) if (jobs[k].kind == JOB_SYNC) gl_stat_syncs++;
    record_jobs(jobs, n);
    render_list(jobs, n, 0);
}
static void render_list(const Job *jobs, int n, int interp) {
    /* native VRAM as the texture source */
    p_glActiveTexture(GL_TEXTURE0);
    p_glBindTexture(GL_TEXTURE_2D, tex_vram);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    { extern int vram_dirty_y0, vram_dirty_y1;            /* only rows changed since the last upload */
      if (vram_dirty_y0 <= vram_dirty_y1) { extern unsigned gl_stat_rows; gl_stat_rows += (unsigned)(vram_dirty_y1 - vram_dirty_y0 + 1); }
      if (vram_dirty_y0 <= vram_dirty_y1)
          p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, vram_dirty_y0, 1024, vram_dirty_y1 - vram_dirty_y0 + 1,
                            GL_RED_INTEGER, GL_UNSIGNED_SHORT, gpu_vram[vram_dirty_y0]);
      vram_dirty_y0 = 512; vram_dirty_y1 = -1; }
    p_glBindFramebuffer(GL_FRAMEBUFFER, interp ? fbo_i : fbo);
    p_glViewport(0, 0, hiW, hiH);
    p_glUseProgram(prog_draw);
    p_glUniform4f(u_view, (float)hiW, (float)hiH, 0, 0);
    p_glUniform1i(u_vram, 0);
    p_glBindVertexArray(vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    p_glEnable(GL_SCISSOR_TEST);
    cur_blend = -2; cur_sc[0] = -1;
    set_blend(-1);
    for (int k = 0; k < n; k++) {
        const Job *j = &jobs[k];
        if (j->kind == JOB_SYNC) {
            set_scissor(0, 0, hiW - 1, hiH - 1); set_blend(-1);
            if (interp && (j->c0 & 0x80000000u)) {          /* replay a fill as a flat rectangle */
                Job f = *j; f.kind = JOB_RECT; f.textured = 0;
                int c = (int)(j->c0 & 0x7FFF), r5 = c & 31, g5 = (c >> 5) & 31, b5 = (c >> 10) & 31;
                f.r = r5 * 8 + r5 / 4; f.g = g5 * 8 + g5 / 4; f.b = b5 * 8 + b5 / 4;
                emit(&f, 2 | 128);   /* 128: flat colour, no shading */
            } else emit(j, 32);
            continue;
        }
        set_scissor(j->da[0] * S, j->da[1] * S, (j->da[2] + 1) * S - 1, (j->da[3] + 1) * S - 1);
        int tex = j->kind != JOB_LINE && j->textured, base = (tex ? 1 : 0) | (j->raw ? 2 : 0);
        if (tex && gl_tex_filter && j->kind == JOB_TRI) base |= 64;   /* 3D only: sprites and text stay crisp */
        if (!j->semi) { set_blend(-1); emit(j, base); }
        else if (!tex) { set_blend(j->semi_mode); emit(j, base); }
        else {                                     /* textured: only STP texels blend */
            set_blend(-1); emit(j, base | 8);
            set_blend(j->semi_mode); emit(j, base | 16);
        }
    }
    flush_verts();
    p_glDisable(GL_SCISSOR_TEST);
    p_glDisable(GL_BLEND); cur_blend = -1;
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* ------------------------------------------------------------------ presentation */
static void blit(GLuint tex, float u0, float v0, float u1, float v1, int smooth, int alpha) {
    p_glUseProgram(prog_blit);
    p_glActiveTexture(GL_TEXTURE0);
    p_glBindTexture(GL_TEXTURE_2D, tex);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    p_glUniform1i(u_blit_tex, 0);
    if (alpha) { p_glEnable(GL_BLEND); p_glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); p_glBlendEquation(GL_FUNC_ADD); }
    GV *g; nverts = 0; g = push(6);
    Job dummy; memset(&dummy, 0, sizeof dummy);
    /* screen-space quad: top of the image at the top of the viewport */
    put(&g[0], -1, 1, 0, 0, 0, u0, v0, &dummy, 0); put(&g[1], 1, 1, 0, 0, 0, u1, v0, &dummy, 0);
    put(&g[2], -1, -1, 0, 0, 0, u0, v1, &dummy, 0); put(&g[3], 1, 1, 0, 0, 0, u1, v0, &dummy, 0);
    put(&g[4], 1, -1, 0, 0, 0, u1, v1, &dummy, 0); put(&g[5], -1, -1, 0, 0, 0, u0, v1, &dummy, 0);
    p_glBindVertexArray(vao); p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    flush_verts();
    if (alpha) p_glDisable(GL_BLEND);
}

/* Draw the frame into the window. hires: show the hi-res display rect;
 * otherwise upload 'rgb' (w x h, 0xAARRGGBB) and show that. */
void gl_present(int win_w, int win_h, int stretch, int smooth, int hires,
                int dx, int dy, int dw, int dh, const uint32_t *rgb, int w, int h, const uint32_t *overlay) {
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p_glViewport(0, 0, win_w, win_h);
    p_glClearColor(0, 0, 0, 1); p_glClear(GL_COLOR_BUFFER_BIT);
    int vw = win_w, vh = win_h, vx = 0, vy = 0;
    if (!stretch) {                           /* letterbox to 4:3, or 16:9 in widescreen */
        int ax = gl_widescreen ? 16 : 4, ay = gl_widescreen ? 9 : 3;
        if (win_w * ay > win_h * ax) { vw = win_h * ax / ay; vx = (win_w - vw) / 2; }
        else { vh = win_w * ay / ax; vy = (win_h - vh) / 2; }
    }
    p_glViewport(vx, vy, vw, vh);
    if (hires) {
        blit(present_interp ? tex_i : tex_hi, (float)(dx * S) / (float)hiW, (float)(dy * S) / (float)hiH,
             (float)((dx + dw) * S) / (float)hiW, (float)((dy + dh) * S) / (float)hiH, smooth, 0);
    } else {
        static int fw, fh;
        if (!tex_frame || fw != w || fh != h) { make_tex(&tex_frame, w, h, GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV); fw = w; fh = h; }
        p_glBindTexture(GL_TEXTURE_2D, tex_frame);
        p_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, rgb);
        blit(tex_frame, 0, 0, 1, 1, smooth, 0);
    }
    if (overlay) {
        if (!tex_overlay) make_tex(&tex_overlay, 640, 480, GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV);
        p_glBindTexture(GL_TEXTURE_2D, tex_overlay);
        p_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 640, 480, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, overlay);
        blit(tex_overlay, 0, 0, 1, 1, 1, 1);
    }
}

/* ---- build the in-between frame ----
 * Each primitive of the newest frame is matched to the same primitive of the
 * frame before: same kind, texture page, palette and texture coordinates (the
 * texture coordinates of a model's polygon don't change while it moves), and
 * close on screen. Matched ones are drawn halfway between both positions;
 * unmatched ones are drawn where they are in the newest frame. */
typedef struct { uint32_t key; int idx; } KeyIdx;
static uint32_t job_key(const Job *j) {
    uint32_t h = 2166136261u;
#define MIX(v) h = (h ^ (uint32_t)(v)) * 16777619u
    MIX(j->kind); MIX(j->textured); MIX(j->semi); MIX(j->raw);
    if (j->textured) { MIX(j->tx); MIX(j->ty); MIX(j->clut_x); MIX(j->clut_y); MIX(j->depth); }
    if (j->kind == JOB_TRI) { for (int i = 0; i < 3; i++) { if (j->textured) { MIX(j->v[i].u); MIX(j->v[i].v); } } MIX(j->gouraud); }
    else if (j->kind == JOB_RECT) { MIX(j->w); MIX(j->h); MIX(j->u0); MIX(j->v0); }
#undef MIX
    return h;
}
static int cmp_key(const void *a, const void *b) {
    const KeyIdx *x = a, *y = b;
    return x->key < y->key ? -1 : x->key > y->key ? 1 : x->idx - y->idx;
}
static void centre(const Job *j, int *cx, int *cy) {
    if (j->kind == JOB_TRI) { *cx = (j->v[0].x + j->v[1].x + j->v[2].x) / 3; *cy = (j->v[0].y + j->v[1].y + j->v[2].y) / 3; }
    else if (j->kind == JOB_RECT) { *cx = j->x0 * S; *cy = j->y0 * S; }
    else { *cx = j->v[0].x; *cy = j->v[0].y; }
}
static int lerpi(int a, int b, float t) { return a + (int)((float)(b - a) * t + (b >= a ? 0.5f : -0.5f)); }

int gl_build_interp(float t, int dx, int dy, int dw, int dh) {
    if (!gl_frame_interp || fj_frames < 2 || !fj_nlast || !fj_nprev || !tex_i) return 0;
    static KeyIdx *kp; static Job *out; static unsigned char *used;
    if (!kp) { kp = malloc(sizeof(KeyIdx) * FJ_MAX); out = malloc(sizeof(Job) * FJ_MAX); used = malloc(FJ_MAX); }
    int np = 0;
    for (int i = 0; i < fj_nprev; i++) if (fj_prev[i].kind == JOB_TRI || fj_prev[i].kind == JOB_RECT) { kp[np].key = job_key(&fj_prev[i]); kp[np].idx = i; np++; }
    qsort(kp, (size_t)np, sizeof(KeyIdx), cmp_key);
    memset(used, 0, (size_t)np);
    int limit = 48 * S, matched = 0, moved = 0;
    for (int k = 0; k < fj_nlast; k++) {
        Job *o = &out[k]; *o = fj_last[k];
        if (o->kind != JOB_TRI && o->kind != JOB_RECT) continue;
        uint32_t key = job_key(o);
        /* binary search for the first prev entry with this key */
        int lo = 0, hi = np;
        while (lo < hi) { int m = (lo + hi) / 2; if (kp[m].key < key) lo = m + 1; else hi = m; }
        int cx, cy; centre(o, &cx, &cy);
        int best = -1, bestd = limit * limit + 1;
        for (int m = lo; m < np && kp[m].key == key && m < lo + 64; m++) {
            if (used[m]) continue;
            int px, py; centre(&fj_prev[kp[m].idx], &px, &py);
            int d = (px - cx) * (px - cx) + (py - cy) * (py - cy);
            if (d < bestd) { bestd = d; best = m; if (!d) break; }
        }
        if (best < 0) continue;
        used[best] = 1; matched++;
        const Job *p = &fj_prev[kp[best].idx];
        if (bestd) moved++;
        if (o->kind == JOB_TRI) for (int i = 0; i < 3; i++) {
            o->v[i].x = lerpi(p->v[i].x, o->v[i].x, t); o->v[i].y = lerpi(p->v[i].y, o->v[i].y, t);
            o->v[i].r = lerpi(p->v[i].r, o->v[i].r, t); o->v[i].g = lerpi(p->v[i].g, o->v[i].g, t); o->v[i].b = lerpi(p->v[i].b, o->v[i].b, t);
        } else { o->x0 = lerpi(p->x0, o->x0, t); o->y0 = lerpi(p->y0, o->y0, t); }
    }
    { static int dbg = -1; if (dbg < 0) dbg = getenv("AIRGIZ_INTERPDBG") != NULL;
      if (dbg) { static int n; if (n++ % 60 == 0) fprintf(stderr, "[interp] %d prims, %d matched, %d moving\n", fj_nlast, matched, moved); } }
    /* start from the newest frame, then redraw everything at the blended positions */
    /* copy only the visible picture (not all of video memory: 32 MB at 4x) */
    p_glBindFramebuffer(GL_FRAMEBUFFER, fbo_i);
    p_glViewport(dx * S, dy * S, dw * S, dh * S);
    p_glDisable(GL_BLEND); p_glDisable(GL_SCISSOR_TEST);
    blit(tex_hi, dx / 1024.0f, (dy + dh) / 512.0f, (dx + dw) / 1024.0f, dy / 512.0f, 0, 0);
    p_glViewport(0, 0, hiW, hiH);
    flush_verts();
    render_list(out, fj_nlast, 1);
    return 1;
}
void gl_present_interp(int on) { present_interp = on; }

void gl_clear_black(int w, int h) {
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0); p_glViewport(0, 0, w, h); p_glDisable(GL_SCISSOR_TEST);
    p_glClearColor(0, 0, 0, 1); p_glClear(GL_COLOR_BUFFER_BIT);
}

/* Debug: read the hi-res display rect back (for screenshots). */
void gl_read_hires(int dx, int dy, int dw, int dh, uint32_t *out) {
    p_glBindFramebuffer(GL_FRAMEBUFFER, present_interp ? fbo_i : fbo);
    p_glPixelStorei(GL_PACK_ALIGNMENT, 4);
    p_glReadPixels(dx * S, dy * S, dw * S, dh * S, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, out);
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
#else
int gl_active;
#endif
