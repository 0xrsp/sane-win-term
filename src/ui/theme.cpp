// UI theme (DESIGN.md §8): Follow Windows / Light / Dark — flat neutral grays, one blue accent, 1 px hairlines,
// 4 px control / 6 px popup rounding, no shadows — + the fonts (Inter embedded, Segoe UI Semibold for headings,
// Cascadia Mono / Consolas with merged fallbacks).
#include "ui/theme.h"
#include "zc/colors.h"
#include "zc/fonts.h"
#include "zc/win_style.h"
#include <math.h>
#include <string.h>

namespace sane {

ThemeFonts g_fonts;
Palette g_pal;

static f32 s_scale = 1.0f;

ImVec4 theme_mix(ImVec4 a, ImVec4 b, f32 t) { return mix(a, b, t); }

// ---- palettes ------------------------------------------------------------------------------------------
// Colors as 0xRRGGBB. One neutral ramp (page < surface < field, hairline borders) and one accent per mode; hover /
// press are overlays of the text color so they work on any background (title row, popups, the terminal's tab).
namespace {
struct ThemeDef {
    bool dark;
    u32 page, surface, field, border, border_strong, text, dim, row_border, row_dim, accent, error, warn, ok;
    f32 hover, press;     // overlay alphas
};
}  // namespace

static const ThemeDef THEMES[] = {
    { false, 0xF3F3F3, 0xFFFFFF, 0xF7F7F7, 0xE5E5E5, 0xBDBDBD, 0x1A1A1A, 0x737373, 0xDEDEDE, 0x6B6B6B, 0x0A64D8, 0xC42B1C, 0x9D5D00, 0x0F7B0F, 0.055f, 0.09f },
    { true, 0x1B1B1B, 0x181818, 0x202020, 0x2E2E2E, 0x4C4C4C, 0xE6E6E6, 0x8A8A8A, 0x383838, 0x9B9B9B, 0x4A90E2, 0xF07A74, 0xE5B33E, 0x6CCB5F, 0.065f, 0.10f },
};
enum : u32 { ROW_LIGHT, ROW_DARK };

static Palette make_palette(const ThemeDef* d) {
    Palette p;
    p.page = rgb(d->page);
    p.surface = rgb(d->surface);
    p.field = rgb(d->field);
    p.border = rgb(d->border);
    p.border_strong = rgb(d->border_strong);
    p.text = rgb(d->text);
    p.text_dim = rgb(d->dim);
    p.row_border = rgb(d->row_border);
    p.row_text_dim = rgb(d->row_dim);
    p.hover = alpha(p.text, d->hover);
    p.press = alpha(p.text, d->press);
    p.accent = rgb(d->accent);
    p.on_accent = rgb(0xFFFFFF);
    p.error = rgb(d->error);
    p.warn = rgb(d->warn);
    p.ok = rgb(d->ok);
    return p;
}

// ---- theme choice --------------------------------------------------------------------------------------

enum : u32 { MODE_SYSTEM, MODE_LIGHT, MODE_DARK, MODE_COUNT };
static const char* const MODE_IDS[MODE_COUNT] = { "system", "light", "dark" };
static const char* const MODE_NAMES[MODE_COUNT] = { "Follow Windows", "Light", "Dark" };

static u32 s_mode = MODE_SYSTEM;
static u32 s_cur = ROW_DARK;            // effective row in THEMES
static bool s_changed = false;

static u32 row_of(u32 mode) {
    if (mode == MODE_SYSTEM) return system_prefers_dark() ? ROW_DARK : ROW_LIGHT;
    return mode == MODE_LIGHT ? ROW_LIGHT : ROW_DARK;
}

static void set_current(u32 row) {
    if (row != s_cur) { s_cur = row; s_changed = true; }
}

u32 theme_count() { return MODE_COUNT; }
const char* theme_id(u32 i) { return i < MODE_COUNT ? MODE_IDS[i] : "system"; }
const char* theme_name(u32 i) { return i < MODE_COUNT ? MODE_NAMES[i] : "?"; }

void theme_set(const char* id) {
    s_mode = MODE_SYSTEM;
    for (u32 i = 0; id && i < MODE_COUNT; ++i)
        if (!_stricmp(id, MODE_IDS[i])) s_mode = i;
    set_current(row_of(s_mode));
}

void theme_system_changed() {
    if (s_mode == MODE_SYSTEM) set_current(row_of(MODE_SYSTEM));
}

bool theme_take_change() {
    const bool c = s_changed;
    s_changed = false;
    return c;
}

bool theme_is_dark() { return THEMES[s_cur].dark; }

void theme_bg_rgb(f32 out[3]) { rgb3(THEMES[s_cur].page, out); }
f32 theme_scale() { return s_scale; }

// ---- fonts ---------------------------------------------------------------------------------------------

// Fallbacks merged after the main font, in lookup order (zc default_fallback_fonts): symbols / box drawing,
// Japanese, Chinese, Korean, emoji. Missing files are skipped; font files are mapped read-only and only the glyphs
// actually used are baked.
static void add_fallbacks() {
    u32 n = 0;
    const wchar_t* const* files = default_fallback_fonts(&n);
    add_fallback_fonts(files, n);
}

// The fonts `given` has (null = none), the others loaded. `inter`: the UI font is the embedded Inter (sane-term.exe's
// resource) when it can be found.
static void load_fonts(const ThemeFonts* given, bool inter) {
    g_fonts = given ? *given : ThemeFonts{};
    // UI: Inter (embedded) → Segoe UI, + the fallbacks (⚙ ▾, CJK tab titles, ...).
    if (!g_fonts.regular) {
        if (inter) g_fonts.regular = add_embedded_font(nullptr, L"ST_FONT_INTER");
        if (!g_fonts.regular) g_fonts.regular = add_file_font(L"segoeui.ttf", false);
        if (g_fonts.regular) add_fallbacks();
    }
    // Headings (window titles, section labels): Segoe UI Semibold; Inter is embedded in one weight only.
    if (!g_fonts.semibold) g_fonts.semibold = add_file_font(L"seguisb.ttf", false);
    // Terminal: Cascadia Mono → Consolas, + the same fallbacks. Merged sources are only consulted for glyphs the
    // mono font lacks; term_view places every glyph on the cell grid, so their metrics don't matter.
    if (!g_fonts.mono) {
        g_fonts.mono = add_mono_font();
        if (g_fonts.mono) add_fallbacks();
    }
    // Icons (gear, caption buttons, ...): the font Windows draws its own with. Its em box is ascent + descent, so the
    // ImGui size is the em size. Only the glyphs drawn are baked.
    if (!g_fonts.icons) {
        static const wchar_t* const ICONS[] = { L"SegoeIcons.ttf", L"segmdl2.ttf" };
        g_fonts.icons = add_first_file_font(ICONS, ARRAY_COUNT(ICONS), false);
    }
    if (!g_fonts.regular) g_fonts.regular = ImGui::GetIO().Fonts->AddFontDefault();
    if (!g_fonts.mono) g_fonts.mono = g_fonts.regular;
    if (!g_fonts.semibold) g_fonts.semibold = g_fonts.regular;
}

void theme_load_fonts() { load_fonts(nullptr, true); }
void theme_use_fonts(const ThemeFonts* given) { load_fonts(given, false); }

// ---- style ---------------------------------------------------------------------------------------------

void theme_apply_style(f32 scale) {
    s_scale = scale;
    g_pal = make_palette(&THEMES[s_cur]);
    const Palette& p = g_pal;

    ImGuiStyle& s = ImGui::GetStyle();
    const f32 font_scale_main = s.FontScaleMain;
    s = ImGuiStyle();
    s.WindowPadding = ImVec2(10, 8);            // tooltips, toast; menus / dialogs / settings push their own
    s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing = ImVec2(8, 8);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.CellPadding = ImVec2(8, 5);
    s.IndentSpacing = 16;
    s.ScrollbarSize = 10;
    s.ScrollbarPadding = 2;
    s.GrabMinSize = 10;
    s.WindowRounding = 6;
    s.ChildRounding = 4;
    s.FrameRounding = 4;
    s.PopupRounding = 6;
    s.ScrollbarRounding = 8;
    s.GrabRounding = 4;
    s.TabRounding = 4;
    s.MenuItemRounding = 4;
    s.SelectableRounding = 4;
    s.WindowBorderSize = 1;
    s.ChildBorderSize = 1;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 1;
    s.TabBorderSize = 0;
    s.TabBarBorderSize = 0;
    s.TabBarOverlineSize = 0;
    s.SeparatorTextBorderSize = 1;
    s.DisabledAlpha = 0.4f;
    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
    s.FontScaleMain = font_scale_main;
    s.FontSizeBase = snap_font_size(14.0f, scale);    // whole-pixel body text (14 px at 100 %)

    // Everything is flat: fills from the ramp, 1 px borders, overlays for hover / press. Title bars, tabs and grips
    // are never ImGui's (titlebar.cpp, tabbar.cpp, ui_draw.cpp draw their own).
    ImVec4* c = s.Colors;
    const ImVec4 none = { 0, 0, 0, 0 };
    const bool dark = theme_is_dark();
    for (int i = 0; i < ImGuiCol_COUNT; ++i) c[i] = none;
    c[ImGuiCol_Text] = p.text;
    c[ImGuiCol_TextDisabled] = p.text_dim;
    c[ImGuiCol_WindowBg] = p.surface;
    c[ImGuiCol_PopupBg] = p.surface;
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = p.surface;
    c[ImGuiCol_MenuBarBg] = p.surface;
    c[ImGuiCol_Border] = p.border;
    c[ImGuiCol_FrameBg] = p.field;
    c[ImGuiCol_FrameBgHovered] = theme_mix(p.field, p.text, 0.035f);
    c[ImGuiCol_FrameBgActive] = p.field;
    c[ImGuiCol_ScrollbarGrab] = alpha(p.text, dark ? 0.20f : 0.24f);
    c[ImGuiCol_ScrollbarGrabHovered] = alpha(p.text, dark ? 0.32f : 0.36f);
    c[ImGuiCol_ScrollbarGrabActive] = alpha(p.text, dark ? 0.42f : 0.46f);
    c[ImGuiCol_CheckMark] = p.accent;
    c[ImGuiCol_SliderGrab] = p.accent;
    c[ImGuiCol_SliderGrabActive] = p.accent;
    c[ImGuiCol_Button] = none;                          // secondary buttons: no fill, 1 px border, overlay on hover
    c[ImGuiCol_ButtonHovered] = p.hover;
    c[ImGuiCol_ButtonActive] = p.press;
    c[ImGuiCol_Header] = p.hover;
    c[ImGuiCol_HeaderHovered] = p.hover;
    c[ImGuiCol_HeaderActive] = p.press;
    c[ImGuiCol_Separator] = p.border;
    c[ImGuiCol_SeparatorHovered] = p.border;
    c[ImGuiCol_SeparatorActive] = p.accent;
    c[ImGuiCol_InputTextCursor] = p.text;
    c[ImGuiCol_TableHeaderBg] = none;
    c[ImGuiCol_TableBorderStrong] = p.border;
    c[ImGuiCol_TableBorderLight] = p.border;
    c[ImGuiCol_TableRowBgAlt] = alpha(p.text, 0.025f);
    c[ImGuiCol_TextSelectedBg] = alpha(p.accent, dark ? 0.40f : 0.25f);
    c[ImGuiCol_TextLink] = p.accent;
    c[ImGuiCol_NavCursor] = p.accent;
    c[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0.2f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, dark ? 0.40f : 0.18f);
}

void theme_set_embedded(bool dark, f32 scale) {
    s_mode = dark ? MODE_DARK : MODE_LIGHT;
    s_cur = dark ? ROW_DARK : ROW_LIGHT;
    s_changed = false;
    s_scale = scale > 0.0f ? scale : 1.0f;
    g_pal = make_palette(&THEMES[s_cur]);
}

void theme_help(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

}  // namespace sane
