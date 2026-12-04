// New-tab menu (shell × admin × directory) and the New Tab dialog (DESIGN.md §8).
#include "app/newtab_ui.h"
#include "app/app.h"
#include "app/hotkeys.h"
#include "app/settings_ui.h"
#include "app/tabs.h"
#include "app/theme.h"
#include "core/str.h"
#include "pty/pty.h"
#include "imgui.h"
#include <stdio.h>
#include <string.h>

// Long paths in menus: "C:\Users\…\very\deep\folder" (keeps the head and the tail).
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

// Network paths aren't probed (an offline server would stall the UI); everything else must be a folder.
static bool dir_exists(const char* expanded) {
    if (expanded[0] == '\\' && expanded[1] == '\\') return true;
    return path_is_dir(expanded);
}

// ---- menu ----------------------------------------------------------------------------------------------

namespace {
struct BrowseTarget {
    char profile_id[CFG_ID_MAX];
    bool admin;
};
}  // namespace
static BrowseTarget s_browse;
static bool s_bookmark_ok[BOOKMARK_MAX];     // refreshed when a profile submenu opens

static void open_in(const Profile* p, bool admin, const char* dir) {
    tabs_open(p, admin, dir);
}

static void browse_done(void*, const char* path) {
    if (const Profile* p = profiles_find(&g_profiles, s_browse.profile_id)) tabs_open(p, s_browse.admin, path);
}

static void directory_items(const Profile* p, bool admin) {
    if (ImGui::IsWindowAppearing()) {
        for (u32 i = 0; i < g_config.bookmark_count; ++i) {
            char path[CFG_PATH_MAX];
            config_resolve_dir(g_config.bookmarks[i].path, path, sizeof(path));
            s_bookmark_ok[i] = dir_exists(path);
        }
    }
    char def[CFG_PATH_MAX], tmp[CFG_PATH_MAX];
    config_resolve_dir(g_config.default_dir, def, sizeof(def));
    if (ImGui::MenuItem("Default directory", short_path(def, tmp, sizeof(tmp)))) open_in(p, admin, def);
    if (g_config.bookmark_count) ImGui::Separator();
    for (u32 i = 0; i < g_config.bookmark_count; ++i) {
        const Bookmark* b = &g_config.bookmarks[i];
        char label[CFG_NAME_MAX + 16], name[CFG_NAME_MAX];
        snprintf(label, sizeof(label), "%s##bm%u", bookmark_label(b, name, sizeof(name)), i);
        if (ImGui::MenuItem(label, short_path(b->path, tmp, sizeof(tmp)), false, s_bookmark_ok[i])) open_in(p, admin, b->path);
        if (!s_bookmark_ok[i]) theme_help("This folder doesn't exist (or isn't reachable).");
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Browse\xE2\x80\xA6")) {
        str_copy(s_browse.profile_id, sizeof(s_browse.profile_id), p->id);
        s_browse.admin = admin;
        char title[CFG_NAME_MAX + 32];
        snprintf(title, sizeof(title), "Open %s%s in", p->name, admin ? " (Admin)" : "");
        app_pick_folder(title, def, browse_done, nullptr);
    }
}

void newtab_menu_items() {
    const bool elevated = pty_process_elevated();
    if (elevated) {
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.error);
        ImGui::TextUnformatted("Running as administrator: every tab is elevated");
        ImGui::PopStyleColor();
        ImGui::Separator();
    }
    if (g_profiles.count == 0) ImGui::TextDisabled("No shells found");
    for (u32 i = 0; i < g_profiles.count; ++i) {
        const Profile* p = &g_profiles.items[i];
        ImGui::PushID((int)i);
        char label[CFG_NAME_MAX + 16];
        snprintf(label, sizeof(label), "%s##n", p->name);
        if (ImGui::BeginMenu(label)) {
            directory_items(p, false);
            ImGui::EndMenu();
        }
        if (!elevated) {
            snprintf(label, sizeof(label), "%s (Admin)##a", p->name);
            if (ImGui::BeginMenu(label)) {
                directory_items(p, true);
                ImGui::EndMenu();
            }
        }
        ImGui::PopID();
    }
    ImGui::Separator();
    char keys[32];
    if (ImGui::MenuItem("New tab\xE2\x80\xA6", hotkey_name(ACMD_NEW_TAB_DIALOG, keys, sizeof(keys)))) newtab_dialog_open();
    if (ImGui::MenuItem("Settings\xE2\x80\xA6", hotkey_name(ACMD_SETTINGS, keys, sizeof(keys)))) settings_ui_open(SETTINGS_GENERAL);
    if (ImGui::MenuItem("Manage bookmarks\xE2\x80\xA6")) settings_ui_open(SETTINGS_BOOKMARKS);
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
static const char* const DIALOG_ID = "New tab##newtab_dialog";

void newtab_dialog_open() {
    s_dlg.open_request = true;
    s_dlg.profile = 0;
    if (const Profile* d = profiles_default(&g_profiles, &g_config)) s_dlg.profile = (u32)(d - g_profiles.items);
    s_dlg.admin = g_config.default_admin;
    config_resolve_dir(g_config.default_dir, s_dlg.dir, sizeof(s_dlg.dir));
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
    if (!ImGui::BeginPopupModal(DIALOG_ID, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    const f32 fs = ImGui::GetFontSize();
    const f32 field_w = fs * 26.0f;
    if (s_dlg.profile >= g_profiles.count) s_dlg.profile = 0;
    const bool elevated = pty_process_elevated();
    bool open = false;

    ImGui::TextUnformatted("Shell");
    ImGui::SetNextItemWidth(field_w);
    if (ImGui::BeginCombo("##shell", g_profiles.count ? g_profiles.items[s_dlg.profile].name : "(none)")) {
        for (u32 i = 0; i < g_profiles.count; ++i) {
            ImGui::PushID((int)i);
            if (ImGui::Selectable(g_profiles.items[i].name, i == s_dlg.profile)) s_dlg.profile = i;
            if (i == s_dlg.profile) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (elevated) {
        bool on = true;
        ImGui::BeginDisabled();
        ImGui::Checkbox("Run as administrator", &on);
        ImGui::EndDisabled();
        theme_help("sane-term itself runs as administrator: every tab is elevated.");
    } else {
        ImGui::Checkbox("Run as administrator", &s_dlg.admin);
        theme_help("Admin tabs run through one elevated helper (one UAC prompt per run).");
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Directory");
    const f32 browse_w = ImGui::CalcTextSize("Browse\xE2\x80\xA6").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const f32 combo_w = ImGui::GetFrameHeight();
    const f32 sp = ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetNextItemWidth(field_w - combo_w - browse_w - sp * 2.0f);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (ImGui::InputText("##dir", s_dlg.dir, sizeof(s_dlg.dir), ImGuiInputTextFlags_EnterReturnsTrue)) open = true;
    ImGui::SameLine(0.0f, sp);
    if (ImGui::BeginCombo("##dirs", nullptr, ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLarge)) {
        char tmp[CFG_PATH_MAX];
        char def[CFG_PATH_MAX];
        config_resolve_dir(g_config.default_dir, def, sizeof(def));
        if (ImGui::Selectable("Default directory")) str_copy(s_dlg.dir, sizeof(s_dlg.dir), def);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", short_path(def, tmp, sizeof(tmp)));
        for (u32 i = 0; i < g_config.bookmark_count; ++i) {
            const Bookmark* b = &g_config.bookmarks[i];
            char name[CFG_NAME_MAX];
            ImGui::PushID((int)i);
            if (ImGui::Selectable(bookmark_label(b, name, sizeof(name)))) str_copy(s_dlg.dir, sizeof(s_dlg.dir), b->path);
            ImGui::SameLine();
            ImGui::TextDisabled("%s", short_path(b->path, tmp, sizeof(tmp)));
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

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const bool can_open = g_profiles.count > 0 && s_dlg.dir_ok;
    ImGui::BeginDisabled(!can_open);
    ImGui::PushStyleColor(ImGuiCol_Button, g_pal.primary);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme_mix(g_pal.primary, g_pal.on_primary, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme_mix(g_pal.primary, g_pal.on_primary, 0.18f));
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_primary);
    ImGui::PushStyleColor(ImGuiCol_Border, g_pal.primary);
    const ImVec2 bsize(fs * 6.0f, 0.0f);
    if (ImGui::Button("Open", bsize)) open = true;
    ImGui::PopStyleColor(5);
    ImGui::EndDisabled();
    ImGui::SameLine();
    bool cancel = ImGui::Button("Cancel", bsize);

    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) open = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) cancel = true;
    }
    if (open && can_open) {
        tabs_open(&g_profiles.items[s_dlg.profile], elevated || s_dlg.admin, s_dlg.dir);
        ImGui::CloseCurrentPopup();
    } else if (cancel) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
