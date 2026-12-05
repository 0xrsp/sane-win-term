// Keyboard routing and input trust for whatever window hosts the terminal (sane_term.h; DESIGN.md §8, §12): while
// the terminal has the keyboard, key messages go to the hotkeys, then the active terminal, never to ImGui; every
// keyboard / mouse message is classified as real input or posted / injected, which admin tabs refuse.
#include "sane_term.h"
#include "ui/host.h"
#include "ui/hotkeys.h"
#include "ui/settings_ui.h"
#include "ui/tabs.h"
#include "ui/term_view.h"
#include "zc/timer.h"
#include "term/input.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <windows.h>

namespace sane {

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

static bool s_term_keys;            // the keyboard goes to the active terminal (computed at the end of each frame)
static wchar_t s_high_surrogate;
static bool s_host_chars;           // the last key press went to the host (Host.host_key): so do its characters

static_assert((u32)KMOD_SHIFT == HOST_SHIFT && (u32)KMOD_ALT == HOST_ALT && (u32)KMOD_CTRL == HOST_CTRL, "sane_term.h HostKeyMod");
static ImGuiWindow* s_panel_window; // root window the panel was drawn into this frame (null: not drawn)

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

// ---- keyboard routing ----------------------------------------------------------------------------------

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
            s_host_chars = false;
            if (mods == KMOD_ALT && (vk == VK_F4 || vk == VK_SPACE)) return false;     // close / window menu
            if (app_host_key(vk, mods)) {
                s_host_chars = true;    // e.g. the ^J of the host's Ctrl+J must not reach the shell either
                return false;
            }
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
            if (s_host_chars) return false;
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
            return !s_host_chars;
    }
    return false;
}

// Keyboard messages while the terminal has focus: app hotkeys first, then the terminal; never ImGui. Returns true
// when the message was consumed (the caller then skips TranslateMessage / DispatchMessage, so no duplicate WM_CHAR).
static bool route_key_message(const MSG& msg) {
    if (msg.hwnd != (HWND)app_hwnd() || !s_term_keys) {
        if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) s_host_chars = false;
        return false;
    }
    const bool in = s_in_input, trusted = s_input_trusted;
    s_in_input = true;
    s_input_trusted = message_trusted(msg.message);
    const bool r = route_key_inner(msg);
    s_in_input = in;
    s_input_trusted = trusted;
    return r;
}

static bool chars_pending(HWND hwnd) {
    MSG m;
    return PeekMessageW(&m, hwnd, WM_CHAR, WM_DEADCHAR, PM_NOREMOVE | PM_NOYIELD) ||
           PeekMessageW(&m, hwnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_NOREMOVE | PM_NOYIELD);
}

// One queued message: the terminal's key routing, else TranslateMessage + DispatchMessage. The character messages
// TranslateMessage posts for a trusted key message are handled right away, credited with its trust (whatever
// source Windows reports for them); character messages that were already queued before don't get the credit.
void dispatch_message(void* m) {
    MSG& msg = *(MSG*)m;
    const HWND hwnd = (HWND)app_hwnd();
    const bool scripted = app_scripted();
    if (!scripted && route_key_message(msg)) return;      // scripted runs: the host drops all user input
    const UINT k = msg.message;
    const bool key = msg.hwnd == hwnd && (k == WM_KEYDOWN || k == WM_KEYUP || k == WM_SYSKEYDOWN || k == WM_SYSKEYUP);
    const bool credit = key && message_trusted(k) && !chars_pending(hwnd);
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
    if (!credit) return;
    MSG c;
    while (PeekMessageW(&c, hwnd, WM_CHAR, WM_DEADCHAR, PM_REMOVE | PM_NOYIELD) ||
           PeekMessageW(&c, hwnd, WM_SYSCHAR, WM_SYSDEADCHAR, PM_REMOVE | PM_NOYIELD)) {
        s_char_credit = true;
        if (scripted || !route_key_message(c)) DispatchMessageW(&c);
        s_char_credit = false;
    }
}

// Mouse-move position for ImGui: the real cursor (client or screen coordinates as the message has them), so a
// posted move can't put ImGui's mouse over something the next real click would hit.
static LPARAM real_cursor_lparam(HWND hwnd, UINT msg) {
    POINT pt = {};
    GetCursorPos(&pt);
    if (msg == WM_MOUSEMOVE) ScreenToClient(hwnd, &pt);
    return MAKELPARAM((i16)pt.x, (i16)pt.y);
}

intptr_t wnd_proc(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, WndProc inner) {
    if (!is_action_input(msg)) return inner(hwnd, msg, wp, lp);
    const bool in = s_in_input, trusted = s_input_trusted;
    s_in_input = true;
    s_input_trusted = message_trusted(msg);
    if (!s_input_trusted) {
        if (msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE) lp = real_cursor_lparam((HWND)hwnd, msg);
        else s_taint_pending = true;
    }
    const intptr_t r = inner(hwnd, msg, wp, lp);
    s_in_input = in;
    s_input_trusted = trusted;
    return r;
}

void focus_lost() {
    s_high_surrogate = 0;
    s_host_chars = false;
}
bool has_keyboard() { return s_term_keys; }

// ---- frame -----------------------------------------------------------------------------------------------

void new_frame() {
    s_frame_taint = s_taint_pending;
    s_panel_window = nullptr;
    ImGui::NewFrame();
    if (ImGui::GetCurrentContext()->InputEventsQueue.Size == 0) s_taint_pending = false;     // all consumed
}

bool input_terminal_keys() { return s_term_keys; }
void input_set_panel_window(void* imgui_root_window) { s_panel_window = (ImGuiWindow*)imgui_root_window; }

// Who gets the keyboard until the next frame: the terminal when the panel's window (or its tab strip) is focused, no
// popup / modal is open and no text field is active. sane-term.exe: also when no window has focus; it has no
// keyboard without tabs (it closes with the last one), an embedded panel keeps it for the hotkeys (Ctrl+Shift+T).
void end_frame() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool panel_focused = s_panel_window && (g.NavWindow ? g.NavWindow->RootWindow == s_panel_window : app_standalone());
    s_term_keys = (tabs_active() || !app_standalone()) && panel_focused && !settings_ui_has_focus() &&
                  !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup) && !ImGui::GetIO().WantTextInput;
}

}  // namespace sane
