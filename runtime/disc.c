/* Disc image access: reads 2352-byte raw sectors from the user's .bin and
 * looks up files through the ISO9660 filesystem. */
#include "psx_runtime.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>

static FILE *disc;

/* A .cue names its .bin: use that file, next to the .cue. Launchers pass the
 * .cue when the player picks it, so the game and setup both read it here. */
static void resolve_cue(const char *in, char *out, size_t n) {
    snprintf(out, n, "%s", in);
    size_t l = strlen(in);
    if (l < 4 || strcasecmp(in + l - 4, ".cue")) return;
    FILE *f = fopen(in, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char *q1 = strchr(line, '"'), *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
        if (strncmp(line, "FILE", 4) || !q1 || !q2) continue;
        *q2 = 0;
        char dir[1024]; snprintf(dir, sizeof dir, "%s", in);
        char *s1 = strrchr(dir, '/'), *s2 = strrchr(dir, '\\'), *s = s1 > s2 ? s1 : s2;
        if (s) { s[1] = 0; snprintf(out, n, "%s%s", dir, q1 + 1); } else snprintf(out, n, "%s", q1 + 1);
        break;
    }
    fclose(f);
}

int disc_open(const char *path) {
    char bin[1400];
    resolve_cue(path, bin, sizeof bin);
    disc = fopen(bin, "rb");
    return disc != NULL;
}

/* Read one raw 2352-byte sector (lba is absolute, from 0). */
int disc_read_raw(uint32_t lba, uint8_t *out) {
    if (!disc) return 0;
    if (fseek(disc, (long)lba * 2352, SEEK_SET)) return 0;
    return fread(out, 1, 2352, disc) == 2352;
}

/* Read the 2048-byte user data of a Mode 2 Form 1 sector. */
int disc_read_data(uint32_t lba, uint8_t *out) {
    uint8_t raw[2352];
    if (!disc_read_raw(lba, raw)) return 0;
    memcpy(out, raw + 24, 2048);
    return 1;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* Find "cdrom:\DIR\NAME.EXT;1" style paths. Returns 1 and fills lba/size. */
int disc_find(const char *path, uint32_t *lba_out, uint32_t *size_out) {
    const char *p = path;
    if (!strncasecmp(p, "cdrom:", 6)) p += 6;
    while (*p == '\\' || *p == '/') p++;

    uint8_t pvd[2048];
    if (!disc_read_data(16, pvd)) return 0;
    uint32_t dir_lba = le32(pvd + 156 + 2), dir_size = le32(pvd + 156 + 10);

    char part[64];
    while (*p) {
        size_t n = 0;
        while (*p && *p != '\\' && *p != '/' && *p != ';' && n < sizeof part - 1) part[n++] = (char)toupper((unsigned char)*p++);
        part[n] = 0;
        if (*p == ';') while (*p && *p != '\\' && *p != '/') p++;
        int last = (*p == 0);
        while (*p == '\\' || *p == '/') p++;

        int found = 0;
        uint8_t sec[2048];
        for (uint32_t off = 0; off < dir_size && !found; off += 2048) {
            if (!disc_read_data(dir_lba + off / 2048, sec)) return 0;
            for (uint32_t i = 0; i < 2048 && sec[i];) {
                uint8_t len = sec[i], nlen = sec[i + 32];
                char name[64] = {0};
                memcpy(name, sec + i + 33, nlen < 63 ? nlen : 63);
                char *semi = strchr(name, ';');
                if (semi) *semi = 0;
                if (!strcasecmp(name, part)) {
                    dir_lba = le32(sec + i + 2);
                    dir_size = le32(sec + i + 10);
                    found = 1;
                    break;
                }
                i += len;
            }
        }
        if (!found) return 0;
        if (last) { *lba_out = dir_lba; *size_out = dir_size; return 1; }
    }
    return 0;
}

/* Load a whole file into a buffer. Returns bytes read, 0 on failure. */
uint32_t disc_load_file(const char *path, uint8_t *dst, uint32_t max) {
    uint32_t lba, size;
    if (!disc_find(path, &lba, &size)) return 0;
    if (size > max) size = max;
    uint8_t sec[2048];
    for (uint32_t off = 0; off < size; off += 2048) {
        if (!disc_read_data(lba + off / 2048, sec)) return 0;
        uint32_t n = size - off < 2048 ? size - off : 2048;
        memcpy(dst + off, sec, n);
    }
    return size;
}
