#pragma once
// Standalone self-updater lifecycle and UI (sane-term.exe only, over libextupdate). Never linked into sane_core or
// sane_term: embedded hosts run their own updater.

namespace sane {

// Initializes libextupdate and registers the Settings / menu hook. Call after init(&host) (so g_config is loaded)
// and before creating ImGui or the window. Returns false when extup_init returned EXTUP_INIT_EXIT (the caller must
// exit immediately).
bool update_ui_init(void (*request_quit)());

// Call once after open_start_tabs() when the UI is up: surfaces st.updated_to as a toast and kicks off a silent
// background check when CheckForUpdates is enabled (skipped during scripted dev runs).
void update_ui_on_start(bool scripted);

// Every frame, after draw_windows() and before titlebar_end_frame() / end_frame(): polls extup_status and draws the
// update window when open.
void update_ui_draw();

// Very last call in gui_main, after shutting down tabs, windows, D3D11 and COM: applies any scheduled update and
// relaunches if requested.
void update_ui_shutdown(bool scripted);

}  // namespace sane
