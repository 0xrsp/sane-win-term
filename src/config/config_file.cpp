// Config file location, load and atomic save.
#include "config/config.h"
#include <windows.h>
#include <shlobj.h>
#include <stdlib.h>
#include <wchar.h>

namespace {
constexpr u64 CONFIG_FILE_MAX = 1 * MiB;    // a real config is a few KiB; anything bigger is not ours
constexpr u32 WPATH_MAX = 4096;
// FOLDERID_RoamingAppData, defined here so no uuid.lib is needed.
const GUID ROAMING_APP_DATA = { 0x3EB685DB, 0x65F9, 0x4CF6, { 0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D } };
}  // namespace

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
                wcsncpy_s(out, cap, exe, _TRUNCATE);
                return;
            }
        }
    }
    PWSTR appdata = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(ROAMING_APP_DATA, KF_FLAG_DEFAULT, nullptr, &appdata)) && appdata) {
        _snwprintf_s(out, cap, _TRUNCATE, L"%s\\sane-term\\sane-term.ini", appdata);
    }
    CoTaskMemFree(appdata);
}

bool config_load(Config* c, const wchar_t* path) {
    config_defaults(c);
    if (!path || !path[0]) return false;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart >= 0 && (u64)size.QuadPart <= CONFIG_FILE_MAX;
    char* text = ok ? (char*)malloc((size_t)size.QuadPart + 1) : nullptr;
    DWORD got = 0;
    ok = ok && text && ReadFile(f, text, (DWORD)size.QuadPart, &got, nullptr);
    CloseHandle(f);
    if (ok) config_parse(c, text, got);
    free(text);
    return ok;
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

bool config_save(const Config* c, const wchar_t* path) {
    if (!path || !path[0]) return false;
    wchar_t tmp[WPATH_MAX];
    if (_snwprintf_s(tmp, WPATH_MAX, _TRUNCATE, L"%s.tmp", path) < 0) return false;
    Vec<char> text = {};
    if (!config_write(c, &text)) {
        vec_free(&text);
        return false;
    }
    create_parent_dirs(path);
    bool ok = false;
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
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
