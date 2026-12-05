// Ini text <-> Config (DESIGN.md §7). Pure: no Win32, unit-tested with strings. Lexing and writing are zc/ini.h.
//
// Format: [Section] headers and Key=Value lines; section / key names are case-insensitive; `;` / `#` start a comment
// line, and in a value they start a trailing comment when preceded by whitespace (`DefaultDir=C:\x  ; note`). A value
// in double quotes is taken verbatim up to the last quote (the writer quotes values that would otherwise be cut or
// trimmed). Command and Env values are taken verbatim (only trimmed): `;` and `#` are common in command lines.
#include "config/config.h"
#include "zc/ini.h"
#include "zc/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace sane {

namespace {

enum Section : u8 { SEC_NONE, SEC_GENERAL, SEC_BOOKMARK, SEC_PROFILE, SEC_STARTUP };

struct Span {
    const char* p;
    u32 n;
};

struct ParseState {
    Config* c;
    u8 section;
    Bookmark bookmark;          // the [Bookmark] / [Profile] / [StartupTab] being read, appended when the section ends
    CustomProfile profile;
    StartupTab startup;
};

// Our format as a zc/ini.h dialect: trailing comments, verbatim quotes, raw values for Command / Env, lines longer
// than 4096 bytes cut (not skipped), "[name" without ']' ends the section and its keys are ignored, a '\r' at the
// start of a line / key / value kept.
constexpr IniDialect INI_DIALECT = {
    INI_TRAILING_COMMENTS | INI_QUOTES_VERBATIM | INI_KEEP_RAW | INI_CUT_LONG_LINES | INI_BAD_HEADER_SKIPS |
        INI_KEEP_LEADING_CR,
    4096,
};
constexpr u32 INI_WRITE_FLAGS = INI_TRAILING_COMMENTS | INI_QUOTES_VERBATIM;

}  // namespace

static bool is_ws(char ch) { return ch == ' ' || ch == '\t'; }

static Span trim(Span s) {
    while (s.n && is_ws(s.p[0])) ++s.p, --s.n;
    while (s.n && (is_ws(s.p[s.n - 1]) || s.p[s.n - 1] == '\r')) --s.n;
    return s;
}

static Span span_of(const char* s) { return Span{ s, (u32)strlen(s) }; }

static bool parse_int(Span v, i64* out) {
    u32 i = 0;
    bool neg = false;
    if (i < v.n && (v.p[i] == '-' || v.p[i] == '+')) neg = v.p[i++] == '-';
    if (i == v.n || v.n - i > 15) return false;
    i64 x = 0;
    for (; i < v.n; ++i) {
        if (v.p[i] < '0' || v.p[i] > '9') return false;
        x = x * 10 + (v.p[i] - '0');
    }
    *out = neg ? -x : x;
    return true;
}

static bool parse_float(Span v, f32* out) {
    char buf[64];
    if (!v.n || v.n >= sizeof(buf)) return false;
    memcpy(buf, v.p, v.n);
    buf[v.n] = 0;
    char* end = nullptr;
    const f64 x = strtod(buf, &end);
    if (end != buf + v.n || !(x > -1e9 && x < 1e9)) return false;     // also rejects NaN / inf
    *out = (f32)x;
    return true;
}

// "x,y,w,h[,maximized]"
static bool parse_window(Span v, Config* c) {
    i64 n[5] = { 0, 0, 0, 0, 0 };
    u32 count = 0, start = 0;
    for (u32 i = 0; i <= v.n; ++i) {
        if (i < v.n && v.p[i] != ',') continue;
        if (count == 5 || !parse_int(trim(Span{ v.p + start, i - start }), &n[count])) return false;
        ++count;
        start = i + 1;
    }
    if (count < 4) return false;
    const i64 lim = 1000000;
    for (u32 i = 0; i < 4; ++i)
        if (n[i] < -lim || n[i] > lim) return false;
    if (n[2] <= 0 || n[3] <= 0) return false;
    c->has_placement = true;
    c->win_x = (i32)n[0];
    c->win_y = (i32)n[1];
    c->win_w = (i32)n[2];
    c->win_h = (i32)n[3];
    c->maximized = n[4] != 0;
    return true;
}

// Env name before '=' (Windows allows more, but this is what distinguishes "A=1;B=2" from "PATH=C:\x;%PATH%").
static bool starts_with_env_name(Span s) {
    u32 i = 0;
    while (i < s.n && is_ws(s.p[i])) ++i;
    const u32 begin = i;
    for (; i < s.n && s.p[i] != '='; ++i) {
        const char ch = s.p[i];
        const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' ||
                        ch == '(' || ch == ')' || ch == '.' || ch == '-';
        if (!ok) return false;
    }
    return i < s.n && i > begin;
}

// "A=1;B=2" → "A=1\nB=2". A ';' splits only when a NAME= follows, so values may contain ';' (PATH lists).
static void parse_env(Span v, char* out, u32 cap) {
    out[0] = 0;
    u32 len = 0, start = 0;
    for (u32 i = 0; i <= v.n; ++i) {
        if (i < v.n && !(v.p[i] == ';' && starts_with_env_name(Span{ v.p + i + 1, v.n - i - 1 }))) continue;
        const Span line = trim(Span{ v.p + start, i - start });
        start = i + 1;
        if (!line.n) continue;
        const u32 need = line.n + (len ? 1 : 0);
        if (len + need + 1 > cap) continue;     // whole lines only
        if (len) out[len++] = '\n';
        memcpy(out + len, line.p, line.n);
        len += line.n;
        out[len] = 0;
    }
}

static void end_section(ParseState* st) {
    Config* c = st->c;
    if (st->section == SEC_BOOKMARK && st->bookmark.path[0] && c->bookmark_count < BOOKMARK_MAX)
        c->bookmarks[c->bookmark_count++] = st->bookmark;
    if (st->section == SEC_PROFILE && st->profile.name[0] && st->profile.cmdline[0] && c->custom_count < CUSTOM_PROFILE_MAX)
        c->customs[c->custom_count++] = st->profile;
    if (st->section == SEC_STARTUP && st->startup.profile[0] && c->startup_count < STARTUP_TAB_MAX)
        c->startup_tabs[c->startup_count++] = st->startup;
    st->section = SEC_NONE;
    memset(&st->bookmark, 0, sizeof(st->bookmark));
    memset(&st->profile, 0, sizeof(st->profile));
    memset(&st->startup, 0, sizeof(st->startup));
}

static void parse_general(Config* c, const char* key, const char* v) {
    bool b;
    i64 n;
    f32 f;
    if (str_ieq(key, "DefaultProfile")) {
        if (*v) str_copy(c->default_profile, sizeof(c->default_profile), v);
    } else if (str_ieq(key, "DefaultAdmin")) {
        if (ini_parse_bool(v, &b)) c->default_admin = b;
    } else if (str_ieq(key, "DefaultDir")) {
        str_copy(c->default_dir, sizeof(c->default_dir), v);
    } else if (str_ieq(key, "Scrollback")) {
        if (parse_int(span_of(v), &n)) c->scrollback = (u32)(n < 0 ? 0 : n > 100000 ? 100000 : n);
    } else if (str_ieq(key, "FontSize")) {
        if (parse_float(span_of(v), &f)) c->font_size = f < 6.0f ? 6.0f : f > 72.0f ? 72.0f : f;
    } else if (str_ieq(key, "UiScale")) {
        // Whole percent (the file holds two decimals), clamped to 75 %..200 %.
        if (parse_float(span_of(v), &f)) c->ui_scale = f < 0.75f ? 0.75f : f > 2.0f ? 2.0f : (f32)((i64)(f * 100.0f + 0.5f) / 100.0);
    } else if (str_ieq(key, "Scheme")) {
        if (*v) str_copy(c->scheme, sizeof(c->scheme), v);
    } else if (str_ieq(key, "Theme")) {
        if (*v) str_copy(c->theme, sizeof(c->theme), v);
    } else if (str_ieq(key, "CopyOnSelect")) {
        if (ini_parse_bool(v, &b)) c->copy_on_select = b;
    } else if (str_ieq(key, "WarnPaste")) {
        if (ini_parse_bool(v, &b)) c->warn_paste = b;
    } else if (str_ieq(key, "CloseOnExit")) {
        if (str_ieq(v, "always")) c->close_on_exit = CLOSE_ALWAYS;
        else if (str_ieq(v, "clean")) c->close_on_exit = CLOSE_CLEAN;
        else if (str_ieq(v, "never")) c->close_on_exit = CLOSE_NEVER;
    } else if (str_ieq(key, "CheckForUpdates")) {
        if (ini_parse_bool(v, &b)) c->check_for_updates = b;
    } else if (str_ieq(key, "SkipUpdateTag")) {
        str_copy(c->skip_update_tag, sizeof(c->skip_update_tag), v);
    } else if (str_ieq(key, "Window")) {
        parse_window(span_of(v), c);
    }
}

static void parse_entry(ParseState* st, const IniDoc* d, u32 e) {
    const char* key = ini_key(d, e);
    const char* v = ini_value(d, e);
    switch (st->section) {
    case SEC_GENERAL: parse_general(st->c, key, v); break;
    case SEC_BOOKMARK:
        if (str_ieq(key, "Name")) str_copy(st->bookmark.name, sizeof(st->bookmark.name), v);
        else if (str_ieq(key, "Path")) str_copy(st->bookmark.path, sizeof(st->bookmark.path), v);
        break;
    case SEC_PROFILE:
        if (str_ieq(key, "Name")) str_copy(st->profile.name, sizeof(st->profile.name), v);
        else if (str_ieq(key, "Command")) str_copy(st->profile.cmdline, sizeof(st->profile.cmdline), ini_value_raw(d, e));
        else if (str_ieq(key, "Env")) parse_env(span_of(ini_value_raw(d, e)), st->profile.env, sizeof(st->profile.env));
        break;
    case SEC_STARTUP: {
        bool b;
        if (str_ieq(key, "Profile")) str_copy(st->startup.profile, sizeof(st->startup.profile), v);
        else if (str_ieq(key, "Admin") && ini_parse_bool(v, &b)) st->startup.admin = b;
        else if (str_ieq(key, "Dir")) str_copy(st->startup.dir, sizeof(st->startup.dir), v);
        break;
    }
    default: break;
    }
}

static u8 section_of(const IniDoc* d, u32 sec) {
    if (d->sections.data[sec].bad_header) return SEC_NONE;
    const char* name = ini_section_name(d, sec);
    if (str_ieq(name, "General")) return SEC_GENERAL;
    if (str_ieq(name, "Bookmark")) return SEC_BOOKMARK;
    if (str_ieq(name, "Profile")) return SEC_PROFILE;
    if (str_ieq(name, "StartupTab")) return SEC_STARTUP;
    return SEC_NONE;
}

// Every entry in file order (not ini_get's last occurrence): repeated [General] sections all apply, and a later
// invalid value keeps the earlier valid one.
void config_parse(Config* c, const char* text, u64 len) {
    if (!text) return;
    IniDoc d = {};
    if (ini_parse_ex(&d, text, len, &INI_DIALECT)) {     // out of memory: the defaults stay
        ParseState st = {};
        st.c = c;
        for (u32 sec = 0; sec < d.sections.count; ++sec) {
            end_section(&st);
            st.section = section_of(&d, sec);
            const IniSection* s = &d.sections.data[sec];
            for (u32 e = s->first; e < s->first + s->count; ++e) parse_entry(&st, &d, e);
        }
        end_section(&st);
    }
    ini_free(&d);
}

// ---- writing ---------------------------------------------------------------------------------------------------

static bool put_span(Vec<char>* out, const char* s, u32 n) { return vec_append(out, s, n); }

static bool put_kv(Vec<char>* out, const char* key, const char* v) { return ini_put_ex(out, key, v, INI_WRITE_FLAGS); }

static bool put_env(Vec<char>* out, const char* env) {
    bool ok = put_span(out, "Env=", 4);
    bool first = true;
    const char* p = env;
    while (*p) {
        const char* e = p;
        while (*e && *e != '\n') ++e;
        Span line = trim(Span{ p, (u32)(e - p) });
        if (line.n) {
            if (!first) ok = ok && put_span(out, ";", 1);
            ok = ok && put_span(out, line.p, line.n);
            first = false;
        }
        p = *e ? e + 1 : e;
    }
    return ok && put_span(out, "\r\n", 2);
}

// Shortest decimal that reads back as the same f32.
static void format_float(f32 f, char* buf, u32 cap) {
    for (int prec = 1; prec <= 9; ++prec) {
        snprintf(buf, cap, "%.*g", prec, (f64)f);
        if ((f32)strtod(buf, nullptr) == f) return;
    }
}

bool config_write(const Config* c, Vec<char>* out) {
    static const char* const CLOSE_NAMES[] = { "always", "clean", "never" };
    char num[64];
    bool ok = ini_put_section(out, "General");
    ok = ok && put_kv(out, "DefaultProfile", c->default_profile);
    ok = ok && put_kv(out, "DefaultAdmin", c->default_admin ? "1" : "0");
    ok = ok && put_kv(out, "DefaultDir", c->default_dir);
    snprintf(num, sizeof(num), "%u", c->scrollback);
    ok = ok && put_kv(out, "Scrollback", num);
    format_float(c->font_size, num, sizeof(num));
    ok = ok && put_kv(out, "FontSize", num);
    snprintf(num, sizeof(num), "%.2f", (f64)c->ui_scale);
    ok = ok && put_kv(out, "UiScale", num);
    ok = ok && put_kv(out, "Scheme", c->scheme);
    ok = ok && put_kv(out, "Theme", c->theme);
    ok = ok && put_kv(out, "CopyOnSelect", c->copy_on_select ? "1" : "0");
    ok = ok && put_kv(out, "WarnPaste", c->warn_paste ? "1" : "0");
    ok = ok && put_kv(out, "CloseOnExit", CLOSE_NAMES[c->close_on_exit <= CLOSE_NEVER ? c->close_on_exit : CLOSE_CLEAN]);
    ok = ok && put_kv(out, "CheckForUpdates", c->check_for_updates ? "1" : "0");
    if (c->skip_update_tag[0]) ok = ok && put_kv(out, "SkipUpdateTag", c->skip_update_tag);
    if (c->has_placement) {
        snprintf(num, sizeof(num), "%d,%d,%d,%d,%d", c->win_x, c->win_y, c->win_w, c->win_h, c->maximized ? 1 : 0);
        ok = ok && put_kv(out, "Window", num);
    }
    for (u32 i = 0; i < c->bookmark_count && i < BOOKMARK_MAX; ++i) {
        const Bookmark* b = &c->bookmarks[i];
        ok = ok && ini_put_section(out, "Bookmark");
        ok = ok && put_kv(out, "Name", b->name);
        ok = ok && put_kv(out, "Path", b->path);
    }
    for (u32 i = 0; i < c->custom_count && i < CUSTOM_PROFILE_MAX; ++i) {
        const CustomProfile* p = &c->customs[i];
        ok = ok && ini_put_section(out, "Profile");
        ok = ok && put_kv(out, "Name", p->name);
        ok = ok && ini_put_verbatim(out, "Command", p->cmdline);
        if (p->env[0]) ok = ok && put_env(out, p->env);
    }
    for (u32 i = 0; i < c->startup_count && i < STARTUP_TAB_MAX; ++i) {
        const StartupTab* s = &c->startup_tabs[i];
        ok = ok && ini_put_section(out, "StartupTab");
        ok = ok && put_kv(out, "Profile", s->profile);
        ok = ok && put_kv(out, "Admin", s->admin ? "1" : "0");
        ok = ok && put_kv(out, "Dir", s->dir);
    }
    // NUL-terminate without counting it.
    ok = ok && vec_push(out, '\0');
    if (ok) --out->count;
    return ok;
}

}  // namespace sane
