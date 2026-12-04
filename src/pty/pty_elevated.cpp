// GUI side of the elevated broker (DESIGN.md §5). One connection per process, started on demand by the first
// elevated spawn on a worker thread (UAC prompt). Threads of a live connection:
//   reader  reads broker frames and dispatches them to sessions by id; on disconnect it tears the connection down
//           and ends every session that was running in the broker with an error.
//   writer  sends the queued frames (pty_write / resize / close never block on the pipe).
// Locking: g_conn.lock guards the connection state, the session table and every RemotePty::state. Callbacks run
// with the session's cb_lock held and g_conn.lock released (lock order g_conn.lock -> cb_lock), so a callback may
// call pty_write; pty_close removes the session from the table, then takes cb_lock to wait out a running callback.
#include "pty/pty_internal.h"
#include "pty/proto.h"
#include "core/str.h"
#include <objbase.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" BOOLEAN NTAPI SystemFunction036(PVOID buffer, ULONG length);     // RtlGenRandom (advapi32)

namespace {
enum SessionState {
    RS_PENDING,     // waiting for the broker
    RS_SENT,        // SPAWN queued / sent
    RS_RUNNING,     // SPAWNED received
    RS_FAILED,      // ends with `error`; on_exit not delivered yet
    RS_ENDED,       // on_exit delivered (or being delivered)
};
enum ConnState { CONN_NONE, CONN_STARTING, CONN_UP, CONN_STOPPING };
}  // namespace

struct RemotePty {
    u32 id;
    SessionState state;             // g_conn.lock
    PtyOutputFn on_output;
    PtyExitFn on_exit;
    void* user;
    char* cmdline;                  // one allocation with cwd and env
    char* cwd;
    char* env;
    u32 cols, rows;                 // latest size, sent with SPAWN
    Vec<u8> early_input;            // typed before SPAWN went out (bounded)
    std::atomic<u32> pid;
    SRWLOCK cb_lock;                // held while a callback runs
    bool closed;                    // cb_lock: pty_close started, no more callbacks
    bool exit_done;                 // cb_lock: on_exit delivered
    HANDLE exit_event;              // set once on_exit was delivered (or will never be)
    char error[256];                // RS_FAILED message
};

namespace {
struct Conn {
    SRWLOCK lock;
    CONDITION_VARIABLE wake;        // writer: queue not empty / stop
    ConnState state;
    Vec<RemotePty*> sessions;
    u32 next_id;
    HANDLE pipe;                    // broker pipe (overlapped)
    HANDLE broker;                  // broker process
    HANDLE stop;                    // manual-reset: tear the connection down
    HANDLE writer;
    Vec<u8> queue;                  // frames waiting for the writer
    bool writer_stop;
    bool test_mode;
    wchar_t test_exe[MAX_PATH];
};
}  // namespace

static Conn g_conn = { SRWLOCK_INIT, CONDITION_VARIABLE_INIT };

constexpr DWORD CONNECT_TIMEOUT_MS = 15000;
constexpr DWORD CLOSE_WAIT_MS = 5000;
constexpr u32 MAX_EARLY_INPUT = 64 * 1024;
constexpr u32 MAX_QUEUED_FRAMES = PTY_MAX_QUEUED_INPUT + (2u << 20);

static DWORD WINAPI start_main(void*);

// ---- with g_conn.lock held ---------------------------------------------------------------------------------------

static RemotePty* find_session(u32 id) {
    for (u32 i = 0; i < g_conn.sessions.count; ++i)
        if (g_conn.sessions.data[i]->id == id) return g_conn.sessions.data[i];
    return nullptr;
}

static bool queue_frame(u32 id, u8 type, const void* data, u32 len) {
    if (g_conn.queue.count > MAX_QUEUED_FRAMES || !proto_write(&g_conn.queue, id, type, data, len)) return false;
    WakeConditionVariable(&g_conn.wake);
    return true;
}

static void queue_input(RemotePty* s, const u8* data, u32 len, bool* ok) {
    while (*ok && len) {
        const u32 n = len < PROTO_MAX_PAYLOAD ? len : PROTO_MAX_PAYLOAD;
        *ok = queue_frame(s->id, PROTO_INPUT, data, n);
        data += n;
        len -= n;
    }
}

static void queue_spawn(RemotePty* s) {
    ProtoSpawnMsg m = { s->cols, s->rows, s->cmdline, (u32)strlen(s->cmdline), s->cwd, (u32)strlen(s->cwd), s->env,
                        (u32)strlen(s->env) };
    if (g_conn.queue.count > MAX_QUEUED_FRAMES || !proto_write_spawn(&g_conn.queue, s->id, &m)) {
        s->state = RS_FAILED;
        str_copy(s->error, sizeof(s->error), "Could not send the command to the elevated helper");
        return;
    }
    WakeConditionVariable(&g_conn.wake);
    s->state = RS_SENT;
    bool ok = true;
    queue_input(s, s->early_input.data, s->early_input.count, &ok);
    vec_free(&s->early_input);
}

// Starts the worker that launches the broker (state must be CONN_NONE). Sessions stay pending until it connects.
static void start_connecting() {
    g_conn.state = CONN_STARTING;
    HANDLE t = start_thread(start_main, nullptr, false);
    if (t) {
        CloseHandle(t);
        return;
    }
    g_conn.state = CONN_NONE;
    char msg[256];
    win_error_text("Could not start the elevated helper", GetLastError(), msg, sizeof(msg));
    for (u32 i = 0; i < g_conn.sessions.count; ++i) {
        RemotePty* s = g_conn.sessions.data[i];
        if (s->state != RS_PENDING) continue;
        s->state = RS_FAILED;
        str_copy(s->error, sizeof(s->error), msg);
    }
}

// ---- callbacks (g_conn.lock not held) ----------------------------------------------------------------------------

// Delivers on_exit to every RS_FAILED session, one at a time. Must not be called with g_conn.lock held.
static void deliver_failures() {
    for (;;) {
        AcquireSRWLockExclusive(&g_conn.lock);
        RemotePty* s = nullptr;
        for (u32 i = 0; i < g_conn.sessions.count && !s; ++i)
            if (g_conn.sessions.data[i]->state == RS_FAILED) s = g_conn.sessions.data[i];
        if (!s) {
            ReleaseSRWLockExclusive(&g_conn.lock);
            return;
        }
        s->state = RS_ENDED;
        AcquireSRWLockExclusive(&s->cb_lock);
        ReleaseSRWLockExclusive(&g_conn.lock);
        if (!s->closed && !s->exit_done) {
            s->exit_done = true;
            s->on_exit(s->user, 0xFFFFFFFF, s->error);
        }
        SetEvent(s->exit_event);
        ReleaseSRWLockExclusive(&s->cb_lock);
    }
}

static DWORD WINAPI deliver_failures_main(void*) {
    deliver_failures();
    return 0;
}

// pty_close of a session whose on_exit hasn't run: the session is no longer in the table.
static DWORD WINAPI closed_exit_main(void* arg) {
    RemotePty* s = (RemotePty*)arg;
    AcquireSRWLockExclusive(&s->cb_lock);
    if (!s->exit_done) {
        s->exit_done = true;
        s->on_exit(s->user, 0xFFFFFFFF, "Closed");
    }
    ReleaseSRWLockExclusive(&s->cb_lock);
    return 0;
}

// Applies one broker frame to its session and runs the callback it implies.
static void dispatch(const ProtoFrame* f) {
    AcquireSRWLockExclusive(&g_conn.lock);
    RemotePty* s = find_session(f->session);
    if (!s || s->state == RS_ENDED || s->state == RS_FAILED) {
        ReleaseSRWLockExclusive(&g_conn.lock);
        return;
    }
    if (f->type == PROTO_SPAWNED) {
        s->pid = proto_get_u32(f->payload);
        s->state = RS_RUNNING;
        ReleaseSRWLockExclusive(&g_conn.lock);
        return;
    }
    if (f->type == PROTO_EXITED || f->type == PROTO_SPAWN_FAILED) s->state = RS_ENDED;
    AcquireSRWLockExclusive(&s->cb_lock);
    ReleaseSRWLockExclusive(&g_conn.lock);
    if (!s->closed && !s->exit_done) {
        if (f->type == PROTO_OUTPUT) {
            if (f->len) s->on_output(s->user, f->payload, f->len);
        } else if (f->type == PROTO_EXITED) {
            s->exit_done = true;
            s->on_exit(s->user, proto_get_u32(f->payload), nullptr);
        } else if (f->type == PROTO_SPAWN_FAILED) {
            char msg[PROTO_MAX_MESSAGE + 1];
            memcpy(msg, f->payload, f->len);
            msg[f->len] = 0;
            if (!msg[0]) str_copy(msg, sizeof(msg), "The elevated helper could not start the command");
            s->exit_done = true;
            s->on_exit(s->user, 0xFFFFFFFF, msg);
        }
    }
    if (f->type != PROTO_OUTPUT) SetEvent(s->exit_event);
    ReleaseSRWLockExclusive(&s->cb_lock);
}

// ---- connection threads ------------------------------------------------------------------------------------------

static DWORD WINAPI writer_main(void*) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Vec<u8> sending = {};
    for (bool ok = ev != nullptr; ok;) {
        AcquireSRWLockExclusive(&g_conn.lock);
        while (!g_conn.queue.count && !g_conn.writer_stop) SleepConditionVariableSRW(&g_conn.wake, &g_conn.lock, INFINITE, 0);
        if (g_conn.writer_stop) {
            ReleaseSRWLockExclusive(&g_conn.lock);
            break;
        }
        const Vec<u8> t = sending;
        sending = g_conn.queue;
        g_conn.queue = t;
        ReleaseSRWLockExclusive(&g_conn.lock);
        ok = pipe_write_all(g_conn.pipe, sending.data, sending.count, ev, &g_conn.stop, 1);
        sending.count = 0;
    }
    SetEvent(g_conn.stop);  // a broken pipe ends the reader too
    vec_free(&sending);
    if (ev) CloseHandle(ev);
    return 0;
}

static DWORD WINAPI reader_main(void*) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE aborts[2] = { g_conn.stop, g_conn.broker };
    ProtoReader rd = {};
    rd.dir = PROTO_TO_GUI;
    u8* buf = (u8*)malloc(65536);
    for (bool ok = ev && buf; ok;) {
        u32 got = 0;
        ok = pipe_read(g_conn.pipe, buf, 65536, &got, ev, aborts, 2) && proto_reader_feed(&rd, buf, got);
        ProtoFrame f;
        ProtoResult r;
        while (ok && (r = proto_reader_next(&rd, &f)) == PROTO_FRAME) dispatch(&f);
        if (ok && r == PROTO_MALFORMED) ok = false;
    }
    proto_reader_free(&rd);
    free(buf);
    if (ev) CloseHandle(ev);

    // Tear down: stop the writer, close the pipe (the broker sees it break and ends its sessions).
    AcquireSRWLockExclusive(&g_conn.lock);
    g_conn.state = CONN_STOPPING;
    g_conn.writer_stop = true;
    ReleaseSRWLockExclusive(&g_conn.lock);
    WakeAllConditionVariable(&g_conn.wake);
    SetEvent(g_conn.stop);
    WaitForSingleObject(g_conn.writer, INFINITE);

    AcquireSRWLockExclusive(&g_conn.lock);
    const HANDLE hs[] = { g_conn.writer, g_conn.pipe, g_conn.broker, g_conn.stop };
    for (HANDLE h : hs) CloseHandle(h);
    g_conn.writer = g_conn.pipe = g_conn.broker = g_conn.stop = nullptr;
    vec_free(&g_conn.queue);
    g_conn.writer_stop = false;
    g_conn.state = CONN_NONE;
    bool pending = false;
    for (u32 i = 0; i < g_conn.sessions.count; ++i) {
        RemotePty* s = g_conn.sessions.data[i];
        if (s->state == RS_SENT || s->state == RS_RUNNING) {
            s->state = RS_FAILED;
            str_copy(s->error, sizeof(s->error), "The elevated helper process ended");
        }
        pending |= s->state == RS_PENDING;
    }
    if (pending) start_connecting();    // spawned while the old connection was going down
    ReleaseSRWLockExclusive(&g_conn.lock);
    deliver_failures();
    return 0;
}

// ---- broker launch -----------------------------------------------------------------------------------------------

// Waits for the broker to connect and checks that the client is the process we launched.
static bool wait_for_broker(HANDLE pipe, HANDLE broker, char* err, u32 cap) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) {
        win_error_text("Could not wait for the elevated helper", GetLastError(), err, cap);
        return false;
    }
    const DWORD broker_pid = GetProcessId(broker);
    const ULONGLONG deadline = GetTickCount64() + CONNECT_TIMEOUT_MS;
    bool ok = false;
    for (;;) {
        OVERLAPPED ov = {};
        ov.hEvent = ev;
        ResetEvent(ev);
        bool connected = ConnectNamedPipe(pipe, &ov) != 0;
        DWORD e = connected ? 0 : GetLastError();
        if (e == ERROR_PIPE_CONNECTED) connected = true;
        else if (e == ERROR_IO_PENDING) {
            const ULONGLONG now = GetTickCount64();
            const DWORD left = now < deadline ? (DWORD)(deadline - now) : 0;
            const HANDLE waits[2] = { ev, broker };
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, left);
            DWORD dummy = 0;
            if (w == WAIT_OBJECT_0) connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE) != 0;
            else {
                CancelIoEx(pipe, &ov);
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                str_copy(err, cap, w == WAIT_OBJECT_0 + 1 ? "The elevated helper exited before connecting"
                                                          : "The elevated helper did not connect");
                break;
            }
        }
        if (!connected) {
            win_error_text("The elevated helper could not connect", e ? e : GetLastError(), err, cap);
            break;
        }
        ULONG client = 0;
        if (GetNamedPipeClientProcessId(pipe, &client) && client == broker_pid) {
            ok = true;
            break;
        }
        DisconnectNamedPipe(pipe);      // someone else got in first: drop them, keep waiting for ours
        if (GetTickCount64() >= deadline) {
            str_copy(err, cap, "The elevated helper did not connect");
            break;
        }
    }
    CloseHandle(ev);
    return ok;
}

// Creates the pipe, launches the broker (UAC prompt, or a plain process in test mode) and waits for it.
static bool launch_broker(HANDLE* out_pipe, HANDLE* out_process, char* err, u32 cap) {
    u8 rnd[16];
    if (!SystemFunction036(rnd, sizeof(rnd))) {
        str_copy(err, cap, "Could not start the elevated helper: no random numbers");
        return false;
    }
    wchar_t name[96];
    int n = swprintf(name, ARRAY_COUNT(name), L"\\\\.\\pipe\\sane-term-%lu-", GetCurrentProcessId());
    for (u32 i = 0; i < 16; ++i) n += swprintf(name + n, ARRAY_COUNT(name) - n, L"%02x", rnd[i]);
    HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536,
                                   65536, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        win_error_text("Could not create the helper pipe", GetLastError(), err, cap);
        return false;
    }

    wchar_t exe[MAX_PATH];
    AcquireSRWLockShared(&g_conn.lock);
    const bool test_mode = g_conn.test_mode;
    wcscpy_s(exe, g_conn.test_exe);
    ReleaseSRWLockShared(&g_conn.lock);
    if (!exe[0] && !GetModuleFileNameW(nullptr, exe, MAX_PATH)) exe[0] = 0;
    wchar_t params[160];
    swprintf(params, ARRAY_COUNT(params), L"--pty-broker %s %lu", name, GetCurrentProcessId());

    HANDLE process = nullptr;
    if (test_mode) {
        wchar_t cmd[MAX_PATH + 200];
        swprintf(cmd, ARRAY_COUNT(cmd), L"\"%s\" %s", exe, params);
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi = {};
        if (CreateProcessW(exe, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            process = pi.hProcess;
        } else {
            win_error_text("Could not start the elevated helper", GetLastError(), err, cap);
        }
    } else {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW sei = { sizeof(sei) };
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"runas";
        sei.lpFile = exe;
        sei.lpParameters = params;
        sei.nShow = SW_HIDE;
        // Own the UAC prompt by our window when it's in front, so the prompt doesn't open behind it.
        HWND fg = GetForegroundWindow();
        DWORD fg_pid = 0;
        if (fg && GetWindowThreadProcessId(fg, &fg_pid) && fg_pid == GetCurrentProcessId()) sei.hwnd = fg;
        if (ShellExecuteExW(&sei)) process = sei.hProcess;
        const DWORD e = GetLastError();
        if (!process) {
            if (e == ERROR_CANCELLED) str_copy(err, cap, "Elevation was cancelled");
            else win_error_text("Could not start the elevated helper", e, err, cap);
        }
        if (SUCCEEDED(co)) CoUninitialize();
    }
    if (!process) {
        CloseHandle(pipe);
        return false;
    }
    if (!wait_for_broker(pipe, process, err, cap)) {
        CloseHandle(pipe);      // the broker can't connect any more and exits on its own
        CloseHandle(process);
        return false;
    }
    *out_pipe = pipe;
    *out_process = process;
    return true;
}

static DWORD WINAPI start_main(void*) {
    char err[256] = "";
    HANDLE pipe = nullptr, process = nullptr;
    bool ok = launch_broker(&pipe, &process, err, sizeof(err));

    AcquireSRWLockExclusive(&g_conn.lock);
    if (ok) {
        g_conn.pipe = pipe;
        g_conn.broker = process;
        g_conn.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_conn.writer_stop = false;
        g_conn.writer = g_conn.stop ? start_thread(writer_main, nullptr, false) : nullptr;
        HANDLE reader = g_conn.writer ? start_thread(reader_main, nullptr, false) : nullptr;
        if (reader) {
            CloseHandle(reader);    // the reader cleans up the connection when it ends
            g_conn.state = CONN_UP;
            for (u32 i = 0; i < g_conn.sessions.count; ++i)
                if (g_conn.sessions.data[i]->state == RS_PENDING) queue_spawn(g_conn.sessions.data[i]);
        } else {
            win_error_text("Could not start the elevated helper", GetLastError(), err, sizeof(err));
            if (g_conn.writer) {
                g_conn.writer_stop = true;
                WakeAllConditionVariable(&g_conn.wake);
                ReleaseSRWLockExclusive(&g_conn.lock);
                WaitForSingleObject(g_conn.writer, INFINITE);
                AcquireSRWLockExclusive(&g_conn.lock);
                CloseHandle(g_conn.writer);
            }
            const HANDLE hs[] = { g_conn.pipe, g_conn.broker, g_conn.stop };
            for (HANDLE h : hs)
                if (h) CloseHandle(h);
            g_conn.writer = g_conn.pipe = g_conn.broker = g_conn.stop = nullptr;
            g_conn.writer_stop = false;
            ok = false;
        }
    }
    if (!ok) {
        g_conn.state = CONN_NONE;
        for (u32 i = 0; i < g_conn.sessions.count; ++i) {
            RemotePty* s = g_conn.sessions.data[i];
            if (s->state != RS_PENDING) continue;
            s->state = RS_FAILED;
            str_copy(s->error, sizeof(s->error), err[0] ? err : "Could not start the elevated helper");
        }
    }
    ReleaseSRWLockExclusive(&g_conn.lock);
    deliver_failures();
    return 0;
}

// ---- remote_* ----------------------------------------------------------------------------------------------------

static void free_session(RemotePty* s) {
    if (s->exit_event) CloseHandle(s->exit_event);
    vec_free(&s->early_input);
    free(s->cmdline);
    free(s);
}

RemotePty* remote_spawn(const PtySpawn* spec, PtyOutputFn on_output, PtyExitFn on_exit, void* user, char* err, u32 err_cap) {
    // The broker's own current directory is meaningless to the user: always send one.
    char here[1024] = "";
    const char* cwd = spec->cwd && *spec->cwd ? spec->cwd : here;
    if (cwd == here) {
        wchar_t w[MAX_PATH];
        const DWORD n = GetCurrentDirectoryW(MAX_PATH, w);
        if (n && n < MAX_PATH) utf8_from_wide(here, sizeof(here), w);
    }
    const char* env = spec->env ? spec->env : "";
    const size_t lc = strlen(spec->cmdline), lw = strlen(cwd), le = strlen(env);
    if (lc == 0 || lc > PROTO_MAX_CMDLINE || lw > PROTO_MAX_CWD || le > PROTO_MAX_ENV) {
        str_copy(err, err_cap, "The command line, start directory or environment is empty or too long");
        return nullptr;
    }
    RemotePty* s = (RemotePty*)calloc(1, sizeof(RemotePty));
    char* strs = (char*)malloc(lc + lw + le + 3);
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!s || !strs || !ev) {
        free(s);
        free(strs);
        if (ev) CloseHandle(ev);
        str_copy(err, err_cap, "Out of memory");
        return nullptr;
    }
    s->cmdline = strs;
    memcpy(s->cmdline, spec->cmdline, lc + 1);
    s->cwd = s->cmdline + lc + 1;
    memcpy(s->cwd, cwd, lw + 1);
    s->env = s->cwd + lw + 1;
    memcpy(s->env, env, le + 1);
    s->cols = pty_clamp_size(spec->cols);
    s->rows = pty_clamp_size(spec->rows);
    s->on_output = on_output;
    s->on_exit = on_exit;
    s->user = user;
    s->exit_event = ev;
    InitializeSRWLock(&s->cb_lock);

    AcquireSRWLockExclusive(&g_conn.lock);
    if (++g_conn.next_id == 0) ++g_conn.next_id;
    s->id = g_conn.next_id;
    if (!vec_push(&g_conn.sessions, s)) {
        ReleaseSRWLockExclusive(&g_conn.lock);
        free_session(s);
        str_copy(err, err_cap, "Out of memory");
        return nullptr;
    }
    s->state = RS_PENDING;
    if (g_conn.state == CONN_UP) queue_spawn(s);
    else if (g_conn.state == CONN_NONE) start_connecting();
    const bool failed = s->state == RS_FAILED;
    ReleaseSRWLockExclusive(&g_conn.lock);
    if (failed) {   // report asynchronously like every elevated failure
        HANDLE t = start_thread(deliver_failures_main, nullptr, false);
        if (t) CloseHandle(t);
    }
    return s;
}

bool remote_write(RemotePty* s, const void* data, u32 len) {
    AcquireSRWLockExclusive(&g_conn.lock);
    bool ok = true;
    if (s->state == RS_PENDING)
        ok = len <= MAX_EARLY_INPUT - s->early_input.count && vec_append(&s->early_input, (const u8*)data, len);
    else if (s->state == RS_SENT || s->state == RS_RUNNING) queue_input(s, (const u8*)data, len, &ok);
    else ok = false;
    ReleaseSRWLockExclusive(&g_conn.lock);
    return ok;
}

void remote_resize(RemotePty* s, u32 cols, u32 rows) {
    AcquireSRWLockExclusive(&g_conn.lock);
    s->cols = pty_clamp_size(cols);
    s->rows = pty_clamp_size(rows);
    if ((s->state == RS_SENT || s->state == RS_RUNNING) && g_conn.queue.count <= MAX_QUEUED_FRAMES &&
        proto_write_size(&g_conn.queue, s->id, PROTO_RESIZE, s->cols, s->rows))
        WakeConditionVariable(&g_conn.wake);
    ReleaseSRWLockExclusive(&g_conn.lock);
}

void remote_close(RemotePty* s) {
    if (!s) return;
    AcquireSRWLockExclusive(&g_conn.lock);
    const bool running = s->state == RS_SENT || s->state == RS_RUNNING;
    if (running) queue_frame(s->id, PROTO_CLOSE, nullptr, 0);
    ReleaseSRWLockExclusive(&g_conn.lock);
    // The broker closes the session and answers EXITED, which delivers on_exit on the reader thread.
    if (running) WaitForSingleObject(s->exit_event, CLOSE_WAIT_MS);

    AcquireSRWLockExclusive(&g_conn.lock);
    for (u32 i = 0; i < g_conn.sessions.count; ++i)
        if (g_conn.sessions.data[i] == s) {
            g_conn.sessions.data[i] = g_conn.sessions.data[--g_conn.sessions.count];
            break;
        }
    ReleaseSRWLockExclusive(&g_conn.lock);
    // Out of the table: no new callback can start. If on_exit hasn't run (still waiting for UAC, or the broker
    // didn't answer), run it now on a helper thread so it stays the last callback, exactly once.
    AcquireSRWLockExclusive(&s->cb_lock);   // waits for a callback that is still running
    const bool need_exit = !s->exit_done;
    ReleaseSRWLockExclusive(&s->cb_lock);
    if (need_exit) {
        HANDLE t = start_thread(closed_exit_main, s, false);
        if (t) {
            WaitForSingleObject(t, INFINITE);
            CloseHandle(t);
        }
    }
    AcquireSRWLockExclusive(&s->cb_lock);
    s->closed = true;
    ReleaseSRWLockExclusive(&s->cb_lock);
    free_session(s);
}

u32 remote_pid(const RemotePty* s) { return s->pid; }

void remote_set_test_exe(const wchar_t* exe) {
    AcquireSRWLockExclusive(&g_conn.lock);
    g_conn.test_mode = true;
    g_conn.test_exe[0] = 0;
    if (exe) wcsncpy_s(g_conn.test_exe, exe, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_conn.lock);
}
