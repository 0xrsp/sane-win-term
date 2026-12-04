// Live ConPTY sessions: local cmd.exe children and the broker started without UAC (pty_test_broker_without_uac).
// Every wait is bounded so a broken session fails the test instead of hanging the runner.
#include "pty/pty.h"
#include "core/str.h"
#include "core/vec.h"
#include "test.h"
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct Capture {
    CRITICAL_SECTION cs;
    Vec<char> text;                     // all output, NUL-terminated
    HANDLE exited;                      // manual-reset
    std::atomic<u32> exit_calls;
    std::atomic<u32> late_calls;        // callbacks after pty_close returned
    std::atomic<bool> closed;
    std::atomic<bool> after_exit;       // output after on_exit
    u32 exit_code;
    char error[256];
    // Reentrancy check: pty_write from inside on_output once `trigger` shows up.
    std::atomic<Pty*> self;
    const char* trigger;
    const char* reply;
    bool replied;
};
}  // namespace

static void cap_init(Capture* c) {
    InitializeCriticalSection(&c->cs);
    c->text = {};
    c->exited = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->exit_calls = 0;
    c->late_calls = 0;
    c->closed = false;
    c->after_exit = false;
    c->exit_code = 0;
    c->error[0] = 0;
    c->self = nullptr;
    c->trigger = c->reply = nullptr;
    c->replied = false;
}

static void cap_free(Capture* c) {
    DeleteCriticalSection(&c->cs);
    vec_free(&c->text);
    CloseHandle(c->exited);
}

static void cap_output(void* user, const u8* data, u32 len) {
    Capture* c = (Capture*)user;
    if (c->closed) ++c->late_calls;
    if (c->exit_calls) c->after_exit = true;
    EnterCriticalSection(&c->cs);
    if (c->text.count) --c->text.count;    // drop the NUL
    vec_append(&c->text, (const char*)data, len);
    vec_push(&c->text, '\0');
    const bool fire = c->trigger && !c->replied && c->self && strstr(c->text.data, c->trigger);
    if (fire) c->replied = true;
    LeaveCriticalSection(&c->cs);
    if (fire) pty_write(c->self, c->reply, (u32)strlen(c->reply));
}

static void cap_exit(void* user, u32 code, const char* error) {
    Capture* c = (Capture*)user;
    if (c->closed) ++c->late_calls;
    c->exit_code = code;
    str_copy(c->error, sizeof(c->error), error ? error : "");
    ++c->exit_calls;
    SetEvent(c->exited);
}

static bool cap_contains(Capture* c, const char* needle) {
    EnterCriticalSection(&c->cs);
    const bool found = c->text.count && strstr(c->text.data, needle);
    LeaveCriticalSection(&c->cs);
    return found;
}

static bool wait_text(Capture* c, const char* needle, DWORD ms = 10000) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (!cap_contains(c, needle)) {
        if (GetTickCount64() >= end) return false;
        Sleep(10);
    }
    return true;
}

static bool wait_exit(Capture* c, DWORD ms = 10000) { return WaitForSingleObject(c->exited, ms) == WAIT_OBJECT_0; }

static Pty* spawn(Capture* c, const char* cmdline, const char* cwd = nullptr, const char* env = nullptr, bool elevated = false) {
    PtySpawn spec = { cmdline, cwd, env, 100, 30, elevated };
    char err[512] = "";
    Pty* p = pty_spawn(&spec, cap_output, cap_exit, c, err, sizeof(err));
    CHECKF(p != nullptr, "pty_spawn(%s) failed: %s", cmdline, err);
    if (p) c->self = p;
    return p;
}

// Closes and checks the callback contract: on_exit exactly once, nothing after pty_close.
static void close_checked(Pty* p, Capture* c) {
    if (!p) return;
    pty_close(p);
    c->closed = true;
    Sleep(20);
    CHECKF(c->exit_calls == 1, "on_exit ran %u times", (u32)c->exit_calls);
    CHECK(c->late_calls == 0);
    CHECK(!c->after_exit);
}

TEST(test_pty_echo, "pty: cmd /c echo -> output + exit 0") {
    Capture c;
    cap_init(&c);
    Pty* p = spawn(&c, "cmd.exe /c echo hello");
    CHECK(p && pty_pid(p) != 0 && !pty_is_elevated(p) == !pty_process_elevated());
    CHECKF(wait_text(&c, "hello"), "no 'hello' in output");
    CHECK(wait_exit(&c));
    CHECKF(c.exit_code == 0 && !c.error[0], "exit %u '%s'", c.exit_code, c.error);
    CHECK(p && !pty_write(p, "x", 1));     // the session ended
    close_checked(p, &c);
    cap_free(&c);
}

TEST(test_pty_exit_code, "pty: exit code") {
    Capture c;
    cap_init(&c);
    Pty* p = spawn(&c, "cmd.exe /c exit 7");
    CHECK(wait_exit(&c));
    CHECKF(c.exit_code == 7, "exit code %u", c.exit_code);
    close_checked(p, &c);
    cap_free(&c);
}

TEST(test_pty_interactive, "pty: interactive input, write from on_output") {
    Capture c;
    cap_init(&c);
    c.trigger = "trigger-x";
    c.reply = "echo from-callback\r";
    Pty* p = spawn(&c, "cmd.exe /q /k");
    CHECK(pty_write(p, "echo abc-123\r", 13));
    CHECKF(wait_text(&c, "abc-123"), "no echo output");
    CHECK(pty_write(p, "echo trigger-x\r", 15));
    CHECKF(wait_text(&c, "from-callback"), "pty_write from inside on_output didn't arrive");
    pty_resize(p, 0, 5000);    // clamped
    pty_resize(p, 80, 24);
    CHECK(pty_write(p, "exit\r", 5));
    CHECK(wait_exit(&c));
    CHECKF(c.exit_code == 0, "exit code %u", c.exit_code);
    close_checked(p, &c);
    cap_free(&c);
}

TEST(test_pty_env, "pty: environment extras") {
    Capture c;
    cap_init(&c);
    Pty* p = spawn(&c, "cmd.exe /c echo [%ST_TEST_VAR%] [%ST_OTHER%]", nullptr, "ST_TEST_VAR=xyz-42\nst_other=two\n");
    CHECKF(wait_text(&c, "[xyz-42] [two]"), "env extras missing");
    CHECK(wait_exit(&c));
    close_checked(p, &c);
    cap_free(&c);
}

TEST(test_pty_cwd, "pty: start directory + pty_query_cwd") {
    wchar_t dirw[MAX_PATH];
    test_temp_path(L"cwd \u00e9t\u00e9", dirw, MAX_PATH);
    CreateDirectoryW(dirw, nullptr);
    char dir[MAX_PATH * 3];
    utf8_from_wide(dir, sizeof(dir), dirw);
    Capture c;
    cap_init(&c);
    Pty* p = spawn(&c, "cmd.exe /q /k", dir);
    CHECK(pty_write(p, "echo ready-1\r", 13));
    CHECK(wait_text(&c, "ready-1"));
    char got[1024] = "";
    CHECKF(pty_query_cwd(p, got, sizeof(got)), "pty_query_cwd failed");
    wchar_t gotw[1024];
    wide_from_utf8(gotw, 1024, got);
    CHECKF(CompareStringOrdinal(gotw, -1, dirw, -1, TRUE) == CSTR_EQUAL, "cwd '%s' != '%s'", got, dir);
    char tiny[4];
    CHECK(!pty_query_cwd(p, tiny, sizeof(tiny)));
    // cd to a drive root keeps its backslash.
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "cd /d %c:\\\recho ready-2\r", (char)sys[0]);
    CHECK(pty_write(p, cmd, (u32)strlen(cmd)));
    CHECK(wait_text(&c, "ready-2"));
    char root[4] = { (char)sys[0], ':', '\\', 0 };
    CHECKF(pty_query_cwd(p, got, sizeof(got)) && str_ieq(got, root), "root cwd '%s'", got);
    close_checked(p, &c);
    cap_free(&c);
    RemoveDirectoryW(dirw);
}

TEST(test_pty_close_running, "pty: close a running shell") {
    Capture c;
    cap_init(&c);
    Pty* p = spawn(&c, "cmd.exe /k");
    CHECK(wait_text(&c, ">"));
    for (u32 i = 0; i < 20; ++i) pty_resize(p, 40 + i * 3, 10 + i);
    const ULONGLONG t0 = GetTickCount64();
    close_checked(p, &c);
    const ULONGLONG ms = GetTickCount64() - t0;
    CHECKF(ms < 3000, "pty_close took %llu ms", ms);
    cap_free(&c);
}

TEST(test_pty_write_nonblocking, "pty: big write to a child that doesn't read") {
    Capture c;
    cap_init(&c);
    Pty* p = spawn(&c, "ping.exe -n 30 127.0.0.1");
    const u32 n = 1u << 20;
    char* big = (char*)malloc(n);
    memset(big, 'a', n);
    const ULONGLONG t0 = GetTickCount64();
    bool ok = true;
    for (u32 i = 0; i < 4; ++i) ok &= pty_write(p, big, n);
    const ULONGLONG ms = GetTickCount64() - t0;
    CHECK(ok);
    CHECKF(ms < 500, "pty_write blocked for %llu ms", ms);
    free(big);
    const ULONGLONG t1 = GetTickCount64();
    close_checked(p, &c);
    CHECKF(GetTickCount64() - t1 < 5000, "close took too long");
    cap_free(&c);
}

TEST(test_pty_tail_output, "pty: last output of a quickly exiting child arrives") {
    for (u32 round = 0; round < 5; ++round) {
        Capture c;
        cap_init(&c);
        Pty* p = spawn(&c, "cmd.exe /c for /L %i in (1,1,1500) do @echo line-%i");
        CHECK(wait_exit(&c));
        CHECKF(cap_contains(&c, "line-1500"), "round %u: tail of the output lost", round);
        close_checked(p, &c);
        cap_free(&c);
    }
}

TEST(test_pty_bad_cmdline, "pty: bad command line fails synchronously") {
    Capture c;
    cap_init(&c);
    PtySpawn spec = { "Z:\\no\\such\\program-xyz.exe -q", nullptr, nullptr, 80, 25, false };
    char err[512] = "";
    Pty* p = pty_spawn(&spec, cap_output, cap_exit, &c, err, sizeof(err));
    CHECK(p == nullptr);
    CHECKF(err[0] && strstr(err, "program-xyz"), "error '%s'", err);
    spec.cmdline = "";
    CHECK(!pty_spawn(&spec, cap_output, cap_exit, &c, err, sizeof(err)) && err[0]);
    spec.cmdline = "cmd.exe /c echo x";
    spec.cwd = "Z:\\no\\such\\dir-xyz";
    CHECK(!pty_spawn(&spec, cap_output, cap_exit, &c, err, sizeof(err)) && err[0]);
    CHECK(c.exit_calls == 0);
    cap_free(&c);
}

TEST(test_pty_many, "pty: several sessions at once") {
    Capture c[4];
    Pty* p[4];
    for (u32 i = 0; i < 4; ++i) {
        cap_init(&c[i]);
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "cmd.exe /c echo many-%u & exit %u", i, i + 1);
        p[i] = spawn(&c[i], cmd);
    }
    for (u32 i = 0; i < 4; ++i) {
        char want[16];
        snprintf(want, sizeof(want), "many-%u", i);
        CHECK(wait_text(&c[i], want));
        CHECK(wait_exit(&c[i]) && c[i].exit_code == i + 1);
        close_checked(p[i], &c[i]);
        cap_free(&c[i]);
    }
}

// ---- broker (non-elevated, started with CreateProcess) -----------------------------------------------------------

TEST(test_pty_broker_args, "pty: broker rejects bad arguments") {
    struct Case { const wchar_t* args; } cases[] = {
        { L"--pty-broker" },
        { L"--pty-broker \\\\.\\pipe\\other-name 4" },
        { L"--pty-broker \\\\.\\pipe\\sane-term-1-00 notanumber" },
        { L"--pty-broker \\\\.\\pipe\\sane-term-1-00 4" },  // the pipe doesn't exist / pid 4 isn't its server
    };
    for (const Case& k : cases) {
        wchar_t cmd[512];
        swprintf(cmd, 512, L"\"%s\" %s", test_gui_exe(), k.args);
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi = {};
        CHECK(CreateProcessW(test_gui_exe(), cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi));
        if (!pi.hProcess) continue;
        const bool ended = WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0;
        CHECK(ended);
        if (!ended) TerminateProcess(pi.hProcess, 1);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        CHECKF(code != 0, "broker accepted '%ls'", k.args);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

TEST(test_pty_broker_fail, "pty: broker that can't start -> on_exit error") {
    if (pty_process_elevated()) return;     // elevated spawns are local then
    pty_test_broker_without_uac(L"Z:\\no\\such\\broker-xyz.exe");
    Capture c;
    cap_init(&c);
    Pty* p = spawn(&c, "cmd.exe /c echo never", nullptr, nullptr, true);
    CHECK(p && pty_is_elevated(p));
    CHECK(wait_exit(&c));
    CHECKF(c.exit_code == 0xFFFFFFFF && c.error[0], "exit %u '%s'", c.exit_code, c.error);
    CHECK(p && !pty_write(p, "x", 1) && pty_pid(p) == 0);
    close_checked(p, &c);
    cap_free(&c);
}

TEST(test_pty_broker, "pty: elevated sessions through the broker (no UAC)") {
    if (pty_process_elevated()) return;
    pty_test_broker_without_uac(test_gui_exe());
    {
        // Closed while the broker is still starting: on_exit still runs exactly once.
        Capture z;
        cap_init(&z);
        Pty* pz = spawn(&z, "cmd.exe /k", nullptr, nullptr, true);
        close_checked(pz, &z);
        cap_free(&z);
    }
    Capture a, b;
    cap_init(&a);
    cap_init(&b);
    Pty* pa = spawn(&a, "cmd.exe /c echo broker-ok", nullptr, "ST_BROKER_VAR=via-broker", true);
    Pty* pb = spawn(&b, "cmd.exe /q /k", nullptr, "ST_BROKER_VAR=via-broker", true);
    CHECK(pa && pb && pty_is_elevated(pa));
    CHECK(pty_write(pb, "echo typed-early\r", 17));    // may be queued before the broker is up
    CHECKF(wait_text(&a, "broker-ok"), "no output through the broker");
    CHECK(wait_exit(&a));
    CHECKF(a.exit_code == 0 && !a.error[0], "exit %u '%s'", a.exit_code, a.error);
    close_checked(pa, &a);

    CHECKF(wait_text(&b, "typed-early"), "early input lost");
    CHECK(pty_pid(pb) != 0);
    char cwd[512];
    CHECK(!pty_query_cwd(pb, cwd, sizeof(cwd)));
    pty_resize(pb, 50, 20);
    CHECK(pty_write(pb, "echo [%ST_BROKER_VAR%]\r", 23));
    CHECK(wait_text(&b, "[via-broker]"));
    CHECK(pty_write(pb, "mode con\r", 9));
    CHECKF(wait_text(&b, "50"), "resize not applied");
    // Second concurrent session while b runs, with a reply written from on_output.
    Capture d;
    cap_init(&d);
    d.trigger = "second-x";
    d.reply = "echo second-reply\r";
    Pty* pd = spawn(&d, "cmd.exe /q /k", nullptr, nullptr, true);
    CHECK(pty_write(pd, "echo second-x\r", 14));
    CHECK(wait_text(&d, "second-reply"));
    CHECK(pty_write(pd, "exit 3\r", 7));
    CHECK(wait_exit(&d) && d.exit_code == 3);
    close_checked(pd, &d);
    cap_free(&d);

    const ULONGLONG t0 = GetTickCount64();
    close_checked(pb, &b);     // running: closed through the broker
    CHECKF(GetTickCount64() - t0 < 5000, "broker close took too long");
    cap_free(&a);
    cap_free(&b);

    // Closed right after the SPAWN went out.
    Capture y;
    cap_init(&y);
    Pty* py = spawn(&y, "cmd.exe /k", nullptr, nullptr, true);
    close_checked(py, &y);
    cap_free(&y);

    // The connection stays up: another session reuses it.
    Capture e;
    cap_init(&e);
    Pty* pe = spawn(&e, "cmd.exe /c exit 5", nullptr, nullptr, true);
    CHECK(wait_exit(&e) && e.exit_code == 5);
    close_checked(pe, &e);
    cap_free(&e);
    // A failing spawn reports its error through on_exit.
    Capture f;
    cap_init(&f);
    Pty* pf = spawn(&f, "Z:\\no\\such\\program-xyz.exe", nullptr, nullptr, true);
    CHECK(wait_exit(&f));
    CHECKF(f.exit_code == 0xFFFFFFFF && strstr(f.error, "program-xyz"), "error '%s'", f.error);
    close_checked(pf, &f);
    cap_free(&f);
}

// The broker this process started (a child sane-term.exe), 0 if none.
static u32 find_broker_pid() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W e = { sizeof(e) };
    u32 pid = 0;
    for (BOOL ok = Process32FirstW(snap, &e); ok && !pid; ok = Process32NextW(snap, &e))
        if (e.th32ParentProcessID == GetCurrentProcessId() && !_wcsicmp(e.szExeFile, L"sane-term.exe")) pid = e.th32ProcessID;
    CloseHandle(snap);
    return pid;
}

TEST(test_pty_broker_dies, "pty: broker dies -> sessions end with an error, next spawn restarts it") {
    if (pty_process_elevated()) return;
    pty_test_broker_without_uac(test_gui_exe());
    Capture a;
    cap_init(&a);
    Pty* pa = spawn(&a, "cmd.exe /q /k", nullptr, nullptr, true);
    CHECK(pty_write(pa, "echo alive-1\r", 13));
    CHECK(wait_text(&a, "alive-1"));
    const u32 child = pty_pid(pa);
    const u32 broker = find_broker_pid();
    CHECK(broker != 0 && child != 0);
    HANDLE hb = broker ? OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, broker) : nullptr;
    HANDLE hc = child ? OpenProcess(SYNCHRONIZE, FALSE, child) : nullptr;
    CHECK(hb && TerminateProcess(hb, 9));
    CHECK(wait_exit(&a));
    CHECKF(a.exit_code == 0xFFFFFFFF && a.error[0], "exit %u '%s'", a.exit_code, a.error);
    CHECK(!pty_write(pa, "x", 1));
    CHECKF(!hc || WaitForSingleObject(hc, 10000) == WAIT_OBJECT_0, "the broker's child survived it");
    if (hb) CloseHandle(hb);
    if (hc) CloseHandle(hc);
    close_checked(pa, &a);
    cap_free(&a);

    Capture b;
    cap_init(&b);
    Pty* pb = spawn(&b, "cmd.exe /c echo restarted-ok", nullptr, nullptr, true);
    CHECK(wait_text(&b, "restarted-ok"));
    CHECK(wait_exit(&b) && b.exit_code == 0);
    close_checked(pb, &b);
    cap_free(&b);
}
