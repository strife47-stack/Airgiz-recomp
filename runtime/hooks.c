#include <stdio.h>
/* Hooks into the game's own functions (listed in tools/hooks.txt).
 * Each returns 1 to skip the original function, 0 to run it. */
#include "psx_runtime.h"
#include "settings.h"

/* TOP00 0x80021D88: play an intro/attract movie (skipped when the player
 * turns movies off). Also marks the end of the startup logos. */
int airgiz_hook_play_movie(CPU *c) {
    { extern void platform_boot_skip_end(void); platform_boot_skip_end(); }   /* the logos are over */
    if (!airgiz_settings.play_movies) { c->r[2] = 0; return 1; }
    return 0;
}

/* EZ00 0x8001DBC8: the game's SYSERROR screen (a0 = message, a1 = value).
 * Logged with context so a screenshot of the console pinpoints the cause. */
int airgiz_hook_syserror(CPU *c) {
    extern uint32_t cd_last_read_start;
    char msg[64]; int i;
    for (i = 0; i < 63; i++) { msg[i] = (char)mem_r8(c, c->r[4] + i); if (!msg[i]) break; }
    msg[i] = 0;
    fprintf(stderr, "[SYSERROR] \"%s\" value=%X caller=%08X last disc read at sector %u\n",
            msg, c->r[5], c->r[31], cd_last_read_start);
    return 0;
}

