// Shell profiles (DESIGN.md §6): the built-ins present on this machine, then the config's custom profiles.
#include "shell/profiles.h"
#include "core/str.h"
#include <string.h>

static bool has_space(const char* s) {
    for (; *s; ++s)
        if (*s == ' ' || *s == '\t') return true;
    return false;
}

bool shell_quote_path(const char* path, char* out, u32 cap) {
    if (!cap) return false;
    const u32 n = (u32)strlen(path);
    if (!has_space(path) || path[0] == '"') {
        if (n + 1 > cap) return false;
        memcpy(out, path, n + 1);
        return true;
    }
    if (n + 3 > cap) return false;
    out[0] = '"';
    memcpy(out + 1, path, n);
    out[n + 1] = '"';
    out[n + 2] = 0;
    return true;
}

static Profile* add_profile(ProfileList* l, const char* id, const char* name, u8 kind) {
    if (l->count >= PROFILE_MAX) return nullptr;
    Profile* p = &l->items[l->count++];
    memset(p, 0, sizeof(*p));
    str_copy(p->id, sizeof(p->id), id);
    str_copy(p->name, sizeof(p->name), name);
    p->kind = kind;
    return p;
}

// `exe` (quoted when needed) followed by `args`; false when it doesn't fit.
static bool make_cmdline(char* out, u32 cap, const char* exe, const char* args) {
    if (!shell_quote_path(exe, out, cap)) return false;
    if (args && args[0]) {
        const u32 len = (u32)strlen(out);
        const u32 need = len + 1 + (u32)strlen(args);
        if (need + 1 > cap) return false;
        str_append(out, cap, " ");
        str_append(out, cap, args);
    }
    return true;
}

static void add_builtin(ProfileList* l, const char* id, const char* name, u8 kind, const char* exe, const char* args,
                        const char* env) {
    char cmd[CFG_CMD_MAX];
    if (!exe[0] || !path_is_file(exe) || !make_cmdline(cmd, sizeof(cmd), exe, args)) return;
    Profile* p = add_profile(l, id, name, kind);
    if (!p) return;
    str_copy(p->cmdline, sizeof(p->cmdline), cmd);
    str_copy(p->env, sizeof(p->env), env);
}

// Each "NAME=value" line with %VARS% expanded (whole lines only).
static void expand_env_lines(const char* env, char* out, u32 cap) {
    out[0] = 0;
    u32 len = 0;
    const char* p = env;
    while (*p) {
        const char* e = p;
        while (*e && *e != '\n') ++e;
        char line[CFG_ENV_MAX], exp[CFG_ENV_MAX];
        u32 n = (u32)(e - p);
        if (n >= sizeof(line)) n = sizeof(line) - 1;
        memcpy(line, p, n);
        line[n] = 0;
        if (n && line[n - 1] == '\r') line[--n] = 0;
        if (n && !str_expand_env(exp, sizeof(exp), line)) str_copy(exp, sizeof(exp), line);
        const u32 m = n ? (u32)strlen(exp) : 0;
        if (m && len + (len ? 1 : 0) + m + 1 <= cap) {
            if (len) out[len++] = '\n';
            memcpy(out + len, exp, m);
            len += m;
            out[len] = 0;
        }
        p = *e ? e + 1 : e;
    }
}

void profiles_build(ProfileList* out, const Config* cfg) {
    out->count = 0;
    char exe[CFG_PATH_MAX];

    if (!str_expand_env(exe, sizeof(exe), "%ComSpec%") || !path_is_file(exe))
        str_expand_env(exe, sizeof(exe), "%SystemRoot%\\System32\\cmd.exe");
    add_builtin(out, "cmd", "Command Prompt", PROF_CMD, exe, nullptr, "");

    str_expand_env(exe, sizeof(exe), "%SystemRoot%\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    add_builtin(out, "powershell", "Windows PowerShell", PROF_POWERSHELL, exe, "-NoLogo", "");

    if (shell_find_pwsh(exe, sizeof(exe))) add_builtin(out, "pwsh", "PowerShell 7", PROF_PWSH, exe, "-NoLogo", "");

    if (shell_find_git_bash(exe, sizeof(exe)))
        add_builtin(out, "git-bash", "Git Bash", PROF_GIT_BASH, exe, "--login -i", "CHERE_INVOKING=1\nMSYSTEM=MINGW64");

    str_expand_env(exe, sizeof(exe), "%SystemRoot%\\System32\\wsl.exe");
    add_builtin(out, "wsl", "WSL", PROF_WSL, exe, nullptr, "");

    if (!cfg) return;
    for (u32 i = 0; i < cfg->custom_count && i < CUSTOM_PROFILE_MAX; ++i) {
        const CustomProfile* c = &cfg->customs[i];
        if (!c->name[0] || !c->cmdline[0]) continue;
        char id[CFG_ID_MAX];
        str_copy(id, sizeof(id), "custom:");
        str_append(id, sizeof(id), c->name);
        if (profiles_find(out, id)) continue;   // duplicate name: the first one wins
        Profile* p = add_profile(out, id, c->name, PROF_CUSTOM);
        if (!p) return;
        if (!str_expand_env(p->cmdline, sizeof(p->cmdline), c->cmdline)) str_copy(p->cmdline, sizeof(p->cmdline), c->cmdline);
        expand_env_lines(c->env, p->env, sizeof(p->env));
    }
}

const Profile* profiles_find(const ProfileList* list, const char* id) {
    if (!id) return nullptr;
    for (u32 i = 0; i < list->count; ++i)
        if (str_ieq(list->items[i].id, id)) return &list->items[i];
    return nullptr;
}

const Profile* profiles_default(const ProfileList* list, const Config* cfg) {
    const Profile* p = cfg ? profiles_find(list, cfg->default_profile) : nullptr;
    if (p) return p;
    return list->count ? &list->items[0] : nullptr;
}

bool profile_command(const Profile* p, const char* dir, char* out, u32 cap) {
    if (!cap) return false;
    out[0] = 0;
    const u32 n = (u32)strlen(p->cmdline);
    if (n + 1 > cap) return false;
    memcpy(out, p->cmdline, n + 1);
    if (p->kind != PROF_WSL || !dir || !dir[0]) return true;

    // ` --cd "<dir>"`: quotes can't occur in Windows paths (dropped); trailing backslashes are doubled so the closing
    // quote isn't escaped (CommandLineToArgvW rules).
    const u32 dir_len = (u32)strnlen(dir, CFG_PATH_MAX + 1);
    if (dir_len > CFG_PATH_MAX) return false;
    char arg[CFG_PATH_MAX * 2 + 4];     // quote + dir + doubled trailing backslashes + quote + NUL
    u32 len = 0;
    arg[len++] = '"';
    for (u32 i = 0; i < dir_len; ++i)
        if (dir[i] != '"') arg[len++] = dir[i];
    u32 slashes = 0;
    while (slashes < len - 1 && arg[len - 1 - slashes] == '\\') ++slashes;
    for (u32 i = 0; i < slashes; ++i) arg[len++] = '\\';
    arg[len++] = '"';
    arg[len] = 0;
    if (n + 6 + len + 1 > cap) {
        out[0] = 0;
        return false;
    }
    str_append(out, cap, " --cd ");
    str_append(out, cap, arg);
    return true;
}
