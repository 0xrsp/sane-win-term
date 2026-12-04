# sane-win-term

A lightweight tabbed terminal for Windows, in the spirit of ConEmu: every tab runs a shell of your choice —
Command Prompt, Windows PowerShell, PowerShell 7, Git Bash, WSL or your own command line — normally or **as
administrator**, in your default directory or one of your **bookmarked directories**. It starts with one tab: your
default shell in your default directory.

Status: in development — see [docs/PLAN.md](docs/PLAN.md). Design: [docs/DESIGN.md](docs/DESIGN.md).

## Build

Needs Windows 11, LLVM (`clang-cl`, `lld-link`, `llvm-rc` on `PATH`), CMake ≥ 3.29, Ninja, Visual Studio (MSVC
headers / libraries only) and the Windows SDK. Everything else is vendored in `third_party/`.

```
cmake --preset release
cmake --build --preset release -- -j 6
build\release\sane-term.exe
build\release\sane-term-tests.exe
```

## Embedding

The terminal is also a static library for other Dear ImGui (Win32 + D3D11) applications: add this repository as a
git submodule, `add_subdirectory()` it and link the CMake target `sane_term`. The whole contract is
[include/sane_term.h](include/sane_term.h); details in [DESIGN.md §13](docs/DESIGN.md). For admin tabs, ship
`sane-term-broker.exe` next to the host's exe and pass it to `sane::set_broker_exe`.

The icon (`assets/icon.svg`, a pixel-art black terminal window with window-control dots and mock text) and `src/app/sane-term.ico` are generated from the
pixel grids in `tools/gen_icon.py`; after editing them run `python -I tools/gen_icon.py` and commit the outputs.

## License

Third-party code in `third_party/` keeps its own licenses (Dear ImGui MIT, Inter OFL 1.1).
