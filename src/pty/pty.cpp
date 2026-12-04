// STUB (Phase 0) — agent B replaces this (pty.cpp, broker.cpp, proto.*, ...).
#include "pty/pty.h"
#include "core/str.h"

Pty* pty_spawn(const PtySpawn*, PtyOutputFn, PtyExitFn, void*, char* err, u32 err_cap) {
    str_copy(err, err_cap, "pty: not implemented");
    return nullptr;
}
bool pty_write(Pty*, const void*, u32) { return false; }
void pty_resize(Pty*, u32, u32) {}
void pty_close(Pty*) {}
u32 pty_pid(const Pty*) { return 0; }
bool pty_is_elevated(const Pty*) { return false; }
bool pty_query_cwd(const Pty*, char*, u32) { return false; }
bool pty_process_elevated() { return false; }
int pty_broker_main(int, wchar_t**) { return 1; }
void pty_test_broker_without_uac(const wchar_t*) {}
