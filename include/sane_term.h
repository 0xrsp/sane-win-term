#pragma once
// sane-win-term as a library (docs/DESIGN.md §13): the whole tabbed terminal — tab strip with the new-tab menu,
// terminal views, settings window, hotkeys, bookmarks, profiles, admin tabs through the elevated broker — drawn by a
// host application into a Dear ImGui window it owns. sane-term.exe (src/app) is such a host.
//
// The host owns the Win32 window, the ImGui context and backends and the message loop:
//
//     sane::init(&host);                               // before the first frame (settings, shells)
//     sane::set_fonts(...); sane::set_look(...);       // ImGui context up
//     sane::open_start_tabs(nullptr);
//     window procedure:   return sane::wnd_proc(hwnd, msg, wp, lp, own_wnd_proc);
//     each message:       sane::dispatch_message(&msg);       // instead of TranslateMessage + DispatchMessageW
//     each iteration:     sane::tick();                       // drawn or not
//     each frame:         <backends>_NewFrame(); sane::new_frame();       // instead of ImGui::NewFrame()
//                         ImGui::Begin("Terminal"); sane::draw(); ImGui::End();
//                         sane::draw_windows(); sane::end_frame();
//                         ImGui::Render(); <render, present>; sane::after_frame();
//     exit:               sane::shutdown();                   // before the ImGui context goes away
//
// Everything is UI-thread only unless noted. Strings are UTF-8 (paths UTF-16 where Win32 takes them).
//
// Building: import `sane_term.sb` (`import <path>/sane_term.sb base <path>`) in your simpbuild manifest and
// `use sane_term`. It uses the host's `imgui` target (same Dear ImGui version, with IMGUI_USE_WCHAR32) and libzcomms
// targets, and the same compiler setup as the host (clang-cl, static CRT, no exceptions / RTTI). Only this header is
// public: the sources live in namespace `sane` with private include paths, so the host's own core/, term/, pty/,
// config/ ... never clash. Link options (CFG, CET, DLL search) are left to the host.
#include <stdint.h>

struct ImFont;

namespace sane {

// ---- set-up ------------------------------------------------------------------------------------------------

// Modifier bits of a key (Host.host_key). AltGr (LeftCtrl + RightAlt) types text: neither Ctrl nor Alt.
enum HostKeyMod : uint32_t { HOST_SHIFT = 1, HOST_ALT = 2, HOST_CTRL = 4 };

struct Host {
    void* hwnd;                             // HWND drawn into: clipboard owner, dialog parent, key routing (or
                                            // later through set_window)
    // Required:
    void (*wake)();                         // ANY thread: draw a frame soon (called a lot by reader threads: coalesce)
    void (*wake_in)(double seconds);        // draw a frame no later than `seconds` from now (blink, toasts)
    float (*dpi_scale)();                   // the window's DPI / 96: terminal text, padding, scrollbar
    bool (*window_active)();                // the window is the foreground window (cursor, dimmed strip)
    // Optional:
    void (*tabs_empty)();                   // the last tab was closed (sane-term.exe quits)
    // The host's own shortcuts while the terminal has the keyboard: true = this key press (Win32 virtual key,
    // HostKeyMod bits) and the characters it makes go to ImGui as usual, not to our hotkeys or the shell.
    bool (*host_key)(uint32_t vk, uint32_t mods);
    // The folder new tabs start in while the settings name no default directory (e.g. the host's active project):
    // UTF-8 into out; false / "" / not a usable folder = %USERPROFILE%.
    bool (*work_dir)(char* out, uint32_t cap);
    const wchar_t* ini_path;                // settings file; null = sane-term's (portable ini, else %APPDATA%)
    bool ini_none;                          // defaults, never saved
    bool standalone;                        // sane-term.exe: the library owns the ImGui style (theme, zoom)
    bool scripted;                          // dev runs (--shot / --exit-after): keys are never routed
};

// Before the first frame (the ImGui context may not exist yet): loads the settings and detects the shells. The
// host's thread must have COM initialized (apartment-threaded: folder picker). Returns false when `host` lacks a
// required callback.
bool init(const Host* host);
// The window, when init ran before it was created (its placement may come from the host's settings).
void set_window(void* hwnd);
// Saves the settings and ends every tab (joins their threads). Before the ImGui context is destroyed.
void shutdown();

// Fonts, once the ImGui context is up (before the first frame). Null entries are loaded into the current atlas from
// %WINDIR%\Fonts: regular = Segoe UI, semibold = Segoe UI Semibold, mono = Cascadia Mono → Consolas (+ symbol / CJK /
// emoji fallbacks merged), icons = Segoe Fluent Icons → Segoe MDL2 Assets.
struct Fonts {
    ImFont* regular;                        // UI text (strip, menus, settings)
    ImFont* semibold;                       // headings
    ImFont* mono;                           // the terminal (glyphs are placed on the cell grid)
    ImFont* icons;                          // the settings gear
};
void set_fonts(const Fonts* fonts);
// The palette of our custom-drawn widgets (light / dark: hairlines, hover overlays, accent, the Admin red) and the
// chrome scale: the host style's FontScaleDpi (its DPI × interface zoom), which every strip / menu / dialog / settings
// size derives from. The host's ImGui style is never touched. Call again whenever either changes (cheap).
void set_look(bool dark, float chrome_scale);

// ---- tabs --------------------------------------------------------------------------------------------------
// Tab ids are unique per run; 0 = none / failed. Admin tabs opened here never bring up the UAC prompt by themselves:
// they wait for the user to press Enter in the tab (nothing but real input starts an elevated session).

// Start-up tabs: `given` (one tab: profile id, else the default profile; admin when admin_given, else the default;
// dir, else the default directory), else the settings' start-up list, else one tab with the default shell / admin /
// directory. Returns the active tab.
struct StartTab {
    const char* profile;
    const char* dir;
    bool admin, admin_given;
};
uint32_t open_start_tabs(const StartTab* given);
// A profile ("cmd", "powershell", "pwsh", "git-bash", "wsl", "custom:<name>"; null / unknown = the default) in `dir`
// (null / "" = the default directory; %VARS% are expanded).
uint32_t open_profile(const char* profile, bool admin, const char* dir);
// A command line instead of a profile (never elevated), e.g. a tool's sign-in.
struct Command {
    const char* title;                      // fixed tab title; null / "" = the program's own (OSC), else `name`
    const char* name;                       // fallback title, e.g. "claude"
    const char* cmdline;                    // required, < 4096 bytes, used as is
    const char* env;                        // extra environment: "NAME=value\n" lines (< 4096 bytes), or null
    const char* dir;                        // start folder, taken literally; null / "" / missing = %USERPROFILE%
    bool close_on_exit;                     // close when it ends, else "[process exited …]" + Enter / Esc
};
uint32_t open_command(const Command* c);
void activate_tab(uint32_t tab);
void close_tab(uint32_t tab);
uint32_t tab_count();
uint32_t active_tab();
// The active tab's title (as on the tab: renamed, else the shell's, else the profile name); false without tabs.
bool active_title(char* out, uint32_t cap);
void open_settings();
void zoom_font(int steps);                  // terminal font ±1 pt (0 = reset), like Ctrl+= / Ctrl+- / Ctrl+wheel

// ---- scripting (the host's dev runs: demos, screenshots) ---------------------------------------------------

// Writes `text` to the tab's program as raw input (as if typed, no bracketed paste). False when the tab is gone,
// isn't running, or is an admin tab (never scripted).
bool send_input(uint32_t tab, const char* text, uint32_t len);
// The tab's program has written something (e.g. its prompt is up).
bool tab_has_output(uint32_t tab);
// Selects the whole buffer, or cells of the visible screen from (row0, col0) to (row1, col1).
void select_all(uint32_t tab);
void select_cells(uint32_t tab, uint32_t row0, uint32_t col0, uint32_t row1, uint32_t col1);

// ---- per iteration / frame ---------------------------------------------------------------------------------

// Every loop iteration, drawn or not: ended tabs (close-on-exit, exit notes), the debounced settings save.
void tick();
// Seconds until tick() has something due (a settings save), < 0 = nothing: the host's wait timeout.
double tick_due_in();
// Instead of ImGui::NewFrame(): input trust bookkeeping around it (posted / injected input is refused by admin tabs).
void new_frame();
// The tab strip and the active terminal, filling the current window's remaining content region. Keyboard focus for
// the terminal follows this window (and the strip's popups).
void draw();
// Once per frame after draw(), outside any window: the settings window and the New tab dialog.
void draw_windows();
// After everything is drawn: decides whether the terminal gets the keyboard during the next frame.
void end_frame();
// After the frame was rendered and presented, outside it: runs a pending modal dialog (folder picker; it pumps
// messages). modal_pending(): such a dialog waits (don't sleep before calling after_frame).
void after_frame();
bool modal_pending();

// ---- input -------------------------------------------------------------------------------------------------

// Wraps the host's window procedure: tracks whether the keyboard / mouse message being handled is real input
// (admin tabs refuse posted and injected input) and calls `inner` with it.
typedef intptr_t (*WndProc)(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp);
intptr_t wnd_proc(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, WndProc inner);
// Every message the loop retrieves (MSG*), instead of TranslateMessage + DispatchMessageW: while the terminal has
// the keyboard, keys go to the hotkeys and the shell and never to ImGui (and make no WM_CHAR); otherwise the message
// is translated and dispatched as usual.
void dispatch_message(void* msg);
// The terminal gets the keyboard (decided by end_frame).
bool has_keyboard();
// WM_KILLFOCUS of the host window.
void focus_lost();

// ---- admin tabs --------------------------------------------------------------------------------------------
// Admin tabs run in one elevated broker process per host instance, started through UAC as
// `<broker exe> --pty-broker <pipe> <pid> <creation time>`. The broker exe is this process's exe unless set here
// (e.g. the sane-term-broker target shipped next to the host's exe). An exe that serves as the broker must check
// its command line first thing (after harden_process-style hardening) and hand it to broker_main.

void set_broker_exe(const wchar_t* path);   // null / "" = this process's exe
bool is_broker_command_line(int argc, wchar_t** argv);
int broker_main(int argc, wchar_t** argv);  // the process exit code

}  // namespace sane
