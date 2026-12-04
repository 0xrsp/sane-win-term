// Process hardening (hardening.h). The thread DACLs are set per thread (TLS callback) rather than through the
// token's default DACL: child processes inherit a copy of the token, so a restricted default DACL would end up on
// every shell, its children and their named objects (events, sections, ...), breaking debuggers and IPC there.
#include "core/hardening.h"
#include "core/types.h"
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>

namespace sane {

namespace {
// An absolute security descriptor with its DACL.
struct SecDesc {
    SECURITY_DESCRIPTOR sd;
    alignas(8) u8 acl[512];
};
}  // namespace

static SecDesc s_process_sd, s_thread_sd;
static std::atomic<bool> s_threads_armed;    // s_thread_sd is ready: new threads apply it as they start

void harden_dll_search() {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetDllDirectoryW(L"");      // also drops the current directory from the legacy search order
}

static bool well_known_sid(WELL_KNOWN_SID_TYPE type, u8 (&sid)[SECURITY_MAX_SID_SIZE]) {
    DWORD n = sizeof(sid);
    return CreateWellKnownSid(type, nullptr, sid, &n) != 0;
}

// user + OWNER RIGHTS: `user_rights`; SYSTEM + Administrators: `all_rights`.
static bool build_sd(SecDesc* d, PSID user, DWORD user_rights, DWORD all_rights) {
    u8 owner[SECURITY_MAX_SID_SIZE], system[SECURITY_MAX_SID_SIZE], admins[SECURITY_MAX_SID_SIZE];
    if (!well_known_sid(WinCreatorOwnerRightsSid, owner) || !well_known_sid(WinLocalSystemSid, system) ||
        !well_known_sid(WinBuiltinAdministratorsSid, admins))
        return false;
    ACL* acl = (ACL*)d->acl;
    return InitializeAcl(acl, sizeof(d->acl), ACL_REVISION) && AddAccessAllowedAce(acl, ACL_REVISION, user_rights, user) &&
           AddAccessAllowedAce(acl, ACL_REVISION, user_rights, owner) && AddAccessAllowedAce(acl, ACL_REVISION, all_rights, system) &&
           AddAccessAllowedAce(acl, ACL_REVISION, all_rights, admins) &&
           InitializeSecurityDescriptor(&d->sd, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorDacl(&d->sd, TRUE, acl, FALSE);
}

static bool protect(HANDLE h, SecDesc* d) { return SetKernelObjectSecurity(h, DACL_SECURITY_INFORMATION, &d->sd) != 0; }

// Every thread runs the exe's TLS callbacks when it starts (DLL_THREAD_ATTACH), before its start routine.
static void NTAPI harden_tls_callback(PVOID, DWORD reason, PVOID) {
    if (reason == DLL_THREAD_ATTACH && s_threads_armed.load(std::memory_order_acquire)) protect(GetCurrentThread(), &s_thread_sd);
}

#pragma section(".CRT$XLB", long, read)
extern "C" __declspec(allocate(".CRT$XLB")) const PIMAGE_TLS_CALLBACK st_harden_tls = harden_tls_callback;
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:st_harden_tls")

// Threads that already exist (the main thread, loader / thread-pool workers).
static bool protect_existing_threads() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    const DWORD pid = GetCurrentProcessId();
    bool ok = true;
    THREADENTRY32 te = { sizeof(te) };
    for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE h = OpenThread(WRITE_DAC, FALSE, te.th32ThreadID);
        if (!h) continue;       // exited meanwhile
        ok = protect(h, &s_thread_sd) && ok;
        CloseHandle(h);
        te.dwSize = sizeof(te);
    }
    CloseHandle(snap);
    return ok;
}

static bool set_mitigations() {
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY img = {};
    img.NoRemoteImages = 1;
    img.NoLowMandatoryLabelImages = 1;
    img.PreferSystem32Images = 1;
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY ext = {};
    ext.DisableExtensionPoints = 1;
    const bool a = SetProcessMitigationPolicy(ProcessImageLoadPolicy, &img, sizeof(img)) != 0;
    const bool b = SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &ext, sizeof(ext)) != 0;
    return a && b;
}

bool harden_process() {
    bool ok = set_mitigations();
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(8) u8 buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD n = 0;
    const bool have_user = GetTokenInformation(token, TokenUser, buf, sizeof(buf), &n) != 0;
    CloseHandle(token);
    if (!have_user) return false;
    PSID user = ((TOKEN_USER*)buf)->User.Sid;
    constexpr DWORD PROCESS_USER = PROCESS_QUERY_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE;
    constexpr DWORD THREAD_USER = THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    if (!build_sd(&s_process_sd, user, PROCESS_USER, PROCESS_ALL_ACCESS) || !build_sd(&s_thread_sd, user, THREAD_USER, THREAD_ALL_ACCESS))
        return false;
    s_threads_armed.store(true, std::memory_order_release);     // before the sweep: no thread slips between them
    ok = protect_existing_threads() && ok;
    ok = protect(GetCurrentProcess(), &s_process_sd) && ok;
    return ok;
}

}  // namespace sane
