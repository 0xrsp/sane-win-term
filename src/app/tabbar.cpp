// Tab bar (DESIGN.md §8): tabs in tabs.cpp order, admin tabs tinted, drag to reorder, × / middle-click close, a
// context menu per tab, and the trailing "+" (new-tab dropdown: pick the shell) and "⚙" (settings) buttons. It is
// the window's title row (titlebar.h): every clickable item is published with titlebar_add_item for the hit test,
// the rest of the row drags the window.
//
// The tab order lives in tabs.cpp. ImGui only keeps its own order for tabs it already knows, so it is overwritten
// with ours every frame (before the tab bar lays out), and dragging is done here rather than by ImGui's Reorderable
// flag. Selection: a tab activated by the app (hotkey, new tab, close) is forced with SetSelected until ImGui shows
// it; otherwise the tab ImGui shows (user click) becomes the active one.
#include "app/app.h"
#include "app/hotkeys.h"
#include "app/newtab_ui.h"
#include "app/settings_ui.h"
#include "app/tabs.h"
#include "app/theme.h"
#include "app/titlebar.h"
#include "core/str.h"
#include "core/timer.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <string.h>

namespace {
struct TabRect {
    u32 id;
    f32 x0, x1;
};

struct TabBarState {
    u32 force_id;               // Tab.id the app activated; forced until ImGui shows it
    u32 force_frames;
    u32 seen_active_id;         // active tab at the end of the last frame
    TabRect prev[TAB_MAX], cur[TAB_MAX];    // tab rects of the last / this frame (drag reorder, popup placement)
    u32 prev_count, cur_count;
    ImVec2 menu_anchor;         // bottom-right of the "+" button
    f32 menu_left;              // its left edge
    bool open_menu, open_ctx, open_rename;
    u32 ctx_id, rename_id;      // Tab.id of the context menu / rename popup
    ImVec2 ctx_pos;
    bool ctx_at_tab;            // place the context menu under the tab (keyboard / dev), else at the mouse
    char rename[128];
    char toast[300];
    f64 toast_until;
};
}  // namespace

static TabBarState s_bar;

void tabbar_notify(const char* text) {
    str_copy(s_bar.toast, sizeof(s_bar.toast), text);
    s_bar.toast_until = timer_now() + 2.5;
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

// "[<n>] Admin · <short> <title>###tab<id>": n = 1-based position (Ctrl+n), short = the title's last path component
// (omitted for renamed tabs and titles without a path), "##" in titles broken up (ImGui would cut the label there).
static void tab_label(Tab* t, u32 index, char* out, u32 cap) {
    char title[256], name[128] = {};
    tab_title(t, title, sizeof(title));
    if (!t->custom_title[0]) short_name(title, name, sizeof(name));
    char text[400];
    snprintf(text, sizeof(text), "[%u] %s%s%s%s", index + 1, t->admin ? "Admin \xC2\xB7 " : "", name, name[0] ? " " : "", title);
    char clean[400];
    u32 n = 0;
    for (const char* s = text; *s && n + 4 < sizeof(clean); ++s) {
        clean[n++] = *s;
        if (*s == '#' && s[1] == '#') clean[n++] = ' ';
    }
    clean[n] = 0;
    snprintf(out, cap, "%s###tab%u", clean, t->id);
}

// Overwrites ImGui's order of our tabs with tabs.cpp's (the slots of other items — buttons — are kept).
static void push_order(ImGuiTabBar* tb, const ImGuiID* ids, u32 n) {
    i32 slots[TAB_MAX];
    ImGuiTabItem items[TAB_MAX];
    u32 m = 0;
    for (int k = 0; k < tb->Tabs.Size && m < TAB_MAX; ++k)
        for (u32 i = 0; i < n; ++i)
            if (tb->Tabs[k].ID == ids[i]) { slots[m++] = k; break; }
    u32 w = 0;
    for (u32 i = 0; i < n; ++i)
        for (u32 j = 0; j < m; ++j)
            if (tb->Tabs[slots[j]].ID == ids[i]) { items[w++] = tb->Tabs[slots[j]]; break; }
    if (w != m) return;
    for (u32 j = 0; j < m; ++j) tb->Tabs[slots[j]] = items[j];
}

static void push_admin_colors() {
    const ImVec4 e = g_pal.error;
    ImGui::PushStyleColor(ImGuiCol_Tab, theme_mix(g_pal.page, e, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_TabHovered, theme_mix(g_pal.page, e, 0.20f));
    ImGui::PushStyleColor(ImGuiCol_TabSelected, theme_mix(g_pal.surface, e, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, e);
    ImGui::PushStyleColor(ImGuiCol_TabDimmed, theme_mix(g_pal.page, e, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_TabDimmedSelected, theme_mix(g_pal.surface, e, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_TabDimmedSelectedOverline, e);
}
constexpr int ADMIN_COLORS = 7;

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

static void context_menu() {
    if (s_bar.open_ctx) {
        s_bar.open_ctx = false;
        if (s_bar.ctx_at_tab) {
            const TabRect* r = prev_rect(s_bar.ctx_id);
            s_bar.ctx_pos = r ? ImVec2(r->x0, ImGui::GetWindowPos().y + ImGui::GetWindowHeight()) : ImGui::GetMousePos();
        } else {
            s_bar.ctx_pos = ImGui::GetMousePos();
        }
        s_bar.ctx_at_tab = false;
        ImGui::OpenPopup("##tabctx");
    }
    ImGui::SetNextWindowPos(s_bar.ctx_pos, ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("##tabctx")) return;
    Tab* t = tabs_find(s_bar.ctx_id);
    if (!t) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    char keys[32];
    if (ImGui::MenuItem("Duplicate", hotkey_name(ACMD_DUPLICATE_TAB, keys, sizeof(keys)))) tabs_duplicate(t);
    if (ImGui::MenuItem("Restart")) tabs_restart(t);
    if (ImGui::MenuItem("Rename\xE2\x80\xA6")) {
        s_bar.rename_id = t->id;
        if (t->custom_title[0]) str_copy(s_bar.rename, sizeof(s_bar.rename), t->custom_title);
        else tab_title(t, s_bar.rename, sizeof(s_bar.rename));
        s_bar.open_rename = true;
    }
    if (ImGui::MenuItem("Bookmark current directory")) bookmark_dir(t);
    ImGui::Separator();
    if (ImGui::MenuItem("Close", hotkey_name(ACMD_CLOSE_TAB, keys, sizeof(keys)))) tabs_close(t);
    ImGui::EndPopup();
}

static void rename_popup() {
    if (s_bar.open_rename) {
        s_bar.open_rename = false;
        ImGui::OpenPopup("##rename");
    }
    ImGui::SetNextWindowPos(s_bar.ctx_pos, ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("##rename")) return;
    Tab* t = tabs_find(s_bar.rename_id);
    if (!t) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    ImGui::TextUnformatted("Tab name");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("##name", s_bar.rename, sizeof(s_bar.rename),
                                        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::TextDisabled("Empty: the shell's title");
    if (enter || ImGui::Button("OK")) {
        str_copy(t->custom_title, sizeof(t->custom_title), s_bar.rename);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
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
    if (ImGui::BeginPopup("##newtab_menu")) {
        newtab_menu_items();
        ImGui::EndPopup();
    }
}

// The title row (titlebar.h): [margin][tabs "+"][free: caption][⚙][_ □ ×]. Tabs are bottom-aligned, so the
// selected one joins the terminal below; the space above them is caption too.
void tabbar_draw() {
    const f32 sc = theme_scale();
    const f32 row_h = titlebar_height(), width = ImGui::GetWindowWidth(), fs = ImGui::GetFontSize();
    const f32 margin = floorf(8.0f * sc), drag_min = floorf(32.0f * sc), gear_w = roundf(40.0f * sc);
    const f32 pad_y = fmaxf(floorf(2.0f * sc), floorf((row_h - floorf(6.0f * sc) - fs) * 0.5f));
    const f32 tab_h = fs + pad_y * 2.0f, strip_y = row_h - tab_h;
    const f32 gear_x = width - titlebar_buttons_width() - gear_w;
    const bool dim_all = !app_window_active();      // the row dims while the window is inactive
    ImGui::SetCursorPos(ImVec2(margin, strip_y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##strip", ImVec2(fmaxf(1.0f, gear_x - drag_min - margin), tab_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();

    const ImGuiTabBarFlags bar_flags = ImGuiTabBarFlags_FittingPolicyMixed | ImGuiTabBarFlags_DrawSelectedOverline;
    ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, pad_y);      // the tab height
    if (ImGui::BeginTabBar("##tabs", bar_flags)) {
        ImGuiTabBar* tb = ImGui::GetCurrentTabBar();
        const u32 n = tabs_count();
        ImGuiID ids[TAB_MAX];
        char labels[TAB_MAX][300];
        for (u32 i = 0; i < n; ++i) {
            tab_label(tabs_at(i), i, labels[i], sizeof(labels[i]));
            ids[i] = ImGui::GetID(labels[i]);      // == the tab item's id (same ID stack as BeginTabItem)
        }
        push_order(tb, ids, n);

        Tab* act = tabs_active();
        if (act && act->id != s_bar.seen_active_id) {
            s_bar.force_id = act->id;
            s_bar.force_frames = 0;
        }
        if (s_bar.force_id && (!tabs_find(s_bar.force_id) || ++s_bar.force_frames > 6)) s_bar.force_id = 0;

        const ImGuiStyle& st = ImGui::GetStyle();
        const f32 max_w = floorf(fs * 16.0f);
        Tab *picked = nullptr, *close = nullptr, *move = nullptr;
        i32 move_to = 0;
        f32 items_x1 = tb->BarRect.Min.x;        // right end of the clickable part of the bar
        s_bar.cur_count = 0;
        for (u32 i = 0; i < n; ++i) {
            Tab* t = tabs_at(i);
            const u32 state = t->state.load();
            const bool dead = state == TAB_EXITED || state == TAB_FAILED;
            if (t->admin) push_admin_colors();
            if (dead || dim_all) ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
            const f32 w = ImGui::CalcTextSize(labels[i], nullptr, true).x + st.FramePadding.x * 2.0f + fs + st.ItemInnerSpacing.x;
            if (w > max_w) ImGui::SetNextItemWidth(max_w);
            bool open = true;
            const ImGuiTabItemFlags flags = ImGuiTabItemFlags_NoTooltip | (t->id == s_bar.force_id ? ImGuiTabItemFlags_SetSelected : 0);
            const bool selected = ImGui::BeginTabItem(labels[i], &open, flags);
            if (dead || dim_all) ImGui::PopStyleColor();
            if (t->admin) ImGui::PopStyleColor(ADMIN_COLORS);
            if (s_bar.cur_count < TAB_MAX)
                s_bar.cur[s_bar.cur_count++] = { t->id, ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().x };
            items_x1 = fmaxf(items_x1, ImGui::GetItemRectMax().x);
            tab_tooltip(t);
            drag_reorder(t, i, n, &move, &move_to);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                s_bar.ctx_id = t->id;
                s_bar.open_ctx = true;
            }
            if (selected) {
                ImGui::EndTabItem();
                if (!s_bar.force_id || t->id == s_bar.force_id) picked = t;
                if (t->id == s_bar.force_id) s_bar.force_id = 0;
            }
            if (!open) close = t;
        }

        char keys[32], tip[64];
        // "+" picks the shell; the default shell (startup tab) opens with the hotkey. Trailing: right after the tabs,
        // or at the right end of the bar once they overflow.
        if (dim_all) ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
        if (ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) s_bar.open_menu = true;
        if (dim_all) ImGui::PopStyleColor();
        s_bar.menu_anchor = ImVec2(ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        s_bar.menu_left = ImGui::GetItemRectMin().x;
        items_x1 = fmaxf(items_x1, ImGui::GetItemRectMax().x);
        snprintf(tip, sizeof(tip), "New tab (%s: default shell)", hotkey_name(ACMD_NEW_TAB, keys, sizeof(keys)));
        theme_help(tip);
        // Tabs, "+" and (when the tabs overflow) the scroll arrows take clicks; the rest of the row drags the window.
        if (tb->ScrollButtonEnabled) items_x1 = tb->BarRect.Max.x;
        titlebar_add_item(ImVec2(tb->BarRect.Min.x, tb->BarRect.Min.y), ImVec2(fminf(items_x1, tb->BarRect.Max.x), row_h));
        ImGui::EndTabBar();

        memcpy(s_bar.prev, s_bar.cur, sizeof(TabRect) * s_bar.cur_count);
        s_bar.prev_count = s_bar.cur_count;
        if (move) tabs_move(move, move_to);
        if (picked && picked != tabs_active()) tabs_activate(picked);
        if (close) tabs_close(close);       // closing the active tab: its neighbor gets forced next frame
        else s_bar.seen_active_id = tabs_active() ? tabs_active()->id : 0;
    }
    ImGui::PopStyleVar();

    newtab_menu();
    context_menu();
    rename_popup();
    ImGui::EndChild();

    // Settings, left of the caption buttons: a flat full-height button like them, with a larger glyph.
    ImGui::SetCursorPos(ImVec2(gear_x, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    if (dim_all) ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.35f);
    const bool gear = ImGui::Button("\xE2\x9A\x99##settings", ImVec2(gear_w, row_h));
    ImGui::PopFont();
    if (dim_all) ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    titlebar_add_item(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (gear) settings_ui_open(SETTINGS_GENERAL);
    char keys[32], tip[64];
    snprintf(tip, sizeof(tip), "Settings (%s)", hotkey_name(ACMD_SETTINGS, keys, sizeof(keys)));
    theme_help(tip);

    titlebar_draw(ImGui::GetWindowDrawList());
    ImGui::SetCursorPos(ImVec2(0.0f, row_h));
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
    const f32 pad = 12.0f * theme_scale();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - pad, vp->WorkPos.y + vp->WorkSize.y - pad), ImGuiCond_Always,
                            ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.96f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, g_pal.container);
    if (ImGui::Begin("##toast", nullptr, flags)) ImGui::TextUnformatted(s_bar.toast);
    ImGui::End();
    ImGui::PopStyleColor();
}
