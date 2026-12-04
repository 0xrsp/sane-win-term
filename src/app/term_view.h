#pragma once
// Draws a tab's Term into the current ImGui window and handles its mouse, scrollback and clipboard (DESIGN.md §8).
// Owner: agent E (view + input). UI thread only.
#include "core/types.h"
#include "term/term.h"

struct Tab;

struct TermView {
    u64 scroll;                 // lines scrolled back from the bottom (0 = follow output)
    bool has_sel, selecting, sel_block;
    TermPos sel_a, sel_b;       // anchor / end (absolute lines)
    u32 click_count;            // 1 / 2 / 3 (char / word / line selection)
    f64 last_click;
    f64 blink_start;            // cursor blink phase (reset on input)
    u32 cols, rows;             // size last applied to the term + pty
    bool focused;               // last focus state reported (focus events)
};

void term_view_init(TermView* v);

// Fills the remaining content region of the current ImGui window with the terminal of `tab`. Resizes term + pty
// when the region's cell grid changed. `focused` = the keyboard goes to this terminal (cursor drawn solid / blinking,
// else hollow). Mouse: selection, wheel scrollback (or mouse reports), right-click copy / paste.
void term_view_draw(Tab* tab, bool focused);

// Keyboard, routed by main_gui after the app hotkeys. term_view_key: WM_KEYDOWN / WM_SYSKEYDOWN, true when the key
// was sent (the caller then drops the WM_CHAR TranslateMessage would make). term_view_char: WM_CHAR / WM_SYSCHAR.
bool term_view_key(Tab* tab, u32 vk, u8 mods);
void term_view_char(Tab* tab, u32 cp, u8 mods);

bool term_view_has_selection(const Tab* tab);
void term_view_copy(Tab* tab);          // selection → clipboard (CF_UNICODETEXT), then clears the selection
void term_view_paste(Tab* tab);         // clipboard → pty (input_paste)
void term_view_select_all(Tab* tab);
void term_view_scroll(Tab* tab, i32 lines);     // > 0 = back in history
void term_view_scroll_page(Tab* tab, i32 pages);
void term_view_scroll_edge(Tab* tab, bool top);

// Grid size (cells) the terminal area had at its last draw; 120 × 30 before the first one. New tabs start with it.
void term_view_last_grid(u32* cols, u32* rows);
