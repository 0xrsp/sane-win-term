# sane-win-term

Lightweight tabbed terminal for Windows (ConEmu-like): tabs hosting cmd / PowerShell / Git Bash / WSL / custom
shells through ConPTY, admin tabs through an elevated broker, bookmarked start directories, a default shell + default
directory. C++ / simpbuild / clang-cl, Dear ImGui (Win32 + D3D11) for the GUI. Also a static library (`sane_term`, public
header `include/sane_term.h`) that other ImGui apps embed as a git submodule (first: `K:\source\multi-acc-ade`);
sane-term.exe is a host of that library like any other (DESIGN.md §13). Architecture and decisions live in
[docs/DESIGN.md](docs/DESIGN.md) — read it first and keep it updated (decision log §10). What is left to do is in
[docs/PLAN.md](docs/PLAN.md): add items there and remove them when they land. Conventions follow
`K:\source\peregrine-decomp` (and `K:\source\ez-pc-bench`).

## Git

- All work happens and stays on `dev` (agents: their own branch / worktree, merged into `dev`). Never commit to
  `main` unless the user asks.
- Do NOT add yourself as co-author: no `Co-Authored-By` trailer, no "Generated with Claude" lines.
- Commit messages: short one-line subject. Omit the body unless genuinely needed; then keep it to a few lines.

## Code style

- C-style C++: procedural, data-oriented. Plain structs + free functions, fixed arrays, static tables instead of
  class hierarchies.
- Light C++ only: `std::atomic`, `constexpr`, `enum class` / plain enums, default member initializers, occasional
  small templates / lambdas where they clearly simplify. Fixed-width types (`u8`..`u64`, `i32`, `f32`) from
  `zc/types.h`.
- Avoid: inheritance / virtuals, exceptions (`/EHs-c-`), RTTI, iostreams, smart pointers, STL containers, hidden
  allocations. Use `Vec<T>` (`zc/vec.h`), fixed arrays, `malloc` / `VirtualAlloc` with explicit ownership.
- Strings: UTF-8 `char` inside the program, UTF-16 only at Win32 calls (`zc/str.h` converts: `utf8_from_wide` /
  `wide_from_utf8` fail when the string doesn't fit — use them for paths; the `_trunc` variants are for display
  text). Fixed-size buffers are always bounds-checked (`strncpy_s(..., _TRUNCATE)` style), never overflow.
- Shared code comes from libzcomms (`third_party/libzcomms`, git submodule; `#include "zc/<name>.h"`): core types,
  strings, timer, ini, file I/O, path checks, app folders, file trust, process hardening, error text, random, the
  window / D3D11 / placement / fonts / clipboard / dialog pieces of the GUI, the test runner. Use it instead of
  writing another copy; code that is general but missing there belongs in libzcomms, not here. The terminal (`src/term`,
  `src/pty`, `src/shell`, box glyphs) is ours. Never edit the submodule from this repo.
- Everything coming from a child process (VT output, broker frames) is untrusted: bounded parameters, bounded
  strings, malformed input degrades, never crashes or hangs.
- `src/term` stays pure (no `<windows.h>`): it is unit-tested with byte strings.
- No central lists to edit: `simpbuild.sb` / `sane_term.sb` pick up sources by glob (`src/{term,pty,shell,config}/*.cpp`
  join `sane_core`, `src/ui/*.cpp` the library `sane_term`, `src/app/*.cpp` sane-term.exe, `src/broker` the standalone
  broker exe, `tests/*.cpp` the test runner); tests self-register with
  `TEST(fn, "label")` (`tests/test.h`, over libzcomms' `zc/test.h`).
- It is linked into other programs: all code lives in `namespace sane` (new files too: open it after the includes),
  `src/` stays a private include path, only `include/sane_term.h` is public. Nothing in `src/ui` may assume it owns
  the window, the ImGui style or the process (that's `src/app`); host services go through `ui/host.h`. The library
  must keep building when required as a package (`sane_term.sb`) next to a host's own `imgui` target.
- ODR: types local to one `.cpp` go in an anonymous namespace; header types are unique project-wide.
- Use Win32 APIs directly. No dependencies beyond Dear ImGui, Inter (vendored), libzcomms / libextupdate (submodules) and the Windows
  SDK without discussing first. Vendored code in `third_party/` is never edited by hand (update procedure in
  `third_party/README.md`).
- Code should be clean and readable: short files per area, clear names, comments only where intent isn't obvious.

## Build

- Clone with `--recursive` (or `git submodule update --init`: libzcomms, libextupdate).
- simpbuild + clang-cl + lld, no vcvars needed: `simpbuild build -c release` (or `simpbuild build` for debug). Keep
  both configs warning-free.
- Tests: `build/sb-release/sane-term-tests.exe [filter...] [-v] [-l] [-k]` (or `build/sb-debug/`). Must pass before
  committing finished work. Tests that
  start processes use only non-elevated ones (never trigger a UAC prompt from a test or script).
- GUI: `build/sb-release/sane-term.exe` (+ `sane-term-broker.exe`: the elevated helper for embedding hosts). Dev
  flags (DESIGN.md §9): `--type "<text>"`, `--shot <png> --after <ms>`, `--exit-after <ms>`, `--open <what>`,
  `--tabs N`, `--fake-admin N`, `--look-active` work only with `SANE_TERM_DEV=1` in the environment (PowerShell:
  `$env:SANE_TERM_DEV=1`); without it they are ignored. User flags: `--ini none|<file>`, `--profile <id>
  [--admin] [--dir <path>]`, `--maximized`, `--theme`. Always pass `--ini none` (or a scratch file) in scripted runs
  so the user's settings are never touched. `--type` never types into an admin tab. The process denies same-user debuggers / `Stop-Process` without `-Force` (zc/harden.h): to
  stop a GUI you started, use the handle you got from starting it (`$p.Kill()`) or `taskkill /PID`.
- Screenshots of the GUI for checking: capture only the app window (`--shot`, PrintWindow), never the whole screen.
  Never close a sane-term window the user has open — build with the other config if the exe is locked.
- Don't rewrite source files through PowerShell `Get-Content` / `Set-Content` (garbles UTF-8). Use the Edit tool or
  `[IO.File]::ReadAllText/WriteAllText`.
