#pragma once
// Child processes behind a pseudo console (DESIGN.md §5): local ConPTY sessions, and admin sessions hosted by an
// elevated broker that lives only while an admin session runs (each new broker means a new UAC prompt).
// Owner: agent B (pty).
//
// Threading: callbacks run on internal threads (never the caller's). For one Pty, on_output calls are serialized
// and in order; on_exit is the last callback and runs exactly once (also when the spawn fails asynchronously).
// After pty_close returns, no callback for that Pty is running or will run.
#include "core/types.h"

namespace sane {

struct Pty;     // opaque

struct PtySpawn {
    const char* cmdline;    // UTF-8 command line (exe + arguments), as for CreateProcessW. The program is an absolute
                            // path (quote it when it has spaces; elevated sessions require that) or a plain name
                            // searched in System32, the Windows directory and the absolute PATH entries only
    const char* cwd;        // UTF-8 start directory; null / empty = %USERPROFILE% (never this process's directory)
    const char* env;        // extra environment, UTF-8 "NAME=value\n..." lines merged over the inherited environment;
                            // null / empty = none. Elevated sessions drop code-injecting variables (NODE_OPTIONS,
                            // COR_PROFILER*, BASH_ENV, ...) and get NoDefaultCurrentDirectoryInExePath=1
    u32 cols, rows;         // initial size (clamped to [1, 1000])
    bool elevated;          // run as administrator (broker; local when this process is already elevated)
};

// Bytes written by the child (VT output). `data` is only valid during the call.
typedef void (*PtyOutputFn)(void* user, const u8* data, u32 len);
// The child ended (`exit_code`), or the session failed (`error` non-null, UTF-8: spawn error, UAC declined, broker
// gone, ...; exit_code is then 0xFFFFFFFF).
typedef void (*PtyExitFn)(void* user, u32 exit_code, const char* error);

// Starts the child. Local spawns fail synchronously: returns null and fills `err` (UTF-8). Elevated spawns return
// a Pty immediately and report a failure later through on_exit.
Pty* pty_spawn(const PtySpawn* spec, PtyOutputFn on_output, PtyExitFn on_exit, void* user, char* err, u32 err_cap);

// Input to the child (keyboard bytes). Thread-safe; never blocks the UI for long (queued for elevated sessions).
// Returns false when the session has ended.
bool pty_write(Pty* p, const void* data, u32 len);

// New size in cells. Thread-safe.
void pty_resize(Pty* p, u32 cols, u32 rows);

// Ends the session: terminates the child if it still runs (its process tree via the pseudo console), waits for the
// callbacks to finish, frees everything. Safe to call from any thread except inside this Pty's own callbacks.
// If on_exit hasn't run yet it runs during pty_close (on an internal thread; don't hold a lock it needs).
void pty_close(Pty* p);

// Process id of the child (0 while an elevated spawn is pending or after it failed).
u32 pty_pid(const Pty* p);
bool pty_is_elevated(const Pty* p);

// Current directory of the child process (PEB read; local, non-elevated-mismatch sessions only). UTF-8.
// Returns false when unknown (elevated child from a non-elevated GUI, process gone, ...).
bool pty_query_cwd(const Pty* p, char* out, u32 cap);

// True when this process runs elevated (admin token, not filtered).
bool pty_process_elevated();

// Entry point of the elevated broker: the exe calls it (before any UI) when the command line contains
// "--pty-broker"; `argv` / `argc` are the full CommandLineToArgvW result. Returns the process exit code.
int pty_broker_main(int argc, wchar_t** argv);

// The exe started elevated as the broker (it must hand "--pty-broker" command lines to pty_broker_main): `exe` (an
// absolute path), or this process's exe when null / empty. False (unchanged) when the path is too long.
bool pty_set_broker_exe(const wchar_t* exe);

// Tests: start the broker with CreateProcess (not elevated, no UAC prompt) instead of ShellExecuteEx "runas" for
// elevated spawns of this process. `exe` = the GUI exe that understands --pty-broker (null = this exe).
void pty_test_broker_without_uac(const wchar_t* exe);

}  // namespace sane
