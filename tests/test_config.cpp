#include "config/config.h"
#include "zc/str.h"
#include "test.h"
#include <windows.h>
#include <sddl.h>
#include <stdio.h>
#include <string.h>

using namespace sane;

static void parse_str(Config* c, const char* text) {
    config_defaults(c);
    config_parse(c, text, strlen(text));
}

static bool configs_equal(const Config* a, const Config* b) { return memcmp(a, b, sizeof(Config)) == 0; }

TEST(test_config_defaults, "config: defaults") {
    Config c;
    config_defaults(&c);
    CHECK(!strcmp(c.default_profile, "cmd"));
    CHECK(!c.default_admin);
    CHECK(c.default_dir[0] == 0);
    CHECK(c.font_size == 15.0f);
    CHECK(c.ui_scale == 1.0f);
    CHECK(!strcmp(c.scheme, "campbell"));
    CHECK(!strcmp(c.theme, "system"));
    CHECK(c.scrollback == 10000);
    CHECK(!c.copy_on_select);
    CHECK(c.close_on_exit == CLOSE_CLEAN);
    CHECK(c.check_for_updates && c.skip_update_tag[0] == 0);
    CHECK(c.bookmark_count == 0 && c.custom_count == 0 && c.startup_count == 0 && !c.has_placement);
}

TEST(test_config_parse_example, "config: parse the DESIGN.md example") {
    const char* text =
        "[General]\n"
        "DefaultProfile=cmd\n"
        "DefaultAdmin=0\n"
        "DefaultDir=C:\\Users\\me          ; empty = %USERPROFILE%\n"
        "Scrollback=10000\n"
        "FontSize=15\n"
        "Scheme=campbell\n"
        "Theme=system\n"
        "CopyOnSelect=0\n"
        "CloseOnExit=clean               ; always | clean | never\n"
        "Window=100,100,1200,750,0\n"
        "\n"
        "[Bookmark]\n"
        "Name=Source\n"
        "Path=K:\\source\n"
        "\n"
        "[Profile]\n"
        "Name=Python\n"
        "Command=py.exe -q\n"
        "Env=PYTHONUTF8=1\n";
    Config c;
    parse_str(&c, text);
    CHECK(!strcmp(c.default_profile, "cmd"));
    CHECKF(!strcmp(c.default_dir, "C:\\Users\\me"), "dir '%s'", c.default_dir);
    CHECK(c.scrollback == 10000 && c.font_size == 15.0f);
    CHECK(c.close_on_exit == CLOSE_CLEAN);
    CHECK(c.has_placement && c.win_x == 100 && c.win_y == 100 && c.win_w == 1200 && c.win_h == 750 && !c.maximized);
    CHECK(c.bookmark_count == 1);
    CHECK(!strcmp(c.bookmarks[0].name, "Source") && !strcmp(c.bookmarks[0].path, "K:\\source"));
    CHECK(c.custom_count == 1);
    CHECK(!strcmp(c.customs[0].name, "Python") && !strcmp(c.customs[0].cmdline, "py.exe -q"));
    CHECK(!strcmp(c.customs[0].env, "PYTHONUTF8=1"));
}

static void fill_config(Config* c) {
    config_defaults(c);
    str_copy(c->default_profile, sizeof(c->default_profile), "custom:Py thon");
    c->default_admin = true;
    str_copy(c->default_dir, sizeof(c->default_dir), "%USERPROFILE%\\Donn\xC3\xA9" "es");
    c->font_size = 13.5f;
    c->ui_scale = 1.25f;
    str_copy(c->scheme, sizeof(c->scheme), "one-half-dark");
    str_copy(c->theme, sizeof(c->theme), "dark");
    c->scrollback = 2500;
    c->copy_on_select = true;
    c->close_on_exit = CLOSE_NEVER;
    c->check_for_updates = false;
    str_copy(c->skip_update_tag, sizeof(c->skip_update_tag), "v0.3.0");
    c->has_placement = true;
    c->win_x = -8;
    c->win_y = 20;
    c->win_w = 1400;
    c->win_h = 900;
    c->maximized = true;
    CHECK(config_add_bookmark(c, "Source", "K:\\source"));
    CHECK(config_add_bookmark(c, "", "C:\\\xE3\x83\x97\xE3\x83\xAD\xE3\x82\xB8\xE3\x82\xA7\xE3\x82\xAF\xE3\x83\x88"));
    CHECK(config_add_bookmark(c, "  a ; b # c ", "C:\\odd ;dir #x"));
    CHECK(config_add_bookmark(c, "\"quoted\"", "D:\\"));
    c->custom_count = 2;
    str_copy(c->customs[0].name, sizeof(c->customs[0].name), "Py thon");
    str_copy(c->customs[0].cmdline, sizeof(c->customs[0].cmdline), "\"C:\\Program Files\\Python\\py.exe\" -q ; # x");
    str_copy(c->customs[0].env, sizeof(c->customs[0].env), "PYTHONUTF8=1\nPATH=C:\\x;%PATH%\nB=two words");
    str_copy(c->customs[1].name, sizeof(c->customs[1].name), "\xC3\xA9tude");
    str_copy(c->customs[1].cmdline, sizeof(c->customs[1].cmdline), "cmd.exe /k echo \xC3\xA9");
    CHECK(config_add_startup_tab(c, "cmd", false, "C:\\Windows"));
    CHECK(config_add_startup_tab(c, "custom:Py thon", true, "D:\\\xC3\x89t\xC3\xA9 ; # x"));
    CHECK(config_add_startup_tab(c, "git-bash", false, ""));
}

TEST(test_config_round_trip, "config: write -> parse round trip") {
    Config a, b;
    fill_config(&a);
    Vec<char> text = {};
    CHECK(config_write(&a, &text));
    CHECK(text.count > 0 && text.data[text.count] == 0);
    parse_str(&b, text.data);
    CHECK(configs_equal(&a, &b));
    if (!configs_equal(&a, &b) || g_verbose) printf("%s\n", text.data);
    CHECK(b.bookmark_count == 4 && b.custom_count == 2 && b.startup_count == 3);
    CHECK(!strcmp(b.startup_tabs[1].dir, "D:\\\xC3\x89t\xC3\xA9 ; # x") && b.startup_tabs[1].admin);
    CHECK(b.startup_tabs[2].dir[0] == 0 && !b.startup_tabs[2].admin);
    CHECKF(!strcmp(b.bookmarks[2].name, "  a ; b # c "), "name '%s'", b.bookmarks[2].name);
    CHECK(!strcmp(b.bookmarks[3].name, "\"quoted\""));
    CHECK(!strcmp(b.customs[0].env, a.customs[0].env));

    // Deterministic: the same config writes the same text.
    Vec<char> again = {};
    CHECK(config_write(&b, &again));
    CHECK(again.count == text.count && !memcmp(again.data, text.data, text.count));
    vec_free(&text);
    vec_free(&again);

    // Defaults round trip too (no placement line).
    config_defaults(&a);
    CHECK(config_write(&a, &text));
    CHECK(strstr(text.data, "[General]\r\nDefaultProfile=cmd\r\n") == text.data);
    CHECK(!strstr(text.data, "Window="));
    CHECK(!strstr(text.data, "SkipUpdateTag="));
    CHECK(!strstr(text.data, "[StartupTab]"));
    parse_str(&b, text.data);
    CHECK(configs_equal(&a, &b));
    vec_free(&text);
}

TEST(test_config_invalid, "config: invalid values keep the old value") {
    Config c;
    parse_str(&c,
              "[General]\n"
              "DefaultProfile=\n"
              "DefaultAdmin=maybe\n"
              "Scrollback=lots\n"
              "FontSize=big\n"
              "FontSize=12px\n"
              "UiScale=\n"
              "UiScale=large\n"
              "UiScale=125%\n"
              "UiScale=nan\n"
              "Scheme=\n"
              "Theme=   ; nothing\n"
              "CopyOnSelect=2\n"
              "CloseOnExit=sometimes\n"
              "CheckForUpdates=maybe\n"
              "Window=1,2,3\n"
              "Window=1,2,0,5\n"
              "Window=a,b,c,d\n"
              "Unknown=1\n"
              "no equals sign\n"
              "[Nonsense]\n"
              "FontSize=30\n");
    Config d;
    config_defaults(&d);
    CHECK(configs_equal(&c, &d));

    // Values that are valid in other spellings.
    parse_str(&c, "[General]\nDefaultAdmin=true\nCopyOnSelect=yes\nCloseOnExit=ALWAYS\nWindow=1, 2, 300, 400\n");
    CHECK(c.default_admin && c.copy_on_select && c.close_on_exit == CLOSE_ALWAYS);
    CHECK(c.has_placement && c.win_w == 300 && c.win_h == 400 && !c.maximized);
}

TEST(test_config_clamp, "config: clamping") {
    Config c;
    parse_str(&c, "[General]\nFontSize=2\nScrollback=999999\n");
    CHECK(c.font_size == 6.0f && c.scrollback == 100000);
    parse_str(&c, "[General]\nFontSize=100.5\nScrollback=-5\n");
    CHECK(c.font_size == 72.0f && c.scrollback == 0);
    parse_str(&c, "[General]\nFontSize=11.25\nScrollback=0\n");
    CHECK(c.font_size == 11.25f && c.scrollback == 0);

    // Interface zoom: 75 %..200 %, whole percent.
    parse_str(&c, "[General]\nUiScale=0.5\n");
    CHECK(c.ui_scale == 0.75f);
    parse_str(&c, "[General]\nUiScale=3\n");
    CHECK(c.ui_scale == 2.0f);
    parse_str(&c, "[General]\nUiScale=-1\n");
    CHECK(c.ui_scale == 0.75f);
    parse_str(&c, "[General]\nUiScale=1.5\n");
    CHECK(c.ui_scale == 1.5f);
    parse_str(&c, "[General]\nUiScale=1.104\n");
    CHECKF(c.ui_scale == 1.1f, "ui_scale %f", (double)c.ui_scale);
    parse_str(&c, "[General]\nUiScale=0.90\n");
    CHECK(c.ui_scale == 0.9f);

    // Two decimals in the file, and every value the UI offers reads back exactly.
    const f32 zooms[] = { 0.75f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f };
    for (f32 z : zooms) {
        Config a, b;
        config_defaults(&a);
        a.ui_scale = z;
        Vec<char> text = {};
        CHECK(config_write(&a, &text));
        parse_str(&b, text.data);
        CHECKF(configs_equal(&a, &b), "ui_scale %f", (double)z);
        vec_free(&text);
    }
    config_defaults(&c);
    Vec<char> text = {};
    CHECK(config_write(&c, &text));
    CHECK(strstr(text.data, "\r\nUiScale=1.00\r\n") != nullptr);
    vec_free(&text);
}

TEST(test_config_syntax, "config: comments, BOM, CRLF, case, spaces") {
    Config c;
    parse_str(&c,
              "\xEF\xBB\xBF; leading comment\r\n"
              "# another\r\n"
              "  [ general ]  \r\n"
              "  fontsize  =  20  \r\n"
              "DEFAULTDIR = K:\\source # trailing\r\n"
              "scheme=one-half-light\r\n"
              "\r\n"
              "[BOOKMARK]\r\n"
              "path = C:\\a#b;c\r\n"
              "[bookmark]\r\n"
              "NAME=no path, dropped\r\n"
              "[Profile]\r\n"
              "name=Bash\r\n"
              "COMMAND = bash -c \"echo a ; echo b\" # not a comment  \r\n"
              "env = A=1; B=2;C=x;y\r\n"
              "[Profile]\r\n"
              "Name=no command, dropped\r\n");
    CHECK(c.font_size == 20.0f);
    CHECKF(!strcmp(c.default_dir, "K:\\source"), "dir '%s'", c.default_dir);
    CHECK(!strcmp(c.scheme, "one-half-light"));
    CHECK(c.bookmark_count == 1 && !strcmp(c.bookmarks[0].path, "C:\\a#b;c"));
    CHECK(c.custom_count == 1);
    CHECKF(!strcmp(c.customs[0].cmdline, "bash -c \"echo a ; echo b\" # not a comment"), "cmd '%s'", c.customs[0].cmdline);
    CHECKF(!strcmp(c.customs[0].env, "A=1\nB=2\nC=x;y"), "env '%s'", c.customs[0].env);

    // LF only and no final newline.
    parse_str(&c, "[General]\nScrollback=42");
    CHECK(c.scrollback == 42);
}

TEST(test_config_list_max, "config: lists stop at their maximum") {
    Vec<char> text = {};
    char line[128];
    for (u32 i = 0; i < BOOKMARK_MAX + 6; ++i) {
        const int n = snprintf(line, sizeof(line), "[Bookmark]\nPath=C:\\dir%u\n", i);
        vec_append(&text, line, (u32)n);
    }
    for (u32 i = 0; i < CUSTOM_PROFILE_MAX + 5; ++i) {
        const int n = snprintf(line, sizeof(line), "[Profile]\nName=p%u\nCommand=cmd.exe\n", i);
        vec_append(&text, line, (u32)n);
    }
    Config c;
    config_defaults(&c);
    config_parse(&c, text.data, text.count);
    CHECK(c.bookmark_count == BOOKMARK_MAX);
    CHECK(!strcmp(c.bookmarks[BOOKMARK_MAX - 1].path, "C:\\dir63"));
    CHECK(c.custom_count == CUSTOM_PROFILE_MAX);
    CHECK(!strcmp(c.customs[CUSTOM_PROFILE_MAX - 1].name, "p31"));
    CHECK(!config_add_bookmark(&c, "", "C:\\another"));
    vec_free(&text);

    // Over-long values are truncated, never overflow.
    char big[3000];
    memset(big, 'x', sizeof(big));
    memcpy(big, "[General]\nDefaultDir=", 21);
    big[sizeof(big) - 1] = 0;
    parse_str(&c, big);
    CHECK(strlen(c.default_dir) == CFG_PATH_MAX - 1);
}

TEST(test_config_bookmarks, "config: add / duplicate / move / remove bookmarks") {
    Config c;
    config_defaults(&c);
    CHECK(config_add_bookmark(&c, "Foo", "C:\\Foo"));
    CHECK(!config_add_bookmark(&c, "", "c:\\foo\\"));
    CHECK(!config_add_bookmark(&c, "", "C:/FOO"));
    CHECK(!config_add_bookmark(&c, "", ""));
    CHECK(config_add_bookmark(&c, "", "C:\\Foo2"));
    CHECK(config_add_bookmark(&c, "", "C:\\"));
    CHECK(!config_add_bookmark(&c, "", "C:"));
    CHECK(config_add_bookmark(&c, "", "D:\\\xC3\x89t\xC3\xA9"));
    CHECK(!config_add_bookmark(&c, "", "d:\\\xC3\xA9T\xC3\xA9\\"));   // Unicode case folding
    CHECK(c.bookmark_count == 4);

    // [Foo, Foo2, C:\, Été]
    config_move_bookmark(&c, 0, 2);
    CHECK(!strcmp(c.bookmarks[0].path, "C:\\Foo2") && !strcmp(c.bookmarks[2].path, "C:\\Foo"));
    config_move_bookmark(&c, 2, -10);
    CHECK(!strcmp(c.bookmarks[0].path, "C:\\Foo") && !strcmp(c.bookmarks[1].path, "C:\\Foo2"));
    config_move_bookmark(&c, 1, 10);
    CHECK(!strcmp(c.bookmarks[3].path, "C:\\Foo2") && !strcmp(c.bookmarks[1].path, "C:\\"));
    config_move_bookmark(&c, 9, 1);     // out of range: no-op
    config_remove_bookmark(&c, 0);
    CHECK(c.bookmark_count == 3 && !strcmp(c.bookmarks[0].path, "C:\\"));
    config_remove_bookmark(&c, 7);
    CHECK(c.bookmark_count == 3);
    config_remove_bookmark(&c, 2);
    CHECK(c.bookmark_count == 2 && c.bookmarks[2].path[0] == 0);

    char buf[64];
    Bookmark b = {};
    str_copy(b.path, sizeof(b.path), "K:\\source\\sane-win-term\\");
    CHECK(!strcmp(bookmark_label(&b, buf, sizeof(buf)), "sane-win-term"));
    str_copy(b.path, sizeof(b.path), "C:\\");
    CHECK(!strcmp(bookmark_label(&b, buf, sizeof(buf)), "C:\\"));
    str_copy(b.path, sizeof(b.path), "%USERPROFILE%");
    CHECK(!strcmp(bookmark_label(&b, buf, sizeof(buf)), "%USERPROFILE%"));
    str_copy(b.path, sizeof(b.path), "D:/x/\xC3\xA9t\xC3\xA9");
    CHECK(!strcmp(bookmark_label(&b, buf, sizeof(buf)), "\xC3\xA9t\xC3\xA9"));
    CHECK(!strcmp(bookmark_label(&b, buf, 3), "\xC3\xA9"));     // truncated on a code point boundary
    CHECK(!strcmp(bookmark_label(&b, buf, 2), ""));
    str_copy(b.name, sizeof(b.name), "Named");
    CHECK(!strcmp(bookmark_label(&b, buf, sizeof(buf)), "Named"));
}

TEST(test_config_startup_parse, "config: [StartupTab] sections") {
    Config c;
    parse_str(&c,
              "[StartupTab]\n"
              "Profile=cmd\n"
              "Dir=C:\\Windows   ; comment\n"
              "[startuptab]\n"
              "profile = git-bash\n"
              "ADMIN = yes\n"
              "Dir = \"  K:\\source  \"\n"
              "[StartupTab]\n"
              "Admin=1\n"
              "Dir=C:\\no profile, dropped\n"
              "[StartupTab]\n"
              "Profile=powershell\n"
              "Admin=maybe\n"
              "Dir=\n"
              "[General]\n"
              "Profile=ignored\n");
    CHECK(c.startup_count == 3);
    CHECK(!strcmp(c.startup_tabs[0].profile, "cmd") && !c.startup_tabs[0].admin);
    CHECKF(!strcmp(c.startup_tabs[0].dir, "C:\\Windows"), "dir '%s'", c.startup_tabs[0].dir);
    CHECK(!strcmp(c.startup_tabs[1].profile, "git-bash") && c.startup_tabs[1].admin);
    CHECKF(!strcmp(c.startup_tabs[1].dir, "  K:\\source  "), "dir '%s'", c.startup_tabs[1].dir);
    CHECK(!strcmp(c.startup_tabs[2].profile, "powershell"));
    CHECK(!c.startup_tabs[2].admin);    // invalid value keeps the default
    CHECK(c.startup_tabs[2].dir[0] == 0);

    // The list stops at its maximum.
    Vec<char> text = {};
    char line[128];
    for (u32 i = 0; i < STARTUP_TAB_MAX + 4; ++i) {
        const int n = snprintf(line, sizeof(line), "[StartupTab]\nProfile=p%u\nDir=C:\\d%u\n", i, i);
        vec_append(&text, line, (u32)n);
    }
    config_defaults(&c);
    config_parse(&c, text.data, text.count);
    vec_free(&text);
    CHECK(c.startup_count == STARTUP_TAB_MAX);
    CHECK(!strcmp(c.startup_tabs[STARTUP_TAB_MAX - 1].profile, "p15"));
    CHECK(!config_add_startup_tab(&c, "cmd", false, ""));
    CHECK(c.startup_count == STARTUP_TAB_MAX);
}

TEST(test_config_startup_edit, "config: add / move / remove start-up tabs") {
    Config c;
    config_defaults(&c);
    CHECK(!config_add_startup_tab(&c, "", false, "C:\\"));
    CHECK(!config_add_startup_tab(&c, nullptr, false, nullptr));
    CHECK(config_add_startup_tab(&c, "a", false, "C:\\a"));
    CHECK(config_add_startup_tab(&c, "b", true, nullptr));
    CHECK(config_add_startup_tab(&c, "c", false, "C:\\c"));
    CHECK(c.startup_count == 3 && c.startup_tabs[1].dir[0] == 0 && c.startup_tabs[1].admin);

    // [a, b, c]
    config_move_startup_tab(&c, 0, 1);
    CHECK(!strcmp(c.startup_tabs[0].profile, "b") && !strcmp(c.startup_tabs[1].profile, "a"));
    config_move_startup_tab(&c, 2, -10);
    CHECK(!strcmp(c.startup_tabs[0].profile, "c") && !strcmp(c.startup_tabs[2].profile, "a"));
    config_move_startup_tab(&c, 5, 1);      // out of range: no-op
    CHECK(!strcmp(c.startup_tabs[1].profile, "b") && c.startup_tabs[1].admin);
    config_remove_startup_tab(&c, 0);
    CHECK(c.startup_count == 2 && !strcmp(c.startup_tabs[0].profile, "b"));
    CHECK(c.startup_tabs[2].profile[0] == 0);
    config_remove_startup_tab(&c, 9);
    CHECK(c.startup_count == 2);
    config_remove_startup_tab(&c, 1);
    config_remove_startup_tab(&c, 0);
    CHECK(c.startup_count == 0);
    Config d;
    config_defaults(&d);
    CHECK(configs_equal(&c, &d));
}

TEST(test_config_file, "config: save / load through a temp file") {
    wchar_t path[MAX_PATH], tmp[MAX_PATH];
    test_temp_path(L"cfg\\nested\\sane-term.ini", path, MAX_PATH);
    swprintf(tmp, MAX_PATH, L"%s.tmp", path);

    Config a, b;
    CHECK(!config_load(&b, path));     // missing → defaults
    config_defaults(&a);
    CHECK(configs_equal(&a, &b));

    fill_config(&a);
    CHECK(config_save(&a, path));
    CHECK(GetFileAttributesW(tmp) == INVALID_FILE_ATTRIBUTES);
    CHECK(config_load(&b, path));
    CHECK(configs_equal(&a, &b));

    // Replace the existing file.
    a.scrollback = 77;
    config_remove_bookmark(&a, 0);
    CHECK(config_save(&a, path));
    CHECK(config_load(&b, path));
    CHECK(b.scrollback == 77 && b.bookmark_count == 3 && configs_equal(&a, &b));
    CHECK(GetFileAttributesW(tmp) == INVALID_FILE_ATTRIBUTES);

    DeleteFileW(path);

    wchar_t def[1024];
    config_default_path(def, 1024);
    const size_t n = wcslen(def);
    CHECK(n > 14 && !_wcsicmp(def + n - 14, L"\\sane-term.ini"));
}

static bool write_file(const wchar_t* path, const void* data, u32 len) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = WriteFile(f, data, len, &wrote, nullptr) && wrote == len;
    CloseHandle(f);
    return ok;
}

static u32 read_file(const wchar_t* path, char* buf, u32 cap) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0;
    ReadFile(f, buf, cap - 1, &got, nullptr);
    CloseHandle(f);
    buf[got] = 0;
    return got;
}

// Files in the folder of `path` whose names start with its name + `suffix_prefix` (e.g. ".bad-"); deletes them when
// `remove`.
static u32 count_siblings(const wchar_t* path, const wchar_t* suffix_prefix, bool remove) {
    wchar_t pattern[MAX_PATH], dir[MAX_PATH];
    swprintf(pattern, MAX_PATH, L"%s%s*", path, suffix_prefix);
    wcsncpy_s(dir, path, _TRUNCATE);
    wchar_t* slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    u32 n = 0;
    do {
        ++n;
        if (remove) {
            wchar_t full[MAX_PATH];
            swprintf(full, MAX_PATH, L"%s\\%s", dir, fd.cFileName);
            DeleteFileW(full);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

// Files named *.tmp in the folder of `path`.
static u32 count_temp_files(const wchar_t* path) {
    wchar_t pattern[MAX_PATH];
    wcsncpy_s(pattern, path, _TRUNCATE);
    wchar_t* slash = wcsrchr(pattern, L'\\');
    if (!slash) return 0;
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - pattern), L"*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    u32 n = 0;
    do {
        const size_t len = wcslen(fd.cFileName);
        n += len > 4 && !_wcsicmp(fd.cFileName + len - 4, L".tmp");
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

static size_t note_len() {
    const char* n = config_portable_note();
    return n ? strlen(n) : 0;
}

TEST(test_config_unreadable, "config: an unreadable config is moved aside, never overwritten") {
    wchar_t path[MAX_PATH];
    test_temp_path(L"bad.ini", path, MAX_PATH);
    Config a, b;
    config_defaults(&a);

    // Missing: defaults, no note.
    size_t before = note_len();
    CHECK(!config_load(&b, path) && configs_equal(&a, &b) && note_len() == before);

    // Oversized: moved to bad.ini.bad-<stamp>, defaults, a note; saving then writes a fresh file.
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE);
    LARGE_INTEGER size;
    size.QuadPart = 2 * MiB;
    SetFilePointerEx(f, size, nullptr, FILE_BEGIN);
    SetEndOfFile(f);
    CloseHandle(f);
    CHECK(!config_load(&b, path) && configs_equal(&a, &b));
    CHECK(GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES);
    CHECK(count_siblings(path, L".bad-", false) == 1);
    CHECK(note_len() > before && strstr(config_portable_note(), "larger than 1 MiB") && strstr(config_portable_note(), ".bad-"));
    CHECK(config_save(&a, path) && config_load(&b, path));
    CHECK(count_siblings(path, L".bad-", true) == 1);

    // UTF-16 (NUL bytes): not parsed as defaults and then overwritten.
    const wchar_t utf16[] = L"\xFEFF[General]\r\nScrollback=5\r\n";
    CHECK(write_file(path, utf16, sizeof(utf16) - sizeof(wchar_t)));
    before = note_len();
    CHECK(!config_load(&b, path) && configs_equal(&a, &b));
    CHECK(GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && note_len() > before);
    CHECK(count_siblings(path, L".bad-", true) == 1);

    // Can't be opened nor moved (held open without sharing): saving to it is refused for the rest of the run.
    wchar_t locked[MAX_PATH];
    test_temp_path(L"locked.ini", locked, MAX_PATH);
    CHECK(write_file(locked, "[General]\nScrollback=5\n", 23));
    HANDLE hold = CreateFileW(locked, GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(hold != INVALID_HANDLE_VALUE);
    before = note_len();
    CHECK(!config_load(&b, locked) && note_len() > before && strstr(config_portable_note(), "not saved"));
    CloseHandle(hold);
    CHECK(!config_save(&a, locked));
    char text[64];
    CHECK(read_file(locked, text, sizeof(text)) == 23 && strstr(text, "Scrollback=5"));
    CHECK(count_siblings(locked, L".bad-", false) == 0);
    DeleteFileW(locked);
    DeleteFileW(path);
}

TEST(test_config_save_temp, "config: save never follows or clobbers a planted temp file") {
    wchar_t path[MAX_PATH], tmp[MAX_PATH], target[MAX_PATH];
    test_temp_path(L"plant\\sane-term.ini", path, MAX_PATH);
    test_temp_path(L"plant", tmp, MAX_PATH);
    CreateDirectoryW(tmp, nullptr);
    swprintf(tmp, MAX_PATH, L"%s.tmp", path);
    test_temp_path(L"plant-target.txt", target, MAX_PATH);

    // The old fixed temp name as a regular file: left alone.
    CHECK(write_file(tmp, "keep", 4));
    Config a, b;
    fill_config(&a);
    CHECK(config_save(&a, path) && config_load(&b, path) && configs_equal(&a, &b));
    char text[64];
    CHECK(read_file(tmp, text, sizeof(text)) == 4 && !strcmp(text, "keep"));
    DeleteFileW(tmp);

    // ... as a symlink to another file (needs Developer Mode or the privilege; skipped otherwise): not followed.
    CHECK(write_file(target, "target", 6));
    if (CreateSymbolicLinkW(tmp, target, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        CHECK(config_save(&a, path));
        CHECK(read_file(target, text, sizeof(text)) == 6 && !strcmp(text, "target"));
        DeleteFileW(tmp);
    } else if (g_verbose) {
        printf("    (symlink part skipped: error %lu)\n", GetLastError());
    }
    // ... as a hard link to another file (no privilege needed): the other file isn't truncated.
    if (CreateHardLinkW(tmp, target, nullptr)) {
        CHECK(config_save(&a, path));
        CHECK(read_file(target, text, sizeof(text)) == 6 && !strcmp(text, "target"));
        DeleteFileW(tmp);
    } else {
        CHECKF(false, "CreateHardLinkW: error %lu", GetLastError());
    }
    // No temp files left behind (only the planted ones, now removed).
    CHECK(count_temp_files(path) == 0);
    DeleteFileW(target);
    DeleteFileW(path);
    test_temp_path(L"plant", tmp, MAX_PATH);
    RemoveDirectoryW(tmp);
}

// A folder (and the files created in it) with an explicit DACL: SYSTEM, Administrators and the current user, plus
// `extra` ACEs (SDDL).
static bool make_dir_with_acl(const wchar_t* dir, const wchar_t* extra) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    union {
        TOKEN_USER user;
        u8 buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    } u;
    DWORD size = 0;
    const bool got = GetTokenInformation(token, TokenUser, u.buf, sizeof(u.buf), &size) != 0;
    CloseHandle(token);
    LPWSTR sid = nullptr;
    if (!got || !ConvertSidToStringSidW(u.user.User.Sid, &sid)) return false;
    wchar_t sddl[512];
    swprintf(sddl, 512, L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;%s)%s", sid, extra);
    LocalFree(sid);
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, FALSE };
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr))
        return false;
    const bool ok = CreateDirectoryW(dir, &sa) != 0;
    LocalFree(sa.lpSecurityDescriptor);
    return ok;
}

TEST(test_config_portable_trust, "config: portable ini trust (Mark of the Web, owner, ACLs)") {
    wchar_t dir[MAX_PATH], ini[MAX_PATH], ads[MAX_PATH];
    char why[256];

    // A private folder: trusted.
    test_temp_path(L"portable-ok", dir, MAX_PATH);
    CHECK(make_dir_with_acl(dir, L""));
    swprintf(ini, MAX_PATH, L"%s\\sane-term.ini", dir);
    CHECK(write_file(ini, "[General]\n", 10));
    CHECKF(config_portable_ini_ok(ini, why, sizeof(why)), "why: %s", why);

    // Mark of the Web from the internet (ZoneId=3): rejected. Local / intranet zones are fine.
    swprintf(ads, MAX_PATH, L"%s:Zone.Identifier", ini);
    const char motw[] = "[ZoneTransfer]\r\nZoneId=3\r\nHostUrl=https://example.invalid/sane-term.zip\r\n";
    CHECK(write_file(ads, motw, sizeof(motw) - 1));
    CHECK(!config_portable_ini_ok(ini, why, sizeof(why)) && strstr(why, "Mark of the Web"));
    const char intranet[] = "[ZoneTransfer]\r\nZoneId=1\r\n";
    CHECK(write_file(ads, intranet, sizeof(intranet) - 1));
    CHECKF(config_portable_ini_ok(ini, why, sizeof(why)), "why: %s", why);
    const char no_zone[] = "[ZoneTransfer]\r\n";
    CHECK(write_file(ads, no_zone, sizeof(no_zone) - 1));     // no zone: treated as untrusted
    CHECK(!config_portable_ini_ok(ini, why, sizeof(why)));
    DeleteFileW(ads);
    CHECK(config_portable_ini_ok(ini, why, sizeof(why)));

    // The file writable by Users: rejected.
    wchar_t ini2[MAX_PATH];
    swprintf(ini2, MAX_PATH, L"%s\\writable.ini", dir);
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, FALSE };
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;FA;;;BA)(A;;FA;;;SY)(A;;FA;;;OW)(A;;FW;;;BU)",
                                                               SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr));
    HANDLE f = CreateFileW(ini2, GENERIC_WRITE, 0, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    LocalFree(sa.lpSecurityDescriptor);
    CHECK(f != INVALID_HANDLE_VALUE);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    CHECK(!config_portable_ini_ok(ini2, why, sizeof(why)) && strstr(why, "other users can change it"));
    DeleteFileW(ini2);
    DeleteFileW(ini);
    RemoveDirectoryW(dir);

    // A folder where Everyone may add files (like the root of a secondary drive): rejected.
    test_temp_path(L"portable-open", dir, MAX_PATH);
    CHECK(make_dir_with_acl(dir, L"(A;;0x2;;;WD)"));
    swprintf(ini, MAX_PATH, L"%s\\sane-term.ini", dir);
    CHECK(write_file(ini, "[General]\n", 10));
    CHECK(!config_portable_ini_ok(ini, why, sizeof(why)) && strstr(why, "its folder"));
    DeleteFileW(ini);
    RemoveDirectoryW(dir);

    // Authenticated Users with inherited Modify (C:\ subfolders, secondary drives): rejected.
    test_temp_path(L"portable-au", dir, MAX_PATH);
    CHECK(make_dir_with_acl(dir, L"(A;OICI;0x1301bf;;;AU)"));
    swprintf(ini, MAX_PATH, L"%s\\sane-term.ini", dir);
    CHECK(write_file(ini, "[General]\n", 10));
    CHECK(!config_portable_ini_ok(ini, why, sizeof(why)));
    DeleteFileW(ini);
    RemoveDirectoryW(dir);

    CHECK(!config_portable_ini_ok(L"", why, sizeof(why)));
}

TEST(test_config_resolve_dir, "config: resolve dir") {
    char want[CFG_PATH_MAX], got[CFG_PATH_MAX];
    wchar_t w[CFG_PATH_MAX];
    GetEnvironmentVariableW(L"USERPROFILE", w, CFG_PATH_MAX);
    utf8_from_wide_trunc(want, sizeof(want), w);
    config_resolve_dir("", got, sizeof(got));
    CHECK(want[0] && !strcmp(got, want));
    config_resolve_dir(nullptr, got, sizeof(got));
    CHECK(!strcmp(got, want));

    SetEnvironmentVariableW(L"SANE_TERM_TEST_DIR", L"K:\\\x00e9t\x00e9");
    config_resolve_dir("%SANE_TERM_TEST_DIR%\\sub", got, sizeof(got));
    CHECKF(!strcmp(got, "K:\\\xC3\xA9t\xC3\xA9\\sub"), "got '%s'", got);
    SetEnvironmentVariableW(L"SANE_TERM_TEST_DIR", nullptr);
    config_resolve_dir("C:\\plain", got, sizeof(got));
    CHECK(!strcmp(got, "C:\\plain"));

    // Too long after expansion: false and empty, never the raw text or a truncated prefix.
    SetEnvironmentVariableW(L"SANE_TERM_TEST_DIR", L"C:\\0123456789\\0123456789\\0123456789");
    char small[24];
    CHECK(!config_resolve_dir("%SANE_TERM_TEST_DIR%", small, sizeof(small)) && small[0] == 0);
    CHECK(config_resolve_dir("%SANE_TERM_TEST_DIR%", got, sizeof(got)));
    SetEnvironmentVariableW(L"SANE_TERM_TEST_DIR", nullptr);
}
