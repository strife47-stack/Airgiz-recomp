/* Memory card: a 128 KB card in slot 1, saved as memcard1.mcd next to the
 * program (the standard raw format other tools and emulators use). Slot 2 is
 * empty. Provides the BIOS card commands (sector access + events) and the
 * BIOS "bu00:" file functions on top of the card's directory. */
#include "psx_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define CARD_SIZE (128 * 1024)
static uint8_t card[CARD_SIZE];
static char card_path[1024];
static int card_loaded, card_dirty;

void bios_deliver_event(uint32_t cls, uint32_t spec);
extern int psx_trace_bios;

/* card events: SwCARD (software) class, specs */
#define EV_SWCARD 0xF4000001u
#define EV_HWCARD 0xF0000011u
#define EV_IOE    0x0004
#define EV_TIMEOUT 0x0100

/* ------------------------------------------------------------------ image */
static void frame_checksum(uint8_t *f) { uint8_t x = 0; for (int i = 0; i < 127; i++) x ^= f[i]; f[127] = x; }

static void format_card(void) {
    memset(card, 0, sizeof card);
    uint8_t *f = card;
    f[0] = 'M'; f[1] = 'C'; frame_checksum(f);
    for (int i = 1; i < 16; i++) {
        f = card + i * 128;
        f[0] = 0xA0; f[8] = 0xFF; f[9] = 0xFF; frame_checksum(f);
    }
    for (int i = 16; i < 36; i++) {
        f = card + i * 128;
        memset(f, 0xFF, 4); f[8] = 0xFF; f[9] = 0xFF; frame_checksum(f);
    }
    memcpy(card + 63 * 128, card, 128);
    card_dirty = 1;
}

static void card_save(void) {
    if (!card_dirty || !card_path[0]) return;
    FILE *fp = fopen(card_path, "wb");
    if (!fp) { fprintf(stderr, "[card] can't save %s\n", card_path); return; }
    fwrite(card, 1, CARD_SIZE, fp);
    fclose(fp);
    card_dirty = 0;
}

void memcard_init(const char *dir) {
    snprintf(card_path, sizeof card_path, "%smemcard1.mcd", dir ? dir : "");
    FILE *fp = fopen(card_path, "rb");
    if (fp && fread(card, 1, CARD_SIZE, fp) == CARD_SIZE && card[0] == 'M' && card[1] == 'C') {
        fprintf(stderr, "[card] loaded %s\n", card_path);
    } else {
        fprintf(stderr, "[card] new memory card: %s\n", card_path);
        format_card(); card_save();
    }
    if (fp) fclose(fp);
    card_loaded = 1;
    atexit(card_save);
}

/* Save soon after the game stops writing (called once per frame). */
void memcard_vblank(void) {
    static int quiet;
    if (card_dirty) { if (++quiet > 30) { card_save(); quiet = 0; } }
}

/* ------------------------------------------------------------------ sector commands */
static int port_ok(uint32_t port) { return (port & 0x10) == 0; }   /* slot 1 only */

int memcard_info(uint32_t port) {                    /* A(AB) _card_info */
    bios_deliver_event(EV_SWCARD, port_ok(port) ? EV_IOE : EV_TIMEOUT);
    return 1;
}
int memcard_load(uint32_t port) {                    /* A(AC) _card_load */
    bios_deliver_event(EV_SWCARD, port_ok(port) ? EV_IOE : EV_TIMEOUT);
    return 1;
}
int memcard_read(uint32_t port, uint32_t sector, uint8_t *buf) {   /* B(4E) */
    if (!port_ok(port) || sector >= 1024) { bios_deliver_event(EV_SWCARD, EV_TIMEOUT); return 0; }
    memcpy(buf, card + sector * 128, 128);
    bios_deliver_event(EV_SWCARD, EV_IOE);
    return 1;
}
int memcard_write(uint32_t port, uint32_t sector, const uint8_t *buf) {   /* B(4F) */
    if (!port_ok(port) || sector >= 1024) { bios_deliver_event(EV_SWCARD, EV_TIMEOUT); return 0; }
    memcpy(card + sector * 128, buf, 128);
    card_dirty = 1;
    bios_deliver_event(EV_SWCARD, EV_IOE);
    return 1;
}

/* ------------------------------------------------------------------ file system */
typedef struct { int used, block, pos, size; } CardFile;
static CardFile cfiles[8];
static int dir_iter;                                 /* next directory slot for nextfile */
static char dir_pattern[24];

static uint8_t *dir(int slot) { return card + slot * 128; }   /* slot 1..15 */

static const char *strip_dev(const char *name) {
    const char *c = strchr(name, ':');
    return c ? c + 1 : name;
}

static int match(const char *pat, const char *name) {
    for (; *pat; pat++, name++) {
        if (*pat == '*') return 1;
        if (*pat == '?') { if (!*name) return 0; continue; }
        if (toupper((unsigned char)*pat) != toupper((unsigned char)*name)) return 0;
    }
    return *name == 0;
}

static int find_file(const char *name) {
    for (int s = 1; s < 16; s++) {
        uint8_t *d = dir(s);
        if (d[0] == 0x51 && !strncmp((char *)d + 10, name, 20)) return s;
    }
    return 0;
}

static int next_block(int s) {
    uint16_t n = (uint16_t)(dir(s)[8] | dir(s)[9] << 8);
    return n == 0xFFFF ? 0 : n + 1;
}

/* B(32) open("bu00:NAME", mode): bit 0x200 creates (blocks in mode >> 16) */
int memcard_open(const char *path, uint32_t mode) {
    if (!port_ok(path[2] == '1' ? 0x10 : 0)) return -1;
    const char *name = strip_dev(path);
    int s = find_file(name);
    if (mode & 0x200) {
        if (s) return -1;                            /* exists */
        int blocks = (int)(mode >> 16); if (blocks < 1) blocks = 1;
        int free[15], nf = 0;
        for (int i = 1; i < 16 && nf < blocks; i++) if ((dir(i)[0] & 0xF0) == 0xA0) free[nf++] = i;
        if (nf < blocks) return -1;                  /* card full */
        for (int k = 0; k < blocks; k++) {
            uint8_t *d = dir(free[k]);
            memset(d, 0, 128);
            d[0] = k == 0 ? 0x51 : (k == blocks - 1 ? 0x53 : 0x52);
            if (k == 0) { uint32_t sz = (uint32_t)blocks * 8192; memcpy(d + 4, &sz, 4); strncpy((char *)d + 10, name, 20); }
            uint16_t nx = k == blocks - 1 ? 0xFFFF : (uint16_t)(free[k + 1] - 1);
            d[8] = (uint8_t)nx; d[9] = (uint8_t)(nx >> 8);
            frame_checksum(d);
            memset(card + free[k] * 8192, 0, 8192);
        }
        card_dirty = 1;
        s = free[0];
    }
    if (!s) return -1;
    for (int fd = 0; fd < 8; fd++) if (!cfiles[fd].used) {
        uint32_t sz; memcpy(&sz, dir(s) + 4, 4);
        cfiles[fd] = (CardFile){1, s, 0, (int)sz};
        if (psx_trace_bios) fprintf(stderr, "[card] open %s -> fd %d\n", name, fd);
        return fd;
    }
    return -1;
}

static uint8_t *file_ptr(CardFile *f, int pos) {
    int b = f->block;
    for (int k = 0; k < pos / 8192 && b; k++) b = next_block(b);
    return b ? card + b * 8192 + pos % 8192 : NULL;
}

int memcard_rw(int fd, uint8_t *buf, int len, int write) {
    if (fd < 0 || fd >= 8 || !cfiles[fd].used) return -1;
    CardFile *f = &cfiles[fd];
    int done = 0;
    while (done < len && f->pos < f->size) {
        uint8_t *p = file_ptr(f, f->pos);
        if (!p) break;
        int n = 8192 - f->pos % 8192; if (n > len - done) n = len - done;
        if (write) { memcpy(p, buf + done, (size_t)n); card_dirty = 1; } else memcpy(buf + done, p, (size_t)n);
        done += n; f->pos += n;
    }
    bios_deliver_event(EV_SWCARD, EV_IOE);
    return done;
}

int memcard_seek(int fd, int off, int whence) {
    if (fd < 0 || fd >= 8 || !cfiles[fd].used) return -1;
    CardFile *f = &cfiles[fd];
    f->pos = whence == 0 ? off : whence == 1 ? f->pos + off : f->size + off;
    return f->pos;
}

void memcard_close(int fd) { if (fd >= 0 && fd < 8) cfiles[fd].used = 0; }

/* fill a BIOS DIRENTRY: name[20], attr, size, next, head, system[4] */
static void fill_dirent(uint8_t *de, int s) {
    memset(de, 0, 40);
    memcpy(de, dir(s) + 10, 20);
    uint32_t attr = 0x50, sz; memcpy(&sz, dir(s) + 4, 4);
    uint32_t head = (uint32_t)s;
    memcpy(de + 20, &attr, 4); memcpy(de + 24, &sz, 4); memcpy(de + 32, &head, 4);
}

int memcard_nextfile(uint8_t *de) {
    for (; dir_iter < 16; dir_iter++) {
        uint8_t *d = dir(dir_iter);
        if (d[0] == 0x51 && match(dir_pattern, (char *)d + 10)) { fill_dirent(de, dir_iter++); return 1; }
    }
    return 0;
}

int memcard_firstfile(const char *path, uint8_t *de) {
    if (!port_ok(path[2] == '1' ? 0x10 : 0)) return 0;
    strncpy(dir_pattern, strip_dev(path), sizeof dir_pattern - 1);
    if (!dir_pattern[0]) strcpy(dir_pattern, "*");
    dir_iter = 1;
    return memcard_nextfile(de);
}

int memcard_erase(const char *path) {
    int s = find_file(strip_dev(path));
    if (!s) return 0;
    while (s) {
        uint8_t *d = dir(s);
        int nx = next_block(s);
        d[0] = (uint8_t)(0xA0 | (d[0] & 0x0F)); frame_checksum(d);
        s = nx;
    }
    card_dirty = 1;
    return 1;
}

int memcard_format(void) { format_card(); return 1; }
