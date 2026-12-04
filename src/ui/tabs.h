#pragma once
// Tabs: one Term + one Pty each (DESIGN.md §8). term_view reads Tab.
//
// Threading: the pty reader thread takes `lock` exclusively to feed `term`; the UI thread takes it to draw, resize
// and select. `state`, `exit_code`, `error` are written by the pty exit callback (exit_code / error before state).
// A Tab is heap-allocated and stays valid until tabs_close (which calls pty_close first).
#include "ui/term_view.h"
#include "config/config.h"
#include "pty/pty.h"
#include "shell/profiles.h"
#include "term/term.h"
#include "imgui.h"
#include <atomic>
#include <windows.h>

namespace sane {

constexpr u32 TAB_MAX = 64;
constexpr u32 TAB_CMD_MAX = 4096;       // ad-hoc command tabs (tabs_open_command): command line / environment
constexpr u32 TAB_ENV_MAX = 4096;

enum TabState : u32 { TAB_STARTING, TAB_RUNNING, TAB_EXITED, TAB_FAILED };

// An ad-hoc command instead of a profile (sane_term.h: open_command): never elevated.
struct TabCommand {
    char cmdline[TAB_CMD_MAX];          // UTF-8, used as is
    char env[TAB_ENV_MAX];              // extra environment, "NAME=value\n" lines
    bool close_on_exit;                 // close when the process ends (any code), else the exit note
};

struct Tab {
    u32 id;                             // unique per run (ImGui ids, tab bar)
    char profile_id[CFG_ID_MAX];        // "" for command tabs
    char profile_name[CFG_NAME_MAX];    // command tabs: the program's name (fallback title)
    char start_dir[CFG_PATH_MAX];       // UTF-8, resolved
    bool admin;
    char custom_title[128];             // Rename; empty = automatic (term title, else profile name)
    TabCommand* command;                // command tab (owned), else null: profile_id says what runs

    SRWLOCK lock;                       // guards term
    Term term;
    Pty* pty;

    std::atomic<u32> state;             // TabState
    u32 exit_code;
    char error[256];                    // UTF-8, TAB_FAILED
    bool elevation_pending;             // admin tab opened at start-up: waits for Enter (UAC) instead of elevating

    TermView view;                      // UI thread only (term_view.h)

    // Added by agent D (UI thread only):
    u32 shown_state;                    // last state tabs_poll acted on (exit / failure message written once)
    std::atomic<bool> had_output;       // the child has written something (set by the reader thread)

    // The shell's title / cwd (OSC), copied by the reader thread when the Term reports a change. meta_lock is only
    // ever held for that copy, so reading titles never waits for a busy tab's `lock` (security review TERM-4).
    SRWLOCK meta_lock;
    char shell_title[TERM_TITLE_MAX];   // text_clean'ed (no controls / bidi)
    char shell_cwd[TERM_CWD_MAX];       // as reported: untrusted, tab_current_dir validates it
};

u32 tabs_count();
Tab* tabs_at(u32 index);                // in tab bar order
Tab* tabs_active();                     // null when there are no tabs
void tabs_activate(Tab* t);

// Opens a tab (activated) running `p` (admin or not) in `dir` (UTF-8, %VARS% expanded; empty = config default dir).
// On a synchronous spawn failure the tab still opens in TAB_FAILED state showing the error. Returns null only when
// TAB_MAX is reached. Not gated: UI actions that open admin tabs check tabs_admin_action_allowed first.
Tab* tabs_open(const Profile* p, bool admin, const char* dir);
// Opens the configured default (default profile, default admin, default dir).
Tab* tabs_open_default();
// Opens (activated) a tab running a command line instead of a profile, in `dir` (taken literally; empty / missing =
// the user's profile folder). `title`: fixed tab title (renaming still works); empty = the shell's title, else
// `name`. Returns null when TAB_MAX is reached or a string doesn't fit.
Tab* tabs_open_command(const char* title, const char* name, const char* cmdline, const char* env, const char* dir,
                       bool close_on_exit);
void tabs_close(Tab* t);
// Same profile / admin / dir, fresh Term. Admin tabs: refused unless tabs_admin_action_allowed().
void tabs_restart(Tab* t);
// Same profile / admin, in tab_current_dir (taken literally, no %VAR% expansion). Admin tabs: refused unless
// tabs_admin_action_allowed().
Tab* tabs_duplicate(Tab* t);
void tabs_move(Tab* t, i32 new_index);  // tab bar reorder

// UI actions that start or act on elevated tabs need real keyboard / mouse input (app_last_input_trusted; security
// review GUI-1 / BRK-1): true when allowed, else shows a toast and returns false.
bool tabs_admin_action_allowed();

// Current directory of the tab's shell (UTF-8), never a network path:
// - elevated tabs (admin, or sane-term elevated): the process directory (PEB, local tabs), else the start dir —
//   never the shell's OSC report, which any output can set (CFG-2);
// - PowerShell / WSL: the OSC 7 / 9;9 report (a local-drive folder; for WSL also a Linux path), else the process
//   directory, else the start dir;
// - other shells: the process directory, else the OSC report, else the start dir.
void tab_current_dir(Tab* t, char* out, u32 cap);
// Title shown on the tab and in the window title: custom title, else the shell's title (OSC), else the profile name.
// Without controls / bidi / format characters; a non-elevated tab's leading "Administrator:" is dropped. Doesn't
// take the tab's Term lock.
void tab_title(Tab* t, char* out, u32 cap);

// UI thread, once per frame before drawing: handles exited tabs (close-on-exit policy), title changes.
void tabs_poll();
void tabs_close_all();

// Added by agent D:
i32 tabs_index_of(const Tab* t);        // position in the tab bar, -1 when not a tab
Tab* tabs_find(u32 id);                 // by Tab.id; null when closed
// The tab's child can take input (has a pty and hasn't exited / failed).
bool tab_is_live(const Tab* t);

// The tab strip as the window's title row (sane-term.exe, app/titlebar.cpp): the row height, the width the caption
// buttons take at the right end, every clickable rect (the window's hit test: the rest of the row drags the
// window) and the caption buttons' drawing.
struct TitleRow {
    f32 (*height)();
    f32 (*buttons_width)();
    void (*add_item)(ImVec2 min, ImVec2 max);
    void (*draw)(ImDrawList* dl);
};

// Tab bar UI (tabbar.cpp), drawn at the cursor of the current ImGui window, across its content width.
// `row`: the strip is the window's title row (null: a plain strip at the top of a panel, embedded hosts).
void tabbar_draw(const TitleRow* row);  // tabs + "+" (new-tab dropdown) / "⚙" (+ caption buttons) + tab context
                                        // menu / rename popups; leaves the cursor below the strip
void tabbar_draw_overlays();        // transient notices (e.g. "Bookmarked …"), bottom right
void tabbar_open_newtab_menu();     // opens the "+" dropdown (dev flag --open menu)
void tabbar_open_context_menu();    // opens the active tab's context menu (dev flag --open tabmenu)
void tabbar_open_rename();          // opens the active tab's rename popup (dev flag --open rename)
void tabbar_notify(const char* text, f64 seconds = 2.5);

}  // namespace sane
