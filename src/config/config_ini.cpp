// Ini text <-> Config (DESIGN.md §7). Pure: no Win32, unit-tested with strings.
//
// Format: [Section] headers and Key=Value lines; section / key names are case-insensitive; `;` / `#` start a comment
// line, and in a value they start a trailing comment when preceded by whitespace (`DefaultDir=C:\x  ; note`). A value
// in double quotes is taken verbatim up to the last quote (the writer quotes values that would otherwise be cut or
// trimmed). Command and Env values are taken verbatim (only trimmed): `;` and `#` are common in command lines.
#include "config/config.h"
#include "core/str.h"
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

constexpr u32 VALUE_MAX = 4096;

}  // namespace

static bool is_ws(char ch) { return ch == ' ' || ch == '\t'; }

static Span trim(Span s) {
    while (s.n && is_ws(s.p[0])) ++s.p, --s.n;
    while (s.n && (is_ws(s.p[s.n - 1]) || s.p[s.n - 1] == '\r')) --s.n;
    return s;
}

static bool span_ieq(Span s, const char* lit) {
    u32 i = 0;
    for (; i < s.n && lit[i]; ++i) {
        char a = s.p[i], b = lit[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
    }
    return i == s.n && !lit[i];
}

// Bounded copy of a span into a NUL-terminated buffer; never ends inside a UTF-8 sequence when truncated.
static void span_copy(char* out, u32 cap, Span s) {
    if (!cap) return;
    u32 n = s.n < cap - 1 ? s.n : cap - 1;
    if (n < s.n)
        while (n > 0 && ((u8)s.p[n] & 0xC0) == 0x80) --n;
    memcpy(out, s.p, n);
    out[n] = 0;
}

// A plain value: "quoted" → verbatim inside the outer quotes; else cut at a whitespace-preceded ';' / '#' and trimmed.
static Span plain_value(Span raw) {
    Span v = trim(raw);
    if (v.n >= 2 && v.p[0] == '"') {
        u32 last = v.n - 1;
        while (last > 0 && v.p[last] != '"') --last;
        if (last > 0) return Span{ v.p + 1, last - 1 };
    }
    for (u32 i = 0; i < raw.n; ++i)
        if ((raw.p[i] == ';' || raw.p[i] == '#') && i > 0 && is_ws(raw.p[i - 1])) {
            raw.n = i;
            break;
        }
    return trim(raw);
}

static bool parse_bool(Span v, bool* out) {
    if (span_ieq(v, "1") || span_ieq(v, "true") || span_ieq(v, "yes") || span_ieq(v, "on")) { *out = true; return true; }
    if (span_ieq(v, "0") || span_ieq(v, "false") || span_ieq(v, "no") || span_ieq(v, "off")) { *out = false; return true; }
    return false;
}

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

static void parse_general(Config* c, Span key, Span raw) {
    const Span v = plain_value(raw);
    bool b;
    i64 n;
    f32 f;
    if (span_ieq(key, "DefaultProfile")) {
        if (v.n) span_copy(c->default_profile, sizeof(c->default_profile), v);
    } else if (span_ieq(key, "DefaultAdmin")) {
        if (parse_bool(v, &b)) c->default_admin = b;
    } else if (span_ieq(key, "DefaultDir")) {
        span_copy(c->default_dir, sizeof(c->default_dir), v);
    } else if (span_ieq(key, "Scrollback")) {
        if (parse_int(v, &n)) c->scrollback = (u32)(n < 0 ? 0 : n > 100000 ? 100000 : n);
    } else if (span_ieq(key, "FontSize")) {
        if (parse_float(v, &f)) c->font_size = f < 6.0f ? 6.0f : f > 72.0f ? 72.0f : f;
    } else if (span_ieq(key, "UiScale")) {
        // Whole percent (the file holds two decimals), clamped to 75 %..200 %.
        if (parse_float(v, &f)) c->ui_scale = f < 0.75f ? 0.75f : f > 2.0f ? 2.0f : (f32)((i64)(f * 100.0f + 0.5f) / 100.0);
    } else if (span_ieq(key, "Scheme")) {
        if (v.n) span_copy(c->scheme, sizeof(c->scheme), v);
    } else if (span_ieq(key, "Theme")) {
        if (v.n) span_copy(c->theme, sizeof(c->theme), v);
    } else if (span_ieq(key, "CopyOnSelect")) {
        if (parse_bool(v, &b)) c->copy_on_select = b;
    } else if (span_ieq(key, "WarnPaste")) {
        if (parse_bool(v, &b)) c->warn_paste = b;
    } else if (span_ieq(key, "CloseOnExit")) {
        if (span_ieq(v, "always")) c->close_on_exit = CLOSE_ALWAYS;
        else if (span_ieq(v, "clean")) c->close_on_exit = CLOSE_CLEAN;
        else if (span_ieq(v, "never")) c->close_on_exit = CLOSE_NEVER;
    } else if (span_ieq(key, "Window")) {
        parse_window(v, c);
    }
}

static void parse_line(ParseState* st, Span line) {
    line = trim(line);
    if (!line.n || line.p[0] == ';' || line.p[0] == '#') return;
    if (line.p[0] == '[') {
        end_section(st);
        u32 close = 1;
        while (close < line.n && line.p[close] != ']') ++close;
        if (close == line.n) return;
        const Span name = trim(Span{ line.p + 1, close - 1 });
        if (span_ieq(name, "General")) st->section = SEC_GENERAL;
        else if (span_ieq(name, "Bookmark")) st->section = SEC_BOOKMARK;
        else if (span_ieq(name, "Profile")) st->section = SEC_PROFILE;
        else if (span_ieq(name, "StartupTab")) st->section = SEC_STARTUP;
        return;
    }
    u32 eq = 0;
    while (eq < line.n && line.p[eq] != '=') ++eq;
    if (eq == line.n) return;
    const Span key = trim(Span{ line.p, eq });
    const Span raw = Span{ line.p + eq + 1, line.n - eq - 1 };
    switch (st->section) {
    case SEC_GENERAL: parse_general(st->c, key, raw); break;
    case SEC_BOOKMARK:
        if (span_ieq(key, "Name")) span_copy(st->bookmark.name, sizeof(st->bookmark.name), plain_value(raw));
        else if (span_ieq(key, "Path")) span_copy(st->bookmark.path, sizeof(st->bookmark.path), plain_value(raw));
        break;
    case SEC_PROFILE:
        if (span_ieq(key, "Name")) span_copy(st->profile.name, sizeof(st->profile.name), plain_value(raw));
        else if (span_ieq(key, "Command")) span_copy(st->profile.cmdline, sizeof(st->profile.cmdline), trim(raw));
        else if (span_ieq(key, "Env")) parse_env(trim(raw), st->profile.env, sizeof(st->profile.env));
        break;
    case SEC_STARTUP: {
        const Span v = plain_value(raw);
        bool b;
        if (span_ieq(key, "Profile")) span_copy(st->startup.profile, sizeof(st->startup.profile), v);
        else if (span_ieq(key, "Admin") && parse_bool(v, &b)) st->startup.admin = b;
        else if (span_ieq(key, "Dir")) span_copy(st->startup.dir, sizeof(st->startup.dir), v);
        break;
    }
    default: break;
    }
}

void config_parse(Config* c, const char* text, u64 len) {
    if (!text) return;
    if (len >= 3 && (u8)text[0] == 0xEF && (u8)text[1] == 0xBB && (u8)text[2] == 0xBF) {
        text += 3;
        len -= 3;
    }
    ParseState st = {};
    st.c = c;
    u64 start = 0;
    for (u64 i = 0; i <= len; ++i) {
        if (i < len && text[i] != '\n') continue;
        u64 n = i - start;
        if (n > VALUE_MAX) n = VALUE_MAX;     // absurdly long lines are cut (values are bounded anyway)
        parse_line(&st, Span{ text + start, (u32)n });
        start = i + 1;
    }
    end_section(&st);
}

// ---- writing ---------------------------------------------------------------------------------------------------

static bool put(Vec<char>* out, const char* s) { return vec_append(out, s, (u32)strlen(s)); }

static bool put_span(Vec<char>* out, const char* s, u32 n) { return vec_append(out, s, n); }

// True when a plain value would not read back verbatim without quotes.
static bool needs_quotes(const char* v) {
    const u32 n = (u32)strlen(v);
    if (!n) return false;
    if (is_ws(v[0]) || is_ws(v[n - 1]) || v[0] == '"') return true;
    for (u32 i = 1; i < n; ++i)
        if ((v[i] == ';' || v[i] == '#') && is_ws(v[i - 1])) return true;
    return false;
}

// Key=value line; line breaks inside the value become spaces (values are single-line).
static bool put_kv(Vec<char>* out, const char* key, const char* v, bool verbatim) {
    bool ok = put(out, key) && put(out, "=");
    const bool quote = !verbatim && needs_quotes(v);
    if (quote) ok = ok && put(out, "\"");
    for (const char* p = v; *p; ++p) {
        const char ch = *p == '\r' || *p == '\n' ? ' ' : *p;
        ok = ok && put_span(out, &ch, 1);
    }
    if (quote) ok = ok && put(out, "\"");
    return ok && put(out, "\r\n");
}

static bool put_env(Vec<char>* out, const char* env) {
    bool ok = put(out, "Env=");
    bool first = true;
    const char* p = env;
    while (*p) {
        const char* e = p;
        while (*e && *e != '\n') ++e;
        Span line = trim(Span{ p, (u32)(e - p) });
        if (line.n) {
            if (!first) ok = ok && put(out, ";");
            ok = ok && put_span(out, line.p, line.n);
            first = false;
        }
        p = *e ? e + 1 : e;
    }
    return ok && put(out, "\r\n");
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
    bool ok = put(out, "[General]\r\n");
    ok = ok && put_kv(out, "DefaultProfile", c->default_profile, false);
    ok = ok && put_kv(out, "DefaultAdmin", c->default_admin ? "1" : "0", false);
    ok = ok && put_kv(out, "DefaultDir", c->default_dir, false);
    snprintf(num, sizeof(num), "%u", c->scrollback);
    ok = ok && put_kv(out, "Scrollback", num, false);
    format_float(c->font_size, num, sizeof(num));
    ok = ok && put_kv(out, "FontSize", num, false);
    snprintf(num, sizeof(num), "%.2f", (f64)c->ui_scale);
    ok = ok && put_kv(out, "UiScale", num, false);
    ok = ok && put_kv(out, "Scheme", c->scheme, false);
    ok = ok && put_kv(out, "Theme", c->theme, false);
    ok = ok && put_kv(out, "CopyOnSelect", c->copy_on_select ? "1" : "0", false);
    ok = ok && put_kv(out, "WarnPaste", c->warn_paste ? "1" : "0", false);
    ok = ok && put_kv(out, "CloseOnExit", CLOSE_NAMES[c->close_on_exit <= CLOSE_NEVER ? c->close_on_exit : CLOSE_CLEAN], false);
    if (c->has_placement) {
        snprintf(num, sizeof(num), "%d,%d,%d,%d,%d", c->win_x, c->win_y, c->win_w, c->win_h, c->maximized ? 1 : 0);
        ok = ok && put_kv(out, "Window", num, false);
    }
    for (u32 i = 0; i < c->bookmark_count && i < BOOKMARK_MAX; ++i) {
        const Bookmark* b = &c->bookmarks[i];
        ok = ok && put(out, "\r\n[Bookmark]\r\n");
        ok = ok && put_kv(out, "Name", b->name, false);
        ok = ok && put_kv(out, "Path", b->path, false);
    }
    for (u32 i = 0; i < c->custom_count && i < CUSTOM_PROFILE_MAX; ++i) {
        const CustomProfile* p = &c->customs[i];
        ok = ok && put(out, "\r\n[Profile]\r\n");
        ok = ok && put_kv(out, "Name", p->name, false);
        ok = ok && put_kv(out, "Command", p->cmdline, true);
        if (p->env[0]) ok = ok && put_env(out, p->env);
    }
    for (u32 i = 0; i < c->startup_count && i < STARTUP_TAB_MAX; ++i) {
        const StartupTab* s = &c->startup_tabs[i];
        ok = ok && put(out, "\r\n[StartupTab]\r\n");
        ok = ok && put_kv(out, "Profile", s->profile, false);
        ok = ok && put_kv(out, "Admin", s->admin ? "1" : "0", false);
        ok = ok && put_kv(out, "Dir", s->dir, false);
    }
    // NUL-terminate without counting it.
    ok = ok && vec_push(out, '\0');
    if (ok) --out->count;
    return ok;
}

}  // namespace sane
