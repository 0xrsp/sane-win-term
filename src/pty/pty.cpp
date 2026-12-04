// Public pty API: a Pty is either a local ConPTY session (pty_local.cpp) or a session hosted by the elevated broker
// (pty_elevated.cpp, pty_broker.cpp).
#include "pty/pty_internal.h"
#include "core/str.h"
#include <stdlib.h>

namespace sane {

struct Pty {
    LocalPty* local;
    RemotePty* remote;
    bool elevated;
};

bool pty_process_elevated() {
    static std::atomic<int> cached{ -1 };
    int v = cached;
    if (v < 0) {
        v = 0;
        HANDLE token = nullptr;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            TOKEN_ELEVATION te = {};
            DWORD n = 0;
            if (GetTokenInformation(token, TokenElevation, &te, sizeof(te), &n)) v = te.TokenIsElevated ? 1 : 0;
            CloseHandle(token);
        }
        cached = v;
    }
    return v == 1;
}

Pty* pty_spawn(const PtySpawn* spec, PtyOutputFn on_output, PtyExitFn on_exit, void* user, char* err, u32 err_cap) {
    if (err && err_cap) err[0] = 0;
    char dummy[8];
    if (!err || !err_cap) {
        err = dummy;
        err_cap = sizeof(dummy);
    }
    if (!spec || !spec->cmdline || !*spec->cmdline || !on_output || !on_exit) {
        str_copy(err, err_cap, "No command line");
        return nullptr;
    }
    Pty* p = (Pty*)calloc(1, sizeof(Pty));
    if (!p) {
        str_copy(err, err_cap, "Out of memory");
        return nullptr;
    }
    const bool self_elevated = pty_process_elevated();
    p->elevated = spec->elevated || self_elevated;
    if (spec->elevated && !self_elevated) p->remote = remote_spawn(spec, on_output, on_exit, user, err, err_cap);
    else p->local = local_spawn(spec, on_output, on_exit, user, err, err_cap);
    if (!p->local && !p->remote) {
        free(p);
        return nullptr;
    }
    return p;
}

bool pty_write(Pty* p, const void* data, u32 len) {
    if (!p) return false;
    if (len && !data) return false;
    return p->local ? local_write(p->local, data, len) : remote_write(p->remote, data, len);
}

void pty_resize(Pty* p, u32 cols, u32 rows) {
    if (!p) return;
    if (p->local) local_resize(p->local, cols, rows);
    else remote_resize(p->remote, cols, rows);
}

void pty_close(Pty* p) {
    if (!p) return;
    if (p->local) local_close(p->local);
    else remote_close(p->remote);
    free(p);
}

u32 pty_pid(const Pty* p) {
    if (!p) return 0;
    return p->local ? local_pid(p->local) : remote_pid(p->remote);
}

bool pty_is_elevated(const Pty* p) { return p && p->elevated; }

bool pty_query_cwd(const Pty* p, char* out, u32 cap) {
    if (cap) out[0] = 0;
    return p && p->local && local_query_cwd(p->local, out, cap);
}

void pty_test_broker_without_uac(const wchar_t* exe) { remote_set_test_exe(exe); }
bool pty_set_broker_exe(const wchar_t* exe) { return remote_set_broker_exe(exe); }

}  // namespace sane
