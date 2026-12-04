// STUB (Phase 0) — agent E replaces this with the full scheme table.
#include "app/schemes.h"
#include "core/str.h"
#include "term/term.h"

static const ColorScheme s_schemes[] = {
    { "campbell", "Campbell", 0xCCCCCC, 0x0C0C0C, 0xFFFFFF, 0xFFFFFF,
      { 0x0C0C0C, 0xC50F1F, 0x13A10E, 0xC19C00, 0x0037DA, 0x881798, 0x3A96DD, 0xCCCCCC,
        0x767676, 0xE74856, 0x16C60C, 0xF9F1A5, 0x3B78FF, 0xB4009E, 0x61D6D6, 0xF2F2F2 } },
};

u32 scheme_count() { return ARRAY_COUNT(s_schemes); }
const ColorScheme* scheme_at(u32 i) { return &s_schemes[i < ARRAY_COUNT(s_schemes) ? i : 0]; }
const ColorScheme* scheme_find(const char* id) {
    for (u32 i = 0; i < ARRAY_COUNT(s_schemes); ++i)
        if (str_ieq(s_schemes[i].id, id)) return &s_schemes[i];
    return &s_schemes[0];
}
u32 scheme_resolve(const ColorScheme* s, u32 color, bool is_fg, bool) {
    if (color_tag(color) == COLOR_TAG_RGB) return color & 0xFFFFFF;
    if (color_tag(color) == COLOR_TAG_INDEX && (color & 0xFF) < 16) return s->ansi[color & 0xFF];
    return is_fg ? s->fg : s->bg;
}
