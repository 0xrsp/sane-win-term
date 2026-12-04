// STUB (Phase 0) — agent D replaces this with the theme trimmed from peregrine-decomp (src/app/theme.*).
#include "app/theme.h"
#include <windows.h>

ThemeFonts g_fonts;
Palette g_pal;

static ImFont* load_system_font(const wchar_t* file) {
    wchar_t path[MAX_PATH];
    GetWindowsDirectoryW(path, MAX_PATH);
    wcscat_s(path, L"\\Fonts\\");
    wcscat_s(path, file);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return nullptr;
    char path8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, path, -1, path8, sizeof(path8), nullptr, nullptr);
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path8, 0.0f);
}

void theme_load_fonts() {
    g_fonts.regular = load_system_font(L"segoeui.ttf");
    g_fonts.mono = load_system_font(L"CascadiaMono.ttf");
    if (!g_fonts.mono) g_fonts.mono = load_system_font(L"consola.ttf");
    if (!g_fonts.mono) g_fonts.mono = g_fonts.regular;
}

void theme_apply_style(f32 dpi_scale) {
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.FontSizeBase = 15.0f;
    st.FontScaleDpi = dpi_scale;
}

u32 theme_count() { return 1; }
const char* theme_id(u32) { return "dark"; }
const char* theme_name(u32) { return "Dark"; }
void theme_set(const char*) {}
bool theme_take_change() { return false; }
void theme_system_changed() {}
bool theme_is_dark() { return true; }
void theme_bg_rgb(f32 out[3]) { out[0] = out[1] = out[2] = 0.06f; }
void theme_text_rgb(f32 out[3]) { out[0] = out[1] = out[2] = 0.9f; }
void theme_help(const char*) {}
