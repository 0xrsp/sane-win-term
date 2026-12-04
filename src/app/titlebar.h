#pragma once
// Custom title bar (DESIGN.md §8): the system caption is removed (WM_NCCALCSIZE) and the top row of the client area
// — tabs, "+", "⚙" and our own minimize / maximize / close buttons — acts as the caption. WM_NCHITTEST answers from
// the rects the UI published in the last frame: clickable items → HTCLIENT, caption buttons → HTMINBUTTON /
// HTMAXBUTTON / HTCLOSE (Snap Layouts on Windows 11), the rest of the row → HTCAPTION (drag, double-click, system
// menu, Aero Snap all come from DefWindowProc), the top edge → HTTOP*. The window keeps WS_OVERLAPPEDWINDOW.
#include "core/types.h"
#include "imgui.h"
#include <windows.h>

struct ImGuiWindow;

namespace sane {

// After CreateWindow: re-runs WM_NCCALCSIZE (SWP_FRAMECHANGED). `inert`: the caption buttons never react (scripted
// runs, which ignore real input).
void titlebar_init(HWND hwnd, bool inert);
// Window procedure hook (after ImGui's handler): frame metrics, hit test, the caption buttons' non-client mouse
// messages, redraw on activation. Returns true when `msg` was handled (*result set).
bool titlebar_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT* result);

// Per frame, UI thread, inside the ImGui frame:
void titlebar_begin_frame();                        // computes the row layout; closes popups after a caption click
f32 titlebar_height();                              // the row height in pixels (32 px at 100 %)
f32 titlebar_buttons_width();                       // minimize + maximize + close, at the right end of the row
void titlebar_add_item(ImVec2 min, ImVec2 max);     // a clickable item in the row (tabs, "+", "⚙"): HTCLIENT
void titlebar_draw(ImDrawList* dl);                 // caption buttons + the top border line
void titlebar_end_frame(const ImGuiWindow* main);   // other windows over the row (popups, settings) → HTCLIENT;
                                                    // publishes this frame's rects to the hit test

}  // namespace sane
