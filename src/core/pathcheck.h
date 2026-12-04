#pragma once
// Directory paths that came from a child process (OSC 7 / 9;9) are untrusted, and probing a network path from the UI
// thread leaks credentials (NTLM over SMB / WebDAV) and stalls the window (security review CFG-1 / CFG-9 / TERM-1 /
// GUI-3).
#include "core/types.h"

// A local drive-absolute Windows path "X:\..." ('/' accepted as a separator), normalized into `out`: '\' only,
// repeated separators collapsed, "." / ".." segments resolved (".." above the root fails), upper-case drive letter,
// no trailing '\' except on the root. Rejects anything else: UNC and device forms ("\\", "//", "\\?\", "\\.\",
// "\??\"), drive-relative "X:foo", rooted "\foo", relative paths; control and bidi / format characters, invalid
// UTF-8; the characters Windows forbids in names (" * < > ? | and ':' after the drive); '%' (a saved path would be
// %VAR%-expanded later); segments ending in '.' or ' '; DOS device names (CON, NUL, COM1, LPT1, ...); "@SSL" /
// "DavWWWRoot". Pure string check: no filesystem access.
namespace sane {

bool path_check_local(const char* in, char* out, u32 cap);
// A POSIX absolute path for a WSL tab ("/...", not "//..."), normalized the same way ("/.." stays "/"). Rejects
// backslashes, '"', '%', control and bidi / format characters, invalid UTF-8. Pure.
bool path_check_posix(const char* in, char* out, u32 cap);

// Starts with two separators (UNC "\\host", "//host", "\\?\", "\\.\", mixed "\/") or "\??\". Pure.
bool path_is_network_form(const char* p);
// path_is_network_form of the full path (GetFullPathNameW, string-only), or its drive is a mapped network drive
// (GetDriveTypeW == DRIVE_REMOTE). Such paths are never probed synchronously.
bool path_may_be_remote(const char* p);
// The drive of a path_check_local result is a local one (fixed, removable, CD, RAM disk): not remote, not missing.
bool path_drive_is_local(const char* checked);
// UI-thread folder check: false for an empty path, true without touching the filesystem when path_may_be_remote
// ("unknown, assume it's there"), else path_is_dir.
bool path_dir_ok_nonblocking(const char* p);

}  // namespace sane
