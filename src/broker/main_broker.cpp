// sane-term-broker.exe: the elevated helper on its own (DESIGN.md §5, §13), for hosts that embed the terminal
// library and shouldn't run their own exe elevated (sane_term.h: set_broker_exe). sane-term.exe is its own broker.
#include "sane_term.h"
#include "core/hardening.h"
#include <windows.h>
#include <shellapi.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    sane::harden_dll_search();
    sane::harden_process();
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || !sane::is_broker_command_line(argc, argv)) return 2;
    return sane::broker_main(argc, argv);
}
