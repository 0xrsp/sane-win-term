// Config file location, load (an unreadable file is moved aside, never overwritten) and atomic save.
#define _CRT_RAND_S
#include "config/config.h"
#include "zc/str.h"
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

namespace sane {

namespace {
constexpr u64 CONFIG_FILE_MAX = 1 * MiB;    // a real config is a few KiB; anything bigger is not ours
constexpr u32 WPATH_MAX = 4096;
constexpr u32 NOTE_MAX = 2048;
// FOLDERID_RoamingAppData, defined here so no uuid.lib is needed.
const GUID ROAMING_APP_DATA = { 0x3EB685DB, 0x65F9, 0x4CF6, { 0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D } };
}  // namespace

static char s_note[NOTE_MAX];
static wchar_t s_no_save[WPATH_MAX];    // a config that couldn't be read nor moved aside: never written this run

const char* config_portable_note() { return s_note[0] ? s_note : nullptr; }

static void note_add(const char* text) {
    if (s_note[0]) str_append(s_note, sizeof(s_note), "\n");
    str_append(s_note, sizeof(s_note), text);
}

static bool file_exists(const wchar_t* path) {
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

void config_default_path(wchar_t* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    wchar_t exe[WPATH_MAX];
    const DWORD n = GetModuleFileNameW(nullptr, exe, WPATH_MAX);
    if (n > 0 && n < WPATH_MAX) {
        wchar_t* slash = wcsrchr(exe, L'\\');
        if (slash) {
            slash[1] = 0;
            if (wcscat_s(exe, L"sane-term.ini") == 0 && file_exists(exe)) {
                char why[256];
                if (config_portable_ini_ok(exe, why, sizeof(why))) {
                    wcsncpy_s(out, cap, exe, _TRUNCATE);
                    return;
                }
                char msg[512];
                snprintf(msg, sizeof(msg),
                         "Ignored sane-term.ini next to sane-term.exe: %s. Settings are read from and saved to "
                         "%%APPDATA%%\\sane-term\\sane-term.ini instead.", why);
                note_add(msg);
            }
        }
    }
    PWSTR appdata = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(ROAMING_APP_DATA, KF_FLAG_DEFAULT, nullptr, &appdata)) && appdata) {
        _snwprintf_s(out, cap, _TRUNCATE, L"%s\\sane-term\\sane-term.ini", appdata);
    }
    CoTaskMemFree(appdata);
}

// Text we can parse: no NUL bytes (a UTF-16 file, or not text at all).
static bool looks_like_ini(const char* text, u64 len) {
    for (u64 i = 0; i < len; ++i)
        if (!text[i]) return false;
    return true;
}

// Moves an unreadable config to "<path>.bad-<yyyymmdd-hhmmss>[-n]" and leaves a note; when that fails, saving to
// `path` is refused for the rest of the run.
static void set_aside(const wchar_t* path, const char* reason) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t bad[WPATH_MAX];
    bool moved = false;
    for (u32 i = 1; i <= 9 && !moved; ++i) {
        const int n = i == 1 ? _snwprintf_s(bad, WPATH_MAX, _TRUNCATE, L"%s.bad-%04u%02u%02u-%02u%02u%02u", path, t.wYear,
                                            t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond)
                             : _snwprintf_s(bad, WPATH_MAX, _TRUNCATE, L"%s.bad-%04u%02u%02u-%02u%02u%02u-%u", path,
                                            t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, i);
        if (n < 0) break;
        moved = MoveFileExW(path, bad, MOVEFILE_WRITE_THROUGH) != 0;     // never replaces an existing file
        if (!moved && GetLastError() != ERROR_ALREADY_EXISTS && GetLastError() != ERROR_FILE_EXISTS) break;
    }
    char path8[1024], msg[NOTE_MAX];
    utf8_from_wide_trunc(path8, sizeof(path8), path);
    if (moved) {
        char bad8[1024];
        utf8_from_wide_trunc(bad8, sizeof(bad8), bad);
        snprintf(msg, sizeof(msg), "The settings file %s could not be read (%s). It was moved to %s; the defaults are used.",
                 path8, reason, bad8);
    } else {
        wcsncpy_s(s_no_save, path, _TRUNCATE);
        snprintf(msg, sizeof(msg),
                 "The settings file %s could not be read (%s). The defaults are used and changes are not saved until "
                 "sane-term restarts.", path8, reason);
    }
    note_add(msg);
}

bool config_load(Config* c, const wchar_t* path) {
    config_defaults(c);
    if (!path || !path[0]) return false;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return false;     // first run
        const DWORD a = GetFileAttributesW(path);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return false;  // saving fails as well
        char reason[64];
        snprintf(reason, sizeof(reason), "error %lu opening it", e);
        set_aside(path, reason);
        return false;
    }
    LARGE_INTEGER size = {};
    const char* reason = nullptr;
    if (!GetFileSizeEx(f, &size) || size.QuadPart < 0) reason = "can't get its size";
    else if ((u64)size.QuadPart > CONFIG_FILE_MAX) reason = "larger than 1 MiB";
    char* text = reason ? nullptr : (char*)malloc((size_t)size.QuadPart + 1);
    if (!reason && !text) reason = "out of memory";
    DWORD got = 0;
    if (!reason && (!ReadFile(f, text, (DWORD)size.QuadPart, &got, nullptr) || got != (DWORD)size.QuadPart))
        reason = "read error";
    if (!reason && !looks_like_ini(text, got)) reason = "not a UTF-8 text file";
    CloseHandle(f);
    if (!reason) config_parse(c, text, got);
    free(text);
    if (reason) set_aside(path, reason);
    return !reason;
}

// Creates every missing folder above the file `path`.
static void create_parent_dirs(const wchar_t* path) {
    wchar_t dir[WPATH_MAX];
    if (wcsncpy_s(dir, path, _TRUNCATE) != 0) return;
    wchar_t* last = wcsrchr(dir, L'\\');
    if (!last) return;
    *last = 0;
    if (GetFileAttributesW(dir) != INVALID_FILE_ATTRIBUTES) return;
    for (wchar_t* p = dir; *p; ++p) {
        if (*p != L'\\' || p == dir || p[-1] == L':' || p[-1] == L'\\') continue;
        *p = 0;
        CreateDirectoryW(dir, nullptr);
        *p = L'\\';
    }
    CreateDirectoryW(dir, nullptr);
}

// A new file "<path>.<random>.tmp": CREATE_NEW never opens what's already there, and with FILE_FLAG_OPEN_REPARSE_POINT
// a planted link at that name is not followed either.
static HANDLE create_temp(const wchar_t* path, wchar_t* tmp, u32 cap) {
    for (u32 attempt = 0; attempt < 16; ++attempt) {
        unsigned int r1 = 0, r2 = 0;
        if (rand_s(&r1) != 0 || rand_s(&r2) != 0) {
            r1 = GetTickCount() ^ (attempt * 0x9E3779B9u);
            r2 = GetCurrentProcessId();
        }
        if (_snwprintf_s(tmp, cap, _TRUNCATE, L"%s.%08x%08x.tmp", path, r1, r2) < 0) return INVALID_HANDLE_VALUE;
        HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (f != INVALID_HANDLE_VALUE) return f;
        if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    return INVALID_HANDLE_VALUE;
}

bool config_save(const Config* c, const wchar_t* path) {
    if (!path || !path[0]) return false;
    if (s_no_save[0] && CompareStringOrdinal(path, -1, s_no_save, -1, TRUE) == CSTR_EQUAL) return false;
    Vec<char> text = {};
    if (!config_write(c, &text)) {
        vec_free(&text);
        return false;
    }
    create_parent_dirs(path);
    bool ok = false;
    wchar_t tmp[WPATH_MAX];
    HANDLE f = create_temp(path, tmp, WPATH_MAX);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        ok = WriteFile(f, text.data, text.count, &wrote, nullptr) && wrote == text.count && FlushFileBuffers(f);
        CloseHandle(f);
        ok = ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) DeleteFileW(tmp);
    }
    vec_free(&text);
    return ok;
}

}  // namespace sane
