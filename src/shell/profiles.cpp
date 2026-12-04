// STUB (Phase 0) — agent C replaces this.
#include "shell/profiles.h"
#include "core/str.h"

void profiles_build(ProfileList* out, const Config*) {
    out->count = 1;
    Profile* p = &out->items[0];
    *p = {};
    str_copy(p->id, sizeof(p->id), "cmd");
    str_copy(p->name, sizeof(p->name), "Command Prompt");
    str_expand_env(p->cmdline, sizeof(p->cmdline), "%ComSpec%");
    p->kind = PROF_CMD;
}
const Profile* profiles_find(const ProfileList* list, const char* id) {
    for (u32 i = 0; i < list->count; ++i)
        if (str_ieq(list->items[i].id, id)) return &list->items[i];
    return nullptr;
}
const Profile* profiles_default(const ProfileList* list, const Config*) { return list->count ? &list->items[0] : nullptr; }
bool profile_command(const Profile* p, const char*, char* out, u32 cap) { return str_copy(out, cap, p->cmdline) > 0; }
bool shell_find_git_bash(char*, u32) { return false; }
bool shell_find_pwsh(char*, u32) { return false; }
