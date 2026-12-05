// Settings window (Ctrl+, / ⚙): General, Startup, Bookmarks, Profiles, Appearance. Edits g_config live and calls
// app_config_changed() after every change (the app debounces saving). Own header row (title + ×), a sidebar of
// page names (no fills), the page on the right (ui_draw.h widgets).
#include "ui/settings_ui.h"
#include "ui/host.h"
#include "ui/schemes.h"
#include "ui/tabs.h"
#include "ui/theme.h"
#include "ui/ui_draw.h"
#include "config/config.h"
#include "version.h"
#include "zc/pathsafe.h"
#include "zc/shellopen.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "imgui.h"
#include "shell/profiles.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace sane {

namespace {

// Folder existence, re-checked at most every DIR_CHECK_SECONDS per slot. Network paths are never probed from the UI
// thread (an unreachable server blocks for seconds, and a hostile one collects credentials): DIR_UNCHECKED.
enum DirState : u8 { DIR_MISSING, DIR_EXISTS, DIR_UNCHECKED };

struct DirCheck {
    char path[CFG_PATH_MAX];    // resolved
    u8 state;                   // DirState
    f64 at;
};

constexpr f64 DIR_CHECK_SECONDS = 2.0;
// Slots 0..BOOKMARK_MAX-1: bookmarks, then the default directory, then the start-up tabs.
constexpr u32 DIR_SLOT_DEFAULT = BOOKMARK_MAX;
constexpr u32 DIR_SLOT_STARTUP = BOOKMARK_MAX + 1;
constexpr u32 DIR_SLOT_COUNT = DIR_SLOT_STARTUP + STARTUP_TAB_MAX;

// The start-up list as it was before "One tab with the default…" emptied it; "These tabs" brings it back while the
// settings window stays open.
struct StartupBackup {
    StartupTab tabs[STARTUP_TAB_MAX];
    u32 count;
};

const char* const PAGE_NAMES[] = { "General", "Startup", "Bookmarks", "Profiles", "Appearance", "About" };

// Interface zoom presets (Appearance), in percent.
const i32 UI_ZOOMS[] = { 75, 90, 100, 110, 125, 150, 175, 200 };

const char* const CLOSE_LABELS[] = {
    "Close the tab",
    "Close the tab if the shell exited cleanly",
    "Keep the tab open",
};

const char POWERSHELL_SNIPPET[] =
    "function prompt {\n"
    "    $loc = $executionContext.SessionState.Path.CurrentLocation\n"
    "    $out = \"\"\n"
    "    if ($loc.Provider.Name -eq \"FileSystem\") {\n"
    "        $out += \"$([char]27)]9;9;`\"$($loc.ProviderPath)`\"$([char]27)\\\"\n"
    "    }\n"
    "    $out += \"PS $loc$('>' * ($nestedPromptLevel + 1)) \"\n"
    "    return $out\n"
    "}\n";

const char BASH_SNIPPET[] =
    "__sane_term_cwd() { printf '\\e]7;file://%s/%s\\e\\\\' \"$HOSTNAME\" \"$(cygpath -m \"$PWD\")\"; }\n"
    "PROMPT_COMMAND=\"__sane_term_cwd${PROMPT_COMMAND:+; $PROMPT_COMMAND}\"\n";

}  // namespace

static bool s_open;
static bool s_focus_next;
static bool s_has_focus;
static bool s_popup_was_open;
static u8 s_page;
static DirCheck s_dir_checks[DIR_SLOT_COUNT];
static char s_bookmark_status[160];
static char s_startup_status[160];
static StartupBackup s_startup_backup;
static ImVec2 s_win_pos, s_win_size;    // the window's rect and the UI scale it was drawn at (0 = never drawn)
static f32 s_win_scale;
static const UpdateHook* s_update_hook;

static_assert(ARRAY_COUNT(PAGE_NAMES) == SETTINGS_ABOUT + 1, "one name per SettingsPage");

void settings_set_update_hook(const UpdateHook* hook) { s_update_hook = hook; }
const UpdateHook* settings_update_hook() { return s_update_hook; }

// ---- small helpers ---------------------------------------------------------------------------------------------

static ImVec4 col_error() { return g_pal.error; }
static ImVec4 col_warn() { return g_pal.warn; }
static ImVec4 col_dim() { return g_pal.text_dim; }

static ImU32 rgb_u32(u32 c) { return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 0xFF); }

static void changed() { app_config_changed(); }

static void hint_text(const char* text) { ui_hint(text); }

// Table header row in the section-label style (small, secondary, no hover highlight).
static void table_headers() {
    ImGui::PushFont(nullptr, ui_font_size(12.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.text_dim);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    ImGui::TableHeadersRow();
    ImGui::PopStyleColor(3);
    ImGui::PopFont();
}

// Row actions: quiet icon buttons the height of a field.
static bool icon_action(const char* id, UiIcon icon, const char* tip) {
    const f32 h = ImGui::GetFrameHeight();
    const bool pressed = ui_icon_button(id, icon, ImVec2(h, h), icon == UI_ICON_CLOSE ? ui_px(9.0f) : ui_px(10.0f));
    if (tip) ImGui::SetItemTooltip("%s", tip);
    return pressed;
}

// A path field whose folder doesn't exist: error-colored outline + tooltip (for the item just drawn).
static void missing_folder(const char* resolved) {
    if (!ImGui::IsItemActive())
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ui_col(g_pal.error),
                                            ImGui::GetStyle().FrameRounding, 1.0f);
    ImGui::SetItemTooltip("Folder not found: %s", resolved[0] ? resolved : "(empty)");
}

static void colored_wrapped(ImVec4 col, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// Width of the form label column, the same on every page; 0 = labels stacked above their widgets, when the page is
// too narrow for both columns (a small window at a large interface zoom).
static f32 label_width() {
    const f32 fs = ImGui::GetFontSize(), w = floorf(fs * 10.5f);
    return ImGui::GetContentRegionAvail().x >= w + fs * 14.0f ? w : 0.0f;
}

// "Label" in the left column of a form row; the widget follows at x = label_w (stacked: on the next line).
static void row_label(const char* label, f32 label_w) {
    if (label_w <= 0.0f) {
        ImGui::TextUnformatted(label);
        return;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(label_w);
}

static void row_indent(f32 label_w) {
    if (label_w > 0.0f) ImGui::SetCursorPosX(label_w);
}

static u8 dir_state_cached(u32 slot, const char* raw, char* resolved, u32 cap) {
    config_resolve_dir(raw, resolved, cap);
    DirCheck* d = &s_dir_checks[slot];
    const f64 now = timer_now();
    if (strcmp(d->path, resolved) != 0 || now - d->at > DIR_CHECK_SECONDS) {
        str_copy(d->path, sizeof(d->path), resolved);
        if (!resolved[0]) d->state = DIR_MISSING;
        else if (path_may_be_remote(resolved)) d->state = DIR_UNCHECKED;
        else d->state = path_is_dir(resolved) ? DIR_EXISTS : DIR_MISSING;
        d->at = now;
    }
    return d->state;
}

static bool active_tab_dir(char* out, u32 cap) {
    Tab* t = tabs_active();
    if (!t) return false;
    tab_current_dir(t, out, cap);
    return out[0] != 0;
}

// ---- folder picker callbacks -----------------------------------------------------------------------------------

static void on_pick_default_dir(void*, const char* path) {
    str_copy(g_config.default_dir, sizeof(g_config.default_dir), path);
    changed();
}

static void on_pick_bookmark_path(void* user, const char* path) {
    const u32 index = (u32)(uintptr_t)user;
    if (index >= g_config.bookmark_count) return;
    str_copy(g_config.bookmarks[index].path, sizeof(g_config.bookmarks[index].path), path);
    changed();
}

static void add_bookmark(const char* path) {
    if (config_add_bookmark(&g_config, "", path)) {
        snprintf(s_bookmark_status, sizeof(s_bookmark_status), "Added %s", path);
        changed();
    } else if (g_config.bookmark_count >= BOOKMARK_MAX) {
        snprintf(s_bookmark_status, sizeof(s_bookmark_status), "The bookmark list is full (%u).", BOOKMARK_MAX);
    } else {
        snprintf(s_bookmark_status, sizeof(s_bookmark_status), "Already bookmarked: %s", path);
    }
}

static void on_pick_add_bookmark(void*, const char* path) { add_bookmark(path); }

static void on_pick_startup_dir(void* user, const char* path) {
    const u32 index = (u32)(uintptr_t)user;
    if (index >= g_config.startup_count) return;     // the row went away meanwhile
    str_copy(g_config.startup_tabs[index].dir, sizeof(g_config.startup_tabs[index].dir), path);
    changed();
}

// ---- General ---------------------------------------------------------------------------------------------------

static void draw_default_shell(f32 label_w, f32 fs) {
    const Profile* cur = profiles_find(&g_profiles, g_config.default_profile);
    char preview[CFG_ID_MAX + 32];
    if (cur) str_copy(preview, sizeof(preview), cur->name);
    else snprintf(preview, sizeof(preview), "%s (not available)", g_config.default_profile);

    row_label("Default shell", label_w);
    ImGui::SetNextItemWidth(fs * 18.0f);
    if (ui_combo("##default_shell", preview, ImGuiComboFlags_HeightLarge)) {
        for (u32 i = 0; i < g_profiles.count; ++i) {
            const Profile* p = &g_profiles.items[i];
            ImGui::PushID((int)i);
            if (ui_item(p->name, p == cur)) {
                str_copy(g_config.default_profile, sizeof(g_config.default_profile), p->id);
                changed();
            }
            if (p == cur) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!cur && g_profiles.count) {
        row_indent(label_w);
        char msg[160];
        snprintf(msg, sizeof(msg), "Not found on this computer: new tabs use %s.", g_profiles.items[0].name);
        colored_wrapped(col_warn(), msg);
    }

    row_indent(label_w);
    if (ui_checkbox("Run as administrator", &g_config.default_admin)) changed();
    ImGui::SetItemTooltip("Ctrl+Shift+T (and the start-up tab, unless the Startup page lists tabs) open the default shell "
                          "elevated (one UAC prompt per run).");
}

static void draw_default_dir(f32 label_w) {
    row_label("Default directory", label_w);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ui_input("##default_dir", "%USERPROFILE%", g_config.default_dir, sizeof(g_config.default_dir))) changed();

    char resolved[CFG_PATH_MAX];
    const u8 state = dir_state_cached(DIR_SLOT_DEFAULT, g_config.default_dir, resolved, sizeof(resolved));

    row_indent(label_w);
    if (ImGui::Button("Browse…##default_dir")) app_pick_folder("Default directory", resolved, on_pick_default_dir, nullptr);
    ImGui::SameLine();
    ImGui::BeginDisabled(!tabs_active());
    if (ImGui::Button("Use current tab's directory")) {
        char dir[CFG_PATH_MAX];
        if (active_tab_dir(dir, sizeof(dir))) {
            str_copy(g_config.default_dir, sizeof(g_config.default_dir), dir);
            changed();
        }
    }
    ImGui::EndDisabled();

    row_indent(label_w);
    char msg[CFG_PATH_MAX + 64];
    if (state == DIR_EXISTS) {
        snprintf(msg, sizeof(msg), "New tabs start in %s", resolved);
        hint_text(msg);
    } else if (state == DIR_UNCHECKED) {
        snprintf(msg, sizeof(msg), "New tabs start in %s (network folder, not checked)", resolved);
        hint_text(msg);
    } else {
        snprintf(msg, sizeof(msg), "Folder not found: %s", resolved[0] ? resolved : "(empty)");
        colored_wrapped(col_error(), msg);
    }
}

static void draw_general() {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = label_width();

    ui_section("New tabs");
    draw_default_shell(label_w, fs);
    draw_default_dir(label_w);

    ui_section("Behavior");
    row_label("When the shell exits", label_w);
    const u32 close = g_config.close_on_exit <= CLOSE_NEVER ? g_config.close_on_exit : (u32)CLOSE_CLEAN;
    ImGui::SetNextItemWidth(fs * 18.0f);
    if (ui_combo("##close_on_exit", CLOSE_LABELS[close])) {
        for (u32 i = 0; i < ARRAY_COUNT(CLOSE_LABELS); ++i)
            if (ui_item(CLOSE_LABELS[i], i == close)) {
                g_config.close_on_exit = (u8)i;
                changed();
            }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("A tab that stays open shows the exit code; Enter restarts the shell, Esc closes the tab.");

    row_label("Scrollback lines", label_w);
    int lines = (int)g_config.scrollback;
    ImGui::SetNextItemWidth(fs * 9.0f);
    if (ImGui::InputInt("##scrollback", &lines, 0, 0)) {
        lines = lines < 0 ? 0 : lines > 100000 ? 100000 : lines;
        if ((u32)lines != g_config.scrollback) {
            g_config.scrollback = (u32)lines;
            changed();
        }
    }
    ui_focus_ring();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("0 – 100000");

    row_indent(label_w);
    if (ui_checkbox("Copy on select", &g_config.copy_on_select)) changed();
    ImGui::SetItemTooltip("Copy the selection to the clipboard as soon as the mouse button is released.");
    row_indent(label_w);
    if (ui_checkbox("Warn before pasting multiple lines or large text", &g_config.warn_paste)) changed();
    ImGui::SetItemTooltip("Show the text and ask first when a paste has more than one line or is over 5 KB.");
}

// ---- Startup ---------------------------------------------------------------------------------------------------

static void set_startup_mode(bool list) {
    if (!list && g_config.startup_count) {
        s_startup_backup.count = g_config.startup_count;
        memcpy(s_startup_backup.tabs, g_config.startup_tabs, sizeof(s_startup_backup.tabs));
        while (g_config.startup_count) config_remove_startup_tab(&g_config, g_config.startup_count - 1);
        changed();
    } else if (list && !g_config.startup_count) {
        if (s_startup_backup.count && s_startup_backup.count <= STARTUP_TAB_MAX) {
            memcpy(g_config.startup_tabs, s_startup_backup.tabs, sizeof(g_config.startup_tabs));
            g_config.startup_count = s_startup_backup.count;
        } else {
            config_add_startup_tab(&g_config, g_config.default_profile, g_config.default_admin, "");
        }
        changed();
    }
}

static void use_open_tabs() {
    const u32 n = tabs_count();
    if (!n) return;
    while (g_config.startup_count) config_remove_startup_tab(&g_config, g_config.startup_count - 1);
    for (u32 i = 0; i < n; ++i) {
        Tab* t = tabs_at(i);
        if (!t) continue;
        char dir[CFG_PATH_MAX];
        tab_current_dir(t, dir, sizeof(dir));
        if (!config_add_startup_tab(&g_config, t->profile_id, t->admin, dir)) break;
    }
    if (n > STARTUP_TAB_MAX)
        snprintf(s_startup_status, sizeof(s_startup_status), "Took the first %u of %u open tabs.", STARTUP_TAB_MAX, n);
    else
        snprintf(s_startup_status, sizeof(s_startup_status), "Took %u open tab%s.", n, n == 1 ? "" : "s");
    changed();
}

static void startup_shell_combo(StartupTab* s) {
    const Profile* cur = profiles_find(&g_profiles, s->profile);
    char preview[CFG_ID_MAX + 32];
    if (cur) str_copy(preview, sizeof(preview), cur->name);
    else snprintf(preview, sizeof(preview), "%s (not installed)", s->profile);
    if (!cur) ImGui::PushStyleColor(ImGuiCol_Text, col_warn());
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool open = ui_combo("##shell", preview, ImGuiComboFlags_HeightLarge);
    if (!cur) {
        ImGui::PopStyleColor();
        if (const Profile* d = profiles_default(&g_profiles, &g_config))
            ImGui::SetItemTooltip("Not found on this computer: %s opens instead.", d->name);
    }
    if (!open) return;
    for (u32 i = 0; i < g_profiles.count; ++i) {
        const Profile* p = &g_profiles.items[i];
        ImGui::PushID((int)i);
        if (ui_item(p->name, p == cur)) {
            str_copy(s->profile, sizeof(s->profile), p->id);
            changed();
        }
        if (p == cur) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

// Directory cell: missing-folder marker, the text (empty = default directory) and a picker (default, bookmarks,
// Browse…).
static void startup_dir_cell(u32 i, StartupTab* s) {
    char resolved[CFG_PATH_MAX];
    const char* raw = s->dir[0] ? s->dir : g_config.default_dir;
    const u8 state = dir_state_cached(DIR_SLOT_STARTUP + i, raw, resolved, sizeof(resolved));
    const f32 sp = ui_px(4.0f);
    ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + sp));
    if (ui_input("##dir", "Default directory", s->dir, sizeof(s->dir))) changed();
    if (state == DIR_MISSING) missing_folder(resolved);
    else if (state == DIR_UNCHECKED) ImGui::SetItemTooltip("%s\n(network folder, not checked)", resolved);
    else if (!s->dir[0] || strchr(s->dir, '%')) ImGui::SetItemTooltip("%s", resolved);
    ImGui::SameLine(0.0f, sp);
    if (!ui_combo("##dirs", nullptr, ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLarge))
        return;
    char def[CFG_PATH_MAX];
    config_resolve_dir(g_config.default_dir, def, sizeof(def));
    if (ui_item("Default directory", !s->dir[0], def)) {
        s->dir[0] = 0;
        changed();
    }
    if (g_config.bookmark_count) ui_separator();
    for (u32 b = 0; b < g_config.bookmark_count; ++b) {
        const Bookmark* bm = &g_config.bookmarks[b];
        char name[CFG_NAME_MAX];
        ImGui::PushID((int)b);
        if (ui_item(bookmark_label(bm, name, sizeof(name)), !strcmp(bm->path, s->dir), bm->path)) {
            str_copy(s->dir, sizeof(s->dir), bm->path);
            changed();
        }
        ImGui::PopID();
    }
    ui_separator();
    if (ui_item("Browse…")) app_pick_folder("Start-up tab directory", resolved, on_pick_startup_dir, (void*)(uintptr_t)i);
    ImGui::EndCombo();
}

static void draw_startup_table() {
    const f32 fs = ImGui::GetFontSize();
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 btn_w = ImGui::GetFrameHeight();
    const f32 actions_w = btn_w * 3.0f + st.ItemSpacing.x;
    const f32 admin_w = ImGui::CalcTextSize("Admin").x + st.CellPadding.x * 2.0f;
    i32 remove_at = -1, move_at = -1, move_by = 0;

    const ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("##startup", 4, flags)) return;
    ImGui::TableSetupColumn("Shell", ImGuiTableColumnFlags_WidthFixed, floorf(fs * 11.0f));
    ImGui::TableSetupColumn("Admin", ImGuiTableColumnFlags_WidthFixed, admin_w > btn_w ? admin_w : btn_w);
    ImGui::TableSetupColumn("Directory", ImGuiTableColumnFlags_WidthStretch, 1.0f);    // explicit: Prop would use the content width
    ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, actions_w);
    table_headers();

    for (u32 i = 0; i < g_config.startup_count; ++i) {
        StartupTab* s = &g_config.startup_tabs[i];
        ImGui::PushID((int)i);
        ImGui::TableNextRow();

        ImGui::TableNextColumn();
        startup_shell_combo(s);

        ImGui::TableNextColumn();
        if (ui_checkbox("##admin", &s->admin)) changed();
        ImGui::SetItemTooltip("Run as administrator (one UAC prompt per run).");

        ImGui::TableNextColumn();
        startup_dir_cell(i, s);

        ImGui::TableNextColumn();
        ImGui::BeginDisabled(i == 0);
        if (icon_action("##up", UI_ICON_UP, "Move up")) {
            move_at = (i32)i;
            move_by = -1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, st.ItemSpacing.x * 0.5f);
        ImGui::BeginDisabled(i + 1 == g_config.startup_count);
        if (icon_action("##down", UI_ICON_DOWN, "Move down")) {
            move_at = (i32)i;
            move_by = 1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, st.ItemSpacing.x * 0.5f);
        if (icon_action("##remove", UI_ICON_CLOSE, "Remove")) remove_at = (i32)i;
        ImGui::PopID();
    }
    ImGui::EndTable();
    if (remove_at >= 0) {
        config_remove_startup_tab(&g_config, (u32)remove_at);
        changed();
    }
    if (move_at >= 0) {
        config_move_startup_tab(&g_config, (u32)move_at, move_by);
        changed();
    }
}

static void draw_startup() {
    const f32 fs = ImGui::GetFontSize();
    hint_text("What opens when sane-term starts. A shell or directory given on the command line (--profile, --admin, "
              "--dir) opens just that tab instead.");
    ImGui::Spacing();

    const bool list = g_config.startup_count > 0;
    if (ui_radio("One tab with the default shell and directory", !list)) set_startup_mode(false);
    if (!list) {
        const Profile* d = profiles_default(&g_profiles, &g_config);
        char def[CFG_PATH_MAX], msg[CFG_PATH_MAX + CFG_NAME_MAX + 64];
        config_resolve_dir(g_config.default_dir, def, sizeof(def));
        snprintf(msg, sizeof(msg), "%s%s in %s (set on the General page).", d ? d->name : "(no shell)",
                 g_config.default_admin ? " as administrator" : "", def);
        const f32 indent = roundf(ImGui::GetFontSize() + ui_px(4.0f)) + ImGui::GetStyle().ItemInnerSpacing.x;     // under the label
        ImGui::Indent(indent);
        hint_text(msg);
        ImGui::Unindent(indent);
    }
    if (ui_radio("These tabs:", list)) set_startup_mode(true);
    if (!g_config.startup_count) return;

    ImGui::Spacing();
    draw_startup_table();
    ImGui::Spacing();
    ImGui::BeginDisabled(g_config.startup_count >= STARTUP_TAB_MAX);
    if (ImGui::Button("Add tab")) {
        config_add_startup_tab(&g_config, g_config.default_profile, g_config.default_admin, "");
        s_startup_status[0] = 0;
        changed();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(tabs_count() == 0);
    if (ImGui::Button("Use the open tabs")) use_open_tabs();
    ImGui::SetItemTooltip("Replace the list with the tabs open now (shell, admin, current directory).");
    ImGui::EndDisabled();
    if (s_startup_status[0]) {
        ImGui::SameLine(0.0f, fs);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(col_dim(), "%s", s_startup_status);
    }
    ImGui::Spacing();
    hint_text("The first tab is active. A shell that isn't installed opens the default shell; an empty directory is the "
              "default directory.");
}

// ---- Bookmarks -------------------------------------------------------------------------------------------------

static void draw_bookmarks() {
    const f32 fs = ImGui::GetFontSize();
    const ImGuiStyle& st = ImGui::GetStyle();
    hint_text("Bookmarked folders are listed in the new-tab menu of every shell. %VARIABLES% are expanded; the name is "
              "optional.");
    ImGui::Spacing();

    const f32 footer_h = ImGui::GetFrameHeightWithSpacing() * 2.0f + st.ItemSpacing.y;
    const f32 btn_w = ImGui::GetFrameHeight();
    const f32 actions_w = ImGui::CalcTextSize("Browse…").x + st.FramePadding.x * 2.0f + btn_w * 3.0f + st.ItemSpacing.x * 1.5f;
    i32 remove_at = -1, move_at = -1, move_by = 0;

    const ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                                  ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##bookmarks", 3, flags, ImVec2(0.0f, -footer_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.3f);
        ImGui::TableSetupColumn("Folder", ImGuiTableColumnFlags_WidthStretch, 0.7f);
        ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, actions_w);
        table_headers();

        for (u32 i = 0; i < g_config.bookmark_count; ++i) {
            Bookmark* b = &g_config.bookmarks[i];
            ImGui::PushID((int)i);
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            char label[CFG_NAME_MAX];
            bookmark_label(b, label, sizeof(label));
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ui_input("##name", label, b->name, sizeof(b->name))) changed();

            ImGui::TableNextColumn();
            char resolved[CFG_PATH_MAX];
            const u8 state = dir_state_cached(i, b->path, resolved, sizeof(resolved));
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ui_input("##path", nullptr, b->path, sizeof(b->path))) changed();
            if (state == DIR_MISSING) missing_folder(resolved);
            else if (state == DIR_UNCHECKED) ImGui::SetItemTooltip("%s\n(network folder, not checked)", resolved);
            else if (strchr(b->path, '%')) ImGui::SetItemTooltip("%s", resolved);

            ImGui::TableNextColumn();
            if (ImGui::Button("Browse…")) app_pick_folder("Bookmark folder", resolved, on_pick_bookmark_path, (void*)(uintptr_t)i);
            ImGui::SameLine(0.0f, st.ItemSpacing.x * 0.5f);
            ImGui::BeginDisabled(i == 0);
            if (icon_action("##up", UI_ICON_UP, "Move up")) {
                move_at = (i32)i;
                move_by = -1;
            }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, st.ItemSpacing.x * 0.5f);
            ImGui::BeginDisabled(i + 1 == g_config.bookmark_count);
            if (icon_action("##down", UI_ICON_DOWN, "Move down")) {
                move_at = (i32)i;
                move_by = 1;
            }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, st.ItemSpacing.x * 0.5f);
            if (icon_action("##remove", UI_ICON_CLOSE, "Remove")) remove_at = (i32)i;
            ImGui::PopID();
        }
        if (!g_config.bookmark_count) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("No bookmarks yet.");
        }
        ImGui::EndTable();
    }
    if (remove_at >= 0) {
        config_remove_bookmark(&g_config, (u32)remove_at);
        changed();
    }
    if (move_at >= 0) {
        config_move_bookmark(&g_config, (u32)move_at, move_by);
        changed();
    }

    ImGui::Spacing();
    const bool full = g_config.bookmark_count >= BOOKMARK_MAX;
    ImGui::BeginDisabled(full);
    if (ImGui::Button("Add folder…")) app_pick_folder("Add bookmark", nullptr, on_pick_add_bookmark, nullptr);
    ImGui::SameLine();
    ImGui::BeginDisabled(!tabs_active());
    if (ImGui::Button("Add current tab's directory")) {
        char dir[CFG_PATH_MAX];
        if (active_tab_dir(dir, sizeof(dir))) add_bookmark(dir);
        else str_copy(s_bookmark_status, sizeof(s_bookmark_status), "The current tab's directory is unknown.");
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (s_bookmark_status[0]) {
        ImGui::SameLine(0.0f, fs);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(col_dim(), "%s", s_bookmark_status);
    }
}

// ---- Profiles --------------------------------------------------------------------------------------------------

static void draw_builtins() {
    if (!ImGui::BeginTable("##builtins", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("Shell", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 9.0f);
    ImGui::TableSetupColumn("Command line", ImGuiTableColumnFlags_WidthStretch, 1.0f);    // explicit: Prop would use the content width
    for (u32 i = 0; i < g_profiles.count; ++i) {
        const Profile* p = &g_profiles.items[i];
        if (p->kind == PROF_CUSTOM) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(p->name);
        if (p->per_user) {
            ImGui::PushFont(nullptr, ui_font_size(12.0f));
            ImGui::TextColored(col_dim(), "installed per-user");
            ImGui::PopFont();
            ImGui::SetItemTooltip("Found in a per-user location (HKCU, %%LocalAppData%% or your PATH). Programs running "
                                  "as you can replace it, including what its admin tabs run.");
        }
        ImGui::TableNextColumn();
        if (g_fonts.mono) ImGui::PushFont(g_fonts.mono, 0.0f);
        ImGui::TextWrapped("%s", p->cmdline);
        if (g_fonts.mono) ImGui::PopFont();
        if (p->env[0]) ImGui::SetItemTooltip("Environment:\n%s", p->env);
    }
    ImGui::EndTable();
}

static bool custom_name_taken(u32 self, const char* name) {
    for (u32 i = 0; i < g_config.custom_count; ++i)
        if (i != self && str_ieq(g_config.customs[i].name, name)) return true;
    return false;
}

static u32 first_custom_named(const char* name) {
    for (u32 i = 0; i < g_config.custom_count; ++i)
        if (str_ieq(g_config.customs[i].name, name)) return i;
    return UINT32_MAX;
}

static void add_custom_profile() {
    if (g_config.custom_count >= CUSTOM_PROFILE_MAX) return;
    CustomProfile* p = &g_config.customs[g_config.custom_count];
    memset(p, 0, sizeof(*p));
    for (u32 n = g_config.custom_count + 1;; ++n) {
        snprintf(p->name, sizeof(p->name), "Profile %u", n);
        if (!custom_name_taken(g_config.custom_count, p->name)) break;
    }
    ++g_config.custom_count;
    changed();
}

static void remove_custom_profile(u32 index) {
    if (index >= g_config.custom_count) return;
    memmove(&g_config.customs[index], &g_config.customs[index + 1],
            (g_config.custom_count - index - 1) * sizeof(CustomProfile));
    --g_config.custom_count;
    memset(&g_config.customs[g_config.custom_count], 0, sizeof(CustomProfile));
    changed();
}

static void draw_custom(u32 i, f32 label_w, f32 fs, i32* remove_at) {
    CustomProfile* p = &g_config.customs[i];
    ImGui::PushID((int)i);

    // Renaming the default profile keeps it the default.
    char old_id[CFG_ID_MAX];
    snprintf(old_id, sizeof(old_id), "custom:%s", p->name);
    const bool was_default = str_ieq(old_id, g_config.default_profile);

    // Plain form rows, a hairline between profiles; × at the end of the name row removes it.
    const ImGuiStyle& st = ImGui::GetStyle();
    if (i > 0) ui_separator();
    row_label("Name", label_w);
    ImGui::SetNextItemWidth(fs * 16.0f);
    if (ui_input("##name", nullptr, p->name, sizeof(p->name))) {
        if (was_default) snprintf(g_config.default_profile, sizeof(g_config.default_profile), "custom:%s", p->name);
        for (u32 s = 0; s < g_config.startup_count; ++s) {
            StartupTab* t = &g_config.startup_tabs[s];
            if (str_ieq(old_id, t->profile)) snprintf(t->profile, sizeof(t->profile), "custom:%s", p->name);
        }
        changed();
    }
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight());
    if (icon_action("##remove", UI_ICON_CLOSE, "Remove this profile")) *remove_at = (i32)i;

    row_label("Command line", label_w);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ui_input("##cmd", "e.g. py.exe -q   or   \"C:\\Program Files\\App\\app.exe\" --flag", p->cmdline, sizeof(p->cmdline)))
        changed();

    row_label("Environment", label_w);
    const ImVec2 env_size(-FLT_MIN, ImGui::GetTextLineHeight() * 3.0f + st.FramePadding.y * 2.0f);
    if (ImGui::InputTextMultiline("##env", p->env, sizeof(p->env), env_size)) changed();
    ui_focus_ring();
    ImGui::SetItemTooltip("Extra environment variables: one NAME=value per line. %%VARIABLES%% are expanded.");

    if (!p->name[0] || !p->cmdline[0]) {
        row_indent(label_w);
        colored_wrapped(col_warn(), "Not listed until it has a name and a command line.");
    } else if (custom_name_taken(i, p->name)) {
        row_indent(label_w);
        colored_wrapped(col_warn(), "Another profile has the same name; only the first one is listed.");
    }
    // The built profile (quoting / expansion problems), when this entry is the one listed under its name.
    char id[CFG_ID_MAX];
    snprintf(id, sizeof(id), "custom:%s", p->name);
    const Profile* built = p->name[0] && p->cmdline[0] && first_custom_named(p->name) == i ? profiles_find(&g_profiles, id)
                                                                                            : nullptr;
    if (const char* issue = built ? profile_issue_text(built) : nullptr) {
        row_indent(label_w);
        colored_wrapped(built->issue == PROF_ISSUE_TOO_LONG ? col_error() : col_warn(), issue);
    }
    ImGui::PopID();
}

static void draw_snippet(const char* id, const char* text, u32 lines) {
    char buf[1024];
    str_copy(buf, sizeof(buf), text);
    ImGui::PushID(id);
    if (g_fonts.mono) ImGui::PushFont(g_fonts.mono, 0.0f);
    const ImVec2 size(-FLT_MIN, ImGui::GetTextLineHeight() * (f32)lines + ImGui::GetStyle().FramePadding.y * 2.0f);
    ImGui::InputTextMultiline("##snippet", buf, sizeof(buf), size, ImGuiInputTextFlags_ReadOnly);
    ui_focus_ring();
    if (g_fonts.mono) ImGui::PopFont();
    if (ImGui::Button("Copy")) ImGui::SetClipboardText(text);
    ImGui::PopID();
}

static void draw_profiles() {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = label_width();

    ui_section("Detected shells");
    draw_builtins();
    hint_text("Every shell can also be opened as administrator from the new-tab menu.");

    ui_section("Custom profiles");
    i32 remove_at = -1;
    for (u32 i = 0; i < g_config.custom_count; ++i) draw_custom(i, label_w, fs, &remove_at);
    if (remove_at >= 0) remove_custom_profile((u32)remove_at);
    if (!g_config.custom_count) ImGui::TextDisabled("None yet.");
    ImGui::BeginDisabled(g_config.custom_count >= CUSTOM_PROFILE_MAX);
    if (ImGui::Button("Add custom profile")) add_custom_profile();
    ImGui::EndDisabled();

    ui_section("Current directory of a tab");
    hint_text("\"Duplicate tab\" and \"Bookmark current directory\" use the directory the shell reports. cmd needs "
              "nothing. PowerShell's location is not its process directory: add this to your profile ($PROFILE) so it "
              "reports it on every prompt.");
    draw_snippet("ps", POWERSHELL_SNIPPET, 9);
    ImGui::Spacing();
    hint_text("Git Bash: add this to ~/.bashrc.");
    draw_snippet("bash", BASH_SNIPPET, 2);
}

// ---- Appearance ------------------------------------------------------------------------------------------------

// 16 ANSI colors as two rows of eight squares.
static void draw_swatches(ImDrawList* dl, ImVec2 pos, f32 cell, const ColorScheme* s) {
    for (u32 i = 0; i < 16; ++i) {
        const ImVec2 a(pos.x + (f32)(i % 8) * cell, pos.y + (f32)(i / 8) * cell);
        dl->AddRectFilled(a, ImVec2(a.x + cell, a.y + cell), rgb_u32(s->ansi[i]));
    }
}

static void draw_scheme_preview(const ColorScheme* s) {
    const f32 fs = ImGui::GetFontSize();
    const f32 lh = ImGui::GetTextLineHeight();
    const f32 pad = floorf(fs * 0.6f);
    const f32 w = ImGui::GetContentRegionAvail().x;
    const f32 h = pad * 2.0f + lh * 3.0f + floorf(fs * 0.4f) + floorf(lh * 0.9f) * 2.0f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(w, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), rgb_u32(s->bg), ImGui::GetStyle().FrameRounding);

    ImFont* font = g_fonts.mono ? g_fonts.mono : ImGui::GetFont();
    struct Run {
        const char* text;
        u32 color;
    };
    const Run lines[3][3] = {
        { { "PS C:\\src> ", s->fg }, { "git ", s->ansi[11] }, { "status", s->fg } },
        { { "On branch ", s->fg }, { "dev", s->ansi[2] }, { "", s->fg } },
        { { "modified:   ", s->ansi[1] }, { "src/main.cpp", s->ansi[9] }, { "  # note", s->ansi[8] } },
    };
    for (u32 l = 0; l < 3; ++l) {
        f32 x = p.x + pad;
        const f32 y = p.y + pad + (f32)l * lh;
        for (u32 r = 0; r < 3; ++r) {
            const char* t = lines[l][r].text;
            dl->AddText(font, fs, ImVec2(x, y), rgb_u32(lines[l][r].color), t);
            x += font->CalcTextSizeA(fs, FLT_MAX, 0.0f, t).x;
        }
    }
    // Cursor block after the prompt line.
    const f32 cx = p.x + pad + font->CalcTextSizeA(fs, FLT_MAX, 0.0f, "PS C:\\src> git status ").x;
    dl->AddRectFilled(ImVec2(cx, p.y + pad), ImVec2(cx + fs * 0.55f, p.y + pad + lh), rgb_u32(s->cursor));
    draw_swatches(dl, ImVec2(p.x + pad, p.y + pad + lh * 3.0f + floorf(fs * 0.4f)), floorf(lh * 0.9f), s);
}

// Theme and interface zoom: only sane-term.exe's own (embedded, the host's style rules).
static void draw_window_look(f32 fs, f32 label_w) {
    ui_section("Window");
    row_label("Theme", label_w);
    u32 theme = 0;
    const char* names[8];
    const u32 n = theme_count() < ARRAY_COUNT(names) ? theme_count() : (u32)ARRAY_COUNT(names);
    for (u32 i = 0; i < n; ++i) {
        names[i] = theme_name(i);
        if (str_ieq(theme_id(i), g_config.theme)) theme = i;
    }
    if (ui_segmented("##theme", names, n, &theme)) {
        str_copy(g_config.theme, sizeof(g_config.theme), theme_id(theme));
        changed();
    }

    // Interface zoom: presets in a compact combo (8 options are too many for a segmented control).
    row_label("Interface zoom", label_w);
    const i32 pct = (i32)(g_config.ui_scale * 100.0f + 0.5f);
    char preview[16];
    snprintf(preview, sizeof(preview), "%d %%", pct);
    ImGui::SetNextItemWidth(floorf(fs * 7.0f));
    if (ui_combo("##ui_zoom", preview, ImGuiComboFlags_HeightLarge)) {
        for (u32 i = 0; i < ARRAY_COUNT(UI_ZOOMS); ++i) {
            char label[16];
            snprintf(label, sizeof(label), "%d %%", UI_ZOOMS[i]);
            if (ui_item(label, UI_ZOOMS[i] == pct)) {
                g_config.ui_scale = (f32)UI_ZOOMS[i] / 100.0f;
                changed();
            }
            if (UI_ZOOMS[i] == pct) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0.0f, fs);
    ImGui::BeginDisabled(pct == 100);
    if (ImGui::Button("Reset##ui_zoom")) {
        g_config.ui_scale = 1.0f;
        changed();
    }
    ImGui::EndDisabled();
    row_indent(label_w);
    hint_text("Scales the title bar, tabs, menus, this window and dialogs. The terminal text keeps its own font size "
              "(below).");
}

static void draw_appearance() {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = label_width();
    if (app_standalone()) draw_window_look(fs, label_w);

    ui_section("Terminal");
    const ColorScheme* cur = scheme_find(g_config.scheme);
    row_label("Color scheme", label_w);
    ImGui::SetNextItemWidth(fs * 16.0f);
    if (ui_combo("##scheme", cur ? cur->name : g_config.scheme, ImGuiComboFlags_HeightLarge)) {
        const f32 cell = ui_px(7.0f);
        for (u32 i = 0; i < scheme_count(); ++i) {
            const ColorScheme* s = scheme_at(i);
            if (!s) continue;
            ImGui::PushID((int)i);
            const bool sel = s == cur;
            if (ui_item(s->name, sel)) {
                str_copy(g_config.scheme, sizeof(g_config.scheme), s->id);
                changed();
            }
            if (sel) ImGui::SetItemDefaultFocus();
            const ImVec2 mx = ImGui::GetItemRectMax(), mn = ImGui::GetItemRectMin();
            const f32 y = floorf(mn.y + (mx.y - mn.y - cell * 2.0f) * 0.5f);
            draw_swatches(ImGui::GetWindowDrawList(), ImVec2(mx.x - ui_px(10.0f) - cell * 8.0f, y), cell, s);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (cur) {
        row_indent(label_w);
        ImGui::BeginGroup();
        draw_scheme_preview(cur);
        ImGui::EndGroup();
    }

    row_label("Font size", label_w);
    f32 size = g_config.font_size;
    if (ui_slider("##font_size", &size, 6.0f, 72.0f, floorf(fs * 14.0f))) {
        size = floorf(size * 2.0f + 0.5f) * 0.5f;
        size = size < 6.0f ? 6.0f : size > 72.0f ? 72.0f : size;
        if (size != g_config.font_size) {
            g_config.font_size = size;
            changed();
        }
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%.1f pt", g_config.font_size);
    ImGui::SameLine(0.0f, fs);
    ImGui::BeginDisabled(g_config.font_size == 15.0f);
    if (ImGui::Button("Reset")) {
        g_config.font_size = 15.0f;
        changed();
    }
    ImGui::EndDisabled();
    row_indent(label_w);
    hint_text("Ctrl+click the slider to type a size. Ctrl+= / Ctrl+- / Ctrl+0 and Ctrl+mouse wheel change it from the "
              "terminal too.");
}

// ---- About -----------------------------------------------------------------------------------------------------

static void draw_about() {
    const f32 label_w = label_width();
    ui_section("Application");
    row_label("Name", label_w);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("sane-term");

    row_label("Version", label_w);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(ST_VERSION_STR);

    row_label("Repository", label_w);
    if (ImGui::Button("github.com/0xrsp/sane-win-term")) shell_open("https://github.com/0xrsp/sane-win-term");
    theme_help("Open the project page in your browser.");

    if (app_standalone() && s_update_hook && s_update_hook->draw_settings) s_update_hook->draw_settings(label_w);
}

// ---- window ----------------------------------------------------------------------------------------------------

void settings_ui_open(u8 page) {
    if (page <= SETTINGS_ABOUT) s_page = page;
    s_open = true;
    s_focus_next = true;
    s_bookmark_status[0] = 0;
    s_startup_status[0] = 0;
    s_startup_backup.count = 0;
    memset(s_dir_checks, 0, sizeof(s_dir_checks));
}

bool settings_ui_is_open() { return s_open; }

bool settings_ui_has_focus() { return s_open && s_has_focus; }

void settings_ui_draw() {
    s_has_focus = false;
    if (!s_open) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const f32 margin = ui_px(24.0f);
    const ImVec2 max_size(fmaxf(1.0f, vp->WorkSize.x - margin * 2.0f), fmaxf(1.0f, vp->WorkSize.y - margin * 3.0f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ui_px(800.0f), max_size.x), fminf(ui_px(560.0f), max_size.y)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    const ImVec2 min_size(fminf(ui_px(560.0f), max_size.x), fminf(ui_px(360.0f), max_size.y));
    ImGui::SetNextWindowSizeConstraints(min_size, ImVec2(FLT_MAX, FLT_MAX));
    // The UI scale (DPI or interface zoom) changed since the window was last drawn: scale it by the same factor
    // around its center, kept inside the main window.
    const f32 scale = theme_scale();
    if (s_win_scale > 0.0f && scale != s_win_scale) {
        const f32 k = scale / s_win_scale;
        const ImVec2 size(fminf(fmaxf(roundf(s_win_size.x * k), min_size.x), max_size.x),
                          fminf(fmaxf(roundf(s_win_size.y * k), min_size.y), max_size.y));
        const ImVec2 c(s_win_pos.x + s_win_size.x * 0.5f, s_win_pos.y + s_win_size.y * 0.5f);
        const f32 x1 = vp->WorkPos.x + vp->WorkSize.x - size.x, y1 = vp->WorkPos.y + vp->WorkSize.y - size.y;
        const ImVec2 pos(roundf(fmaxf(vp->WorkPos.x, fminf(c.x - size.x * 0.5f, x1))), roundf(fmaxf(vp->WorkPos.y, fminf(c.y - size.y * 0.5f, y1))));
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    }
    if (s_focus_next) {
        ImGui::SetNextWindowFocus();
        s_focus_next = false;
    }
    // No ImGui title bar: our header row (drag it, or any empty space, to move the window; edges resize).
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const bool visible = ImGui::Begin("Settings##sane_settings", nullptr, flags);    // a host may have a "Settings" too
    ImGui::PopStyleVar();
    s_win_pos = ImGui::GetWindowPos();
    s_win_size = ImGui::GetWindowSize();
    s_win_scale = scale;
    if (visible) {
        s_has_focus = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        // Esc closes the window, unless it was meant for a text field or a popup (combo) that was open.
        if (s_has_focus && !ImGui::GetIO().WantTextInput && !s_popup_was_open && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            s_open = false;

        const f32 gap = ui_px(12.0f), pad = gap + ui_px(14.0f);     // the title lines up with the sidebar labels
        const ImVec2 win = ImGui::GetWindowSize();
        ImGui::SetCursorPos(ImVec2(pad, ui_px(14.0f)));
        if (ui_dialog_header("Settings", win.x - pad - gap)) s_open = false;

        const f32 body_y = ImGui::GetCursorPosY(), body_h = fmaxf(1.0f, win.y - body_y - gap);
        ImGui::SetCursorPos(ImVec2(gap, body_y));
        // The sidebar gives up width first when the window is small for the UI scale (large interface zoom).
        const f32 nav_w = roundf(fminf(ui_px(176.0f), fmaxf(win.x * 0.2f, ImGui::GetFontSize() * 7.5f)));
        if (ImGui::BeginChild("##settings_nav", ImVec2(nav_w, body_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) {
            for (u8 i = 0; i < ARRAY_COUNT(PAGE_NAMES); ++i)
                if (ui_nav_item(PAGE_NAMES[i], s_page == i)) s_page = i;
        }
        ImGui::EndChild();
        ImGui::SameLine(0.0f, ui_px(20.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(2.0f), ui_px(2.0f)));
        const bool page = ImGui::BeginChild("##settings_page", ImVec2(win.x - ImGui::GetCursorPosX() - gap, body_h),
                                            ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar();
        if (page) {
            ImGui::PushItemWidth(-ui_px(12.0f));
            switch (s_page) {
            case SETTINGS_GENERAL: draw_general(); break;
            case SETTINGS_STARTUP: draw_startup(); break;
            case SETTINGS_BOOKMARKS: draw_bookmarks(); break;
            case SETTINGS_PROFILES: draw_profiles(); break;
            case SETTINGS_APPEARANCE: draw_appearance(); break;
            case SETTINGS_ABOUT: draw_about(); break;
            default: break;
            }
            ImGui::PopItemWidth();
        }
        ImGui::EndChild();
        s_popup_was_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    } else {
        s_popup_was_open = false;
    }
    ImGui::End();
}

}  // namespace sane
