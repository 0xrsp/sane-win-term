// Tab table and lifecycle: one Term + one Pty per tab (DESIGN.md §8).
//
// Locking: the pty reader thread feeds the Term under tab->lock; the UI thread takes it for everything that touches
// the Term or reads tab->pty from a callback's point of view. pty_close is NEVER called with the lock held (the reader
// may be waiting for it inside on_output → deadlock). Close order: pty_close, term_free, free.
// tab->meta_lock guards the title / cwd snapshot; it is taken inside tab->lock (reader) or alone (UI), never the
// other way round.
#include "ui/tabs.h"
#include "ui/host.h"
#include "core/pathcheck.h"
#include "core/str.h"
#include "core/textclean.h"
#include "core/timer.h"
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace sane {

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

// Copies a changed title / cwd into the tab's snapshot (caller holds t->lock exclusively). Titles are cleaned here,
// once, instead of every frame.
static void sync_meta(Tab* t) {
    Term* term = &t->term;
    if (!term->title_changed && !term->cwd_changed) return;
    char title[TERM_TITLE_MAX];
    if (term->title_changed) text_clean(title, sizeof(title), term->title);
    AcquireSRWLockExclusive(&t->meta_lock);
    if (term->title_changed) str_copy(t->shell_title, sizeof(t->shell_title), title);
    if (term->cwd_changed) str_copy(t->shell_cwd, sizeof(t->shell_cwd), term->cwd);
    ReleaseSRWLockExclusive(&t->meta_lock);
    term->title_changed = false;
    term->cwd_changed = false;
}

// Output is fed in slices (term_feed keeps its parser state across calls), and the lock is released for a moment
// whenever it has been held for a few ms, so a hostile or huge stream on a big grid (each scroll / clear costs
// rows x cols) can't keep the UI thread from drawing (security review TERM-4).
static void on_output(void* user, const u8* data, u32 len) {
    Tab* t = (Tab*)user;
    constexpr u32 SLICE = 1024;
    constexpr f64 HOLD_MAX = 0.004;
    AcquireSRWLockExclusive(&t->lock);
    f64 held_since = timer_now();
    for (u32 off = 0; off < len;) {
        const u32 n = len - off < SLICE ? len - off : SLICE;
        term_feed(&t->term, data + off, n);
        off += n;
        if (off < len && timer_now() - held_since > HOLD_MAX) {
            sync_meta(t);
            ReleaseSRWLockExclusive(&t->lock);
            app_wake();
            SwitchToThread();
            AcquireSRWLockExclusive(&t->lock);
            held_since = timer_now();
        }
    }
    sync_meta(t);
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

// The child's working directory: the start dir, unless it's a Linux path (WSL gets it through --cd) or a local folder
// that doesn't exist (null: the child inherits ours). Network paths aren't probed on the UI thread (CFG-9): they're
// passed on and a bad one fails the spawn with its error.
static const char* spawn_cwd(const Tab* t, const Profile* p) {
    const char* d = t->start_dir;
    if (!d[0]) return nullptr;
    if (p && p->kind == PROF_WSL && d[0] == '/' && !path_is_network_form(d)) return nullptr;
    return path_dir_ok_nonblocking(d) ? d : nullptr;
}

// Fresh Term at the current grid size + the child process. On failure the tab is TAB_FAILED.
static void tab_start(Tab* t) {
    t->state.store(TAB_STARTING);
    t->had_output.store(false);
    t->shown_state = TAB_STARTING;
    t->exit_code = 0;
    t->error[0] = 0;
    t->elevation_pending = false;
    AcquireSRWLockExclusive(&t->meta_lock);     // no reader runs now (first start, or after tab_stop)
    t->shell_title[0] = 0;
    t->shell_cwd[0] = 0;
    ReleaseSRWLockExclusive(&t->meta_lock);
    term_view_init(&t->view);
    u32 cols = 0, rows = 0;
    term_view_last_grid(&cols, &rows);
    if (!term_init(&t->term, cols, rows, g_config.scrollback)) {
        fail(t, "out of memory");
        return;
    }
    const Profile* p = t->command ? nullptr : profiles_find(&g_profiles, t->profile_id);
    if (!p && !t->command) {
        char msg[160];
        snprintf(msg, sizeof(msg), "shell profile \"%s\" is not available", t->profile_id);
        fail(t, msg);
        return;
    }
    static char cmd[CFG_CMD_MAX + CFG_PATH_MAX + 64];
    if (p && !profile_command(p, t->start_dir, cmd, sizeof(cmd))) {
        fail(t, "command line too long");
        return;
    }
    PtySpawn spec = {};
    spec.cmdline = p ? cmd : t->command->cmdline;
    spec.cwd = spawn_cwd(t, p);
    spec.env = p ? p->env : t->command->env;
    spec.cols = t->term.cols;
    spec.rows = t->term.rows;
    spec.elevated = t->admin;
    // Never start a UAC prompt nobody clicked for (security review BRK-2): admin tabs from the command line or the
    // start-up list wait for Enter, which restarts them only on real keyboard input (route_key_message).
    if (spec.elevated && g_defer_elevation && !pty_process_elevated()) {
        t->elevation_pending = true;
        fail(t, "administrator tab not started yet");
        return;
    }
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

static void tab_free(Tab* t) {
    free(t->command);
    t->~Tab();
    free(t);
}

// `start_dir` is used as given (already resolved: no %VAR% expansion). Runs `p`, else (p null) `command`, which the
// tab then owns (freed here when the tab can't be created).
static Tab* tab_create(const Profile* p, TabCommand* command, const char* name, bool admin, const char* start_dir) {
    Tab* t = (p || command) && s_tabs.count < TAB_MAX ? (Tab*)malloc(sizeof(Tab)) : nullptr;
    if (!t) {
        free(command);
        return nullptr;
    }
    new (t) Tab();          // value-initialized: zeroed fields, atomics constructed
    t->id = ++s_tabs.next_id;
    if (p) {
        str_copy(t->profile_id, sizeof(t->profile_id), p->id);
        str_copy(t->profile_name, sizeof(t->profile_name), p->name);
    } else {
        t->command = command;
        str_copy(t->profile_name, sizeof(t->profile_name), name);
    }
    t->admin = admin;
    str_copy(t->start_dir, sizeof(t->start_dir), start_dir);
    InitializeSRWLock(&t->lock);
    InitializeSRWLock(&t->meta_lock);
    s_tabs.order[s_tabs.count++] = t;
    s_tabs.active = t;
    tab_start(t);
    app_wake();
    return t;
}

Tab* tabs_open(const Profile* p, bool admin, const char* dir) {
    char resolved[CFG_PATH_MAX];
    if (!config_resolve_dir(dir && *dir ? dir : g_config.default_dir, resolved, sizeof(resolved)))
        tabbar_notify("Start directory too long after expanding %VARIABLES%; using your home folder");
    return tab_create(p, nullptr, nullptr, admin, resolved);
}

Tab* tabs_open_command(const char* title, const char* name, const char* cmdline, const char* env, const char* dir,
                       bool close_on_exit) {
    if (!cmdline || !cmdline[0]) return nullptr;
    char start[CFG_PATH_MAX];
    if (!env) env = "";
    if (!dir) dir = "";
    if (!title) title = "";
    if (!name) name = "";
    if (strlen(cmdline) >= TAB_CMD_MAX || strlen(env) >= TAB_ENV_MAX || strlen(dir) >= sizeof(start) ||
        strlen(title) >= sizeof(Tab::custom_title) || strlen(name) >= sizeof(Tab::profile_name))
        return nullptr;
    // A missing or unusable folder: the user's profile folder (never sane-term's own working directory).
    if (!dir[0] || !path_dir_ok_nonblocking(dir)) config_resolve_dir("", start, sizeof(start));
    else str_copy(start, sizeof(start), dir);
    TabCommand* c = (TabCommand*)calloc(1, sizeof(TabCommand));
    if (!c) return nullptr;
    str_copy(c->cmdline, sizeof(c->cmdline), cmdline);
    str_copy(c->env, sizeof(c->env), env);
    c->close_on_exit = close_on_exit;
    Tab* t = tab_create(nullptr, c, name, false, start);
    if (t) text_clean(t->custom_title, sizeof(t->custom_title), title);
    return t;
}

bool tabs_admin_action_allowed() {
    if (app_last_input_trusted()) return true;
    tabbar_notify("Ignored an admin action that didn't come from your keyboard/mouse");
    return false;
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
    tab_free(t);
    app_wake();
    if (s_tabs.count == 0) app_tabs_empty();
}

void tabs_restart(Tab* t) {
    if (tabs_index_of(t) < 0) return;
    if (t->admin && !tabs_admin_action_allowed()) return;
    tab_stop(t);
    tab_start(t);
    app_wake();
}

Tab* tabs_duplicate(Tab* t) {
    if (tabs_index_of(t) < 0) return nullptr;
    if (t->admin && !tabs_admin_action_allowed()) return nullptr;
    const Profile* p = t->command ? nullptr : profiles_find(&g_profiles, t->profile_id);
    TabCommand* c = t->command ? (TabCommand*)malloc(sizeof(TabCommand)) : nullptr;
    if (!p && !c) return nullptr;
    if (c) memcpy(c, t->command, sizeof(*c));
    char dir[CFG_PATH_MAX];
    tab_current_dir(t, dir, sizeof(dir));
    Tab* d = tab_create(p, c, t->profile_name, t->admin, dir);     // literally: a reported path is never %VAR%-expanded (CFG-10)
    if (d) {
        if (t->command) str_copy(d->custom_title, sizeof(d->custom_title), t->custom_title);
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

// The child runs elevated: an admin tab, or any tab when sane-term itself is elevated.
static bool tab_elevated(const Tab* t) { return t->admin || pty_process_elevated(); }

// The shell's OSC 7 / 9;9 report — untrusted, any output can set it (CFG-1 / TERM-1): only a folder on a local drive
// (probed only then), or for WSL a Linux path (never probed: wsl --cd takes it). Normalized into out.
static bool reported_dir(Tab* t, const Profile* p, char* out, u32 cap) {
    char cwd[TERM_CWD_MAX];
    AcquireSRWLockShared(&t->meta_lock);
    str_copy(cwd, sizeof(cwd), t->shell_cwd);
    ReleaseSRWLockShared(&t->meta_lock);
    if (!cwd[0]) return false;
    if (p && p->kind == PROF_WSL && path_check_posix(cwd, out, cap)) return true;
    if (path_check_local(cwd, out, cap) && path_drive_is_local(out) && path_is_dir(out)) return true;
    out[0] = 0;
    return false;
}

// The child's own current directory (PEB; local tabs only). Output can't change it; it isn't probed.
static bool process_dir(Tab* t, char* out, u32 cap) {
    char raw[CFG_PATH_MAX];
    if (!t->pty || !pty_query_cwd(t->pty, raw, sizeof(raw)) || !raw[0]) return false;
    return path_check_local(raw, out, cap);
}

void tab_current_dir(Tab* t, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    const Profile* p = t->command ? nullptr : profiles_find(&g_profiles, t->profile_id);
    bool found;
    if (tab_elevated(t)) {
        found = process_dir(t, out, cap);       // never the report: it would pick an elevated shell's folder (CFG-2)
    } else if (p && (p->kind == PROF_POWERSHELL || p->kind == PROF_PWSH || p->kind == PROF_WSL)) {
        // PowerShell's location and WSL's Linux cwd aren't the process directory: the report first.
        found = reported_dir(t, p, out, cap) || process_dir(t, out, cap);
    } else {
        found = process_dir(t, out, cap) || reported_dir(t, p, out, cap);
    }
    if (!found) str_copy(out, cap, t->start_dir);
}

// A non-elevated shell can't claim to be elevated in the tab label / window title (TERM-2): drops a leading
// "Administrator:". (Look-alike spellings get through; the Admin pill is the real marker.)
static const char* drop_admin_claim(const char* s) {
    const char* p = s;
    while (*p == ' ') ++p;
    constexpr char CLAIM[] = "Administrator:";
    if (_strnicmp(p, CLAIM, sizeof(CLAIM) - 1) != 0) return s;
    p += sizeof(CLAIM) - 1;
    while (*p == ' ') ++p;
    return p;
}

void tab_title(Tab* t, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    if (t->custom_title[0] && text_clean(out, cap, t->custom_title)) return;
    char title[TERM_TITLE_MAX];
    AcquireSRWLockShared(&t->meta_lock);
    str_copy(title, sizeof(title), t->shell_title);
    ReleaseSRWLockShared(&t->meta_lock);
    text_clean(out, cap, tab_elevated(t) ? title : drop_admin_claim(title));
    if (!out[0]) text_clean(out, cap, t->profile_name);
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
    if (t->elevation_pending) {
        term_note(t, "\x1b[0m\x1b[2m[Administrator tab \xE2\x80\x94 press Enter to start it (UAC prompt), Esc to close]\x1b[0m");
        return;
    }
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
            const u8 policy = t->command ? (t->command->close_on_exit ? (u8)CLOSE_ALWAYS : (u8)CLOSE_NEVER) : g_config.close_on_exit;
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
        tab_free(t);
    }
    s_tabs.active = nullptr;
}

}  // namespace sane
