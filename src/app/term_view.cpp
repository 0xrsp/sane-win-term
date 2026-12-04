// STUB (Phase 0) — agent E replaces this.
#include "app/term_view.h"
#include "app/tabs.h"
#include "imgui.h"
#include <string.h>

void term_view_init(TermView* v) { memset(v, 0, sizeof(*v)); }
void term_view_draw(Tab*, bool) { ImGui::TextUnformatted("(terminal view not implemented)"); }
bool term_view_key(Tab*, u32, u8) { return false; }
void term_view_char(Tab*, u32, u8) {}
bool term_view_has_selection(const Tab*) { return false; }
void term_view_copy(Tab*) {}
void term_view_paste(Tab*) {}
void term_view_select_all(Tab*) {}
void term_view_scroll(Tab*, i32) {}
void term_view_scroll_page(Tab*, i32) {}
void term_view_scroll_edge(Tab*, bool) {}
void term_view_last_grid(u32* cols, u32* rows) {
    *cols = 120;
    *rows = 30;
}
