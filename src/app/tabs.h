#pragma once
// Tabs: one Term + one Pty each (DESIGN.md §8). Owner: agent D (app shell); term_view (agent E) reads Tab.
//
// Threading: the pty reader thread takes `lock` exclusively to feed `term`; the UI thread takes it to draw, resize
// and select. `state`, `exit_code`, `error` are written by the pty exit callback (exit_code / error before state).
// A Tab is heap-allocated and stays valid until tabs_close (which calls pty_close first).
#include "app/term_view.h"
#include "config/config.h"
#include "pty/pty.h"
#include "shell/profiles.h"
#include "term/term.h"
#include <atomic>
#include <windows.h>

constexpr u32 TAB_MAX = 64;

enum TabState : u32 { TAB_STARTING, TAB_RUNNING, TAB_EXITED, TAB_FAILED };

struct Tab {
    u32 id;                             // unique per run (ImGui ids, tab bar)
    char profile_id[CFG_ID_MAX];
    char profile_name[CFG_NAME_MAX];
    char start_dir[CFG_PATH_MAX];       // UTF-8, resolved
    bool admin;
    char custom_title[128];             // Rename; empty = automatic (term title, else profile name)

    SRWLOCK lock;                       // guards term
    Term term;
    Pty* pty;

    std::atomic<u32> state;             // TabState
    u32 exit_code;
    char error[256];                    // UTF-8, TAB_FAILED

    TermView view;                      // UI thread only (term_view.h)

    // Added by agent D (UI thread only):
    u32 shown_state;                    // last state tabs_poll acted on (exit / failure message written once)
    std::atomic<bool> had_output;       // the child has written something (set by the reader thread)
};

u32 tabs_count();
Tab* tabs_at(u32 index);                // in tab bar order
Tab* tabs_active();                     // null when there are no tabs
void tabs_activate(Tab* t);

// Opens a tab (activated) running `p` (admin or not) in `dir` (UTF-8; empty = config default dir). On a synchronous
// spawn failure the tab still opens in TAB_FAILED state showing the error. Returns null only when TAB_MAX is reached.
Tab* tabs_open(const Profile* p, bool admin, const char* dir);
// Opens the configured default (default profile, default admin, default dir).
Tab* tabs_open_default();
void tabs_close(Tab* t);
void tabs_restart(Tab* t);              // same profile / admin / dir, fresh Term
Tab* tabs_duplicate(Tab* t);            // same profile / admin, in the tab's current directory
void tabs_move(Tab* t, i32 new_index);  // tab bar reorder

// Current directory of the tab's shell: OSC 7 / 9;9 report, else pty_query_cwd, else its start dir. UTF-8.
void tab_current_dir(Tab* t, char* out, u32 cap);
// Title shown on the tab: custom title, else the shell's title (OSC), else the profile name.
void tab_title(Tab* t, char* out, u32 cap);

// UI thread, once per frame before drawing: handles exited tabs (close-on-exit policy), title changes.
void tabs_poll();
void tabs_close_all();

// Added by agent D:
i32 tabs_index_of(const Tab* t);        // position in the tab bar, -1 when not a tab
Tab* tabs_find(u32 id);                 // by Tab.id; null when closed
// The tab's child can take input (has a pty and hasn't exited / failed).
bool tab_is_live(const Tab* t);

// Tab bar UI (tabbar.cpp), drawn by main_gui inside its full-window ImGui window. Added by agent D.
void tabbar_draw();                 // the title row: tabs + "+" (new-tab dropdown) / "⚙" / caption buttons + tab
                                    // context menu / rename popups
void tabbar_draw_overlays();        // transient notices (e.g. "Bookmarked …"), bottom right
void tabbar_open_newtab_menu();     // opens the "+" dropdown (dev flag --open menu)
void tabbar_open_context_menu();    // opens the active tab's context menu (dev flag --open tabmenu)
void tabbar_open_rename();          // opens the active tab's rename popup (dev flag --open rename)
void tabbar_notify(const char* text);
