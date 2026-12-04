#include "config/config.h"
#include "core/str.h"
#include "shell/profiles.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static bool ends_with_ci(const char* s, const char* suffix) {
    const size_t n = strlen(s), m = strlen(suffix);
    return n >= m && str_ieq(s + n - m, suffix);
}

static i32 index_of(const ProfileList* l, const char* id) {
    const Profile* p = profiles_find(l, id);
    return p ? (i32)(p - l->items) : -1;
}

static ProfileList s_list;      // big: keep it off the stack

TEST(test_shell_builtins, "shell: built-in profiles on this machine") {
    Config cfg;
    config_defaults(&cfg);
    profiles_build(&s_list, &cfg);
    if (g_verbose)
        for (u32 i = 0; i < s_list.count; ++i) printf("    %-12s %s\n", s_list.items[i].id, s_list.items[i].cmdline);

    const Profile* cmd = profiles_find(&s_list, "cmd");
    CHECK(cmd && cmd->kind == PROF_CMD);
    if (cmd) CHECKF(ends_with_ci(cmd->cmdline, "cmd.exe"), "cmd '%s'", cmd->cmdline);
    CHECK(index_of(&s_list, "cmd") == 0);

    const Profile* ps = profiles_find(&s_list, "powershell");
    CHECK(ps && ps->kind == PROF_POWERSHELL);
    if (ps) CHECKF(ends_with_ci(ps->cmdline, "\\powershell.exe -NoLogo"), "ps '%s'", ps->cmdline);

    // Git Bash wherever it's installed in a standard place (on the dev machine: C:\Program Files\Git).
    char bash[CFG_PATH_MAX], probe[CFG_PATH_MAX];
    const bool found = shell_find_git_bash(bash, sizeof(bash));
    str_expand_env(probe, sizeof(probe), "%ProgramFiles%\\Git\\bin\\bash.exe");
    if (path_is_file(probe)) CHECK(found);
    const Profile* gb = profiles_find(&s_list, "git-bash");
    CHECK(found == (gb != nullptr));
    if (gb) {
        CHECK(path_is_file(bash) && ends_with_ci(bash, "\\bin\\bash.exe"));
        CHECK(strstr(gb->env, "CHERE_INVOKING=1") && strstr(gb->env, "MSYSTEM=MINGW64"));
        CHECKF(ends_with_ci(gb->cmdline, "bash.exe\" --login -i") || ends_with_ci(gb->cmdline, "bash.exe --login -i"),
               "bash '%s'", gb->cmdline);
        if (strchr(bash, ' ')) CHECK(gb->cmdline[0] == '"');
    }

    char pwsh[CFG_PATH_MAX];
    const bool has_pwsh = shell_find_pwsh(pwsh, sizeof(pwsh));
    CHECK(has_pwsh == (profiles_find(&s_list, "pwsh") != nullptr));
    if (has_pwsh) CHECK(path_is_file(pwsh) && ends_with_ci(pwsh, "pwsh.exe"));

    char wsl[CFG_PATH_MAX];
    str_expand_env(wsl, sizeof(wsl), "%SystemRoot%\\System32\\wsl.exe");
    CHECK(path_is_file(wsl) == (profiles_find(&s_list, "wsl") != nullptr));

    // DESIGN.md §6 order, only the present ones.
    const char* order[] = { "cmd", "powershell", "pwsh", "git-bash", "wsl" };
    i32 last = -1;
    for (u32 i = 0; i < ARRAY_COUNT(order); ++i) {
        const i32 at = index_of(&s_list, order[i]);
        if (at < 0) continue;
        CHECKF(at == last + 1, "%s at %d", order[i], at);
        last = at;
    }
    CHECK((u32)(last + 1) == s_list.count);
}

TEST(test_shell_customs, "shell: custom profiles") {
    Config cfg;
    config_defaults(&cfg);
    cfg.custom_count = 4;
    str_copy(cfg.customs[0].name, CFG_NAME_MAX, "Python");
    str_copy(cfg.customs[0].cmdline, CFG_CMD_MAX, "%SystemRoot%\\py.exe -q");
    str_copy(cfg.customs[0].env, CFG_ENV_MAX, "PYTHONUTF8=1\r\nHOMEDIR=%SystemRoot%\n\n");
    str_copy(cfg.customs[1].name, CFG_NAME_MAX, "python");     // duplicate id (case-insensitive): skipped
    str_copy(cfg.customs[1].cmdline, CFG_CMD_MAX, "other.exe");
    str_copy(cfg.customs[2].name, CFG_NAME_MAX, "No command");  // incomplete: skipped
    str_copy(cfg.customs[3].name, CFG_NAME_MAX, "\xC3\xA9tude");
    str_copy(cfg.customs[3].cmdline, CFG_CMD_MAX, "cmd.exe /k");
    profiles_build(&s_list, &cfg);

    char root[CFG_PATH_MAX], want[CFG_CMD_MAX];
    str_expand_env(root, sizeof(root), "%SystemRoot%");
    const Profile* py = profiles_find(&s_list, "CUSTOM:PYTHON");
    CHECK(py && py->kind == PROF_CUSTOM && !strcmp(py->id, "custom:Python") && !strcmp(py->name, "Python"));
    if (py) {
        str_copy(want, sizeof(want), root);
        str_append(want, sizeof(want), "\\py.exe -q");
        CHECKF(!strcmp(py->cmdline, want), "cmd '%s'", py->cmdline);
        str_copy(want, sizeof(want), "PYTHONUTF8=1\nHOMEDIR=");
        str_append(want, sizeof(want), root);
        CHECKF(!strcmp(py->env, want), "env '%s'", py->env);
    }
    CHECK(profiles_find(&s_list, "custom:\xC3\xA9tude") != nullptr);
    CHECK(!profiles_find(&s_list, "custom:No command"));
    u32 customs = 0;
    for (u32 i = 0; i < s_list.count; ++i) customs += s_list.items[i].kind == PROF_CUSTOM;
    CHECK(customs == 2);
    CHECK(s_list.items[s_list.count - 1].kind == PROF_CUSTOM);    // customs after the built-ins
    CHECK(!profiles_find(&s_list, nullptr) && !profiles_find(&s_list, "custom:"));

    // Default: configured id (any case), else the first profile.
    str_copy(cfg.default_profile, CFG_ID_MAX, "Custom:Python");
    CHECK(profiles_default(&s_list, &cfg) == py);
    str_copy(cfg.default_profile, CFG_ID_MAX, "no-such-shell");
    CHECK(profiles_default(&s_list, &cfg) == &s_list.items[0]);
    CHECK(profiles_default(&s_list, nullptr) == &s_list.items[0]);
    ProfileList empty;
    empty.count = 0;
    CHECK(profiles_default(&empty, &cfg) == nullptr);
}

TEST(test_shell_command, "shell: command lines and quoting") {
    char out[256];
    CHECK(shell_quote_path("C:\\Windows\\System32\\cmd.exe", out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\cmd.exe"));
    CHECK(shell_quote_path("C:\\Program Files\\Git\\bin\\bash.exe", out, sizeof(out)));
    CHECK(!strcmp(out, "\"C:\\Program Files\\Git\\bin\\bash.exe\""));
    CHECK(shell_quote_path("\"C:\\a b\\x.exe\"", out, sizeof(out)) && !strcmp(out, "\"C:\\a b\\x.exe\""));
    CHECK(!shell_quote_path("C:\\a b", out, 8));
    CHECK(shell_quote_path("C:\\a b", out, 9) && !strcmp(out, "\"C:\\a b\""));

    Profile wsl = {};
    str_copy(wsl.cmdline, sizeof(wsl.cmdline), "C:\\Windows\\System32\\wsl.exe");
    wsl.kind = PROF_WSL;
    CHECK(profile_command(&wsl, "", out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\wsl.exe"));
    CHECK(profile_command(&wsl, nullptr, out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\wsl.exe"));
    CHECK(profile_command(&wsl, "C:\\My Dir", out, sizeof(out)));
    CHECKF(!strcmp(out, "C:\\Windows\\System32\\wsl.exe --cd \"C:\\My Dir\""), "got '%s'", out);
    CHECK(profile_command(&wsl, "C:\\", out, sizeof(out)));
    CHECKF(!strcmp(out, "C:\\Windows\\System32\\wsl.exe --cd \"C:\\\\\""), "got '%s'", out);
    CHECK(profile_command(&wsl, "K:\\\xC3\xA9t\xC3\xA9\\x\"y", out, sizeof(out)));
    CHECKF(!strcmp(out, "C:\\Windows\\System32\\wsl.exe --cd \"K:\\\xC3\xA9t\xC3\xA9\\xy\""), "got '%s'", out);
    CHECK(!profile_command(&wsl, "C:\\My Dir", out, 40));

    Profile cmd = {};
    str_copy(cmd.cmdline, sizeof(cmd.cmdline), "C:\\Windows\\System32\\cmd.exe");
    cmd.kind = PROF_CMD;
    CHECK(profile_command(&cmd, "C:\\My Dir", out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\cmd.exe"));
    CHECK(!profile_command(&cmd, "", out, 10));
}
