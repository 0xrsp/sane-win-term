#include "core/str.h"
#include "core/vec.h"
#include "test.h"
#include <windows.h>
#include <string.h>

using namespace sane;

TEST(test_str_copy, "core: str_copy truncates on UTF-8 boundaries") {
    char buf[5];
    CHECK(str_copy(buf, sizeof(buf), "abc") == 3 && !strcmp(buf, "abc"));
    CHECK(str_copy(buf, sizeof(buf), "abcdef") == 4 && !strcmp(buf, "abcd"));
    // "ab€" = 61 62 E2 82 AC: 4 bytes of room would split the euro sign.
    CHECK(str_copy(buf, sizeof(buf), "ab\xE2\x82\xAC") == 2 && !strcmp(buf, "ab"));
    CHECK(str_append(buf, sizeof(buf), "xyz") == 4 && !strcmp(buf, "abxy"));
}

TEST(test_utf8_wide, "core: UTF-8 <-> UTF-16 round trip") {
    wchar_t w[16];
    char s[32];
    CHECK(wide_from_utf8(w, 16, "K:\\\xC3\xA9t\xC3\xA9") == 6);
    CHECK(utf8_from_wide(s, sizeof(s), w) == 8 && !strcmp(s, "K:\\\xC3\xA9t\xC3\xA9"));
    char e[4];
    CHECK(utf8_encode(0x1F600, e) == 4 && (u8)e[0] == 0xF0);
    CHECK(utf8_encode(0xD800, e) == 3);     // surrogate → U+FFFD
}

TEST(test_expand_env, "core: str_expand_env never returns a truncated result") {
    char out[64];
    SetEnvironmentVariableW(L"SANE_TERM_TEST_LONG", L"C:\\a-rather-long-directory-name\\and-another-one");
    CHECK(str_expand_env(out, sizeof(out), "%SANE_TERM_TEST_LONG%") && !strcmp(out, "C:\\a-rather-long-directory-name\\and-another-one"));
    // 47 + 8 bytes don't fit in 32: false and empty, not a prefix that could name another folder.
    memset(out, 'x', sizeof(out));
    CHECK(!str_expand_env(out, 32, "%SANE_TERM_TEST_LONG%\\sub.exe") && out[0] == 0);
    // Exactly fitting (47 chars + NUL in 48) is fine; one byte less is not.
    CHECK(str_expand_env(out, 48, "%SANE_TERM_TEST_LONG%") && strlen(out) == 47);
    CHECK(!str_expand_env(out, 47, "%SANE_TERM_TEST_LONG%") && out[0] == 0);
    // An expansion longer than the internal 2047 wide chars fails too (no fallback to the raw text here).
    static wchar_t big[3000];
    for (u32 i = 0; i < 2999; ++i) big[i] = L'a';
    big[2999] = 0;
    SetEnvironmentVariableW(L"SANE_TERM_TEST_LONG", big);
    static char huge[8192];
    CHECK(!str_expand_env(huge, sizeof(huge), "%SANE_TERM_TEST_LONG%") && huge[0] == 0);
    SetEnvironmentVariableW(L"SANE_TERM_TEST_LONG", nullptr);
    CHECK(str_expand_env(out, sizeof(out), "") && out[0] == 0);
    CHECK(str_expand_env(out, sizeof(out), "%SANE_TERM_NO_SUCH_VAR%") && !strcmp(out, "%SANE_TERM_NO_SUCH_VAR%"));
    CHECK(!str_expand_env(out, 0, "x"));
}

TEST(test_path_kinds, "core: absolute / network path classification") {
    CHECK(path_is_network("\\\\host\\share\\x"));
    CHECK(path_is_network("//host/share"));
    CHECK(path_is_network("\\\\?\\UNC\\host\\share"));
    CHECK(path_is_network("\\\\.\\pipe\\x"));       // device paths aren't probed either
    CHECK(!path_is_network("C:\\Windows"));
    CHECK(!path_is_network("relative\\dir"));
    CHECK(!path_is_network(""));
    CHECK(!path_is_network(nullptr));
    CHECK(path_is_absolute("C:\\x") && path_is_absolute("c:/x") && path_is_absolute("\\\\h\\s"));
    CHECK(!path_is_absolute("C:x") && !path_is_absolute("\\x") && !path_is_absolute("x\\y") && !path_is_absolute(""));
}

TEST(test_vec, "core: Vec push / append") {
    Vec<u32> v = {};
    for (u32 i = 0; i < 1000; ++i) CHECK(vec_push(&v, i));
    const u32 more[3] = { 7, 8, 9 };
    CHECK(vec_append(&v, more, 3));
    CHECK(v.count == 1003 && v.data[999] == 999 && v.data[1002] == 9);
    vec_free(&v);
    CHECK(v.data == nullptr && v.count == 0);
}
