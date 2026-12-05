#pragma once
// Draws a tab's Term into the current ImGui window and handles its mouse, scrollback and clipboard (DESIGN.md §8).
// Owner: agent E (view + input). UI thread only.
#include "core/types.h"
#include "term/term.h"

namespace sane {

struct Tab;
struct Pty;

struct TermView {
    u64 scroll;                 // lines scrolled back from the bottom (0 = follow output)
    bool has_sel, selecting, sel_block;
    TermPos sel_a, sel_b;       // anchor / end (absolute lines)
    u32 click_count;            // 1 / 2 / 3 (char / word / line selection)
    f64 last_click;
    f64 blink_start;            // cursor blink phase (reset on input)
    u32 cols, rows;             // size last applied to the term + pty
    bool focused;               // last focus state reported (focus events)

    // Scroll position kept on the same absolute top line while output arrives (values from the last draw).
    u64 anchor_abs;             // absolute line at the top of the view
    u64 bottom_top_abs;         // absolute line at the top when following the output (scroll == 0)
    u64 max_scroll;             // scrollback lines available
    f32 wheel_acc;              // fractional wheel lines / notches not applied yet
    // Mouse selection / reporting state.
    TermPos word_a, word_b;     // unit (word / line) under the double / triple click; dragging extends by units
    TermPos drag_pos;           // last cell the selection was updated for
    f64 autoscroll_at;          // next auto-scroll step while drag-selecting outside the grid
    u8 mouse_down;              // buttons reported as pressed to the app (bit per button, mouse mode)
    i32 mouse_col, mouse_row;   // last cell reported (motion dedupe)
    f32 sb_grab;                // scrollbar drag: grab offset inside the thumb
    bool alt_screen;            // alternate screen shown at the last draw (selection dropped on switch)
    f64 flash_until;            // visual bell
    bool link_hover;            // Ctrl + mouse over a URL: link_a..link_b (absolute) underlined, a click opens it
    TermPos link_a, link_b;
    Pty* pty_sized;             // the pty that last got the grid size (a restarted tab gets a new one)
};

void term_view_init(TermView* v);

// Fills the remaining content region of the current ImGui window with the terminal of `tab`. Resizes term + pty
// when the region's cell grid changed. `focused` = the keyboard goes to this terminal (cursor drawn solid / blinking,
// else hollow). Mouse: selection, wheel scrollback (or mouse reports), right-click copy / paste, Ctrl+click on a URL
// opens it.
void term_view_draw(Tab* tab, bool focused);

// Keyboard, routed by host_input after the app hotkeys. term_view_key: WM_KEYDOWN / WM_SYSKEYDOWN, true when the key
// was sent (the caller then drops the WM_CHAR TranslateMessage would make). term_view_char: WM_CHAR / WM_SYSCHAR.
// Keys, chars, pastes and mouse reports for an admin tab are dropped unless app_last_input_trusted().
bool term_view_key(Tab* tab, u32 vk, u8 mods);
void term_view_char(Tab* tab, u32 cp, u8 mods);

bool term_view_has_selection(const Tab* tab);
void term_view_copy(Tab* tab);          // selection → clipboard (CF_UNICODETEXT), then clears the selection
// Clipboard → pty (input_paste). Over 1 MB: refused with a notice. One line + a line break: the break is dropped.
// More than one line or over 5 KB with g_config.warn_paste: a confirmation (drawn by term_view_draw) shows it first.
void term_view_paste(Tab* tab);
void term_view_select_all(Tab* tab);
void term_view_scroll(Tab* tab, i32 lines);     // > 0 = back in history
void term_view_scroll_page(Tab* tab, i32 pages);
void term_view_scroll_edge(Tab* tab, bool top);

// Grid size (cells) the terminal area had at its last draw; 120 × 30 before the first one. New tabs start with it.
void term_view_last_grid(u32* cols, u32* rows);

}  // namespace sane
