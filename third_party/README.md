# Third-party code

| Library | Version | Source | Files kept |
|---|---|---|---|
| Dear ImGui (MIT) | v1.93.1-docking (`144727f`) | https://github.com/ocornut/imgui | core sources + headers (no `imgui_demo.cpp`), `backends/imgui_impl_win32.*`, `backends/imgui_impl_dx11.*`, LICENSE.txt |
| libzcomms (MIT, git submodule) | `dev` | https://github.com/0xrsp/libzcomms | the whole repository; we link `zc_core`, `zc_text`, `zc_fs`, `zc_os`, `zc_ui`, `zc_test` |
| libextupdate (MIT, git submodule) | `dev` | https://github.com/0xrsp/libextupdate | standalone `sane-term.exe` only (`simpbuild.sb`); reuses our `libzcomms` |
| Inter (font, SIL OFL 1.1) | 4.1 | https://github.com/rsms/inter/releases/tag/v4.1 | `Inter-Regular.ttf`, LICENSE.txt — embedded in the GUI exe via `src/app/gui.rc` |

Update:

- ImGui: copy the same files from a newer `vX.Y.Z-docking` tag (built with `IMGUI_USE_WCHAR32`, `simpbuild.sb`).
- Inter: copy `Inter-Regular.ttf` from a newer release.
- libzcomms: `git -C third_party/libzcomms pull origin dev`, check its `docs/MIGRATION.md` / `docs/migration/*.md`
  for changes that touch us, commit the new submodule commit. Fixes to shared code go to libzcomms first.
- libextupdate: `git -C third_party/libextupdate pull origin dev`, commit the new submodule commit.
- Bump the table, rebuild both debug and release warning-free.
