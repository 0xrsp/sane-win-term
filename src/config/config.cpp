// STUB (Phase 0) — agent C replaces this.
#include "config/config.h"
#include "core/str.h"
#include <string.h>

void config_defaults(Config* c) {
    memset(c, 0, sizeof(*c));
    str_copy(c->default_profile, sizeof(c->default_profile), "cmd");
    c->font_size = 15.0f;
    str_copy(c->scheme, sizeof(c->scheme), "campbell");
    str_copy(c->theme, sizeof(c->theme), "system");
    c->scrollback = 10000;
    c->close_on_exit = CLOSE_CLEAN;
}
void config_parse(Config*, const char*, u64) {}
bool config_write(const Config*, Vec<char>*) { return false; }
void config_default_path(wchar_t* out, u32 cap) {
    if (cap) out[0] = 0;
}
bool config_load(Config* c, const wchar_t*) {
    config_defaults(c);
    return false;
}
bool config_save(const Config*, const wchar_t*) { return false; }
bool config_add_bookmark(Config*, const char*, const char*) { return false; }
void config_remove_bookmark(Config*, u32) {}
void config_move_bookmark(Config*, u32, i32) {}
const char* bookmark_label(const Bookmark* b, char*, u32) { return b->name; }
void config_resolve_dir(const char* dir, char* out, u32 cap) { str_copy(out, cap, dir); }
