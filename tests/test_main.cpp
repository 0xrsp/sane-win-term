// Test runner: runs every registered test (in registration order) whose label contains the filter.
#include "test.h"
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

using namespace sane;

u32 g_checks, g_failures;
bool g_verbose;

static TestReg* s_head;
static TestReg* s_tail;
static const char* s_current = "";

void test_register(TestReg* r) {
    r->next = nullptr;
    if (s_tail) s_tail->next = r;
    else s_head = r;
    s_tail = r;
}

void check_failed(const char* file, int line, const char* fmt, ...) {
    ++g_failures;
    const char* base = strrchr(file, '\\');
    base = base ? base + 1 : file;
    fprintf(stderr, "FAIL [%s] %s:%d: ", s_current, base, line);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

const wchar_t* test_temp_path(const wchar_t* name, wchar_t* buf, u32 cap) {
    static wchar_t dir[MAX_PATH];
    if (!dir[0]) {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        swprintf(dir, MAX_PATH, L"%ssane-term-tests-%lu", tmp, GetCurrentProcessId());
        CreateDirectoryW(dir, nullptr);
    }
    swprintf(buf, cap, L"%s\\%s", dir, name);
    return buf;
}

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

static bool contains_ci(const char* s, const char* sub) {
    const size_t n = strlen(sub);
    for (; *s; ++s)
        if (_strnicmp(s, sub, n) == 0) return true;
    return n == 0;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    const char* filter = "";
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) g_verbose = true;
        else filter = argv[i];
    }
    u32 run = 0, failed_tests = 0;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    for (TestReg* r = s_head; r; r = r->next) {
        if (!contains_ci(r->name, filter)) continue;
        s_current = r->name;
        const u32 before = g_failures;
        QueryPerformanceCounter(&t0);
        r->fn();
        QueryPerformanceCounter(&t1);
        ++run;
        const bool ok = g_failures == before;
        if (!ok) ++failed_tests;
        if (g_verbose || !ok)
            printf("%s %-50s %7.1f ms\n", ok ? "ok  " : "FAIL", r->name, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart);
    }
    printf("%u tests, %u checks, %u failures (%u tests failed)\n", run, g_checks, g_failures, failed_tests);
    return g_failures ? 1 : 0;
}
