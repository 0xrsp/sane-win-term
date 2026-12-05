// Test runner: zc_test's test_main (filters, -v / -l / -k, scratch folder %TEMP%\sane-term-tests-<pid>).
#include "test.h"
#include <windows.h>

const wchar_t* test_gui_exe() {
#ifdef ST_GUI_EXE
    static wchar_t exe[MAX_PATH];
    if (!exe[0]) MultiByteToWideChar(CP_UTF8, 0, ST_GUI_EXE, -1, exe, MAX_PATH);
    return exe;
#else
    return L"sane-term.exe";
#endif
}

const wchar_t* test_broker_exe() {
#ifdef ST_BROKER_EXE
    static wchar_t exe[MAX_PATH];
    if (!exe[0]) MultiByteToWideChar(CP_UTF8, 0, ST_BROKER_EXE, -1, exe, MAX_PATH);
    return exe;
#else
    return L"sane-term-broker.exe";
#endif
}

int wmain(int argc, wchar_t** argv) {
    test_set_name("sane-term-tests");
    return test_main(argc, argv);
}
