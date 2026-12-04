// Custom-drawn icons and widgets (ui_draw.h, DESIGN.md §8). Widgets follow ImGui's item protocol (ItemSize /
// ItemAdd / ButtonBehavior), so ids, tooltips, disabled state, keyboard navigation and IsItem*() work as usual.
#include "app/ui_draw.h"
#include "app/theme.h"
#include "imgui_internal.h"
#include <math.h>
#include <string.h>

static constexpr f32 PI = 3.14159265f;

f32 ui_px(f32 v) { return fmaxf(1.0f, roundf(v * theme_scale())); }

ImU32 ui_col(ImVec4 c) { return ImGui::GetColorU32(c); }

static ImVec4 with_alpha(ImVec4 c, f32 a) { return ImVec4(c.x, c.y, c.z, a); }

f32 ui_font_size(f32 px) {
    const f32 sc = theme_scale();
    return roundf(px * sc) / sc;
}

// Accent for hovered / pressed filled controls: lighter on dark, darker on light.
static ImVec4 accent_state(bool hovered, bool held) {
    const ImVec4 to = theme_is_dark() ? ImVec4(1, 1, 1, 1) : ImVec4(0, 0, 0, 1);
    return theme_mix(g_pal.accent, to, held ? 0.16f : hovered ? 0.09f : 0.0f);
}

// ---- icons -------------------------------------------------------------------------------------------------

// Even boxes center on a pixel corner, odd ones on a pixel center, so the shape is symmetric on the grid.
static ImVec2 snap_center(ImVec2 c, f32 size) {
    if ((i32)roundf(size) % 2 == 0) return ImVec2(roundf(c.x), roundf(c.y));
    return ImVec2(floorf(c.x) + 0.5f, floorf(c.y) + 0.5f);
}

// "+" from two pixel-exact bars (crisp at any scale), arms of equal length.
static void icon_plus(ImDrawList* dl, ImVec2 c, f32 size, ImU32 col) {
    const f32 th = fmaxf(1.0f, floorf(theme_scale()));
    f32 s = roundf(size);
    if (fmodf(s - th, 2.0f) != 0.0f) s -= 1.0f;
    const f32 x0 = floorf(c.x - s * 0.5f + 0.5f), y0 = floorf(c.y - s * 0.5f + 0.5f), m = (s - th) * 0.5f;
    dl->AddRectFilled(ImVec2(x0, y0 + m), ImVec2(x0 + s, y0 + m + th), col);
    dl->AddRectFilled(ImVec2(x0 + m, y0), ImVec2(x0 + m + th, y0 + m), col);
    dl->AddRectFilled(ImVec2(x0 + m, y0 + m + th), ImVec2(x0 + m + th, y0 + s), col);
}

// "×": two diagonals through pixel centers.
static void icon_close(ImDrawList* dl, ImVec2 c, f32 size, ImU32 col) {
    const f32 th = fmaxf(1.0f, theme_scale());
    const f32 s = roundf(size);
    const f32 x0 = floorf(c.x - s * 0.5f + 0.5f), y0 = floorf(c.y - s * 0.5f + 0.5f);
    dl->AddLine(ImVec2(x0, y0), ImVec2(x0 + s - 1.0f, y0 + s - 1.0f), col, th);     // AddLine adds the +0.5
    dl->AddLine(ImVec2(x0 + s - 1.0f, y0), ImVec2(x0, y0 + s - 1.0f), col, th);
}

// Chevron: a V `size` wide and size / 2 deep, pointing to `dir`.
static void icon_chevron(ImDrawList* dl, ImVec2 c, f32 size, ImGuiDir dir, ImU32 col) {
    const f32 th = fmaxf(1.0f, 1.2f * theme_scale());
    const f32 w = roundf(size) * 0.5f, h = roundf(size * 0.5f) * 0.5f;
    const ImVec2 o = snap_center(c, size);
    ImVec2 a, m, b;
    switch (dir) {
        case ImGuiDir_Up: a = ImVec2(o.x - w, o.y + h); m = ImVec2(o.x, o.y - h); b = ImVec2(o.x + w, o.y + h); break;
        case ImGuiDir_Left: a = ImVec2(o.x + h, o.y - w); m = ImVec2(o.x - h, o.y); b = ImVec2(o.x + h, o.y + w); break;
        case ImGuiDir_Right: a = ImVec2(o.x - h, o.y - w); m = ImVec2(o.x + h, o.y); b = ImVec2(o.x - h, o.y + w); break;
        default: a = ImVec2(o.x - w, o.y - h); m = ImVec2(o.x, o.y + h); b = ImVec2(o.x + w, o.y - h); break;
    }
    dl->PathLineTo(a);
    dl->PathLineTo(m);
    dl->PathLineTo(b);
    dl->PathStroke(col, th);
}

// Gear: 8 trapezoid teeth around a ring, drawn as one closed outline + the center hole (Fluent-style line icon).
static void icon_gear(ImDrawList* dl, ImVec2 c, f32 size, ImU32 col) {
    const f32 th = fmaxf(1.0f, 1.35f * theme_scale());
    const ImVec2 o = snap_center(c, size);
    const f32 ro = roundf(size) * 0.5f - th * 0.5f;     // tooth tips
    const f32 rr = ro * 0.75f;                          // tooth roots
    const i32 teeth = 8;
    const f32 step = 2.0f * PI / (f32)teeth, tip = step * 0.18f, root = step * 0.28f;
    auto at = [&](f32 a, f32 r) { return ImVec2(o.x + cosf(a) * r, o.y + sinf(a) * r); };
    for (i32 k = 0; k < teeth; ++k) {
        const f32 a = (f32)k * step - PI * 0.5f;
        dl->PathLineTo(at(a - root, rr));
        dl->PathLineTo(at(a - tip, ro));
        dl->PathLineTo(at(a + tip, ro));
        dl->PathLineTo(at(a + root, rr));
        dl->PathLineTo(at(a + step * 0.5f, rr * 0.985f));      // valley
    }
    dl->PathStroke(col, th, ImDrawFlags_Closed);
    dl->AddCircle(o, ro * 0.36f, col, 0, th);
}

void ui_icon(ImDrawList* dl, UiIcon icon, ImVec2 center, f32 size, ImU32 col) {
    switch (icon) {
        case UI_ICON_GEAR: icon_gear(dl, center, size, col); break;
        case UI_ICON_PLUS: icon_plus(dl, center, size, col); break;
        case UI_ICON_CLOSE: icon_close(dl, center, size, col); break;
        case UI_ICON_UP: icon_chevron(dl, center, size, ImGuiDir_Up, col); break;
        case UI_ICON_DOWN: icon_chevron(dl, center, size, ImGuiDir_Down, col); break;
        case UI_ICON_LEFT: icon_chevron(dl, center, size, ImGuiDir_Left, col); break;
        case UI_ICON_RIGHT: icon_chevron(dl, center, size, ImGuiDir_Right, col); break;
    }
}

void ui_check_mark(ImDrawList* dl, ImVec2 c, f32 size, ImU32 col) {
    const f32 th = fmaxf(1.0f, 1.5f * theme_scale());
    const f32 s = roundf(size);
    const ImVec2 o(c.x - s * 0.5f, c.y - s * 0.5f);
    dl->PathLineTo(ImVec2(o.x + s * 0.12f, o.y + s * 0.52f));
    dl->PathLineTo(ImVec2(o.x + s * 0.38f, o.y + s * 0.78f));
    dl->PathLineTo(ImVec2(o.x + s * 0.88f, o.y + s * 0.24f));
    dl->PathStroke(col, th);
}

void ui_shadow(ImDrawList* dl, ImVec2 min, ImVec2 max, f32 rounding, f32 spread) {
    const i32 n = (i32)spread;
    for (i32 i = 1; i <= n; ++i) {
        const f32 t = 1.0f - ((f32)i - 0.5f) / (f32)n;
        const ImVec4 c = with_alpha(g_pal.shadow, g_pal.shadow.w * t * t * t);
        const f32 o = (f32)i;
        dl->AddRect(ImVec2(min.x - o, min.y - o), ImVec2(max.x + o, max.y + o), ImGui::ColorConvertFloat4ToU32(c), rounding + o, 1.0f);
    }
}

void ui_window_shadow() {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    w->DrawList->PushClipRect(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), false);
    ui_shadow(w->DrawList, w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y), w->WindowRounding,
              ui_px((w->Flags & ImGuiWindowFlags_Modal) ? 18.0f : 12.0f));
    w->DrawList->PopClipRect();
}

// ---- widgets -----------------------------------------------------------------------------------------------

bool ui_icon_button(const char* id_str, UiIcon icon, ImVec2 size, f32 icon_size) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiID id = w->GetID(id_str);
    const ImRect bb(w->DC.CursorPos, ImVec2(w->DC.CursorPos.x + size.x, w->DC.CursorPos.y + size.y));
    ImGui::ItemSize(size, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    if (hovered || held) w->DrawList->AddRectFilled(bb.Min, bb.Max, ui_col(held ? g_pal.press : g_pal.hover), ImGui::GetStyle().FrameRounding);
    ImGui::RenderNavCursor(bb, id);
    ui_icon(w->DrawList, icon, bb.GetCenter(), icon_size, ImGui::GetColorU32(ImGuiCol_Text));
    return pressed;
}

bool ui_button_primary(const char* label, ImVec2 size) {
    ImGui::PushStyleColor(ImGuiCol_Button, g_pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accent_state(true, false));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, accent_state(true, true));
    ImGui::PushStyleColor(ImGuiCol_Border, g_pal.accent);
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_accent);
    const bool pressed = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return pressed;
}

// Shared by the checkbox and the radio button: box + label on one frame-height row.
namespace {
struct ToggleItem {
    ImRect bb, box;
    ImGuiID id;
    bool hovered, held, pressed;
};
}  // namespace

static bool toggle_item(const char* label, ToggleItem* t) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiStyle& st = ImGui::GetStyle();
    t->id = w->GetID(label);
    const f32 fh = ImGui::GetFrameHeight(), box = roundf(ImGui::GetFontSize() + ui_px(4.0f));
    const ImVec2 ls = ImGui::CalcTextSize(label, nullptr, true);
    const ImVec2 pos = w->DC.CursorPos;
    t->bb = ImRect(pos, ImVec2(pos.x + box + (ls.x > 0.0f ? st.ItemInnerSpacing.x + ls.x : 0.0f), pos.y + fh));
    t->box.Min = ImVec2(pos.x, pos.y + floorf((fh - box) * 0.5f));
    t->box.Max = ImVec2(t->box.Min.x + box, t->box.Min.y + box);
    ImGui::ItemSize(t->bb, st.FramePadding.y);
    if (!ImGui::ItemAdd(t->bb, t->id)) return false;
    t->pressed = ImGui::ButtonBehavior(t->bb, t->id, &t->hovered, &t->held);
    if (ls.x > 0.0f) ImGui::RenderText(ImVec2(t->box.Max.x + st.ItemInnerSpacing.x, pos.y + st.FramePadding.y), label);
    ImGui::RenderNavCursor(t->bb, t->id);
    return true;
}

static ImVec4 unchecked_fill(bool hovered) { return hovered ? theme_mix(g_pal.field, g_pal.text, 0.06f) : g_pal.field; }

bool ui_checkbox(const char* label, bool* v) {
    ToggleItem t;
    if (!toggle_item(label, &t)) return false;
    if (t.pressed) {
        *v = !*v;
        ImGui::MarkItemEdited(t.id);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 r = ui_px(4.0f);
    if (*v) {
        dl->AddRectFilled(t.box.Min, t.box.Max, ui_col(accent_state(t.hovered, t.held)), r);
        ui_check_mark(dl, t.box.GetCenter(), t.box.GetWidth() * 0.62f, ui_col(g_pal.on_accent));
    } else {
        dl->AddRectFilled(t.box.Min, t.box.Max, ui_col(unchecked_fill(t.hovered)), r);
        dl->AddRect(t.box.Min, t.box.Max, ui_col(g_pal.border_strong), r, 1.0f);
    }
    return t.pressed;
}

bool ui_radio(const char* label, bool active) {
    ToggleItem t;
    if (!toggle_item(label, &t)) return false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c = t.box.GetCenter();
    const f32 r = t.box.GetWidth() * 0.5f;
    if (active) {
        dl->AddCircleFilled(c, r, ui_col(accent_state(t.hovered, t.held)));
        dl->AddCircleFilled(c, r * (t.hovered ? 0.46f : 0.40f), ui_col(g_pal.on_accent));
    } else {
        dl->AddCircleFilled(c, r, ui_col(unchecked_fill(t.hovered)));
        dl->AddCircle(c, r - 0.5f, ui_col(g_pal.border_strong), 0, 1.0f);
    }
    if (t.pressed) ImGui::MarkItemEdited(t.id);
    return t.pressed;
}

// A field's 1 px outline: accent while open / active, stronger while hovered.
static void field_border(ImDrawList* dl, const ImRect& bb, bool hovered, bool focused) {
    const f32 r = ImGui::GetStyle().FrameRounding;
    if (focused) {
        dl->AddRect(ImVec2(bb.Min.x - 1.0f, bb.Min.y - 1.0f), ImVec2(bb.Max.x + 1.0f, bb.Max.y + 1.0f),
                    ui_col(with_alpha(g_pal.accent, 0.28f)), r + 1.0f, 1.0f);
        dl->AddRect(bb.Min, bb.Max, ui_col(g_pal.accent), r, 1.0f);
    } else {
        dl->AddRect(bb.Min, bb.Max, ui_col(hovered ? theme_mix(g_pal.border, g_pal.border_strong, 0.45f) : g_pal.border), r, 1.0f);
    }
}

bool ui_combo(const char* id_str, const char* preview, ImGuiComboFlags flags) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    const ImGuiNextWindowDataFlags next_flags = g.NextWindowData.HasFlags;     // BeginCombo's protocol
    g.NextWindowData.ClearFlags();
    if (w->SkipItems) return false;
    const ImGuiStyle& st = g.Style;
    const ImGuiID id = w->GetID(id_str);
    const f32 fh = ImGui::GetFrameHeight();
    const bool no_preview = (flags & ImGuiComboFlags_NoPreview) != 0;
    const f32 width = no_preview ? fh : ImGui::CalcItemWidth();
    const ImRect bb(w->DC.CursorPos, ImVec2(w->DC.CursorPos.x + width, w->DC.CursorPos.y + fh));
    ImGui::ItemSize(bb, st.FramePadding.y);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered, held;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    const ImGuiID popup_id = ImHashStr("##ComboPopup", 0, id);
    bool open = ImGui::IsPopupOpen(popup_id, ImGuiPopupFlags_None);
    if (pressed && !open) {
        ImGui::OpenPopupEx(popup_id, ImGuiPopupFlags_None);
        open = true;
    }

    ImDrawList* dl = w->DrawList;
    dl->AddRectFilled(bb.Min, bb.Max, ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), st.FrameRounding);
    field_border(dl, bb, hovered, open);
    ImGui::RenderNavCursor(bb, id);
    const f32 chevron_w = no_preview ? fh : fh - ui_px(4.0f);
    ui_icon(dl, UI_ICON_DOWN, ImVec2(bb.Max.x - chevron_w * 0.5f, bb.GetCenter().y), ui_px(9.0f), ui_col(g_pal.text_dim));
    if (!no_preview && preview && preview[0]) {
        const f32 x1 = bb.Max.x - chevron_w;
        ImGui::RenderTextEllipsis(dl, ImVec2(bb.Min.x + st.FramePadding.x, bb.Min.y + st.FramePadding.y), ImVec2(x1, bb.Max.y), x1,
                                  preview, nullptr, nullptr);
    }
    if (!open) return false;

    // The popup: 4 px from the field, rows inset by the padding (BeginComboPopup pads by FramePadding.x).
    g.NextWindowData.HasFlags = next_flags;
    const f32 pad = ui_px(4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, pad);
    const bool ok = ImGui::BeginComboPopup(popup_id, ImRect(bb.Min.x, bb.Min.y - pad, bb.Max.x, bb.Max.y + pad), flags);
    ImGui::PopStyleVar(2);
    if (ok) ui_window_shadow();
    return ok;
}

bool ui_segmented(const char* id_str, const char* const* labels, u32 count, u32* index) {
    if (ImGui::GetCurrentWindow()->SkipItems || count == 0) return false;
    const f32 fh = ImGui::GetFrameHeight(), pad = ui_px(3.0f), r = ImGui::GetStyle().FrameRounding;
    f32 seg_w = 0.0f;
    for (u32 i = 0; i < count; ++i) seg_w = fmaxf(seg_w, ImGui::CalcTextSize(labels[i]).x);
    seg_w = roundf(seg_w + ui_px(28.0f));
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), size(seg_w * (f32)count + pad * 2.0f, fh);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), ui_col(g_pal.page), r);
    dl->AddRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), ui_col(g_pal.border), r, 1.0f);

    bool changed = false;
    ImGui::PushID(id_str);
    for (u32 i = 0; i < count; ++i) {
        const ImVec2 a(p0.x + pad + seg_w * (f32)i, p0.y + pad), b(a.x + seg_w, p0.y + fh - pad);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID((int)i);
        if (ImGui::InvisibleButton("##seg", ImVec2(b.x - a.x, b.y - a.y)) && *index != i) {
            *index = i;
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered(), sel = *index == i;
        ImGui::PopID();
        if (sel) {
            dl->AddRectFilled(a, b, ui_col(theme_is_dark() ? theme_mix(g_pal.field, g_pal.text, 0.09f) : g_pal.surface), r - 1.0f);
            dl->AddRect(a, b, ui_col(g_pal.border), r - 1.0f, 1.0f);
        } else if (hovered) {
            dl->AddRectFilled(a, b, ui_col(g_pal.hover), r - 1.0f);
        }
        const ImVec2 ts = ImGui::CalcTextSize(labels[i]);
        dl->AddText(ImVec2(roundf((a.x + b.x - ts.x) * 0.5f), roundf((a.y + b.y - ts.y) * 0.5f)),
                    ui_col(sel || hovered ? g_pal.text : g_pal.text_dim), labels[i]);
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(p0);      // the layout item: the whole control
    ImGui::Dummy(size);
    return changed;
}

bool ui_slider(const char* id_str, f32* v, f32 v_min, f32 v_max, f32 width) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiID id = w->GetID(id_str);
    const f32 fh = ImGui::GetFrameHeight();
    const ImRect bb(w->DC.CursorPos, ImVec2(w->DC.CursorPos.x + width, w->DC.CursorPos.y + fh));
    ImGui::ItemSize(bb, g.Style.FramePadding.y);
    if (!ImGui::ItemAdd(bb, id, nullptr, ImGuiItemFlags_Inputable)) return false;

    const bool hovered = ImGui::ItemHoverable(bb, id, g.LastItemData.ItemFlags);
    if ((hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_None, id)) || g.NavActivateId == id) {
        ImGui::SetActiveID(id, w);
        ImGui::SetFocusID(id, w);
        ImGui::FocusWindow(w);
        g.ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
    }
    const f32 thumb_r = roundf(ui_px(18.0f) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, thumb_r * 2.0f);     // the value maps onto the thumb's travel
    ImRect grab;
    const bool changed = ImGui::SliderBehavior(bb, id, ImGuiDataType_Float, v, &v_min, &v_max, "%.1f", ImGuiSliderFlags_AlwaysClamp, &grab);
    ImGui::PopStyleVar();
    if (changed) ImGui::MarkItemEdited(id);

    ImDrawList* dl = w->DrawList;
    const f32 cy = floorf(bb.GetCenter().y) + 0.5f, tr = ui_px(2.0f);
    const f32 x0 = bb.Min.x + thumb_r, x1 = bb.Max.x - thumb_r;
    const f32 cx = grab.Max.x > grab.Min.x ? roundf(grab.GetCenter().x) : x0;
    const bool active = g.ActiveId == id;
    dl->AddRectFilled(ImVec2(x0, cy - tr), ImVec2(x1, cy + tr), ui_col(g_pal.border_strong), tr);
    dl->AddRectFilled(ImVec2(x0, cy - tr), ImVec2(cx, cy + tr), ui_col(g_pal.accent), tr);
    dl->AddCircleFilled(ImVec2(cx, cy), thumb_r, ui_col(theme_is_dark() ? theme_mix(g_pal.field, g_pal.text, 0.12f) : g_pal.field));
    dl->AddCircle(ImVec2(cx, cy), thumb_r - 0.5f, ui_col(g_pal.border), 0, 1.0f);
    dl->AddCircleFilled(ImVec2(cx, cy), thumb_r * (active ? 0.40f : hovered ? 0.58f : 0.50f), ui_col(accent_state(hovered, active)));
    ImGui::RenderNavCursor(bb, id);
    return changed;
}

void ui_focus_ring() {
    if (!ImGui::IsItemActive()) return;
    field_border(ImGui::GetWindowDrawList(), ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), false, true);
}

bool ui_input(const char* id, const char* hint, char* buf, u32 cap, ImGuiInputTextFlags flags) {
    const bool r = hint ? ImGui::InputTextWithHint(id, hint, buf, cap, flags) : ImGui::InputText(id, buf, cap, flags);
    ui_focus_ring();
    return r;
}

bool ui_item(const char* label, bool selected, const char* hint, bool keep_open) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiID id = w->GetID(label);
    const f32 pad_x = ui_px(10.0f), pad_y = ui_px(5.0f);
    const ImVec2 ls = ImGui::CalcTextSize(label, nullptr, true);
    const f32 hint_w = hint && hint[0] ? ImGui::CalcTextSize(hint).x : 0.0f;
    const f32 need = pad_x * 2.0f + ls.x + (hint_w > 0.0f ? ui_px(32.0f) + hint_w : 0.0f);
    const f32 h = roundf(ImGui::GetTextLineHeight() + pad_y * 2.0f);
    const ImVec2 pos = w->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + fmaxf(need, w->WorkRect.Max.x - pos.x), pos.y + h));
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 0.0f);      // rows touch; the highlight is inset instead
    ImGui::ItemSize(ImVec2(need, h), 0.0f);
    ImGui::PopStyleVar();
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    ImDrawList* dl = w->DrawList;
    const f32 inset = ui_px(1.0f);
    const ImVec2 h0(bb.Min.x, bb.Min.y + inset), h1(bb.Max.x, bb.Max.y - inset);
    if (hovered || selected) dl->AddRectFilled(h0, h1, ui_col(held || (hovered && selected) ? g_pal.press : g_pal.hover), ImGui::GetStyle().MenuItemRounding);
    if (selected) {
        const f32 bw = ui_px(3.0f), bh = roundf(h * 0.42f), by = roundf(bb.GetCenter().y - bh * 0.5f);
        dl->AddRectFilled(ImVec2(h0.x, by), ImVec2(h0.x + bw, by + bh), ui_col(g_pal.accent), bw * 0.5f);
    }
    ImGui::RenderNavCursor(bb, id, ImGuiNavRenderCursorFlags_Compact);
    ImGui::RenderText(ImVec2(bb.Min.x + pad_x, bb.Min.y + pad_y), label);
    if (hint_w > 0.0f) {
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_dim);
        const f32 hx = fmaxf(bb.Min.x + pad_x + ls.x + ui_px(32.0f), bb.Max.x - pad_x - hint_w);
        ImGui::RenderTextEllipsis(dl, ImVec2(hx, bb.Min.y + pad_y), ImVec2(bb.Max.x - pad_x, bb.Max.y), bb.Max.x - pad_x, hint, nullptr, nullptr);
        ImGui::PopStyleColor();
    }
    if (pressed && (w->Flags & ImGuiWindowFlags_Popup) && !keep_open) ImGui::CloseCurrentPopup();
    return pressed;
}

void ui_separator() {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return;
    const f32 pad = ui_px(4.0f);
    const f32 y = w->DC.CursorPos.y + pad;
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 0.0f);
    ImGui::ItemSize(ImVec2(0.0f, pad * 2.0f + 1.0f), 0.0f);
    ImGui::PopStyleVar();
    w->DrawList->AddRectFilled(ImVec2(w->WorkRect.Min.x, y), ImVec2(w->WorkRect.Max.x, y + 1.0f), ui_col(g_pal.border));
}

void ui_section(const char* title) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->DC.CursorPos.y > w->DC.CursorStartPos.y + ui_px(6.0f)) ImGui::Dummy(ImVec2(0.0f, ui_px(10.0f)));     // not first
    ImGui::PushFont(g_fonts.semibold, ui_font_size(13.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_dim);
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void ui_hint(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_dim);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

bool ui_nav_item(const char* label, bool selected) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiID id = w->GetID(label);
    const f32 h = ui_px(34.0f);
    const ImVec2 pos = w->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + ImGui::GetContentRegionAvail().x, pos.y + h));
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, ui_px(2.0f));
    ImGui::ItemSize(bb.GetSize(), 0.0f);
    ImGui::PopStyleVar();
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    ImDrawList* dl = w->DrawList;
    const f32 r = ImGui::GetStyle().FrameRounding;
    if (selected || hovered) dl->AddRectFilled(bb.Min, bb.Max, ui_col(selected || held ? g_pal.press : g_pal.hover), r);
    if (selected) {
        const f32 bw = ui_px(3.0f), bh = ui_px(16.0f), by = roundf(bb.GetCenter().y - bh * 0.5f);
        dl->AddRectFilled(ImVec2(bb.Min.x, by), ImVec2(bb.Min.x + bw, by + bh), ui_col(g_pal.accent), bw * 0.5f);
    }
    ImGui::RenderNavCursor(bb, id);
    const f32 ty = roundf(bb.GetCenter().y - ImGui::GetTextLineHeight() * 0.5f);
    ImGui::RenderText(ImVec2(bb.Min.x + ui_px(14.0f), ty), label);
    return pressed;
}

ImVec2 ui_pill_size(const char* label, f32 font_size) {
    const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(font_size, FLT_MAX, 0.0f, label);
    return ImVec2(roundf(ts.x + ui_px(12.0f)), roundf(font_size + ui_px(5.0f)));
}

static void pill_shape(ImDrawList* dl, ImVec2 pos, ImVec2 size, const char* label, ImVec4 col, f32 font_size, f32 fill_alpha) {
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), ui_col(with_alpha(col, fill_alpha)), size.y * 0.5f);
    const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(font_size, FLT_MAX, 0.0f, label);
    dl->AddText(ImGui::GetFont(), font_size, ImVec2(roundf(pos.x + (size.x - ts.x) * 0.5f), roundf(pos.y + (size.y - ts.y) * 0.5f)),
                ui_col(col), label);
}

void ui_pill(ImDrawList* dl, ImVec2 pos, const char* label, ImVec4 col, f32 font_size) {
    pill_shape(dl, pos, ui_pill_size(label, font_size), label, col, font_size, 0.16f);
}

bool ui_pill_button(const char* label, ImVec4 col) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    const ImGuiID id = w->GetID(label);
    const f32 fs = roundf(ImGui::GetFontSize() * 0.86f);
    const ImVec2 size = ui_pill_size(label, fs);
    const ImRect bb(w->DC.CursorPos, ImVec2(w->DC.CursorPos.x + size.x, w->DC.CursorPos.y + size.y));
    ImGui::ItemSize(size, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered, held;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    pill_shape(w->DrawList, bb.Min, size, label, col, fs, held ? 0.30f : hovered ? 0.22f : 0.12f);
    ImGui::RenderNavCursor(bb, id);
    return pressed;
}

bool ui_begin_menu(const char* id, ImGuiWindowFlags flags) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(5.0f), ui_px(5.0f)));
    const bool open = ImGui::BeginPopup(id, flags);
    ImGui::PopStyleVar();
    if (open) ui_window_shadow();
    return open;
}

bool ui_dialog_header(const char* title, f32 width) {
    const f32 btn = ui_px(30.0f);
    const ImVec2 p0 = ImGui::GetCursorPos();
    const f32 avail = width > 0.0f ? width : ImGui::GetContentRegionAvail().x;
    ImGui::PushFont(g_fonts.semibold, ui_font_size(18.0f));
    ImGui::SetCursorPosY(p0.y + roundf((btn - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    ImGui::SetCursorPos(ImVec2(p0.x + avail - btn, p0.y));
    const bool close = ui_icon_button("##dialog_close", UI_ICON_CLOSE, ImVec2(btn, btn), ui_px(10.0f));
    ImGui::SetCursorPos(ImVec2(p0.x, p0.y + btn));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    return close;
}
