// Small Win32 helpers for the pty files: error text, overlapped pipe I/O with abort handles, thread start / join.
#include "pty/pty_internal.h"
#include "zc/str.h"
#include <stdio.h>

namespace sane {

void win_error_text(const char* prefix, u32 code, char* out, u32 cap) {
    wchar_t msg[512];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, msg,
                             ARRAY_COUNT(msg), nullptr);
    while (n > 0 && (msg[n - 1] == L'\r' || msg[n - 1] == L'\n' || msg[n - 1] == L' ' || msg[n - 1] == L'.')) --n;
    msg[n] = 0;
    char text[1024];
    if (n) utf8_from_wide_trunc(text, sizeof(text), msg);
    else snprintf(text, sizeof(text), "error %lu", (unsigned long)code);
    out[0] = 0;
    if (prefix && *prefix) {
        str_copy(out, cap, prefix);
        str_append(out, cap, ": ");
    }
    str_append(out, cap, text);
}

// Finishes an overlapped operation started with result `ok`; cancels it when an abort handle fires first.
static bool finish_io(HANDLE h, OVERLAPPED* ov, BOOL ok, const HANDLE* aborts, u32 n_aborts, DWORD* done) {
    *done = 0;
    if (!ok) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        HANDLE waits[4] = { ov->hEvent };
        if (n_aborts > 3) n_aborts = 3;
        for (u32 i = 0; i < n_aborts; ++i) waits[1 + i] = aborts[i];
        const DWORD w = WaitForMultipleObjects(1 + n_aborts, waits, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0) {
            CancelIoEx(h, ov);
            GetOverlappedResult(h, ov, done, TRUE);
            return false;
        }
    }
    return GetOverlappedResult(h, ov, done, FALSE) != 0;
}

bool pipe_read(HANDLE pipe, void* buf, u32 cap, u32* got, HANDLE event, const HANDLE* aborts, u32 n_aborts) {
    OVERLAPPED ov = {};
    ov.hEvent = event;
    ResetEvent(event);
    const BOOL ok = ReadFile(pipe, buf, cap, nullptr, &ov);
    DWORD done = 0;
    const bool r = finish_io(pipe, &ov, ok, aborts, n_aborts, &done);
    *got = r ? (u32)done : 0;
    return r;
}

bool pipe_write_all(HANDLE pipe, const void* data, u32 len, HANDLE event, const HANDLE* aborts, u32 n_aborts) {
    const u8* p = (const u8*)data;
    while (len > 0) {
        OVERLAPPED ov = {};
        ov.hEvent = event;
        ResetEvent(event);
        const BOOL ok = WriteFile(pipe, p, len, nullptr, &ov);
        DWORD done = 0;
        if (!finish_io(pipe, &ov, ok, aborts, n_aborts, &done) || done == 0 || done > len) return false;
        p += done;
        len -= done;
    }
    return true;
}

void join_thread(HANDLE thread, u32 grace_ms, std::atomic<bool>* stop) {
    if (!thread) return;
    if (WaitForSingleObject(thread, grace_ms) == WAIT_OBJECT_0) return;
    if (stop) *stop = true;
    do CancelSynchronousIo(thread);
    while (WaitForSingleObject(thread, 100) == WAIT_TIMEOUT);
}

HANDLE start_thread(LPTHREAD_START_ROUTINE fn, void* arg, bool suspended) {
    const DWORD flags = STACK_SIZE_PARAM_IS_A_RESERVATION | (suspended ? CREATE_SUSPENDED : 0);
    return CreateThread(nullptr, 256 * 1024, fn, arg, flags, nullptr);
}

u64 process_creation_time(HANDLE process) {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
    return ((u64)created.dwHighDateTime << 32) | created.dwLowDateTime;
}

}  // namespace sane
