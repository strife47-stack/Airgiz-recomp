#pragma once
/* Player settings, stored in airgiz.ini next to the program and changed from
 * the in-game menu (F1 / gamepad Guide button). */
#include <stdint.h>

#define PAD_BUTTONS 16   /* PS1 digital pad bits */

typedef struct {
    int scale;            /* 1..4: internal resolution multiplier */
    int fullscreen;       /* 0 window, 1 fullscreen */
    int smooth;           /* 0 sharp pixels, 1 smooth scaling */
    int stretch;          /* 0 keep 4:3, 1 stretch to window */
    int volume;           /* 0..100 */
    int reverb;           /* sound chip echo effect */
    int play_movies;      /* intro/attract movies (experimental) */
    int player2;          /* second gamepad = controller 2 */
    int keys[PAD_BUTTONS];    /* SDL keycode per PS1 button (0 = none) */
    int pad[PAD_BUTTONS];     /* gamepad button per PS1 button: SDL button, 100 = LT, 101 = RT, -1 none */
} AirgizSettings;

extern AirgizSettings airgiz_settings;
extern const char *const pad_button_names[PAD_BUTTONS];

void settings_defaults(void);
void settings_load(void);
void settings_save(void);
