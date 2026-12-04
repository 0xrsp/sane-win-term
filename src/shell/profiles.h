#pragma once
// Shell profiles (DESIGN.md §6): built-ins detected on this machine + custom ones from the config. Admin is a launch
// flag, not a profile property. Owner: agent C (config + shells).
#include "core/types.h"
#include "config/config.h"

namespace sane {

constexpr u32 PROFILE_MAX = 48;

enum ProfileKind : u8 { PROF_CMD, PROF_POWERSHELL, PROF_PWSH, PROF_GIT_BASH, PROF_WSL, PROF_CUSTOM };

// Something wrong with a custom profile's command line (shown on the Profiles page).
enum ProfileIssue : u8 {
    PROF_ISSUE_NONE,
    PROF_ISSUE_UNQUOTED,        // the program path may contain spaces but isn't quoted: Windows may run a prefix
    PROF_ISSUE_TOO_LONG,        // too long after expanding %VARS%: the profile can't start (cmdline is empty)
};

struct Profile {
    char id[CFG_ID_MAX];        // "cmd", "powershell", "pwsh", "git-bash", "wsl", "custom:<name>"
    char name[CFG_NAME_MAX];    // "Command Prompt", "Windows PowerShell", ...
    char cmdline[CFG_CMD_MAX];  // full command line, %VARS% expanded; empty = can't start (see issue)
    char env[CFG_ENV_MAX];      // extra environment lines ("NAME=value\n...")
    u8 kind;                    // ProfileKind
    u8 issue;                   // ProfileIssue (custom profiles)
    bool per_user;              // built-in found in a per-user location (HKCU, %LocalAppData%, user PATH)
};

struct ProfileList {
    Profile items[PROFILE_MAX];
    u32 count;
};

// Built-ins present on this machine (in the DESIGN.md §6 order), then the config's custom profiles.
void profiles_build(ProfileList* out, const Config* cfg);
// By id (case-insensitive); null when missing.
const Profile* profiles_find(const ProfileList* list, const char* id);
// The default profile of the config, else the first one (null only when the list is empty).
const Profile* profiles_default(const ProfileList* list, const Config* cfg);

// The command line to start `p` in `dir` (UTF-8; dir may be empty): most profiles just use the process start
// directory, WSL adds `--cd "<dir>"`. Returns false when it doesn't fit or the profile has no command line.
bool profile_command(const Profile* p, const char* dir, char* out, u32 cap);
// One line for the Profiles page about p->issue; null when there is none.
const char* profile_issue_text(const Profile* p);

// `path` as one command-line token: wrapped in double quotes when it contains spaces / tabs and isn't quoted yet.
// Returns false when it doesn't fit.
bool shell_quote_path(const char* path, char* out, u32 cap);
// A custom command line whose program is unquoted and may contain spaces ("D:\My Tools\nu.exe -l"): CreateProcess
// would try "D:\My.exe" first. Quotes the longest whitespace-delimited prefix that is an existing local file (also
// with ".exe" added), else the shortest one ending in .exe / .cmd / .bat (when the first word doesn't). Returns
// PROF_ISSUE_UNQUOTED (out = cmd unchanged) when the first word looks like the start of a path but nothing could be
// resolved, or the quoted line doesn't fit; PROF_ISSUE_NONE otherwise.
u8 shell_quote_program(const char* cmd, char* out, u32 cap);

// Detection pieces (exposed for tests). Only trusted locations: the system directory, the Program Files known
// folder, HKLM; then per-user ones (HKCU, %LocalAppData%, absolute user PATH entries), reported through *per_user.
bool shell_system_exe(const char* name, char* out, u32 cap);    // <GetSystemDirectoryW>\<name>, when it exists
bool shell_find_git_bash(char* out, u32 cap, bool* per_user = nullptr);    // path of <Git>\bin\bash.exe
bool shell_find_pwsh(char* out, u32 cap, bool* per_user = nullptr);        // newest <Program Files>\PowerShell\*\pwsh.exe, or PATH
// `name` in the first absolute PATH directory that has it (relative entries such as "." are skipped: they'd resolve
// against the GUI's current directory). *per_user unless it lies in Program Files or the Windows directory.
bool shell_find_on_path(const char* name, char* out, u32 cap, bool* per_user = nullptr);

}  // namespace sane
