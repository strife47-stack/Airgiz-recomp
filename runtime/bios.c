/* High-level BIOS: the PlayStation's built-in system calls, reimplemented.
 * Also owns interrupt delivery and switching between the game's programs. */
#include "psx_runtime.h"
#include "gpu.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

extern int psx_trace_hw;
extern const PsxModule *psx_current;
extern int psx_irq_line(void);
int memcard_info(uint32_t port); int memcard_load(uint32_t port);
int memcard_read(uint32_t port, uint32_t sector, uint8_t *buf);
int memcard_write(uint32_t port, uint32_t sector, const uint8_t *buf);
int memcard_open(const char *path, uint32_t mode); int memcard_rw(int fd, uint8_t *buf, int len, int write);
int memcard_seek(int fd, int off, int whence); void memcard_close(int fd);
int memcard_firstfile(const char *path, uint8_t *de); int memcard_nextfile(uint8_t *de);
int memcard_erase(const char *path); int memcard_format(void);
int psx_trace_bios = 0;

/* ---------------------------------------------------------------- helpers */
static uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, &psx_ram[a & 0x1FFFFC], 4); return v; }
static void wr32(uint32_t a, uint32_t v) { memcpy(&psx_ram[a & 0x1FFFFC], &v, 4); }
static char *str(uint32_t a) { return (char *)&psx_ram[a & 0x1FFFFF]; }
#define A0 c->r[4]
#define A1 c->r[5]
#define A2 c->r[6]
#define A3 c->r[7]
#define V0 c->r[2]

/* ---------------------------------------------------------------- interrupts */
static jmp_buf irq_return;
static int in_irq;
static uint32_t custom_exit;               /* SetCustomExitFromException buffer */
static uint32_t intrp[4];                  /* SysEnqIntRP chains, by priority */

static void run_handler(CPU *c, uint32_t fn) { psx_call(c, fn); }

void psx_irq_check(CPU *c) {
    if (in_irq && psx_irq_line() && (getenv("AIRGIZ_IRQDBG") && *getenv("AIRGIZ_IRQDBG"))) {
        static int n; if (n++ % 50000 == 0) fprintf(stderr, "[irq] pending while already in handler\n");
    }
    if (in_irq || !psx_irq_line()) return;
    uint32_t sr = c->cop0[12];
    if (!(sr & 1) || !(sr & 0x400)) {      /* interrupts disabled */
        static int n; if ((getenv("AIRGIZ_IRQDBG") && *getenv("AIRGIZ_IRQDBG")) && n++ % 20000 == 0) fprintf(stderr, "[irq] blocked sr=%08X ra=%08X\n", sr, c->r[31]);
        return;
    }
    in_irq = 1;
    static int dbg;
    extern uint32_t hw_istat(void), hw_imask(void);
    if ((getenv("AIRGIZ_IRQDBG") && *getenv("AIRGIZ_IRQDBG")) && (dbg++ < 400) && (hw_istat() & 1)) fprintf(stderr, "[irq] stat=%03X mask=%03X exit=%08X ra=%08X q0=%08X q1=%08X q2=%08X\n",
        hw_istat(), hw_imask(), custom_exit, custom_exit ? rd32(custom_exit) : 0, intrp[0], intrp[1], intrp[2]);
    CPU saved = *c;
    c->cop0[12] = (sr & ~0x3Fu) | ((sr << 2) & 0x3C); /* exception: push mode bits */
    c->cop0[13] = 0x400;                    /* cause: interrupt */
    if (!setjmp(irq_return)) {
        /* BIOS: run queued handlers (func1 decides if it's theirs, func2 handles) */
        for (int pr = 0; pr < 4; pr++) {
            for (uint32_t q = intrp[pr]; q; q = rd32(q)) {
                uint32_t f2 = rd32(q + 4), f1 = rd32(q + 8);
                if (f1) {
                    c->r[29] = 0x801FFF00 - 0x400;
                    run_handler(c, f1);
                    if (V0 && f2) { A0 = V0; run_handler(c, f2); }
                }
            }
        }
        if (custom_exit) {                  /* libetc's handler (longjmp-style entry) */
            uint32_t b = custom_exit;
            c->r[31] = rd32(b); c->r[29] = rd32(b + 4); c->r[30] = rd32(b + 8);
            for (int i = 0; i < 8; i++) c->r[16 + i] = rd32(b + 12 + i * 4);
            c->r[28] = rd32(b + 44); V0 = 1;
            run_handler(c, c->r[31]);
        }
    }
    if ((getenv("AIRGIZ_IRQDBG") && *getenv("AIRGIZ_IRQDBG")) && dbg < 400 && 0) fprintf(stderr, "[irq] after: stat=%03X\n", hw_istat());
    *c = saved;                             /* ReturnFromException */
    in_irq = 0;
}

/* ---------------------------------------------------------------- programs */
static jmp_buf exec_jump;
static uint32_t exec_entry, exec_sp, exec_gp;
static const PsxModule *exec_module;

#ifdef AIRGIZ_GAME_DLL
/* launcher build: the recompiled programs come from game.dll (see gamedll.c) */
static struct { const char *file; const PsxModule *m; } programs[] = {
    {"SLUS_008.09", NULL}, {"TOP00.EXE", NULL}, {"EZ00.EXE", NULL},
    {"BATFLG00.EXE", NULL}, {"BATPNL00.EXE", NULL}, {"RPG00.EXE", NULL},
};
void bios_set_module(const PsxModule *m) {
    static const char *names[] = {"BOOT", "TOP00", "EZ00", "BATFLG00", "BATPNL00", "RPG00"};
    for (int k = 0; k < 6; k++) if (!strcmp(m->name, names[k])) programs[k].m = m;
}
#else
extern const PsxModule BOOT_module, TOP00_module, EZ00_module, BATFLG00_module, BATPNL00_module, RPG00_module;
static const struct { const char *file; const PsxModule *m; } programs[] = {
    {"SLUS_008.09", &BOOT_module}, {"TOP00.EXE", &TOP00_module}, {"EZ00.EXE", &EZ00_module},
    {"BATFLG00.EXE", &BATFLG00_module}, {"BATPNL00.EXE", &BATPNL00_module}, {"RPG00.EXE", &RPG00_module},
};
#endif
static const PsxModule *last_loaded;

static const PsxModule *module_for(const char *path) {
    const char *b = path + strlen(path);
    while (b > path && b[-1] != '\\' && b[-1] != '/' && b[-1] != ':') b--;
    char name[32]; size_t n = 0;
    while (b[n] && b[n] != ';' && n < 31) { name[n] = (char)toupper((unsigned char)b[n]); n++; }
    name[n] = 0;
    for (size_t i = 0; i < sizeof programs / sizeof *programs; i++)
        if (!strcmp(programs[i].file, name)) return programs[i].m;
    return NULL;
}

/* Load(name, header): copy the EXE's image into RAM and fill the header. */
static int bios_load(const char *path, uint32_t hdr) {
    static uint8_t buf[0x200000];
    uint32_t n = disc_load_file(path, buf, sizeof buf);
    if (n < 0x800 || memcmp(buf, "PS-X EXE", 8)) {
        fprintf(stderr, "[bios] Load: can't load %s\n", path);
        return 0;
    }
    uint32_t t_addr, t_size;
    memcpy(&t_addr, buf + 0x18, 4); memcpy(&t_size, buf + 0x1C, 4);
    memcpy(&psx_ram[t_addr & 0x1FFFFF], buf + 0x800, t_size);
    if (hdr) memcpy(&psx_ram[hdr & 0x1FFFFF], buf + 0x10, 0x3C);
    last_loaded = module_for(path);
    fprintf(stderr, "[bios] loaded %s (%u bytes at %08X)\n", path, t_size, t_addr);
    return 1;
}

static void bios_exec(CPU *c, uint32_t hdr, uint32_t sp, uint32_t off) {
    exec_entry = rd32(hdr);
    exec_gp = rd32(hdr + 4);
    uint32_t s_addr = rd32(hdr + 0x20), s_size = rd32(hdr + 0x24);
    exec_sp = s_addr ? s_addr + s_size : sp ? sp + off : 0x801FFF00;
    exec_module = last_loaded;
    (void)c;
    longjmp(exec_jump, 1);
}

/* Start a program by file name and keep running whatever it Exec()s next. */
void psx_run(CPU *c, const char *first) {
    static uint8_t hdr_area[0x40];
    (void)hdr_area;
    if (!bios_load(first, 0x7000)) exit(1);   /* header kept in kernel area */
    bios_exec_prep:
    if (setjmp(exec_jump) == 0) {
        exec_entry = rd32(0x7000); exec_gp = rd32(0x7004);
        exec_sp = 0x801FFF00; exec_module = last_loaded;
    }
    if (!exec_module) { fprintf(stderr, "[bios] no recompiled code for this program\n"); exit(1); }
    psx_current = exec_module;
    /* a new program starts with a clean interrupt state (Exec may have been
     * called from inside a handler, whose stack frame is now gone) */
    in_irq = 0; custom_exit = 0;
    memset(intrp, 0, sizeof intrp);
    c->cop0[12] = 0; c->pend_r = 0;
    memset(c->r, 0, sizeof c->r);
    c->r[28] = exec_gp; c->r[29] = exec_sp; c->r[30] = exec_sp; c->r[31] = 0;
    fprintf(stderr, "[bios] starting %s at %08X\n", exec_module->name, exec_entry);
    psx_call(c, exec_entry);
    fprintf(stderr, "[bios] %s returned\n", exec_module->name);
    goto bios_exec_prep;
}

/* ---------------------------------------------------------------- controllers
 * The BIOS reads both controller ports every vblank into the buffers the
 * game registered with InitPad: status, id (0x41 = digital pad), buttons
 * (active low). Port 2 reports "nothing connected". */
static uint32_t pad_buf[2];
static int pad_on;
extern uint16_t pad_buttons[2];

void bios_pad_vblank(void) {
    { extern void memcard_vblank(void); memcard_vblank(); }
    if (!pad_on) return;
    for (int p = 0; p < 2; p++) {
        if (!pad_buf[p]) continue;
        uint8_t *d = &psx_ram[pad_buf[p] & 0x1FFFFF];
        extern int pad_connected[2];
        if (pad_connected[p]) { d[0] = 0x00; d[1] = 0x41; d[2] = (uint8_t)~pad_buttons[p]; d[3] = (uint8_t)(~pad_buttons[p] >> 8); }
        else { d[0] = 0xFF; d[1] = 0xFF; }
    }
}

/* ---------------------------------------------------------------- heap / events / files */
static uint32_t heap_cur, heap_end;
static uint32_t rand_seed = 1;
static int nevents;
static uint32_t events[64][5];   /* class, spec, status, mode, func */
static CPU *event_cpu;

/* Signal an event like the BIOS does: callback events run their handler,
 * the others become "ready" for TestEvent/WaitEvent. */
void bios_deliver_event(uint32_t cls, uint32_t spec) {
    for (int i = 0; i < nevents; i++) {
        if (events[i][0] != cls || events[i][1] != spec) continue;
        if (events[i][3] == 0x1000 && events[i][4] && event_cpu) {
            CPU saved = *event_cpu;
            psx_call(event_cpu, events[i][4]);
            *event_cpu = saved;
        } else events[i][2] |= 0x4000;
    }
}
void bios_deliver_event(uint32_t cls, uint32_t spec);
static struct { uint32_t lba, size, pos; int used; } files[16];

static void printf_impl(CPU *c, uint32_t fmt_addr, int first_arg) {
    const char *f = str(fmt_addr);
    int argi = first_arg;
    char out[1024]; size_t o = 0;
    for (; *f && o < sizeof out - 64; f++) {
        if (*f != '%') { out[o++] = *f; continue; }
        char spec[16]; int k = 0; spec[k++] = '%';
        f++;
        while (*f && strchr("-+ #0123456789.lh", *f) && k < 12) spec[k++] = *f++;
        spec[k++] = *f; spec[k] = 0;
        uint32_t arg = argi < 4 ? c->r[4 + argi] : rd32(c->r[29] + argi * 4);
        argi++;
        if (*f == 's') o += snprintf(out + o, sizeof out - o, spec, str(arg));
        else if (*f == '%') { out[o++] = '%'; argi--; }
        else o += snprintf(out + o, sizeof out - o, spec, arg);
    }
    out[o] = 0;
    fprintf(stderr, "[game] %s", out);
}

static void bios_a(CPU *c, uint32_t fn) {
    switch (fn) {
    case 0x13: {                                                 /* setjmp(buf) */
        wr32(A0, c->r[31]); wr32(A0 + 4, c->r[29]); wr32(A0 + 8, c->r[30]);
        for (int i = 0; i < 8; i++) wr32(A0 + 12 + i * 4, c->r[16 + i]);
        wr32(A0 + 44, c->r[28]);
        V0 = 0; break;
    }
    case 0x14: {                                                 /* longjmp(buf, val) */
        uint32_t buf = A0, val = A1 ? A1 : 1;
        c->r[31] = rd32(buf); c->r[29] = rd32(buf + 4); c->r[30] = rd32(buf + 8);
        for (int i = 0; i < 8; i++) c->r[16 + i] = rd32(buf + 12 + i * 4);
        c->r[28] = rd32(buf + 44); V0 = val;
        psx_call(c, c->r[31]);                                   /* resume after setjmp */
        break;
    }
    case 0x15: strcat(str(A0), str(A1)); V0 = A0; break;
    case 0x16: strncat(str(A0), str(A1), A2); V0 = A0; break;
    case 0x18: V0 = (uint32_t)strncmp(str(A0), str(A1), A2); break;
    case 0x1A: strncpy(str(A0), str(A1), A2); V0 = A0; break;
    case 0x1E: { char *r = strchr(str(A0), (int)(A1 & 0xFF)); V0 = r ? A0 + (uint32_t)(r - str(A0)) : 0; break; }
    case 0x2C: memmove(str(A0), str(A1), A2); V0 = A0; break;
    case 0x2D: V0 = (uint32_t)memcmp(str(A0), str(A1), A2); break;
    case 0x2F: rand_seed = rand_seed * 1103515245u + 12345u; V0 = (rand_seed >> 16) & 0x7FFF; break; /* rand */
    case 0x30: rand_seed = A0; break;                            /* srand */
    case 0x17: V0 = (uint32_t)strcmp(str(A0), str(A1)); break;
    case 0x19: strcpy(str(A0), str(A1)); V0 = A0; break;
    case 0x1B: V0 = (uint32_t)strlen(str(A0)); break;
    case 0x25: V0 = (uint32_t)toupper((int)(A0 & 0xFF)); break;
    case 0x28: memset(str(A0), 0, A1); V0 = A0; break;
    case 0x2A: memmove(str(A0), str(A1), A2); V0 = A0; break;
    case 0x2B: memset(str(A0), (int)(A1 & 0xFF), A2); V0 = A0; break;
    case 0x33: {                                                 /* malloc */
        uint32_t n = (A0 + 7) & ~7u;
        if (heap_cur + n > heap_end) { V0 = 0; break; }
        V0 = heap_cur; heap_cur += n; break;
    }
    case 0x34: break;                                            /* free */
    case 0x39: heap_cur = A0; heap_end = A0 + A1; break;         /* InitHeap */
    case 0x3F: printf_impl(c, A0, 1); break;
    case 0x42: V0 = (uint32_t)bios_load(str(A0), A1); break;     /* Load */
    case 0x43: bios_exec(c, A0, A1, A2); break;                  /* Exec */
    case 0x44: break;                                            /* FlushCache */
    case 0x51: {                                                 /* LoadExec */
        char name[128]; strncpy(name, str(A0), sizeof name - 1); name[127] = 0;
        uint32_t sp = A1, off = A2;
        if (bios_load(name, 0x7000)) bios_exec(c, 0x7000, sp, off);
        break;
    }
    case 0x49: gpu_gp0(A0); break;                               /* GPU_cw */
    case 0x72: case 0x54: case 0x56: case 0x96: case 0xA2: case 0xA3: V0 = 1; break; /* CD init/remove */
    case 0x9F: break;                                            /* SetMem */
    case 0xAB: event_cpu = c; V0 = (uint32_t)memcard_info(A0); break;   /* _card_info */
    case 0xAC: event_cpu = c; V0 = (uint32_t)memcard_load(A0); break;   /* _card_load */
    case 0xA1: fprintf(stderr, "[bios] SystemError(%c, %u)\n", (char)A0, A1); exit(1);
    default:
        if (psx_trace_bios) fprintf(stderr, "[bios] A(%02X) not implemented\n", fn);
        V0 = 0;
    }
}

static void bios_b(CPU *c, uint32_t fn) {
    switch (fn) {
    case 0x00: { uint32_t n = (A0 + 7) & ~7u; V0 = heap_end ? (heap_end -= n) : 0x8000E000; break; }
    case 0x07: event_cpu = c; bios_deliver_event(A0, A1); break;      /* DeliverEvent */
    case 0x08: if (nevents < 64) { events[nevents][0] = A0; events[nevents][1] = A1; events[nevents][2] = 0;
                 events[nevents][3] = A2; events[nevents][4] = A3;
                 if (psx_trace_bios) fprintf(stderr, "[bios] OpenEvent class=%08X spec=%04X mode=%04X func=%08X -> %d\n", A0, A1, A2, A3, nevents);
                 V0 = 0xF1000000 | nevents++; } else V0 = 0xFFFFFFFF; break; /* OpenEvent */
    case 0x09: case 0x0C: case 0x0D: V0 = 1; break;               /* Close/Enable/DisableEvent */
    case 0x0A: V0 = 1; break;                                     /* WaitEvent */
    case 0x0B: {                                                  /* TestEvent */
        int i = A0 & 0xFFFF; V0 = 0;
        if (psx_trace_bios) { static int n; if (n++ < 20) fprintf(stderr, "[bios] TestEvent %d (class %08X spec %04X) status %04X\n", i, i < nevents ? events[i][0] : 0, i < nevents ? events[i][1] : 0, i < nevents ? events[i][2] : 0); }
        if (i < nevents && (events[i][2] & 0x4000)) { events[i][2] &= ~0x4000u; V0 = 1; }
        break;
    }
    case 0x12: pad_buf[0] = A0; pad_buf[1] = A2; V0 = 1; break;     /* InitPad(buf1, siz1, buf2, siz2) */
    case 0x13: pad_on = 1; V0 = 1; break;                            /* StartPad */
    case 0x14: pad_on = 0; V0 = 1; break;                            /* StopPad */
    case 0x15: case 0x4A: case 0x4B: case 0x4C: case 0x5B: V0 = 1; break;
    case 0x4E: if (psx_trace_bios) fprintf(stderr, "[card] read sector %u\n", A1);
               event_cpu = c; V0 = (uint32_t)memcard_read(A0, A1, (uint8_t *)str(A2)); break;   /* _card_read */
    case 0x4F: event_cpu = c; V0 = (uint32_t)memcard_write(A0, A1, (uint8_t *)str(A2)); break;  /* _card_write */
    case 0x50: V0 = 1; break;                                     /* _new_card */
    case 0x5C: V0 = 0x11; break;                                  /* _card_status: ready */
    case 0x5D: V0 = 1; break;                                     /* _card_wait */
    case 0x41: V0 = (uint32_t)memcard_format(); break;            /* format("bu00:") */
    case 0x42: V0 = memcard_firstfile(str(A0), (uint8_t *)str(A1)) ? A1 : 0; break; /* firstfile */
    case 0x43: V0 = memcard_nextfile((uint8_t *)str(A0)) ? A0 : 0; break;            /* nextfile */
    case 0x45: V0 = (uint32_t)memcard_erase(str(A0)); break;      /* erase */
    case 0x17: if (in_irq) longjmp(irq_return, 1); break;         /* ReturnFromException */
    case 0x18: custom_exit = 0; break;
    case 0x19: custom_exit = A0; break;                           /* SetCustomExitFromException */
    case 0x32: {                                                  /* open */
        if (!strncasecmp(str(A0), "bu", 2)) {                    /* memory card file */
            event_cpu = c;
            int cfd = memcard_open(str(A0), A1);
            if (psx_trace_bios) fprintf(stderr, "[card] open(%s, %08X) = %d\n", str(A0), A1, cfd);
            V0 = cfd < 0 ? 0xFFFFFFFF : (uint32_t)(cfd + 16);
            break;
        }
        int fd = -1;
        for (int i = 3; i < 16; i++) if (!files[i].used) { fd = i; break; }
        if (fd >= 0 && disc_find(str(A0), &files[fd].lba, &files[fd].size)) { files[fd].used = 1; files[fd].pos = 0; V0 = (uint32_t)fd; }
        else V0 = 0xFFFFFFFF;
        break;
    }
    case 0x33: if (A0 >= 16 && A0 < 24) { V0 = (uint32_t)memcard_seek((int)A0 - 16, (int)A1, (int)A2); break; }
               if (A0 < 16 && files[A0].used) { files[A0].pos = A2 == 0 ? A1 : A2 == 1 ? files[A0].pos + A1 : files[A0].size + A1; V0 = files[A0].pos; } break;
    case 0x34: {                                                  /* read */
        if (A0 >= 16 && A0 < 24) { event_cpu = c; V0 = (uint32_t)memcard_rw((int)A0 - 16, (uint8_t *)str(A1), (int)A2, 0);
            if (psx_trace_bios) fprintf(stderr, "[card] read(%u, %u) = %d\n", A0, A2, (int)V0); break; }
        if (A0 >= 16 || !files[A0].used) { V0 = 0xFFFFFFFF; break; }
        uint32_t n = A2, done = 0; uint8_t sec[2048];
        if (files[A0].pos + n > files[A0].size) n = files[A0].size - files[A0].pos;
        while (done < n) {
            uint32_t p = files[A0].pos + done, s = p / 2048, o = p % 2048, k = 2048 - o;
            if (k > n - done) k = n - done;
            disc_read_data(files[A0].lba + s, sec);
            memcpy(str(A1 + done), sec + o, k); done += k;
        }
        files[A0].pos += n; V0 = n; break;
    }
    case 0x35: if (A0 >= 16 && A0 < 24) { event_cpu = c; V0 = (uint32_t)memcard_rw((int)A0 - 16, (uint8_t *)str(A1), (int)A2, 1);
                   if (psx_trace_bios) fprintf(stderr, "[card] write(%u, %u) = %d\n", A0, A2, (int)V0); break; }
               if (A0 == 1) fwrite(str(A1), 1, A2, stderr); V0 = A2; break; /* write */
    case 0x36: if (A0 >= 16 && A0 < 24) memcard_close((int)A0 - 16); else if (A0 < 16) files[A0].used = 0; V0 = A0; break;
    case 0x3D: fputc((int)(A0 & 0xFF), stderr); break;
    case 0x3F: fprintf(stderr, "%s\n", str(A0)); break;
    case 0x51: V0 = 0xFFFFFFFF; break;                           /* Krom2RawAdd: no kanji ROM font */
    case 0x56: V0 = 0x674; break;                                /* GetC0Table */
    case 0x57: V0 = 0x874; break;                                /* GetB0Table */
    default:
        if (psx_trace_bios) fprintf(stderr, "[bios] B(%02X) not implemented\n", fn);
        V0 = 0;
    }
}

static void bios_c(CPU *c, uint32_t fn) {
    switch (fn) {
    case 0x02: {                                                  /* SysEnqIntRP(prio, struct) */
        uint32_t p = A0 & 3; wr32(A1, intrp[p]); intrp[p] = A1; V0 = 0; break;
    }
    case 0x03: {                                                  /* SysDeqIntRP */
        uint32_t p = A0 & 3;
        if (intrp[p] == A1) intrp[p] = rd32(A1);
        else for (uint32_t q = intrp[p]; q; q = rd32(q)) if (rd32(q) == A1) { wr32(q, rd32(A1)); break; }
        V0 = 0; break;
    }
    case 0x00: case 0x01: case 0x0A: case 0x0C: V0 = 0; break;
    default:
        if (psx_trace_bios) fprintf(stderr, "[bios] C(%02X) not implemented\n", fn);
        V0 = 0;
    }
}

/* Fake BIOS ROM: the function tables in RAM (A at 0x200, B at 0x874,
 * C at 0x674) point at made-up ROM addresses, one 0x100-byte slot per
 * function, so code that reads or patches BIOS internals stays harmless. */
#define FAKE_ROM 0xBFC40000u
void bios_init_tables(void) {
    for (uint32_t n = 0; n < 0xC0; n++) wr32(0x200 + n * 4, FAKE_ROM + 0x00000 + n * 0x100);
    for (uint32_t n = 0; n < 0x60; n++) wr32(0x874 + n * 4, FAKE_ROM + 0x10000 + n * 0x100);
    for (uint32_t n = 0; n < 0x20; n++) wr32(0x674 + n * 4, FAKE_ROM + 0x20000 + n * 0x100);
}

/* A call to a fake ROM address: a table slot runs that BIOS function;
 * anything else is BIOS-internal code we don't need (returns 0). */
int psx_bios_rom_call(CPU *c, uint32_t addr) {
    if ((addr & 0x1FFFFFFF) < (FAKE_ROM & 0x1FFFFFFF) || (addr & 0x1FFFFFFF) >= (FAKE_ROM & 0x1FFFFFFF) + 0x30000) return 0;
    uint32_t off = addr - FAKE_ROM;
    if (off % 0x100 == 0) {
        uint32_t tab = off >> 16, fn = (off & 0xFFFF) / 0x100;
        if (psx_trace_bios) fprintf(stderr, "[bios] %c(%02X) via table\n", "ABC"[tab], fn);
        if (tab == 0) bios_a(c, fn); else if (tab == 1) bios_b(c, fn); else bios_c(c, fn);
    } else {
        if (psx_trace_bios) fprintf(stderr, "[bios] internal ROM call %08X ignored\n", addr);
        V0 = 0;
    }
    return 1;
}

void psx_bios_a0(CPU *c) { uint32_t f = c->r[9] & 0xFF; if (psx_trace_bios) fprintf(stderr, "[bios] A(%02X)\n", f); bios_a(c, f); psx_poll(c); }
void psx_bios_b0(CPU *c) { uint32_t f = c->r[9] & 0xFF; if (psx_trace_bios) fprintf(stderr, "[bios] B(%02X)\n", f); bios_b(c, f); psx_poll(c); }
void psx_bios_c0(CPU *c) { uint32_t f = c->r[9] & 0xFF; if (psx_trace_bios) fprintf(stderr, "[bios] C(%02X)\n", f); bios_c(c, f); psx_poll(c); }

/* syscall: a0=1 EnterCriticalSection, a0=2 ExitCriticalSection */
void psx_syscall(CPU *c, uint32_t pc) {
    (void)pc;
    if (A0 == 1) { V0 = (c->cop0[12] & 0x401) == 0x401; c->cop0[12] &= ~0x401u; }
    else if (A0 == 2) { c->cop0[12] |= 0x401; psx_poll(c); }
    else if (psx_trace_bios) fprintf(stderr, "[cpu] syscall %u\n", A0);
}
