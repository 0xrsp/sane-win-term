// URL detection under the mouse (Ctrl+click).
#include "test_term_util.h"
#include "zc/pathsafe.h"

using namespace sane;

namespace {

// URL at (line, col) of a fresh 20-column terminal fed `s`, "" when none; *a / *b get its ends.
const char* url_at(const char* s, u64 line, u32 col, TermPos* a = nullptr, TermPos* b = nullptr) {
    static char buf[TERM_URL_MAX + 1];
    Term t;
    if (!term_init(&t, 20, 5, 10)) return "init failed";
    feed(&t, s);
    TermPos pa = {}, pb = {};
    const u32 n = term_url_at(&t, TermPos{ line, col }, &pa, &pb, buf, sizeof(buf));
    if (!n) buf[0] = 0;
    if (a) *a = pa;
    if (b) *b = pb;
    term_free(&t);
    return buf;
}

#define CHECK_URL(got, want)                                                        \
    do {                                                                            \
        const char* g_ = (got);                                                     \
        CHECKF(!strcmp(g_, want), "url: got \"%s\", want \"%s\"", g_, want);        \
    } while (0)

} // namespace

TEST(test_term_link_basic, "term: URL under a cell") {
    TermPos a, b;
    CHECK_URL(url_at("see https://x.io/a ok", 0, 6, &a, &b), "https://x.io/a");
    CHECK(a.line == 0 && a.col == 4 && b.line == 0 && b.col == 17);
    CHECK_URL(url_at("see https://x.io/a ok", 0, 4), "https://x.io/a");     // on the scheme
    CHECK_URL(url_at("see https://x.io/a ok", 0, 17), "https://x.io/a");    // last character
    CHECK_URL(url_at("see https://x.io/a ok", 0, 2), "");                   // before it
    CHECK_URL(url_at("see https://x.io/a ok", 0, 19), "");                  // after it
    CHECK_URL(url_at("HTTP://X.IO", 0, 3), "HTTP://X.IO");
    CHECK_URL(url_at("a:http://x.io", 0, 0), "");                           // the run starts before the scheme
    CHECK_URL(url_at("a:http://x.io", 0, 5), "http://x.io");
}

TEST(test_term_link_reject, "term: not URLs") {
    CHECK_URL(url_at("ftp://x.io", 0, 2), "");
    CHECK_URL(url_at("file://C:/x", 0, 2), "");
    CHECK_URL(url_at("xhttp://x.io", 0, 3), "");
    CHECK_URL(url_at("http://", 0, 2), "");
    CHECK_URL(url_at("http://.x", 0, 2), "");
    CHECK_URL(url_at("http:/x.io", 0, 2), "");
    // Non-ASCII, spaces, quotes and concealed cells end the URL.
    CHECK_URL(url_at("http://x\xC3\xA9.io", 0, 2), "http://x");
    CHECK_URL(url_at("\"http://x.io\" y", 0, 3), "http://x.io");
    CHECK_URL(url_at("http://x\x1b[8m.io", 0, 2), "http://x");
}

TEST(test_term_link_trim, "term: trailing punctuation and brackets") {
    CHECK_URL(url_at("(http://x.io/a).", 0, 3), "http://x.io/a");
    CHECK_URL(url_at("http://x.io/a_(b)", 0, 3), "http://x.io/a_(b)");
    CHECK_URL(url_at("[http://x.io/]:", 0, 3), "http://x.io/");
    CHECK_URL(url_at("http://x.io/?a=1,", 0, 3), "http://x.io/?a=1");
    CHECK_URL(url_at("<http://x.io>", 0, 3), "http://x.io");
    // The mouse on trimmed punctuation is not on the URL.
    CHECK_URL(url_at("http://x.io.", 0, 11), "");
}

TEST(test_term_link_wrap, "term: URLs across wrapped lines, not across line breaks") {
    TermPos a, b;
    // 20 columns: "go https://example.c" wraps to "om/path".
    CHECK_URL(url_at("go https://example.com/path", 1, 2, &a, &b), "https://example.com/path");
    CHECK(a.line == 0 && a.col == 3 && b.line == 1 && b.col == 6);
    CHECK_URL(url_at("go https://example.com/path", 0, 5), "https://example.com/path");
    CHECK_URL(url_at("https://example.com\r\n/path", 0, 3), "https://example.com");
    CHECK_URL(url_at("https://example.com\r\n/path", 1, 1), "");
}

TEST(test_term_link_long, "term: long URL runs are bounded") {
    Term t;
    CHECK(term_init(&t, 200, 50, 100));
    feed(&t, "https://x.io/");
    for (u32 i = 0; i < 5000; ++i) feed(&t, "a");
    static char buf[TERM_URL_MAX + 1];
    TermPos a, b;
    // Longer than TERM_URL_MAX: no link (opening a cut-off prefix would open something other than what is shown).
    CHECK(term_url_at(&t, TermPos{ 0, 2 }, &a, &b, buf, sizeof(buf)) == 0);
    // Far from the scheme: the scheme is out of reach, no URL (bounded work either way).
    CHECK(term_url_at(&t, TermPos{ 20, 0 }, &a, &b, buf, sizeof(buf)) == 0);
    // A too small buffer: nothing.
    char small[8];
    CHECK(term_url_at(&t, TermPos{ 0, 2 }, &a, &b, small, sizeof(small)) == 0);
    term_free(&t);

    // Exactly TERM_URL_MAX is a link; one more (or a run that goes on past the scan, even if it ends in
    // punctuation that would be trimmed) is not.
    const u32 head = 13;    // "https://x.io/"
    for (u32 extra = 0; extra < 3; ++extra) {
        CHECK(term_init(&t, 200, 50, 100));
        feed(&t, "https://x.io/");
        for (u32 i = 0; i < TERM_URL_MAX - head; ++i) feed(&t, "a");
        if (extra == 1) feed(&t, "b");
        if (extra == 2) for (u32 i = 0; i < TERM_URL_MAX; ++i) feed(&t, ".");
        feed(&t, " end");
        const u32 n = term_url_at(&t, TermPos{ 0, 2 }, &a, &b, buf, sizeof(buf));
        CHECKF(n == (extra == 0 ? TERM_URL_MAX : 0u), "extra %u: %u", extra, n);
        term_free(&t);
    }
}

TEST(test_term_link_web_safe, "term: every URL found passes url_web_safe (what the view opens)") {
    // Every byte inside the path and in front of the host: whatever term_url_at returns is something the view's
    // url_web_safe check lets through, so no link is shown that a click would then refuse.
    char s[32];
    for (u32 c = 0x01; c < 0x100; ++c) {
        if (c == 0x1B || c == '\r' || c == '\n') continue;
        snprintf(s, sizeof(s), "https://x.io/a%cb", (char)c);
        const char* u = url_at(s, 0, 9);
        CHECKF(u[0] && url_web_safe(u), "char 0x%02X: \"%s\"", c, u);
        snprintf(s, sizeof(s), "http://%cx.io", (char)c);
        u = url_at(s, 0, 2);
        CHECKF(!u[0] || url_web_safe(u), "host char 0x%02X: \"%s\"", c, u);
    }
}
