// Tab table and lifecycle: one Term + one Pty per tab (DESIGN.md §8).
//
// Locking: the pty reader thread feeds the Term under tab->lock; the UI thread takes it for everything that touches
// the Term or reads tab->pty from a callback's point of view. pty_close is NEVER called with the lock held (the reader
// may be waiting for it inside on_output → deadlock). Close order: pty_close, term_free, free.
#include "app/tabs.h"
#include "app/app.h"
#include "core/str.h"
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct TabTable {
    Tab* order[TAB_MAX];        // tab bar order
    u32 count;
    Tab* active;
    u32 next_id;
};
}  // namespace

static TabTable s_tabs;

u32 tabs_count() { return s_tabs.count; }
Tab* tabs_at(u32 index) { return index < s_tabs.count ? s_tabs.order[index] : nullptr; }
Tab* tabs_active() { return s_tabs.active; }

i32 tabs_index_of(const Tab* t) {
    for (u32 i = 0; i < s_tabs.count; ++i)
        if (s_tabs.order[i] == t) return (i32)i;
    return -1;
}

Tab* tabs_find(u32 id) {
    for (u32 i = 0; i < s_tabs.count; ++i)
        if (s_tabs.order[i]->id == id) return s_tabs.order[i];
    return nullptr;
}

void tabs_activate(Tab* t) {
    if (t && tabs_index_of(t) >= 0) s_tabs.active = t;
}

bool tab_is_live(const Tab* t) {
    const u32 st = t->state.load();
    return t->pty && (st == TAB_STARTING || st == TAB_RUNNING);
}

// ---- pty callbacks (reader / exit threads) -------------------------------------------------------------

// Sends the Term's queued replies (DSR / DA answers) to the pty, outside the lock. Any thread. Replies stay queued
// while the pty isn't assigned yet (the first output can arrive before pty_spawn returns); tabs_poll sends them then.
static void flush_replies(Tab* t) {
    u8 buf[512];
    for (;;) {
        AcquireSRWLockExclusive(&t->lock);
        Pty* p = t->pty;
        const u32 n = p ? term_take_reply(&t->term, buf, sizeof(buf)) : 0;
        ReleaseSRWLockExclusive(&t->lock);
        if (!n) return;
        pty_write(p, buf, n);
    }
}

static void on_output(void* user, const u8* data, u32 len) {
    Tab* t = (Tab*)user;
    AcquireSRWLockExclusive(&t->lock);
    term_feed(&t->term, data, len);
    ReleaseSRWLockExclusive(&t->lock);
    t->had_output.store(true);
    flush_replies(t);
    app_wake();
}

static void on_exit(void* user, u32 exit_code, const char* error) {
    Tab* t = (Tab*)user;
    t->exit_code = exit_code;
    if (error) str_copy(t->error, sizeof(t->error), error);
    t->state.store(error ? TAB_FAILED : TAB_EXITED);
    app_wake();
}

// ---- lifecycle -----------------------------------------------------------------------------------------

static void fail(Tab* t, const char* error) {
    str_copy(t->error, sizeof(t->error), error && *error ? error : "unknown error");
    t->exit_code = 0xFFFFFFFFu;
    t->state.store(TAB_FAILED);
}

// Fresh Term at the current grid size + the child process. On failure the tab is TAB_FAILED.
static void tab_start(Tab* t) {
    t->state.store(TAB_STARTING);
    t->had_output.store(false);
    t->shown_state = TAB_STARTING;
    t->exit_code = 0;
    t->error[0] = 0;
    term_view_init(&t->view);
    u32 cols = 0, rows = 0;
    term_view_last_grid(&cols, &rows);
    if (!term_init(&t->term, cols, rows, g_config.scrollback)) {
        fail(t, "out of memory");
        return;
    }
    const Profile* p = profiles_find(&g_profiles, t->profile_id);
    if (!p) {
        char msg[160];
        snprintf(msg, sizeof(msg), "shell profile \"%s\" is not available", t->profile_id);
        fail(t, msg);
        return;
    }
    static char cmd[CFG_CMD_MAX + CFG_PATH_MAX + 64];
    if (!profile_command(p, t->start_dir, cmd, sizeof(cmd))) {
        fail(t, "command line too long");
        return;
    }
    PtySpawn spec = {};
    spec.cmdline = cmd;
    spec.cwd = path_is_dir(t->start_dir) ? t->start_dir : nullptr;    // e.g. a WSL path: the shell gets it via --cd
    spec.env = p->env;
    spec.cols = t->term.cols;
    spec.rows = t->term.rows;
    spec.elevated = t->admin;
    char err[256] = {};
    Pty* pty = pty_spawn(&spec, on_output, on_exit, t, err, sizeof(err));
    if (!pty) {
        fail(t, err);
        return;
    }
    AcquireSRWLockExclusive(&t->lock);
    t->pty = pty;
    ReleaseSRWLockExclusive(&t->lock);
    // Input is accepted from now on (pty buffers it for a pending elevated spawn). Unless the child already ended.
    u32 starting = TAB_STARTING;
    t->state.compare_exchange_strong(starting, TAB_RUNNING);
}

// Ends the child and frees the Term (the Tab itself stays). Never under the lock.
static void tab_stop(Tab* t) {
    if (t->pty) {
        pty_close(t->pty);      // joins the callbacks
        t->pty = nullptr;
    }
    term_free(&t->term);
    memset(&t->term, 0, sizeof(t->term));
}

Tab* tabs_open(const Profile* p, bool admin, const char* dir) {
    if (!p || s_tabs.count >= TAB_MAX) return nullptr;
    Tab* t = (Tab*)malloc(sizeof(Tab));
    if (!t) return nullptr;
    new (t) Tab();          // value-initialized: zeroed fields, atomics constructed
    t->id = ++s_tabs.next_id;
    str_copy(t->profile_id, sizeof(t->profile_id), p->id);
    str_copy(t->profile_name, sizeof(t->profile_name), p->name);
    t->admin = admin;
    config_resolve_dir(dir && *dir ? dir : g_config.default_dir, t->start_dir, sizeof(t->start_dir));
    InitializeSRWLock(&t->lock);
    s_tabs.order[s_tabs.count++] = t;
    s_tabs.active = t;
    tab_start(t);
    app_wake();
    return t;
}

Tab* tabs_open_default() {
    return tabs_open(profiles_default(&g_profiles, &g_config), g_config.default_admin, g_config.default_dir);
}

void tabs_close(Tab* t) {
    const i32 idx = tabs_index_of(t);
    if (idx < 0) return;
    for (u32 i = (u32)idx; i + 1 < s_tabs.count; ++i) s_tabs.order[i] = s_tabs.order[i + 1];
    --s_tabs.count;
    if (s_tabs.active == t) {
        // The neighbor to the right takes its place, else the one to the left.
        const u32 next = (u32)idx < s_tabs.count ? (u32)idx : s_tabs.count - 1;
        s_tabs.active = s_tabs.count ? s_tabs.order[next] : nullptr;
    }
    tab_stop(t);
    t->~Tab();
    free(t);
    app_wake();
    if (s_tabs.count == 0) app_quit();
}

void tabs_restart(Tab* t) {
    if (tabs_index_of(t) < 0) return;
    tab_stop(t);
    tab_start(t);
    app_wake();
}

Tab* tabs_duplicate(Tab* t) {
    if (tabs_index_of(t) < 0) return nullptr;
    const Profile* p = profiles_find(&g_profiles, t->profile_id);
    if (!p) return nullptr;
    char dir[CFG_PATH_MAX];
    tab_current_dir(t, dir, sizeof(dir));
    Tab* d = tabs_open(p, t->admin, dir);
    if (d) {
        // Right after its source instead of at the end.
        tabs_move(d, tabs_index_of(t) + 1);
    }
    return d;
}

void tabs_move(Tab* t, i32 new_index) {
    const i32 from = tabs_index_of(t);
    if (from < 0) return;
    if (new_index < 0) new_index = 0;
    if (new_index >= (i32)s_tabs.count) new_index = (i32)s_tabs.count - 1;
    if (new_index == from) return;
    if (new_index > from)
        for (i32 i = from; i < new_index; ++i) s_tabs.order[i] = s_tabs.order[i + 1];
    else
        for (i32 i = from; i > new_index; --i) s_tabs.order[i] = s_tabs.order[i - 1];
    s_tabs.order[new_index] = t;
}

void tab_current_dir(Tab* t, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    char cwd[TERM_CWD_MAX] = {};
    AcquireSRWLockShared(&t->lock);
    if (t->term.cols) str_copy(cwd, sizeof(cwd), t->term.cwd);
    ReleaseSRWLockShared(&t->lock);
    // A reported cwd must be a real folder, except Linux paths of WSL tabs (wsl --cd takes those).
    const Profile* p = profiles_find(&g_profiles, t->profile_id);
    const bool wsl_path = p && p->kind == PROF_WSL && cwd[0] == '/';
    if (cwd[0] && (wsl_path || path_is_dir(cwd))) {
        str_copy(out, cap, cwd);
        return;
    }
    if (t->pty && pty_query_cwd(t->pty, out, cap) && out[0]) return;
    str_copy(out, cap, t->start_dir);
}

// Copies `s` without control characters (OSC titles come from the child process).
static void copy_printable(char* out, u32 cap, const char* s) {
    u32 n = 0;
    for (; *s && n + 1 < cap; ++s)
        if ((u8)*s >= 0x20 && *s != 0x7F) out[n++] = *s;
    if (*s) {   // truncated: don't end inside a UTF-8 sequence
        u32 lead = n;
        while (lead && ((u8)out[lead - 1] & 0xC0) == 0x80) --lead;
        if (lead) {
            const u8 b = (u8)out[lead - 1];
            const u32 need = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
            if (n - (lead - 1) < need) n = lead - 1;
        }
    }
    out[n] = 0;
}

void tab_title(Tab* t, char* out, u32 cap) {
    if (!cap) return;
    if (t->custom_title[0]) {
        copy_printable(out, cap, t->custom_title);
        return;
    }
    char title[TERM_TITLE_MAX] = {};
    AcquireSRWLockShared(&t->lock);
    if (t->term.cols) str_copy(title, sizeof(title), t->term.title);
    ReleaseSRWLockShared(&t->lock);
    copy_printable(out, cap, title);
    if (!out[0]) str_copy(out, cap, t->profile_name);
}

// ---- per-frame -----------------------------------------------------------------------------------------

// Feeds an app message into the tab's Term (UI thread; the reader has finished or never ran).
static void term_note(Tab* t, const char* text) {
    AcquireSRWLockExclusive(&t->lock);
    if (t->term.cols) term_feed(&t->term, (const u8*)text, strlen(text));
    ReleaseSRWLockExclusive(&t->lock);
}

static void show_exit(Tab* t) {
    char code[24];
    if (t->exit_code >= 0x80000000u) snprintf(code, sizeof(code), "0x%08X", t->exit_code);
    else snprintf(code, sizeof(code), "%u", t->exit_code);
    char msg[160];
    snprintf(msg, sizeof(msg), "\x1b[0m\r\n\x1b[2m[process exited with code %s \xE2\x80\x94 Enter: restart, Esc: close]\x1b[0m", code);
    term_note(t, msg);
}

static void show_failure(Tab* t) {
    char err[sizeof(t->error)];
    str_copy(err, sizeof(err), t->error);
    for (char* c = err; *c; ++c)
        if ((u8)*c < 0x20 || *c == 0x7F) *c = ' ';      // never let an error string carry escape sequences
    char msg[sizeof(err) + 160];
    snprintf(msg, sizeof(msg), "\x1b[0m\r\n\x1b[31m[failed to start: %s]\x1b[0m\r\n\x1b[2m[Enter: retry, Esc: close]\x1b[0m", err);
    term_note(t, msg);
}

void tabs_poll() {
    for (u32 i = s_tabs.count; i-- > 0;) {
        Tab* t = s_tabs.order[i];
        const u32 st = t->state.load();
        if (st == TAB_STARTING || st == TAB_RUNNING) {
            if (t->pty) flush_replies(t);       // replies queued before the pty was assigned
            t->shown_state = st;
            continue;
        }
        if (t->shown_state == st) continue;
        t->shown_state = st;
        if (st == TAB_FAILED) {
            show_failure(t);
        } else {
            const u8 policy = g_config.close_on_exit;
            if (policy == CLOSE_ALWAYS || (policy == CLOSE_CLEAN && t->exit_code == 0)) {
                tabs_close(t);
                continue;
            }
            show_exit(t);
        }
        app_wake();
    }
}

void tabs_close_all() {
    while (s_tabs.count) {
        Tab* t = s_tabs.order[--s_tabs.count];
        tab_stop(t);
        t->~Tab();
        free(t);
    }
    s_tabs.active = nullptr;
}
