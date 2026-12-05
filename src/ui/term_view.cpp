// Terminal view: draws a Tab's Term with the ImGui draw list (per-cell glyph placement on a pixel-snapped grid),
// mouse selection / reporting, scrollback, clipboard, resize → term + pty (DESIGN.md §8).
#include "ui/term_view.h"
#include "ui/host.h"
#include "ui/box_glyphs.h"
#include "ui/schemes.h"
#include "ui/tabs.h"
#include "ui/theme.h"
#include "ui/ui_draw.h"
#include "core/str.h"
#include "core/timer.h"
#include "imgui.h"
#include "term/input.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <shellapi.h>

namespace sane {

namespace {

constexpr f64 kBlinkPhase = 0.53;           // seconds on / off
constexpr f64 kBlinkIdleStop = 30.0;        // stop blinking (solid cursor) this long after the last input
constexpr const char* kWordChars = "_-./\\:~@";
constexpr u32 kPasteMax = 1 * MiB;          // larger clipboard text is refused (GUI-8)
constexpr u32 kPasteWarnBytes = 5 * 1024;   // pastes above this (or of more than one line) ask first (GUI-2)
constexpr u32 kPreviewLines = 20;           // paste confirmation: lines shown
constexpr u32 kPreviewCols = 200;           // ... and characters per line
constexpr u32 kGlyphLoadsPerFrame = 256;    // new glyphs rasterized per frame; the rest come next frame (TERM-6)

// What the draw needs from the Term, copied under the shared lock so drawing runs unlocked.
struct Snapshot {
    u32 cols, rows;
    u32 modes;
    u8 cursor_shape;
    u32 cursor_x, cursor_y;
    u64 top_abs;                // absolute line of row 0
    Vec<Cell> cells;            // rows × cols
};

struct Metrics {
    f32 font_px;                // font size in pixels
    f32 cell_w, cell_h;         // whole pixels
    f32 y_off;                  // glyph line top inside the cell
    f32 ascent;
    f32 dpi;
    ImFontBaked* baked;
};

}  // namespace

static Snapshot s_snap;
static u32 s_grid_cols = 120, s_grid_rows = 30;

// ---- helpers ---------------------------------------------------------------------------------------------

static ImU32 col32(u32 rgb, u32 alpha = 255) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, alpha);
}

static u32 mix_rgb(u32 a, u32 b, f32 t) {      // a → b by t
    u32 out = 0;
    for (u32 sh = 0; sh <= 16; sh += 8) {
        const f32 x = (f32)((a >> sh) & 0xFF), y = (f32)((b >> sh) & 0xFF);
        out |= (u32)(x + (y - x) * t + 0.5f) << sh;
    }
    return out;
}

static bool pos_less(TermPos a, TermPos b) { return a.line < b.line || (a.line == b.line && a.col < b.col); }

static bool can_input(const Tab* tab) { return tab && tab->pty && tab->state.load() == TAB_RUNNING; }

// Admin tabs take keys, pastes and mouse reports only from real input: another process posting or injecting
// messages into this (medium-integrity) window must not type into an elevated shell (GUI-1).
static bool input_trusted(const Tab* tab) { return !tab->admin || app_last_input_trusted(); }

static void send(Tab* tab, const void* data, u32 len) {
    if (len && can_input(tab)) pty_write(tab->pty, data, len);
}

static u8 current_mods() {
    const ImGuiIO& io = ImGui::GetIO();
    return (u8)((io.KeyShift ? KMOD_SHIFT : 0) | (io.KeyAlt ? KMOD_ALT : 0) | (io.KeyCtrl ? KMOD_CTRL : 0));
}

// Typing / pasting: back to the bottom, cursor visible, selection gone.
static void after_input(TermView* v) {
    v->scroll = 0;
    v->blink_start = timer_now();
    v->has_sel = v->selecting = false;
}

static void set_scroll(TermView* v, i64 scroll) {
    if (scroll < 0) scroll = 0;
    if ((u64)scroll > v->max_scroll) scroll = (i64)v->max_scroll;
    v->scroll = (u64)scroll;
    v->anchor_abs = v->bottom_top_abs - v->scroll;
}

// ---- clipboard -------------------------------------------------------------------------------------------

static bool open_clipboard() {
    for (u32 i = 0; i < 5; ++i) {
        if (OpenClipboard((HWND)app_hwnd())) return true;
        Sleep(5);
    }
    return false;
}

static void clipboard_set(const char* s, u32 len) {
    if (!len || len > 0x7FFFFFFF) return;
    const int wn = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, nullptr, 0);
    if (wn <= 0) return;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, ((size_t)wn + 1) * sizeof(wchar_t));
    if (!h) return;
    wchar_t* w = (wchar_t*)GlobalLock(h);
    if (!w) {
        GlobalFree(h);
        return;
    }
    MultiByteToWideChar(CP_UTF8, 0, s, (int)len, w, wn);
    w[wn] = 0;
    GlobalUnlock(h);
    if (!open_clipboard()) {
        GlobalFree(h);
        return;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    CloseClipboard();
}

// Clipboard text as UTF-8 (malloc'd, caller frees); null when empty / unavailable, or when it is longer than
// kPasteMax bytes (*too_large set; nothing that big is allocated).
static char* clipboard_get(u32* out_len, bool* too_large) {
    *out_len = 0;
    *too_large = false;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !open_clipboard()) return nullptr;
    char* s = nullptr;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* w = (const wchar_t*)GlobalLock(h)) {
            // Every UTF-16 unit is at least one UTF-8 byte: more than kPasteMax units is too large unconverted.
            size_t units = GlobalSize(h) / sizeof(wchar_t);
            if (units > (size_t)kPasteMax + 1) units = (size_t)kPasteMax + 1;
            const size_t wl = wcsnlen(w, units);
            const int n = wl && wl <= kPasteMax ? WideCharToMultiByte(CP_UTF8, 0, w, (int)wl, nullptr, 0, nullptr, nullptr) : 0;
            if (wl > kPasteMax || (u32)n > kPasteMax) {
                *too_large = true;
            } else if (n > 0 && (s = (char*)malloc((size_t)n + 1)) != nullptr) {
                WideCharToMultiByte(CP_UTF8, 0, w, (int)wl, s, n, nullptr, nullptr);
                s[n] = 0;
                *out_len = (u32)n;
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return s;
}

static void copy_selection(Tab* tab, bool clear) {
    TermView* v = &tab->view;
    if (!v->has_sel) return;
    char stack[8192];
    char* buf = stack;
    AcquireSRWLockShared(&tab->lock);
    u32 len = term_text(&tab->term, v->sel_a, v->sel_b, v->sel_block, stack, sizeof(stack));
    if (len >= sizeof(stack)) {
        buf = (char*)malloc((size_t)len + 1);
        if (buf) len = term_text(&tab->term, v->sel_a, v->sel_b, v->sel_block, buf, len + 1);
    }
    ReleaseSRWLockShared(&tab->lock);
    if (buf) {
        clipboard_set(buf, (u32)strnlen(buf, (size_t)len + 1));
        if (buf != stack) free(buf);
    }
    if (clear) v->has_sel = v->selecting = false;
}

// ---- public: keyboard / clipboard / scrolling ------------------------------------------------------------

void term_view_init(TermView* v) {
    memset(v, 0, sizeof(*v));
    v->blink_start = timer_now();
    v->mouse_col = v->mouse_row = -1;
}

bool term_view_key(Tab* tab, u32 vk, u8 mods) {
    if (!can_input(tab)) return false;
    if (!input_trusted(tab)) return true;       // consumed: no WM_CHAR follows either
    char buf[64];
    AcquireSRWLockShared(&tab->lock);
    const u32 n = input_key(&tab->term, vk, mods, buf, sizeof(buf));
    ReleaseSRWLockShared(&tab->lock);
    if (!n) return false;
    pty_write(tab->pty, buf, n);
    after_input(&tab->view);
    return true;
}

void term_view_char(Tab* tab, u32 cp, u8 mods) {
    if (!can_input(tab) || !input_trusted(tab)) return;
    char buf[16];
    const u32 n = input_char(cp, mods, buf, sizeof(buf));
    if (!n) return;
    pty_write(tab->pty, buf, n);
    after_input(&tab->view);
}

bool term_view_has_selection(const Tab* tab) { return tab && tab->view.has_sel; }

void term_view_copy(Tab* tab) {
    if (tab) copy_selection(tab, true);
}

// ---- paste: size cap, confirmation (GUI-2 / GUI-8) -------------------------------------------------------

namespace {
struct PasteDialog {
    bool open_request;
    u32 tab_id;
    char* text;             // malloc'd UTF-8 to paste; null = no dialog
    u32 len, lines;
    bool dont_ask;
    char* preview;          // malloc'd: the first kPreviewLines lines, control characters as visible symbols
    u32 preview_lines;
};
}  // namespace
static PasteDialog s_paste;
static const char* const kPasteDialogId = "##paste_confirm";

// Length of the line break at s[i] (CRLF = 2, CR / LF = 1), 0 when there is none.
static u32 newline_at(const char* s, u32 len, u32 i) {
    if (s[i] == '\n') return 1;
    if (s[i] == '\r') return i + 1 < len && s[i + 1] == '\n' ? 2 : 1;
    return 0;
}

// Lines in the text, not counting one trailing line break; *trail = that break's length (0 when none).
static u32 count_lines(const char* s, u32 len, u32* trail) {
    *trail = 0;
    if (len && s[len - 1] == '\n') *trail = len >= 2 && s[len - 2] == '\r' ? 2 : 1;
    else if (len && s[len - 1] == '\r') *trail = 1;
    const u32 body = len - *trail;
    u32 lines = 1;
    for (u32 i = 0; i < body;) {
        const u32 nl = newline_at(s, body, i);
        lines += nl != 0;
        i += nl ? nl : 1;
    }
    return lines;
}

// The first kPreviewLines lines (each cut at kPreviewCols characters with "…"), C0 / DEL in caret notation (^[ for
// ESC, ^I for TAB, ^? for DEL), C1 as U+FFFD. malloc'd; *lines = lines in it.
static char* build_preview(const char* s, u32 len, u32* lines) {
    const size_t cap = (size_t)kPreviewLines * (kPreviewCols * 4 + 8) + 8;
    char* p = (char*)malloc(cap);
    *lines = 0;
    if (!p) return nullptr;
    size_t n = 0;
    auto put = [&](const char* b, u32 k) {
        if (n + k < cap) {
            memcpy(p + n, b, k);
            n += k;
        }
    };
    u32 line = 0, col = 0;
    for (u32 i = 0; i < len;) {
        if (const u32 nl = newline_at(s, len, i)) {
            i += nl;
            if (i < len && ++line == kPreviewLines) break;
            if (i < len) put("\n", 1);
            col = 0;
            continue;
        }
        const u8 c = (u8)s[i];
        u32 k = c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (k > len - i) k = len - i;
        if (col < kPreviewCols) {
            const char caret[2] = { '^', (char)(c == 0x7F ? '?' : c + 0x40) };
            if (c < 0x20 || c == 0x7F) put(caret, 2);
            else if (c == 0xC2 && k == 2 && (u8)s[i + 1] <= 0x9F) put("\xEF\xBF\xBD", 3);
            else put(s + i, k);
        } else if (col == kPreviewCols) {
            put("\xE2\x80\xA6", 3);
        }
        ++col;
        i += k;
    }
    p[n] = 0;
    *lines = line < kPreviewLines ? line + 1 : kPreviewLines;
    return p;
}

static void paste_dialog_free() {
    free(s_paste.text);
    free(s_paste.preview);
    s_paste = PasteDialog{};
}

// Text → input_paste → pty. Only called with text <= kPasteMax.
static void paste_send(Tab* tab, const char* text, u32 len) {
    if (!can_input(tab) || !input_trusted(tab) || !len) return;
    const u32 cap = len + 32;       // the filter never grows the text; bracketing adds 12 bytes
    char* out = (char*)malloc(cap);
    if (!out) return;
    AcquireSRWLockShared(&tab->lock);
    const u32 n = input_paste(&tab->term, text, len, out, cap);
    ReleaseSRWLockShared(&tab->lock);
    if (n && n < cap && !pty_write(tab->pty, out, n)) tabbar_notify("Not pasted: the shell isn't reading its input.");
    free(out);
    after_input(&tab->view);
}

void term_view_paste(Tab* tab) {
    if (!can_input(tab) || !input_trusted(tab)) return;
    u32 len = 0;
    bool too_large = false;
    char* text = clipboard_get(&len, &too_large);
    if (too_large) {
        tabbar_notify("Not pasted: the clipboard text is larger than 1 MB.");
        return;
    }
    if (!text) return;
    u32 trail = 0;
    const u32 lines = count_lines(text, len, &trail);
    if (lines == 1 && trail && trail < len) len -= trail;      // one copied line: don't press Enter for the user
    if (g_config.warn_paste && (lines > 1 || len > kPasteWarnBytes)) {
        paste_dialog_free();
        s_paste.open_request = true;
        s_paste.tab_id = tab->id;
        s_paste.text = text;
        s_paste.len = len;
        s_paste.lines = lines;
        s_paste.preview = build_preview(text, len, &s_paste.preview_lines);
        app_wake();
        return;
    }
    paste_send(tab, text, len);
    free(text);
}

static void format_size(u32 bytes, char* out, u32 cap) {
    if (bytes < 1024) snprintf(out, cap, "%u bytes", bytes);
    else if (bytes < MiB) snprintf(out, cap, "%.1f KB", bytes / 1024.0);
    else snprintf(out, cap, "%.1f MB", bytes / (1024.0 * 1024.0));
}

// The confirmation, a modal in the style of the New tab dialog. Enter = Paste, Esc = Cancel.
static void paste_dialog_draw() {
    if (s_paste.open_request) {
        s_paste.open_request = false;
        ImGui::OpenPopup(kPasteDialogId);
    }
    if (!s_paste.text) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.25f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_px(20.0f), ui_px(16.0f)));
    const bool shown = ImGui::BeginPopupModal(kPasteDialogId, nullptr,
                                              ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    ImGui::PopStyleVar();
    if (!shown) {
        paste_dialog_free();
        return;
    }
    Tab* tab = tabs_find(s_paste.tab_id);
    const f32 fs = ImGui::GetFontSize();
    const f32 width = floorf(fs * 34.0f);
    char title[64], size[32], info[96];
    if (s_paste.lines > 1) snprintf(title, sizeof(title), "Paste %u lines?", s_paste.lines);
    else snprintf(title, sizeof(title), "Paste large text?");
    bool cancel = ui_dialog_header(title, width);
    bool paste = false;

    format_size(s_paste.len, size, sizeof(size));
    snprintf(info, sizeof(info), "%u line%s \xC2\xB7 %s", s_paste.lines, s_paste.lines == 1 ? "" : "s", size);
    ImGui::TextColored(g_pal.text_dim, "%s", info);
    if (tab && tab->admin) {
        ImGui::SameLine();
        ImGui::TextColored(g_pal.error, "\xC2\xB7 Administrator tab");
    }
    if (s_paste.lines > 1) ImGui::TextColored(g_pal.text_dim, "The shell may run each line as soon as it arrives.");
    ImGui::Dummy(ImVec2(0.0f, ui_px(4.0f)));

    // Preview: monospace, scrollable, at most 12 lines tall.
    ImGui::PushFont(g_fonts.mono, ui_font_size(13.0f));
    const f32 lh = ImGui::GetTextLineHeight();
    const u32 rows = s_paste.preview_lines < 12 ? (s_paste.preview_lines ? s_paste.preview_lines : 1) : 12;
    const f32 pad = ui_px(8.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.field);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::BeginChild("##paste_preview", ImVec2(width, floorf(rows * lh + 2.0f * pad + ui_px(2.0f))),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_HorizontalScrollbar);
    if (s_paste.preview) ImGui::TextUnformatted(s_paste.preview);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    if (s_paste.lines > s_paste.preview_lines)
        ImGui::TextColored(g_pal.text_dim, "\xE2\x80\xA6 and %u more lines", s_paste.lines - s_paste.preview_lines);

    ImGui::Dummy(ImVec2(0.0f, ui_px(4.0f)));
    ui_checkbox("Don't ask again", &s_paste.dont_ask);
    theme_help("Paste multi-line and large text without asking. Settings \xE2\x80\xBA General turns it back on.");

    // Footer: Cancel / Paste, right-aligned.
    ImGui::Dummy(ImVec2(0.0f, ui_px(8.0f)));
    const ImVec2 bsize(floorf(fs * 6.5f), 0.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + width - bsize.x * 2.0f - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::Button("Cancel", bsize)) cancel = true;
    ImGui::SameLine();
    if (ui_button_primary("Paste", bsize)) paste = true;
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) paste = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) cancel = true;
    }
    if (!tab || !can_input(tab)) cancel = true;     // the tab closed or its shell exited meanwhile
    bool close = false;
    if (paste && !cancel) {
        if (s_paste.dont_ask && g_config.warn_paste) {
            g_config.warn_paste = false;
            app_config_changed();
        }
        paste_send(tab, s_paste.text, s_paste.len);
        close = true;
    } else if (cancel) {
        close = true;
    }
    if (close) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    if (close) paste_dialog_free();
}

void term_view_select_all(Tab* tab) {
    if (!tab) return;
    TermView* v = &tab->view;
    AcquireSRWLockShared(&tab->lock);
    const u32 count = term_line_count(&tab->term), cols = tab->term.cols;
    const u64 first = term_first_abs(&tab->term);
    ReleaseSRWLockShared(&tab->lock);
    if (!count || !cols) return;
    v->sel_a = { first, 0 };
    v->sel_b = { first + count - 1, cols - 1 };
    v->sel_block = false;
    v->selecting = false;
    v->has_sel = true;
}

void term_view_scroll(Tab* tab, i32 lines) {
    if (tab) set_scroll(&tab->view, (i64)tab->view.scroll + lines);
}

void term_view_scroll_page(Tab* tab, i32 pages) {
    if (!tab) return;
    const i32 page = tab->view.rows > 1 ? (i32)tab->view.rows - 1 : 1;
    term_view_scroll(tab, pages * page);
}

void term_view_scroll_edge(Tab* tab, bool top) {
    if (tab) set_scroll(&tab->view, top ? (i64)tab->view.max_scroll : 0);
}

void term_view_last_grid(u32* cols, u32* rows) {
    *cols = s_grid_cols;
    *rows = s_grid_rows;
}

// ---- glyphs ----------------------------------------------------------------------------------------------

// One glyph centered in a `span`-wide cell box at (x, y) (top of the cell). Fallback glyphs wider than the box
// are scaled down so they never spill into the neighbours; the grid never moves.
static u32 s_glyph_loads_left;      // reset every frame (kGlyphLoadsPerFrame)

// The glyph is in the baked font already (or known missing): IndexLookup holds 0xFFFF
// (IM_FONTGLYPH_INDEX_UNUSED, imgui_draw.cpp) only for code points not tried yet.
static bool glyph_cached(const ImFontBaked* b, u32 cp) {
    return cp < (u32)b->IndexLookup.Size && b->IndexLookup.Data[cp] != 0xFFFF;
}

static void draw_glyph(ImDrawList* dl, const Metrics& m, f32 x, f32 y, f32 span, u32 cp, ImU32 col, bool italic) {
    // Output cycling through thousands of new code points rasterizes a bounded number per frame (TERM-6).
    if (!glyph_cached(m.baked, cp)) {
        if (!s_glyph_loads_left) {
            app_wake();
            return;
        }
        --s_glyph_loads_left;
    }
    const ImFontGlyph* g = m.baked->FindGlyph((ImWchar)cp);
    if (!g || !g->Visible) return;
    if (g->Colored) col |= ~IM_COL32_A_MASK;
    f32 scale = 1.0f, adv = g->AdvanceX;
    if (adv > span + 0.5f && adv > 0.0f) {
        scale = span / adv;
        adv = span;
    }
    const f32 px = floorf(x + (span - adv) * 0.5f + 0.5f);
    const f32 py = floorf(y + m.y_off + m.font_px * (1.0f - scale) * 0.5f);
    const f32 x1 = px + g->X0 * scale, x2 = px + g->X1 * scale;
    const f32 y1 = py + g->Y0 * scale, y2 = py + g->Y1 * scale;
    dl->PrimReserve(6, 4);
    if (!italic) {
        dl->PrimRectUV(ImVec2(x1, y1), ImVec2(x2, y2), ImVec2(g->U0, g->V0), ImVec2(g->U1, g->V1), col);
        return;
    }
    const f32 base = py + m.ascent, k = 0.18f;
    const f32 s1 = (base - y1) * k, s2 = (base - y2) * k;
    dl->PrimQuadUV(ImVec2(x1 + s1, y1), ImVec2(x2 + s1, y1), ImVec2(x2 + s2, y2), ImVec2(x1 + s2, y2), ImVec2(g->U0, g->V0),
                   ImVec2(g->U1, g->V0), ImVec2(g->U1, g->V1), ImVec2(g->U0, g->V1), col);
}

// ---- snapshot / resize -----------------------------------------------------------------------------------

// Copies the visible lines (with the scroll anchor applied) under the shared lock.
static bool take_snapshot(Tab* tab, bool* bell) {
    TermView* v = &tab->view;
    Term* t = &tab->term;
    Snapshot* s = &s_snap;
    bool ok = true;
    AcquireSRWLockShared(&tab->lock);
    s->cols = t->cols;
    s->rows = t->rows;
    s->modes = t->modes;
    s->cursor_shape = t->cursor_shape;
    s->cursor_x = t->cursor.x;
    s->cursor_y = t->cursor.y;
    *bell = t->bell;
    t->bell = false;            // the UI owns clearing it (only the reader sets it, under the exclusive lock)
    const u32 count = term_line_count(t);
    const u64 first = term_first_abs(t);
    if (!s->cols || !s->rows || count < s->rows || (u64)s->cols * s->rows > 0xFFFFFFFFu ||
        !vec_reserve(&s->cells, s->cols * s->rows)) {
        ok = false;
    } else {
        const bool alt = (s->modes & MODE_ALT_SCREEN) != 0;
        if (alt != v->alt_screen) {         // screen switch: positions refer to the other buffer now
            v->alt_screen = alt;
            v->has_sel = v->selecting = false;
            v->scroll = 0;
        }
        v->max_scroll = count - s->rows;
        v->bottom_top_abs = first + v->max_scroll;
        if (v->scroll) {                    // keep the same absolute top line while output arrives
            u64 top = v->anchor_abs < first ? first : v->anchor_abs;
            v->scroll = top < v->bottom_top_abs ? v->bottom_top_abs - top : 0;
            if (v->scroll > v->max_scroll) v->scroll = v->max_scroll;
        }
        v->anchor_abs = v->bottom_top_abs - v->scroll;
        s->top_abs = v->anchor_abs;
        const u32 first_line = (u32)(s->top_abs - first);
        for (u32 y = 0; y < s->rows; ++y)
            memcpy(s->cells.data + (size_t)y * s->cols, term_line(t, first_line + y, nullptr), (size_t)s->cols * sizeof(Cell));
        s->cells.count = s->cols * s->rows;
    }
    ReleaseSRWLockShared(&tab->lock);
    return ok;
}

static void apply_grid(Tab* tab, u32 cols, u32 rows) {
    TermView* v = &tab->view;
    const bool term_differs = tab->term.cols != cols || tab->term.rows != rows;    // only this thread resizes
    if (term_differs) {
        AcquireSRWLockExclusive(&tab->lock);
        term_resize(&tab->term, cols, rows);
        ReleaseSRWLockExclusive(&tab->lock);
    }
    if (term_differs || v->cols != cols || v->rows != rows || v->pty_sized != tab->pty) {
        v->cols = cols;
        v->rows = rows;
        v->pty_sized = tab->pty;
        if (tab->pty) pty_resize(tab->pty, cols, rows);     // after the lock: may block briefly
    }
}

// ---- mouse -----------------------------------------------------------------------------------------------

namespace {
struct Grid {
    ImVec2 origin;              // top-left of cell (0, 0)
    u32 cols, rows;
};
}  // namespace

static void mouse_cell(const Grid& g, const Metrics& m, i32* col, i32* row) {
    const ImVec2 p = ImGui::GetIO().MousePos;
    *col = (i32)floorf((p.x - g.origin.x) / m.cell_w);
    *row = (i32)floorf((p.y - g.origin.y) / m.cell_h);
}

// Absolute position of a view cell, clamped to the stored lines and columns.
static TermPos view_pos(const TermView* v, const Grid& g, i32 col, i32 row) {
    if (col < 0) col = 0;
    if (col >= (i32)g.cols) col = (i32)g.cols - 1;
    i64 line = (i64)v->anchor_abs + row;
    const i64 first = (i64)(v->bottom_top_abs - v->max_scroll), last = (i64)v->bottom_top_abs + (i64)g.rows - 1;
    if (line < first) line = first;
    if (line > last) line = last;
    return { (u64)line, (u32)col };
}

static void select_unit(Tab* tab, TermPos p, u32 clicks, TermPos* a, TermPos* b) {
    AcquireSRWLockShared(&tab->lock);
    if (clicks == 2) term_word_at(&tab->term, p, kWordChars, a, b);
    else term_line_at(&tab->term, p, a, b);
    ReleaseSRWLockShared(&tab->lock);
}

// Drag update: the selection grows from the anchor (char) or the anchor unit (word / line) to the mouse.
static void selection_drag(Tab* tab, TermPos p) {
    TermView* v = &tab->view;
    if (v->click_count <= 1) {
        if (p.line != v->sel_a.line || p.col != v->sel_a.col) v->has_sel = true;
        v->sel_b = p;
        return;
    }
    TermPos a, b;
    select_unit(tab, p, v->click_count, &a, &b);
    if (pos_less(p, v->word_a)) {
        v->sel_a = v->word_b;
        v->sel_b = a;
    } else {
        v->sel_a = v->word_a;
        v->sel_b = b;
    }
    v->has_sel = true;
}

static void report_mouse(Tab* tab, u32 button, bool press, bool motion, i32 col, i32 row, u8 mods) {
    if (!input_trusted(tab)) return;
    char buf[48];
    AcquireSRWLockShared(&tab->lock);
    const u32 n = input_mouse(&tab->term, button, press, motion, (u32)col, (u32)row, mods, buf, sizeof(buf));
    ReleaseSRWLockShared(&tab->lock);
    send(tab, buf, n);
}

static void send_key_n(Tab* tab, u32 vk, u32 times) {
    if (!input_trusted(tab)) return;
    char buf[16];
    AcquireSRWLockShared(&tab->lock);
    const u32 n = input_key(&tab->term, vk, 0, buf, sizeof(buf));
    ReleaseSRWLockShared(&tab->lock);
    for (u32 i = 0; i < times; ++i) send(tab, buf, n);
}

// Wheel notches → lines (3 per notch, fractional deltas accumulate). Returns whole lines, > 0 = up.
static i32 take_wheel_lines(TermView* v, f32 per_notch) {
    v->wheel_acc += ImGui::GetIO().MouseWheel * per_notch;
    const i32 lines = (i32)v->wheel_acc;
    v->wheel_acc -= (f32)lines;
    return lines;
}

static void handle_mouse_report(Tab* tab, const Grid& g, const Metrics& m, bool hovered) {
    TermView* v = &tab->view;
    const u8 mods = current_mods();
    i32 col, row;
    mouse_cell(g, m, &col, &row);
    col = col < 0 ? 0 : (col >= (i32)g.cols ? (i32)g.cols - 1 : col);
    row = row < 0 ? 0 : (row >= (i32)g.rows ? (i32)g.rows - 1 : row);
    for (u32 b = 0; b < 3; ++b) {
        if (hovered && ImGui::IsMouseClicked((ImGuiMouseButton)b)) {
            v->mouse_down |= (u8)(1 << b);
            report_mouse(tab, b, true, false, col, row, mods);
        }
        if ((v->mouse_down & (1 << b)) && !ImGui::IsMouseDown((ImGuiMouseButton)b)) {
            v->mouse_down &= (u8)~(1 << b);
            report_mouse(tab, b, false, false, col, row, mods);
        }
    }
    if (col != v->mouse_col || row != v->mouse_row) {
        v->mouse_col = col;
        v->mouse_row = row;
        u32 held = 3;
        for (u32 b = 0; b < 3; ++b)
            if (v->mouse_down & (1 << b)) {
                held = b;
                break;
            }
        if (held < 3 || hovered) report_mouse(tab, held, held < 3, true, col, row, mods);
    }
    if (hovered && !ImGui::GetIO().KeyCtrl) {
        i32 notches = take_wheel_lines(v, 1.0f);
        for (; notches > 0; --notches) report_mouse(tab, 64, true, false, col, row, mods);
        for (; notches < 0; ++notches) report_mouse(tab, 65, true, false, col, row, mods);
    }
}

static void handle_mouse_select(Tab* tab, const Grid& g, const Metrics& m, bool hovered) {
    TermView* v = &tab->view;
    ImGuiIO& io = ImGui::GetIO();
    i32 col, row;
    mouse_cell(g, m, &col, &row);

    // Wheel: scrollback, or arrow keys on the alternate screen (less / man / vim without mouse mode).
    if (hovered && io.MouseWheel != 0.0f && !io.KeyCtrl) {
        const i32 lines = take_wheel_lines(v, 3.0f);
        if (v->alt_screen) {
            if (lines && can_input(tab)) send_key_n(tab, lines > 0 ? IVK_UP : IVK_DOWN, (u32)abs(lines));
        } else if (lines) {
            set_scroll(v, (i64)v->scroll + lines);
        }
    }

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const u32 count = io.MouseClickedCount[ImGuiMouseButton_Left];
        const u32 clicks = count ? (count - 1) % 3 + 1 : 1;
        const TermPos p = view_pos(v, g, col, row);
        v->last_click = timer_now();
        v->selecting = true;
        v->drag_pos = p;
        if (clicks == 1 && io.KeyShift && v->has_sel) {
            v->sel_b = p;               // extend the current selection
            v->click_count = 1;
        } else if (clicks == 1) {
            v->click_count = 1;
            v->has_sel = false;
            v->sel_block = io.KeyAlt;
            v->sel_a = v->sel_b = p;
        } else {
            v->click_count = clicks;
            v->sel_block = false;
            select_unit(tab, p, clicks, &v->word_a, &v->word_b);
            v->sel_a = v->word_a;
            v->sel_b = v->word_b;
            v->has_sel = true;
        }
    }

    if (v->selecting) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            v->selecting = false;
            if (v->has_sel && g_config.copy_on_select) copy_selection(tab, false);
        } else {
            // Auto-scroll while the mouse is above / below the grid.
            const f64 now = timer_now();
            if ((row < 0 || row >= (i32)g.rows) && !v->alt_screen) {
                if (now >= v->autoscroll_at) {
                    const i32 dist = row < 0 ? -row : row - (i32)g.rows + 1;
                    set_scroll(v, (i64)v->scroll + (row < 0 ? dist : -dist));
                    v->autoscroll_at = now + 0.05;
                }
                app_wake_in(0.05);
            }
            const TermPos p = view_pos(v, g, col, row < 0 ? 0 : (row >= (i32)g.rows ? (i32)g.rows - 1 : row));
            if (p.line != v->drag_pos.line || p.col != v->drag_pos.col) {
                v->drag_pos = p;
                selection_drag(tab, p);
            }
        }
    }

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (v->has_sel) copy_selection(tab, true);
        else term_view_paste(tab);
    }
}

// ---- links (Ctrl+click) ----------------------------------------------------------------------------------

// Ctrl + mouse over a URL: v->link_* for the underline and the hand cursor; a left click opens it in the default
// browser (http / https only, term_url_at) and returns true (the click is not a selection / mouse report).
static bool handle_link(Tab* tab, const Grid& g, const Metrics& m, bool hovered) {
    TermView* v = &tab->view;
    v->link_hover = false;
    if (!hovered || !ImGui::GetIO().KeyCtrl || v->selecting || v->mouse_down) return false;
    i32 col, row;
    mouse_cell(g, m, &col, &row);
    if (col < 0 || row < 0 || col >= (i32)g.cols || row >= (i32)g.rows) return false;
    char url[TERM_URL_MAX + 1];
    AcquireSRWLockShared(&tab->lock);
    v->link_hover = term_url_at(&tab->term, view_pos(v, g, col, row), &v->link_a, &v->link_b, url, sizeof(url)) != 0;
    ReleaseSRWLockShared(&tab->lock);
    if (!v->link_hover) return false;
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return false;
    if (!app_last_input_trusted()) return true;     // another process clicking through us opens nothing
    wchar_t w[TERM_URL_MAX + 1];
    if (wide_from_utf8(w, TERM_URL_MAX + 1, url))
        ShellExecuteW((HWND)app_hwnd(), L"open", w, nullptr, nullptr, SW_SHOWNORMAL);
    return true;
}

// ---- drawing ---------------------------------------------------------------------------------------------

static bool cell_selected(const TermView* v, u64 line, u32 col, TermPos a, TermPos b) {
    if (line < a.line || line > b.line) return false;
    if (v->sel_block) {
        const u32 c0 = a.col < b.col ? a.col : b.col, c1 = a.col < b.col ? b.col : a.col;
        return col >= c0 && col <= c1;
    }
    if (line == a.line && col < a.col) return false;
    if (line == b.line && col > b.col) return false;
    return true;
}

static void draw_selection(ImDrawList* dl, const TermView* v, const Grid& g, const Metrics& m, const ColorScheme* sc) {
    if (!v->has_sel) return;
    TermPos a = v->sel_a, b = v->sel_b;
    if (v->sel_block) {
        if (a.line > b.line) {
            const u64 t = a.line;
            a.line = b.line;
            b.line = t;
        }
    } else if (pos_less(b, a)) {
        const TermPos t = a;
        a = b;
        b = t;
    }
    const ImU32 col = col32(sc->selection, 90);
    for (u32 y = 0; y < g.rows; ++y) {
        const u64 line = s_snap.top_abs + y;
        if (line < a.line || line > b.line) continue;
        u32 c0 = 0;
        while (c0 < g.cols && !cell_selected(v, line, c0, a, b)) ++c0;
        u32 c1 = c0;
        while (c1 < g.cols && cell_selected(v, line, c1, a, b)) ++c1;
        if (c1 > c0) {
            const ImVec2 p0(g.origin.x + c0 * m.cell_w, g.origin.y + y * m.cell_h);
            dl->AddRectFilled(p0, ImVec2(g.origin.x + c1 * m.cell_w, p0.y + m.cell_h), col);
        }
    }
}

static void draw_lines(ImDrawList* dl, f32 x0, f32 x1, f32 y, f32 thick, u32 attr, const Metrics& m, f32 row_y, ImU32 col) {
    if (attr & (ATTR_UNDERLINE | ATTR_DUNDERLINE)) {
        f32 uy = floorf(y + m.y_off + m.ascent + thick);
        if (attr & ATTR_DUNDERLINE) uy = floorf(row_y + m.cell_h - 3.0f * thick);
        if (uy + thick > row_y + m.cell_h) uy = row_y + m.cell_h - thick;
        dl->AddRectFilled(ImVec2(x0, uy), ImVec2(x1, uy + thick), col);
        if (attr & ATTR_DUNDERLINE) dl->AddRectFilled(ImVec2(x0, uy + 2.0f * thick), ImVec2(x1, uy + 3.0f * thick), col);
    }
    if (attr & ATTR_STRIKE) {
        const f32 sy = floorf(y + m.y_off + m.ascent * 0.62f);
        dl->AddRectFilled(ImVec2(x0, sy), ImVec2(x1, sy + thick), col);
    }
    if (attr & ATTR_OVERLINE) dl->AddRectFilled(ImVec2(x0, row_y), ImVec2(x1, row_y + thick), col);
}

static void draw_cells(ImDrawList* dl, Tab* tab, const Grid& g, const Metrics& m, const ColorScheme* sc, bool focused) {
    TermView* v = &tab->view;
    const Snapshot& s = s_snap;
    const f64 now = timer_now();

    // Cursor: hidden by the app or when scrolled back; blinks while focused (stops after a while without input).
    bool cursor_on = (s.modes & MODE_CURSOR_VISIBLE) && v->scroll == 0 && s.cursor_y < g.rows && s.cursor_x < g.cols;
    if (cursor_on && focused) {
        const f64 t = now - v->blink_start;
        if (t < kBlinkIdleStop) {
            const f64 phase = fmod(t, 2.0 * kBlinkPhase);
            cursor_on = phase < kBlinkPhase;
            const f64 next = phase < kBlinkPhase ? kBlinkPhase - phase : 2.0 * kBlinkPhase - phase;
            app_wake_in(next + 0.001);
        }
    }
    const bool block_cursor = cursor_on && focused && s.cursor_shape == CURSOR_BLOCK;
    const f32 thick = floorf(m.dpi + 0.5f) < 1.0f ? 1.0f : floorf(m.dpi + 0.5f);

    for (u32 y = 0; y < g.rows; ++y) {
        const Cell* row = s.cells.data + (size_t)y * s.cols;
        const f32 ry = g.origin.y + y * m.cell_h;

        // Backgrounds, merged into runs; the default background is already there.
        u32 run_start = 0, run_rgb = sc->bg;
        for (u32 x = 0; x <= g.cols; ++x) {
            u32 rgb = sc->bg;
            if (x < g.cols) {
                const Cell& c = row[x];
                rgb = (c.attr & ATTR_INVERSE) ? scheme_resolve(sc, c.fg, true, (c.attr & ATTR_BOLD) != 0)
                                              : scheme_resolve(sc, c.bg, false, false);
            }
            if (x == g.cols || rgb != run_rgb) {
                if (run_rgb != sc->bg && x > run_start)
                    dl->AddRectFilled(ImVec2(g.origin.x + run_start * m.cell_w, ry), ImVec2(g.origin.x + x * m.cell_w, ry + m.cell_h),
                                      col32(run_rgb));
                run_start = x;
                run_rgb = rgb;
            }
        }

        // Block cursor under the glyph.
        const bool cursor_row = cursor_on && s.cursor_y == y;
        u32 cursor_span = 1;
        if (cursor_row && (row[s.cursor_x].attr & ATTR_WIDE) && s.cursor_x + 1 < g.cols) cursor_span = 2;
        const ImVec2 cur0(g.origin.x + s.cursor_x * m.cell_w, ry);
        const ImVec2 cur1(cur0.x + cursor_span * m.cell_w, ry + m.cell_h);
        if (cursor_row && block_cursor) dl->AddRectFilled(cur0, cur1, col32(sc->cursor));

        // Glyphs + decorations.
        for (u32 x = 0; x < g.cols; ++x) {
            const Cell& c = row[x];
            const u32 attr = c.attr;
            if (c.ch == CELL_WIDE_TAIL) continue;
            const bool bold = (attr & ATTR_BOLD) != 0;
            u32 fg = scheme_resolve(sc, c.fg, true, bold), bg = scheme_resolve(sc, c.bg, false, false);
            if (attr & ATTR_INVERSE) {
                const u32 t = fg;
                fg = bg;
                bg = t;
            }
            if (attr & ATTR_DIM) fg = mix_rgb(fg, bg, 0.55f);
            if (cursor_row && block_cursor && x == s.cursor_x) fg = sc->bg;
            const TermPos at = { s.top_abs + y, x };
            const bool link = v->link_hover && !pos_less(at, v->link_a) && !pos_less(v->link_b, at);
            const ImU32 fcol = col32(fg);
            const f32 cx = g.origin.x + x * m.cell_w;
            const f32 span = ((attr & ATTR_WIDE) && x + 1 < g.cols) ? 2.0f * m.cell_w : m.cell_w;
            const bool hidden = (attr & ATTR_HIDDEN) != 0;
            if (!hidden && c.ch > 0x20 && c.ch != 0x7F && !box_glyph_draw(dl, c.ch, cx, ry, span, m.cell_h, fcol)) {
                const bool italic = (attr & ATTR_ITALIC) != 0;
                draw_glyph(dl, m, cx, ry, span, c.ch, fcol, italic);
                if (bold) draw_glyph(dl, m, cx + thick, ry, span, c.ch, fcol, italic);
            }
            const u32 lines = attr | (link ? ATTR_UNDERLINE : 0);
            if (!hidden && (lines & (ATTR_UNDERLINE | ATTR_DUNDERLINE | ATTR_STRIKE | ATTR_OVERLINE)))
                draw_lines(dl, cx, cx + span, ry, thick, lines, m, ry, fcol);
        }

        // Other cursor shapes on top.
        if (cursor_row && !block_cursor) {
            const ImU32 cc = col32(sc->cursor);
            if (!focused) dl->AddRect(cur0, cur1, cc, 0.0f, thick);
            else if (s.cursor_shape == CURSOR_UNDERLINE) {
                const f32 h = floorf(m.cell_h * 0.12f) < thick ? thick : floorf(m.cell_h * 0.12f);
                dl->AddRectFilled(ImVec2(cur0.x, cur1.y - h), cur1, cc);
            } else {
                dl->AddRectFilled(cur0, ImVec2(cur0.x + 2.0f * thick, cur1.y), cc);
            }
        }
    }
}

static void draw_scrollbar(Tab* tab, const ImVec2& p0, const ImVec2& p1, const Metrics& m, const ColorScheme* sc) {
    TermView* v = &tab->view;
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("##term_sb", ImVec2(p1.x - p0.x, p1.y - p0.y));
    if (!v->max_scroll) return;
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const f32 track_y = p0.y + 2.0f * m.dpi, track_h = (p1.y - p0.y) - 4.0f * m.dpi;
    const f32 total = (f32)(v->max_scroll + s_snap.rows);
    f32 thumb_h = track_h * (f32)s_snap.rows / total;
    if (thumb_h < 24.0f * m.dpi) thumb_h = 24.0f * m.dpi;
    if (thumb_h > track_h) thumb_h = track_h;
    const f32 range = track_h - thumb_h;
    f32 thumb_y = track_y + range * (1.0f - (f32)v->scroll / (f32)v->max_scroll);
    const f32 my = ImGui::GetIO().MousePos.y;
    if (ImGui::IsItemActivated()) v->sb_grab = (my >= thumb_y && my < thumb_y + thumb_h) ? my - thumb_y : thumb_h * 0.5f;
    if (active && range > 0.0f) {
        f32 frac = (my - v->sb_grab - track_y) / range;
        frac = frac < 0.0f ? 0.0f : (frac > 1.0f ? 1.0f : frac);
        set_scroll(v, (i64)((1.0f - frac) * (f32)v->max_scroll + 0.5f));
        thumb_y = track_y + range * (1.0f - (f32)v->scroll / (f32)v->max_scroll);
    }
    const f32 w = (hovered || active ? 8.0f : 4.0f) * m.dpi;
    const f32 x1 = p1.x - 2.0f * m.dpi;
    const u32 alpha = active ? 150 : (hovered ? 110 : 70);
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(x1 - w, thumb_y), ImVec2(x1, thumb_y + thumb_h), col32(sc->fg, alpha), w * 0.5f);
}

static void compute_metrics(Metrics* m) {
    m->dpi = app_dpi_scale() > 0.0f ? app_dpi_scale() : 1.0f;
    m->font_px = ImGui::GetFontSize();
    m->baked = ImGui::GetFontBaked();
    m->cell_w = floorf(m->baked->GetCharAdvance((ImWchar)'M') + 0.5f);
    m->cell_h = floorf(m->font_px + 0.5f);     // ImGui sizes fonts by ascent - descent: that is the line height
    if (m->cell_w < 1.0f) m->cell_w = 1.0f;
    if (m->cell_h < 1.0f) m->cell_h = 1.0f;
    m->y_off = floorf((m->cell_h - m->font_px) * 0.5f);
    m->ascent = m->baked->Ascent;
}

void term_view_draw(Tab* tab, bool focused) {
    if (!tab) return;
    paste_dialog_draw();
    s_glyph_loads_left = kGlyphLoadsPerFrame;
    TermView* v = &tab->view;
    const f64 now = timer_now();

    if (focused != v->focused) {
        v->focused = focused;
        if (focused) v->blink_start = now;
        if (can_input(tab)) {
            char buf[8];
            AcquireSRWLockShared(&tab->lock);
            const u32 n = input_focus(&tab->term, focused, buf, sizeof(buf));
            ReleaseSRWLockShared(&tab->lock);
            send(tab, buf, n);
        }
    }

    // The terminal font follows the DPI only, not the interface zoom: PushFont sizes are multiplied by the style's
    // font scales (FontScaleDpi = the chrome scale, DPI × zoom; an embedding host may also set FontScaleMain), so ask
    // for the DPI-scaled pixel size divided by them.
    const f32 size = g_config.font_size >= 4.0f ? g_config.font_size : 15.0f;
    const f32 dpi = app_dpi_scale() > 0.0f ? app_dpi_scale() : 1.0f;
    const ImGuiStyle& style = ImGui::GetStyle();
    const f32 font_scale = style.FontScaleMain * style.FontScaleDpi;
    ImGui::PushFont(g_fonts.mono, roundf(size * dpi) / (font_scale > 0.0f ? font_scale : 1.0f));
    Metrics m;
    compute_metrics(&m);

    ImVec2 origin = ImGui::GetCursorScreenPos();
    origin = ImVec2(floorf(origin.x), floorf(origin.y));
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const f32 pad = floorf(4.0f * m.dpi + 0.5f), sb_w = floorf(12.0f * m.dpi + 0.5f);
    if (avail.x < sb_w + 2.0f || avail.y < 2.0f) {     // minimized / collapsed: keep the last grid
        ImGui::PopFont();
        return;
    }
    ImGui::PushID(tab);
    i32 cols = (i32)((avail.x - pad - sb_w) / m.cell_w), rows = (i32)((avail.y - 2.0f * pad) / m.cell_h);
    cols = cols < 1 ? 1 : (cols > 1000 ? 1000 : cols);
    rows = rows < 1 ? 1 : (rows > 1000 ? 1000 : rows);
    s_grid_cols = (u32)cols;
    s_grid_rows = (u32)rows;
    apply_grid(tab, (u32)cols, (u32)rows);

    const ColorScheme* sc = scheme_find(g_config.scheme);
    const ImVec2 area_end(origin.x + avail.x, origin.y + avail.y);
    const ImVec2 term_end(area_end.x - sb_w, area_end.y);

    // Input first, so scrolling / selection changes show in this frame.
    ImGui::InvisibleButton("##term", ImVec2(term_end.x - origin.x, avail.y),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    Grid g = { ImVec2(origin.x + pad, origin.y + pad), (u32)cols, (u32)rows };
    AcquireSRWLockShared(&tab->lock);
    const u32 modes = tab->term.modes;
    ReleaseSRWLockShared(&tab->lock);
    const bool mouse_mode = (modes & MODE_MOUSE_ANY) && can_input(tab) && !ImGui::GetIO().KeyShift;
    if (handle_link(tab, g, m, hovered)) {
        // the click opened a link
    } else if (mouse_mode) {
        v->selecting = false;
        handle_mouse_report(tab, g, m, hovered);
    } else {
        if (v->mouse_down) {        // mouse mode ended (or Shift pressed) with buttons down: release them
            const i32 col = v->mouse_col < 0 ? 0 : v->mouse_col, row = v->mouse_row < 0 ? 0 : v->mouse_row;
            for (u32 b = 0; b < 3; ++b)
                if (v->mouse_down & (1 << b)) report_mouse(tab, b, false, false, col, row, 0);
            v->mouse_down = 0;
        }
        handle_mouse_select(tab, g, m, hovered);
    }

    bool bell = false;
    const bool have = take_snapshot(tab, &bell);
    if (bell) v->flash_until = now + 0.12;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(origin, area_end, true);
    dl->AddRectFilled(origin, area_end, col32(sc->bg));
    if (have) {
        g.cols = s_snap.cols < g.cols ? s_snap.cols : g.cols;
        g.rows = s_snap.rows < g.rows ? s_snap.rows : g.rows;
        draw_cells(dl, tab, g, m, sc, focused);
        draw_selection(dl, v, g, m, sc);
    }
    if (now < v->flash_until) {
        dl->AddRectFilled(origin, area_end, col32(sc->fg, 28));
        app_wake_in(v->flash_until - now);
    }
    dl->PopClipRect();

    draw_scrollbar(tab, ImVec2(term_end.x, origin.y), area_end, m, sc);
    ImGui::PopID();
    ImGui::PopFont();
}

}  // namespace sane
