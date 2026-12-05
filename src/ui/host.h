#pragma once
// Services the UI files get from the host application (the public sane_term.h: Host) and the state they share
// (ui/host.cpp, ui/host_input.cpp). UI thread only unless noted.
#include "config/config.h"
#include "zc/types.h"
#include "shell/profiles.h"

namespace sane {

struct TitleRow;

extern Config g_config;             // the user's settings (UI thread only)
extern ProfileList g_profiles;      // built from g_config by app_config_changed()

void* app_hwnd();                   // the host window (HWND)
f32 app_dpi_scale();                // its DPI / 96
bool app_window_active();           // it is the foreground window
// sane-term.exe: the theme and the interface zoom are ours (ImGui style, settings Appearance page); embedded hosts
// own the style and pass the palette / chrome scale in (sane_term.h: set_look).
bool app_standalone();
bool app_scripted();                // dev runs: keys are never routed to the terminal (sane_term.h: Host.scripted)

// Thread-safe: wake the UI loop for a redraw (the host coalesces).
void app_wake();
// UI thread: redraw no later than timer_now() + seconds (cursor blink, delayed actions). The earliest request wins.
void app_wake_in(f64 seconds);

// UI thread: g_config was edited (settings window, bookmarks, zoom). Rebuilds g_profiles, applies theme changes
// (standalone), saves the file soon (debounced; always on shutdown).
void app_config_changed();

// UI thread: shows the folder picker after the current frame (modal OS dialogs run outside the ImGui frame) and
// calls done(user, path) with the chosen folder (UTF-8) — not at all when cancelled. `initial` may be null.
void app_pick_folder(const char* title, const char* initial, void (*done)(void* user, const char* path), void* user);

// The last tab was closed (sane-term.exe quits).
void app_tabs_empty();
// The host keeps this key press (its own shortcut, sane_term.h: Host.host_key): it goes to ImGui, not the terminal.
bool app_host_key(u32 vk, u8 mods);
// The default directory, resolved (UTF-8): the settings' DefaultDir, else the host's work folder (Host.work_dir),
// else %USERPROFILE%. False with out = "" when the settings' value doesn't fit after expanding %VARS%.
bool app_default_dir(char* out, u32 cap);

// UI thread: true when the keyboard / mouse message being handled (or that triggered the current UI action) came
// from real input — false when another process posted it (PostMessage / SendMessage) or injected it (SendInput),
// per GetCurrentInputMessageSource. Admin-tab input and actions that start elevated tabs require trusted input
// (security review BRK-1 / GUI-1 mitigation). Inside an ImGui frame it is false while any untrusted input may be
// consumed in that frame; outside input handling and frames (start-up) it is true. (host_input.cpp)
bool app_last_input_trusted();
// UI thread: a short notice that untrusted input aimed at an admin tab was ignored (rate-limited).
void app_note_untrusted_input();

// While true, tabs_open(..., admin = true, ...) must not start the elevated session (no UAC prompt): the tab opens
// waiting for a trusted click / Enter, which starts it (security review BRK-2). Set around start-up tabs and every
// tab the host opens through the API.
extern bool g_defer_elevation;

// The panel (host.cpp): the tab strip, then the active tab's terminal filling the rest of the current window's
// content region (or a hint without tabs), then the toasts. `row`: the strip is the window's title row
// (sane-term.exe), null for an embedded panel.
void panel_draw(const TitleRow* row);

// host_input.cpp: the keyboard goes to the active terminal (computed by input_end_frame for the next frame) and the
// window the panel was drawn into this frame (its root window).
bool input_terminal_keys();
void input_set_panel_window(void* imgui_root_window);

}  // namespace sane
