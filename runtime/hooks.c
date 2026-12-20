/* Hooks into the game's own functions (listed in tools/hooks.txt).
 * Each returns 1 to skip the original function, 0 to run it. */
#include "psx_runtime.h"
#include "settings.h"

/* TOP00 0x80021D88: play an intro/attract movie. Skipped while the movie
 * streaming bug is open, or when the player turns movies off. */
int airgiz_hook_play_movie(CPU *c) {
    if (!airgiz_settings.play_movies) { c->r[2] = 0; return 1; }
    return 0;
}
