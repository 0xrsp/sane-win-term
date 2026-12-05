// Shell profiles (DESIGN.md §6): the built-ins present on this machine, then the config's custom profiles.
#include "shell/profiles.h"
#include "zc/pathsafe.h"
#include "zc/str.h"
#include <string.h>

namespace sane {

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
                        const char* env, bool per_user) {
    char cmd[CFG_CMD_MAX];
    if (!exe[0] || !path_is_file(exe) || !make_cmdline(cmd, sizeof(cmd), exe, args)) return;
    Profile* p = add_profile(l, id, name, kind);
    if (!p) return;
    str_copy(p->cmdline, sizeof(p->cmdline), cmd);
    str_copy(p->env, sizeof(p->env), env);
    p->per_user = per_user;
}

// Each "NAME=value" line with %VARS% expanded (whole lines only). False when a line or the result doesn't fit: the
// unexpanded text is never used instead.
static bool expand_env_lines(const char* env, char* out, u32 cap) {
    out[0] = 0;
    u32 len = 0;
    const char* p = env;
    while (*p) {
        const char* e = p;
        while (*e && *e != '\n') ++e;
        char line[CFG_ENV_MAX], exp[CFG_ENV_MAX];
        u32 n = (u32)(e - p);
        if (n >= sizeof(line)) return false;
        memcpy(line, p, n);
        line[n] = 0;
        if (n && line[n - 1] == '\r') line[--n] = 0;
        if (n && !str_expand_env(exp, sizeof(exp), line)) return false;
        const u32 m = n ? (u32)strlen(exp) : 0;
        if (m) {
            if (len + (len ? 1 : 0) + m + 1 > cap) return false;
            if (len) out[len++] = '\n';
            memcpy(out + len, exp, m);
            len += m;
            out[len] = 0;
        }
        p = *e ? e + 1 : e;
    }
    return true;
}

static bool is_ws(char c) { return c == ' ' || c == '\t'; }

// s[0..n) ends in .exe / .cmd / .bat (what CreateProcess / cmd would start).
static bool launcher_ext(const char* s, u32 n) {
    if (n < 5) return false;
    const char* e = s + n - 4;
    return !_strnicmp(e, ".exe", 4) || !_strnicmp(e, ".cmd", 4) || !_strnicmp(e, ".bat", 4);
}

// s[0..n) names an existing file on a local drive, also with ".exe" added when the name has no extension (as
// CreateProcess does). Relative and network paths are not probed.
static bool prefix_is_file(const char* s, u32 n) {
    char p[CFG_CMD_MAX + 8];
    if (n + 5 > sizeof(p)) return false;
    memcpy(p, s, n);
    p[n] = 0;
    if (!path_is_absolute(p) || path_may_be_remote(p)) return false;
    if (path_is_file(p)) return true;
    const char* dot = strrchr(p, '.');
    const char* slash = strrchr(p, '\\');
    const char* fwd = strrchr(p, '/');
    if (fwd > slash) slash = fwd;
    if (dot && (!slash || dot > slash)) return false;
    memcpy(p + n, ".exe", 5);
    return path_is_file(p);
}

u8 shell_quote_program(const char* cmd, char* out, u32 cap) {
    if (!cap) return PROF_ISSUE_NONE;
    str_copy(out, cap, cmd);
    u32 lead = 0;
    while (is_ws(cmd[lead])) ++lead;
    const char* s = cmd + lead;
    if (*s == '"' || !*s) return PROF_ISSUE_NONE;

    // Word ends (where a whitespace run starts, and the end): the candidate program paths.
    u32 ends[32], count = 0;
    for (u32 i = 1; s[i - 1] && count < ARRAY_COUNT(ends); ++i)
        if ((is_ws(s[i]) || !s[i]) && !is_ws(s[i - 1])) ends[count++] = i;
    if (count < 2) return PROF_ISSUE_NONE;      // a single word: nothing to quote
    const u32 first = ends[0];

    u32 pick = 0;
    for (u32 k = count; k-- > 0 && !pick;)
        if (prefix_is_file(s, ends[k])) pick = ends[k];
    if (!pick) {
        if (launcher_ext(s, first)) return PROF_ISSUE_NONE;     // "py.exe -q", "C:\x\tool.exe args"
        for (u32 k = 1; k < count && !pick; ++k)
            if (launcher_ext(s, ends[k])) pick = ends[k];
    }
    if (pick) {
        if (pick == first) return PROF_ISSUE_NONE;
        const u32 rest = (u32)strlen(s + pick);
        if (lead + 1 + pick + 1 + rest + 1 > cap) return PROF_ISSUE_UNQUOTED;
        u32 len = 0;
        memcpy(out, cmd, lead);
        len += lead;
        out[len++] = '"';
        memcpy(out + len, s, pick);
        len += pick;
        out[len++] = '"';
        memcpy(out + len, s + pick, rest + 1);
        return PROF_ISSUE_NONE;
    }
    // Unresolved: warn when the first word is a path and the next word doesn't look like an argument ("D:\My Tools\x").
    bool path_like = false;
    for (u32 i = 0; i < first; ++i) path_like |= s[i] == '\\' || s[i] == '/' || s[i] == ':';
    u32 next = first;
    while (is_ws(s[next])) ++next;
    const bool continues = s[next] != '-' && s[next] != '/';
    return path_like && continues ? PROF_ISSUE_UNQUOTED : PROF_ISSUE_NONE;
}

const char* profile_issue_text(const Profile* p) {
    switch (p->issue) {
    case PROF_ISSUE_UNQUOTED:
        return "Quote the program path, e.g. \"D:\\My Tools\\app.exe\" -flag. Unquoted, Windows may run another program "
               "whose path is a prefix of it (D:\\My.exe).";
    case PROF_ISSUE_TOO_LONG:
        return "Too long after expanding %VARIABLES% (command line or environment): this profile can't start.";
    default: return nullptr;
    }
}

void profiles_build(ProfileList* out, const Config* cfg) {
    out->count = 0;
    char exe[CFG_PATH_MAX];
    bool per_user = false;

    if (shell_system_exe("cmd.exe", exe, sizeof(exe)))
        add_builtin(out, "cmd", "Command Prompt", PROF_CMD, exe, nullptr, "", false);
    if (shell_system_exe("WindowsPowerShell\\v1.0\\powershell.exe", exe, sizeof(exe)))
        add_builtin(out, "powershell", "Windows PowerShell", PROF_POWERSHELL, exe, "-NoLogo", "", false);
    if (shell_find_pwsh(exe, sizeof(exe), &per_user))
        add_builtin(out, "pwsh", "PowerShell 7", PROF_PWSH, exe, "-NoLogo", "", per_user);
    if (shell_find_git_bash(exe, sizeof(exe), &per_user))
        add_builtin(out, "git-bash", "Git Bash", PROF_GIT_BASH, exe, "--login -i", "CHERE_INVOKING=1\nMSYSTEM=MINGW64",
                    per_user);
    if (shell_system_exe("wsl.exe", exe, sizeof(exe))) add_builtin(out, "wsl", "WSL", PROF_WSL, exe, nullptr, "", false);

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
        char expanded[CFG_CMD_MAX];
        if (!str_expand_env(expanded, sizeof(expanded), c->cmdline) || !expand_env_lines(c->env, p->env, sizeof(p->env))) {
            p->cmdline[0] = 0;      // listed, but can't start: never the unexpanded or a truncated line
            p->env[0] = 0;
            p->issue = PROF_ISSUE_TOO_LONG;
            continue;
        }
        p->issue = shell_quote_program(expanded, p->cmdline, sizeof(p->cmdline));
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
    if (!n || n + 1 > cap) return false;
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

}  // namespace sane
