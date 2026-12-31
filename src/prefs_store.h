#pragma once

typedef struct {
    char font[128];
    char fg[16];
    char bg[16];
    char theme[32];             /* "Custom" or a name from prefs.c's THEMES table */
    char color_scheme[16];      /* "auto", "light", or "dark" */
    char default_agent[16];     /* "opencode", "pi", or "custom" */
    char custom_agent_cmd[256]; /* command used when default_agent == "custom" */
} GattnPrefs;

GattnPrefs prefs_load(void);
void       prefs_save(const GattnPrefs *p);
