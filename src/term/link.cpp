// Plain-text URLs in the output (Ctrl+click opens them): finds the http(s) URL around a cell, following wrapped
// lines. Only printable ASCII counts as URL text, so what is opened is exactly what is shown (no look-alike
// characters, no hidden cells, no spaces or quotes that could split a command line).
#include "term/term.h"
#include <string.h>

namespace sane {

namespace {

constexpr u32 kRunMax = TERM_URL_MAX;       // URL characters looked at on each side of the cell

const Cell* abs_line(const Term* t, u64 abs, u8* flags) {
    const u64 first = term_first_abs(t);
    if (abs < first || abs - first >= term_line_count(t)) return nullptr;
    return term_line(t, (u32)(abs - first), flags);
}

// RFC 3986 characters plus '%' (escapes) and '#'; no '<' '>' '"' '`' '{' '}' '|' '\' '^' or space.
bool url_char(u32 ch) {
    if (ch <= 0x20 || ch >= 0x7F) return false;
    return !strchr("<>\"`{}|\\^", (int)ch);
}

// The character at p as a URL character, 0 when it isn't one (or the cell doesn't exist).
char url_char_at(const Term* t, TermPos p) {
    const Cell* line = abs_line(t, p.line, nullptr);
    if (!line || p.col >= t->cols) return 0;
    const Cell& c = line[p.col];
    return !(c.attr & ATTR_HIDDEN) && url_char(c.ch) ? (char)c.ch : 0;
}

// Neighbouring cell, continuing across a wrapped line end. False at a hard line break / the stored edge.
bool step(const Term* t, TermPos* p, bool forward) {
    if (forward) {
        if (p->col + 1 < t->cols) {
            ++p->col;
            return true;
        }
        u8 f = 0;
        if (!abs_line(t, p->line, &f) || !(f & LINE_WRAPPED) || !abs_line(t, p->line + 1, nullptr)) return false;
        *p = { p->line + 1, 0 };
        return true;
    }
    if (p->col > 0) {
        --p->col;
        return true;
    }
    u8 f = 0;
    if (p->line == 0 || !abs_line(t, p->line - 1, &f) || !(f & LINE_WRAPPED)) return false;
    *p = { p->line - 1, t->cols - 1 };
    return true;
}

bool prefix_nocase(const char* s, u32 n, const char* lit) {
    for (u32 i = 0; lit[i]; ++i) {
        if (i >= n) return false;
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != lit[i]) return false;
    }
    return true;
}

bool is_alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Length of "http://" / "https://" at s, 0 when neither starts there.
u32 scheme_len(const char* s, u32 n) {
    if (prefix_nocase(s, n, "https://")) return 8;
    if (prefix_nocase(s, n, "http://")) return 7;
    return 0;
}

u32 count(const char* s, u32 n, char c) {
    u32 k = 0;
    for (u32 i = 0; i < n; ++i) k += s[i] == c;
    return k;
}

// Drops sentence punctuation and closing brackets that don't belong to the URL: "(see http://x/a)." → "http://x/a".
u32 trim_end(const char* s, u32 n) {
    while (n) {
        const char c = s[n - 1];
        if (strchr(".,;:!?'*", c)) --n;
        else if (c == ')' && count(s, n, ')') > count(s, n, '(')) --n;
        else if (c == ']' && count(s, n, ']') > count(s, n, '[')) --n;
        else break;
    }
    return n;
}

} // namespace

u32 term_url_at(const Term* t, TermPos p, TermPos* a, TermPos* b, char* out, u32 cap) {
    if (cap) out[0] = 0;
    if (!url_char_at(t, p)) return 0;

    // The run of URL characters around p: [left, p] then (p, right].
    char run[2 * kRunMax + 1];
    TermPos left = p;
    u32 before = 0;
    for (TermPos q = p; before < kRunMax && step(t, &q, false) && url_char_at(t, q); ++before) left = q;
    u32 n = 0;
    TermPos q = left;
    bool cut = false;       // the run goes on past what was looked at
    for (;;) {
        run[n++] = url_char_at(t, q);
        if (!step(t, &q, true) || !url_char_at(t, q)) break;
        if (n > before + kRunMax) {
            cut = true;
            break;
        }
    }

    // The last scheme starting at or before p, at a word start ("xhttp://" is not a URL).
    u32 start = n;
    for (u32 i = 0; i <= before; ++i)
        if (scheme_len(run + i, n - i) && (i == 0 || !is_alnum(run[i - 1]))) start = i;
    if (start == n) return 0;
    const u32 host = start + scheme_len(run + start, n - start);
    // A URL longer than TERM_URL_MAX is no link: never open a cut-off prefix of what is shown.
    if (cut) return 0;
    const u32 end = start + trim_end(run + start, n - start);
    if (end - start > TERM_URL_MAX) return 0;
    if (end <= host || !is_alnum(run[host]) || before >= end) return 0;     // needs a host; p inside the URL

    const u32 len = end - start;
    if (len >= cap) return 0;
    memcpy(out, run + start, len);
    out[len] = 0;
    *a = left;
    for (u32 i = 0; i < start; ++i) step(t, a, true);
    *b = *a;
    for (u32 i = 1; i < len; ++i) step(t, b, true);
    return len;
}

}  // namespace sane
