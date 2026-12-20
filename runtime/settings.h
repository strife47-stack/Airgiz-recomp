#pragma once
/* Player settings. Phase 5 adds a menu and a settings file; for now they
 * come from the command line. */
typedef struct {
    int play_movies;      /* intro/attract movies (default off until the stream bug is fixed) */
} AirgizSettings;
extern AirgizSettings airgiz_settings;
