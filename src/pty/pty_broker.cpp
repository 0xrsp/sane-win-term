// The elevated broker process (`sane-term.exe --pty-broker <pipe> <gui-pid>`, DESIGN.md §5). It connects to the
// GUI's pipe as the only client, checks that the pipe server is the GUI it was started for, and hosts local ConPTY
// sessions on the GUI's behalf until the pipe breaks or the GUI exits. Frames from the GUI are validated by the
// protocol reader; a malformed one ends the broker. The main thread reads and dispatches; session threads write
// OUTPUT / EXITED frames under one write lock.
#include "pty/pty_internal.h"
#include "pty/proto.h"
#include "core/str.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

namespace {
struct BrokerSession {
    u32 id;
    LocalPty* pty;
};

struct Broker {
    HANDLE pipe;
    HANDLE gui;                 // the GUI process (SYNCHRONIZE)
    HANDLE stop;                // manual-reset: shutting down, abort pending writes
    SRWLOCK write_lock;
    HANDLE write_event;         // write_lock
    bool broken;                // write_lock
    Vec<BrokerSession*> sessions;   // main thread only
};
}  // namespace

static Broker g_broker;

constexpr u32 MAX_BROKER_SESSIONS = 1024;
constexpr wchar_t PIPE_PREFIX[] = L"\\\\.\\pipe\\sane-term-";

static void broker_send(u32 session, u8 type, const void* payload, u32 len) {
    u8 header[PROTO_HEADER_SIZE];
    proto_put_header(header, session, type, len);
    const HANDLE aborts[2] = { g_broker.gui, g_broker.stop };
    AcquireSRWLockExclusive(&g_broker.write_lock);
    if (!g_broker.broken) {
        const bool ok = pipe_write_all(g_broker.pipe, header, sizeof(header), g_broker.write_event, aborts, 2) &&
                        (!len || pipe_write_all(g_broker.pipe, payload, len, g_broker.write_event, aborts, 2));
        if (!ok) {
            g_broker.broken = true;
            SetEvent(g_broker.stop);    // ends the main loop
        }
    }
    ReleaseSRWLockExclusive(&g_broker.write_lock);
}

static void send_u32(u32 session, u8 type, u32 v) {
    const u8 b[4] = { (u8)v, (u8)(v >> 8), (u8)(v >> 16), (u8)(v >> 24) };
    broker_send(session, type, b, 4);
}

static void on_session_output(void* user, const u8* data, u32 len) {
    broker_send(((BrokerSession*)user)->id, PROTO_OUTPUT, data, len);
}

static void on_session_exit(void* user, u32 code, const char*) {
    send_u32(((BrokerSession*)user)->id, PROTO_EXITED, code);
}

static i32 find_session(u32 id) {
    for (u32 i = 0; i < g_broker.sessions.count; ++i)
        if (g_broker.sessions.data[i]->id == id) return (i32)i;
    return -1;
}

static void spawn_failed(u32 id, const char* msg) { broker_send(id, PROTO_SPAWN_FAILED, msg, (u32)strnlen(msg, PROTO_MAX_MESSAGE)); }

static void handle_spawn(const ProtoFrame* f) {
    ProtoSpawnMsg m;
    if (!proto_parse_spawn(f->payload, f->len, &m)) return;    // already validated by the reader
    if (find_session(f->session) >= 0) return spawn_failed(f->session, "Duplicate session id");
    if (g_broker.sessions.count >= MAX_BROKER_SESSIONS) return spawn_failed(f->session, "Too many elevated sessions");
    char* strs = (char*)malloc((size_t)m.cmdline_len + m.cwd_len + m.env_len + 3);
    BrokerSession* s = (BrokerSession*)calloc(1, sizeof(BrokerSession));
    if (!strs || !s || !vec_reserve(&g_broker.sessions, g_broker.sessions.count + 1)) {
        free(strs);
        free(s);
        return spawn_failed(f->session, "Out of memory");
    }
    char* cmd = strs;
    char* cwd = cmd + m.cmdline_len + 1;
    char* env = cwd + m.cwd_len + 1;
    memcpy(cmd, m.cmdline, m.cmdline_len);
    cmd[m.cmdline_len] = 0;
    memcpy(cwd, m.cwd, m.cwd_len);
    cwd[m.cwd_len] = 0;
    memcpy(env, m.env, m.env_len);
    env[m.env_len] = 0;

    s->id = f->session;
    PtySpawn spec = { cmd, cwd, env, m.cols, m.rows, false };
    char err[512] = "";
    s->pty = local_spawn(&spec, on_session_output, on_session_exit, s, err, sizeof(err));
    free(strs);
    if (!s->pty) {
        free(s);
        return spawn_failed(f->session, err[0] ? err : "Could not start the command");
    }
    vec_push(&g_broker.sessions, s);    // reserved above
    // OUTPUT may already be on its way: the GUI accepts output before SPAWNED.
    send_u32(s->id, PROTO_SPAWNED, local_pid(s->pty));
}

static void close_session(u32 index) {
    BrokerSession* s = g_broker.sessions.data[index];
    g_broker.sessions.data[index] = g_broker.sessions.data[--g_broker.sessions.count];
    local_close(s->pty);    // sends EXITED from its reader thread
    free(s);
}

static void handle_frame(const ProtoFrame* f) {
    if (f->type == PROTO_SPAWN) return handle_spawn(f);
    const i32 i = find_session(f->session);
    if (i < 0) return;      // already closed / never started: ignore
    LocalPty* p = g_broker.sessions.data[i]->pty;
    switch (f->type) {
        case PROTO_INPUT: local_write(p, f->payload, f->len); break;
        case PROTO_RESIZE: local_resize(p, proto_get_u32(f->payload), proto_get_u32(f->payload + 4)); break;
        case PROTO_CLOSE: close_session((u32)i); break;
        default: break;
    }
}

// Opens the GUI's pipe without letting the GUI impersonate this (elevated) process.
static HANDLE open_pipe(const wchar_t* name) {
    for (u32 attempt = 0; attempt < 10; ++attempt) {
        HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(name, 1000)) return nullptr;
    }
    return nullptr;
}

int pty_broker_main(int argc, wchar_t** argv) {
    int at = -1;
    for (int i = 1; i < argc; ++i)
        if (!wcscmp(argv[i], L"--pty-broker")) at = i;
    if (at < 0 || at + 2 >= argc) return 2;
    const wchar_t* name = argv[at + 1];
    const size_t prefix = ARRAY_COUNT(PIPE_PREFIX) - 1;
    if (wcsncmp(name, PIPE_PREFIX, prefix) != 0 || wcslen(name) > 200) return 2;
    wchar_t* end = nullptr;
    const unsigned long gui_pid = wcstoul(argv[at + 2], &end, 10);
    if (!gui_pid || !end || *end) return 2;

    g_broker.gui = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, gui_pid);
    if (!g_broker.gui) return 3;
    g_broker.pipe = open_pipe(name);
    ULONG server_pid = 0;
    if (!g_broker.pipe || !GetNamedPipeServerProcessId(g_broker.pipe, &server_pid) || server_pid != gui_pid) {
        if (g_broker.pipe) CloseHandle(g_broker.pipe);
        CloseHandle(g_broker.gui);
        return 4;
    }
    InitializeSRWLock(&g_broker.write_lock);
    g_broker.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_broker.write_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    u8* buf = (u8*)malloc(65536);
    ProtoReader rd = {};
    rd.dir = PROTO_TO_BROKER;
    int code = 0;
    if (g_broker.stop && g_broker.write_event && read_event && buf) {
        const HANDLE aborts[2] = { g_broker.gui, g_broker.stop };
        for (;;) {
            u32 got = 0;
            if (!pipe_read(g_broker.pipe, buf, 65536, &got, read_event, aborts, 2)) break;   // pipe gone / GUI gone
            if (!proto_reader_feed(&rd, buf, got)) break;
            ProtoFrame f;
            ProtoResult r;
            while ((r = proto_reader_next(&rd, &f)) == PROTO_FRAME) handle_frame(&f);
            if (r == PROTO_MALFORMED) {
                code = 5;
                break;
            }
        }
    } else {
        code = 6;
    }

    // Shut down: nothing more goes to the GUI; end every child.
    if (g_broker.stop) SetEvent(g_broker.stop);
    while (g_broker.sessions.count) close_session(g_broker.sessions.count - 1);
    vec_free(&g_broker.sessions);
    proto_reader_free(&rd);
    free(buf);
    const HANDLE hs[] = { read_event, g_broker.write_event, g_broker.stop, g_broker.pipe, g_broker.gui };
    for (HANDLE h : hs)
        if (h) CloseHandle(h);
    return code;
}
