// The library's side of the host contract (sane_term.h; DESIGN.md §13): the Host callbacks behind the app_*
// services, the settings file (load, debounced save), the folder picker, the panel and the tab API. (The broker
// entry points are in pty/pty_broker_api.cpp: no UI in the elevated helper.)
#include "sane_term.h"
#include "ui/host.h"
#include "ui/hotkeys.h"
#include "ui/newtab_ui.h"
#include "ui/settings_ui.h"
#include "ui/tabs.h"
#include "ui/term_view.h"
#include "ui/theme.h"
#include "zc/dialogs.h"
#include "zc/pathsafe.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace sane {

Config g_config;
ProfileList g_profiles;

namespace {
struct FolderPick {
    bool pending;
    char title[256];
    char initial[CFG_PATH_MAX];
    void (*done)(void* user, const char* path);
    void* user;
};
}  // namespace

static Host s_host;
static wchar_t s_ini_path[MAX_PATH];
static f64 s_save_at;               // debounced config save, 0 = none
static FolderPick s_pick;

// ---- host.h --------------------------------------------------------------------------------------------

void* app_hwnd() { return s_host.hwnd; }
f32 app_dpi_scale() { return s_host.dpi_scale ? s_host.dpi_scale() : 1.0f; }
bool app_window_active() { return s_host.window_active && s_host.window_active(); }
bool app_standalone() { return s_host.standalone; }
bool app_scripted() { return s_host.scripted; }

void app_wake() {
    if (s_host.wake) s_host.wake();
}

void app_wake_in(f64 seconds) {
    if (s_host.wake_in) s_host.wake_in(seconds);
}

void app_config_changed() {
    profiles_build(&g_profiles, &g_config);
    if (s_host.standalone) theme_set(g_config.theme);      // applied between frames (theme_take_change)
    if (!s_host.ini_none) s_save_at = timer_now() + 1.0;
    app_wake();
}

void app_pick_folder(const char* title, const char* initial, void (*done)(void* user, const char* path), void* user) {
    s_pick.pending = true;
    str_copy(s_pick.title, sizeof(s_pick.title), title ? title : "Choose a folder");
    str_copy(s_pick.initial, sizeof(s_pick.initial), initial ? initial : "");
    s_pick.done = done;
    s_pick.user = user;
    app_wake();
}

void app_tabs_empty() {
    if (s_host.tabs_empty) s_host.tabs_empty();
}

bool app_host_key(u32 vk, u8 mods) { return s_host.host_key && s_host.host_key(vk, mods); }

bool app_default_dir(char* out, u32 cap) {
    if (!g_config.default_dir[0] && s_host.work_dir && cap) {
        out[0] = 0;
        if (s_host.work_dir(out, cap) && out[0] && path_dir_ok_nonblocking(out)) return true;
    }
    return config_resolve_dir(g_config.default_dir, out, cap);
}

// ---- set-up / settings file ----------------------------------------------------------------------------

bool init(const Host* host) {
    if (!host || !host->wake || !host->wake_in || !host->dpi_scale || !host->window_active) return false;
    if (host->ini_path && wcslen(host->ini_path) >= ARRAY_COUNT(s_ini_path)) return false;
    s_host = *host;
    s_host.ini_path = nullptr;      // copied below; the host's string needn't outlive init
    s_ini_path[0] = 0;
    if (host->ini_path && !host->ini_none) wcsncpy_s(s_ini_path, host->ini_path, _TRUNCATE);

    // The given file | none, else the default location.
    if (s_host.ini_none) {
        config_defaults(&g_config);
    } else {
        if (!s_ini_path[0]) config_default_path(s_ini_path, ARRAY_COUNT(s_ini_path));
        if (s_ini_path[0]) config_load(&g_config, s_ini_path);
        else config_defaults(&g_config);
    }
    // An ignored portable ini (untrusted location / downloaded) or a config moved aside as unreadable (CFG-7, CFG-8).
    if (const char* note = config_portable_note()) tabbar_notify(note, 10.0);
    profiles_build(&g_profiles, &g_config);
    if (s_host.standalone) {
        theme_set(g_config.theme);
        theme_take_change();
    }
    return true;
}

void set_window(void* hwnd) { s_host.hwnd = hwnd; }

static void save_config_now() {
    s_save_at = 0.0;
    if (s_host.ini_none || !s_ini_path[0]) return;
    config_save(&g_config, s_ini_path);
}

void shutdown() {
    save_config_now();
    tabs_close_all();       // joins the pty threads before anything they touch goes away
}

void set_fonts(const Fonts* fonts) {
    ThemeFonts given = {};
    if (fonts) given = { fonts->regular, fonts->semibold, fonts->mono, fonts->icons };
    theme_use_fonts(&given);
}

void set_look(bool dark, float chrome_scale) { theme_set_embedded(dark, chrome_scale); }

void tick() {
    tabs_poll();
    if (s_save_at != 0.0 && timer_now() >= s_save_at) save_config_now();
}

double tick_due_in() {
    if (s_save_at == 0.0) return -1.0;
    const f64 left = s_save_at - timer_now();
    return left > 0.0 ? left : 0.0;
}

// ---- folder picker -------------------------------------------------------------------------------------

bool modal_pending() { return s_pick.pending; }

void after_frame() {
    if (!s_pick.pending) return;
    s_pick.pending = false;
    PickOptions o;
    o.kind = PICK_FOLDER;
    o.title = s_pick.title;
    o.initial_dir = s_pick.initial;
    o.owner = s_host.hwnd;
    char path8[CFG_PATH_MAX];
    if (pick_run(&o, path8, sizeof(path8)) && s_pick.done) s_pick.done(s_pick.user, path8);
}

// ---- panel ---------------------------------------------------------------------------------------------

void panel_draw(const TitleRow* row) {
    input_set_panel_window(ImGui::GetCurrentWindow()->RootWindow);
    tabbar_draw(row);
    if (Tab* t = tabs_active()) {
        term_view_draw(t, input_terminal_keys() && app_window_active());
    } else {
        const char* hint = "No tabs. Ctrl+Shift+T opens the default shell.";
        const ImVec2 at = ImGui::GetCursorScreenPos(), avail = ImGui::GetContentRegionAvail(), size = ImGui::CalcTextSize(hint);
        ImGui::SetCursorScreenPos(ImVec2(at.x + (avail.x - size.x) * 0.5f, at.y + avail.y * 0.4f));
        ImGui::TextDisabled("%s", hint);
    }
    tabbar_draw_overlays();
}

void draw() { panel_draw(nullptr); }

void draw_windows() {
    settings_ui_draw();
    newtab_dialog_draw();
}

// ---- tabs ----------------------------------------------------------------------------------------------

static u32 id_of(const Tab* t) { return t ? t->id : 0; }

// The configured start-up tabs in order (unknown profile → the default one), the first one active. Returns it, or
// null when none could be opened.
static Tab* open_startup_list() {
    Tab* first = nullptr;
    for (u32 i = 0; i < g_config.startup_count && i < STARTUP_TAB_MAX; ++i) {
        const StartupTab* s = &g_config.startup_tabs[i];
        const Profile* p = profiles_find(&g_profiles, s->profile);
        if (!p) p = profiles_default(&g_profiles, &g_config);
        Tab* t = tabs_open(p, s->admin, s->dir);
        if (!first) first = t;
    }
    tabs_activate(first);
    return first;
}

u32 open_start_tabs(const StartTab* given) {
    // Admin tabs wait for a click / Enter before the UAC prompt (security review BRK-2): nothing outside the window
    // can make sane-term ask for elevation.
    const bool defer = g_defer_elevation;
    g_defer_elevation = true;
    const bool one = given && ((given->profile && given->profile[0]) || given->admin_given || (given->dir && given->dir[0]));
    Tab* t = nullptr;
    if (one) {
        const Profile* p = given->profile && given->profile[0] ? profiles_find(&g_profiles, given->profile) : nullptr;
        if (!p) p = profiles_default(&g_profiles, &g_config);
        t = tabs_open(p, given->admin_given ? given->admin : g_config.default_admin, given->dir ? given->dir : "");
    } else if (g_config.startup_count) {
        t = open_startup_list();
        if (!t) t = tabs_open_default();
    } else {
        t = tabs_open_default();
    }
    g_defer_elevation = defer;
    return id_of(t);
}

u32 open_profile(const char* profile, bool admin, const char* dir) {
    const Profile* p = profile && profile[0] ? profiles_find(&g_profiles, profile) : nullptr;
    if (!p) p = profiles_default(&g_profiles, &g_config);
    const bool defer = g_defer_elevation;
    g_defer_elevation = true;
    Tab* t = tabs_open(p, admin, dir ? dir : "");
    g_defer_elevation = defer;
    return id_of(t);
}

// The program's file name without its extension: the fallback title of a command tab ("claude", "git").
static void program_name(const char* cmdline, char* out, u32 cap) {
    const char* s = cmdline;
    const char end = *s == '"' ? '"' : ' ';
    if (*s == '"') ++s;
    const char* e = s;
    while (*e && *e != end) ++e;
    const char* base = s;
    for (const char* c = s; c < e; ++c)
        if (*c == '\\' || *c == '/') base = c + 1;
    const char* dot = e;
    for (const char* c = base; c < e; ++c)
        if (*c == '.') dot = c;
    snprintf(out, cap, "%.*s", (int)(dot - base), base);
}

u32 open_command(const Command* c) {
    if (!c || !c->cmdline || !c->cmdline[0]) return 0;
    char name[CFG_NAME_MAX];
    if (c->name && c->name[0]) str_copy(name, sizeof(name), c->name);
    else program_name(c->cmdline, name, sizeof(name));
    return id_of(tabs_open_command(c->title, name, c->cmdline, c->env, c->dir, c->close_on_exit));
}

void activate_tab(u32 tab) {
    if (Tab* t = tabs_find(tab)) {
        tabs_activate(t);
        app_wake();
    }
}

void close_tab(u32 tab) {
    if (Tab* t = tabs_find(tab)) tabs_close(t);
}

u32 tab_count() { return tabs_count(); }
u32 active_tab() { return id_of(tabs_active()); }

bool active_title(char* out, u32 cap) {
    if (cap) out[0] = 0;
    Tab* t = tabs_active();
    if (!t) return false;
    tab_title(t, out, cap);
    return true;
}

void open_settings() { settings_ui_open(SETTINGS_GENERAL); }
void zoom_font(int steps) { app_zoom(steps); }

// ---- scripting -----------------------------------------------------------------------------------------

bool send_input(u32 tab, const char* text, u32 len) {
    Tab* t = tabs_find(tab);
    if (!t || t->admin || !tab_is_live(t) || !text) return false;
    return pty_write(t->pty, text, len);
}

bool tab_has_output(u32 tab) {
    const Tab* t = tabs_find(tab);
    return t && t->had_output.load();
}

void select_all(u32 tab) {
    if (Tab* t = tabs_find(tab)) {
        term_view_select_all(t);
        app_wake();
    }
}

void select_cells(u32 tab, u32 row0, u32 col0, u32 row1, u32 col1) {
    Tab* t = tabs_find(tab);
    if (!t) return;
    AcquireSRWLockShared(&t->lock);
    const u64 top = term_first_abs(&t->term) + term_line_count(&t->term) - t->term.rows;
    ReleaseSRWLockShared(&t->lock);
    t->view.sel_a = { top + row0, col0 };
    t->view.sel_b = { top + row1, col1 };
    t->view.sel_block = false;
    t->view.has_sel = true;
    app_wake();
}

}  // namespace sane
