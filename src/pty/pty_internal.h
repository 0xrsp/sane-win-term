#pragma once
// Internals shared by the src/pty files (not part of the public contract).
#include "core/types.h"
#include "core/vec.h"
#include "pty/pty.h"
#include <windows.h>
#include <atomic>

namespace sane {

constexpr u32 PTY_MAX_SIZE = 1000;
inline u32 pty_clamp_size(u32 v) { return v < 1 ? 1 : (v > PTY_MAX_SIZE ? PTY_MAX_SIZE : v); }

// Pending input kept per session before it reaches the child; more is dropped (pty_write returns false).
constexpr u32 PTY_MAX_QUEUED_INPUT = 32u << 20;

// ---- pty_local.cpp: a ConPTY session in this process (GUI tabs, and every session inside the broker) ---------
// The child runs elevated when spec->elevated is set (the broker sets it) or this process is elevated: it then gets
// the hardened environment (env_build_block) and an unquoted program path with spaces is refused. No cwd = the
// user's profile directory, never this process's current directory.
struct LocalPty;
LocalPty* local_spawn(const PtySpawn* spec, PtyOutputFn on_output, PtyExitFn on_exit, void* user, char* err, u32 err_cap);
bool local_write(LocalPty* p, const void* data, u32 len);
void local_resize(LocalPty* p, u32 cols, u32 rows);
void local_close(LocalPty* p);
u32 local_pid(const LocalPty* p);
bool local_query_cwd(const LocalPty* p, char* out, u32 cap);

// ---- pty_elevated.cpp: GUI side of the broker connection -------------------------------------------------------
struct RemotePty;
RemotePty* remote_spawn(const PtySpawn* spec, PtyOutputFn on_output, PtyExitFn on_exit, void* user, char* err, u32 err_cap);
bool remote_write(RemotePty* p, const void* data, u32 len);
void remote_resize(RemotePty* p, u32 cols, u32 rows);
void remote_close(RemotePty* p);
u32 remote_pid(const RemotePty* p);
void remote_set_test_exe(const wchar_t* exe);
bool remote_set_broker_exe(const wchar_t* exe);

// ---- pty_env.cpp ------------------------------------------------------------------------------------------------
// Builds a CREATE_UNICODE_ENVIRONMENT block: `base` (a block as returned by GetEnvironmentStringsW) with the UTF-8
// "NAME=value\n" lines of `extras` merged over it (names compared case-insensitively), sorted by name. `elevated`:
// code-injecting variables (COR_PROFILER*, NODE_OPTIONS, BASH_ENV, ...) are dropped from both, and
// NoDefaultCurrentDirectoryInExePath=1 is set.
bool env_build_block(const wchar_t* base, const char* extras, bool elevated, Vec<wchar_t>* out);

// ---- pty_resolve.cpp ----------------------------------------------------------------------------------------------
enum ResolveResult {
    RESOLVE_OK,
    RESOLVE_EMPTY,              // no program name
    RESOLVE_NOT_FOUND,
    RESOLVE_RELATIVE,           // relative path with a directory part (`.\x.exe`, `bin\x`, `C:x`, `\x`)
    RESOLVE_UNQUOTED_SPACES,    // elevated: the program path has spaces and isn't quoted
};
// The program `cmdline` runs, as an absolute path in `out`. A plain name is searched in the absolute entries of
// `dirs` (`;`-separated, in order) with the extensions of `pathext` (`;`-separated); never in the exe directory or
// the current directory. An unquoted absolute path may end at any blank: the longest existing interpretation wins.
ResolveResult resolve_program(const wchar_t* cmdline, const wchar_t* dirs, const wchar_t* pathext, bool elevated,
                              wchar_t* out, u32 cap);
// `dirs` for this process: system directory; Windows directory; PATH. malloc'd (free it), null when out of memory.
wchar_t* resolve_search_dirs();
// `pathext` for this process: the entries of %PATHEXT% that CreateProcessW can start (.COM .EXE .BAT .CMD).
void resolve_pathext(wchar_t* out, u32 cap);

// ---- pty_broker.cpp -----------------------------------------------------------------------------------------------
// Broker command line: exactly `<exe> --pty-broker \\.\pipe\sane-term-<pid>-<32 lowercase hex> <pid> <16 hex>`
// (the GUI's pid and creation FILETIME). `pipe` points into argv.
bool broker_parse_args(int argc, wchar_t** argv, const wchar_t** pipe, u32* gui_pid, u64* gui_created);

// ---- pty_cwd.cpp ------------------------------------------------------------------------------------------------
// Current directory of a 64-bit process from its PEB (handle needs PROCESS_QUERY_LIMITED_INFORMATION | VM_READ).
bool process_query_cwd(HANDLE process, char* out, u32 cap);

// ---- pty_util.cpp -----------------------------------------------------------------------------------------------
// "<prefix>: <system message for code>" (UTF-8, no trailing newline / period).
void win_error_text(const char* prefix, u32 code, char* out, u32 cap);
// Overlapped I/O on a pipe opened with FILE_FLAG_OVERLAPPED. `event` is a manual-reset event owned by the calling
// thread; the operation is cancelled (false) when one of `aborts` (up to 3) gets signaled.
bool pipe_read(HANDLE pipe, void* buf, u32 cap, u32* got, HANDLE event, const HANDLE* aborts, u32 n_aborts);
bool pipe_write_all(HANDLE pipe, const void* data, u32 len, HANDLE event, const HANDLE* aborts, u32 n_aborts);
// Waits for a thread; after `grace_ms`, sets *stop (if given) and keeps cancelling its synchronous I/O until it ends.
void join_thread(HANDLE thread, u32 grace_ms, std::atomic<bool>* stop);
// CreateThread with a small stack reservation; null on failure.
HANDLE start_thread(LPTHREAD_START_ROUTINE fn, void* arg, bool suspended);
// Creation FILETIME of a process (handle needs PROCESS_QUERY_LIMITED_INFORMATION); 0 on failure.
u64 process_creation_time(HANDLE process);

}  // namespace sane
