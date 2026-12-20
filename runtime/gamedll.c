/* Launcher builds: load the recompiled game code from game.dll, which the
 * setup step builds on the player's PC from their own disc. */
#ifdef AIRGIZ_GAME_DLL
#include "psx_runtime.h"
#include "psx_api.h"
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

void bios_set_module(const PsxModule *m);

static const PsxApi api = {
    PSX_API_VERSION,
    mem_r8, mem_r16, mem_r32, mem_w8, mem_w16, mem_w32,
    psx_lwl, psx_lwr, psx_swl, psx_swr,
    psx_mfc0, psx_mtc0, psx_rfe, psx_syscall, psx_break,
    gte_mfc2, gte_cfc2, gte_mtc2, gte_ctc2, gte_cmd,
    psx_call, psx_jump, psx_fallthrough, psx_bad,
    &psx_budget, psx_poll_cycles,
    psx_bios_a0, psx_bios_b0, psx_bios_c0,
    airgiz_hook_play_movie, airgiz_hook_syserror,
};

typedef const PsxModule *const *(*ModulesFn)(const PsxApi *, int *);

int gamedll_load(const char *path) {
#ifdef _WIN32
    HMODULE h = LoadLibraryA(path);
    ModulesFn fn = h ? (ModulesFn)(void *)GetProcAddress(h, "psx_game_modules") : NULL;
#else
    void *h = dlopen(path, RTLD_NOW);
    ModulesFn fn = h ? (ModulesFn)dlsym(h, "psx_game_modules") : NULL;
#endif
    if (!fn) return 0;
    int n = 0;
    const PsxModule *const *mods = fn(&api, &n);
    for (int k = 0; k < n; k++) bios_set_module(mods[k]);
    fprintf(stderr, "[game] loaded %d programs from %s\n", n, path);
    return n > 0;
}
#endif
