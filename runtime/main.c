/* Airgiz: native PC runtime for Ehrgeiz. Usage: airgiz <your disc .bin> */
#include "psx_runtime.h"
#include "gpu.h"
#ifndef AIRGIZ_NO_SDL
#include <SDL.h>   /* SDL_main on Windows */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void hw_init(void);
void psx_run(CPU *c, const char *first);
extern int psx_trace_hw, psx_trace_bios;
#include "settings.h"

int main(int argc, char **argv) {
    const char *bin = NULL, *game_dll = NULL;
    int movies_flag = 0, scale_flag = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trace-hw")) psx_trace_hw = 1;
        else if (!strcmp(argv[i], "--trace-bios")) psx_trace_bios = 1;
        else if (!strncmp(argv[i], "--scale=", 8)) scale_flag = atoi(argv[i] + 8);
        else if (!strcmp(argv[i], "--movies")) movies_flag = 1;
        else if (!strcmp(argv[i], "--menushot")) { extern void settings_load(void), platform_menushot(void); settings_load(); platform_menushot(); return 0; }
        else if (!strcmp(argv[i], "--headless")) { extern int platform_headless; platform_headless = 1; }
        else if (!strcmp(argv[i], "--stats")) { extern int psx_stats; psx_stats = 1; }
        else if (!strcmp(argv[i], "--fast")) { extern int psx_unthrottled; psx_unthrottled = 1; }
        else if (!strncmp(argv[i], "--game=", 7)) game_dll = argv[i] + 7;
        else if (!strncmp(argv[i], "--data-dir=", 11)) { extern char platform_data_override[1024]; snprintf(platform_data_override, 1024, "%s", argv[i] + 11); }
        else bin = argv[i];
    }
    { extern int psx_jtrace; if (getenv("AIRGIZ_JTRACE")) psx_jtrace = 1; }
    { extern int cd_fast_load; if (getenv("AIRGIZ_FASTLOAD")) cd_fast_load = 1; }
    /* No argument: look for the disc image next to the program */
    static char found[1024];
    if (!bin) {
        extern int platform_find_disc(char *out, int n);
        if (platform_find_disc(found, sizeof found)) bin = found;
    }
    if (!bin) {
        extern void platform_error(const char *msg);
        platform_error("Put \"Ehrgeiz - God Bless the Ring (USA).bin\" in the same folder as airgiz.exe,\n"
                       "or drag the .bin file onto airgiz.exe.");
        fprintf(stderr, "usage: %s [--trace-hw] [--trace-bios] \"Ehrgeiz - God Bless the Ring (USA).bin\"\n", argv[0]); return 1; }
    if (!disc_open(bin)) { perror(bin); return 1; }
#ifdef AIRGIZ_GAME_DLL
    {   /* launcher build: the recompiled code is game.dll, built by setup from this disc */
        extern int gamedll_load(const char *path); extern const char *platform_data_dir(void);
        extern void platform_error(const char *msg);
        char path[1200];
        if (!game_dll) { snprintf(path, sizeof path, "%sgame.dll", platform_data_dir()); game_dll = path; }
        if (!gamedll_load(game_dll)) {
            platform_error("The game hasn't been set up yet (game.dll is missing).\n"
                           "Run setup from RecompLauncher, or run airgiz-setup.exe with your disc image.");
            return 1;
        }
    }
#endif

    /* SYSTEM.CNF names the boot program */
    char cnf[256] = {0}, boot[64] = "cdrom:\\SLUS_008.09;1";
    if (disc_load_file("SYSTEM.CNF", (uint8_t *)cnf, sizeof cnf - 1)) {
        char *b = strstr(cnf, "BOOT");
        if (b && (b = strstr(b, "cdrom:"))) { size_t n = strcspn(b, "\r\n "); if (n < sizeof boot) { memcpy(boot, b, n); boot[n] = 0; } }
    }
    static CPU cpu;
    cpu.cop0[12] = 0;
    void bios_init_tables(void);
    bios_init_tables();
    { extern void platform_init(void); platform_init(); }
    if (movies_flag) airgiz_settings.play_movies = 1;
    if (scale_flag) { extern int gpu_scale; gpu_scale = scale_flag; }
    { extern void gte_init(void); gte_init(); }
    { extern void memcard_init(const char *); extern const char *platform_data_dir(void); memcard_init(platform_data_dir()); }
    hw_init();
    psx_run(&cpu, boot);
    return 0;
}
