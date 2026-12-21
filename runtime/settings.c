/* Settings: defaults, airgiz.ini load/save. */
#include "settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef AIRGIZ_NO_SDL
#include <SDL.h>
#endif

AirgizSettings airgiz_settings;
const char *platform_data_dir(void);

/* PS1 pad bit order */
const char *const pad_button_names[PAD_BUTTONS] = {
    "Select", "L3", "R3", "Start", "Up", "Right", "Down", "Left",
    "L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross", "Square"};

void settings_defaults(void) {
    AirgizSettings *s = &airgiz_settings;
    memset(s, 0, sizeof *s);
    s->scale = 2; s->fullscreen = 0; s->smooth = 0; s->stretch = 0;
    s->volume = 100; s->reverb = 1; s->play_movies = 1; s->player2 = 1;
    s->fast_load = 1; s->tex_filter = 0; s->music_volume = 100; s->vsync = 0; s->pause_unfocused = 1; s->widescreen = 0; s->frame_interp = 0; s->skip_logos = 1;
#ifndef AIRGIZ_NO_SDL
    static const int keys[PAD_BUTTONS] = {
        SDLK_BACKSPACE, 0, 0, SDLK_RETURN, SDLK_UP, SDLK_RIGHT, SDLK_DOWN, SDLK_LEFT,
        SDLK_e, SDLK_r, SDLK_q, SDLK_w, SDLK_s, SDLK_x, SDLK_z, SDLK_a};
    static const int pad[PAD_BUTTONS] = {
        SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK,
        SDL_CONTROLLER_BUTTON_START, SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
        SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT, 100, 101,
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
        SDL_CONTROLLER_BUTTON_Y, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_X};
    memcpy(s->keys, keys, sizeof keys);
    memcpy(s->pad, pad, sizeof pad);
#endif
}

static void ini_path(char *out, size_t n) { snprintf(out, n, "%sairgiz.ini", platform_data_dir()); }

void settings_load(void) {
    settings_defaults();
    char path[1100]; ini_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    AirgizSettings *s = &airgiz_settings;
    while (fgets(line, sizeof line, f)) {
        char key[64]; int v;
        if (sscanf(line, "%63[^=]=%d", key, &v) != 2) continue;
        if (!strcmp(key, "scale")) s->scale = v < 1 ? 1 : v > 4 ? 4 : v;
        else if (!strcmp(key, "fullscreen")) s->fullscreen = !!v;
        else if (!strcmp(key, "smooth")) s->smooth = !!v;
        else if (!strcmp(key, "stretch")) s->stretch = !!v;
        else if (!strcmp(key, "volume")) s->volume = v < 0 ? 0 : v > 100 ? 100 : v;
        else if (!strcmp(key, "reverb")) s->reverb = !!v;
        else if (!strcmp(key, "movies")) s->play_movies = !!v;
        else if (!strcmp(key, "player2")) s->player2 = !!v;
        else if (!strcmp(key, "fast_load")) s->fast_load = !!v;
        else if (!strcmp(key, "texture_filter")) s->tex_filter = !!v;
        else if (!strcmp(key, "music_volume")) s->music_volume = v < 0 ? 0 : v > 100 ? 100 : v;
        else if (!strcmp(key, "vsync")) s->vsync = !!v;
        else if (!strcmp(key, "widescreen")) s->widescreen = !!v;
        else if (!strcmp(key, "frame_interpolation")) s->frame_interp = !!v;
        else if (!strcmp(key, "skip_logos")) s->skip_logos = !!v;
        else if (!strcmp(key, "pause_unfocused")) s->pause_unfocused = !!v;
        else for (int i = 0; i < PAD_BUTTONS; i++) {
            char k[64];
            snprintf(k, sizeof k, "key_%s", pad_button_names[i]); if (!strcmp(key, k)) s->keys[i] = v;
            snprintf(k, sizeof k, "pad_%s", pad_button_names[i]); if (!strcmp(key, k)) s->pad[i] = v;
        }
    }
    fclose(f);
}

void settings_save(void) {
    char path[1100]; ini_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    AirgizSettings *s = &airgiz_settings;
    fprintf(f, "# Ehrgeiz native settings (edit in game with F1)\n");
    fprintf(f, "scale=%d\nfullscreen=%d\nsmooth=%d\nstretch=%d\nvolume=%d\nreverb=%d\nmovies=%d\nplayer2=%d\n",
            s->scale, s->fullscreen, s->smooth, s->stretch, s->volume, s->reverb, s->play_movies, s->player2);
    fprintf(f, "fast_load=%d\ntexture_filter=%d\nmusic_volume=%d\nvsync=%d\npause_unfocused=%d\nwidescreen=%d\nframe_interpolation=%d\nskip_logos=%d\n",
            s->fast_load, s->tex_filter, s->music_volume, s->vsync, s->pause_unfocused, s->widescreen, s->frame_interp, s->skip_logos);
    for (int i = 0; i < PAD_BUTTONS; i++) fprintf(f, "key_%s=%d\n", pad_button_names[i], s->keys[i]);
    for (int i = 0; i < PAD_BUTTONS; i++) fprintf(f, "pad_%s=%d\n", pad_button_names[i], s->pad[i]);
    fclose(f);
}
