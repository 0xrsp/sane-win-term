// Hardening of what the pty layer starts: the elevated environment block, program resolution (never the exe
// directory or the current directory) and the broker's strict command line.
#include "pty/pty_internal.h"
#include "test.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

using namespace sane;

static bool block_has(const Vec<wchar_t>& v, const wchar_t* entry) {
    for (u32 i = 0; i < v.count && v.data[i];) {
        const wchar_t* s = v.data + i;
        if (!wcscmp(s, entry)) return true;
        i += (u32)wcslen(s) + 1;
    }
    return false;
}

static bool block_equals(const Vec<wchar_t>& v, const wchar_t* expect, u32 expect_len) {
    return v.count == expect_len && !memcmp(v.data, expect, expect_len * sizeof(wchar_t));
}

TEST(test_env_block_elevated, "pty: elevated environment drops injection variables") {
    static const wchar_t base[] = L"=C:=C:\\x\0Path=C:\\w\0NODE_OPTIONS=--r\0cor_profiler_path=x\0COR_ENABLE_PROFILING=1\0"
                                  L"CORECLR_PROFILER=y\0ENVIRONMENT=keep\0env=drop\0Bash_Env=z\0COR_X=keep\0";
    const char* extras = "PYTHONSTARTUP=a\nperl5opt=b\nRUBYOPT=c\nDOTNET_STARTUP_HOOKS=d\nPYTHONINSPECT=e\nCOR_PROFILER=f\n"
                         "KEEP=1\nNoDefaultCurrentDirectoryInExePath=0\nCorEclr_Enable_Profiling=1\n";
    Vec<wchar_t> out = {};
    CHECK(env_build_block(base, extras, true, &out));
    static const wchar_t expect[] = L"=C:=C:\\x\0COR_X=keep\0ENVIRONMENT=keep\0KEEP=1\0"
                                    L"NoDefaultCurrentDirectoryInExePath=1\0Path=C:\\w\0";
    CHECK(block_equals(out, expect, ARRAY_COUNT(expect)));

    // Not elevated: everything stays, no NoDefaultCurrentDirectoryInExePath=1.
    CHECK(env_build_block(base, extras, false, &out));
    CHECK(block_has(out, L"NODE_OPTIONS=--r") && block_has(out, L"cor_profiler_path=x") && block_has(out, L"env=drop"));
    CHECK(block_has(out, L"PYTHONSTARTUP=a") && block_has(out, L"NoDefaultCurrentDirectoryInExePath=0"));

    // Elevated with an empty base and no extras still gets the one variable.
    static const wchar_t empty[] = L"\0";
    CHECK(env_build_block(empty, nullptr, true, &out));
    static const wchar_t expect2[] = L"NoDefaultCurrentDirectoryInExePath=1\0";
    CHECK(block_equals(out, expect2, ARRAY_COUNT(expect2)));
    vec_free(&out);
}

// ---- program resolution -----------------------------------------------------------------------------------------

static void touch(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

static bool same_path(const wchar_t* a, const wchar_t* b) { return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL; }

TEST(test_resolve_program, "pty: program resolution (PATH only, quoting, spaces)") {
    wchar_t dir_a[MAX_PATH], dir_b[MAX_PATH], dir_cwd[MAX_PATH], planted[MAX_PATH];
    test_temp_path(L"res a", dir_a, MAX_PATH);      // `...\res a\tool.exe` unquoted also reads as `...\res.exe`
    test_temp_path(L"resb", dir_b, MAX_PATH);
    test_temp_path(L"rescwd", dir_cwd, MAX_PATH);
    test_temp_path(L"res.exe", planted, MAX_PATH);
    CreateDirectoryW(dir_a, nullptr);
    CreateDirectoryW(dir_b, nullptr);
    CreateDirectoryW(dir_cwd, nullptr);
    wchar_t f_tool[MAX_PATH], f_batch[MAX_PATH], f_shadow[MAX_PATH], f_cwd[MAX_PATH], f_dir[MAX_PATH], f_exedir[MAX_PATH];
    swprintf(f_tool, MAX_PATH, L"%s\\st-res-tool.exe", dir_b);
    swprintf(f_batch, MAX_PATH, L"%s\\st-res-batch.cmd", dir_b);
    swprintf(f_shadow, MAX_PATH, L"%s\\st-res-shadow.exe", dir_a);
    swprintf(f_cwd, MAX_PATH, L"%s\\st-res-cwdonly.exe", dir_cwd);
    swprintf(f_dir, MAX_PATH, L"%s\\st-res-dir.exe", dir_b);
    touch(f_tool);
    touch(f_batch);
    touch(f_shadow);
    touch(f_cwd);
    CreateDirectoryW(f_dir, nullptr);
    // A program next to the test runner (the exe directory CreateProcessW would search first).
    GetModuleFileNameW(nullptr, f_exedir, MAX_PATH);
    wchar_t* slash = wcsrchr(f_exedir, L'\\');
    if (slash) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - f_exedir), L"st-res-exedir-only.exe");
    touch(f_exedir);

    const wchar_t* ext = L".COM;.EXE;.BAT;.CMD";
    wchar_t dirs[1024];
    swprintf(dirs, 1024, L"relative;C:;.;;\"%s\"", dir_b);     // relative entries are never searched
    wchar_t out[1024];
    wchar_t cmd[1024];

    CHECK(resolve_program(L"st-res-tool -x", dirs, ext, false, out, 1024) == RESOLVE_OK && same_path(out, f_tool));
    CHECK(resolve_program(L"ST-RES-TOOL.EXE", dirs, ext, true, out, 1024) == RESOLVE_OK && same_path(out, f_tool));
    CHECK(resolve_program(L"\"st-res-tool\" a", dirs, ext, false, out, 1024) == RESOLVE_OK && same_path(out, f_tool));
    CHECK(resolve_program(L"st-res-batch arg", dirs, ext, false, out, 1024) == RESOLVE_OK && same_path(out, f_batch));
    CHECK(resolve_program(L"st-res-batch", dirs, L".EXE", false, out, 1024) == RESOLVE_NOT_FOUND && !out[0]);
    CHECK(resolve_program(L"st-res-dir", dirs, ext, false, out, 1024) == RESOLVE_NOT_FOUND);     // a directory

    // Never the current directory, never the exe directory.
    wchar_t old_cwd[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, old_cwd);
    SetCurrentDirectoryW(dir_cwd);
    CHECK(resolve_program(L"st-res-cwdonly", dirs, ext, false, out, 1024) == RESOLVE_NOT_FOUND);
    CHECK(resolve_program(L"st-res-cwdonly.exe", L".", ext, false, out, 1024) == RESOLVE_NOT_FOUND);
    SetCurrentDirectoryW(old_cwd);
    CHECK(resolve_program(L"st-res-exedir-only", dirs, ext, false, out, 1024) == RESOLVE_NOT_FOUND);
    CHECK(resolve_program(L"st-res-exedir-only.exe", dirs, ext, false, out, 1024) == RESOLVE_NOT_FOUND);

    // Relative paths with a directory part depend on the current directory: refused.
    const wchar_t* relative[] = { L".\\st-res-tool.exe", L"resb\\st-res-tool.exe", L"C:st-res-tool.exe",
                                  L"\\st-res-tool.exe", L"\"resb/st-res-tool.exe\" -a", L"../x" };
    for (const wchar_t* r : relative) CHECKF(resolve_program(r, dirs, ext, false, out, 1024) == RESOLVE_RELATIVE, "%ls", r);
    const wchar_t* empty[] = { L"", L"   ", L"\"\" x" };
    for (const wchar_t* e : empty) CHECKF(resolve_program(e, dirs, ext, false, out, 1024) == RESOLVE_EMPTY, "'%ls'", e);
    CHECK(resolve_program(L"Z:\\no\\such\\x.exe -q", dirs, ext, false, out, 1024) == RESOLVE_NOT_FOUND);

    // Quoted absolute path with spaces; ".exe" is appended when there is no extension.
    swprintf(cmd, 1024, L"\"%s\" -a \"b c\"", f_shadow);
    CHECK(resolve_program(cmd, dirs, ext, true, out, 1024) == RESOLVE_OK && same_path(out, f_shadow));
    swprintf(cmd, 1024, L"  \"%s\\st-res-shadow\"", dir_a);
    CHECK(resolve_program(cmd, dirs, ext, true, out, 1024) == RESOLVE_OK && same_path(out, f_shadow));

    // Unquoted absolute path without spaces, arguments after it (also a trailing "." that Win32 would strip).
    swprintf(cmd, 1024, L"%s  a \"b c\" .", f_tool);
    CHECK(resolve_program(cmd, dirs, ext, true, out, 1024) == RESOLVE_OK && same_path(out, f_tool));

    // Unquoted path with spaces: the longest existing interpretation wins over a planted prefix; refused elevated.
    touch(planted);
    swprintf(cmd, 1024, L"%s -a", f_shadow);
    CHECK(resolve_program(cmd, dirs, ext, false, out, 1024) == RESOLVE_OK && same_path(out, f_shadow));
    CHECK(resolve_program(cmd, dirs, ext, true, out, 1024) == RESOLVE_UNQUOTED_SPACES && !out[0]);
    DeleteFileW(planted);
    CHECK(resolve_program(cmd, dirs, ext, false, out, 1024) == RESOLVE_OK && same_path(out, f_shadow));
    CHECK(resolve_program(cmd, dirs, ext, true, out, 1024) == RESOLVE_UNQUOTED_SPACES);

    // Output buffer too small: not found rather than truncated.
    wchar_t tiny[8];
    CHECK(resolve_program(L"st-res-tool", dirs, ext, false, tiny, ARRAY_COUNT(tiny)) == RESOLVE_NOT_FOUND && !tiny[0]);

    DeleteFileW(f_exedir);
    const wchar_t* files[] = { f_tool, f_batch, f_shadow, f_cwd };
    for (const wchar_t* f : files) DeleteFileW(f);
    RemoveDirectoryW(f_dir);
    RemoveDirectoryW(dir_a);
    RemoveDirectoryW(dir_b);
    RemoveDirectoryW(dir_cwd);
}

TEST(test_resolve_pathext, "pty: PATHEXT keeps only what CreateProcess can start") {
    wchar_t saved[1024];
    const DWORD n = GetEnvironmentVariableW(L"PATHEXT", saved, ARRAY_COUNT(saved));
    wchar_t out[64];
    SetEnvironmentVariableW(L"PATHEXT", L".JS;.exe; .CMD ;.exe;.VBS");
    resolve_pathext(out, ARRAY_COUNT(out));
    CHECKF(!wcscmp(out, L".EXE;.CMD"), "'%ls'", out);
    SetEnvironmentVariableW(L"PATHEXT", L".JS");
    resolve_pathext(out, ARRAY_COUNT(out));
    CHECKF(!wcscmp(out, L".COM;.EXE;.BAT;.CMD"), "'%ls'", out);
    SetEnvironmentVariableW(L"PATHEXT", n && n < ARRAY_COUNT(saved) ? saved : nullptr);

    wchar_t* dirs = resolve_search_dirs();
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    CHECK(dirs && !_wcsnicmp(dirs, sys, wcslen(sys)) && dirs[wcslen(sys)] == L';');
    free(dirs);
}

// ---- broker command line ----------------------------------------------------------------------------------------

static bool parse(const wchar_t* a1, const wchar_t* a2, const wchar_t* a3, const wchar_t* a4, int argc = 5,
                  u32* pid_out = nullptr, u64* time_out = nullptr) {
    wchar_t buf[5][160] = {};
    const wchar_t* src[5] = { L"sane-term.exe", a1, a2, a3, a4 };
    wchar_t* argv[6] = {};
    for (int i = 0; i < 5; ++i) {
        if (src[i]) wcsncpy_s(buf[i], src[i], _TRUNCATE);
        argv[i] = buf[i];
    }
    const wchar_t* pipe = nullptr;
    u32 pid = 0;
    u64 t = 0;
    const bool ok = broker_parse_args(argc, argv, &pipe, &pid, &t);
    if (ok && pid_out) *pid_out = pid;
    if (ok && time_out) *time_out = t;
    return ok;
}

TEST(test_broker_args_strict, "pty: broker command line is strict") {
    const wchar_t* pipe = L"\\\\.\\pipe\\sane-term-1234-0123456789abcdef0123456789abcdef";
    u32 pid = 0;
    u64 t = 0;
    CHECK(parse(L"--pty-broker", pipe, L"1234", L"01d9f00000000a01", 5, &pid, &t));
    CHECK(pid == 1234 && t == 0x01d9f00000000a01ull);

    CHECK(!parse(L"--pty-broker", pipe, L"1234", L"01d9f00000000a01", 4));        // argc
    CHECK(!parse(L"--pty-broker", pipe, L"1234", L"01d9f00000000a01", 6));
    CHECK(!parse(L"--pty-brokerx", pipe, L"1234", L"01d9f00000000a01"));
    CHECK(!parse(L"--PTY-BROKER", pipe, L"1234", L"01d9f00000000a01"));
    // pid: must match the pipe name, decimal, no sign / leading zero, fits u32, not 0.
    CHECK(!parse(L"--pty-broker", pipe, L"1235", L"01d9f00000000a01"));
    CHECK(!parse(L"--pty-broker", pipe, L"123", L"01d9f00000000a01"));
    CHECK(!parse(L"--pty-broker", L"\\\\.\\pipe\\sane-term-01234-0123456789abcdef0123456789abcdef", L"01234",
                 L"01d9f00000000a01"));
    CHECK(!parse(L"--pty-broker", L"\\\\.\\pipe\\sane-term-0-0123456789abcdef0123456789abcdef", L"0", L"01d9f00000000a01"));
    CHECK(!parse(L"--pty-broker", L"\\\\.\\pipe\\sane-term-+12-0123456789abcdef0123456789abcdef", L"+12",
                 L"01d9f00000000a01"));
    CHECK(!parse(L"--pty-broker", L"\\\\.\\pipe\\sane-term-4294967296-0123456789abcdef0123456789abcdef", L"4294967296",
                 L"01d9f00000000a01"));
    CHECK(parse(L"--pty-broker", L"\\\\.\\pipe\\sane-term-4294967295-0123456789abcdef0123456789abcdef", L"4294967295",
                L"01d9f00000000a01"));
    // Pipe name: exact prefix, exactly 32 lowercase hex digits, nothing after.
    const wchar_t* bad_names[] = {
        L"\\\\.\\PIPE\\sane-term-1234-0123456789abcdef0123456789abcdef",
        L"\\\\?\\pipe\\sane-term-1234-0123456789abcdef0123456789abcdef",
        L"\\\\.\\pipe\\sane-term-1234-0123456789ABCDEF0123456789abcdef",
        L"\\\\.\\pipe\\sane-term-1234-0123456789abcdef0123456789abcde",
        L"\\\\.\\pipe\\sane-term-1234-0123456789abcdef0123456789abcdef0",
        L"\\\\.\\pipe\\sane-term-1234-0123456789abcdef0123456789abcdef\\..\\..\\C:\\x",
        L"\\\\.\\pipe\\sane-term-1234_0123456789abcdef0123456789abcdef",
        L"\\\\.\\pipe\\sane-term-\\..\\..\\C:\\x",
        L"",
    };
    for (const wchar_t* n : bad_names) CHECKF(!parse(L"--pty-broker", n, L"1234", L"01d9f00000000a01"), "%ls", n);
    // Creation time: exactly 16 lowercase hex digits, not 0.
    const wchar_t* bad_times[] = { L"01d9f00000000a0", L"01d9f00000000a011", L"01D9F00000000A01", L"0000000000000000",
                                   L"01d9f00000000a0g", L"", L"-1d9f00000000a01" };
    for (const wchar_t* b : bad_times) CHECKF(!parse(L"--pty-broker", pipe, L"1234", b), "'%ls'", b);
}
