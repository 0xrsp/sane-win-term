// sane-term.exe: the standalone host of the terminal library (sane_term.h, DESIGN.md §13). Win32 window with our own
// title bar (titlebar.cpp, the tab strip is its row) + D3D11 swapchain + Dear ImGui loop, idle when nothing
// happens, window placement, the app's theme / interface zoom, dev flags (§9). Modeled on peregrine-decomp
// src/app/main_gui.cpp.
#include "sane_term.h"
#include "app/titlebar.h"
#include "app/update_ui.h"
#include "zc/appdirs.h"
#include "zc/capture.h"
#include "zc/gfx.h"
#include "zc/harden.h"
#include "zc/placement.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "zc/wake.h"
#include "zc/win_style.h"
#include "ui/host.h"
#include "ui/hotkeys.h"
#include "ui/newtab_ui.h"
#include "ui/settings_ui.h"
#include "ui/tabs.h"
#include "ui/theme.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "pty/pty.h"
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace sane {

namespace {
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

static Gfx s_gfx;
static HWND s_hwnd;
static f32 s_dpi_scale = 1.0f;
static bool s_dpi_changed;
static WindowIcons s_icons;
static bool s_quit;
static bool s_elevated;             // this process runs as administrator

static wchar_t s_ini_path[MAX_PATH];
static bool s_ini_none;             // --ini none: defaults, never saved

static DevFlags s_dev;
static wchar_t s_title[512];

// Interface zoom (Settings → Appearance), clamped like the ini value.
static f32 ui_zoom() {
    const f32 z = g_config.ui_scale;
    if (z != z) return 1.0f;    // NaN
    return z < 0.75f ? 0.75f : z > 2.0f ? 2.0f : z;
}

// The UI chrome scale (theme_apply_style): DPI × interface zoom. The terminal text uses the DPI only.
static f32 chrome_scale() { return s_dpi_scale * ui_zoom(); }

// ---- host callbacks (sane_term.h: Host) ----------------------------------------------------------------

static f32 host_dpi_scale() { return s_dpi_scale; }
static bool host_window_active() { return s_hwnd && (GetForegroundWindow() == s_hwnd || s_dev.look_active); }

// The last tab closed: the window closes after the current frame.
static void host_quit() {
    s_quit = true;
    ::app_wake();
}

// ---- window --------------------------------------------------------------------------------------------

// DWM dark mode (window border, system menu) matching the theme, and the class brush that fills the window before
// the first frame / while resizing. The caption is ours (titlebar.cpp).
static void style_window(HWND hwnd) {
    f32 bg[3];
    theme_bg_rgb(bg);
    style_title_bar(hwnd, theme_is_dark(), nullptr, nullptr);
    set_class_background(hwnd, bg);
}

// "<active tab title> - sane-term", "Administrator: ..." when elevated. Only set when it changed.
static void update_title() {
    char tab[256] = {};
    active_title(tab, sizeof(tab));
    char title[400];
    snprintf(title, sizeof(title), "%s%s%ssane-term", s_elevated ? "Administrator: " : "", tab, tab[0] ? " - " : "");
    wchar_t w[512];
    wide_from_utf8_trunc(w, ARRAY_COUNT(w), title);
    if (wcscmp(w, s_title) != 0) {
        wcsncpy_s(s_title, w, _TRUNCATE);
        SetWindowTextW(s_hwnd, s_title);
    }
}

// Main window placement ⇄ g_config (normal rectangle + maximized).
static WinPlacement saved_placement() {
    WinPlacement p = {};
    p.valid = g_config.has_placement;
    p.x = g_config.win_x;
    p.y = g_config.win_y;
    p.w = g_config.win_w;
    p.h = g_config.win_h;
    p.maximized = g_config.maximized;
    return p;
}

static void save_window_placement() {
    WinPlacement p = {};
    if (!s_hwnd || !save_placement(s_hwnd, &p)) return;
    g_config.has_placement = true;
    g_config.win_x = p.x;
    g_config.win_y = p.y;
    g_config.win_w = p.w;
    g_config.win_h = p.h;
    g_config.maximized = p.maximized;
}

// ---- input ---------------------------------------------------------------------------------------------

// Inside the library's input-trust wrapper (sane::wnd_proc, which also replaces an untrusted mouse move's position).
static intptr_t wnd_proc_inner(void* hwnd_, uint32_t msg, uintptr_t wp, intptr_t lp) {
    const HWND hwnd = (HWND)hwnd_;
    if (s_dev.scripted && is_user_input(msg)) return DefWindowProcW(hwnd, msg, wp, lp);
    // Ctrl+wheel zooms the terminal font instead of scrolling (before ImGui sees the wheel).
    if (const i32 steps = win_ctrl_wheel_steps(msg, wp)) {
        zoom_font(steps);
        return 0;
    }
    if (msg == WM_KILLFOCUS && ImGui::GetCurrentContext()) {
        win_clear_imgui_input();    // modal dialogs and focus bounces otherwise leave Ctrl stuck
        focus_lost();
    }
    win_wheel_mouse_pos(hwnd, msg, lp);
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    // Frame + caption (titlebar.cpp). ImGui's handler above already saw WM_NCMOUSEMOVE (mouse position, leave
    // tracking); caption clicks never reach ImGui (it handles no WM_NC*BUTTON* messages).
    if (LRESULT r; titlebar_wnd_proc(hwnd, msg, wp, lp, &r)) return r;
    switch (msg) {
        case WM_APP_WAKE:
            return 0;
        case WM_SIZE:
            gfx_on_size(&s_gfx, wp, lp);
            return 0;
        case WM_GETMINMAXINFO:
            win_min_track_size(lp, 360, 200, chrome_scale());     // the title row: tabs, +, gear, caption buttons
            return 0;
        case WM_DPICHANGED:
            // Sent by the system from this thread (a posted copy is dropped in the loop); a copy sent from another
            // thread / process is answered from the window's real DPI and rect, never from wp / lp.
            s_dpi_scale = win_dpi_changed(hwnd, wp, lp, s_dpi_scale);
            s_dpi_changed = true;
            update_window_icons(hwnd, &s_icons, nullptr, MAKEINTRESOURCEW(1));
            return 0;
        case WM_SETTINGCHANGE:
            if (win_is_theme_change(msg, lp)) theme_system_changed();
            break;
        case WM_SYSCOMMAND:
            // Alt alone / F10 must not enter the (nonexistent) menu bar; Alt+Space still opens the window menu.
            if (win_suppress_keymenu(wp, lp)) return 0;
            break;
        case WM_CLOSE:
            save_window_placement();
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT WINAPI main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) { return wnd_proc(hwnd, msg, wp, lp, wnd_proc_inner); }

// ---- frame ---------------------------------------------------------------------------------------------

static ImGuiWindow* s_main_window;
static const TitleRow s_title_row = { titlebar_height, titlebar_buttons_width, titlebar_add_item, titlebar_draw };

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
    panel_draw(&s_title_row);       // the title row (tab strip + caption buttons), the active terminal, toasts
    ImGui::End();

    draw_windows();
    update_ui_draw();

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
        else if (!strcmp(s_dev.open, "settings-about")) settings_ui_open(SETTINGS_ABOUT);
        else if (!strcmp(s_dev.open, "tabmenu")) tabbar_open_context_menu();
        else if (!strcmp(s_dev.open, "rename")) tabbar_open_rename();
        s_dev.open[0] = 0;
        s_dev.settle = 8;       // auto-sized windows / children take a few frames to appear and fit
    } else if (s_dev.open[0]) {
        ::app_wake_in(0.05);    // the loop sleeps when idle
    }
    if (s_dev.settle && --s_dev.settle) ::app_wake_in(0.02);
    titlebar_end_frame(s_main_window);
    end_frame();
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

// Timers that don't need a frame: --type, --exit-after. A --shot that is due first gets its frame (unless the window
// can't be drawn), then the exit happens on the next pass. (The debounced settings save is the library's tick.)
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
}

// ---- entry ---------------------------------------------------------------------------------------------

namespace {
struct StartArgs {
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
static const wchar_t* parse_args(int argc, wchar_t** argv, StartArgs* st) {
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
            utf8_from_wide_trunc(text, sizeof(text), argv[++i]);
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
            utf8_from_wide_trunc(st->profile, sizeof(st->profile), argv[++i]);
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
            if (!utf8_from_wide(st->dir, sizeof(st->dir), d)) return L"--dir: invalid or too long path.";
        } else if (!wcscmp(a, L"--open") && has_value) {
            utf8_from_wide_trunc(s_dev.open, sizeof(s_dev.open), argv[++i]);
        } else if (!wcscmp(a, L"--maximized")) {
            s_dev.maximized = true;
        } else if (!wcscmp(a, L"--theme") && has_value) {
            utf8_from_wide_trunc(s_dev.theme, sizeof(s_dev.theme), argv[++i]);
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
// program name would otherwise be searched there, and tabs without a valid directory would start there. The GUI:
// the user's profile folder, else System32. (The broker: System32, broker_main.)
static void set_safe_cwd() {
    char home8[PATH_CAP];
    wchar_t home[PATH_CAP];
    if (known_folder(KNOWN_PROFILE, home8, sizeof(home8)) && wide_from_utf8(home, ARRAY_COUNT(home), home8) &&
        SetCurrentDirectoryW(home))
        return;
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, ARRAY_COUNT(dir));
    if (n > 0 && n < ARRAY_COUNT(dir)) SetCurrentDirectoryW(dir);
}

static int gui_main(HINSTANCE inst) {
    harden_dll_search();
    harden_process();
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && is_broker_command_line(argc, argv)) return broker_main(argc, argv);

    s_dev_env = dev_env();
    static StartArgs start;     // big: not on the stack
    const wchar_t* arg_error = argv ? parse_args(argc, argv, &start) : nullptr;
    if (argv) LocalFree(argv);
    if (arg_error) return fail_start(arg_error);
    set_safe_cwd();

    ImGui_ImplWin32_EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    s_elevated = pty_process_elevated();

    // Settings: --ini <file> | none, else the default location. The library owns them from here.
    Host host = {};
    host.wake = ::app_wake;
    host.wake_in = ::app_wake_in;
    host.dpi_scale = host_dpi_scale;
    host.window_active = host_window_active;
    host.tabs_empty = host_quit;
    host.ini_path = s_ini_path[0] ? s_ini_path : nullptr;
    host.ini_none = s_ini_none;
    host.standalone = true;
    host.scripted = s_dev.scripted;
    init(&host);
    if (s_dev.theme[0]) {
        str_copy(g_config.theme, sizeof(g_config.theme), s_dev.theme);
        theme_set(g_config.theme);
        theme_take_change();
    }

    // Self-updater (standalone GUI only; --pty-broker already returned above): finish / apply any pending update
    // before creating the window.
    if (!update_ui_init(host_quit)) {
        CoUninitialize();
        return 0;
    }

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
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, main_wnd_proc, 0, 0, inst, nullptr, LoadCursorW(nullptr, IDC_ARROW),
                       CreateSolidBrush(to_colorref(bg)), nullptr, L"sane-term", nullptr };
    const UINT class_dpi = (UINT)(s_dpi_scale * 96.0f + 0.5f);
    wc.hIcon = (HICON)load_app_icon(nullptr, MAKEINTRESOURCEW(1), SM_CXICON, class_dpi);
    wc.hIconSm = (HICON)load_app_icon(nullptr, MAKEINTRESOURCEW(1), SM_CXSMICON, class_dpi);
    RegisterClassExW(&wc);
    WinRect rect;
    bool maximized = false;
    PlacementOptions placement;
    placement.default_w = 1100;
    placement.default_h = 700;
    const WinPlacement saved = saved_placement();
    const bool use_placement = initial_rect(&saved, &placement, s_dpi_scale, &rect, &maximized);
    s_hwnd = CreateWindowW(wc.lpszClassName, L"sane-term", WS_OVERLAPPEDWINDOW, rect.left, rect.top, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, inst, nullptr);
    set_window(s_hwnd);
    wake_init(s_hwnd);
    if (!s_hwnd || !create_device(&s_gfx, s_hwnd, 0)) return fail_start(L"Failed to create a Direct3D 11 device.");
    update_window_icons(s_hwnd, &s_icons, nullptr, MAKEINTRESOURCEW(1));
    style_window(s_hwnd);
    titlebar_init(s_hwnd, s_dev.scripted);
    if (s_dev.maximized) maximized = true;
    // A scripted run (--shot / --exit-after) doesn't take the focus from the user (maximized: same geometry, inactive).
    placement_show(s_hwnd, use_placement ? &rect : nullptr, maximized,
                   s_dev.scripted ? PLACEMENT_SHOW_NOACTIVATE : PLACEMENT_SHOW_NORMAL);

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
    // UAC prompt (security review BRK-2; the library defers every tab it opens for us).
    StartTab given = { start.profile, start.dir, start.admin, start.admin_given };
    s_dev.type_tab = open_start_tabs(&given);
    for (u32 i = 0; i < s_dev.extra_tabs; ++i) open_profile(nullptr, g_config.default_admin, nullptr);
    // Dev (screenshots of the admin marker): only in scripted runs, which ignore input, so the flag is never acted on.
    if (s_dev.scripted && s_dev.fake_admin && s_dev.fake_admin <= tabs_count()) tabs_at(s_dev.fake_admin - 1)->admin = true;
    update_title();
    update_ui_on_start(s_dev.scripted);

    // Frame pacing: frames at vsync while there is user input (and for a second after it, for hover delays and
    // animations); otherwise one frame per wake-up (pty output via WM_APP_WAKE, wake_in deadlines) and sleep in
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
            if (win_is_forged_post(msg.message)) continue;     // WM_DPICHANGED is only ever sent by the system
            dispatch_message(&msg);
            last_input = timer_now();
        }
        wake_reset_posted();        // output fed after this point posts a new wake-up
        if (s_quit) break;
        tick();                     // ended tabs, the debounced settings save
        const bool minimized = IsIconic(s_hwnd) != 0;
        const bool occluded = minimized || gfx_occluded(&s_gfx);
        f64 now = timer_now();
        tick_timers(now, occluded);
        if (s_quit) break;
        if (occluded) wake_clear_due(now);     // nothing to show
        const bool redraw_due = wake_due(now) || (s_dev.shot_at != 0.0 && now >= s_dev.shot_at);
        if (occluded || (!woke && !redraw_due && now - last_input > 1.0) || modal_pending()) {
            if (modal_pending() && !occluded) {
                after_frame();
                last_input = timer_now();
                continue;
            }
            const f64 save_in = tick_due_in();
            f64 deadline = wake_earliest(save_in < 0.0 ? 0.0 : now + save_in, wake_earliest(s_dev.exit_at, s_dev.type_at));
            if (!occluded) deadline = wake_earliest(deadline, wake_earliest(wake_deadline(), s_dev.shot_at));
            DWORD timeout = wake_timeout_ms(deadline, now);
            if (occluded && !minimized && timeout > 250) timeout = 250;     // un-occlusion sends no message
            MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }

        wake_clear_due(now);
        s_gfx.occluded = false;
        // DPI, theme or interface zoom changed: rebuild the style between frames.
        if (s_dpi_changed || theme_take_change() || chrome_scale() != theme_scale()) {
            theme_apply_style(chrome_scale());
            style_window(s_hwnd);
            s_dpi_changed = false;
        }
        gfx_apply_resize(&s_gfx);
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        if (!s_dev.scripted) sync_modifier_keys();
        new_frame();
        draw_frame();
        ImGui::Render();
        f32 clear[4] = { 0, 0, 0, 1 };
        theme_bg_rgb(clear);
        gfx_clear(&s_gfx, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        gfx_present(&s_gfx);
        update_title();
    update_ui_on_start(s_dev.scripted);
        if (s_dev.shot_at != 0.0 && timer_now() >= s_dev.shot_at) {
            capture_window_png(s_hwnd, s_dev.shot_path);
            s_dev.shot_at = 0.0;
        }
        // Modal OS dialogs run outside the ImGui frame (they pump messages into the window procedure).
        if (modal_pending()) {
            after_frame();
            last_input = timer_now();
        }
    }

    if (IsWindow(s_hwnd)) {
        save_window_placement();
        ShowWindow(s_hwnd, SW_HIDE);
    }
    shutdown();             // saves the settings, joins the pty threads before anything they touch goes away
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device(&s_gfx);
    wake_init(nullptr);
    if (IsWindow(s_hwnd)) DestroyWindow(s_hwnd);
    s_hwnd = nullptr;
    window_icons_free(&s_icons);
    UnregisterClassW(wc.lpszClassName, inst);
    CoUninitialize();
    update_ui_shutdown(s_dev.scripted);
    return 0;
}

}  // namespace sane

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) { return sane::gui_main(inst); }
