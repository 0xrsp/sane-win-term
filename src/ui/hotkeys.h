#pragma once
// App hotkeys (DESIGN.md §8): one static table maps virtual key + modifiers to commands. host_input routes every
// WM_KEYDOWN / WM_SYSKEYDOWN with terminal focus here first, then to the terminal. Owner: agent D (app shell).
#include "core/types.h"

namespace sane {

enum AppCmd : u8 {
    ACMD_NEW_TAB, ACMD_NEW_TAB_DIALOG, ACMD_CLOSE_TAB, ACMD_DUPLICATE_TAB, ACMD_NEXT_TAB, ACMD_PREV_TAB, ACMD_GOTO_TAB,
    ACMD_COPY_IF_SELECTION,     // Ctrl+C: copy when there is a selection, else the key goes to the shell (^C)
    ACMD_COPY, ACMD_PASTE, ACMD_SELECT_ALL,
    ACMD_SCROLL_PAGE_UP, ACMD_SCROLL_PAGE_DOWN, ACMD_SCROLL_LINE_UP, ACMD_SCROLL_LINE_DOWN, ACMD_SCROLL_TOP,
    ACMD_SCROLL_BOTTOM,
    ACMD_FONT_BIGGER, ACMD_FONT_SMALLER, ACMD_FONT_RESET, ACMD_SETTINGS,
    ACMD_COUNT
};

struct Hotkey {
    u16 vk;         // Win32 virtual key
    u8 mods;        // KeyMods (term/input.h), exact match
    u8 cmd;         // AppCmd
    u8 arg;         // ACMD_GOTO_TAB: tab index
};

// Runs the hotkey bound to vk + mods. False when there is none (or it declined, e.g. Ctrl+C without a selection):
// the key then goes to the terminal.
bool hotkeys_handle(u32 vk, u8 mods);
// Runs a command directly (menus). Returns false when it didn't apply.
bool hotkeys_run(u8 cmd, u8 arg);
// "Ctrl+Shift+T" for the first key bound to cmd (empty when none).
const char* hotkey_name(u8 cmd, char* buf, u32 cap);
// Font size step (Ctrl+wheel, Ctrl+= / Ctrl+-): ±1 point, clamped to the config range; 0 = reset.
void app_zoom(i32 steps);

}  // namespace sane
