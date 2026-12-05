#pragma once
// User settings in one ini file (DESIGN.md §7). Parsing / writing are pure functions over text; load / save do the
// file I/O (atomic save). Owner: agent C (config).
#include "zc/types.h"
#include "zc/vec.h"

namespace sane {

constexpr u32 BOOKMARK_MAX = 64;
constexpr u32 CUSTOM_PROFILE_MAX = 32;
constexpr u32 CFG_NAME_MAX = 64;
constexpr u32 CFG_PATH_MAX = 1024;
constexpr u32 CFG_CMD_MAX = 1024;
constexpr u32 CFG_ENV_MAX = 512;
constexpr u32 CFG_ID_MAX = 80;          // profile ids: "cmd", "custom:<name>"
constexpr u32 STARTUP_TAB_MAX = 16;

struct Bookmark {
    char name[CFG_NAME_MAX];            // shown in menus; empty = the path's last component
    char path[CFG_PATH_MAX];            // UTF-8; may contain %VARS%
};

struct CustomProfile {
    char name[CFG_NAME_MAX];
    char cmdline[CFG_CMD_MAX];          // may contain %VARS%
    char env[CFG_ENV_MAX];              // "NAME=value" lines separated by '\n' (ini: ';'-separated on one line)
};

// One tab opened at start-up ([StartupTab] sections).
struct StartupTab {
    char profile[CFG_ID_MAX];           // profile id; unknown → the default profile
    bool admin;
    char dir[CFG_PATH_MAX];             // UTF-8, may contain %VARS%; empty = the default directory
};

enum CloseOnExit : u8 { CLOSE_ALWAYS, CLOSE_CLEAN, CLOSE_NEVER };

struct Config {
    // Default tab: start-up (when startup_count == 0) and Ctrl+Shift+T
    char default_profile[CFG_ID_MAX];   // profile id (shell/profiles.h); unknown → first available
    bool default_admin;
    char default_dir[CFG_PATH_MAX];     // empty = %USERPROFILE%

    StartupTab startup_tabs[STARTUP_TAB_MAX];
    u32 startup_count;                  // 0 = one default tab

    Bookmark bookmarks[BOOKMARK_MAX];
    u32 bookmark_count;
    CustomProfile customs[CUSTOM_PROFILE_MAX];
    u32 custom_count;

    // Look / behavior
    f32 font_size;                      // points at 96 DPI, [6, 72]
    f32 ui_scale;                       // interface zoom (title row, menus, settings), [0.75, 2]; not the terminal text
    char scheme[32];                    // terminal color scheme id (app/schemes.h)
    char theme[32];                     // UI theme id (app/theme.h): "system", "dark", "light"
    u32 scrollback;                     // lines, [0, 100000]
    bool copy_on_select;
    bool warn_paste;                    // confirm multi-line / large pastes (ini WarnPaste, default on)
    u8 close_on_exit;                   // CloseOnExit

    // Updates (standalone sane-term.exe only)
    bool check_for_updates;             // check GitHub releases on startup (ini CheckForUpdates, default on)
    char skip_update_tag[64];           // release tag the user chose to skip (ini SkipUpdateTag)

    // Main window placement (workspace coordinates)
    bool has_placement;
    i32 win_x, win_y, win_w, win_h;
    bool maximized;
};

void config_defaults(Config* c);
// Ini text → config, starting from the current contents of *c (call config_defaults first). Never fails: unknown
// sections / keys are ignored, invalid values keep the old value, lists stop at their maximum.
void config_parse(Config* c, const char* text, u64 len);
// Config → ini text (appended to *out, NUL-terminated). Returns false when out of memory.
bool config_write(const Config* c, Vec<char>* out);

// The file: sane-term.ini next to the exe when that file exists there and passes config_portable_ini_ok (portable),
// else %APPDATA%\sane-term\sane-term.ini. An ignored portable ini leaves a config_portable_note.
void config_default_path(wchar_t* out, u32 cap);
// Whether a portable ini can be trusted: no Mark of the Web (no Zone.Identifier stream, or ZoneId <= 1), owned (it
// and its folder) by the current user / Administrators / SYSTEM / TrustedInstaller, and neither the file nor the
// folder writable by Everyone / Authenticated Users / Users / INTERACTIVE / Guests / Anonymous. On false `why`
// (UTF-8) says which check failed.
bool config_portable_ini_ok(const wchar_t* path, char* why, u32 cap);
// Defaults + the file's contents. Returns false when the file is missing / unreadable (c then holds defaults). A file
// that exists but can't be read or isn't an ini (too big, read error, binary / UTF-16) is moved aside to
// "<path>.bad-<yyyymmdd-hhmmss>" so saving the defaults never overwrites it; when even that fails, config_save
// refuses that path for the rest of the run. Either way a config_portable_note explains it.
bool config_load(Config* c, const wchar_t* path);
// Writes the file atomically (a new uniquely named temp file next to it, then MoveFileExW), creating the folder.
// Returns false on failure.
bool config_save(const Config* c, const wchar_t* path);
// What the user should be told about where the settings come from (a portable ini that was ignored, a config that
// was moved aside), UTF-8, one sentence per line; null when there's nothing to say.
const char* config_portable_note();

// Helpers for the UI.
bool config_add_bookmark(Config* c, const char* name, const char* path);    // false when full / duplicate path
void config_remove_bookmark(Config* c, u32 index);
void config_move_bookmark(Config* c, u32 index, i32 delta);                 // reorder by ±n, clamped
bool config_add_startup_tab(Config* c, const char* profile, bool admin, const char* dir);  // false when full / no profile
void config_remove_startup_tab(Config* c, u32 index);
void config_move_startup_tab(Config* c, u32 index, i32 delta);              // reorder by ±n, clamped
// The bookmark's display name: its name, else the last path component.
const char* bookmark_label(const Bookmark* b, char* buf, u32 cap);
// default_dir with %VARS% expanded, or %USERPROFILE% when empty. UTF-8. Returns false with out = "" when the
// expansion doesn't fit (never the unexpanded or a truncated path).
bool config_resolve_dir(const char* dir, char* out, u32 cap);

}  // namespace sane
