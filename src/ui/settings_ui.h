#pragma once
// Settings window: General (default shell / admin / directory, close-on-exit, scrollback, copy-on-select),
// Startup (one default tab or a list of shell / admin / directory tabs), Bookmarks (add / browse / edit / remove / reorder / add the current tab's directory), Profiles (detected built-ins,
// custom profiles), Appearance (theme, scheme, font size). Edits g_config and calls app_config_changed().
// Owner: agent C (config + shells).
#include "zc/types.h"

namespace sane {

enum SettingsPage : u8 {
    SETTINGS_GENERAL, SETTINGS_STARTUP, SETTINGS_BOOKMARKS, SETTINGS_PROFILES, SETTINGS_APPEARANCE, SETTINGS_ABOUT
};

// Standalone app updater UI hook (sane-term.exe only, app/update_ui.cpp). Null in embedded hosts.
struct UpdateHook {
    void (*check_now)();                 // manual "Check for updates" (opens status / update modal)
    void (*draw_settings)(f32 label_w);  // draws the Updates section on Settings -> About
    const char* (*menu_label)();         // label for the "+" dropdown ("Check for updates…", etc.)
};

void settings_set_update_hook(const UpdateHook* hook);
const UpdateHook* settings_update_hook();

void settings_ui_open(u8 page);     // SettingsPage
bool settings_ui_is_open();
bool settings_ui_has_focus();       // the window (or one of its popups) had keyboard focus in the last drawn frame
void settings_ui_draw();            // every frame (no-op while closed)

}  // namespace sane
