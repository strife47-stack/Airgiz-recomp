/* Controller port (SIO0) at the hardware level, plus SPU register storage.
 *
 * A digital pad answers the standard exchange:
 *   host 01 -> FF (ack), 42 -> 41 (ack), 00 -> 5A (ack), 00 -> buttons lo (ack),
 *   00 -> buttons hi (no ack: end).
 * Port 2 and memory cards (0x81) answer FF without ack = nothing connected. */
#include "gpu.h"
#include <string.h>

extern uint16_t pad_buttons[2];

static uint16_t ctrl, mode, baud;
static uint8_t rx; static int rx_full;
static int step, device;          /* position in the exchange, 1 = pad, 2 = none */
static int irq_flag;
static uint16_t latched;
static int ack_pending; static uint64_t ack_at;

void pad_tick(uint64_t now) {
    if (ack_pending && now >= ack_at) {
        ack_pending = 0;
        if (ctrl & 0x1000) { irq_flag = 1; psx_raise_irq(7); }
    }
}

#include <stdio.h>
#include <stdlib.h>
static int sio_dbg = -1;
static void transfer(uint8_t tx) {
    int port = (ctrl >> 13) & 1, ack = 0;
    if (sio_dbg < 0) sio_dbg = getenv("AIRGIZ_SIODBG") != NULL;
    uint8_t reply = 0xFF;
    if (step == 0) {
        device = (tx == 0x01 && port == 0) ? 1 : 2;
        if (device == 1) { ack = 1; latched = (uint16_t)~pad_buttons[0]; }
    } else if (device == 1) {
        switch (step) {
        case 1: reply = 0x41; ack = 1; break;
        case 2: reply = 0x5A; ack = 1; break;
        case 3: reply = (uint8_t)latched; ack = 1; break;
        case 4: reply = (uint8_t)(latched >> 8); ack = 0; break;
        default: reply = 0xFF; break;
        }
    }
    if (sio_dbg) { static int n; if (n++ < 300) fprintf(stderr, "[sio] port%d step%d tx %02X -> %02X%s ctrl=%04X\n", port, step, tx, reply, ack ? " ack" : "", ctrl); }
    step = ack ? step + 1 : 0;
    rx = reply; rx_full = 1;
    /* the pad pulls /ACK low a few microseconds after the byte: interrupt then */
    if (ack) { ack_pending = 1; ack_at = psx_now_ns() + 20000; }
}

uint32_t pad_read(int reg, int size) {
    (void)size;
    switch (reg) {
    case 0: { uint8_t v = rx_full ? rx : 0xFF; rx_full = 0; return v; }
    case 4: return 0x0005 | (rx_full ? 2 : 0) | (irq_flag ? 0x200 : 0);   /* TX ready+done, RX, IRQ */
    case 8: return mode;
    case 10: return ctrl;
    case 14: return baud;
    }
    return 0;
}

void pad_write(int reg, uint32_t v, int size) {
    (void)size;
    switch (reg) {
    case 0: transfer((uint8_t)v); break;
    case 8: mode = (uint16_t)v; break;
    case 10:
        if (v & 0x40) { ctrl = 0; step = 0; rx_full = 0; irq_flag = 0; ack_pending = 0; break; } /* reset */
        if (v & 0x10) irq_flag = 0;                                            /* acknowledge */
        if (!(v & 2)) step = 0;                                                /* deselected */
        ctrl = (uint16_t)(v & ~0x50u);
        break;
    case 14: baud = (uint16_t)v; break;
    }
}

/* ---------------------------------------------------------------- SPU */
static uint16_t spu_regs[0x200];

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
