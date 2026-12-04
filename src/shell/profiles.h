#pragma once
// Shell profiles (DESIGN.md §6): built-ins detected on this machine + custom ones from the config. Admin is a launch
// flag, not a profile property. Owner: agent C (config + shells).
#include "core/types.h"
#include "config/config.h"

constexpr u32 PROFILE_MAX = 48;

enum ProfileKind : u8 { PROF_CMD, PROF_POWERSHELL, PROF_PWSH, PROF_GIT_BASH, PROF_WSL, PROF_CUSTOM };

struct Profile {
    char id[CFG_ID_MAX];        // "cmd", "powershell", "pwsh", "git-bash", "wsl", "custom:<name>"
    char name[CFG_NAME_MAX];    // "Command Prompt", "Windows PowerShell", ...
    char cmdline[CFG_CMD_MAX];  // full command line, %VARS% expanded
    char env[CFG_ENV_MAX];      // extra environment lines ("NAME=value\n...")
    u8 kind;                    // ProfileKind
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
// directory, WSL adds `--cd "<dir>"`. Returns false when it doesn't fit.
bool profile_command(const Profile* p, const char* dir, char* out, u32 cap);

// `path` as one command-line token: wrapped in double quotes when it contains spaces / tabs and isn't quoted yet.
// Returns false when it doesn't fit.
bool shell_quote_path(const char* path, char* out, u32 cap);

// Detection pieces (exposed for tests).
bool shell_find_git_bash(char* out, u32 cap);   // path of <Git>\bin\bash.exe
bool shell_find_pwsh(char* out, u32 cap);       // path of pwsh.exe (newest under %ProgramFiles%\PowerShell, or PATH)
