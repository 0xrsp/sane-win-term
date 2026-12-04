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

The icon (`assets/icon.svg`, a pixel-art black terminal window with window-control dots and mock text) and `src/app/sane-term.ico` are generated from the
pixel grids in `tools/gen_icon.py`; after editing them run `python -I tools/gen_icon.py` and commit the outputs.

## License

Third-party code in `third_party/` keeps its own licenses (Dear ImGui MIT, Inter OFL 1.1).
