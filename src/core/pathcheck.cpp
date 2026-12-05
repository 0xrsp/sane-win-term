#include "core/pathcheck.h"
#include "zc/str.h"
#include "core/textclean.h"
#include <windows.h>
#include <string.h>

namespace sane {

static bool is_sep(char c, bool posix) { return c == '/' || (!posix && c == '\\'); }
static bool is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool span_ieq(const char* s, u32 len, const char* word) {
    const u32 wl = (u32)strlen(word);
    if (len != wl) return false;
    for (u32 i = 0; i < len; ++i)
        if (lower(s[i]) != lower(word[i])) return false;
    return true;
}

static bool span_icontains(const char* s, u32 len, const char* word) {
    const u32 wl = (u32)strlen(word);
    for (u32 i = 0; i + wl <= len; ++i)
        if (span_ieq(s + i, wl, word)) return true;
    return false;
}

// Valid UTF-8 without hidden controls, '%' or '"'; no backslash in POSIX paths, none of * < > ? | in Windows ones.
static bool chars_ok(const char* s, bool posix) {
    while (*s) {
        u32 cp;
        const u32 len = text_utf8_decode(s, &cp);
        if (cp == 0xFFFD && len == 1 && (u8)*s >= 0x80) return false;
        if (text_is_hidden_control(cp) || cp == '%' || cp == '"') return false;
        if (posix ? cp == '\\' : (cp == '*' || cp == '<' || cp == '>' || cp == '?' || cp == '|')) return false;
        s += len;
    }
    return true;
}

// CON, PRN, AUX, NUL, COM0-9, LPT0-9 (also with superscript ¹²³), CONIN$, CONOUT$: with or without an extension,
// Win32 maps them to devices.
static bool is_device_name(const char* s, u32 len) {
    u32 base = 0;
    while (base < len && s[base] != '.') ++base;
    while (base > 0 && s[base - 1] == ' ') --base;
    if (span_ieq(s, base, "con") || span_ieq(s, base, "prn") || span_ieq(s, base, "aux") || span_ieq(s, base, "nul") ||
        span_ieq(s, base, "conin$") || span_ieq(s, base, "conout$"))
        return true;
    if (base >= 4 && (span_ieq(s, 3, "com") || span_ieq(s, 3, "lpt"))) {
        if (base == 4 && s[3] >= '0' && s[3] <= '9') return true;
        if (base == 5 && (u8)s[3] == 0xC2 && ((u8)s[4] == 0xB9 || (u8)s[4] == 0xB2 || (u8)s[4] == 0xB3)) return true;
    }
    return false;
}

static bool windows_segment_ok(const char* s, u32 len) {
    if (s[len - 1] == '.' || s[len - 1] == ' ') return false;      // Win32 strips them: "a." names "a"
    if (is_device_name(s, len)) return false;
    if (span_icontains(s, len, "@ssl") || span_ieq(s, len, "davwwwroot")) return false;
    return true;
}

// Appends the segments of `rest` to out (which holds the root, root_len bytes ending in a separator), resolving
// "." and "..". A ".." at the root fails for Windows paths and stays at the root for POSIX ones.
static bool add_segments(const char* rest, char* out, u32 cap, u32 root_len, bool posix) {
    const char sep = posix ? '/' : '\\';
    u32 n = root_len;
    const char* s = rest;
    for (;;) {
        while (is_sep(*s, posix)) ++s;
        if (!*s) break;
        const char* e = s;
        while (*e && !is_sep(*e, posix)) ++e;
        const u32 len = (u32)(e - s);
        if (len == 1 && s[0] == '.') {
            s = e;
            continue;
        }
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (n == root_len && !posix) return false;
            while (n > root_len && out[n - 1] != sep) --n;
            if (n > root_len) --n;
            s = e;
            continue;
        }
        if (!posix && !windows_segment_ok(s, len)) return false;
        const u32 need = (n > root_len ? 1 : 0) + len;
        if (n + need + 1 > cap) return false;
        if (n > root_len) out[n++] = sep;
        memcpy(out + n, s, len);
        n += len;
        s = e;
    }
    out[n] = 0;
    return true;
}

bool path_check_local(const char* in, char* out, u32 cap) {
    if (!cap) return false;
    out[0] = 0;
    if (!in || cap < 4) return false;
    if (!is_alpha(in[0]) || in[1] != ':' || !is_sep(in[2], false)) return false;
    if (!chars_ok(in, false) || strchr(in + 2, ':')) return false;
    out[0] = in[0] >= 'a' ? (char)(in[0] - 32) : in[0];
    out[1] = ':';
    out[2] = '\\';
    out[3] = 0;
    if (add_segments(in + 3, out, cap, 3, false)) return true;
    out[0] = 0;
    return false;
}

bool path_check_posix(const char* in, char* out, u32 cap) {
    if (!cap) return false;
    out[0] = 0;
    if (!in || cap < 2 || in[0] != '/' || in[1] == '/') return false;
    if (!chars_ok(in, true)) return false;
    out[0] = '/';
    out[1] = 0;
    if (add_segments(in + 1, out, cap, 1, true)) return true;
    out[0] = 0;
    return false;
}

bool path_is_network_form(const char* p) {
    if (!p) return false;
    if (is_sep(p[0], false) && is_sep(p[1], false)) return true;
    return p[0] == '\\' && p[1] == '?' && p[2] == '?' && p[3] == '\\';
}

bool path_may_be_remote(const char* p) {
    if (!p || !*p) return false;
    if (path_is_network_form(p)) return true;
    wchar_t w[1024], full[1024];
    if (!wide_from_utf8_trunc(w, ARRAY_COUNT(w), p)) return true;     // can't tell: don't probe
    const DWORD n = GetFullPathNameW(w, ARRAY_COUNT(full), full, nullptr);     // string-only (relative → cwd)
    if (n == 0 || n >= ARRAY_COUNT(full)) return true;
    if (full[0] == L'\\' && full[1] == L'\\') return true;
    if (full[0] && full[1] == L':') {
        const wchar_t root[4] = { full[0], L':', L'\\', 0 };
        return GetDriveTypeW(root) == DRIVE_REMOTE;
    }
    return true;
}

bool path_drive_is_local(const char* checked) {
    if (!checked || !is_alpha(checked[0]) || checked[1] != ':') return false;
    const wchar_t root[4] = { (wchar_t)checked[0], L':', L'\\', 0 };
    switch (GetDriveTypeW(root)) {
        case DRIVE_FIXED:
        case DRIVE_REMOVABLE:
        case DRIVE_CDROM:
        case DRIVE_RAMDISK: return true;
        default: return false;
    }
}

bool path_dir_ok_nonblocking(const char* p) {
    if (!p || !*p) return false;
    if (path_may_be_remote(p)) return true;
    return path_is_dir(p);
}

}  // namespace sane
