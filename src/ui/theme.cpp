// UI theme (DESIGN.md §8): Follow Windows / Light / Dark — flat neutral grays, one blue accent, 1 px hairlines,
// 4 px control / 6 px popup rounding, no shadows — + the fonts (Inter embedded, Segoe UI Semibold for headings,
// Cascadia Mono / Consolas with merged fallbacks).
#include "ui/theme.h"
#include <windows.h>
#include <math.h>
#include <string.h>

namespace sane {

ThemeFonts g_fonts;
Palette g_pal;

static f32 s_scale = 1.0f;

static constexpr ImVec4 rgb(u32 hex, f32 a = 1.0f) {
    return ImVec4(((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f, (hex & 0xFF) / 255.0f, a);
}

ImVec4 theme_mix(ImVec4 a, ImVec4 b, f32 t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

static ImVec4 alpha(ImVec4 c, f32 a) { return ImVec4(c.x, c.y, c.z, a); }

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

// Windows "Choose your app mode" (Settings > Personalization > Colors). Missing value = light.
static bool system_prefers_dark() {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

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

static void to_rgb(u32 hex, f32 out[3]) {
    const ImVec4 c = rgb(hex);
    out[0] = c.x;
    out[1] = c.y;
    out[2] = c.z;
}
void theme_bg_rgb(f32 out[3]) { to_rgb(THEMES[s_cur].page, out); }
f32 theme_scale() { return s_scale; }

// ---- fonts ---------------------------------------------------------------------------------------------

// Sharp text: rasterize at the exact pixel size, no oversampling, glyph advances snapped to pixels. The font data
// is never owned by the atlas: it is the embedded resource or a read-only mapping of the font file.
static ImFontConfig sharp_config(bool merge) {
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;
    cfg.OversampleH = 1;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = true;
    cfg.MergeMode = merge;
    return cfg;
}

namespace {
struct MappedFont {
    const wchar_t* file;
    void* data;
    u32 size;
    bool tried;
};
}  // namespace

// %WINDIR%\Fonts files mapped read-only on first use; kept for the process lifetime (the atlas references them,
// and fallback glyphs are baked lazily). Shared by the UI and mono fonts.
static MappedFont s_files[] = {
    { L"CascadiaMono.ttf" }, { L"consola.ttf" }, { L"segoeui.ttf" }, { L"seguisb.ttf" }, { L"seguisym.ttf" },
    { L"seguiemj.ttf" }, { L"msgothic.ttc" }, { L"msyh.ttc" }, { L"malgun.ttf" }, { L"SegoeIcons.ttf" }, { L"segmdl2.ttf" },
};

// Fallbacks merged after the main font, in lookup order: symbols / box drawing, Japanese (kana + common kanji),
// Chinese (wider Han coverage), Korean (Hangul), emoji (monochrome outlines). Missing files are skipped. Only the
// glyphs actually used are baked, and the files are mapped, so the cost is address space plus the touched pages.
static const wchar_t* const FALLBACKS[] = { L"seguisym.ttf", L"msgothic.ttc", L"msyh.ttc", L"malgun.ttf", L"seguiemj.ttf" };

static ImFont* add_file_font(const wchar_t* file, bool merge);

static void add_fallbacks() {
    for (const wchar_t* f : FALLBACKS) add_file_font(f, true);
}

static MappedFont* map_font(const wchar_t* file) {
    MappedFont* m = nullptr;
    for (MappedFont& f : s_files)
        if (!wcscmp(f.file, file)) m = &f;
    if (!m) return nullptr;
    if (!m->tried) {
        m->tried = true;
        wchar_t path[MAX_PATH];
        const UINT n = GetWindowsDirectoryW(path, MAX_PATH);
        if (n == 0 || n >= MAX_PATH || wcscat_s(path, L"\\Fonts\\") || wcscat_s(path, file)) return nullptr;
        HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return nullptr;
        LARGE_INTEGER size = {};
        if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < 0x7FFFFFFF) {
            if (HANDLE map = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
                m->data = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
                if (m->data) m->size = (u32)size.QuadPart;
                CloseHandle(map);   // the view keeps the mapping alive
            }
        }
        CloseHandle(h);
    }
    return m->data ? m : nullptr;
}

static ImFont* add_file_font(const wchar_t* file, bool merge) {
    MappedFont* m = map_font(file);
    if (!m) return nullptr;
    ImFontConfig cfg = sharp_config(merge);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(m->data, (int)m->size, 0.0f, &cfg);
}

static ImFont* add_embedded_inter() {
    HRSRC res = FindResourceW(nullptr, L"ST_FONT_INTER", MAKEINTRESOURCEW(10));    // 10 = RT_RCDATA
    if (!res) return nullptr;
    HGLOBAL h = LoadResource(nullptr, res);
    const DWORD size = SizeofResource(nullptr, res);
    void* data = h ? LockResource(h) : nullptr;
    if (!data || !size) return nullptr;
    ImFontConfig cfg = sharp_config(false);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data, (int)size, 0.0f, &cfg);
}

// The fonts `given` has (null = none), the others loaded. `inter`: the UI font is the embedded Inter (sane-term.exe's
// resource) when it can be found.
static void load_fonts(const ThemeFonts* given, bool inter) {
    g_fonts = given ? *given : ThemeFonts{};
    // UI: Inter (embedded) → Segoe UI, + the fallbacks (⚙ ▾, CJK tab titles, ...).
    if (!g_fonts.regular) {
        if (inter) g_fonts.regular = add_embedded_inter();
        if (!g_fonts.regular) g_fonts.regular = add_file_font(L"segoeui.ttf", false);
        if (g_fonts.regular) add_fallbacks();
    }
    // Headings (window titles, section labels): Segoe UI Semibold; Inter is embedded in one weight only.
    if (!g_fonts.semibold) g_fonts.semibold = add_file_font(L"seguisb.ttf", false);
    // Terminal: Cascadia Mono → Consolas, + the same fallbacks. Merged sources are only consulted for glyphs the
    // mono font lacks; term_view places every glyph on the cell grid, so their metrics don't matter.
    if (!g_fonts.mono) {
        g_fonts.mono = add_file_font(L"CascadiaMono.ttf", false);
        if (!g_fonts.mono) g_fonts.mono = add_file_font(L"consola.ttf", false);
        if (g_fonts.mono) add_fallbacks();
    }
    // Icons (gear, caption buttons, ...): the font Windows draws its own with. Its em box is ascent + descent, so the
    // ImGui size is the em size. Only the glyphs drawn are baked.
    if (!g_fonts.icons) {
        g_fonts.icons = add_file_font(L"SegoeIcons.ttf", false);
        if (!g_fonts.icons) g_fonts.icons = add_file_font(L"segmdl2.ttf", false);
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
    s.FontSizeBase = roundf(14.0f * scale) / scale;    // whole-pixel body text (14 px at 100 %)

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
