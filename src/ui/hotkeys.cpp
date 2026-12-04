// App hotkey table + command dispatch (DESIGN.md §8).
#include "ui/hotkeys.h"
#include "ui/host.h"
#include "ui/newtab_ui.h"
#include "ui/settings_ui.h"
#include "ui/tabs.h"
#include "ui/term_view.h"
#include "core/str.h"
#include "term/input.h"
#include <windows.h>
#include <stdio.h>

namespace sane {

constexpr u8 C = KMOD_CTRL, S = KMOD_SHIFT;

static const Hotkey HOTKEYS[] = {
    { 'T', C | S, ACMD_NEW_TAB },
    { 'N', C | S, ACMD_NEW_TAB_DIALOG },
    { 'W', C | S, ACMD_CLOSE_TAB },
    { 'D', C | S, ACMD_DUPLICATE_TAB },
    { VK_TAB, C, ACMD_NEXT_TAB },
    { VK_TAB, C | S, ACMD_PREV_TAB },
    // Ctrl+1..9: the tab labeled [1]..[9] (takes these from the shell: Ctrl+2 = NUL is still Ctrl+Space).
    { '1', C, ACMD_GOTO_TAB, 0 }, { '2', C, ACMD_GOTO_TAB, 1 }, { '3', C, ACMD_GOTO_TAB, 2 },
    { '4', C, ACMD_GOTO_TAB, 3 }, { '5', C, ACMD_GOTO_TAB, 4 }, { '6', C, ACMD_GOTO_TAB, 5 },
    { '7', C, ACMD_GOTO_TAB, 6 }, { '8', C, ACMD_GOTO_TAB, 7 }, { '9', C, ACMD_GOTO_TAB, 8 },
    { 'C', C, ACMD_COPY_IF_SELECTION },
    { 'C', C | S, ACMD_COPY },
    { VK_INSERT, C, ACMD_COPY },
    { 'V', C, ACMD_PASTE },
    { 'V', C | S, ACMD_PASTE },
    { VK_INSERT, S, ACMD_PASTE },
    { 'A', C | S, ACMD_SELECT_ALL },
    { VK_PRIOR, S, ACMD_SCROLL_PAGE_UP },
    { VK_NEXT, S, ACMD_SCROLL_PAGE_DOWN },
    { VK_UP, C | S, ACMD_SCROLL_LINE_UP },
    { VK_DOWN, C | S, ACMD_SCROLL_LINE_DOWN },
    { VK_HOME, C | S, ACMD_SCROLL_TOP },
    { VK_END, C | S, ACMD_SCROLL_BOTTOM },
    { VK_OEM_PLUS, C, ACMD_FONT_BIGGER },
    { VK_OEM_PLUS, C | S, ACMD_FONT_BIGGER },     // Ctrl++ on layouts where + is shifted =
    { VK_ADD, C, ACMD_FONT_BIGGER },
    { VK_OEM_MINUS, C, ACMD_FONT_SMALLER },
    { VK_SUBTRACT, C, ACMD_FONT_SMALLER },
    { '0', C, ACMD_FONT_RESET },
    { VK_NUMPAD0, C, ACMD_FONT_RESET },
    { VK_OEM_COMMA, C, ACMD_SETTINGS },
};

void app_zoom(i32 steps) {
    f32 size = g_config.font_size;
    if (steps == 0) {
        static Config defaults;     // big struct: not on the stack
        config_defaults(&defaults);
        size = defaults.font_size;
    } else {
        size = (f32)(i32)(size + 0.5f) + (f32)steps;
    }
    if (size < 6.0f) size = 6.0f;
    if (size > 72.0f) size = 72.0f;
    if (size == g_config.font_size) return;
    g_config.font_size = size;
    app_config_changed();
}

// Commands that start an elevated session or write into an admin tab need trusted input (app.h).
static bool refused(bool admin) {
    if (!admin || app_last_input_trusted()) return false;
    app_note_untrusted_input();
    return true;
}

bool hotkeys_run(u8 cmd, u8 arg) {
    Tab* t = tabs_active();
    switch (cmd) {
        case ACMD_NEW_TAB:
            if (!refused(g_config.default_admin)) tabs_open_default();
            return true;
        case ACMD_NEW_TAB_DIALOG: newtab_dialog_open(); return true;
        case ACMD_SETTINGS: settings_ui_open(SETTINGS_GENERAL); return true;
        case ACMD_FONT_BIGGER: app_zoom(1); return true;
        case ACMD_FONT_SMALLER: app_zoom(-1); return true;
        case ACMD_FONT_RESET: app_zoom(0); return true;
        default: break;
    }
    if (!t) return false;
    const u32 n = tabs_count();
    const i32 idx = tabs_index_of(t);
    switch (cmd) {
        case ACMD_CLOSE_TAB: tabs_close(t); return true;
        case ACMD_DUPLICATE_TAB:
            if (!refused(t->admin)) tabs_duplicate(t);
            return true;
        case ACMD_NEXT_TAB: tabs_activate(tabs_at((u32)(idx + 1) % n)); return true;
        case ACMD_PREV_TAB: tabs_activate(tabs_at((u32)(idx + (i32)n - 1) % n)); return true;
        case ACMD_GOTO_TAB:
            if (arg < n) tabs_activate(tabs_at(arg));
            return true;
        case ACMD_COPY_IF_SELECTION:
            if (!term_view_has_selection(t)) return false;
            term_view_copy(t);
            return true;
        case ACMD_COPY:
            if (term_view_has_selection(t)) term_view_copy(t);
            return true;
        case ACMD_PASTE:
            if (tab_is_live(t) && !refused(t->admin)) term_view_paste(t);
            return true;
        case ACMD_SELECT_ALL: term_view_select_all(t); return true;
        case ACMD_SCROLL_PAGE_UP: term_view_scroll_page(t, 1); return true;
        case ACMD_SCROLL_PAGE_DOWN: term_view_scroll_page(t, -1); return true;
        case ACMD_SCROLL_LINE_UP: term_view_scroll(t, 1); return true;
        case ACMD_SCROLL_LINE_DOWN: term_view_scroll(t, -1); return true;
        case ACMD_SCROLL_TOP: term_view_scroll_edge(t, true); return true;
        case ACMD_SCROLL_BOTTOM: term_view_scroll_edge(t, false); return true;
        default: return false;
    }
}

bool hotkeys_handle(u32 vk, u8 mods) {
    for (const Hotkey& h : HOTKEYS)
        if (h.vk == vk && h.mods == mods) return hotkeys_run(h.cmd, h.arg);
    return false;
}

static const char* key_name(u32 vk, char* buf, u32 cap) {
    switch (vk) {
        case VK_TAB: return "Tab";
        case VK_PRIOR: return "PgUp";
        case VK_NEXT: return "PgDn";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
        case VK_INSERT: return "Insert";
        case VK_OEM_PLUS: return "=";
        case VK_OEM_MINUS: return "-";
        case VK_OEM_COMMA: return ",";
        case VK_ADD: return "Num +";
        case VK_SUBTRACT: return "Num -";
        case VK_NUMPAD0: return "Num 0";
    }
    snprintf(buf, cap, "%c", (char)vk);
    return buf;
}

const char* hotkey_name(u8 cmd, char* buf, u32 cap) {
    if (!cap) return buf;
    buf[0] = 0;
    for (const Hotkey& h : HOTKEYS) {
        if (h.cmd != cmd) continue;
        char key[8];
        snprintf(buf, cap, "%s%s%s%s", (h.mods & KMOD_CTRL) ? "Ctrl+" : "", (h.mods & KMOD_SHIFT) ? "Shift+" : "",
                 (h.mods & KMOD_ALT) ? "Alt+" : "", key_name(h.vk, key, sizeof(key)));
        break;
    }
    return buf;
}

}  // namespace sane
