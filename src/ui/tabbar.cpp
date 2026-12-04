// Tab strip (DESIGN.md §8): our own tabs in tabs.cpp order, "+" (new-tab dropdown: pick the shell) and "⚙"
// (settings). In sane-term.exe it is the window's title row (TitleRow: + the caption buttons, every clickable item
// published for the window's hit test, the rest of the row drags the window); embedded, a strip atop the panel.
//
// The strip is custom-drawn (not ImGui's tab bar): flat tabs, the active one filled with the terminal's background
// so it flows into the terminal, × on the active / hovered tab, an "Admin" pill on elevated tabs, drag to reorder,
// middle-click close, a context menu. Tabs shrink to share the width down to a minimum, then the strip scrolls
// (chevrons, mouse wheel) and keeps the active tab in view.
#include "ui/host.h"
#include "ui/hotkeys.h"
#include "ui/newtab_ui.h"
#include "ui/schemes.h"
#include "ui/settings_ui.h"
#include "ui/tabs.h"
#include "ui/theme.h"
#include "ui/ui_draw.h"
#include "core/str.h"
#include "core/textclean.h"
#include "core/timer.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace sane {

namespace {
struct TabRect {
    u32 id;
    f32 x0, x1;
};

struct TabBarState {
    u32 seen_active_id;         // active tab at the end of the last frame (scrolled into view when it changes)
    f32 scroll;                 // strip offset while the tabs overflow
    TabRect prev[TAB_MAX], cur[TAB_MAX];    // tab rects of the last / this frame (drag reorder, popup placement)
    u32 prev_count, cur_count;
    ImVec2 menu_anchor;         // below the "+" button: its right / left edge
    f32 menu_left;
    bool open_menu, open_ctx, open_rename;
    u32 ctx_id, rename_id;      // Tab.id of the context menu / rename popup
    ImVec2 ctx_pos;
    bool ctx_at_tab;            // place the context menu under the tab (keyboard / dev), else at the mouse
    char rename[128];
    char toast[300];
    f64 toast_until;
    f32 row_y1;                 // bottom of the strip at the last draw (screen y): popups open below it
};

// One tab's layout and state for this frame.
struct TabSlot {
    Tab* tab;
    char num[16];               // "[n]"
    char text[300];             // "<short> <title>"
    f32 natural, w;             // wanted / given width
    f32 x0, x1;                 // screen x, scrolled
    bool hovered, show_close, close_hovered, close_held;
};

constexpr f32 ROW_ROUNDING = 6.0f;     // hover fills in the row (px at 100 %); the panels' controls are 4 px

// Strip metrics at the current DPI / font.
struct StripMetrics {
    f32 y0, y1, top, cy;        // strip top / bottom, tab top, text center line (screen y)
    f32 pad_l, pad_r, close, gap, pill_fs;
    f32 min_w, max_w;
};
}  // namespace

static TabBarState s_bar;
static TabSlot s_slots[TAB_MAX];

void tabbar_notify(const char* text, f64 seconds) {
    str_copy(s_bar.toast, sizeof(s_bar.toast), text);
    s_bar.toast_until = timer_now() + seconds;
    app_wake();
}

void tabbar_open_newtab_menu() {
    s_bar.open_menu = true;
    app_wake();
}

static const TabRect* prev_rect(u32 id) {
    for (u32 i = 0; i < s_bar.prev_count; ++i)
        if (s_bar.prev[i].id == id) return &s_bar.prev[i];
    return nullptr;
}

void tabbar_open_context_menu() {
    Tab* t = tabs_active();
    if (!t) return;
    s_bar.ctx_id = t->id;
    s_bar.open_ctx = true;
    s_bar.ctx_at_tab = true;
    app_wake();
}

void tabbar_open_rename() {
    Tab* t = tabs_active();
    if (!t) return;
    s_bar.rename_id = t->id;
    if (t->custom_title[0]) str_copy(s_bar.rename, sizeof(s_bar.rename), t->custom_title);
    else tab_title(t, s_bar.rename, sizeof(s_bar.rename));
    const TabRect* r = prev_rect(t->id);
    s_bar.ctx_pos = ImVec2(r ? r->x0 : ui_px(8.0f), s_bar.row_y1 + ui_px(2.0f));
    s_bar.open_rename = true;
    app_wake();
}

// Last path component of a title ("UCRT64:/k/source/platform" → "platform", "C:\WINDOWS\system32\cmd.exe" →
// "cmd.exe"); empty when the title has no '/' or '\'.
static void short_name(const char* title, char* out, u32 cap) {
    u32 end = (u32)strlen(title);
    while (end > 0 && (title[end - 1] == '/' || title[end - 1] == '\\')) --end;
    u32 start = end;
    while (start > 0 && title[start - 1] != '/' && title[start - 1] != '\\') --start;
    if (start == 0 || start == end) {
        if (cap) out[0] = 0;
        return;
    }
    snprintf(out, cap, "%.*s", (int)(end - start), title + start);
}

// "[<n>]" and "<short> <title>": n = 1-based position (Ctrl+n), short = the title's last path component (omitted
// for renamed tabs and titles without a path). Admin is a pill, not text.
static void tab_label(Tab* t, u32 index, TabSlot* s) {
    char title[256], name[128] = {};
    tab_title(t, title, sizeof(title));
    if (!t->custom_title[0]) short_name(title, name, sizeof(name));
    snprintf(s->num, sizeof(s->num), "[%u]", index + 1);
    snprintf(s->text, sizeof(s->text), "%s%s%s", name, name[0] ? " " : "", title);
}

static void tab_tooltip(Tab* t) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) return;
    char title[256];
    tab_title(t, title, sizeof(title));
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
    ImGui::TextUnformatted(title);
    ImGui::TextDisabled("%s%s", t->profile_name, t->admin ? " (Admin)" : "");
    ImGui::TextDisabled("%s", t->start_dir);
    const u32 st = t->state.load();
    if (st == TAB_EXITED) ImGui::TextDisabled("Exited (code %u)", t->exit_code);
    if (st == TAB_FAILED) ImGui::TextColored(g_pal.error, "Failed: %s", t->error);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// Drag to reorder: past the neighbor's middle (its rect from the last frame), the tab swaps with it.
static void drag_reorder(Tab* t, u32 index, u32 count, Tab** move, i32* move_to) {
    if (!ImGui::IsItemActive() || !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) return;
    const f32 mx = ImGui::GetIO().MousePos.x;
    if (index > 0)
        if (const TabRect* r = prev_rect(tabs_at(index - 1)->id); r && mx < (r->x0 + r->x1) * 0.5f) {
            *move = t;
            *move_to = (i32)index - 1;
        }
    if (index + 1 < count)
        if (const TabRect* r = prev_rect(tabs_at(index + 1)->id); r && mx > (r->x0 + r->x1) * 0.5f) {
            *move = t;
            *move_to = (i32)index + 1;
        }
}

static void bookmark_dir(Tab* t) {
    char dir[CFG_PATH_MAX];
    tab_current_dir(t, dir, sizeof(dir));
    char msg[CFG_PATH_MAX + 48];
    for (u32 i = 0; i < g_config.bookmark_count; ++i) {
        char path[CFG_PATH_MAX];
        config_resolve_dir(g_config.bookmarks[i].path, path, sizeof(path));
        if (str_ieq(path, dir) || str_ieq(g_config.bookmarks[i].path, dir)) {
            snprintf(msg, sizeof(msg), "Already bookmarked: %s", dir);
            tabbar_notify(msg);
            return;
        }
    }
    if (config_add_bookmark(&g_config, "", dir)) {
        app_config_changed();
        snprintf(msg, sizeof(msg), "Bookmarked: %s", dir);
    } else {
        snprintf(msg, sizeof(msg), "Couldn't add the bookmark (the list is full?)");
    }
    tabbar_notify(msg);
}

// ---- popups ------------------------------------------------------------------------------------------------

static void context_menu() {
    if (s_bar.open_ctx) {
        s_bar.open_ctx = false;
        const TabRect* r = s_bar.ctx_at_tab ? prev_rect(s_bar.ctx_id) : nullptr;
        s_bar.ctx_pos = r ? ImVec2(r->x0, s_bar.row_y1 + ui_px(2.0f)) : ImGui::GetMousePos();
        s_bar.ctx_at_tab = false;
        ImGui::OpenPopup("##tabctx");
    }
    ImGui::SetNextWindowPos(s_bar.ctx_pos, ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(ui_px(220.0f), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (!ui_begin_menu("##tabctx")) return;
    Tab* t = tabs_find(s_bar.ctx_id);
    if (!t) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    char keys[32];
    if (ui_item("Duplicate", false, hotkey_name(ACMD_DUPLICATE_TAB, keys, sizeof(keys)))) tabs_duplicate(t);
    if (ui_item("Restart")) tabs_restart(t);
    if (ui_item("Rename\xE2\x80\xA6")) {
        s_bar.rename_id = t->id;
        if (t->custom_title[0]) str_copy(s_bar.rename, sizeof(s_bar.rename), t->custom_title);
        else tab_title(t, s_bar.rename, sizeof(s_bar.rename));
        s_bar.open_rename = true;       // at the context menu's position
    }
    // Duplicate / Restart check admin tabs themselves (tabs_duplicate / tabs_restart).
    if (ui_item("Bookmark current directory") && (!t->admin || tabs_admin_action_allowed())) bookmark_dir(t);
    ui_separator();
    if (ui_item("Close", false, hotkey_name(ACMD_CLOSE_TAB, keys, sizeof(keys)))) tabs_close(t);
    ImGui::EndPopup();
}

static void rename_popup() {
    if (s_bar.open_rename) {
        s_bar.open_rename = false;
        ImGui::OpenPopup("##rename");
    }
    ImGui::SetNextWindowPos(s_bar.ctx_pos, ImGuiCond_Appearing);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(16.0f), ui_px(14.0f)));
    const bool open = ImGui::BeginPopup("##rename");
    ImGui::PopStyleVar();
    if (!open) return;
    Tab* t = tabs_find(s_bar.rename_id);
    if (!t) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const f32 field_w = ImGui::GetFontSize() * 20.0f;
    ui_section("Tab name");
    ImGui::SetNextItemWidth(field_w);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ui_input("##name", "The shell's title", s_bar.rename, sizeof(s_bar.rename),
                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::Dummy(ImVec2(0.0f, ui_px(2.0f)));
    const f32 bw = floorf(ImGui::GetFontSize() * 5.5f), sp = ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + field_w - bw * 2.0f - sp);
    if (ImGui::Button("Cancel", ImVec2(bw, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (ui_button_primary("Rename", ImVec2(bw, 0.0f)) || enter) {
        // An admin tab's name is what the user goes by when typing into it: only real input renames it.
        if (!t->admin || tabs_admin_action_allowed()) text_clean(t->custom_title, sizeof(t->custom_title), s_bar.rename);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void newtab_menu() {
    if (s_bar.open_menu) {
        s_bar.open_menu = false;
        ImGui::OpenPopup("##newtab_menu");
    }
    // Opens below the "+" button, extending away from the nearer window edge.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const bool right_half = s_bar.menu_anchor.x > vp->WorkPos.x + vp->WorkSize.x * 0.5f;
    ImGui::SetNextWindowPos(right_half ? s_bar.menu_anchor : ImVec2(s_bar.menu_left, s_bar.menu_anchor.y), ImGuiCond_Appearing,
                            ImVec2(right_half ? 1.0f : 0.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(floorf(ImGui::GetFontSize() * 24.0f), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (ui_begin_menu("##newtab_menu")) {
        newtab_menu_items();
        ImGui::EndPopup();
    }
}

// ---- strip -------------------------------------------------------------------------------------------------

// `y0`: the strip's top (screen y), `row_h`: its height.
static StripMetrics strip_metrics(f32 y0, f32 row_h) {
    StripMetrics m;
    const f32 fs = ImGui::GetFontSize();
    m.y0 = y0;
    m.y1 = y0 + row_h;
    m.top = y0 + ui_px(5.0f);
    m.cy = y0 + roundf((ui_px(5.0f) + row_h) * 0.5f);
    m.pad_l = ui_px(12.0f);
    m.pad_r = ui_px(6.0f);
    m.close = ui_px(18.0f);
    m.gap = ui_px(6.0f);
    m.pill_fs = roundf(fs * 0.78f);
    m.min_w = ui_px(88.0f);
    m.max_w = ui_px(240.0f);
    return m;
}

static f32 natural_width(const TabSlot& s, const StripMetrics& m) {
    f32 w = m.pad_l + ImGui::CalcTextSize(s.num).x + ImGui::CalcTextSize(" ").x + ImGui::CalcTextSize(s.text).x + m.gap + m.close + m.pad_r;
    if (s.tab->admin) w += ui_pill_size("Admin", m.pill_fs).x + m.gap;
    return fminf(ceilf(w), m.max_w);
}

// Shrinks the widest tabs first until the total fits `avail` (water filling), never below min_w. Returns the total.
static f32 fit_widths(TabSlot* slots, u32 n, f32 avail, f32 min_w) {
    f32 total = 0.0f;
    for (u32 i = 0; i < n; ++i) total += slots[i].natural;
    f32 cap = FLT_MAX;
    if (total > avail && n > 0) {
        // The cap c with sum(min(w_i, c)) == avail: tabs narrower than the even share keep their width.
        f32 rest = avail;
        u32 left = n;
        bool fixed[TAB_MAX] = {};
        for (bool again = true; again && left > 0;) {
            again = false;
            cap = rest / (f32)left;
            for (u32 i = 0; i < n; ++i)
                if (!fixed[i] && slots[i].natural <= cap) {
                    fixed[i] = true;
                    rest -= slots[i].natural;
                    --left;
                    again = true;
                }
        }
        cap = fmaxf(floorf(cap), min_w);
    }
    total = 0.0f;
    for (u32 i = 0; i < n; ++i) {
        slots[i].w = fminf(slots[i].natural, cap);
        total += slots[i].w;
    }
    return total;
}

// The active tab: rounded top corners, flared bottom corners, open at the bottom into the terminal.
static void active_tab_shape(ImDrawList* dl, f32 x0, f32 x1, f32 y0, f32 y1, ImU32 col) {
    const f32 r = ui_px(8.0f), f = ui_px(6.0f);
    const f32 pi = 3.14159265f;
    dl->PathLineTo(ImVec2(x0 - f, y1));
    dl->PathArcTo(ImVec2(x0 - f, y1 - f), f, pi * 0.5f, 0.0f, 6);
    dl->PathArcTo(ImVec2(x0 + r, y0 + r), r, pi, pi * 1.5f, 8);
    dl->PathArcTo(ImVec2(x1 - r, y0 + r), r, pi * 1.5f, pi * 2.0f, 8);
    dl->PathArcTo(ImVec2(x1 + f, y1 - f), f, pi, pi * 0.5f, 6);
    dl->PathFillConcave(col);
}

static ImVec4 rgb4(u32 c) { return ImVec4(((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f, 1.0f); }

static void draw_tabs(ImDrawList* dl, const StripMetrics& m, u32 n, const Tab* active, bool dim_all) {
    const ColorScheme* sc = scheme_find(g_config.scheme);
    const ImVec4 term_bg = rgb4(sc->bg), term_fg = rgb4(sc->fg);
    const f32 y1 = m.y1, r = ui_px(ROW_ROUNDING);
    // Hover fills, separators (between two quiet tabs), then the active tab over its neighbors' edges.
    i32 active_i = -1;
    for (u32 i = 0; i < n; ++i) {
        const TabSlot& s = s_slots[i];
        const bool is_active = s.tab == active;
        if (is_active) active_i = (i32)i;
        if (!is_active && s.hovered)
            dl->AddRectFilled(ImVec2(s.x0 + ui_px(2.0f), m.top + ui_px(2.0f)), ImVec2(s.x1 - ui_px(2.0f), y1 - ui_px(4.0f)),
                              ui_col(g_pal.hover), r);
        if (i + 1 < n) {
            const TabSlot& nx = s_slots[i + 1];
            const bool quiet = !is_active && !s.hovered && nx.tab != active && !nx.hovered;
            const f32 h = ui_px(7.0f);
            if (quiet) dl->AddRectFilled(ImVec2(s.x1, m.cy - h), ImVec2(s.x1 + 1.0f, m.cy + h), ui_col(g_pal.row_border));
        }
    }
    if (active_i >= 0) {
        const TabSlot& s = s_slots[active_i];
        active_tab_shape(dl, s.x0, s.x1, m.top, y1 + 1.0f, ui_col(term_bg));
    }

    const f32 line_h = ImGui::GetTextLineHeight(), ty = roundf(m.cy - line_h * 0.5f);
    for (u32 i = 0; i < n; ++i) {
        const TabSlot& s = s_slots[i];
        const bool is_active = s.tab == active;
        const u32 state = s.tab->state.load();
        const bool dead = state == TAB_EXITED || state == TAB_FAILED;
        ImVec4 fg, bg;
        if (is_active) {
            fg = term_fg;
            bg = term_bg;
            if (dead || dim_all) fg = theme_mix(fg, bg, 0.4f);
        } else {
            fg = s.hovered && !dim_all ? g_pal.text : g_pal.row_text_dim;
            bg = g_pal.page;
            if (dead) fg = theme_mix(fg, bg, 0.35f);
        }
        f32 x = s.x0 + m.pad_l;
        const f32 text_x1 = s.x1 - m.pad_r - m.close - ui_px(2.0f);
        if (s.tab->admin) {
            const ImVec2 ps = ui_pill_size("Admin", m.pill_fs);
            if (x + ps.x + m.gap < text_x1 - ui_px(24.0f)) {
                ui_pill(dl, ImVec2(x, roundf(m.cy - ps.y * 0.5f)), "Admin", g_pal.error, m.pill_fs);
                x += ps.x + m.gap;
            } else {    // too narrow for the pill: a dot
                const f32 d = ui_px(3.0f);
                dl->AddCircleFilled(ImVec2(x + d, m.cy), d, ui_col(g_pal.error));
                x += d * 2.0f + m.gap;
            }
        }
        const char* parts[2] = { s.num, s.text };
        const ImVec4 cols[2] = { theme_mix(fg, bg, 0.38f), fg };
        for (u32 k = 0; k < 2 && x < text_x1; ++k) {
            const char* p = parts[k];
            const char* end = p + strlen(p);
            ImGui::PushStyleColor(ImGuiCol_Text, cols[k]);
            ImGui::RenderTextEllipsis(dl, ImVec2(x, ty), ImVec2(text_x1, ty + line_h), text_x1, p, end, nullptr);
            ImGui::PopStyleColor();
            x += ImGui::CalcTextSize(p, end).x + ImGui::CalcTextSize(" ").x;
        }
        if (s.show_close) {
            const ImVec2 c0(s.x1 - m.pad_r - m.close, roundf(m.cy - m.close * 0.5f)), c1(c0.x + m.close, c0.y + m.close);
            if (s.close_hovered || s.close_held) {      // on the terminal color: an overlay of its own fg
                const ImVec4 over = is_active ? ImVec4(fg.x, fg.y, fg.z, s.close_held ? 0.22f : 0.14f) : g_pal.press;
                dl->AddRectFilled(c0, c1, ui_col(over), ui_px(4.0f));
            }
            ui_icon(dl, UI_ICON_CLOSE, ImVec2((c0.x + c1.x) * 0.5f, (c0.y + c1.y) * 0.5f), ui_px(8.0f),
                    ui_col(s.close_hovered ? fg : theme_mix(fg, bg, 0.2f)));
        }
    }
}

// Full-height flat button in the caption style (the settings gear).
static bool caption_style_button(const char* id, UiIcon icon, ImVec2 pos, ImVec2 size, f32 icon_size, bool dim) {
    ImGui::SetCursorScreenPos(pos);
    const bool pressed = ImGui::InvisibleButton(id, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) dl->AddRectFilled(a, b, ui_col(ImGui::IsItemActive() ? g_pal.press : g_pal.hover));
    ui_icon(dl, icon, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), icon_size, ui_col(dim ? g_pal.row_text_dim : g_pal.text));
    return pressed;
}

// The strip: [margin][tabs][+][free][⚙], as the title row [margin][tabs][+][free: caption][⚙][_ □ ×]. Tabs are
// bottom-aligned, so the active one joins the terminal below; in the title row the band above them is caption too.
void tabbar_draw(const TitleRow* row) {
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const StripMetrics m = strip_metrics(o.y, row ? row->height() : ui_px(32.0f));
    s_bar.row_y1 = m.y1;
    const f32 width = row ? ImGui::GetWindowWidth() : ImGui::GetContentRegionAvail().x;
    const f32 buttons_w = row ? row->buttons_width() : 0.0f;
    const f32 gear_w = row ? buttons_w / 3.0f : ui_px(36.0f), gear_x = o.x + width - buttons_w - gear_w;
    const f32 strip_x0 = o.x + ui_px(8.0f);
    const f32 strip_x1 = fmaxf(strip_x0 + 1.0f, gear_x - (row ? ui_px(40.0f) : ui_px(4.0f)));   // title row: keep some caption
    const f32 plus_w = ui_px(28.0f), plus_gap = ui_px(4.0f), arrow_w = ui_px(22.0f);
    const bool dim_all = !app_window_active();      // the row dims while the window is inactive
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Layout: natural widths, shrunk to fit, else scrolled.
    const u32 n = tabs_count();
    for (u32 i = 0; i < n; ++i) {
        TabSlot& s = s_slots[i];
        s = TabSlot{};
        s.tab = tabs_at(i);
        tab_label(s.tab, i, &s);
        s.natural = natural_width(s, m);
    }
    f32 view_x1 = strip_x1 - plus_gap - plus_w;
    f32 total = fit_widths(s_slots, n, fmaxf(0.0f, view_x1 - strip_x0), m.min_w);
    const bool overflow = total > view_x1 - strip_x0 + 0.5f;
    if (overflow) view_x1 -= arrow_w * 2.0f;
    const f32 view_w = fmaxf(1.0f, view_x1 - strip_x0);

    Tab* act = tabs_active();
    const bool active_changed = act && act->id != s_bar.seen_active_id;
    f32 acc = 0.0f;
    for (u32 i = 0; i < n; ++i) {
        TabSlot& s = s_slots[i];
        if (overflow && active_changed && s.tab == act) {
            if (acc < s_bar.scroll) s_bar.scroll = acc;
            if (acc + s.w > s_bar.scroll + view_w) s_bar.scroll = acc + s.w - view_w;
        }
        s.x0 = acc;
        acc += s.w;
    }
    const bool strip_hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(strip_x0, m.top), ImVec2(view_x1, m.y1));
    if (overflow && strip_hovered) s_bar.scroll -= (ImGui::GetIO().MouseWheel + ImGui::GetIO().MouseWheelH) * ui_px(80.0f);
    s_bar.scroll = overflow ? fminf(fmaxf(s_bar.scroll, 0.0f), total - view_w) : 0.0f;
    for (u32 i = 0; i < n; ++i) {
        s_slots[i].x0 = roundf(strip_x0 + s_slots[i].x0 - s_bar.scroll);
        s_slots[i].x1 = s_slots[i].x0 + s_slots[i].w;
    }

    // Interaction: one invisible button per tab (left: select / drag, middle: close, right: menu) + its ×.
    Tab *picked = nullptr, *close = nullptr, *move = nullptr;
    i32 move_to = 0;
    s_bar.cur_count = 0;
    const bool window_hovered = ImGui::IsWindowHovered();
    ImGui::PushClipRect(ImVec2(strip_x0, m.y0), ImVec2(view_x1, m.y1), true);
    ImGui::PushID("##tabs");
    for (u32 i = 0; i < n; ++i) {
        TabSlot& s = s_slots[i];
        Tab* t = s.tab;
        ImGui::PushID((int)t->id);
        const ImVec2 a(s.x0, m.top), b(s.x1, m.y1);
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        const bool pressed = ImGui::InvisibleButton("##tab", ImVec2(s.w, m.y1 - m.top),
                                                    ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        s.hovered = window_hovered && ImGui::IsMouseHoveringRect(a, b) && ImGui::IsMouseHoveringRect(ImVec2(strip_x0, m.y0), ImVec2(view_x1, m.y1));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) picked = t;
        if (pressed && ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) close = t;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            s_bar.ctx_id = t->id;
            s_bar.open_ctx = true;
        }
        tab_tooltip(t);
        drag_reorder(t, i, n, &move, &move_to);
        if (s_bar.cur_count < TAB_MAX) s_bar.cur[s_bar.cur_count++] = { t->id, s.x0, s.x1 };

        s.show_close = (t == act || s.hovered) && s.w >= m.pad_l + m.close * 2.0f;
        if (s.show_close) {
            ImGui::SetCursorScreenPos(ImVec2(s.x1 - m.pad_r - m.close, roundf(m.cy - m.close * 0.5f)));
            if (ImGui::InvisibleButton("##close", ImVec2(m.close, m.close))) close = t;
            s.close_hovered = ImGui::IsItemHovered();
            s.close_held = ImGui::IsItemActive();
            char keys[32], tip[48];
            snprintf(tip, sizeof(tip), "Close (%s)", hotkey_name(ACMD_CLOSE_TAB, keys, sizeof(keys)));
            theme_help(tip);
        }
        ImGui::PopID();
    }
    draw_tabs(dl, m, n, act, dim_all);
    ImGui::PopID();
    ImGui::PopClipRect();

    // Overflow chevrons, then "+" (right after the tabs, or at the right end of the strip once they overflow).
    const f32 btn_h = m.y1 - m.top - ui_px(4.0f), btn_y = roundf(m.cy - btn_h * 0.5f);
    if (dim_all) ImGui::PushStyleColor(ImGuiCol_Text, g_pal.row_text_dim);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui_px(ROW_ROUNDING));     // hover fills as rounded as the tabs'
    f32 x = overflow ? view_x1 : strip_x0 + total;
    if (overflow) {
        ImGui::SetCursorScreenPos(ImVec2(x, btn_y));
        ImGui::BeginDisabled(s_bar.scroll <= 0.0f);
        if (ui_icon_button("##scroll_left", UI_ICON_LEFT, ImVec2(arrow_w, btn_h), ui_px(8.0f))) s_bar.scroll -= view_w * 0.6f;
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(ImVec2(x + arrow_w, btn_y));
        ImGui::BeginDisabled(s_bar.scroll >= total - view_w);
        if (ui_icon_button("##scroll_right", UI_ICON_RIGHT, ImVec2(arrow_w, btn_h), ui_px(8.0f))) s_bar.scroll += view_w * 0.6f;
        ImGui::EndDisabled();
        x += arrow_w * 2.0f;
    }
    ImGui::SetCursorScreenPos(ImVec2(x + plus_gap, roundf(m.cy - plus_w * 0.5f)));
    if (ui_icon_button("##new_tab", UI_ICON_PLUS, ImVec2(plus_w, plus_w), ui_px(11.0f))) s_bar.open_menu = true;
    ImGui::PopStyleVar();
    if (dim_all) ImGui::PopStyleColor();
    const ImVec2 plus_min = ImGui::GetItemRectMin(), plus_max = ImGui::GetItemRectMax();
    s_bar.menu_anchor = ImVec2(plus_max.x, m.y1 + ui_px(2.0f));
    s_bar.menu_left = plus_min.x;
    char keys[32], tip[64];
    snprintf(tip, sizeof(tip), "New tab (%s: default shell)", hotkey_name(ACMD_NEW_TAB, keys, sizeof(keys)));
    theme_help(tip);
    // Tabs, chevrons and "+" take clicks; the rest of the title row drags the window.
    if (row) row->add_item(ImVec2(strip_x0, m.top), ImVec2(plus_max.x, m.y1));

    memcpy(s_bar.prev, s_bar.cur, sizeof(TabRect) * s_bar.cur_count);
    s_bar.prev_count = s_bar.cur_count;
    if (move) tabs_move(move, move_to);
    if (picked && picked != tabs_active()) tabs_activate(picked);
    if (close) tabs_close(close);
    s_bar.seen_active_id = tabs_active() ? tabs_active()->id : 0;

    newtab_menu();
    context_menu();
    rename_popup();

    // Settings, left of the caption buttons: a flat full-height button like them.
    if (caption_style_button("##settings", UI_ICON_GEAR, ImVec2(gear_x, m.y0), ImVec2(gear_w, m.y1 - m.y0), ui_px(16.0f), dim_all))
        settings_ui_open(SETTINGS_GENERAL);
    if (row) row->add_item(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    snprintf(tip, sizeof(tip), "Settings (%s)", hotkey_name(ACMD_SETTINGS, keys, sizeof(keys)));
    theme_help(tip);

    if (row) row->draw(dl);
    ImGui::SetCursorScreenPos(ImVec2(o.x, m.y1));
}

void tabbar_draw_overlays() {
    if (!s_bar.toast[0]) return;
    const f64 now = timer_now();
    if (now >= s_bar.toast_until) {
        s_bar.toast[0] = 0;
        return;
    }
    app_wake_in(s_bar.toast_until - now);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const f32 pad = ui_px(16.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - pad, vp->WorkPos.y + vp->WorkSize.y - pad), ImGuiCond_Always,
                            ImVec2(1.0f, 1.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(14.0f), ui_px(10.0f)));
    if (ImGui::Begin("##sane_toast", nullptr, flags)) ImGui::TextUnformatted(s_bar.toast);
    ImGui::End();
    ImGui::PopStyleVar();
}

}  // namespace sane
