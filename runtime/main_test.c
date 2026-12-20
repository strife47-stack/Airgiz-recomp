/* Phase 1 test harness: load a PS-X EXE's image into RAM (code + data come from
 * your own disc at runtime) and run its recompiled entry point. */
#include "psx_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const PsxModule *psx_current;
extern const PsxModule BOOT_module;

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <SLUS_008.09 from your disc>\n", argv[0]); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    static uint8_t buf[0x200000];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    uint32_t base, size;
    memcpy(&base, buf + 0x18, 4);
    memcpy(&size, buf + 0x1C, 4);
    if (n < 0x800 + size) { fprintf(stderr, "short file\n"); return 1; }
    memcpy(&psx_ram[base & 0x1FFFFF], buf + 0x800, size);

    static CPU cpu;
    psx_current = &BOOT_module;
    cpu.r[28] = BOOT_module.gp;
    cpu.r[29] = 0x801FFF00;            /* STACK from SYSTEM.CNF */
    cpu.r[31] = 0xDEADBEEF;
    printf("Running %s entry %08X\n", BOOT_module.name, BOOT_module.entry);
    psx_call(&cpu, BOOT_module.entry);
    printf("Entry returned, v0=%08X\n", cpu.r[2]);
    return 0;
}
