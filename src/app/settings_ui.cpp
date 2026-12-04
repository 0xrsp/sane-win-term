// Settings window (Ctrl+, / ⚙): General, Startup, Bookmarks, Profiles, Appearance. Edits g_config live and calls
// app_config_changed() after every change (the app debounces saving).
#include "app/settings_ui.h"
#include "app/app.h"
#include "app/schemes.h"
#include "app/tabs.h"
#include "app/theme.h"
#include "config/config.h"
#include "core/str.h"
#include "core/timer.h"
#include "imgui.h"
#include "shell/profiles.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

// Folder existence, re-checked at most every DIR_CHECK_SECONDS per slot (paths can be slow network shares).
struct DirCheck {
    char path[CFG_PATH_MAX];    // resolved
    bool exists;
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

const char* const PAGE_NAMES[] = { "General", "Startup", "Bookmarks", "Profiles", "Appearance" };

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

static_assert(ARRAY_COUNT(PAGE_NAMES) == SETTINGS_APPEARANCE + 1, "one name per SettingsPage");

// ---- small helpers ---------------------------------------------------------------------------------------------

// Palette colors with fallbacks, so the window stays readable before the theme fills g_pal.
static ImVec4 col_error() { return g_pal.error.w > 0.0f ? g_pal.error : ImVec4(0.93f, 0.33f, 0.31f, 1.0f); }
static ImVec4 col_warn() { return g_pal.warn.w > 0.0f ? g_pal.warn : ImVec4(0.95f, 0.70f, 0.25f, 1.0f); }
static ImVec4 col_dim() {
    return g_pal.on_surface_variant.w > 0.0f ? g_pal.on_surface_variant : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
}

static ImU32 rgb_u32(u32 c) { return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 0xFF); }

static void changed() { app_config_changed(); }

static void hint_text(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, col_dim());
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

static void colored_wrapped(ImVec4 col, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// "Label" in the left column of a form row; the widget follows at x = label_w.
static void row_label(const char* label, f32 label_w) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(label_w);
}

static void row_indent(f32 label_w) { ImGui::SetCursorPosX(label_w); }

static bool dir_exists_cached(u32 slot, const char* raw, char* resolved, u32 cap) {
    config_resolve_dir(raw, resolved, cap);
    DirCheck* d = &s_dir_checks[slot];
    const f64 now = timer_now();
    if (strcmp(d->path, resolved) != 0 || now - d->at > DIR_CHECK_SECONDS) {
        str_copy(d->path, sizeof(d->path), resolved);
        d->exists = resolved[0] && path_is_dir(resolved);
        d->at = now;
    }
    return d->exists;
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
    if (ImGui::BeginCombo("##default_shell", preview, ImGuiComboFlags_HeightLarge)) {
        for (u32 i = 0; i < g_profiles.count; ++i) {
            const Profile* p = &g_profiles.items[i];
            ImGui::PushID((int)i);
            if (ImGui::Selectable(p->name, p == cur)) {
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
    if (ImGui::Checkbox("Run as administrator", &g_config.default_admin)) changed();
    ImGui::SetItemTooltip("Ctrl+Shift+T (and the start-up tab, unless the Startup page lists tabs) open the default shell "
                          "elevated (one UAC prompt per run).");
}

static void draw_default_dir(f32 label_w) {
    row_label("Default directory", label_w);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##default_dir", "%USERPROFILE%", g_config.default_dir, sizeof(g_config.default_dir)))
        changed();

    char resolved[CFG_PATH_MAX];
    const bool exists = dir_exists_cached(DIR_SLOT_DEFAULT, g_config.default_dir, resolved, sizeof(resolved));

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
    if (exists) {
        snprintf(msg, sizeof(msg), "New tabs start in %s", resolved);
        hint_text(msg);
    } else {
        snprintf(msg, sizeof(msg), "Folder not found: %s", resolved[0] ? resolved : "(empty)");
        colored_wrapped(col_error(), msg);
    }
}

static void draw_general() {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = floorf(fs * 10.5f);

    ImGui::SeparatorText("New tabs");
    draw_default_shell(label_w, fs);
    ImGui::Spacing();
    draw_default_dir(label_w);

    ImGui::SeparatorText("Behavior");
    row_label("When the shell exits", label_w);
    int close = g_config.close_on_exit <= CLOSE_NEVER ? (int)g_config.close_on_exit : (int)CLOSE_CLEAN;
    ImGui::SetNextItemWidth(fs * 18.0f);
    if (ImGui::Combo("##close_on_exit", &close, CLOSE_LABELS, (int)ARRAY_COUNT(CLOSE_LABELS))) {
        g_config.close_on_exit = (u8)close;
        changed();
    }
    ImGui::SetItemTooltip("A tab that stays open shows the exit code; Enter restarts the shell, Esc closes the tab.");

    row_label("Scrollback lines", label_w);
    int lines = (int)g_config.scrollback;
    ImGui::SetNextItemWidth(fs * 9.0f);
    if (ImGui::InputInt("##scrollback", &lines, 1000, 10000)) {
        lines = lines < 0 ? 0 : lines > 100000 ? 100000 : lines;
        if ((u32)lines != g_config.scrollback) {
            g_config.scrollback = (u32)lines;
            changed();
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("0 – 100000");

    row_indent(label_w);
    if (ImGui::Checkbox("Copy on select", &g_config.copy_on_select)) changed();
    ImGui::SetItemTooltip("Copy the selection to the clipboard as soon as the mouse button is released.");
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
    const bool open = ImGui::BeginCombo("##shell", preview, ImGuiComboFlags_HeightLarge);
    if (!cur) {
        ImGui::PopStyleColor();
        if (const Profile* d = profiles_default(&g_profiles, &g_config))
            ImGui::SetItemTooltip("Not found on this computer: %s opens instead.", d->name);
    }
    if (!open) return;
    for (u32 i = 0; i < g_profiles.count; ++i) {
        const Profile* p = &g_profiles.items[i];
        ImGui::PushID((int)i);
        if (ImGui::Selectable(p->name, p == cur)) {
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
    if (!dir_exists_cached(DIR_SLOT_STARTUP + i, raw, resolved, sizeof(resolved))) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(col_error(), "!");
        ImGui::SetItemTooltip("Folder not found: %s", resolved[0] ? resolved : "(empty)");
        ImGui::SameLine();
    }
    const f32 sp = ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + sp));
    if (ImGui::InputTextWithHint("##dir", "Default directory", s->dir, sizeof(s->dir))) changed();
    if (!s->dir[0] || strchr(s->dir, '%')) ImGui::SetItemTooltip("%s", resolved);
    ImGui::SameLine(0.0f, sp);
    if (!ImGui::BeginCombo("##dirs", nullptr, ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLarge))
        return;
    char def[CFG_PATH_MAX];
    config_resolve_dir(g_config.default_dir, def, sizeof(def));
    if (ImGui::Selectable("Default directory", !s->dir[0])) {
        s->dir[0] = 0;
        changed();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", def);
    if (g_config.bookmark_count) ImGui::Separator();
    for (u32 b = 0; b < g_config.bookmark_count; ++b) {
        const Bookmark* bm = &g_config.bookmarks[b];
        char name[CFG_NAME_MAX];
        ImGui::PushID((int)b);
        if (ImGui::Selectable(bookmark_label(bm, name, sizeof(name)), !strcmp(bm->path, s->dir))) {
            str_copy(s->dir, sizeof(s->dir), bm->path);
            changed();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", bm->path);
        ImGui::PopID();
    }
    ImGui::Separator();
    if (ImGui::Selectable("Browse…")) app_pick_folder("Start-up tab directory", resolved, on_pick_startup_dir, (void*)(uintptr_t)i);
    ImGui::EndCombo();
}

static void draw_startup_table() {
    const f32 fs = ImGui::GetFontSize();
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 btn_w = ImGui::GetFrameHeight();
    const f32 actions_w = btn_w * 3.0f + st.ItemSpacing.x * 2.0f;
    const f32 admin_w = ImGui::CalcTextSize("Admin").x + st.CellPadding.x * 2.0f;
    i32 remove_at = -1, move_at = -1, move_by = 0;

    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("##startup", 4, flags)) return;
    ImGui::TableSetupColumn("Shell", ImGuiTableColumnFlags_WidthFixed, floorf(fs * 11.0f));
    ImGui::TableSetupColumn("Admin", ImGuiTableColumnFlags_WidthFixed, admin_w > btn_w ? admin_w : btn_w);
    ImGui::TableSetupColumn("Directory", ImGuiTableColumnFlags_WidthStretch, 1.0f);    // explicit: Prop would use the content width
    ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, actions_w);
    ImGui::TableHeadersRow();

    for (u32 i = 0; i < g_config.startup_count; ++i) {
        StartupTab* s = &g_config.startup_tabs[i];
        ImGui::PushID((int)i);
        ImGui::TableNextRow();

        ImGui::TableNextColumn();
        startup_shell_combo(s);

        ImGui::TableNextColumn();
        if (ImGui::Checkbox("##admin", &s->admin)) changed();
        ImGui::SetItemTooltip("Run as administrator (one UAC prompt per run).");

        ImGui::TableNextColumn();
        startup_dir_cell(i, s);

        ImGui::TableNextColumn();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) {
            move_at = (i32)i;
            move_by = -1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == g_config.startup_count);
        if (ImGui::ArrowButton("##down", ImGuiDir_Down)) {
            move_at = (i32)i;
            move_by = 1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("×", ImVec2(btn_w, 0.0f))) remove_at = (i32)i;
        ImGui::SetItemTooltip("Remove");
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
    if (ImGui::RadioButton("One tab with the default shell and directory", !list)) set_startup_mode(false);
    if (!list) {
        const Profile* d = profiles_default(&g_profiles, &g_config);
        char def[CFG_PATH_MAX], msg[CFG_PATH_MAX + CFG_NAME_MAX + 64];
        config_resolve_dir(g_config.default_dir, def, sizeof(def));
        snprintf(msg, sizeof(msg), "%s%s in %s (set on the General page).", d ? d->name : "(no shell)",
                 g_config.default_admin ? " as administrator" : "", def);
        ImGui::Indent(ImGui::GetFrameHeightWithSpacing());
        hint_text(msg);
        ImGui::Unindent(ImGui::GetFrameHeightWithSpacing());
    }
    if (ImGui::RadioButton("These tabs:", list)) set_startup_mode(true);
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
    const f32 actions_w = ImGui::CalcTextSize("Browse…").x + st.FramePadding.x * 2.0f + btn_w * 3.0f + st.ItemSpacing.x * 3.0f;
    i32 remove_at = -1, move_at = -1, move_by = 0;

    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                                  ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##bookmarks", 3, flags, ImVec2(0.0f, -footer_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.3f);
        ImGui::TableSetupColumn("Folder", ImGuiTableColumnFlags_WidthStretch, 0.7f);
        ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, actions_w);
        ImGui::TableHeadersRow();

        for (u32 i = 0; i < g_config.bookmark_count; ++i) {
            Bookmark* b = &g_config.bookmarks[i];
            ImGui::PushID((int)i);
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            char label[CFG_NAME_MAX];
            bookmark_label(b, label, sizeof(label));
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##name", label, b->name, sizeof(b->name))) changed();

            ImGui::TableNextColumn();
            char resolved[CFG_PATH_MAX];
            if (!dir_exists_cached(i, b->path, resolved, sizeof(resolved))) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(col_error(), "!");
                ImGui::SetItemTooltip("Folder not found: %s", resolved[0] ? resolved : "(empty)");
                ImGui::SameLine();
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##path", b->path, sizeof(b->path))) changed();
            if (strchr(b->path, '%')) ImGui::SetItemTooltip("%s", resolved);

            ImGui::TableNextColumn();
            if (ImGui::Button("Browse…")) app_pick_folder("Bookmark folder", resolved, on_pick_bookmark_path, (void*)(uintptr_t)i);
            ImGui::SameLine();
            ImGui::BeginDisabled(i == 0);
            if (ImGui::ArrowButton("##up", ImGuiDir_Up)) {
                move_at = (i32)i;
                move_by = -1;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(i + 1 == g_config.bookmark_count);
            if (ImGui::ArrowButton("##down", ImGuiDir_Down)) {
                move_at = (i32)i;
                move_by = 1;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("×", ImVec2(btn_w, 0.0f))) remove_at = (i32)i;
            ImGui::SetItemTooltip("Remove");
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
    if (!ImGui::BeginTable("##builtins", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("Shell", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 9.0f);
    ImGui::TableSetupColumn("Command line", ImGuiTableColumnFlags_WidthStretch);
    for (u32 i = 0; i < g_profiles.count; ++i) {
        const Profile* p = &g_profiles.items[i];
        if (p->kind == PROF_CUSTOM) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(p->name);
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

    row_label("Name", label_w);
    ImGui::SetNextItemWidth(fs * 16.0f);
    if (ImGui::InputText("##name", p->name, sizeof(p->name))) {
        if (was_default) snprintf(g_config.default_profile, sizeof(g_config.default_profile), "custom:%s", p->name);
        for (u32 s = 0; s < g_config.startup_count; ++s) {
            StartupTab* t = &g_config.startup_tabs[s];
            if (str_ieq(old_id, t->profile)) snprintf(t->profile, sizeof(t->profile), "custom:%s", p->name);
        }
        changed();
    }
    ImGui::SameLine();
    if (ImGui::Button("Remove")) *remove_at = (i32)i;

    row_label("Command line", label_w);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##cmd", "e.g. py.exe -q   or   \"C:\\Program Files\\App\\app.exe\" --flag", p->cmdline,
                                 sizeof(p->cmdline)))
        changed();

    row_label("Environment", label_w);
    const ImVec2 env_size(-FLT_MIN, ImGui::GetTextLineHeight() * 3.0f + ImGui::GetStyle().FramePadding.y * 2.0f);
    if (ImGui::InputTextMultiline("##env", p->env, sizeof(p->env), env_size)) changed();
    ImGui::SetItemTooltip("Extra environment variables: one NAME=value per line. %%VARIABLES%% are expanded.");

    if (!p->name[0] || !p->cmdline[0]) {
        row_indent(label_w);
        colored_wrapped(col_warn(), "Not listed until it has a name and a command line.");
    } else if (custom_name_taken(i, p->name)) {
        row_indent(label_w);
        colored_wrapped(col_warn(), "Another profile has the same name; only the first one is listed.");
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
    if (g_fonts.mono) ImGui::PopFont();
    if (ImGui::Button("Copy")) ImGui::SetClipboardText(text);
    ImGui::PopID();
}

static void draw_profiles() {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = floorf(fs * 8.5f);

    ImGui::SeparatorText("Detected shells");
    draw_builtins();
    hint_text("Every shell can also be opened as administrator from the new-tab menu.");

    ImGui::SeparatorText("Custom profiles");
    i32 remove_at = -1;
    for (u32 i = 0; i < g_config.custom_count; ++i) {
        if (i) ImGui::Separator();
        draw_custom(i, label_w, fs, &remove_at);
    }
    if (remove_at >= 0) remove_custom_profile((u32)remove_at);
    if (!g_config.custom_count) ImGui::TextDisabled("None yet.");
    ImGui::BeginDisabled(g_config.custom_count >= CUSTOM_PROFILE_MAX);
    if (ImGui::Button("Add custom profile")) add_custom_profile();
    ImGui::EndDisabled();

    ImGui::SeparatorText("Current directory of a tab");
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

static void draw_appearance() {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = floorf(fs * 8.5f);

    ImGui::SeparatorText("Window");
    row_label("UI theme", label_w);
    const char* theme_preview = g_config.theme;
    for (u32 i = 0; i < theme_count(); ++i)
        if (str_ieq(theme_id(i), g_config.theme)) theme_preview = theme_name(i);
    ImGui::SetNextItemWidth(fs * 14.0f);
    if (ImGui::BeginCombo("##theme", theme_preview)) {
        for (u32 i = 0; i < theme_count(); ++i) {
            const bool sel = str_ieq(theme_id(i), g_config.theme);
            if (ImGui::Selectable(theme_name(i), sel)) {
                str_copy(g_config.theme, sizeof(g_config.theme), theme_id(i));
                changed();
            }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::SeparatorText("Terminal");
    const ColorScheme* cur = scheme_find(g_config.scheme);
    row_label("Color scheme", label_w);
    ImGui::SetNextItemWidth(fs * 14.0f);
    if (ImGui::BeginCombo("##scheme", cur ? cur->name : g_config.scheme, ImGuiComboFlags_HeightLarge)) {
        const f32 lh = ImGui::GetTextLineHeight();
        const f32 cell = floorf(lh * 0.5f);
        for (u32 i = 0; i < scheme_count(); ++i) {
            const ColorScheme* s = scheme_at(i);
            if (!s) continue;
            ImGui::PushID((int)i);
            const bool sel = s == cur;
            if (ImGui::Selectable(s->name, sel)) {
                str_copy(g_config.scheme, sizeof(g_config.scheme), s->id);
                changed();
            }
            if (sel) ImGui::SetItemDefaultFocus();
            const ImVec2 mx = ImGui::GetItemRectMax(), mn = ImGui::GetItemRectMin();
            const f32 y = floorf(mn.y + (mx.y - mn.y - cell * 2.0f) * 0.5f);
            draw_swatches(ImGui::GetWindowDrawList(), ImVec2(mx.x - cell * 8.0f, y), cell, s);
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
    ImGui::SetNextItemWidth(fs * 14.0f);
    if (ImGui::SliderFloat("##font_size", &size, 6.0f, 72.0f, "%.1f pt", ImGuiSliderFlags_AlwaysClamp)) {
        size = floorf(size * 2.0f + 0.5f) * 0.5f;
        size = size < 6.0f ? 6.0f : size > 72.0f ? 72.0f : size;
        if (size != g_config.font_size) {
            g_config.font_size = size;
            changed();
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(g_config.font_size == 15.0f);
    if (ImGui::Button("Reset")) {
        g_config.font_size = 15.0f;
        changed();
    }
    ImGui::EndDisabled();
    row_indent(label_w);
    hint_text("Ctrl+= / Ctrl+- / Ctrl+0 and Ctrl+mouse wheel change it from the terminal too.");
}

// ---- window ----------------------------------------------------------------------------------------------------

void settings_ui_open(u8 page) {
    if (page <= SETTINGS_APPEARANCE) s_page = page;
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
    const f32 scale = app_dpi_scale();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(760.0f * scale, 540.0f * scale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (s_focus_next) {
        ImGui::SetNextWindowFocus();
        s_focus_next = false;
    }
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("Settings", &s_open, flags)) {
        s_has_focus = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        // Esc closes the window, unless it was meant for a text field or a popup (combo) that was open.
        if (s_has_focus && !ImGui::GetIO().WantTextInput && !s_popup_was_open && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            s_open = false;

        const f32 fs = ImGui::GetFontSize();
        if (ImGui::BeginChild("##settings_nav", ImVec2(floorf(fs * 9.0f), 0.0f), ImGuiChildFlags_Borders)) {
            for (u8 i = 0; i < ARRAY_COUNT(PAGE_NAMES); ++i)
                if (ImGui::Selectable(PAGE_NAMES[i], s_page == i)) s_page = i;
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("##settings_page", ImVec2(0.0f, 0.0f))) {
            switch (s_page) {
            case SETTINGS_GENERAL: draw_general(); break;
            case SETTINGS_STARTUP: draw_startup(); break;
            case SETTINGS_BOOKMARKS: draw_bookmarks(); break;
            case SETTINGS_PROFILES: draw_profiles(); break;
            case SETTINGS_APPEARANCE: draw_appearance(); break;
            default: break;
            }
        }
        ImGui::EndChild();
        s_popup_was_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    } else {
        s_popup_was_open = false;
    }
    ImGui::End();
}
