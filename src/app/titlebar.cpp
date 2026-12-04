// Custom title bar (titlebar.h, DESIGN.md §8). Standard custom-frame technique: WM_NCCALCSIZE keeps DefWindowProc's
// left / right / bottom frame and gives the caption to the client area (inset by the frame thickness when maximized,
// where the window overhangs the monitor); WM_NCHITTEST maps the top row to caption / button / client codes. The
// caption buttons are non-client as far as Windows is concerned, so their hover / press state is tracked here from
// WM_NCMOUSEMOVE / WM_NCLBUTTON* / WM_NCMOUSELEAVE, and DefWindowProc never sees a click on them (it would draw the
// classic buttons).
#include "app/titlebar.h"
#include "ui/host.h"
#include "ui/theme.h"
#include "imgui_internal.h"
#include <windowsx.h>
#include <math.h>

namespace sane {

namespace {
struct HitRect {
    f32 x0, y0, x1, y1;
};

constexpr u32 TITLE_RECTS_MAX = 32;

// The rects of one frame, in client pixels.
struct TitleLayout {
    f32 row_h, btn_w, width;
    HitRect items[TITLE_RECTS_MAX];     // clickable items in the row
    u32 item_count;
    HitRect covers[TITLE_RECTS_MAX];    // other ImGui windows reaching into the row
    u32 cover_count;
};

struct TitleBar {
    bool inert;
    TitleLayout cur, pub;               // being built / published to the hit test
    LRESULT hover, pressed;             // HTMINBUTTON / HTMAXBUTTON / HTCLOSE, 0 = none
    bool close_popups;                  // a click landed on the caption: close ImGui popups next frame
};
}  // namespace

static TitleBar s_tb;

static const LRESULT BUTTON_HITS[3] = { HTMINBUTTON, HTMAXBUTTON, HTCLOSE };

static bool is_button(LRESULT hit) { return hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE; }

static bool inside(const HitRect& r, f32 x, f32 y) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; }

// Height of the resize band at the top / the extra top inset when maximized.
static int frame_thickness(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

// Caption button i (0 min, 1 max, 2 close) of a layout.
static HitRect button_rect(const TitleLayout& l, u32 i) {
    const f32 x1 = l.width - (2 - i) * l.btn_w;
    return { x1 - l.btn_w, 0.0f, x1, l.row_h };
}

// ---- hit test ------------------------------------------------------------------------------------------

// A client point (pixels) against the last published layout. The top resize band (not when maximized) spans the
// whole width, over the caption buttons too, as in Windows Terminal.
static LRESULT hit_test(HWND hwnd, i32 x, i32 y) {
    const TitleLayout& l = s_tb.pub;
    const f32 fx = (f32)x, fy = (f32)y;
    if (!IsZoomed(hwnd)) {
        const int band = frame_thickness(hwnd);
        if (y < band) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (x < band * 2) return HTTOPLEFT;
            if (x >= rc.right - band * 2) return HTTOPRIGHT;
            return HTTOP;
        }
    }
    if (fy >= l.row_h) return HTCLIENT;     // also before the first frame (row_h 0)
    for (u32 i = 0; i < l.cover_count; ++i)
        if (inside(l.covers[i], fx, fy)) return HTCLIENT;
    for (u32 i = 0; i < 3; ++i)
        if (inside(button_rect(l, i), fx, fy)) return s_tb.inert ? HTCLIENT : BUTTON_HITS[i];
    for (u32 i = 0; i < l.item_count; ++i)
        if (inside(l.items[i], fx, fy)) return HTCLIENT;
    return HTCAPTION;
}

// ---- window messages -----------------------------------------------------------------------------------

void titlebar_init(HWND hwnd, bool inert) {
    s_tb.inert = inert;
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void set_hover(LRESULT hit) {
    if (s_tb.hover != hit) {
        s_tb.hover = hit;
        app_wake();
    }
}

static void click(HWND hwnd, LRESULT hit) {
    s_tb.hover = s_tb.pressed = 0;
    if (hit == HTMINBUTTON) ShowWindow(hwnd, SW_MINIMIZE);
    else if (hit == HTMAXBUTTON) ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    else if (hit == HTCLOSE) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    app_wake();
}

bool titlebar_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT* result) {
    *result = 0;
    switch (msg) {
        case WM_NCCALCSIZE: {
            if (!wp) return false;
            NCCALCSIZE_PARAMS* p = (NCCALCSIZE_PARAMS*)lp;
            const LONG top = p->rgrc[0].top;
            *result = DefWindowProcW(hwnd, msg, wp, lp);
            p->rgrc[0].top = top;
            if (IsZoomed(hwnd)) p->rgrc[0].top += frame_thickness(hwnd);
            return true;
        }
        case WM_NCHITTEST: {
            *result = DefWindowProcW(hwnd, msg, wp, lp);
            if (*result == HTCLIENT) {
                POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                ScreenToClient(hwnd, &pt);
                *result = hit_test(hwnd, pt.x, pt.y);
            }
            return true;
        }
        case WM_NCMOUSEMOVE:
            // ImGui's handler (already run) tracks WM_NCMOUSELEAVE. Over a button: no DefWindowProc.
            set_hover(is_button((LRESULT)wp) ? (LRESULT)wp : 0);
            if (!is_button((LRESULT)wp)) s_tb.pressed = 0;
            return is_button((LRESULT)wp);
        case WM_NCMOUSELEAVE:
            s_tb.pressed = 0;
            set_hover(0);
            return false;
        case WM_MOUSEMOVE:
            if (s_tb.hover) set_hover(0);
            return false;
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            s_tb.close_popups = true;
            app_wake();
            if (!is_button((LRESULT)wp)) return false;
            s_tb.pressed = (LRESULT)wp;
            return true;
        case WM_NCLBUTTONUP:
            if (!is_button((LRESULT)wp)) {
                s_tb.pressed = 0;
                return false;
            }
            if (s_tb.pressed == (LRESULT)wp) click(hwnd, (LRESULT)wp);
            s_tb.pressed = 0;
            return true;
        case WM_NCRBUTTONDOWN:
        case WM_NCRBUTTONDBLCLK:
            s_tb.close_popups = true;
            app_wake();
            return is_button((LRESULT)wp);
        case WM_NCRBUTTONUP:
            return is_button((LRESULT)wp);
        case WM_ACTIVATE:
            app_wake();     // the row dims while inactive
            return false;
    }
    return false;
}

// ---- frame ---------------------------------------------------------------------------------------------

void titlebar_begin_frame() {
    if (s_tb.close_popups) {
        s_tb.close_popups = false;
        ImGui::ClosePopupsExceptModals();
    }
    const f32 sc = theme_scale();
    TitleLayout& l = s_tb.cur;
    l.row_h = fmaxf(roundf(32.0f * sc), ImGui::GetFontSize() + floorf(12.0f * sc));
    l.btn_w = roundf(46.0f * sc);
    l.width = ImGui::GetMainViewport()->Size.x;
    l.item_count = l.cover_count = 0;
}

f32 titlebar_height() { return s_tb.cur.row_h; }
f32 titlebar_buttons_width() { return s_tb.cur.btn_w * 3.0f; }

void titlebar_add_item(ImVec2 min, ImVec2 max) {
    TitleLayout& l = s_tb.cur;
    if (l.item_count < TITLE_RECTS_MAX) l.items[l.item_count++] = { min.x, min.y, max.x, max.y };
}

static ImU32 u32_color(ImVec4 c) { return ImGui::ColorConvertFloat4ToU32(c); }

// Glyphs in the style of Windows 11's caption buttons (10 px at 100 %), axis-aligned strokes as exact pixel rects.
// Not the Segoe Fluent Icons glyphs (g_fonts.icons): rasterized without hinting, their 1 px strokes straddle two
// pixels at some scales (e.g. a grey 2 px minimize bar at 125 %); these stay crisp at every scale.
static void draw_glyph(ImDrawList* dl, const HitRect& r, LRESULT which, bool maximized, ImU32 col) {
    const f32 sc = theme_scale();
    const f32 s = roundf(10.0f * sc), th = fmaxf(1.0f, floorf(sc));
    const f32 x = r.x0 + floorf((r.x1 - r.x0 - s) * 0.5f), y = r.y0 + floorf((r.y1 - r.y0 - s) * 0.5f);
    auto box = [&](f32 x0, f32 y0, f32 x1, f32 y1) {
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y0 + th), col);
        dl->AddRectFilled(ImVec2(x0, y1 - th), ImVec2(x1, y1), col);
        dl->AddRectFilled(ImVec2(x0, y0 + th), ImVec2(x0 + th, y1 - th), col);
        dl->AddRectFilled(ImVec2(x1 - th, y0 + th), ImVec2(x1, y1 - th), col);
    };
    if (which == HTMINBUTTON) {
        const f32 cy = y + floorf(s * 0.5f);
        dl->AddRectFilled(ImVec2(x, cy), ImVec2(x + s, cy + th), col);
    } else if (which == HTMAXBUTTON && !maximized) {
        box(x, y, x + s, y + s);
    } else if (which == HTMAXBUTTON) {
        // Restore: a front square at the bottom left, the top and right edges of a back square peeking out.
        const f32 o = fmaxf(2.0f, roundf(2.0f * sc));
        box(x, y + o, x + s - o, y + s);
        dl->AddRectFilled(ImVec2(x + o, y), ImVec2(x + s, y + th), col);
        dl->AddRectFilled(ImVec2(x + s - th, y + th), ImVec2(x + s, y + s - o), col);
    } else {
        dl->PathLineTo(ImVec2(x, y));
        dl->PathLineTo(ImVec2(x + s, y + s));
        dl->PathStroke(col, th);
        dl->PathLineTo(ImVec2(x + s, y));
        dl->PathLineTo(ImVec2(x, y + s));
        dl->PathStroke(col, th);
    }
}

void titlebar_draw(ImDrawList* dl) {
    const TitleLayout& l = s_tb.cur;
    HWND hwnd = (HWND)app_hwnd();
    const bool maximized = hwnd && IsZoomed(hwnd);
    const bool active = app_window_active();
    const ImVec4 close_bg = ImVec4(0xC4 / 255.0f, 0x2B / 255.0f, 0x1C / 255.0f, 1.0f);    // #C42B1C
    for (u32 i = 0; i < 3; ++i) {
        const HitRect r = button_rect(l, i);
        const LRESULT which = BUTTON_HITS[i];
        const bool hovered = s_tb.hover == which, pressed = hovered && s_tb.pressed == which;
        ImVec4 fg = active ? g_pal.text : g_pal.row_text_dim;
        if (hovered && which == HTCLOSE) {
            dl->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), u32_color(pressed ? theme_mix(close_bg, g_pal.page, 0.15f) : close_bg));
            fg = ImVec4(1, 1, 1, 1);
        } else if (hovered) {
            dl->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), u32_color(pressed ? g_pal.press : g_pal.hover));
        }
        draw_glyph(dl, r, which, maximized, u32_color(fg));
    }
    // The top edge of the window is client area now: a 1 px border line (Windows 11 also draws its own over it).
    if (!maximized) dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(l.width, 1.0f), u32_color(g_pal.row_border));
}

void titlebar_end_frame(const ImGuiWindow* main) {
    TitleLayout& l = s_tb.cur;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    for (int i = 0; i < g.Windows.Size; ++i) {
        const ImGuiWindow* w = g.Windows[i];
        if (!w->Active || w->Hidden || (w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_NoInputs))) continue;
        if (w->RootWindow == main || w->Pos.y >= l.row_h || l.cover_count >= TITLE_RECTS_MAX) continue;
        l.covers[l.cover_count++] = { w->Pos.x, w->Pos.y, w->Pos.x + w->Size.x, w->Pos.y + w->Size.y };
    }
    s_tb.pub = l;
}

}  // namespace sane
