// GUI entry: Win32 window + D3D11 swapchain + Dear ImGui loop, idle when nothing happens. Modeled on
// peregrine-decomp src/app/main_gui.cpp. Owner: agent D (app shell).
// Phase 0 skeleton: window, device, loop, app.h services, broker dispatch. Agent D adds tabs, key routing, dev flags.
#include "app/app.h"
#include "app/tabs.h"
#include "app/theme.h"
#include "core/str.h"
#include "core/timer.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "pty/pty.h"
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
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
}  // namespace

constexpr UINT WM_APP_WAKE = WM_APP + 1;

static Gfx s_gfx;
static HWND s_hwnd;
static f32 s_dpi_scale = 1.0f;
static std::atomic<bool> s_wake_posted;
static f64 s_wake_at;           // 0 = none
static bool s_quit;

// ---- app.h -----------------------------------------------------------------------------------------------

void* app_hwnd() { return s_hwnd; }
f32 app_dpi_scale() { return s_dpi_scale; }
bool app_window_active() { return GetForegroundWindow() == s_hwnd; }

void app_wake() {
    if (!s_wake_posted.exchange(true) && s_hwnd) PostMessageW(s_hwnd, WM_APP_WAKE, 0, 0);
}

void app_wake_in(f64 seconds) {
    const f64 at = timer_now() + seconds;
    if (s_wake_at == 0.0 || at < s_wake_at) s_wake_at = at;
}

void app_config_changed() { profiles_build(&g_profiles, &g_config); }
void app_pick_folder(const char*, const char*, void (*)(void*, const char*), void*) {}
void app_quit() { s_quit = true; }

// ---- D3D11 -----------------------------------------------------------------------------------------------

static void create_rtv() {
    ID3D11Texture2D* back = nullptr;
    s_gfx.swapchain->GetBuffer(0, IID_PPV_ARGS(&back));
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

// ---- window ----------------------------------------------------------------------------------------------

static COLORREF to_colorref(const f32 c[3]) {
    return RGB((int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
}

static void style_title_bar(HWND hwnd) {
    const BOOL dark = theme_is_dark();
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    f32 bg[3], fg[3];
    theme_bg_rgb(bg);
    theme_text_rgb(fg);
    const COLORREF caption = to_colorref(bg), text = to_colorref(fg);
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_APP_WAKE:
            return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) { s_gfx.resize_w = LOWORD(lp); s_gfx.resize_h = HIWORD(lp); }
            return 0;
        case WM_DPICHANGED: {
            s_dpi_scale = HIWORD(wp) / 96.0f;
            const RECT* r = (const RECT*)lp;
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void draw_frame() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::Begin("##main", nullptr, flags);
    ImGui::TextUnformatted("sane-term (Phase 0 skeleton)");
    ImGui::End();
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i)
        if (!wcscmp(argv[i], L"--pty-broker")) return pty_broker_main(argc, argv);

    ImGui_ImplWin32_EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    wchar_t ini[MAX_PATH];
    config_default_path(ini, MAX_PATH);
    config_load(&g_config, ini);
    profiles_build(&g_profiles, &g_config);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;

    s_dpi_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
    f32 bg[3];
    theme_bg_rgb(bg);
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, wnd_proc, 0, 0, inst, nullptr, LoadCursorW(nullptr, IDC_ARROW),
                       CreateSolidBrush(to_colorref(bg)), nullptr, L"sane-term", nullptr };
    RegisterClassExW(&wc);
    const int w = (int)(1100 * s_dpi_scale), h = (int)(700 * s_dpi_scale);
    s_hwnd = CreateWindowW(wc.lpszClassName, L"sane-term", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr,
                           nullptr, inst, nullptr);
    style_title_bar(s_hwnd);
    if (!create_device(s_hwnd)) {
        MessageBoxW(nullptr, L"Failed to create a Direct3D 11 device.", L"sane-term", MB_ICONERROR);
        return 1;
    }
    ShowWindow(s_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(s_hwnd);
    s_dpi_scale = ImGui_ImplWin32_GetDpiScaleForHwnd(s_hwnd);
    theme_apply_style(s_dpi_scale);
    ImGui_ImplWin32_Init(s_hwnd);
    ImGui_ImplDX11_Init(s_gfx.device, s_gfx.ctx);
    theme_load_fonts();
    if (g_fonts.regular) ImGui::GetIO().FontDefault = g_fonts.regular;

    // Frame pacing: render while there is input (and for a second after it), otherwise sleep until a message
    // or the next requested wake-up.
    f64 last_input = timer_now();
    while (!s_quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) s_quit = true;
            last_input = timer_now();
        }
        if (s_quit) break;
        const bool occluded = s_gfx.occluded && s_gfx.swapchain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED;
        const f64 now = timer_now();
        const bool wake_due = s_wake_at != 0.0 && now >= s_wake_at;
        if (occluded || (now - last_input > 1.0 && !wake_due)) {
            DWORD timeout = occluded ? 100 : INFINITE;
            if (!occluded && s_wake_at != 0.0) timeout = (DWORD)((s_wake_at - now) * 1000.0) + 1;
            MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (s_wake_at == 0.0 || timer_now() < s_wake_at) continue;
        }
        if (wake_due || (s_wake_at != 0.0 && timer_now() >= s_wake_at)) s_wake_at = 0.0;
        s_wake_posted = false;
        s_gfx.occluded = false;
        if (s_gfx.resize_w && s_gfx.resize_h) {
            release_rtv();
            s_gfx.swapchain->ResizeBuffers(0, s_gfx.resize_w, s_gfx.resize_h, DXGI_FORMAT_UNKNOWN, 0);
            s_gfx.resize_w = s_gfx.resize_h = 0;
            create_rtv();
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        draw_frame();
        ImGui::Render();
        f32 clear[4] = { 0, 0, 0, 1 };
        theme_bg_rgb(clear);
        s_gfx.ctx->OMSetRenderTargets(1, &s_gfx.rtv, nullptr);
        s_gfx.ctx->ClearRenderTargetView(s_gfx.rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        s_gfx.occluded = s_gfx.swapchain->Present(1, 0) == DXGI_STATUS_OCCLUDED;
    }

    tabs_close_all();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device();
    DestroyWindow(s_hwnd);
    UnregisterClassW(wc.lpszClassName, inst);
    CoUninitialize();
    if (argv) LocalFree(argv);
    return 0;
}
