// STUB (Phase 0) — agent D replaces this.
#include "app/tabs.h"
#include "core/str.h"

u32 tabs_count() { return 0; }
Tab* tabs_at(u32) { return nullptr; }
Tab* tabs_active() { return nullptr; }
void tabs_activate(Tab*) {}
Tab* tabs_open(const Profile*, bool, const char*) { return nullptr; }
Tab* tabs_open_default() { return nullptr; }
void tabs_close(Tab*) {}
void tabs_restart(Tab*) {}
Tab* tabs_duplicate(Tab*) { return nullptr; }
void tabs_move(Tab*, i32) {}
void tab_current_dir(Tab* t, char* out, u32 cap) { str_copy(out, cap, t->start_dir); }
void tab_title(Tab* t, char* out, u32 cap) { str_copy(out, cap, t->profile_name); }
void tabs_poll() {}
void tabs_close_all() {}
