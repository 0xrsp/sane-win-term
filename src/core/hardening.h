#pragma once
// Process hardening, first thing in wWinMain for both the GUI and the --pty-broker mode (security review BLD-1,
// GUI-4, BRK-1, BRK-4; DESIGN.md §5).

// Run-time DLL loads (delay loads, COM servers, ImGui's LoadLibrary calls) search System32 only; the current
// directory and the exe's folder are never searched. Static imports get the same through /DEPENDENTLOADFLAG.
namespace sane {

void harden_dll_search();

// Other processes of the same user can no longer open this process or its threads for anything but query /
// wait / terminate: no memory reads / writes, handle duplication, remote threads, context changes or DACL edits.
// The process DACL and the DACL of every thread (existing ones now, new ones from a TLS callback as they start)
// grant the user and OWNER RIGHTS only that (process: query (limited), synchronize, terminate — enough for Task
// Manager / taskkill; thread: query limited, synchronize); SYSTEM and Administrators keep full access. Debuggers
// must start the process (or run elevated) to attach. Also turns on the image-load
// (no remote / low-label images, System32 first) and extension-point (no AppInit DLLs, legacy hooks / IMEs)
// mitigation policies. Returns false when a step failed (the process still runs).
bool harden_process();

}  // namespace sane
