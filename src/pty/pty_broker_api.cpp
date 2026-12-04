// The broker entry points of the public API (sane_term.h): here rather than in ui/ so the elevated helper
// (sane-term-broker.exe, or a host's own exe) links the pty code only, no UI.
#include "sane_term.h"
#include "pty/pty.h"
#include "core/types.h"
#include <windows.h>
#include <wchar.h>

namespace sane {

void set_broker_exe(const wchar_t* path) { pty_set_broker_exe(path && path[0] ? path : nullptr); }

bool is_broker_command_line(int argc, wchar_t** argv) {
    for (int i = 1; argv && i < argc; ++i)
        if (argv[i] && !wcscmp(argv[i], L"--pty-broker")) return true;
    return false;
}

int broker_main(int argc, wchar_t** argv) {
    // It runs elevated: never in the launch directory (security review CFG-3), System32 instead.
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, ARRAY_COUNT(dir));
    if (n > 0 && n < ARRAY_COUNT(dir)) SetCurrentDirectoryW(dir);
    return pty_broker_main(argc, argv);
}

}  // namespace sane
