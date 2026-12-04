#pragma once
// App-wide state and services of the GUI process (main_gui.cpp). Owner: agent D (app shell).
#include "config/config.h"
#include "core/types.h"
#include "shell/profiles.h"

extern Config g_config;             // the user's settings (UI thread only)
extern ProfileList g_profiles;      // built from g_config by app_config_changed()

void* app_hwnd();                   // the main window (HWND)
f32 app_dpi_scale();
bool app_window_active();           // the main window is the foreground window

// Thread-safe: wake the UI loop for a redraw (coalesced: many calls → one PostMessage until the next frame).
void app_wake();
// UI thread: redraw no later than timer_now() + seconds (cursor blink, delayed actions). The earliest request wins.
void app_wake_in(f64 seconds);

// UI thread: g_config was edited (settings window, bookmarks, zoom). Rebuilds g_profiles, applies theme / font
// changes, saves the file soon (debounced; always on exit).
void app_config_changed();

// UI thread: shows the folder picker after the current frame (modal OS dialogs run outside the ImGui frame) and
// calls done(user, path) with the chosen folder (UTF-8) — not at all when cancelled. `initial` may be null.
void app_pick_folder(const char* title, const char* initial, void (*done)(void* user, const char* path), void* user);

// Ask the main loop to close the window (after the current frame).
void app_quit();

// UI thread: true when the keyboard / mouse message being handled (or that triggered the current UI action) came
// from real input — false when another process posted it (PostMessage / SendMessage) or injected it (SendInput),
// per GetCurrentInputMessageSource. Admin-tab input and actions that start elevated tabs require trusted input
// (security review BRK-1 / GUI-1 mitigation). Inside an ImGui frame it is false while any untrusted input may be
// consumed in that frame; outside input handling and frames (start-up) it is true.
bool app_last_input_trusted();
// UI thread: a short notice that untrusted input aimed at an admin tab was ignored (rate-limited).
void app_note_untrusted_input();

// UI thread, start-up (security review BRK-2): while true, tabs_open(..., admin = true, ...) must not start the
// elevated session (no UAC prompt): the tab opens waiting for a trusted click / Enter, which starts it.
extern bool g_defer_elevation;
