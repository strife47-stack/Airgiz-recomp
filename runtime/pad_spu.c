/* Controller port and SPU placeholders. Pads report "no controller" until
 * phase 2b adds SDL input; the SPU accepts writes until phase 4. */
#include "gpu.h"
#include <string.h>

static uint16_t spu_regs[0x200];

uint32_t pad_read(int reg, int size) {
    (void)size;
    if (reg == 0) return 0xFF;            /* RX data: nothing connected */
    if (reg == 4) return 0x0005;          /* STAT: TX ready, TX done */
    return 0;
}
void pad_write(int reg, uint32_t v, int size) { (void)reg; (void)v; (void)size; }

uint32_t spu_read(uint32_t addr, int size) {
    uint32_t i = ((addr & 0x3FF) >> 1) & 0x1FF;
    if ((addr & 0x3FF) == 0x1AE) return spu_regs[0x1AA >> 1] & 0x3F; /* SPUSTAT mirrors CTRL */
    uint32_t v = spu_regs[i];
    if (size == 4) v |= (uint32_t)spu_regs[(i + 1) & 0x1FF] << 16;
    return v;
}
void spu_write(uint32_t addr, uint32_t v, int size) {
    uint32_t i = ((addr & 0x3FF) >> 1) & 0x1FF;
    spu_regs[i] = (uint16_t)v;
    if (size == 4) spu_regs[(i + 1) & 0x1FF] = (uint16_t)(v >> 16);
}
