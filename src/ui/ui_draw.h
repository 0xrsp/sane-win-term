#pragma once
// Custom-drawn UI pieces shared by the title row, menus, settings and dialogs (DESIGN.md §8): vector icons and the
// few widgets whose ImGui look can't be styled flat enough. Colors come from g_pal (theme.h); every size is in
// pixels at the current DPI. ImGui's own widgets (InputText, Button, tables) are used where styling suffices.
#include "core/types.h"
#include "imgui.h"

namespace sane {

enum UiIcon : u8 { UI_ICON_GEAR, UI_ICON_PLUS, UI_ICON_CLOSE, UI_ICON_UP, UI_ICON_DOWN, UI_ICON_LEFT, UI_ICON_RIGHT };

// ---- drawing -----------------------------------------------------------------------------------------------

f32 ui_px(f32 v);                       // v (px at 100 %) at the current DPI, rounded, >= 1
f32 ui_font_size(f32 px);               // PushFont size (style units) for a whole-pixel `px` (at 100 %) font
ImU32 ui_col(ImVec4 c);                 // with the style alpha (dims inside BeginDisabled)
// An icon centered on `center` (snapped to the pixel grid), `size` = its box edge.
void ui_icon(ImDrawList* dl, UiIcon icon, ImVec2 center, f32 size, ImU32 col);
void ui_check_mark(ImDrawList* dl, ImVec2 center, f32 size, ImU32 col);
// Glyph `cp` of the system icon font (g_fonts.icons) at `px` pixels (rounded to whole pixels), its em box centered
// on `center` and snapped to the pixel grid. Returns false (nothing drawn) when the font or the glyph is missing.
bool ui_font_icon(ImDrawList* dl, u32 cp, ImVec2 center, f32 px, ImU32 col);

// ---- widgets -----------------------------------------------------------------------------------------------

// Quiet icon button: no frame, rounded hover / press fill, glyph in ImGuiCol_Text. `size` = hit box, `icon_size` =
// glyph box.
bool ui_icon_button(const char* id, UiIcon icon, ImVec2 size, f32 icon_size);
bool ui_button_primary(const char* label, ImVec2 size = ImVec2(0, 0));     // filled accent (the one primary action)
// Hairline box / circle; checked = accent outline + accent check / dot, no fill.
bool ui_checkbox(const char* label, bool* v);
bool ui_radio(const char* label, bool active);
// Flat combo field with a chevron; call ImGui::EndCombo() when it returns true. Width: SetNextItemWidth / the
// item width; ImGuiComboFlags_NoPreview gives a square chevron button.
bool ui_combo(const char* id, const char* preview, ImGuiComboFlags flags = 0);
// Segmented control: a hairline outline split by hairline dividers, the chosen option in the primary text color
// on a faint overlay. Returns true on change.
bool ui_segmented(const char* id, const char* const* labels, u32 count, u32* index);
// Flat slider: 2 px track, accent fill, small round knob; Ctrl+click / Enter types a value. The value text is drawn
// by the caller.
bool ui_slider(const char* id, f32* v, f32 v_min, f32 v_max, f32 width);
// Text field (InputTextWithHint) with the accent outline while focused.
bool ui_input(const char* id, const char* hint, char* buf, u32 cap, ImGuiInputTextFlags flags = 0);
void ui_focus_ring();                   // accent outline on the last item while it is active (text fields)

// Menu / combo row: rounded hover highlight inset from the popup edge, selected = thin accent bar, `hint` (shortcut,
// path) right-aligned in the secondary color. Closes the popup on click unless `keep_open`.
bool ui_item(const char* label, bool selected = false, const char* hint = nullptr, bool keep_open = false);
void ui_separator();                    // hairline across the window with vertical breathing room
void ui_section(const char* title);     // small secondary-colored heading
void ui_hint(const char* text);         // wrapped secondary text
// Sidebar entry: secondary text, primary when hovered / selected, selected = thin accent bar; no fill.
bool ui_nav_item(const char* label, bool selected);
// Small rounded pill (e.g. "Admin"): tinted text on a faint fill of the same color. Returns true when clicked.
bool ui_pill_button(const char* label, ImVec4 col);
void ui_pill(ImDrawList* dl, ImVec2 pos, const char* label, ImVec4 col, f32 font_size);   // drawing only
ImVec2 ui_pill_size(const char* label, f32 font_size);

// Popups / dialogs.
bool ui_begin_menu(const char* id, ImGuiWindowFlags flags = 0);     // BeginPopup with menu padding
// Dialog header row: title (semibold, larger) on the left, × on the right edge of `width` (0 = the available
// width). Returns true when × was clicked.
bool ui_dialog_header(const char* title, f32 width = 0.0f);

}  // namespace sane
