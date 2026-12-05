// Config defaults, bookmark helpers, directory resolution. Ini text: config_ini.cpp; file I/O: config_file.cpp.
#include "config/config.h"
#include "zc/str.h"
#include <windows.h>
#include <string.h>

namespace sane {

void config_defaults(Config* c) {
    memset(c, 0, sizeof(*c));
    str_copy(c->default_profile, sizeof(c->default_profile), "cmd");
    c->default_admin = false;
    c->default_dir[0] = 0;
    c->font_size = 15.0f;
    c->ui_scale = 1.0f;
    str_copy(c->scheme, sizeof(c->scheme), "campbell");
    str_copy(c->theme, sizeof(c->theme), "system");
    c->scrollback = 10000;
    c->copy_on_select = false;
    c->warn_paste = true;
    c->close_on_exit = CLOSE_CLEAN;
    c->check_for_updates = true;
    c->skip_update_tag[0] = 0;
}

// Path → UTF-16 with '/' as '\' and trailing separators dropped (but "C:\" keeps its root backslash).
static u32 normalized_path(const char* path8, wchar_t* out, u32 cap) {
    u32 n = wide_from_utf8_trunc(out, cap, path8);
    for (u32 i = 0; i < n; ++i)
        if (out[i] == L'/') out[i] = L'\\';
    while (n > 0 && out[n - 1] == L'\\' && !(n == 3 && out[1] == L':')) out[--n] = 0;
    return n;
}

static bool same_path(const char* a, const char* b) {
    wchar_t wa[CFG_PATH_MAX], wb[CFG_PATH_MAX];
    const u32 na = normalized_path(a, wa, CFG_PATH_MAX);
    const u32 nb = normalized_path(b, wb, CFG_PATH_MAX);
    // "C:" and "C:\" name the same bookmark.
    if (na == 3 && wa[1] == L':') wa[2] = 0;
    if (nb == 3 && wb[1] == L':') wb[2] = 0;
    return CompareStringOrdinal(wa, -1, wb, -1, TRUE) == CSTR_EQUAL;
}

bool config_add_bookmark(Config* c, const char* name, const char* path) {
    if (!path || !path[0] || c->bookmark_count >= BOOKMARK_MAX) return false;
    for (u32 i = 0; i < c->bookmark_count; ++i)
        if (same_path(c->bookmarks[i].path, path)) return false;
    Bookmark* b = &c->bookmarks[c->bookmark_count++];
    str_copy(b->name, sizeof(b->name), name ? name : "");
    str_copy(b->path, sizeof(b->path), path);
    return true;
}

// List helpers shared by bookmarks and start-up tabs: remove (the freed slot is zeroed) and move by ±n (clamped).
template <typename T>
static void list_remove(T* items, u32* count, u32 index) {
    if (index >= *count) return;
    memmove(&items[index], &items[index + 1], (*count - index - 1) * sizeof(T));
    --*count;
    memset(&items[*count], 0, sizeof(T));
}

template <typename T>
static void list_move(T* items, u32 count, u32 index, i32 delta) {
    if (index >= count) return;
    i64 to = (i64)index + delta;
    if (to < 0) to = 0;
    if (to > (i64)count - 1) to = (i64)count - 1;
    const u32 dst = (u32)to;
    if (dst == index) return;
    const T moved = items[index];
    if (dst < index) memmove(&items[dst + 1], &items[dst], (index - dst) * sizeof(T));
    else memmove(&items[index], &items[index + 1], (dst - index) * sizeof(T));
    items[dst] = moved;
}

void config_remove_bookmark(Config* c, u32 index) { list_remove(c->bookmarks, &c->bookmark_count, index); }

void config_move_bookmark(Config* c, u32 index, i32 delta) { list_move(c->bookmarks, c->bookmark_count, index, delta); }

bool config_add_startup_tab(Config* c, const char* profile, bool admin, const char* dir) {
    if (!profile || !profile[0] || c->startup_count >= STARTUP_TAB_MAX) return false;
    StartupTab* s = &c->startup_tabs[c->startup_count++];
    memset(s, 0, sizeof(*s));
    str_copy(s->profile, sizeof(s->profile), profile);
    s->admin = admin;
    str_copy(s->dir, sizeof(s->dir), dir ? dir : "");
    return true;
}

void config_remove_startup_tab(Config* c, u32 index) { list_remove(c->startup_tabs, &c->startup_count, index); }

void config_move_startup_tab(Config* c, u32 index, i32 delta) {
    list_move(c->startup_tabs, c->startup_count, index, delta);
}

const char* bookmark_label(const Bookmark* b, char* buf, u32 cap) {
    if (b->name[0]) return b->name;
    // Last component of the path, ignoring trailing separators; a bare root ("C:\") stays as it is.
    u32 end = (u32)strnlen(b->path, sizeof(b->path));
    while (end > 0 && (b->path[end - 1] == '\\' || b->path[end - 1] == '/')) --end;
    u32 start = end;
    while (start > 0 && b->path[start - 1] != '\\' && b->path[start - 1] != '/') --start;
    const bool drive_root = start == 0 && end == 2 && b->path[1] == ':';
    if (end == 0 || drive_root) {
        str_copy(buf, cap, b->path);
        return buf;
    }
    if (cap == 0) return buf;
    u32 n = end - start;
    if (n > cap - 1) n = cap - 1;
    memcpy(buf, b->path + start, n);
    buf[n] = 0;
    // Don't end inside a UTF-8 sequence when truncated.
    if (n < end - start)
        while (n > 0 && ((u8)b->path[start + n] & 0xC0) == 0x80) buf[--n] = 0;
    return buf;
}

bool config_resolve_dir(const char* dir, char* out, u32 cap) {
    const char* src = dir && dir[0] ? dir : "%USERPROFILE%";
    return str_expand_env(out, cap, src);   // never the unexpanded or a truncated text
}

}  // namespace sane
