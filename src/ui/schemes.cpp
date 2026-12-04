// Terminal color schemes (publicly documented palettes: Windows Terminal's built-ins and the schemes' own
// projects) and tagged-color resolution. `selection` is drawn as a translucent overlay, so it is a light color on
// dark schemes and a saturated one on light schemes.
#include "ui/schemes.h"
#include "core/str.h"
#include "term/term.h"

namespace sane {

static const ColorScheme s_schemes[] = {
    { "campbell", "Campbell", 0xCCCCCC, 0x0C0C0C, 0xFFFFFF, 0xFFFFFF,
      { 0x0C0C0C, 0xC50F1F, 0x13A10E, 0xC19C00, 0x0037DA, 0x881798, 0x3A96DD, 0xCCCCCC,
        0x767676, 0xE74856, 0x16C60C, 0xF9F1A5, 0x3B78FF, 0xB4009E, 0x61D6D6, 0xF2F2F2 } },
    { "one-half-dark", "One Half Dark", 0xDCDFE4, 0x282C34, 0xFFFFFF, 0xFFFFFF,
      { 0x282C34, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xDCDFE4,
        0x5A6374, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xDCDFE4 } },
    { "one-half-light", "One Half Light", 0x383A42, 0xFAFAFA, 0x4F525D, 0x0184BC,
      { 0x383A42, 0xE45649, 0x50A14F, 0xC18301, 0x0184BC, 0xA626A4, 0x0997B3, 0xFAFAFA,
        0x4F525D, 0xDF6C75, 0x98C379, 0xE4C07A, 0x61AFEF, 0xC577DD, 0x56B5C1, 0xFFFFFF } },
    { "solarized-dark", "Solarized Dark", 0x839496, 0x002B36, 0xFFFFFF, 0x93A1A1,
      { 0x002B36, 0xDC322F, 0x859900, 0xB58900, 0x268BD2, 0xD33682, 0x2AA198, 0xEEE8D5,
        0x073642, 0xCB4B16, 0x586E75, 0x657B83, 0x839496, 0x6C71C4, 0x93A1A1, 0xFDF6E3 } },
    { "solarized-light", "Solarized Light", 0x657B83, 0xFDF6E3, 0x002B36, 0x268BD2,
      { 0x002B36, 0xDC322F, 0x859900, 0xB58900, 0x268BD2, 0xD33682, 0x2AA198, 0xEEE8D5,
        0x073642, 0xCB4B16, 0x586E75, 0x657B83, 0x839496, 0x6C71C4, 0x93A1A1, 0xFDF6E3 } },
    { "tango-dark", "Tango Dark", 0xD3D7CF, 0x000000, 0xFFFFFF, 0xFFFFFF,
      { 0x000000, 0xCC0000, 0x4E9A06, 0xC4A000, 0x3465A4, 0x75507B, 0x06989A, 0xD3D7CF,
        0x555753, 0xEF2929, 0x8AE234, 0xFCE94F, 0x729FCF, 0xAD7FA8, 0x34E2E2, 0xEEEEEC } },
    { "vintage", "Vintage", 0xC0C0C0, 0x000000, 0xFFFFFF, 0xFFFFFF,
      { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xC0C0C0,
        0x808080, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF } },
    { "dracula", "Dracula", 0xF8F8F2, 0x282A36, 0xF8F8F2, 0xBD93F9,
      { 0x21222C, 0xFF5555, 0x50FA7B, 0xF1FA8C, 0xBD93F9, 0xFF79C6, 0x8BE9FD, 0xF8F8F2,
        0x6272A4, 0xFF6E6E, 0x69FF94, 0xFFFFA5, 0xD6ACFF, 0xFF92DF, 0xA4FFFF, 0xFFFFFF } },
    { "nord", "Nord", 0xD8DEE9, 0x2E3440, 0xD8DEE9, 0x88C0D0,
      { 0x3B4252, 0xBF616A, 0xA3BE8C, 0xEBCB8B, 0x81A1C1, 0xB48EAD, 0x88C0D0, 0xE5E9F0,
        0x4C566A, 0xBF616A, 0xA3BE8C, 0xEBCB8B, 0x81A1C1, 0xB48EAD, 0x8FBCBB, 0xECEFF4 } },
    { "gruvbox-dark", "Gruvbox Dark", 0xEBDBB2, 0x282828, 0xEBDBB2, 0xEBDBB2,
      { 0x282828, 0xCC241D, 0x98971A, 0xD79921, 0x458588, 0xB16286, 0x689D6A, 0xA89984,
        0x928374, 0xFB4934, 0xB8BB26, 0xFABD2F, 0x83A598, 0xD3869B, 0x8EC07C, 0xEBDBB2 } },
};

u32 scheme_count() { return ARRAY_COUNT(s_schemes); }

const ColorScheme* scheme_at(u32 i) { return &s_schemes[i < ARRAY_COUNT(s_schemes) ? i : 0]; }

const ColorScheme* scheme_find(const char* id) {
    if (id)
        for (u32 i = 0; i < ARRAY_COUNT(s_schemes); ++i)
            if (str_ieq(s_schemes[i].id, id)) return &s_schemes[i];
    return &s_schemes[0];
}

// xterm 256-color palette above the 16 scheme colors: 6×6×6 cube, then a 24-step gray ramp.
static u32 palette_256(u32 i) {
    if (i >= 232) {
        const u32 v = 8 + 10 * (i - 232);
        return (v << 16) | (v << 8) | v;
    }
    static const u8 kLevel[6] = { 0, 95, 135, 175, 215, 255 };
    const u32 c = i - 16;
    return ((u32)kLevel[c / 36] << 16) | ((u32)kLevel[(c / 6) % 6] << 8) | kLevel[c % 6];
}

u32 scheme_resolve(const ColorScheme* s, u32 color, bool is_fg, bool bold) {
    switch (color_tag(color)) {
        case COLOR_TAG_RGB: return color & 0xFFFFFF;
        case COLOR_TAG_INDEX: {
            u32 i = color & 0xFF;
            if (bold && i < 8) i += 8;
            return i < 16 ? s->ansi[i] : palette_256(i);
        }
        default: return is_fg ? s->fg : s->bg;
    }
}

}  // namespace sane
