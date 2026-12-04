// GUI entry: Win32 window (own title bar: titlebar.cpp) + D3D11 swapchain + Dear ImGui loop, idle when nothing
// happens, keyboard routing to the terminal (DESIGN.md §8), dev flags (§9). Modeled on peregrine-decomp
// src/app/main_gui.cpp.
#include "app/app.h"
#include "app/hardening.h"
#include "app/hotkeys.h"
#include "app/newtab_ui.h"
#include "app/settings_ui.h"
#include "app/tabs.h"
#include "app/term_view.h"
#include "app/theme.h"
#include "app/titlebar.h"
#include "core/str.h"
#include "core/timer.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "pty/pty.h"
#include "term/input.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

Config g_config;
ProfileList g_profiles;

namespace {
struct Gfx {
    ID3D11Device* device;
    ID3D11DeviceContext* ctx;
    IDXGISwapChain* swapchain;
    ID3D11RenderTargetView* rtv;
    UINT resize_w, resize_h;
    bool occluded;
};

struct FolderPick {
    bool pending;
    char title[256];
    char initial[CFG_PATH_MAX];
    void (*done)(void* user, const char* path);
    void* user;
};

// Dev flags (DESIGN.md §9).
struct DevFlags {
    bool scripted;              // --shot / --exit-after: don't take focus, ignore real input
    wchar_t shot_path[MAX_PATH];
    f64 shot_at, exit_at;       // timer_now() deadlines, 0 = none
    char type_text[4096];       // --type, escapes decoded
    u32 type_len;
    f64 type_at;
    u32 type_tab;               // Tab.id of the first tab
    char open[32];              // --open menu|dialog|settings[-<page>]|tabmenu
    u32 frames;
    u32 settle;                 // frames still to draw after --open (scripted runs are otherwise idle)
    bool maximized;             // --maximized
    char theme[32];             // --theme system|light|dark (overrides the config, not saved)
    u32 extra_tabs;             // --tabs N: N more default tabs after the start-up tab
    u32 fake_admin;             // --fake-admin N (scripted runs): tab N shows as admin without elevating, 0 = none
    bool look_active;           // --look-active (scripted runs): draw as the foreground window (row not dimmed)
};
}  // namespace

constexpr UINT WM_APP_WAKE = WM_APP + 1;

static Gfx s_gfx;
static HWND s_hwnd;
static f32 s_dpi_scale = 1.0f;
static bool s_dpi_changed;
static std::atomic<bool> s_wake_posted;
static f64 s_wake_at;               // next redraw request, 0 = none
static bool s_quit;
static bool s_elevated;             // this process runs as administrator

static wchar_t s_ini_path[MAX_PATH];
static bool s_ini_none;             // --ini none: defaults, never saved
static f64 s_save_at;               // debounced config save, 0 = none

static FolderPick s_pick;
static DevFlags s_dev;
static bool s_term_keys;            // the keyboard goes to the active terminal (computed at the end of each frame)
static wchar_t s_high_surrogate;
static wchar_t s_title[512];

// Interface zoom (Settings → Appearance), clamped like the ini value.
static f32 ui_zoom() {
    const f32 z = g_config.ui_scale;
    if (z != z) return 1.0f;    // NaN
    return z < 0.75f ? 0.75f : z > 2.0f ? 2.0f : z;
}

// The UI chrome scale (theme_apply_style): DPI × interface zoom. The terminal text uses the DPI only.
static f32 chrome_scale() { return s_dpi_scale * ui_zoom(); }

// ---- app.h ---------------------------------------------------------------------------------------------

void* app_hwnd() { return s_hwnd; }
f32 app_dpi_scale() { return s_dpi_scale; }
bool app_window_active() { return s_hwnd && (GetForegroundWindow() == s_hwnd || s_dev.look_active); }

void app_wake() {
    if (!s_wake_posted.exchange(true) && s_hwnd) PostMessageW(s_hwnd, WM_APP_WAKE, 0, 0);
}

void app_wake_in(f64 seconds) {
    if (seconds < 0.0) seconds = 0.0;
    const f64 at = timer_now() + seconds;
    if (s_wake_at == 0.0 || at < s_wake_at) s_wake_at = at;
}

void app_config_changed() {
    profiles_build(&g_profiles, &g_config);
    theme_set(g_config.theme);          // applied between frames (theme_take_change)
    if (!s_ini_none) s_save_at = timer_now() + 1.0;
    app_wake();
}

void app_pick_folder(const char* title, const char* initial, void (*done)(void* user, const char* path), void* user) {
    s_pick.pending = true;
    str_copy(s_pick.title, sizeof(s_pick.title), title ? title : "Choose a folder");
    str_copy(s_pick.initial, sizeof(s_pick.initial), initial ? initial : "");
    s_pick.done = done;
    s_pick.user = user;
    app_wake();
}

void app_quit() {
    s_quit = true;
    app_wake();
}

// ---- input trust (security review GUI-1 / BRK-1) -------------------------------------------------------
//
// Keyboard / mouse messages from the hardware (or a UIAccess app such as the on-screen keyboard) are trusted;
// messages another process posted / sent (IMO_UNAVAILABLE) or injected with SendInput (IMO_INJECTED) are not.
// Messages the terminal handles directly (route_key_message) carry their own trust. Messages ImGui gets act only
// in a later frame, so an untrusted one taints every frame until ImGui's event queue no longer holds it.

bool g_defer_elevation;

static bool s_in_input;         // handling a keyboard / mouse message right now
static bool s_input_trusted;    // ... and it is trusted
static bool s_char_credit;      // dispatching the WM_CHARs TranslateMessage made from a trusted key message
static bool s_taint_pending;    // untrusted input went to ImGui and may still be in its event queue
static bool s_frame_taint;      // the current frame may act on such input

static bool is_char_msg(UINT m) { return m == WM_CHAR || m == WM_SYSCHAR || m == WM_DEADCHAR || m == WM_SYSDEADCHAR; }

static bool is_action_input(UINT m) {
    return (m >= WM_KEYFIRST && m <= WM_KEYLAST) || (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) ||
           (m >= WM_NCMOUSEMOVE && m <= WM_NCXBUTTONDBLCLK);
}

// The message being handled (retrieved by PeekMessage, or sent) came from real input.
static bool message_trusted(UINT m) {
    if (s_char_credit && is_char_msg(m) && !(InSendMessageEx(nullptr) & ISMEX_SEND)) return true;
    INPUT_MESSAGE_SOURCE src = {};
    if (!GetCurrentInputMessageSource(&src)) return false;
    return src.originId == IMO_HARDWARE || src.originId == IMO_SYSTEM;
}

bool app_last_input_trusted() { return s_in_input ? s_input_trusted : !s_frame_taint; }

void app_note_untrusted_input() {
    static f64 s_last;
    const f64 now = timer_now();
    if (s_last != 0.0 && now - s_last < 3.0) return;
    s_last = now;
    tabbar_notify("Ignored input from another program (admin tab)");
}

// ---- D3D11 ---------------------------------------------------------------------------------------------

static void create_rtv() {
    ID3D11Texture2D* back = nullptr;
    if (FAILED(s_gfx.swapchain->GetBuffer(0, IID_PPV_ARGS(&back))) || !back) return;
    s_gfx.device->CreateRenderTargetView(back, nullptr, &s_gfx.rtv);
    back->Release();
}

static void release_rtv() {
    if (s_gfx.rtv) { s_gfx.rtv->Release(); s_gfx.rtv = nullptr; }
}

static bool create_device(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION,
                                               &sd, &s_gfx.swapchain, &s_gfx.device, nullptr, &s_gfx.ctx);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &sd,
                                           &s_gfx.swapchain, &s_gfx.device, nullptr, &s_gfx.ctx);
    if (FAILED(hr)) return false;
    create_rtv();
    return true;
}

static void destroy_device() {
    release_rtv();
    if (s_gfx.swapchain) s_gfx.swapchain->Release();
    if (s_gfx.ctx) s_gfx.ctx->Release();
    if (s_gfx.device) s_gfx.device->Release();
    s_gfx = {};
}

// ---- window --------------------------------------------------------------------------------------------

static COLORREF to_colorref(const f32 c[3]) {
    return RGB((int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
}

// App icon (gui.rc, tools/gen_icon.py) at the exact size for a DPI: the .ico has pixel-art 16..256 px images, so
// picking the right one avoids blurry rescaling.
static HICON load_app_icon(int metric, UINT dpi) {
    const int px = GetSystemMetricsForDpi(metric, dpi);
    return (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, 0);
}

// Window icons for the window's current DPI (after creation and on WM_DPICHANGED); replaces the class defaults.
static void update_window_icons(HWND hwnd) {
    static HICON s_icons[2];
    const int metrics[2] = { SM_CXICON, SM_CXSMICON };
    const WPARAM kinds[2] = { ICON_BIG, ICON_SMALL };
    const UINT dpi = GetDpiForWindow(hwnd);
    for (int i = 0; i < 2; i++) {
        HICON icon = load_app_icon(metrics[i], dpi);
        if (!icon) continue;
        SendMessageW(hwnd, WM_SETICON, kinds[i], (LPARAM)icon);
        if (s_icons[i]) DestroyIcon(s_icons[i]);
        s_icons[i] = icon;
    }
}

// DWM dark mode (window border, system menu) matching the theme, and the class brush that fills the window before
// the first frame / while resizing. The caption is ours (titlebar.cpp).
static void style_window(HWND hwnd) {
    const BOOL dark = theme_is_dark();
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    f32 bg[3];
    theme_bg_rgb(bg);
    if (HBRUSH brush = CreateSolidBrush(to_colorref(bg))) {
        HBRUSH old = (HBRUSH)SetClassLongPtrW(hwnd, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
        if (old) DeleteObject(old);
    }
}

// "<active tab title> - sane-term", "Administrator: ..." when elevated. Only set when it changed.
static void update_title() {
    char tab[256] = {};
    if (Tab* t = tabs_active()) tab_title(t, tab, sizeof(tab));
    char title[400];
    snprintf(title, sizeof(title), "%s%s%ssane-term", s_elevated ? "Administrator: " : "", tab, tab[0] ? " - " : "");
    wchar_t w[512];
    wide_from_utf8(w, ARRAY_COUNT(w), title);
    if (wcscmp(w, s_title) != 0) {
        wcsncpy_s(s_title, w, _TRUNCATE);
        SetWindowTextW(s_hwnd, s_title);
    }
}

// Folder picker (the common item dialog with FOS_PICKFOLDERS; COM is initialized in wWinMain).
static bool pick_folder(const wchar_t* title, const wchar_t* initial, wchar_t* out, u32 cap) {
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return false;
    DWORD opts = 0;
    d->GetOptions(&opts);
    d->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    d->SetTitle(title);
    if (initial && initial[0]) {
        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial, nullptr, IID_PPV_ARGS(&folder)))) {
            d->SetFolder(folder);
            folder->Release();
        }
    }
    bool ok = false;
    IShellItem* item = nullptr;
    if (SUCCEEDED(d->Show(s_hwnd)) && SUCCEEDED(d->GetResult(&item))) {
        PWSTR p = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
            ok = wcslen(p) < cap;
            if (ok) wcscpy_s(out, cap, p);
            CoTaskMemFree(p);
        }
        item->Release();
    }
    d->Release();
    return ok;
}

static void run_folder_pick() {
    if (!s_pick.pending) return;
    s_pick.pending = false;
    wchar_t title[256], initial[CFG_PATH_MAX], path[CFG_PATH_MAX];
    wide_from_utf8(title, ARRAY_COUNT(title), s_pick.title);
    wide_from_utf8(initial, ARRAY_COUNT(initial), s_pick.initial);
    if (!pick_folder(title, initial, path, ARRAY_COUNT(path))) return;
    char path8[CFG_PATH_MAX];
    if (utf8_from_wide(path8, sizeof(path8), path) && s_pick.done) s_pick.done(s_pick.user, path8);
}

// Main window placement → g_config (normal rectangle + maximized).
static void save_placement() {
    WINDOWPLACEMENT wp = { sizeof(wp) };
    if (!s_hwnd || !IsWindow(s_hwnd) || !GetWindowPlacement(s_hwnd, &wp)) return;
    const RECT& r = wp.rcNormalPosition;
    g_config.has_placement = true;
    g_config.win_x = r.left;
    g_config.win_y = r.top;
    g_config.win_w = r.right - r.left;
    g_config.win_h = r.bottom - r.top;
    g_config.maximized = wp.showCmd == SW_SHOWMAXIMIZED || IsZoomed(s_hwnd);
}

// The saved placement if it is still on a monitor, else a default size centered on the primary work area.
static bool initial_rect(RECT* r, bool* maximized) {
    *maximized = false;
    if (g_config.has_placement && g_config.win_w >= 200 && g_config.win_h >= 150) {
        const RECT s = { g_config.win_x, g_config.win_y, g_config.win_x + g_config.win_w, g_config.win_y + g_config.win_h };
        if (MonitorFromRect(&s, MONITOR_DEFAULTTONULL)) {
            *r = s;
            *maximized = g_config.maximized;
            return true;
        }
    }
    RECT work = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int w = (int)(1100 * s_dpi_scale), h = (int)(700 * s_dpi_scale);
    if (w > (work.right - work.left) * 9 / 10) w = (work.right - work.left) * 9 / 10;
    if (h > (work.bottom - work.top) * 9 / 10) h = (work.bottom - work.top) * 9 / 10;
    r->left = work.left + (work.right - work.left - w) / 2;
    r->top = work.top + (work.bottom - work.top - h) / 2;
    r->right = r->left + w;
    r->bottom = r->top + h;
    return false;
}

// Dev (--maximized in a scripted run): the maximized state without activating the window, which SW_SHOWMAXIMIZED
// would. Same geometry as Windows uses: the work area grown by the frame thickness on every side.
static void show_maximized_inactive(HWND hwnd) {
    MONITORINFO mi = { sizeof(mi) };
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    const UINT dpi = GetDpiForWindow(hwnd);
    const int f = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    const RECT& w = mi.rcWork;
    SetWindowLongPtrW(hwnd, GWL_STYLE, GetWindowLongPtrW(hwnd, GWL_STYLE) | WS_MAXIMIZE);
    SetWindowPos(hwnd, nullptr, w.left - f, w.top - f, w.right - w.left + 2 * f, w.bottom - w.top + 2 * f,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static void save_config_now() {
    s_save_at = 0.0;
    if (s_ini_none || !s_ini_path[0]) return;
    config_save(&g_config, s_ini_path);
}

// Dev: PNG of the app window only (PrintWindow, never the screen).
static bool capture_window_png(HWND hwnd, const wchar_t* path) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    HDC wdc = GetDC(hwnd);
    HDC mdc = CreateCompatibleDC(wdc);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(wdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mdc, bmp);
    const BOOL ok = PrintWindow(hwnd, mdc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */);
    SelectObject(mdc, old);
    bool saved = false;
    if (ok && bits) {
        IWICImagingFactory* f = nullptr;
        IWICStream* st = nullptr;
        IWICBitmapEncoder* enc = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
            SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(path, GENERIC_WRITE)) &&
            SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
            SUCCEEDED(frame->SetSize((UINT)w, (UINT)h))) {
            // PrintWindow leaves alpha undefined: make it opaque and write BGRA (PNG's native 32-bit format).
            for (int i = 0; i < w * h; ++i) ((u8*)bits)[i * 4 + 3] = 0xFF;
            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
            saved = SUCCEEDED(frame->SetPixelFormat(&fmt)) && IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA) &&
                    SUCCEEDED(frame->WritePixels((UINT)h, (UINT)w * 4, (UINT)(w * h * 4), (BYTE*)bits)) && SUCCEEDED(frame->Commit()) &&
                    SUCCEEDED(enc->Commit());
        }
        if (frame) frame->Release();
        if (enc) enc->Release();
        if (st) st->Release();
        if (f) f->Release();
    }
    DeleteObject(bmp);
    DeleteDC(mdc);
    ReleaseDC(hwnd, wdc);
    return saved;
}

// ---- keyboard routing ----------------------------------------------------------------------------------

static bool is_user_input(UINT msg) {
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_MOUSELEAVE ||
           msg == WM_NCMOUSEMOVE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_INPUTLANGCHANGE;
}

static bool is_modifier_vk(u32 vk) {
    switch (vk) {
        case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL: case VK_RCONTROL:
        case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_CAPITAL: case VK_NUMLOCK: case VK_SCROLL:
            return true;
    }
    return false;
}

// Shift / Ctrl / Alt at the time of the message being processed. AltGr arrives as LeftCtrl + RightAlt: it types
// text, so it is neither Ctrl nor Alt (a plain Right Alt on layouts without AltGr stays Alt).
static u8 key_mods() {
    u8 m = 0;
    if (GetKeyState(VK_SHIFT) < 0) m |= KMOD_SHIFT;
    if (GetKeyState(VK_CONTROL) < 0) m |= KMOD_CTRL;
    if (GetKeyState(VK_MENU) < 0) m |= KMOD_ALT;
    if (GetKeyState(VK_RMENU) < 0 && GetKeyState(VK_LCONTROL) < 0) m &= (u8)~(KMOD_CTRL | KMOD_ALT);
    return m;
}

// Untrusted input never reaches an admin tab (nor restarts one).
static bool admin_input_refused(const Tab* t) {
    if (!t->admin || app_last_input_trusted()) return false;
    app_note_untrusted_input();
    return true;
}

static bool route_key_inner(const MSG& msg) {
    switch (msg.message) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const u32 vk = (u32)msg.wParam;
            if (is_modifier_vk(vk)) return false;       // ImGui tracks modifiers (Shift+wheel, Alt+drag)
            const u8 mods = key_mods();
            if (mods == KMOD_ALT && (vk == VK_F4 || vk == VK_SPACE)) return false;     // close / window menu
            if (hotkeys_handle(vk, mods)) return true;
            Tab* t = tabs_active();
            if (!t) return false;
            const u32 st = t->state.load();
            if (st == TAB_EXITED || st == TAB_FAILED) {
                if (mods == 0 && vk == VK_RETURN && !admin_input_refused(t)) tabs_restart(t);
                else if (mods == 0 && vk == VK_ESCAPE) tabs_close(t);
                return true;
            }
            if (!tab_is_live(t)) return true;
            if (admin_input_refused(t)) return true;
            return term_view_key(t, vk, mods);
        }
        case WM_CHAR:
        case WM_SYSCHAR: {
            const wchar_t c = (wchar_t)msg.wParam;
            const u8 mods = key_mods();
            if (msg.message == WM_SYSCHAR && c == L' ' && mods == KMOD_ALT) return false;   // Alt+Space: window menu
            if (IS_HIGH_SURROGATE(c)) {
                s_high_surrogate = c;
                return true;
            }
            u32 cp = c;
            if (IS_LOW_SURROGATE(c)) {
                if (!s_high_surrogate) return true;
                cp = 0x10000u + (((u32)s_high_surrogate - 0xD800u) << 10) + ((u32)c - 0xDC00u);
            }
            s_high_surrogate = 0;
            Tab* t = tabs_active();
            if (t && tab_is_live(t) && !admin_input_refused(t)) term_view_char(t, cp, mods);
            return true;
        }
        case WM_DEADCHAR:
        case WM_SYSDEADCHAR:
            return true;
    }
    return false;
}

// Keyboard messages while the terminal has focus: app hotkeys first, then the terminal; never ImGui. Returns true
// when the message was consumed (the caller then skips TranslateMessage / DispatchMessage, so no duplicate WM_CHAR).
static bool route_key_message(const MSG& msg) {
    if (msg.hwnd != s_hwnd || !s_term_keys) return false;
    const bool in = s_in_input, trusted = s_input_trusted;
    s_in_input = true;
    s_input_trusted = message_trusted(msg.message);
    const bool r = route_key_inner(msg);
    s_in_input = in;
    s_input_trusted = trusted;
    return r;
}

static bool chars_pending() {
    MSG m;
    return PeekMessageW(&m, s_hwnd, WM_CHAR, WM_DEADCHAR, PM_NOREMOVE | PM_NOYIELD) ||
           PeekMessageW(&m, s_hwnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_NOREMOVE | PM_NOYIELD);
}

// One queued message: the terminal's key routing, else TranslateMessage + DispatchMessage. The character messages
// TranslateMessage posts for a trusted key message are handled right away, credited with its trust (whatever
// source Windows reports for them); character messages that were already queued before don't get the credit.
static void dispatch_message(MSG& msg) {
    if (!s_dev.scripted && route_key_message(msg)) return;      // scripted runs: wnd_proc drops all user input
    const UINT m = msg.message;
    const bool key = msg.hwnd == s_hwnd && (m == WM_KEYDOWN || m == WM_KEYUP || m == WM_SYSKEYDOWN || m == WM_SYSKEYUP);
    const bool credit = key && message_trusted(m) && !chars_pending();
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
    if (!credit) return;
    MSG c;
    while (PeekMessageW(&c, s_hwnd, WM_CHAR, WM_DEADCHAR, PM_REMOVE | PM_NOYIELD) ||
           PeekMessageW(&c, s_hwnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_REMOVE | PM_NOYIELD)) {
        s_char_credit = true;
        if (s_dev.scripted || !route_key_message(c)) DispatchMessageW(&c);
        s_char_credit = false;
    }
}

// ImGui_ImplWin32_ProcessKeyEventsWorkarounds() only reconciles Left/Right Shift and Win. Release any modifier ImGui
// still considers down when Win32 reports it physically up, so a missed WM_KEYUP (global hotkeys, modal loops) can't
// leave Ctrl / Shift / Alt stuck.
static void sync_modifier_keys() {
    if (s_dev.scripted) return;
    ImGuiIO& io = ImGui::GetIO();
    auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    const bool lctrl = down(VK_LCONTROL), rctrl = down(VK_RCONTROL), ctrl = lctrl || rctrl || down(VK_CONTROL);
    const bool lshift = down(VK_LSHIFT), rshift = down(VK_RSHIFT), shift = lshift || rshift || down(VK_SHIFT);
    const bool lalt = down(VK_LMENU), ralt = down(VK_RMENU), alt = lalt || ralt || down(VK_MENU);
    const bool lwin = down(VK_LWIN), rwin = down(VK_RWIN), super = lwin || rwin;
    if (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) && !lctrl) io.AddKeyEvent(ImGuiKey_LeftCtrl, false);
    if (ImGui::IsKeyDown(ImGuiKey_RightCtrl) && !rctrl) io.AddKeyEvent(ImGuiKey_RightCtrl, false);
    if (ImGui::IsKeyDown(ImGuiKey_LeftShift) && !lshift) io.AddKeyEvent(ImGuiKey_LeftShift, false);
    if (ImGui::IsKeyDown(ImGuiKey_RightShift) && !rshift) io.AddKeyEvent(ImGuiKey_RightShift, false);
    if (ImGui::IsKeyDown(ImGuiKey_LeftAlt) && !lalt) io.AddKeyEvent(ImGuiKey_LeftAlt, false);
    if (ImGui::IsKeyDown(ImGuiKey_RightAlt) && !ralt) io.AddKeyEvent(ImGuiKey_RightAlt, false);
    if (ImGui::IsKeyDown(ImGuiKey_LeftSuper) && !lwin) io.AddKeyEvent(ImGuiKey_LeftSuper, false);
    if (ImGui::IsKeyDown(ImGuiKey_RightSuper) && !rwin) io.AddKeyEvent(ImGuiKey_RightSuper, false);
    if (io.KeyCtrl && !ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, false);
    if (io.KeyShift && !shift) io.AddKeyEvent(ImGuiMod_Shift, false);
    if (io.KeyAlt && !alt) io.AddKeyEvent(ImGuiMod_Alt, false);
    if (io.KeySuper && !super) io.AddKeyEvent(ImGuiMod_Super, false);
}

// WM_DPICHANGED's suggested rect when it looks sane (lp 0: not to be trusted), else the current rect scaled; null
// when maximized (Windows places it).
static const RECT* dpi_suggested_rect(HWND hwnd, LPARAM lp, f32 old_scale, f32 new_scale, RECT* own) {
    if (lp) {
        const RECT* r = (const RECT*)lp;
        const LONG w = r->right - r->left, h = r->bottom - r->top;
        if (w > 0 && h > 0 && w < 65536 && h < 65536 && MonitorFromRect(r, MONITOR_DEFAULTTONULL)) return r;
    }
    if (IsZoomed(hwnd) || !GetWindowRect(hwnd, own) || old_scale <= 0.0f) return nullptr;
    const f32 k = new_scale / old_scale;
    own->right = own->left + (LONG)((f32)(own->right - own->left) * k + 0.5f);
    own->bottom = own->top + (LONG)((f32)(own->bottom - own->top) * k + 0.5f);
    return own;
}

// Mouse-move position for ImGui: the real cursor (client or screen coordinates as the message has them), so a
// posted move can't put ImGui's mouse over something the next real click would hit.
static LPARAM real_cursor_lparam(HWND hwnd, UINT msg) {
    POINT pt = {};
    GetCursorPos(&pt);
    if (msg == WM_MOUSEMOVE) ScreenToClient(hwnd, &pt);
    return MAKELPARAM((i16)pt.x, (i16)pt.y);
}

static LRESULT wnd_proc_inner(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!is_action_input(msg)) return wnd_proc_inner(hwnd, msg, wp, lp);
    const bool in = s_in_input, trusted = s_input_trusted;
    s_in_input = true;
    s_input_trusted = message_trusted(msg);
    if (!s_input_trusted) {
        if (msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE) lp = real_cursor_lparam(hwnd, msg);
        else s_taint_pending = true;
    }
    const LRESULT r = wnd_proc_inner(hwnd, msg, wp, lp);
    s_in_input = in;
    s_input_trusted = trusted;
    return r;
}

static LRESULT wnd_proc_inner(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (s_dev.scripted && is_user_input(msg)) return DefWindowProcW(hwnd, msg, wp, lp);
    // Ctrl+wheel zooms the terminal font instead of scrolling (before ImGui sees the wheel).
    if (msg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL)) {
        app_zoom(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1);
        return 0;
    }
    if (msg == WM_KILLFOCUS && ImGui::GetCurrentContext()) {
        // Clear held keys / buttons right away (modal dialogs and focus bounces otherwise leave Ctrl stuck).
        ImGuiIO& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
        s_high_surrogate = 0;
    }
    if ((msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) && ImGui::GetCurrentContext()) {
        POINT pt = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
        ScreenToClient(hwnd, &pt);
        ImGui::GetIO().AddMousePosEvent((f32)pt.x, (f32)pt.y);
    }
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    // Frame + caption (titlebar.cpp). ImGui's handler above already saw WM_NCMOUSEMOVE (mouse position, leave
    // tracking); caption clicks never reach ImGui (it handles no WM_NC*BUTTON* messages).
    if (LRESULT r; titlebar_wnd_proc(hwnd, msg, wp, lp, &r)) return r;
    switch (msg) {
        case WM_APP_WAKE:
            return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) { s_gfx.resize_w = LOWORD(lp); s_gfx.resize_h = HIWORD(lp); }
            return 0;
        case WM_GETMINMAXINFO: {
            MINMAXINFO* mmi = (MINMAXINFO*)lp;
            mmi->ptMinTrackSize.x = (LONG)(360 * chrome_scale());     // the title row: tabs, +, gear, caption buttons
            mmi->ptMinTrackSize.y = (LONG)(200 * chrome_scale());
            return 0;
        }
        case WM_DPICHANGED: {
            // Sent by the system from this thread (a posted copy is dropped in the loop). A copy sent from another
            // thread / process is answered from the window's real DPI and rect, never from wp / lp.
            const bool foreign = (InSendMessageEx(nullptr) & ISMEX_SEND) != 0;
            UINT dpi = foreign ? 0 : HIWORD(wp);
            if (dpi < 48 || dpi > 960) dpi = GetDpiForWindow(hwnd);
            const f32 old_scale = s_dpi_scale;
            s_dpi_scale = dpi / 96.0f;
            s_dpi_changed = true;
            RECT own;
            if (const RECT* r = dpi_suggested_rect(hwnd, foreign ? 0 : lp, old_scale, s_dpi_scale, &own))
                SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            update_window_icons(hwnd);
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (lp && wcscmp((const wchar_t*)lp, L"ImmersiveColorSet") == 0) theme_system_changed();
            break;
        case WM_SYSCOMMAND:
            // Alt alone / F10 must not enter the (nonexistent) menu bar; Alt+Space still opens the window menu.
            if ((wp & 0xfff0) == SC_KEYMENU && lp != L' ') return 0;
            break;
        case WM_CLOSE:
            save_placement();
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---- frame ---------------------------------------------------------------------------------------------

static ImGuiWindow* s_main_window;

static void draw_frame() {
    titlebar_begin_frame();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoNavFocus;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, g_pal.page);
    ImGui::Begin("##main", nullptr, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    s_main_window = ImGui::GetCurrentWindow();

    tabbar_draw();      // the title row
    Tab* t = tabs_active();
    if (t) {
        ImGui::SetCursorPosX(0.0f);
        term_view_draw(t, s_term_keys && app_window_active());
    } else {
        const char* hint = "No tabs. Ctrl+Shift+T opens the default shell.";
        const ImVec2 avail = ImGui::GetContentRegionAvail(), size = ImGui::CalcTextSize(hint);
        ImGui::SetCursorPos(ImVec2((avail.x - size.x) * 0.5f, ImGui::GetCursorPosY() + avail.y * 0.4f));
        ImGui::TextDisabled("%s", hint);
    }
    tabbar_draw_overlays();
    ImGui::End();

    settings_ui_draw();
    newtab_dialog_draw();

    // Dev: --open <what> once the start-up tab has settled (its shell title sets the tab width, which moves "+"):
    // 1 s after start and at least the third frame (the tab bar has its rects by then).
    static const f64 s_dev_t0 = timer_now();
    if (s_dev.open[0] && ++s_dev.frames >= 3 && timer_now() - s_dev_t0 >= 1.0) {
        if (!strcmp(s_dev.open, "menu")) tabbar_open_newtab_menu();
        else if (!strcmp(s_dev.open, "dialog")) newtab_dialog_open();
        else if (!strcmp(s_dev.open, "settings")) settings_ui_open(SETTINGS_GENERAL);
        else if (!strcmp(s_dev.open, "settings-startup")) settings_ui_open(SETTINGS_STARTUP);
        else if (!strcmp(s_dev.open, "settings-bookmarks")) settings_ui_open(SETTINGS_BOOKMARKS);
        else if (!strcmp(s_dev.open, "settings-profiles")) settings_ui_open(SETTINGS_PROFILES);
        else if (!strcmp(s_dev.open, "settings-appearance")) settings_ui_open(SETTINGS_APPEARANCE);
        else if (!strcmp(s_dev.open, "tabmenu")) tabbar_open_context_menu();
        else if (!strcmp(s_dev.open, "rename")) tabbar_open_rename();
        s_dev.open[0] = 0;
        s_dev.settle = 8;       // auto-sized windows / children take a few frames to appear and fit
    } else if (s_dev.open[0]) {
        app_wake_in(0.05);      // the loop sleeps when idle
    }
    if (s_dev.settle && --s_dev.settle) app_wake_in(0.02);
    titlebar_end_frame(s_main_window);

    // Who gets the keyboard until the next frame: the terminal when the main window (or its tab strip) is focused,
    // no popup / modal is open and no text field is active.
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool main_focused = !g.NavWindow || g.NavWindow->RootWindow == s_main_window;
    s_term_keys = tabs_active() && main_focused && !settings_ui_has_focus() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup) &&
                  !ImGui::GetIO().WantTextInput;
}

// ---- dev flags -----------------------------------------------------------------------------------------

// --type text: \r \n \t \e \\ escapes.
static void decode_type_text(const char* s) {
    u32 n = 0;
    for (; *s && n + 1 < sizeof(s_dev.type_text); ++s) {
        char c = *s;
        if (c == '\\' && s[1]) {
            ++s;
            switch (*s) {
                case 'r': c = '\r'; break;
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'e': c = 0x1B; break;
                case '\\': c = '\\'; break;
                default: s_dev.type_text[n++] = '\\'; c = *s; break;
            }
            if (n + 1 >= sizeof(s_dev.type_text)) break;
        }
        s_dev.type_text[n++] = c;
    }
    s_dev.type_text[n] = 0;
    s_dev.type_len = n;
}

// Timers that don't need a frame: --type, --exit-after, the debounced config save. A --shot that is due first
// gets its frame (unless the window can't be drawn), then the exit happens on the next pass.
static void tick_timers(f64 now, bool occluded) {
    if (s_dev.type_len) {
        Tab* t = tabs_find(s_dev.type_tab);
        if (!t || t->admin || (t->state.load() != TAB_STARTING && t->state.load() != TAB_RUNNING)) {
            s_dev.type_len = 0;     // the tab is gone, its process ended, or it is an admin tab (never typed into)
        } else if (t->state.load() == TAB_RUNNING && t->had_output.load()) {
            if (s_dev.type_at == 0.0) {
                s_dev.type_at = now + 0.3;
            } else if (now >= s_dev.type_at) {
                if (tab_is_live(t)) pty_write(t->pty, s_dev.type_text, s_dev.type_len);
                s_dev.type_len = 0;
                s_dev.type_at = 0.0;
            }
        }
    }
    if (s_dev.exit_at != 0.0 && now >= s_dev.exit_at && (s_dev.shot_at == 0.0 || s_dev.shot_at > now || occluded)) s_quit = true;
    if (s_save_at != 0.0 && now >= s_save_at) save_config_now();
}

static f64 earliest(f64 a, f64 b) { return a == 0.0 ? b : b == 0.0 ? a : (a < b ? a : b); }

// ---- entry ---------------------------------------------------------------------------------------------

namespace {
struct StartTab {
    char profile[CFG_ID_MAX];
    bool admin, admin_given;
    char dir[CFG_PATH_MAX];
};
}  // namespace

// Dev flags (DESIGN.md §9) only work with SANE_TERM_DEV=1 in the environment; otherwise they are ignored.
static bool s_dev_env;

static bool dev_env() {
    wchar_t v[8];
    const DWORD n = GetEnvironmentVariableW(L"SANE_TERM_DEV", v, ARRAY_COUNT(v));
    return n > 0 && n < ARRAY_COUNT(v) && !wcscmp(v, L"1");
}

// Dev-only flags and whether they take a value.
static bool is_dev_flag(const wchar_t* a, bool* takes_value) {
    static const wchar_t* const VALUE[] = { L"--type", L"--shot", L"--after", L"--exit-after", L"--open", L"--tabs", L"--fake-admin" };
    *takes_value = true;
    for (const wchar_t* f : VALUE)
        if (!wcscmp(a, f)) return true;
    *takes_value = false;
    return !wcscmp(a, L"--look-active");
}

// Absolute path; false when it can't be made or doesn't fit (never a silent fallback to something else).
static bool full_path(const wchar_t* in, wchar_t* out, u32 cap) {
    const DWORD n = GetFullPathNameW(in, cap, out, nullptr);
    if (n > 0 && n < cap) return true;
    out[0] = 0;
    return false;
}

// Start-up failure: a message box, or in dev runs a line on the parent's console (scripts don't hang on a box).
static int fail_start(const wchar_t* text) {
    if (s_dev_env) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            DWORD n = 0;
            HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
            WriteConsoleW(err, L"sane-term: ", 11, &n, nullptr);
            WriteConsoleW(err, text, (DWORD)wcslen(text), &n, nullptr);
            WriteConsoleW(err, L"\r\n", 2, &n, nullptr);
        }
    } else {
        MessageBoxW(nullptr, text, L"sane-term", MB_ICONERROR);
    }
    return 2;
}

// Returns null, or the error text for fail_start.
static const wchar_t* parse_args(int argc, wchar_t** argv, StartTab* st) {
    auto ms_arg = [](const wchar_t* s) { return _wtoi(s) > 0 ? _wtoi(s) / 1000.0 : 0.0; };
    f64 after = 1.0, exit_after = 0.0;
    bool shot = false;
    for (int i = 1; i < argc; ++i) {
        const wchar_t* a = argv[i];
        const bool has_value = i + 1 < argc;
        bool dev_value = false;
        if (!s_dev_env && is_dev_flag(a, &dev_value)) {
            if (dev_value && has_value) ++i;
            continue;
        }
        if (!wcscmp(a, L"--ini") && has_value) {
            ++i;
            if (!_wcsicmp(argv[i], L"none")) s_ini_none = true;
            else if (!full_path(argv[i], s_ini_path, ARRAY_COUNT(s_ini_path))) return L"--ini: invalid or too long path.";
        } else if (!wcscmp(a, L"--type") && has_value) {
            char text[sizeof(s_dev.type_text)];
            utf8_from_wide(text, sizeof(text), argv[++i]);
            decode_type_text(text);
        } else if (!wcscmp(a, L"--shot") && has_value) {
            if (!full_path(argv[++i], s_dev.shot_path, ARRAY_COUNT(s_dev.shot_path))) return L"--shot: invalid or too long path.";
            shot = true;
        } else if (!wcscmp(a, L"--after") && has_value) {
            after = ms_arg(argv[++i]);
        } else if (!wcscmp(a, L"--exit-after") && has_value) {
            exit_after = ms_arg(argv[++i]);
            if (exit_after == 0.0) exit_after = 0.001;
        } else if (!wcscmp(a, L"--profile") && has_value) {
            utf8_from_wide(st->profile, sizeof(st->profile), argv[++i]);
        } else if (!wcscmp(a, L"--admin")) {
            st->admin = st->admin_given = true;
        } else if (!wcscmp(a, L"--dir") && has_value) {
            // Absolute now: the working directory changes right after parsing. %VARS% are expanded later.
            const wchar_t* d = argv[++i];
            wchar_t full[CFG_PATH_MAX];
            if (!wcschr(d, L'%')) {
                if (!full_path(d, full, ARRAY_COUNT(full))) return L"--dir: invalid or too long path.";
                d = full;
            }
            utf8_from_wide(st->dir, sizeof(st->dir), d);
        } else if (!wcscmp(a, L"--open") && has_value) {
            utf8_from_wide(s_dev.open, sizeof(s_dev.open), argv[++i]);
        } else if (!wcscmp(a, L"--maximized")) {
            s_dev.maximized = true;
        } else if (!wcscmp(a, L"--theme") && has_value) {
            utf8_from_wide(s_dev.theme, sizeof(s_dev.theme), argv[++i]);
        } else if (!wcscmp(a, L"--tabs") && has_value) {
            const int n = _wtoi(argv[++i]);
            s_dev.extra_tabs = n > 0 ? (u32)(n < (int)TAB_MAX ? n : (int)TAB_MAX) : 0;
        } else if (!wcscmp(a, L"--fake-admin") && has_value) {
            const int n = _wtoi(argv[++i]);
            s_dev.fake_admin = n > 0 ? (u32)n : 0;
        } else if (!wcscmp(a, L"--look-active")) {
            s_dev.look_active = true;
        }
    }
    const f64 t0 = timer_now();
    if (shot) s_dev.shot_at = t0 + after;
    if (exit_after > 0.0) s_dev.exit_at = t0 + exit_after;
    s_dev.scripted = shot || exit_after > 0.0;
    if (!s_dev.scripted) s_dev.look_active = false;
    return nullptr;
}

// The process's working directory is never the launch directory (security review CFG-3): children with a bare
// program name would otherwise be searched there, and tabs without a valid directory would start there.
// The GUI: the user's profile folder. The broker (runs elevated): System32.
static void set_safe_cwd(bool broker) {
    wchar_t dir[MAX_PATH];
    if (!broker) {
        PWSTR home = nullptr;
        static const GUID PROFILE = { 0x5E6C858F, 0x0E22, 0x4760, { 0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73 } };    // FOLDERID_Profile
        const bool ok = SUCCEEDED(SHGetKnownFolderPath(PROFILE, KF_FLAG_DEFAULT, nullptr, &home)) && home &&
                        SetCurrentDirectoryW(home);
        CoTaskMemFree(home);
        if (ok) return;
    }
    const UINT n = GetSystemDirectoryW(dir, ARRAY_COUNT(dir));
    if (n > 0 && n < ARRAY_COUNT(dir)) SetCurrentDirectoryW(dir);
}

// The configured start-up tabs in order (unknown profile → the default one), the first one active. Returns it, or
// null when none could be opened.
static Tab* open_startup_tabs() {
    Tab* first = nullptr;
    for (u32 i = 0; i < g_config.startup_count && i < STARTUP_TAB_MAX; ++i) {
        const StartupTab* s = &g_config.startup_tabs[i];
        const Profile* p = profiles_find(&g_profiles, s->profile);
        if (!p) p = profiles_default(&g_profiles, &g_config);
        Tab* t = tabs_open(p, s->admin, s->dir);
        if (!first) first = t;
    }
    tabs_activate(first);
    return first;
}

// Command line (--profile / --admin / --dir: one tab) > the configured start-up tabs > one default tab.
static void open_start_tabs(const StartTab* st) {
    Tab* t = nullptr;
    if (st->profile[0] || st->admin_given || st->dir[0]) {
        const Profile* p = st->profile[0] ? profiles_find(&g_profiles, st->profile) : nullptr;
        if (!p) p = profiles_default(&g_profiles, &g_config);
        t = tabs_open(p, st->admin_given ? st->admin : g_config.default_admin, st->dir);
    } else if (g_config.startup_count) {
        t = open_startup_tabs();
        if (!t) t = tabs_open_default();
    } else {
        t = tabs_open_default();
    }
    if (t) s_dev.type_tab = t->id;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    harden_dll_search();
    harden_process();
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        if (!wcscmp(argv[i], L"--pty-broker")) {
            set_safe_cwd(true);
            return pty_broker_main(argc, argv);
        }
    }

    s_dev_env = dev_env();
    static StartTab start;      // big: not on the stack
    const wchar_t* arg_error = argv ? parse_args(argc, argv, &start) : nullptr;
    if (argv) LocalFree(argv);
    if (arg_error) return fail_start(arg_error);
    set_safe_cwd(false);

    ImGui_ImplWin32_EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    s_elevated = pty_process_elevated();

    // Config: --ini <file> | none, else the default location.
    if (s_ini_none) {
        config_defaults(&g_config);
    } else {
        if (!s_ini_path[0]) config_default_path(s_ini_path, ARRAY_COUNT(s_ini_path));
        if (s_ini_path[0]) config_load(&g_config, s_ini_path);
        else config_defaults(&g_config);
    }
    // An ignored portable ini (untrusted location / downloaded) or a config moved aside as unreadable (CFG-7, CFG-8).
    if (const char* note = config_portable_note()) tabbar_notify(note, 10.0);
    if (s_dev.theme[0]) str_copy(g_config.theme, sizeof(g_config.theme), s_dev.theme);
    profiles_build(&g_profiles, &g_config);
    theme_set(g_config.theme);
    theme_take_change();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    // Ctrl+Tab is a tab hotkey, not ImGui's window switcher.
    ImGui::GetCurrentContext()->ConfigNavWindowingKeyNext = 0;
    ImGui::GetCurrentContext()->ConfigNavWindowingKeyPrev = 0;

    s_dpi_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
    f32 bg[3];
    theme_bg_rgb(bg);
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, wnd_proc, 0, 0, inst, nullptr, LoadCursorW(nullptr, IDC_ARROW),
                       CreateSolidBrush(to_colorref(bg)), nullptr, L"sane-term", nullptr };
    const UINT class_dpi = (UINT)(s_dpi_scale * 96.0f + 0.5f);
    wc.hIcon = load_app_icon(SM_CXICON, class_dpi);
    wc.hIconSm = load_app_icon(SM_CXSMICON, class_dpi);
    RegisterClassExW(&wc);
    RECT rect;
    bool maximized = false;
    const bool use_placement = initial_rect(&rect, &maximized);
    s_hwnd = CreateWindowW(wc.lpszClassName, L"sane-term", WS_OVERLAPPEDWINDOW, rect.left, rect.top, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, inst, nullptr);
    if (!s_hwnd || !create_device(s_hwnd)) return fail_start(L"Failed to create a Direct3D 11 device.");
    update_window_icons(s_hwnd);
    style_window(s_hwnd);
    titlebar_init(s_hwnd, s_dev.scripted);
    if (s_dev.maximized) maximized = true;
    // A scripted run (--shot / --exit-after) doesn't take the focus from the user.
    if (s_dev.scripted && maximized) {
        ShowWindow(s_hwnd, SW_SHOWNOACTIVATE);
        show_maximized_inactive(s_hwnd);
    } else if (use_placement || maximized) {
        WINDOWPLACEMENT wp = { sizeof(wp) };
        GetWindowPlacement(s_hwnd, &wp);
        if (use_placement) wp.rcNormalPosition = rect;
        wp.showCmd = s_dev.scripted ? SW_SHOWNOACTIVATE : maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        SetWindowPlacement(s_hwnd, &wp);
    } else {
        ShowWindow(s_hwnd, s_dev.scripted ? SW_SHOWNOACTIVATE : SW_SHOWDEFAULT);
    }
    if (!s_dev.scripted && !IsIconic(s_hwnd)) SetForegroundWindow(s_hwnd);
    UpdateWindow(s_hwnd);

    s_dpi_scale = ImGui_ImplWin32_GetDpiScaleForHwnd(s_hwnd);
    s_dpi_changed = false;
    theme_apply_style(chrome_scale());
    // The DX11 backend compiles its shaders here (D3DCompile); without them every frame would crash.
    if (!ImGui_ImplWin32_Init(s_hwnd) || !ImGui_ImplDX11_Init(s_gfx.device, s_gfx.ctx) || !ImGui_ImplDX11_CreateDeviceObjects()) {
        ShowWindow(s_hwnd, SW_HIDE);
        return fail_start(L"Direct3D 11 initialization failed (shader compiler d3dcompiler_47.dll).");
    }
    theme_load_fonts();
    io.FontDefault = g_fonts.regular;

    // Start-up admin tabs (command line, [StartupTab] Admin=1, default admin) wait for a click / Enter before the
    // UAC prompt (security review BRK-2): nothing outside the window can make it ask for elevation.
    g_defer_elevation = true;
    open_start_tabs(&start);
    for (u32 i = 0; i < s_dev.extra_tabs; ++i) tabs_open_default();
    g_defer_elevation = false;
    // Dev (screenshots of the admin marker): only in scripted runs, which ignore input, so the flag is never acted on.
    if (s_dev.scripted && s_dev.fake_admin && s_dev.fake_admin <= tabs_count()) tabs_at(s_dev.fake_admin - 1)->admin = true;
    update_title();

    // Frame pacing: frames at vsync while there is user input (and for a second after it, for hover delays and
    // animations); otherwise one frame per wake-up (pty output via WM_APP_WAKE, app_wake_in deadlines) and sleep in
    // MsgWaitForMultipleObjectsEx in between. Nothing here spins: every deadline is either served or dropped.
    f64 last_input = timer_now();
    while (!s_quit) {
        bool woke = false;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                s_quit = true;
                break;
            }
            if (msg.message == WM_APP_WAKE && msg.hwnd == s_hwnd) {
                woke = true;
                continue;
            }
            if (msg.message == WM_DPICHANGED) continue;     // only ever sent by the system; a posted one is forged
            dispatch_message(msg);
            last_input = timer_now();
        }
        s_wake_posted = false;      // output fed after this point posts a new wake-up
        if (s_quit) break;
        tabs_poll();
        const bool minimized = IsIconic(s_hwnd) != 0;
        const bool occluded = minimized ||
                              (s_gfx.occluded && s_gfx.swapchain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED);
        f64 now = timer_now();
        tick_timers(now, occluded);
        if (s_quit) break;
        if (occluded && s_wake_at != 0.0 && now >= s_wake_at) s_wake_at = 0.0;     // nothing to show
        const bool redraw_due = (s_wake_at != 0.0 && now >= s_wake_at) || (s_dev.shot_at != 0.0 && now >= s_dev.shot_at);
        if (occluded || (!woke && !redraw_due && now - last_input > 1.0) || s_pick.pending) {
            if (s_pick.pending && !occluded) {
                run_folder_pick();
                last_input = timer_now();
                continue;
            }
            f64 deadline = earliest(s_save_at, earliest(s_dev.exit_at, s_dev.type_at));
            if (!occluded) deadline = earliest(deadline, earliest(s_wake_at, s_dev.shot_at));
            DWORD timeout = INFINITE;
            if (deadline != 0.0) timeout = deadline > now ? (DWORD)ceil((deadline - now) * 1000.0) : 0;
            if (occluded && !minimized && timeout > 250) timeout = 250;     // un-occlusion sends no message
            MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }

        if (s_wake_at != 0.0 && now >= s_wake_at) s_wake_at = 0.0;
        s_gfx.occluded = false;
        // DPI, theme or interface zoom changed: rebuild the style between frames.
        if (s_dpi_changed || theme_take_change() || chrome_scale() != theme_scale()) {
            theme_apply_style(chrome_scale());
            style_window(s_hwnd);
            s_dpi_changed = false;
        }
        if (s_gfx.resize_w && s_gfx.resize_h) {
            release_rtv();
            s_gfx.swapchain->ResizeBuffers(0, s_gfx.resize_w, s_gfx.resize_h, DXGI_FORMAT_UNKNOWN, 0);
            s_gfx.resize_w = s_gfx.resize_h = 0;
            create_rtv();
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        sync_modifier_keys();
        s_frame_taint = s_taint_pending;
        ImGui::NewFrame();
        if (ImGui::GetCurrentContext()->InputEventsQueue.Size == 0) s_taint_pending = false;     // all consumed
        draw_frame();
        ImGui::Render();
        f32 clear[4] = { 0, 0, 0, 1 };
        theme_bg_rgb(clear);
        s_gfx.ctx->OMSetRenderTargets(1, &s_gfx.rtv, nullptr);
        s_gfx.ctx->ClearRenderTargetView(s_gfx.rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        s_gfx.occluded = s_gfx.swapchain->Present(1, 0) == DXGI_STATUS_OCCLUDED;
        update_title();
        if (s_dev.shot_at != 0.0 && timer_now() >= s_dev.shot_at) {
            capture_window_png(s_hwnd, s_dev.shot_path);
            s_dev.shot_at = 0.0;
        }
        // Modal OS dialogs run outside the ImGui frame (they pump messages into wnd_proc).
        if (s_pick.pending) {
            run_folder_pick();
            last_input = timer_now();
        }
    }

    if (IsWindow(s_hwnd)) {
        save_placement();
        ShowWindow(s_hwnd, SW_HIDE);
    }
    save_config_now();
    tabs_close_all();       // joins the pty threads before anything they touch goes away
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device();
    if (IsWindow(s_hwnd)) DestroyWindow(s_hwnd);
    s_hwnd = nullptr;
    UnregisterClassW(wc.lpszClassName, inst);
    CoUninitialize();
    return 0;
}
