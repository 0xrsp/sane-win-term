// Config file location, load (an unreadable file is moved aside, never overwritten) and atomic save. The file work is
// libzcomms: zc/appdirs.h (portable ini rule), zc/filetrust.h, zc/fileio.h (set-aside load, atomic write).
#include "config/config.h"
#include "zc/appdirs.h"
#include "zc/fileio.h"
#include "zc/filetrust.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

namespace sane {

namespace {
constexpr u64 CONFIG_FILE_MAX = 1 * MiB;    // a real config is a few KiB; anything bigger is not ours
constexpr u32 WPATH_MAX = 4096;
constexpr u32 NOTE_MAX = 2048;
}  // namespace

static char s_note[NOTE_MAX];
static wchar_t s_no_save[WPATH_MAX];    // a config that couldn't be read nor moved aside: never written this run

const char* config_portable_note() { return s_note[0] ? s_note : nullptr; }

static void note_add(const char* text) {
    if (s_note[0]) str_append(s_note, sizeof(s_note), "\n");
    str_append(s_note, sizeof(s_note), text);
}

bool config_portable_ini_ok(const wchar_t* path, char* why, u32 cap) {
    if (why && cap) why[0] = 0;
    char path8[PATH_CAP];
    if (!path || !path[0]) {
        if (why) str_copy(why, cap, "no path");
        return false;
    }
    if (!utf8_from_wide(path8, sizeof(path8), path)) {     // too long, or not convertible: never trusted
        if (why) str_copy(why, cap, "the path is too long");
        return false;
    }
    return file_trust_ok(path8, FILETRUST_ALL, why, cap);
}

void config_default_path(wchar_t* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    AppIni ini;
    app_ini_path("sane-term", "sane-term.ini", 0, filetrust_portable_check, nullptr, &ini);
    if (ini.rejected) {
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "Ignored sane-term.ini next to sane-term.exe: %s. Settings are read from and saved to "
                 "%%APPDATA%%\\sane-term\\sane-term.ini instead.", ini.why);
        note_add(msg);
    }
    wide_from_utf8(out, cap, ini.path);     // "" when it doesn't fit
}

bool config_load(Config* c, const wchar_t* path) {
    config_defaults(c);
    if (!path || !path[0]) return false;
    char path8[PATH_CAP];
    if (!utf8_from_wide(path8, sizeof(path8), path)) return false;
    FileLoad l = {};
    char msg[NOTE_MAX];
    switch (file_load_or_set_aside(path8, CONFIG_FILE_MAX, file_check_text, nullptr, &l)) {
    case FILE_LOAD_OK:
        config_parse(c, l.data, l.len);
        free(l.data);
        return true;
    case FILE_LOAD_SET_ASIDE:
        snprintf(msg, sizeof(msg), "The settings file %s could not be read (%s). It was moved to %s; the defaults are used.",
                 path8, l.reason, l.moved_to);
        note_add(msg);
        return false;
    case FILE_LOAD_STUCK:
        wcsncpy_s(s_no_save, path, _TRUNCATE);
        snprintf(msg, sizeof(msg),
                 "The settings file %s could not be read (%s). The defaults are used and changes are not saved until "
                 "sane-term restarts.", path8, l.reason);
        note_add(msg);
        return false;
    default: return false;     // missing (first run) or a folder in the way (saving fails as well)
    }
}

bool config_save(const Config* c, const wchar_t* path) {
    if (!path || !path[0]) return false;
    if (s_no_save[0] && CompareStringOrdinal(path, -1, s_no_save, -1, TRUE) == CSTR_EQUAL) return false;
    char path8[PATH_CAP];
    if (!utf8_from_wide(path8, sizeof(path8), path)) return false;
    Vec<char> text = {};
    const bool ok = config_write(c, &text) && file_write_atomic_ex(path8, text.data, text.count, ATOMIC_DEFAULT, nullptr, 0);
    vec_free(&text);
    return ok;
}

}  // namespace sane
