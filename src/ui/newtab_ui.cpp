// New-tab menu (shell × admin × directory) and the New Tab dialog (DESIGN.md §8).
#include "ui/newtab_ui.h"
#include "ui/host.h"
#include "ui/hotkeys.h"
#include "ui/settings_ui.h"
#include "ui/tabs.h"
#include "ui/theme.h"
#include "ui/ui_draw.h"
#include "zc/pathsafe.h"
#include "zc/str.h"
#include "pty/pty.h"
#include "imgui.h"
#include <stdio.h>
#include <string.h>

// Long paths in menus: "C:\Users\…\very\deep\folder" (keeps the head and the tail).
namespace sane {

static const char* short_path(const char* path, char* buf, u32 cap) {
    constexpr u32 MAX = 56;
    const u32 len = (u32)strlen(path);
    if (len <= MAX || cap < MAX + 8) return path;
    u32 head = 16, tail_from = len - (MAX - head - 1);
    while (head && ((u8)path[head] & 0xC0) == 0x80) --head;                 // code point boundaries
    while (tail_from < len && ((u8)path[tail_from] & 0xC0) == 0x80) ++tail_from;
    snprintf(buf, cap, "%.*s\xE2\x80\xA6%s", (int)head, path, path + tail_from);
    return buf;
}

// Network paths (UNC, "//", "\\?\", mapped network drives) aren't probed: an offline or hostile server would stall
// the UI (and get our credentials). Everything else must be a folder.
static bool dir_exists(const char* expanded) { return path_dir_ok_nonblocking(expanded); }

// ---- menu ----------------------------------------------------------------------------------------------

// The "+" dropdown: a directory picker on top (default directory, bookmarks, Browse…), then one row per shell —
// click the name to open it, or its "Admin" button to open it elevated. Resets to the default directory each time
// it opens.
namespace {
enum : i32 { DIR_DEFAULT = -1, DIR_BROWSED = -2 };
struct NewTabMenu {
    i32 dir;                        // DIR_DEFAULT, DIR_BROWSED, or a bookmark index
    char browsed[CFG_PATH_MAX];     // DIR_BROWSED
    bool bookmark_ok[BOOKMARK_MAX]; // refreshed when the menu opens
};
}  // namespace
static NewTabMenu s_menu;

static void browse_done(void*, const char* path) {
    str_copy(s_menu.browsed, sizeof(s_menu.browsed), path);
    s_menu.dir = DIR_BROWSED;
    app_wake();
}

// The chosen directory (unexpanded is fine: tabs_open resolves it). Empty = the default directory.
static const char* menu_dir() {
    if (s_menu.dir == DIR_BROWSED) return s_menu.browsed;
    if (s_menu.dir >= 0 && (u32)s_menu.dir < g_config.bookmark_count) return g_config.bookmarks[s_menu.dir].path;
    return "";
}

static void directory_combo() {
    char def[CFG_PATH_MAX], tmp[CFG_PATH_MAX], preview[CFG_PATH_MAX + CFG_NAME_MAX];
    app_default_dir(def, sizeof(def));
    if (s_menu.dir == DIR_BROWSED) {
        str_copy(preview, sizeof(preview), short_path(s_menu.browsed, tmp, sizeof(tmp)));
    } else if (s_menu.dir >= 0 && (u32)s_menu.dir < g_config.bookmark_count) {
        char name[CFG_NAME_MAX];
        snprintf(preview, sizeof(preview), "%s", bookmark_label(&g_config.bookmarks[s_menu.dir], name, sizeof(name)));
    } else {
        snprintf(preview, sizeof(preview), "Default (%s)", short_path(def, tmp, sizeof(tmp)));
    }
    if (!ui_combo("##dir", preview, ImGuiComboFlags_HeightLarge)) return;
    if (ui_item("Default directory", s_menu.dir == DIR_DEFAULT, short_path(def, tmp, sizeof(tmp)))) s_menu.dir = DIR_DEFAULT;
    if (g_config.bookmark_count) ui_separator();
    for (u32 i = 0; i < g_config.bookmark_count; ++i) {
        const Bookmark* b = &g_config.bookmarks[i];
        char label[CFG_NAME_MAX + 16], name[CFG_NAME_MAX];
        snprintf(label, sizeof(label), "%s##bm%u", bookmark_label(b, name, sizeof(name)), i);
        ImGui::BeginDisabled(!s_menu.bookmark_ok[i]);
        if (ui_item(label, s_menu.dir == (i32)i, short_path(b->path, tmp, sizeof(tmp)))) s_menu.dir = (i32)i;
        ImGui::EndDisabled();
        if (!s_menu.bookmark_ok[i]) theme_help("This folder doesn't exist (or isn't reachable).");
    }
    ui_separator();
    if (s_menu.dir == DIR_BROWSED) ui_item(short_path(s_menu.browsed, tmp, sizeof(tmp)), true);
    if (ui_item("Browse\xE2\x80\xA6")) app_pick_folder("Open the new tab in", def, browse_done, nullptr);
    ImGui::EndCombo();
}

// One shell row: the name (click = open) and, unless the app is already elevated, an "Admin" pill at the right.
static void shell_row(const Profile* p, bool show_admin) {
    char label[CFG_NAME_MAX + 16];
    snprintf(label, sizeof(label), "%s##shell", p->name);
    if (show_admin) ImGui::SetNextItemAllowOverlap();
    if (ui_item(label)) tabs_open(p, false, menu_dir());
    if (!show_admin) return;
    const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
    const ImVec2 ps = ui_pill_size("Admin", roundf(ImGui::GetFontSize() * 0.86f));
    ImGui::SetCursorScreenPos(ImVec2(r1.x - ui_px(8.0f) - ps.x, roundf((r0.y + r1.y - ps.y) * 0.5f)));
    if (ui_pill_button("Admin", g_pal.error)) {
        if (tabs_admin_action_allowed()) tabs_open(p, true, menu_dir());
        ImGui::CloseCurrentPopup();
    }
    char tip[CFG_NAME_MAX + 48];
    snprintf(tip, sizeof(tip), "Open %s as administrator (UAC prompt)", p->name);
    theme_help(tip);
    ImGui::SetCursorScreenPos(ImVec2(r0.x, r1.y));      // back under the row (the pill sat inside it)
}

void newtab_menu_items() {
    if (ImGui::IsWindowAppearing()) {
        s_menu.dir = DIR_DEFAULT;
        for (u32 i = 0; i < g_config.bookmark_count; ++i) {
            char path[CFG_PATH_MAX];
            config_resolve_dir(g_config.bookmarks[i].path, path, sizeof(path));
            s_menu.bookmark_ok[i] = dir_exists(path);
        }
    }
    // Header: the directory picker, its text in line with the rows' labels, its edges with their highlights.
    const f32 inset = ui_px(10.0f);
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, ui_px(5.0f));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ui_px(3.0f));
    ImGui::Indent(inset);
    const bool elevated = pty_process_elevated();
    if (elevated) {
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.error);
        ImGui::TextWrapped("Running as administrator: every tab is elevated");
        ImGui::PopStyleColor();
    }
    ui_section("Open in");
    ImGui::Unindent(inset);
    ImGui::PushStyleVarX(ImGuiStyleVar_FramePadding, inset);
    ImGui::PushItemWidth(-FLT_MIN);
    directory_combo();
    ImGui::PopItemWidth();
    ImGui::PopStyleVar(2);
    ui_separator();
    if (g_profiles.count == 0) {
        ImGui::BeginDisabled();
        ui_item("No shells found");
        ImGui::EndDisabled();
    }
    for (u32 i = 0; i < g_profiles.count; ++i) {
        ImGui::PushID((int)i);
        shell_row(&g_profiles.items[i], !elevated);
        ImGui::PopID();
    }
    ui_separator();
    char keys[32];
    if (ui_item("New tab\xE2\x80\xA6", false, hotkey_name(ACMD_NEW_TAB_DIALOG, keys, sizeof(keys)))) newtab_dialog_open();
    if (ui_item("Settings\xE2\x80\xA6", false, hotkey_name(ACMD_SETTINGS, keys, sizeof(keys)))) settings_ui_open(SETTINGS_GENERAL);
    if (ui_item("Manage bookmarks\xE2\x80\xA6")) settings_ui_open(SETTINGS_BOOKMARKS);
    if (app_standalone()) {
        if (const UpdateHook* up = settings_update_hook(); up && up->check_now) {
            const char* label = up->menu_label ? up->menu_label() : "Check for updates\xE2\x80\xA6";
            if (ui_item(label)) up->check_now();
        }
    }
}

// ---- dialog --------------------------------------------------------------------------------------------

namespace {
struct NewTabDialog {
    bool open_request;
    u32 profile;                // index in g_profiles
    bool admin;
    char dir[CFG_PATH_MAX];     // as typed (may contain %VARS%)
    char checked_dir[CFG_PATH_MAX];
    bool dir_ok;
};
}  // namespace
static NewTabDialog s_dlg;
static const char* const DIALOG_ID = "New tab##sane_newtab_dialog";

void newtab_dialog_open() {
    s_dlg.open_request = true;
    s_dlg.profile = 0;
    if (const Profile* d = profiles_default(&g_profiles, &g_config)) s_dlg.profile = (u32)(d - g_profiles.items);
    s_dlg.admin = g_config.default_admin;
    app_default_dir(s_dlg.dir, sizeof(s_dlg.dir));
    s_dlg.checked_dir[0] = 0;
    app_wake();
}

static void dialog_browse_done(void*, const char* path) { str_copy(s_dlg.dir, sizeof(s_dlg.dir), path); }

void newtab_dialog_draw() {
    if (s_dlg.open_request) {
        s_dlg.open_request = false;
        ImGui::OpenPopup(DIALOG_ID);
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.3f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(20.0f), ui_px(16.0f)));
    const bool shown = ImGui::BeginPopupModal(DIALOG_ID, nullptr,
                                              ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    ImGui::PopStyleVar();
    if (!shown) return;
    const f32 fs = ImGui::GetFontSize();
    const f32 field_w = floorf(fs * 28.0f);
    if (s_dlg.profile >= g_profiles.count) s_dlg.profile = 0;
    const bool elevated = pty_process_elevated();
    bool open = false;
    bool cancel = ui_dialog_header("New tab");

    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, ui_px(6.0f));
    ui_section("Shell");
    ImGui::SetNextItemWidth(field_w);
    if (ui_combo("##shell", g_profiles.count ? g_profiles.items[s_dlg.profile].name : "(none)")) {
        for (u32 i = 0; i < g_profiles.count; ++i) {
            ImGui::PushID((int)i);
            if (ui_item(g_profiles.items[i].name, i == s_dlg.profile)) s_dlg.profile = i;
            if (i == s_dlg.profile) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (elevated) {
        bool on = true;
        ImGui::BeginDisabled();
        ui_checkbox("Run as administrator", &on);
        ImGui::EndDisabled();
        theme_help("sane-term itself runs as administrator: every tab is elevated.");
    } else {
        ui_checkbox("Run as administrator", &s_dlg.admin);
        theme_help("Admin tabs run through one elevated helper (one UAC prompt per run).");
    }

    ui_section("Directory");
    const f32 browse_w = ImGui::CalcTextSize("Browse\xE2\x80\xA6").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const f32 combo_w = ImGui::GetFrameHeight();
    const f32 sp = ui_px(6.0f);
    ImGui::SetNextItemWidth(field_w - combo_w - browse_w - sp * 2.0f);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (ui_input("##dir", nullptr, s_dlg.dir, sizeof(s_dlg.dir), ImGuiInputTextFlags_EnterReturnsTrue)) open = true;
    ImGui::SameLine(0.0f, sp);
    if (ui_combo("##dirs", nullptr, ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLarge)) {
        char tmp[CFG_PATH_MAX];
        char def[CFG_PATH_MAX];
        app_default_dir(def, sizeof(def));
        if (ui_item("Default directory", false, short_path(def, tmp, sizeof(tmp)))) str_copy(s_dlg.dir, sizeof(s_dlg.dir), def);
        if (g_config.bookmark_count) ui_separator();
        for (u32 i = 0; i < g_config.bookmark_count; ++i) {
            const Bookmark* b = &g_config.bookmarks[i];
            char name[CFG_NAME_MAX];
            ImGui::PushID((int)i);
            if (ui_item(bookmark_label(b, name, sizeof(name)), false, short_path(b->path, tmp, sizeof(tmp))))
                str_copy(s_dlg.dir, sizeof(s_dlg.dir), b->path);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0.0f, sp);
    if (ImGui::Button("Browse\xE2\x80\xA6")) {
        char init[CFG_PATH_MAX];
        config_resolve_dir(s_dlg.dir, init, sizeof(init));
        app_pick_folder("Start directory", init, dialog_browse_done, nullptr);
    }
    // Probe the folder only when the text changed (not every frame).
    if (strcmp(s_dlg.checked_dir, s_dlg.dir) != 0) {
        str_copy(s_dlg.checked_dir, sizeof(s_dlg.checked_dir), s_dlg.dir);
        char path[CFG_PATH_MAX];
        config_resolve_dir(s_dlg.dir, path, sizeof(path));
        s_dlg.dir_ok = dir_exists(path);
    }
    if (!s_dlg.dir_ok) ImGui::TextColored(g_pal.warn, "This folder doesn't exist.");
    ImGui::PopStyleVar();

    // Footer: Cancel / Open, right-aligned.
    ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
    const bool can_open = g_profiles.count > 0 && s_dlg.dir_ok;
    const ImVec2 bsize(floorf(fs * 6.5f), 0.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + field_w - bsize.x * 2.0f - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::Button("Cancel", bsize)) cancel = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(!can_open);
    if (ui_button_primary("Open", bsize)) open = true;
    ImGui::EndDisabled();

    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) open = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) cancel = true;
    }
    if (open && can_open) {
        const bool admin = elevated || s_dlg.admin;
        if (!admin || tabs_admin_action_allowed()) tabs_open(&g_profiles.items[s_dlg.profile], admin, s_dlg.dir);
        ImGui::CloseCurrentPopup();
    } else if (cancel) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace sane
