// Standalone self-updater UI and lifecycle (update_ui.h, libextupdate). Compiled only into sane-term.exe.
#include "app/update_ui.h"
#include "extup/extup.h"
#include "version.h"
#include "ui/host.h"
#include "ui/settings_ui.h"
#include "ui/tabs.h"
#include "ui/theme.h"
#include "ui/ui_draw.h"
#include "zc/pathsafe.h"
#include "zc/shellopen.h"
#include "zc/str.h"
#include "zc/wake.h"
#include "imgui.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace sane {

namespace {
struct UpdateUi {
    void (*request_quit)();
    bool inited;
    bool open;                  // non-modal Software update window is visible
    bool open_request;          // open (or raise) the update window on the next frame
    bool focus_on_open;         // focus the update window on open (user-initiated)
    bool manual_check;          // user explicitly clicked "Check for updates"
    bool download_started;      // user clicked "Update"
    bool was_cancelled;         // user clicked "Cancel"
    u8 prev_state;              // last observed ExtupState
    char prompted_tag[64];      // tag we already auto-opened the window for this session
    char notes_tag[64];         // tag currently cached in `notes`
    char notes[16384];
    char schedule_err[128];
};
}  // namespace

static UpdateUi s_up;
static const char* const WINDOW_ID = "Software update##sane_update";

static void request_open(bool focus) {
    s_up.open_request = true;
    if (focus) s_up.focus_on_open = true;
}

// ---- formatting helpers --------------------------------------------------------------------------------

static void format_bytes(u64 bytes, char* out, u32 cap) {
    if (bytes < 1024ull) snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024ull * 1024ull) snprintf(out, cap, "%.1f KB", (f64)bytes / 1024.0);
    else if (bytes < 1024ull * 1024ull * 1024ull) snprintf(out, cap, "%.1f MB", (f64)bytes / (1024.0 * 1024.0));
    else snprintf(out, cap, "%.2f GB", (f64)bytes / (1024.0 * 1024.0 * 1024.0));
}

static void draw_progress_bar(f32 width, f32 frac) {
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    const f32 h = ui_px(8.0f);
    const f32 r = h * 0.5f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p.x + width, p.y + h);
    dl->AddRectFilled(p, p1, ui_col(g_pal.field), r);
    const f32 fill_w = roundf(width * frac);
    if (fill_w >= 2.0f) dl->AddRectFilled(p, ImVec2(p.x + fill_w, p1.y), ui_col(g_pal.accent), r);
    dl->AddRect(p, p1, ui_col(g_pal.border), r, 1.0f);
}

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

static void colored_wrapped(ImVec4 col, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// ---- actions -------------------------------------------------------------------------------------------

static void start_manual_check(bool open_window) {
    ExtupStatus st = {};
    extup_status(&st);
    if (st.state == EXTUP_AVAILABLE || st.state == EXTUP_DOWNLOADING || st.state == EXTUP_READY) {
        request_open(true);
        app_wake();
        return;
    }
    s_up.manual_check = true;
    s_up.download_started = false;
    s_up.was_cancelled = false;
    s_up.schedule_err[0] = 0;
    s_up.prompted_tag[0] = 0;
    if (open_window) request_open(true);
    if (st.state != EXTUP_CHECKING && st.state != EXTUP_DISABLED) extup_check(EXTUP_CHECK_IGNORE_SKIP);
    app_wake();
}

static void on_menu_check() { start_manual_check(true); }

static const char* on_menu_label() {
    ExtupStatus st = {};
    extup_status(&st);
    switch (st.state) {
        case EXTUP_AVAILABLE: return "Update available\xE2\x80\xA6";
        case EXTUP_DOWNLOADING: return "Downloading update\xE2\x80\xA6";
        case EXTUP_READY: return "Restart to update\xE2\x80\xA6";
        default: return "Check for updates\xE2\x80\xA6";
    }
}

// ---- Settings -> About -> Updates ----------------------------------------------------------------------

static void draw_settings_updates(f32 label_w) {
    ExtupStatus st = {};
    extup_status(&st);

    ui_section("Updates");
    row_indent(label_w);
    if (ui_checkbox("Check for updates on startup", &g_config.check_for_updates)) app_config_changed();
    ImGui::SetItemTooltip("Check GitHub releases in the background when sane-term starts.");

    if (st.updated_to[0]) {
        row_indent(label_w);
        char msg[128];
        snprintf(msg, sizeof(msg), "Updated to %s on this launch.", st.updated_to);
        colored_wrapped(g_pal.ok, msg);
    }

    if (g_config.skip_update_tag[0]) {
        row_label("Skipped version", label_w);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(g_config.skip_update_tag);
        ImGui::SameLine();
        if (ImGui::Button("Clear##skip_update")) {
            g_config.skip_update_tag[0] = 0;
            extup_set_skip_tag(nullptr);
            app_config_changed();
        }
    }

    row_indent(label_w);
    if (st.state == EXTUP_AVAILABLE) {
        if (ui_button_primary("View update\xE2\x80\xA6")) {
            request_open(true);
            app_wake();
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(g_pal.accent, "%s available", st.tag);
    } else if (st.state == EXTUP_DOWNLOADING) {
        if (ImGui::Button("Show progress\xE2\x80\xA6")) {
            request_open(true);
            app_wake();
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        if (st.download_bytes > 0) {
            const u32 pct = (u32)((st.done_bytes * 100ull) / st.download_bytes);
            ImGui::TextColored(g_pal.text_dim, "Downloading %s (%u%%)", st.tag, pct > 100 ? 100 : pct);
        } else {
            ImGui::TextColored(g_pal.text_dim, "Downloading %s\xE2\x80\xA6", st.tag);
        }
    } else if (st.state == EXTUP_READY) {
        if (ui_button_primary("Restart to update\xE2\x80\xA6")) {
            request_open(true);
            app_wake();
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(g_pal.ok, st.scheduled == EXTUP_APPLY_AT_NEXT_START ? "%s ready (scheduled for next start)" : "%s ready",
                           st.tag);
    } else {
        const bool checking = st.state == EXTUP_CHECKING;
        const bool disabled = st.state == EXTUP_DISABLED;
        ImGui::BeginDisabled(checking || disabled);
        if (ImGui::Button(checking ? "Checking\xE2\x80\xA6" : "Check for updates")) start_manual_check(false);
        ImGui::EndDisabled();
        if (st.state == EXTUP_UP_TO_DATE && s_up.manual_check) {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            if (st.skipped) ImGui::TextColored(g_pal.text_dim, "Skipped %s", st.tag);
            else ImGui::TextColored(g_pal.ok, "Up to date (v" ST_VERSION_STR ")");
        } else if (st.state == EXTUP_ERROR && s_up.was_cancelled) {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(g_pal.text_dim, "Cancelled");
        }
    }

    if (st.state == EXTUP_DISABLED && st.error[0]) {
        row_indent(label_w);
        ui_hint(st.error);
    } else if (st.state == EXTUP_ERROR && !s_up.was_cancelled && (s_up.manual_check || s_up.download_started) && st.error[0]) {
        row_indent(label_w);
        colored_wrapped(g_pal.error, st.error);
    }
}

static const UpdateHook s_update_hook = { on_menu_check, draw_settings_updates, on_menu_label };

// ---- lifecycle -----------------------------------------------------------------------------------------

bool update_ui_init(void (*request_quit)()) {
    s_up = {};
    s_up.request_quit = request_quit;

    ExtupConfig cfg = {};
    cfg.owner = "0xrsp";
    cfg.repo = "sane-win-term";
    cfg.current_version = ST_VERSION_STR;
    cfg.user_agent = "sane-term/" ST_VERSION_STR;
    cfg.skip_tag = g_config.skip_update_tag[0] ? g_config.skip_update_tag : nullptr;
    cfg.notify = [](void*) { ::app_wake(); };

    const u8 r = extup_init(&cfg);
    if (r == EXTUP_INIT_EXIT) return false;

    s_up.inited = true;
    ExtupStatus st = {};
    extup_status(&st);
    s_up.prev_state = st.state;
    settings_set_update_hook(&s_update_hook);
    return true;
}

void update_ui_on_start(bool scripted) {
    if (!s_up.inited || scripted) return;
    ExtupStatus st = {};
    extup_status(&st);
    if (st.updated_to[0]) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Updated to %s", st.updated_to);
        tabbar_notify(msg, 6.0);
    }
    if (g_config.check_for_updates && st.state != EXTUP_DISABLED) {
        s_up.manual_check = false;
        s_up.download_started = false;
        s_up.was_cancelled = false;
        extup_check(0);
    }
}

void update_ui_shutdown(bool scripted) {
    if (!s_up.inited) return;
    s_up.inited = false;
    settings_set_update_hook(nullptr);
    char err[512] = {};
    if (!extup_shutdown(err, sizeof(err)) && !scripted && err[0]) {
        char msg[640];
        snprintf(msg, sizeof(msg), "Couldn't apply the update now (%s).\nIt will be retried the next time sane-term starts.", err);
        wchar_t wmsg[640];
        wide_from_utf8_trunc(wmsg, ARRAY_COUNT(wmsg), msg);
        MessageBoxW(nullptr, wmsg, L"sane-term", MB_ICONWARNING);
    }
}

// ---- modal ---------------------------------------------------------------------------------------------

static const char* modal_title(u8 state) {
    switch (state) {
        case EXTUP_AVAILABLE: return "Update available";
        case EXTUP_DOWNLOADING: return "Downloading update";
        case EXTUP_READY: return "Update ready";
        default: return "Software update";
    }
}

static void draw_available(const ExtupStatus& st, f32 width, f32 fs, bool* close) {
    char line[192];
    snprintf(line, sizeof(line), "sane-term %s is available (you have v" ST_VERSION_STR ").", st.tag);
    ImGui::TextWrapped("%s", line);

    char sz[32];
    format_bytes(st.download_bytes, sz, sizeof(sz));
    char details[192];
    if (st.files_removed > 0) {
        snprintf(details, sizeof(details), "%u file%s to update, %u to remove \xC2\xB7 %s", st.files_changed,
                 st.files_changed == 1 ? "" : "s", st.files_removed, sz);
    } else {
        snprintf(details, sizeof(details), "%u file%s to update \xC2\xB7 %s", st.files_changed, st.files_changed == 1 ? "" : "s", sz);
    }
    ui_hint(details);

    if (st.url[0] && url_web_safe(st.url)) {
        if (ImGui::Button("View release on GitHub")) shell_open(st.url);
    }

    if (s_up.notes[0]) {
        ui_section("Release notes");
        const f32 max_h = fminf(ui_px(180.0f), fmaxf(ui_px(80.0f), ImGui::GetMainViewport()->WorkSize.y * 0.35f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.field);
        if (ImGui::BeginChild("##update_notes", ImVec2(width, max_h), ImGuiChildFlags_Borders)) {
            ImGui::TextWrapped("%s", s_up.notes);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
    const f32 sp = ImGui::GetStyle().ItemSpacing.x;
    const f32 bw = floorf(fs * 6.5f);
    if (ImGui::Button("Skip version")) {
        str_copy(g_config.skip_update_tag, sizeof(g_config.skip_update_tag), st.tag);
        extup_set_skip_tag(st.tag);
        app_config_changed();
        *close = true;
    }
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x + width - bw * 2.0f - sp);
    if (ImGui::Button("Later", ImVec2(bw, 0.0f))) *close = true;
    ImGui::SameLine();
    if (ui_button_primary("Update", ImVec2(bw, 0.0f))) {
        s_up.download_started = true;
        s_up.was_cancelled = false;
        s_up.schedule_err[0] = 0;
        extup_download();
    }
}

static void draw_downloading(const ExtupStatus& st, f32 width, f32 fs, bool* close) {
    ImGui::Text("Downloading sane-term %s\xE2\x80\xA6", st.tag);
    ImGui::Dummy(ImVec2(0.0f, ui_px(4.0f)));
    const f32 frac = st.download_bytes > 0 ? (f32)((f64)st.done_bytes / (f64)st.download_bytes) : 0.0f;
    draw_progress_bar(width, frac);

    if (st.download_bytes > 0) {
        char done_s[32], total_s[32], info[96];
        format_bytes(st.done_bytes, done_s, sizeof(done_s));
        format_bytes(st.download_bytes, total_s, sizeof(total_s));
        const u32 pct = (u32)((st.done_bytes * 100ull) / st.download_bytes);
        snprintf(info, sizeof(info), "%s / %s (%u%%)", done_s, total_s, pct > 100 ? 100 : pct);
        ui_hint(info);
    } else {
        ui_hint("Preparing download\xE2\x80\xA6");
    }

    ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
    const f32 bw = floorf(fs * 6.5f);
    ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x + width - bw);
    if (ImGui::Button("Cancel", ImVec2(bw, 0.0f))) {
        s_up.was_cancelled = true;
        s_up.download_started = false;
        extup_cancel();
        tabbar_notify("Update download cancelled");
        *close = true;
    }
}

static void draw_ready(const ExtupStatus& st, f32 width, f32 fs, bool* close) {
    char line[192];
    snprintf(line, sizeof(line), "sane-term %s has been downloaded and verified.", st.tag);
    ImGui::TextWrapped("%s", line);
    ui_hint("Restart now to apply the update, or install it automatically the next time sane-term starts.");
    if (st.scheduled == EXTUP_APPLY_AT_NEXT_START) colored_wrapped(g_pal.ok, "Scheduled to install on next start.");
    if (s_up.schedule_err[0]) colored_wrapped(g_pal.error, s_up.schedule_err);

    ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
    const f32 sp = ImGui::GetStyle().ItemSpacing.x;
    const f32 next_w = floorf(fs * 8.5f);
    const f32 restart_w = floorf(fs * 8.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x + width - next_w - restart_w - sp);
    if (ImGui::Button("On next start", ImVec2(next_w, 0.0f))) {
        if (extup_schedule(EXTUP_APPLY_AT_NEXT_START)) {
            tabbar_notify("Update will be installed on next start");
            *close = true;
        } else {
            str_copy(s_up.schedule_err, sizeof(s_up.schedule_err), "Couldn't schedule the update.");
        }
    }
    ImGui::SameLine();
    if (ui_button_primary("Restart now", ImVec2(restart_w, 0.0f))) {
        if (extup_schedule(EXTUP_APPLY_AT_EXIT_RELAUNCH)) {
            *close = true;
            if (s_up.request_quit) s_up.request_quit();
        } else {
            str_copy(s_up.schedule_err, sizeof(s_up.schedule_err), "Couldn't schedule the update.");
        }
    }
}

static void draw_other(const ExtupStatus& st, f32 width, f32 fs, bool* close) {
    const f32 sp = ImGui::GetStyle().ItemSpacing.x;
    const f32 bw = floorf(fs * 6.5f);

    if (st.state == EXTUP_CHECKING) {
        ImGui::TextUnformatted("Checking for updates\xE2\x80\xA6");
        ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
        ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x + width - bw);
        if (ImGui::Button("Cancel", ImVec2(bw, 0.0f))) {
            s_up.was_cancelled = true;
            s_up.manual_check = false;
            extup_cancel();
            *close = true;
        }
        return;
    }

    if (st.state == EXTUP_UP_TO_DATE || st.state == EXTUP_IDLE) {
        ImGui::TextUnformatted("sane-term is up to date (v" ST_VERSION_STR ").");
        if (st.skipped && st.tag[0]) {
            char note[128];
            snprintf(note, sizeof(note), "Release %s is currently skipped.", st.tag);
            ui_hint(note);
        }
        ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
        ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x + width - bw);
        if (ui_button_primary("OK", ImVec2(bw, 0.0f))) *close = true;
        return;
    }

    if (st.state == EXTUP_DISABLED) {
        ImGui::TextUnformatted("Updates are disabled for this build.");
        if (st.error[0]) ui_hint(st.error);
        ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
        ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x + width - bw);
        if (ImGui::Button("Close", ImVec2(bw, 0.0f))) *close = true;
        return;
    }

    // EXTUP_ERROR
    if (s_up.was_cancelled) {
        ImGui::TextUnformatted("Update cancelled.");
    } else {
        colored_wrapped(g_pal.error, s_up.download_started ? "Update download failed." : "Couldn't check for updates.");
        if (st.error[0]) ui_hint(st.error);
    }
    ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
    ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x + width - bw * 2.0f - sp);
    if (ImGui::Button("Close", ImVec2(bw, 0.0f))) *close = true;
    ImGui::SameLine();
    if (ui_button_primary("Retry", ImVec2(bw, 0.0f))) {
        const u32 flags = EXTUP_CHECK_IGNORE_SKIP | (s_up.download_started ? EXTUP_CHECK_DOWNLOAD : 0u);
        s_up.manual_check = true;
        s_up.was_cancelled = false;
        extup_check(flags);
    }
}

void update_ui_draw() {
    if (!s_up.inited) return;

    ExtupStatus st = {};
    extup_status(&st);

    if (st.tag[0] && strcmp(s_up.notes_tag, st.tag) != 0) {
        str_copy(s_up.notes_tag, sizeof(s_up.notes_tag), st.tag);
        extup_release_notes(s_up.notes, sizeof(s_up.notes));
    }

    if (st.state != s_up.prev_state) {
        const u8 prev = s_up.prev_state;
        s_up.prev_state = st.state;
        s_up.schedule_err[0] = 0;

        if (st.state == EXTUP_AVAILABLE) {
            const bool skipped_now = g_config.skip_update_tag[0] && strcmp(g_config.skip_update_tag, st.tag) == 0;
            if (s_up.manual_check || (!skipped_now && strcmp(s_up.prompted_tag, st.tag) != 0)) {
                str_copy(s_up.prompted_tag, sizeof(s_up.prompted_tag), st.tag);
                request_open(s_up.manual_check);
            }
        } else if (st.state == EXTUP_READY) {
            if (s_up.download_started || prev == EXTUP_DOWNLOADING) request_open(false);
        } else if (st.state == EXTUP_ERROR) {
            if (!s_up.was_cancelled && s_up.download_started) request_open(false);
        }
    }

    bool focus_now = false;
    if (s_up.open_request) {
        s_up.open_request = false;
        s_up.open = true;
        focus_now = s_up.focus_on_open;
        s_up.focus_on_open = false;
    }
    if (!s_up.open) return;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.28f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.0f));
    if (focus_now) ImGui::SetNextWindowFocus();
    ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking;
    if (!focus_now) flags |= ImGuiWindowFlags_NoFocusOnAppearing;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(20.0f), ui_px(16.0f)));
    const bool shown = ImGui::Begin(WINDOW_ID, nullptr, flags);
    ImGui::PopStyleVar();
    if (shown) {
        const f32 fs = ImGui::GetFontSize();
        const f32 width = fminf(floorf(fs * 30.0f), fmaxf(ui_px(240.0f), vp->WorkSize.x - ui_px(48.0f)));
        bool close = ui_dialog_header(modal_title(st.state), width);

        ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, ui_px(8.0f));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        switch (st.state) {
            case EXTUP_AVAILABLE: draw_available(st, width, fs, &close); break;
            case EXTUP_DOWNLOADING: draw_downloading(st, width, fs, &close); break;
            case EXTUP_READY: draw_ready(st, width, fs, &close); break;
            default: draw_other(st, width, fs, &close); break;
        }
        ImGui::PopTextWrapPos();
        ImGui::PopStyleVar();

        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            close = true;
        }
        if (close) {
            s_up.open = false;
            s_up.manual_check = false;
        }
    }
    ImGui::End();
}

}  // namespace sane
