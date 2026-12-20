/* Compiled into game.dll together with the recompiled code (launcher builds):
 * hands airgiz.exe the program tables and receives the runtime's API table. */
#define PSX_GAME_DLL
#include "psx_runtime.h"

const PsxApi *psx_api;
extern const PsxModule BOOT_module, TOP00_module, EZ00_module, BATFLG00_module, BATPNL00_module, RPG00_module;
static const PsxModule *const modules[] = {&BOOT_module, &TOP00_module, &EZ00_module, &BATFLG00_module, &BATPNL00_module, &RPG00_module};

#ifdef _WIN32
__declspec(dllexport)
#endif
const PsxModule *const *psx_game_modules(const PsxApi *api, int *n) {
    if (api->version != PSX_API_VERSION) { *n = 0; return 0; }
    psx_api = api; *n = 6;
    return modules;
}
