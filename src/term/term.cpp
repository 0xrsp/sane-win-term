// STUB (Phase 0) — agent A replaces this with the real emulator (split into term.cpp, vt_parse.cpp, vt_csi.cpp,
// select.cpp, charwidth.cpp, ...).
#include "term/term.h"
#include <stdlib.h>
#include <string.h>

bool term_init(Term* t, u32 cols, u32 rows, u32 scrollback) {
    memset(t, 0, sizeof(*t));
    t->cols = cols ? cols : 1;
    t->rows = rows ? rows : 1;
    t->scrollback_max = scrollback;
    t->ring_cap = t->rows;
    t->ring = (Cell*)calloc((size_t)t->ring_cap * t->cols, sizeof(Cell));
    t->ring_flags = (u8*)calloc(t->ring_cap, 1);
    t->modes = MODE_AUTOWRAP | MODE_CURSOR_VISIBLE;
    return t->ring && t->ring_flags;
}

void term_free(Term* t) {
    free(t->ring);
    free(t->ring_flags);
    free(t->alt);
    free(t->alt_flags);
    free(t->tabstops);
    vec_free(&t->reply);
    memset(t, 0, sizeof(*t));
}

void term_feed(Term*, const u8*, u64) {}
void term_resize(Term*, u32, u32) {}
void term_clear(Term*, bool) {}
void term_reset(Term*) {}
u32 term_line_count(const Term* t) { return t->rows; }
u64 term_first_abs(const Term*) { return 0; }
const Cell* term_line(const Term* t, u32 i, u8* flags) {
    if (flags) *flags = 0;
    return t->ring + (size_t)(i % t->ring_cap) * t->cols;
}
u32 term_take_reply(Term*, u8*, u32) { return 0; }
u32 term_text(const Term*, TermPos, TermPos, bool, char* out, u32 cap) {
    if (cap) out[0] = 0;
    return 0;
}
void term_word_at(const Term*, TermPos p, const char*, TermPos* a, TermPos* b) { *a = *b = p; }
void term_line_at(const Term*, TermPos p, TermPos* a, TermPos* b) { *a = *b = p; }
u32 char_width(u32 cp) { return cp < 0x20 ? 0 : 1; }
