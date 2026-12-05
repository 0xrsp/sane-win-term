#include "core/pathcheck.h"
#include "zc/str.h"
#include "core/textclean.h"
#include "test.h"
#include <windows.h>
#include <string.h>

using namespace sane;

static bool local_ok(const char* in, const char* want) {
    char out[256];
    return path_check_local(in, out, sizeof(out)) && !strcmp(out, want);
}

static bool local_bad(const char* in) {
    char out[256] = "x";
    return !path_check_local(in, out, sizeof(out)) && out[0] == 0;
}

static bool posix_ok(const char* in, const char* want) {
    char out[256];
    return path_check_posix(in, out, sizeof(out)) && !strcmp(out, want);
}

TEST(test_path_check_local_accepts, "pathcheck: local drive paths are normalized") {
    CHECK(local_ok("C:\\", "C:\\"));
    CHECK(local_ok("c:/", "C:\\"));
    CHECK(local_ok("C:\\Users\\me", "C:\\Users\\me"));
    CHECK(local_ok("k:/source//sane-win-term/", "K:\\source\\sane-win-term"));
    CHECK(local_ok("C:\\a\\.\\b\\..\\c", "C:\\a\\c"));
    CHECK(local_ok("C:\\a\\..", "C:\\"));
    CHECK(local_ok("C:\\Program Files (x86)\\x", "C:\\Program Files (x86)\\x"));
    CHECK(local_ok("C:\\caf\xC3\xA9", "C:\\caf\xC3\xA9"));
    CHECK(local_ok("C:\\PROGRA~1", "C:\\PROGRA~1"));
    CHECK(local_ok("C:\\console\\nul_x\\com10", "C:\\console\\nul_x\\com10"));
}

TEST(test_path_check_local_rejects, "pathcheck: network, device, relative and odd paths are rejected") {
    // UNC / device / NT forms.
    CHECK(local_bad("\\\\evil.invalid\\share"));
    CHECK(local_bad("//evil.invalid/share"));
    CHECK(local_bad("\\/evil.invalid/share"));
    CHECK(local_bad("\\\\?\\C:\\x"));
    CHECK(local_bad("\\\\?\\UNC\\evil.invalid\\s"));
    CHECK(local_bad("\\\\.\\pipe\\x"));
    CHECK(local_bad("\\??\\UNC\\evil.invalid\\s"));
    CHECK(local_bad("\\\\evil.invalid@SSL@443\\DavWWWRoot\\x"));
    // Not drive-absolute.
    CHECK(local_bad("C:foo"));
    CHECK(local_bad("C:"));
    CHECK(local_bad("\\Windows"));
    CHECK(local_bad("/Windows"));
    CHECK(local_bad("Windows"));
    CHECK(local_bad(""));
    CHECK(local_bad("1:\\x"));
    // Escaping the root, forbidden characters, controls, %VARS%, ADS.
    CHECK(local_bad("C:\\.."));
    CHECK(local_bad("C:\\a\\..\\..\\b"));
    CHECK(local_bad("C:\\a\x1b]0;x"));
    CHECK(local_bad("C:\\a\x7f"));
    CHECK(local_bad("C:\\a\xC2\x9B" "b"));              // C1 CSI
    CHECK(local_bad("C:\\\xE2\x80\xAE" "exe.dmc"));      // RLO
    CHECK(local_bad("C:\\a\xE2\x81\xA6" "b"));          // LRI
    CHECK(local_bad("C:\\a\xFF" "b"));                  // invalid UTF-8
    CHECK(local_bad("C:\\%USERPROFILE%"));
    CHECK(local_bad("C:\\a\"b"));
    CHECK(local_bad("C:\\a*"));
    CHECK(local_bad("C:\\a?"));
    CHECK(local_bad("C:\\a|b"));
    CHECK(local_bad("C:\\a<b>"));
    CHECK(local_bad("C:\\a:stream"));
    // Trailing dots / spaces, device names, WebDAV markers in a segment.
    CHECK(local_bad("C:\\a."));
    CHECK(local_bad("C:\\a \\b"));
    CHECK(local_bad("C:\\..."));
    CHECK(local_bad("C:\\x\\NUL"));
    CHECK(local_bad("C:\\x\\con.txt"));
    CHECK(local_bad("C:\\x\\COM1"));
    CHECK(local_bad("C:\\x\\lpt9.log"));
    CHECK(local_bad("C:\\x\\COM\xC2\xB9"));
    CHECK(local_bad("C:\\x\\CONOUT$"));
    CHECK(local_bad("C:\\x\\DavWWWRoot"));
    CHECK(local_bad("C:\\x@ssl\\y"));
    // Doesn't fit.
    char small[6];
    CHECK(!path_check_local("C:\\abcdef", small, sizeof(small)) && small[0] == 0);
    CHECK(!path_check_local("C:\\", small, 0));
}

TEST(test_path_check_posix, "pathcheck: WSL paths") {
    CHECK(posix_ok("/", "/"));
    CHECK(posix_ok("/home/me", "/home/me"));
    CHECK(posix_ok("/home//me/./x/../", "/home/me"));
    CHECK(posix_ok("/..", "/"));
    CHECK(posix_ok("/mnt/c/Users", "/mnt/c/Users"));
    char out[64];
    CHECK(!path_check_posix("//evil.invalid/share", out, sizeof(out)));
    CHECK(!path_check_posix("/\\\\evil.invalid\\s", out, sizeof(out)));
    CHECK(!path_check_posix("home/me", out, sizeof(out)));
    CHECK(!path_check_posix("C:\\x", out, sizeof(out)));
    CHECK(!path_check_posix("/tmp\" -e calc \"", out, sizeof(out)));
    CHECK(!path_check_posix("/a\x07", out, sizeof(out)));
    CHECK(!path_check_posix("/%HOME%", out, sizeof(out)));
    CHECK(!path_check_posix("/a\xE2\x80\xAE", out, sizeof(out)));
}

TEST(test_path_network_form, "pathcheck: network forms are never probed") {
    CHECK(path_is_network_form("\\\\host\\s"));
    CHECK(path_is_network_form("//host/s"));
    CHECK(path_is_network_form("/\\host\\s"));
    CHECK(path_is_network_form("\\\\?\\UNC\\host\\s"));
    CHECK(path_is_network_form("\\??\\UNC\\host\\s"));
    CHECK(!path_is_network_form("C:\\x"));
    CHECK(!path_is_network_form("/home"));
    CHECK(!path_is_network_form(""));
    // The non-blocking check assumes network forms exist without probing them (.invalid never resolves anyway).
    CHECK(path_may_be_remote("\\\\sane-term-test.invalid\\s"));
    CHECK(path_may_be_remote("//sane-term-test.invalid/s"));
    CHECK(path_dir_ok_nonblocking("\\\\sane-term-test.invalid\\s"));
    CHECK(!path_dir_ok_nonblocking(""));
    // The Windows folder is on a local drive and gets probed.
    wchar_t win[MAX_PATH];
    char win8[MAX_PATH * 3], checked[MAX_PATH * 3];
    CHECK(GetWindowsDirectoryW(win, MAX_PATH) > 0 && utf8_from_wide_trunc(win8, sizeof(win8), win) > 0);
    CHECK(path_check_local(win8, checked, sizeof(checked)));
    CHECK(path_drive_is_local(checked));
    CHECK(!path_may_be_remote(checked));
    CHECK(path_dir_ok_nonblocking(checked));
    str_append(checked, sizeof(checked), "\\sane-term-no-such-dir");
    CHECK(!path_dir_ok_nonblocking(checked));
}

TEST(test_text_clean, "textclean: titles lose controls, bidi / format characters and invalid UTF-8") {
    char out[64];
    CHECK(text_clean(out, sizeof(out), "cmd.exe") == 7 && !strcmp(out, "cmd.exe"));
    CHECK(text_clean(out, sizeof(out), "a\x1b[31mb\x07\x7f") == 6 && !strcmp(out, "a[31mb"));
    CHECK(text_clean(out, sizeof(out), "a\xC2\x9B" "b") == 2 && !strcmp(out, "ab"));                   // C1
    CHECK(text_clean(out, sizeof(out), "x\xE2\x80\xAE" "exe.dmc") == 8 && !strcmp(out, "xexe.dmc"));  // RLO
    CHECK(text_clean(out, sizeof(out), "\xE2\x81\xA6" "a\xE2\x81\xA9") == 1 && !strcmp(out, "a"));    // isolates
    CHECK(text_clean(out, sizeof(out), "a\xE2\x80\x8E\xE2\x80\x8F\xD8\x9C" "b") == 2);                // LRM RLM ALM
    CHECK(text_clean(out, sizeof(out), "\xEF\xBB\xBF" "a\xE2\x80\x8B" "b") == 2);                     // BOM, ZWSP
    CHECK(text_clean(out, sizeof(out), "a\xF3\xA0\x80\x81" "b") == 2);                                // tag char
    CHECK(text_clean(out, sizeof(out), "a\xFF\xC3" "b\xED\xA0\x80" "c") == 3 && !strcmp(out, "abc")); // invalid
    CHECK(text_clean(out, sizeof(out), "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80") == 14);           // kept
    // Truncation keeps whole sequences.
    char small[5];
    CHECK(text_clean(small, sizeof(small), "ab\xE2\x82\xAC") == 2 && !strcmp(small, "ab"));
    CHECK(text_clean(small, sizeof(small), nullptr) == 0 && small[0] == 0);
    u32 cp;
    CHECK(text_utf8_decode("\xC0\xAF", &cp) == 1 && cp == 0xFFFD);      // overlong '/'
    CHECK(text_utf8_decode("\xF4\x90\x80\x80", &cp) == 1 && cp == 0xFFFD);
    CHECK(text_utf8_decode("\xE2\x82", &cp) == 1 && cp == 0xFFFD);      // truncated at the NUL
    CHECK(text_utf8_decode("\xF0\x9F\x98\x80", &cp) == 4 && cp == 0x1F600);
}
