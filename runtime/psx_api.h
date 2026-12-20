/* The runtime functions recompiled game code calls, as a table. Used when the
 * game code is a separate game.dll built on the player's PC (launcher builds). */
#pragma once
#include <stdint.h>
struct CPU;
typedef struct PsxApi {
    uint32_t version;
    uint8_t  (*mem_r8)(struct CPU *, uint32_t);
    uint16_t (*mem_r16)(struct CPU *, uint32_t);
    uint32_t (*mem_r32)(struct CPU *, uint32_t);
    void (*mem_w8)(struct CPU *, uint32_t, uint8_t);
    void (*mem_w16)(struct CPU *, uint32_t, uint16_t);
    void (*mem_w32)(struct CPU *, uint32_t, uint32_t);
    uint32_t (*lwl)(struct CPU *, uint32_t, uint32_t);
    uint32_t (*lwr)(struct CPU *, uint32_t, uint32_t);
    void (*swl)(struct CPU *, uint32_t, uint32_t);
    void (*swr)(struct CPU *, uint32_t, uint32_t);
    uint32_t (*mfc0)(struct CPU *, int);
    void (*mtc0)(struct CPU *, int, uint32_t);
    void (*rfe)(struct CPU *);
    void (*syscall)(struct CPU *, uint32_t);
    void (*brk)(struct CPU *, uint32_t);
    uint32_t (*mfc2)(struct CPU *, int);
    uint32_t (*cfc2)(struct CPU *, int);
    void (*mtc2)(struct CPU *, int, uint32_t);
    void (*ctc2)(struct CPU *, int, uint32_t);
    void (*cmd)(struct CPU *, uint32_t);
    void (*call)(struct CPU *, uint32_t);
    void (*jump)(struct CPU *, uint32_t);
    void (*fallthrough)(struct CPU *, uint32_t);
    void (*bad)(struct CPU *, uint32_t, uint32_t);
    int *budget;
    void (*poll_cycles)(struct CPU *, uint32_t);
    void (*bios_a0)(struct CPU *);
    void (*bios_b0)(struct CPU *);
    void (*bios_c0)(struct CPU *);
    int (*hook_play_movie)(struct CPU *);
    int (*hook_syserror)(struct CPU *);
} PsxApi;
#define PSX_API_VERSION 1
