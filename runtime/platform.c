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
static uint32_t frame_rgb[640 * 4 * 512 * 4];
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

static int boot_skip;   /* see platform_boot_skip_end() */
static void audio_frame(void) {
    static int16_t buf[2048 * 2];
    audio_acc += 44100.0 / 59.94;
    int n = (int)audio_acc; audio_acc -= n;
    if (n > 2048) n = 2048;
    spu_render(buf, n);
    if (boot_skip) return;                         /* silent while skipping the logos */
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
#include "settings.h"
#include "app_icon.h"
extern const uint8_t ui_font[95][16];
extern int gpu_scale, reverb_on;

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_GLContext glctx;
static int use_gl;
extern int gl_init(void);
extern void gl_present(int, int, int, int, int, int, int, int, int, const uint32_t *, int, int, const uint32_t *);
extern void gl_read_hires(int, int, int, int, uint32_t *);
extern int gpu_hires_display(int *, int *, int *, int *);
static SDL_Texture *texture, *overlay;
static int tex_w, tex_h, tex_smooth = -1;
static SDL_GameController *pads[2];
static uint16_t key_buttons;
static int menu_open, menu_sel, menu_page, menu_capture = -1;
static uint32_t ov[640 * 480];          /* menu overlay pixels */
static int unfocused, fast_forward, want_shot, cmdline_fast;
/* "Skip intro logos": the startup runs at full speed, black and silent, until
 * the intro movie (or, with movies off, the point where it would play) */
void platform_boot_skip_end(void) {
    if (!boot_skip) return;
    boot_skip = 0;
    fprintf(stderr, "[boot] logos skipped (%u frames at full speed, %.1f s)\n", frames, SDL_GetTicks() / 1000.0);
    extern int psx_unthrottled; extern void psx_resync_clock(void);
    psx_unthrottled = fast_forward || cmdline_fast; psx_resync_clock();
}
const char *platform_data_dir(void);

/* F12: save the current picture (full internal resolution) as a BMP next to the program */
static void save_screenshot(void) {
    int dx, dy, dw, dh, w, h;
    if (use_gl && gpu_hires_display(&dx, &dy, &dw, &dh)) { gl_read_hires(dx, dy, dw, dh, frame_rgb); w = dw * gpu_scale; h = dh * gpu_scale; }
    else gpu_frame_rgb(frame_rgb, &w, &h);
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormatFrom(frame_rgb, w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return;
    char path[1200]; static int n;
    for (;;) {
        snprintf(path, sizeof path, "%sscreenshot_%03d.bmp", platform_data_dir(), ++n);
        FILE *f = fopen(path, "rb"); if (!f) break; fclose(f);
    }
    if (SDL_SaveBMP(surf, path) == 0) fprintf(stderr, "[screenshot] %s\n", path);
    SDL_FreeSurface(surf);
}

static void apply_display_settings(void) {
    AirgizSettings *s = &airgiz_settings;
    gpu_scale = s->scale;
    reverb_on = s->reverb;
    audio_volume = s->volume;
    { extern int cd_fast_load, spu_music_volume, gl_tex_filter;
      cd_fast_load = s->fast_load; spu_music_volume = s->music_volume; gl_tex_filter = s->tex_filter;
      extern int gl_widescreen, gte_widescreen; gl_widescreen = gte_widescreen = s->widescreen;
      extern int gl_frame_interp; gl_frame_interp = s->frame_interp; }
    if (use_gl) SDL_GL_SetSwapInterval(s->vsync ? 1 : 0);
    SDL_SetWindowFullscreen(window, s->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    if (renderer) {
        if (s->stretch) SDL_RenderSetLogicalSize(renderer, 0, 0);
        else SDL_RenderSetLogicalSize(renderer, s->widescreen ? 1280 : 960, 720);
    }
    if (tex_smooth != s->smooth && texture) { SDL_DestroyTexture(texture); texture = NULL; }
}

static uint16_t keyboard_bit(SDL_Keycode k) {
    uint16_t b = 0;
    for (int i = 0; i < PAD_BUTTONS; i++) if (airgiz_settings.keys[i] && airgiz_settings.keys[i] == (int)k) b |= (uint16_t)(1u << i);
    return b;
}

static uint16_t gamepad_bits(SDL_GameController *gc) {
    if (!gc) return 0;
    uint16_t b = 0;
    for (int i = 0; i < PAD_BUTTONS; i++) {
        int m = airgiz_settings.pad[i];
        int on = 0;
        if (m == 100) on = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000;
        else if (m == 101) on = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000;
        else if (m >= 0) on = SDL_GameControllerGetButton(gc, (SDL_GameControllerButton)m);
        if (on) b |= (uint16_t)(1u << i);
    }
    int lx = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX), ly = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY);
    if (lx < -16000) b |= 1 << 7; if (lx > 16000) b |= 1 << 5;
    if (ly < -16000) b |= 1 << 4; if (ly > 16000) b |= 1 << 6;
    return b;
}

static void open_pads(void) {
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i)) continue;
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
        int have = 0;
        for (int k = 0; k < 2; k++) if (pads[k] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[k])) == id) have = 1;
        if (have) continue;
        for (int k = 0; k < 2; k++) if (!pads[k]) { pads[k] = SDL_GameControllerOpen(i); break; }
    }
}

void platform_init(void) {
    settings_load();
    { extern int psx_unthrottled; cmdline_fast = psx_unthrottled;
      if (airgiz_settings.skip_logos && !cmdline_fast) { boot_skip = 1; psx_unthrottled = 1; } }
    if (platform_headless) { gpu_scale = 1; return; }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "[platform] SDL init failed (%s), running headless\n", SDL_GetError());
        platform_headless = 1; return;
    }
    const char *title = "Ehrgeiz - God Bless the Ring   (F1: settings)";
    /* GPU renderer: OpenGL 3.3 core. Falls back to SDL's renderer (CPU drawing). */
    if (!getenv("AIRGIZ_NOGL")) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 960, 720,
                                  SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL);
        if (window && (glctx = SDL_GL_CreateContext(window)) && gl_init()) {
            use_gl = 1;
            SDL_GL_SetSwapInterval(0);
        } else {
            fprintf(stderr, "[platform] OpenGL 3.3 unavailable (%s): using CPU drawing\n", SDL_GetError());
            if (glctx) SDL_GL_DeleteContext(glctx);
            if (window) SDL_DestroyWindow(window);
            window = NULL; glctx = NULL;
        }
    }
    if (!use_gl) {
        window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 960, 720, SDL_WINDOW_RESIZABLE);
        renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED) : NULL;
        if (!window || !renderer) { fprintf(stderr, "[platform] no window: %s\n", SDL_GetError()); platform_headless = 1; return; }
        overlay = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 640, 480);
        SDL_SetTextureBlendMode(overlay, SDL_BLENDMODE_BLEND);
    }
    {   /* title bar / taskbar icon */
        SDL_Surface *ic = SDL_CreateRGBSurfaceWithFormatFrom((void *)app_icon_rgba, 64, 64, 32, 64 * 4, SDL_PIXELFORMAT_RGBA32);
        if (ic) { SDL_SetWindowIcon(window, ic); SDL_FreeSurface(ic); }
    }
    open_pads();
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec want = {0}, have;
        want.freq = 44100; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
        audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (audio_dev) SDL_PauseAudioDevice(audio_dev, 0);
        else fprintf(stderr, "[platform] no audio device: %s\n", SDL_GetError());
    }
    apply_display_settings();
}

/* ------------------------------------------------------------ menu drawing */
static void ov_rect(int x, int y, int w, int h, uint32_t c) {
    for (int j = y; j < y + h; j++) if (j >= 0 && j < 480) for (int i = x; i < x + w; i++) if (i >= 0 && i < 640) ov[j * 640 + i] = c;
}
static void ov_text(int x, int y, const char *t, uint32_t c) {
    for (; *t; t++, x += 8) {
        int ch = (unsigned char)*t; if (ch < 32 || ch > 126) ch = '?';
        for (int r = 0; r < 16; r++) {
            uint8_t bits = ui_font[ch - 32][r];
            for (int b = 0; b < 8; b++) if (bits & (0x80 >> b)) { int px = x + b, py = y + r; if (px >= 0 && px < 640 && py >= 0 && py < 480) ov[py * 640 + px] = c; }
        }
    }
}

static const char *key_name(int k) { if (!k) return "-"; const char *n = SDL_GetKeyName((SDL_Keycode)k); return n && *n ? n : "?"; }
static const char *pad_name(int m) {
    if (m == 100) return "LT"; if (m == 101) return "RT"; if (m < 0) return "-";
    static const char *names[] = {"A", "B", "X", "Y", "Back", "Guide", "Start", "LStick", "RStick", "LB", "RB", "Up", "Down", "Left", "Right"};
    return m < 15 ? names[m] : "?";
}

/* menu model: page 0 = main, page 1 = controls */
enum { M_SCALE, M_FILTER, M_WIDE, M_FPS, M_FULL, M_SMOOTH, M_ASPECT, M_VSYNC, M_VOLUME, M_MUSIC, M_REVERB, M_FASTLOAD, M_LOGOS, M_MOVIES, M_PAUSE,
       M_P2, M_CONTROLS, M_DEFAULTS, M_BACK, M_COUNT };
static const int ctrl_order[14] = {14, 13, 15, 12, 10, 11, 8, 9, 3, 0, 4, 6, 7, 5};   /* X O [] /\ L1 R1 L2 R2 Start Select dpad */

static int menu_items(void) { return menu_page == 0 ? M_COUNT : 14 + 2; }

static void menu_draw(void) {
    AirgizSettings *s = &airgiz_settings;
    for (int i = 0; i < 640 * 480; i++) ov[i] = 0xC0000000;
    ov_rect(80, 18, 480, 446, 0xE0181830);
    ov_rect(80, 18, 480, 2, 0xFF6060C0);
    char line[96];
    uint32_t white = 0xFFFFFFFF, gray = 0xFFA0A0B0, hi = 0xFFFFD040;
    if (menu_page == 0) {
        ov_text(100, 30, "SETTINGS", hi);
        ov_text(330, 30, "F1/Esc/B: back to game", gray);
        const char *labels[M_COUNT] = {"Resolution", "Texture filtering", "Widescreen", "Frame rate", "Display", "Image", "Aspect ratio", "VSync",
                                       "Volume", "Music volume", "Reverb (echo)", "Fast loading", "Intro logos", "Intro movies",
                                       "Pause in background", "Player 2 gamepad", "Controls...",
                                       "Reset to defaults", "Back to game"};
        for (int i = 0; i < M_COUNT; i++) {
            char val[48] = "";
            switch (i) {
            case M_SCALE: snprintf(val, sizeof val, "%dx%s", s->scale, s->scale == 1 ? " (original)" : ""); break;
            case M_FILTER: snprintf(val, sizeof val, "%s", s->tex_filter ? "Bilinear" : "Off (original)"); break;
            case M_WIDE: snprintf(val, sizeof val, "%s", s->widescreen ? "16:9 (wider view)" : "Off (4:3)"); break;
            case M_FPS: snprintf(val, sizeof val, "%s", s->frame_interp ? "120 (interpolated)" : "60 (original)"); break;
            case M_FULL: snprintf(val, sizeof val, "%s", s->fullscreen ? "Fullscreen" : "Window"); break;
            case M_SMOOTH: snprintf(val, sizeof val, "%s", s->smooth ? "Smooth" : "Sharp"); break;
            case M_ASPECT: snprintf(val, sizeof val, "%s", s->stretch ? "Stretch" : "4:3"); break;
            case M_VSYNC: snprintf(val, sizeof val, "%s", s->vsync ? "On" : "Off"); break;
            case M_VOLUME: snprintf(val, sizeof val, "%d%%", s->volume); break;
            case M_MUSIC: snprintf(val, sizeof val, "%d%%", s->music_volume); break;
            case M_REVERB: snprintf(val, sizeof val, "%s", s->reverb ? "On" : "Off"); break;
            case M_FASTLOAD: snprintf(val, sizeof val, "%s", s->fast_load ? "On" : "Off (original)"); break;
            case M_LOGOS: snprintf(val, sizeof val, "%s", s->skip_logos ? "Skip" : "Show"); break;
            case M_MOVIES: snprintf(val, sizeof val, "%s", s->play_movies ? "Play" : "Skip"); break;
            case M_PAUSE: snprintf(val, sizeof val, "%s", s->pause_unfocused ? "On" : "Off"); break;
            case M_P2: snprintf(val, sizeof val, "%s", s->player2 ? "On" : "Off"); break;
            }
            int y = 50 + i * 19;
            if (i == menu_sel) ov_rect(92, y - 2, 456, 19, 0xFF303070);
            ov_text(104, y, labels[i], i == menu_sel ? hi : white);
            if (val[0]) { snprintf(line, sizeof line, "< %s >", val); ov_text(340, y, line, i == menu_sel ? hi : gray); }
        }
        ov_text(100, 426, "Left/Right: change   Enter/A: select", gray);
        ov_text(100, 444, "Tab: fast-forward (hold)   F12: screenshot", gray);
    } else {
        ov_text(100, 52, "CONTROLS (player 1 keys, both gamepads)", hi);
        for (int i = 0; i < 16; i++) {
            int y = 80 + i * 21;
            if (i == menu_sel) ov_rect(92, y - 3, 456, 20, 0xFF303070);
            if (i < 14) {
                int b = ctrl_order[i];
                snprintf(line, sizeof line, "%-10s key: %-12s pad: %s", pad_button_names[b], key_name(s->keys[b]), pad_name(s->pad[b]));
                ov_text(104, y, line, i == menu_sel ? hi : white);
            } else ov_text(104, y, i == 14 ? "Reset controls" : "Back", i == menu_sel ? hi : white);
        }
        if (menu_capture >= 0) {
            ov_rect(140, 200, 360, 60, 0xFF101040);
            snprintf(line, sizeof line, "Press a key or gamepad button for %s", pad_button_names[menu_capture]);
            ov_text(150, 212, line, hi);
            ov_text(150, 234, "(Esc: cancel)", gray);
        } else ov_text(100, 424, "Enter/A: change a button", gray);
    }
}

static void menu_change(int dir) {
    AirgizSettings *s = &airgiz_settings;
    switch (menu_sel) {
    case M_SCALE: s->scale += dir; if (s->scale < 1) s->scale = 4; if (s->scale > 4) s->scale = 1; break;
    case M_FULL: s->fullscreen ^= 1; break;
    case M_SMOOTH: s->smooth ^= 1; break;
    case M_ASPECT: s->stretch ^= 1; break;
    case M_VOLUME: s->volume += dir * 10; if (s->volume < 0) s->volume = 0; if (s->volume > 100) s->volume = 100; break;
    case M_REVERB: s->reverb ^= 1; break;
    case M_MOVIES: s->play_movies ^= 1; break;
    case M_P2: s->player2 ^= 1; break;
    case M_FILTER: s->tex_filter ^= 1; break;
    case M_WIDE: s->widescreen ^= 1; break;
    case M_FPS: s->frame_interp ^= 1; break;
    case M_VSYNC: s->vsync ^= 1; break;
    case M_MUSIC: s->music_volume += dir * 10; if (s->music_volume < 0) s->music_volume = 0; if (s->music_volume > 100) s->music_volume = 100; break;
    case M_FASTLOAD: s->fast_load ^= 1; break;
    case M_LOGOS: s->skip_logos ^= 1; break;
    case M_PAUSE: s->pause_unfocused ^= 1; break;
    default: return;
    }
    apply_display_settings();
    settings_save();
}

static void menu_activate(void) {
    if (menu_page == 0) {
        if (menu_sel == M_CONTROLS) { menu_page = 1; menu_sel = 0; }
        else if (menu_sel == M_DEFAULTS) { settings_defaults(); apply_display_settings(); settings_save(); }
        else if (menu_sel == M_BACK) menu_open = 0;
        else menu_change(1);
    } else {
        if (menu_sel < 14) menu_capture = ctrl_order[menu_sel];
        else if (menu_sel == 14) {
            AirgizSettings keep = airgiz_settings; settings_defaults();
            memcpy(keep.keys, airgiz_settings.keys, sizeof keep.keys); memcpy(keep.pad, airgiz_settings.pad, sizeof keep.pad);
            airgiz_settings = keep; settings_save();
        } else { menu_page = 0; menu_sel = M_CONTROLS; }
    }
}

static void menu_back(void) {
    if (menu_capture >= 0) { menu_capture = -1; return; }
    if (menu_page == 1) { menu_page = 0; menu_sel = M_CONTROLS; return; }
    menu_open = 0;
}

/* menu navigation event; returns 1 if consumed */
static int menu_event(SDL_Event *e) {
    if (menu_capture >= 0) {
        if (e->type == SDL_KEYDOWN) {
            if (e->key.keysym.sym == SDLK_ESCAPE) menu_capture = -1;
            else { airgiz_settings.keys[menu_capture] = (int)e->key.keysym.sym; menu_capture = -1; settings_save(); }
            return 1;
        }
        if (e->type == SDL_CONTROLLERBUTTONDOWN && e->cbutton.button != SDL_CONTROLLER_BUTTON_GUIDE) {
            airgiz_settings.pad[menu_capture] = e->cbutton.button; menu_capture = -1; settings_save(); return 1;
        }
        if (e->type == SDL_CONTROLLERAXISMOTION && e->caxis.value > 24000 &&
            (e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) {
            airgiz_settings.pad[menu_capture] = e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? 100 : 101;
            menu_capture = -1; settings_save(); return 1;
        }
        return 0;
    }
    int up = 0, down = 0, left = 0, right = 0, ok = 0, back = 0;
    if (e->type == SDL_KEYDOWN) {
        SDL_Keycode k = e->key.keysym.sym;
        up = k == SDLK_UP; down = k == SDLK_DOWN; left = k == SDLK_LEFT; right = k == SDLK_RIGHT;
        ok = k == SDLK_RETURN || k == SDLK_SPACE; back = k == SDLK_ESCAPE || k == SDLK_F1 || k == SDLK_BACKSPACE;
    } else if (e->type == SDL_CONTROLLERBUTTONDOWN) {
        int b = e->cbutton.button;
        up = b == SDL_CONTROLLER_BUTTON_DPAD_UP; down = b == SDL_CONTROLLER_BUTTON_DPAD_DOWN;
        left = b == SDL_CONTROLLER_BUTTON_DPAD_LEFT; right = b == SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
        ok = b == SDL_CONTROLLER_BUTTON_A; back = b == SDL_CONTROLLER_BUTTON_B || b == SDL_CONTROLLER_BUTTON_GUIDE;
    } else return 0;
    int n = menu_items();
    if (up) menu_sel = (menu_sel + n - 1) % n;
    if (down) menu_sel = (menu_sel + 1) % n;
    if (left && menu_page == 0) menu_change(-1);
    if (right && menu_page == 0) menu_change(1);
    if (ok) menu_activate();
    if (back) menu_back();
    return 1;
}

/* debug: save the menu pages as images (--menushot) */
void platform_menushot(void) {
    for (int page = 0; page < 2; page++) {
        menu_page = page; menu_sel = page ? 2 : 0;
        if (page) menu_capture = -1;
        menu_draw();
        char path[64]; snprintf(path, sizeof path, "menu%d.ppm", page);
        save_ppm(path, ov, 640, 480);
    }
}

static void render_gl(int with_menu) {
    int ww, wh; SDL_GL_GetDrawableSize(window, &ww, &wh);
    int dx, dy, dw, dh, w = 0, h = 0;
    int hi = gpu_hires_display(&dx, &dy, &dw, &dh);
    if (!hi) gpu_frame_rgb(frame_rgb, &w, &h);
    if (with_menu) menu_draw();
    /* 120 fps: show the blended in-between frame now, the real one half a frame later */
    { extern int psx_unthrottled; extern int gl_build_interp(float, int, int, int, int); extern void gl_present_interp(int);
      extern int64_t psx_lateness_ns(void);
      /* in busy scenes, if the game is running late, skip the in-between frame so 120 fps never slows the game down */
      static int force = -1; if (force < 0) force = getenv("AIRGIZ_INTERP_FORCE") != NULL;   /* testing */
      int late = !force && psx_lateness_ns() > 2000000;
      if (hi && !with_menu && airgiz_settings.frame_interp && !psx_unthrottled && !late && gl_build_interp(0.5f, dx, dy, dw, dh)) {
          Uint64 t0 = SDL_GetPerformanceCounter(), f = SDL_GetPerformanceFrequency();
          gl_present_interp(1);
          { const char *d = getenv("AIRGIZ_SCREENSHOTS"); const char *e = getenv("AIRGIZ_SCREENSHOT_EVERY");
            if (d && e && frames % (unsigned)atoi(e) == 0) {      /* testing: also save the in-between frame */
                char path[512]; snprintf(path, sizeof path, "%s/frame_%05u_interp.ppm", d, frames);
                gl_read_hires(dx, dy, dw, dh, frame_rgb); save_ppm(path, frame_rgb, dw * gpu_scale, dh * gpu_scale); } }
          gl_present(ww, wh, airgiz_settings.stretch, airgiz_settings.smooth, hi, dx, dy, dw, dh, frame_rgb, w, h, NULL);
          gl_present_interp(0);
          SDL_GL_SwapWindow(window);
          if (!airgiz_settings.vsync) {
              Uint64 until = t0 + f * 1001 / 120000;              /* half of a 59.94 Hz frame */
              for (;;) { Uint64 n = SDL_GetPerformanceCounter(); if (n >= until) break;
                         if ((until - n) * 1000 / f > 2) SDL_Delay(1); }
          }
      } }
    gl_present(ww, wh, airgiz_settings.stretch, airgiz_settings.smooth, hi, dx, dy, dw, dh, frame_rgb, w, h, with_menu ? ov : NULL);
    /* testing aid: AIRGIZ_SCREENSHOTS also works in GPU mode */
    static const char *dir = (const char *)1; static int every = 60;
    if (dir == (const char *)1) { dir = getenv("AIRGIZ_SCREENSHOTS"); if (getenv("AIRGIZ_SCREENSHOT_EVERY")) every = atoi(getenv("AIRGIZ_SCREENSHOT_EVERY")); }
    if (dir && every > 0 && frames % (unsigned)every == 0) {
        char path[512]; snprintf(path, sizeof path, "%s/frame_%05u.ppm", dir, frames);
        if (hi) { extern int gpu_scale; int sc = gpu_scale; gl_read_hires(dx, dy, dw, dh, frame_rgb); save_ppm(path, frame_rgb, dw * sc, dh * sc); }
        else save_ppm(path, frame_rgb, w, h);
    }
    SDL_GL_SwapWindow(window);
}

/* a plain black frame (used while the startup logos are skipped) */
static void frame_black(void) {
    if (use_gl) { extern void gl_clear_black(int, int); int ww, wh; SDL_GL_GetDrawableSize(window, &ww, &wh); gl_clear_black(ww, wh); SDL_GL_SwapWindow(window); }
    else if (renderer) { SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255); SDL_RenderClear(renderer); SDL_RenderPresent(renderer); }
}

static void render(int with_menu) {
    if (use_gl) { render_gl(with_menu); return; }
    int w, h; gpu_frame_rgb(frame_rgb, &w, &h);
    if (!texture || w != tex_w || h != tex_h || tex_smooth != airgiz_settings.smooth) {
        if (texture) SDL_DestroyTexture(texture);
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, airgiz_settings.smooth ? "linear" : "nearest");
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        tex_w = w; tex_h = h; tex_smooth = airgiz_settings.smooth;
    }
    SDL_UpdateTexture(texture, NULL, frame_rgb, w * 4);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    if (with_menu) {
        menu_draw();
        SDL_UpdateTexture(overlay, NULL, ov, 640 * 4);
        SDL_RenderCopy(renderer, overlay, NULL, NULL);
    }
    SDL_RenderPresent(renderer);
}

static int handle_common(SDL_Event *e) {
    switch (e->type) {
    case SDL_QUIT: exit(0);
    case SDL_CONTROLLERDEVICEADDED: open_pads(); return 1;
    case SDL_CONTROLLERDEVICEREMOVED:
        for (int k = 0; k < 2; k++) if (pads[k] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[k])) == e->cdevice.which) {
            SDL_GameControllerClose(pads[k]); pads[k] = NULL; }
        return 1;
    case SDL_KEYDOWN:
        if (e->key.keysym.sym == SDLK_F11 || (e->key.keysym.sym == SDLK_RETURN && (e->key.keysym.mod & KMOD_ALT))) {
            airgiz_settings.fullscreen ^= 1; apply_display_settings(); settings_save(); return 1;
        }
        break;
    }
    return 0;
}

static void sdl_present(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (handle_common(&e)) continue;
        int open_menu = (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F1) ||
                        (e.type == SDL_CONTROLLERBUTTONDOWN && e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE);
        if (open_menu) { menu_open = 1; menu_page = 0; menu_sel = 0; key_buttons = 0; continue; }
        if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST && airgiz_settings.pause_unfocused) {
            unfocused = 1; key_buttons = 0; continue;
        }
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_TAB) { fast_forward = 1; continue; }
        if (e.type == SDL_KEYUP && e.key.keysym.sym == SDLK_TAB) { fast_forward = 0; continue; }
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F12 && !e.key.repeat) { want_shot = 1; continue; }
        if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F3 && !e.key.repeat) {   /* performance readout in the console */
            extern int psx_stats; psx_stats ^= 1; fprintf(stderr, "[stats] performance readout %s (F3)\n", psx_stats ? "on" : "off"); continue; }
        if (e.type == SDL_KEYDOWN && !e.key.repeat) {
            if (e.key.keysym.sym == SDLK_ESCAPE) exit(0);
            key_buttons |= keyboard_bit(e.key.keysym.sym);
        } else if (e.type == SDL_KEYUP) key_buttons &= (uint16_t)~keyboard_bit(e.key.keysym.sym);
    }
    /* settings menu: the game is paused until it closes */
    while (menu_open) {
        render(1);
        if (SDL_WaitEventTimeout(&e, 50)) {
            if (!handle_common(&e)) menu_event(&e);
        }
        key_buttons = 0;
    }
    /* window in the background: the game waits (sound stops) until it is focused again */
    while (unfocused) {
        render(0);
        if (SDL_WaitEventTimeout(&e, 100)) {
            if (handle_common(&e)) continue;
            if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED)) unfocused = 0;
        }
        extern void psx_resync_clock(void); psx_resync_clock();
    }
    if (boot_skip && frames > 60 * 60) platform_boot_skip_end();       /* safety: never longer than a minute */
    { extern int psx_unthrottled; static int was_ff; if (fast_forward != was_ff) { psx_unthrottled = fast_forward || cmdline_fast || boot_skip; was_ff = fast_forward;
        extern void psx_resync_clock(void); if (!fast_forward) psx_resync_clock(); } }
    pad_buttons[0] = key_buttons | gamepad_bits(pads[0]) | (airgiz_settings.player2 ? 0 : gamepad_bits(pads[1])) | scripted_buttons();
    pad_buttons[1] = airgiz_settings.player2 ? gamepad_bits(pads[1]) : 0;
    { extern int pad_connected[2]; pad_connected[1] = airgiz_settings.player2 && pads[1] != NULL; }
    { extern void gpu_flush(void), gl_frame_end(void); if (use_gl) { gpu_flush(); gl_frame_end(); } }
    if (boot_skip) { if (frames % 8 == 0) { frame_black(); } return; }   /* skipping the logos: keep the window alive, show black */
    if (fast_forward && frames % 4) return;     /* fast-forward: show every 4th frame */
    render(0);
    if (want_shot) { want_shot = 0; save_screenshot(); }
}
#else
#include "settings.h"
extern int gpu_scale;
void platform_boot_skip_end(void) {}
void platform_init(void) { platform_headless = 1; settings_load(); gpu_scale = 1; }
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
char platform_data_override[1024];   /* --data-dir=: saves and settings go here (used by launchers) */
const char *platform_data_dir(void) {
    static char dir[1024];
    if (platform_data_override[0] && !dir[0]) {
        size_t n = strlen(platform_data_override);
        int slash = platform_data_override[n - 1] == '/' || platform_data_override[n - 1] == '\\';
        snprintf(dir, sizeof dir, "%s%s", platform_data_override, slash ? "" : "/");
#ifdef _WIN32
        { extern int mkdir(const char *); mkdir(platform_data_override); }
#else
        { char cmd[1100]; snprintf(cmd, sizeof cmd, "mkdir -p '%s'", platform_data_override); (void)!system(cmd); }
#endif
    }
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
