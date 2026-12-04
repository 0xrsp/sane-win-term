#pragma once
// Minimal test harness: self-registering tests and CHECK macros that count and report failures.
//     TEST(test_sgr_bold, "term: SGR bold") { CHECK(...); CHECKF(a == b, "got %u", a); }
// New test files (tests/*.cpp) need no other edit. Run: sane-term-tests [filter] [-v]
#include "core/types.h"

using namespace sane;

extern u32 g_checks, g_failures;
extern bool g_verbose;

void check_failed(const char* file, int line, const char* fmt, ...);

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) check_failed(__FILE__, __LINE__, "%s", #cond);     \
    } while (0)

#define CHECKF(cond, ...)                                               \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) check_failed(__FILE__, __LINE__, __VA_ARGS__);     \
    } while (0)

struct TestReg {
    const char* name;
    void (*fn)();
    TestReg* next;
};
void test_register(TestReg* r);
struct TestAutoReg {
    TestAutoReg(TestReg* r) { test_register(r); }
};
#define TEST(fn_name, label)                                            \
    static void fn_name();                                              \
    static TestReg fn_name##_reg = { label, fn_name, nullptr };         \
    static TestAutoReg fn_name##_auto(&fn_name##_reg);                  \
    static void fn_name()

// Scratch directory for files a test writes (created on demand, unique per run): %TEMP%\sane-term-tests-<pid>.
// Returns `name` joined to it (UTF-16).
const wchar_t* test_temp_path(const wchar_t* name, wchar_t* buf, u32 cap);
// Path of the GUI exe (for tests that start it with --pty-broker).
const wchar_t* test_gui_exe();
// sane-term-broker.exe (the elevated helper on its own, for embedding hosts).
const wchar_t* test_broker_exe();
