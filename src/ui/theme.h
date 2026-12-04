#pragma once
// UI theme (DESIGN.md §8): two palettes, Light and Dark ("Follow Windows" picks one), the ImGui style built from
// them, and the fonts. Custom-drawn widgets (ui_draw.h) read g_pal directly.
#include "core/types.h"
#include "imgui.h"

namespace sane {

struct ThemeFonts {
    ImFont* regular;    // Inter Regular (embedded), Segoe UI fallback
    ImFont* semibold;   // Segoe UI Semibold (headings), else = regular
    ImFont* mono;       // Cascadia Mono, Consolas fallback (+ merged symbol / emoji fallbacks)
    ImFont* icons;      // Segoe Fluent Icons (Windows 11), else Segoe MDL2 Assets; null when neither exists
};
extern ThemeFonts g_fonts;

// One neutral ramp + one accent per mode.
struct Palette {
    ImVec4 page;            // title row, main window background
    ImVec4 surface;         // popups, menus, settings, dialogs
    ImVec4 field;           // inputs, combos
    ImVec4 border;          // 1 px hairlines: window / popup / field / button outlines, separators
    ImVec4 border_strong;   // checkbox / radio outlines, hovered fields and buttons
    ImVec4 hover, press;    // translucent overlays for hovered / pressed items, any background
    ImVec4 text, text_dim;  // primary / secondary text
    ImVec4 row_border, row_text_dim;    // the title row's hairlines / secondary text (a step brighter)
    ImVec4 accent, on_accent;
    ImVec4 error, warn, ok; // error also marks admin tabs
};
extern Palette g_pal;

void theme_load_fonts();
// Embedded hosts (sane_term.h: set_fonts): their fonts; null members are loaded from %WINDIR%\Fonts as
// theme_load_fonts does (Segoe UI instead of the embedded Inter).
void theme_use_fonts(const ThemeFonts* given);
// `scale` = the UI chrome scale: window DPI scale × interface zoom (Config.ui_scale). Every chrome size (style,
// UI fonts, title row, menus, settings, dialogs) derives from it through theme_scale() / ui_px(); the terminal
// text does not (term_view sizes it from the DPI alone).
void theme_apply_style(f32 scale);
// Embedded hosts (sane_term.h: set_look): the palette of the light / dark theme and the chrome scale, without
// touching the host's ImGui style.
void theme_set_embedded(bool dark, f32 scale);
u32 theme_count();
const char* theme_id(u32 i);            // "system", "light", "dark"
const char* theme_name(u32 i);          // "Follow Windows", "Light", "Dark"
void theme_set(const char* id);         // unknown → "system"; takes effect between frames
bool theme_take_change();               // true once after the effective theme changed
void theme_system_changed();            // WM_SETTINGCHANGE "ImmersiveColorSet"
bool theme_is_dark();
void theme_bg_rgb(f32 out[3]);          // page color (clear color / window class brush)
void theme_help(const char* text);      // tooltip for the item just drawn
f32 theme_scale();                      // chrome scale (DPI × zoom) last passed to theme_apply_style
ImVec4 theme_mix(ImVec4 a, ImVec4 b, f32 t);

}  // namespace sane
