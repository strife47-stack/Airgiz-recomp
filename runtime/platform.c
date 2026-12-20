/* Window, input and screenshots.
 *
 * Normal mode: an SDL2 window showing the PS1 display, keyboard and gamepad
 * mapped to controller 1. Headless mode (--headless) needs no display: it
 * saves screenshots and can replay scripted button presses for testing. */
#include "psx_runtime.h"
#include "gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#ifndef AIRGIZ_NO_SDL
#include <SDL.h>
#endif

/* PS1 digital pad bits (1 = pressed) */
enum { B_SELECT = 1 << 0, B_START = 1 << 3, B_UP = 1 << 4, B_RIGHT = 1 << 5, B_DOWN = 1 << 6, B_LEFT = 1 << 7,
       B_L2 = 1 << 8, B_R2 = 1 << 9, B_L1 = 1 << 10, B_R1 = 1 << 11, B_TRIANGLE = 1 << 12, B_CIRCLE = 1 << 13,
       B_CROSS = 1 << 14, B_SQUARE = 1 << 15 };

uint16_t pad_buttons[2];
int platform_headless;
static uint32_t frame_rgb[640 * 512];
static uint32_t frames;

/* ------------------------------------------------------------ audio
 * One video frame of sound (44100 / 59.94 samples) is produced per vblank. */
static FILE *wav; static uint32_t wav_bytes;
static double audio_acc;
int audio_volume = 100;          /* percent; the settings menu will expose this */
#ifndef AIRGIZ_NO_SDL
static SDL_AudioDeviceID audio_dev;
#endif

static void wav_header(void) {
    uint32_t rate = 44100, byterate = 44100 * 4, sz = wav_bytes;
    fseek(wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, wav); uint32_t riff = 36 + sz; fwrite(&riff, 4, 1, wav);
    fwrite("WAVEfmt ", 1, 8, wav); uint32_t fmtlen = 16; fwrite(&fmtlen, 4, 1, wav);
    uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    fwrite(&pcm, 2, 1, wav); fwrite(&ch, 2, 1, wav); fwrite(&rate, 4, 1, wav); fwrite(&byterate, 4, 1, wav);
    fwrite(&align, 2, 1, wav); fwrite(&bits, 2, 1, wav);
    fwrite("data", 1, 4, wav); fwrite(&sz, 4, 1, wav);
    fseek(wav, 0, SEEK_END);
}
static void wav_close(void) { if (wav) { wav_header(); fclose(wav); wav = NULL; } }

static void audio_frame(void) {
    static int16_t buf[2048 * 2];
    audio_acc += 44100.0 / 59.94;
    int n = (int)audio_acc; audio_acc -= n;
    if (n > 2048) n = 2048;
    spu_render(buf, n);
    if (audio_volume != 100) for (int i = 0; i < n * 2; i++) buf[i] = (int16_t)(buf[i] * audio_volume / 100);
    static int wav_checked;
    if (!wav_checked) {
        wav_checked = 1;
        const char *w = getenv("AIRGIZ_WAV");
        if (w && (wav = fopen(w, "wb"))) { wav_header(); atexit(wav_close); }
    }
    if (wav) { fwrite(buf, 4, (size_t)n, wav); wav_bytes += (uint32_t)n * 4; if (frames % 60 == 0) wav_header(); }
#ifndef AIRGIZ_NO_SDL
    if (audio_dev) {
        /* keep latency low: drop a frame if more than ~100 ms is queued */
        if (SDL_GetQueuedAudioSize(audio_dev) < 44100 * 4 / 10) SDL_QueueAudio(audio_dev, buf, (Uint32)n * 4);
    }
#endif
}

/* ------------------------------------------------------------ screenshots */
static void save_ppm(const char *path, const uint32_t *px, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) { uint8_t c[3] = {(uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i]}; fwrite(c, 1, 3, f); }
    fclose(f);
}

/* AIRGIZ_INPUT="300:start,330:-,600:cross" -> at frame N hold those buttons */
static uint16_t scripted_buttons(void) {
    static const char *script = (const char *)1;
    static uint16_t held;
    if (script == (const char *)1) script = getenv("AIRGIZ_INPUT");
    if (!script) return 0;
    const char *p = script;
    while (*p) {
        unsigned f = (unsigned)strtoul(p, (char **)&p, 10);
        if (*p != ':') break;
        p++;
        char name[32]; int n = 0;
        while (*p && *p != ',' && n < 31) name[n++] = *p++;
        name[n] = 0;
        if (*p == ',') p++;
        if (f != frames) continue;
        uint16_t b = 0;
        if (strstr(name, "start")) b |= B_START;
        if (strstr(name, "select")) b |= B_SELECT;
        if (strstr(name, "cross")) b |= B_CROSS;
        if (strstr(name, "circle")) b |= B_CIRCLE;
        if (strstr(name, "square")) b |= B_SQUARE;
        if (strstr(name, "triangle")) b |= B_TRIANGLE;
        if (strstr(name, "up")) b |= B_UP;
        if (strstr(name, "down")) b |= B_DOWN;
        if (strstr(name, "left")) b |= B_LEFT;
        if (strstr(name, "right")) b |= B_RIGHT;
        held = b;
    }
    return held;
}

static void headless_present(void) {
    static const char *dir = (const char *)1;
    static int every = 60;
    if (dir == (const char *)1) {
        dir = getenv("AIRGIZ_SCREENSHOTS");
        if (getenv("AIRGIZ_SCREENSHOT_EVERY")) every = atoi(getenv("AIRGIZ_SCREENSHOT_EVERY"));
    }
    if (dir && every > 0 && frames % (unsigned)every == 0) {
        int w, h; gpu_frame_rgb(frame_rgb, &w, &h);
        char path[512]; snprintf(path, sizeof path, "%s/frame_%05u.ppm", dir, frames);
        save_ppm(path, frame_rgb, w, h);
    }
    pad_buttons[0] = scripted_buttons();
}

#ifndef AIRGIZ_NO_SDL
/* ------------------------------------------------------------ SDL window */
static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static int tex_w, tex_h;
static SDL_GameController *pad;
static uint16_t key_buttons;

static uint16_t key_bit(SDL_Keycode k) {
    switch (k) {
    case SDLK_UP: return B_UP; case SDLK_DOWN: return B_DOWN; case SDLK_LEFT: return B_LEFT; case SDLK_RIGHT: return B_RIGHT;
    case SDLK_z: return B_CROSS; case SDLK_x: return B_CIRCLE; case SDLK_a: return B_SQUARE; case SDLK_s: return B_TRIANGLE;
    case SDLK_q: return B_L1; case SDLK_w: return B_R1; case SDLK_e: return B_L2; case SDLK_r: return B_R2;
    case SDLK_RETURN: return B_START; case SDLK_BACKSPACE: case SDLK_RSHIFT: return B_SELECT;
    default: return 0;
    }
}

static uint16_t gamepad_buttons(void) {
    if (!pad) return 0;
    uint16_t b = 0;
    static const struct { SDL_GameControllerButton s; uint16_t p; } map[] = {
        {SDL_CONTROLLER_BUTTON_A, B_CROSS}, {SDL_CONTROLLER_BUTTON_B, B_CIRCLE},
        {SDL_CONTROLLER_BUTTON_X, B_SQUARE}, {SDL_CONTROLLER_BUTTON_Y, B_TRIANGLE},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, B_L1}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, B_R1},
        {SDL_CONTROLLER_BUTTON_START, B_START}, {SDL_CONTROLLER_BUTTON_BACK, B_SELECT},
        {SDL_CONTROLLER_BUTTON_DPAD_UP, B_UP}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, B_DOWN},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, B_LEFT}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, B_RIGHT},
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (SDL_GameControllerGetButton(pad, map[i].s)) b |= map[i].p;
    if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000) b |= B_L2;
    if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000) b |= B_R2;
    int lx = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX), ly = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY);
    if (lx < -16000) b |= B_LEFT; if (lx > 16000) b |= B_RIGHT;
    if (ly < -16000) b |= B_UP; if (ly > 16000) b |= B_DOWN;
    return b;
}

void platform_init(void) {
    if (platform_headless) return;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "[platform] SDL init failed (%s), running headless\n", SDL_GetError());
        platform_headless = 1; return;
    }
    window = SDL_CreateWindow("Ehrgeiz - God Bless the Ring", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              960, 720, SDL_WINDOW_RESIZABLE);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    if (!window || !renderer) { fprintf(stderr, "[platform] no window: %s\n", SDL_GetError()); platform_headless = 1; return; }
    SDL_RenderSetLogicalSize(renderer, 960, 720);   /* keep 4:3 with letterboxing */
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec want = {0}, have;
        want.freq = 44100; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
        audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (audio_dev) SDL_PauseAudioDevice(audio_dev, 0);
        else fprintf(stderr, "[platform] no audio device: %s\n", SDL_GetError());
    }
    for (int i = 0; i < SDL_NumJoysticks(); i++) if (SDL_IsGameController(i)) { pad = SDL_GameControllerOpen(i); break; }
}

static void sdl_present(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT: exit(0);
        case SDL_KEYDOWN:
            if (e.key.keysym.sym == SDLK_ESCAPE) exit(0);
            if (e.key.keysym.sym == SDLK_F11 || (e.key.keysym.sym == SDLK_RETURN && (e.key.keysym.mod & KMOD_ALT))) {
                int fs = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
                SDL_SetWindowFullscreen(window, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
                break;
            }
            key_buttons |= key_bit(e.key.keysym.sym); break;
        case SDL_KEYUP: key_buttons &= (uint16_t)~key_bit(e.key.keysym.sym); break;
        case SDL_CONTROLLERDEVICEADDED: if (!pad) pad = SDL_GameControllerOpen(e.cdevice.which); break;
        case SDL_CONTROLLERDEVICEREMOVED: if (pad) { SDL_GameControllerClose(pad); pad = NULL; } break;
        }
    }
    pad_buttons[0] = key_buttons | gamepad_buttons();

    int w, h; gpu_frame_rgb(frame_rgb, &w, &h);
    if (!texture || w != tex_w || h != tex_h) {
        if (texture) SDL_DestroyTexture(texture);
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        tex_w = w; tex_h = h;
    }
    SDL_UpdateTexture(texture, NULL, frame_rgb, w * 4);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}
#else
void platform_init(void) { platform_headless = 1; }
static void sdl_present(void) {}
#endif

/* Find a .bin disc image in the program's folder (or the current folder). */
int platform_find_disc(char *out, int n) {
    const char *dirs[2] = {".", NULL};
#ifndef AIRGIZ_NO_SDL
    char *base = SDL_GetBasePath();
    dirs[1] = base;
#endif
    for (int d = 1; d >= 0; d--) {
        if (!dirs[d]) continue;
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *e;
        while ((e = readdir(dir))) {
            size_t l = strlen(e->d_name);
            if (l > 4 && (!strcmp(e->d_name + l - 4, ".bin") || !strcmp(e->d_name + l - 4, ".BIN"))) {
                snprintf(out, (size_t)n, "%s%s%s", dirs[d], (d == 1) ? "" : "/", e->d_name);
                closedir(dir);
                return 1;
            }
        }
        closedir(dir);
    }
    return 0;
}

/* Folder for saves/settings: next to the program (current folder if unknown). */
const char *platform_data_dir(void) {
    static char dir[1024];
#ifndef AIRGIZ_NO_SDL
    if (!dir[0]) { char *b = SDL_GetBasePath(); if (b) { snprintf(dir, sizeof dir, "%s", b); SDL_free(b); } }
#endif
    return dir;
}

void platform_error(const char *msg) {
    fprintf(stderr, "%s\n", msg);
#ifndef AIRGIZ_NO_SDL
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Ehrgeiz", msg, NULL);
#endif
}

void platform_present(void) {
    frames++;
    audio_frame();
    if (platform_headless) headless_present(); else sdl_present();
}
