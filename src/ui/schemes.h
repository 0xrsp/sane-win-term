#pragma once
// Terminal color schemes: one static table (schemes.cpp). Owner: agent E (view + input).
#include "core/types.h"

namespace sane {

struct ColorScheme {
    const char* id;             // "campbell", "one-half-dark", ... (Config.scheme)
    const char* name;           // "Campbell", ...
    u32 fg, bg, cursor, selection;      // 0xRRGGBB
    u32 ansi[16];               // 0xRRGGBB: black, red, green, yellow, blue, magenta, cyan, white, then bright
};

u32 scheme_count();
const ColorScheme* scheme_at(u32 i);
const ColorScheme* scheme_find(const char* id);     // case-insensitive; the first scheme when unknown

// Tagged Term color (term.h) → 0xRRGGBB. `is_fg` picks the default fg vs bg; `bold` maps palette 0..7 to 8..15.
u32 scheme_resolve(const ColorScheme* s, u32 color, bool is_fg, bool bold);

}  // namespace sane
