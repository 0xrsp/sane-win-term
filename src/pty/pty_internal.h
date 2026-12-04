#pragma once
// Internals shared by the src/pty files (not part of the public contract).
#include "core/types.h"
#include "core/vec.h"
#include "pty/pty.h"
#include <windows.h>
#include <atomic>

constexpr u32 PTY_MAX_SIZE = 1000;
inline u32 pty_clamp_size(u32 v) { return v < 1 ? 1 : (v > PTY_MAX_SIZE ? PTY_MAX_SIZE : v); }

// Pending input kept per session before it reaches the child; more is dropped (pty_write returns false).
constexpr u32 PTY_MAX_QUEUED_INPUT = 32u << 20;

// ---- pty_local.cpp: a ConPTY session in this process (GUI tabs, and every session inside the broker) ---------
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

// ---- pty_env.cpp ------------------------------------------------------------------------------------------------
// Builds a CREATE_UNICODE_ENVIRONMENT block: `base` (a block as returned by GetEnvironmentStringsW) with the UTF-8
// "NAME=value\n" lines of `extras` merged over it (names compared case-insensitively), sorted by name.
bool env_build_block(const wchar_t* base, const char* extras, Vec<wchar_t>* out);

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
