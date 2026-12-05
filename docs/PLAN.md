# sane-win-term — plan

Design: [DESIGN.md](DESIGN.md). Add items here; remove them when they land.

## Phases

**Phase 0 — skeleton (orchestrator, sequential).** Repo, CMake / presets, vendored ImGui + Inter, `src/core`,
every module's public header (the contracts below), stubs so everything links, test runner, CLAUDE.md / docs.
Builds warning-free in both presets; `sane-term.exe` opens an empty window. Committed on `dev`.

**Phase 1 — modules in parallel (5 agents, one git worktree + branch each).** Each agent owns a disjoint set of
files, implements against the frozen headers, adds tests, builds its own worktree warning-free in both presets,
and commits on its branch. Changing a header owned by someone else is not allowed; if an agent needs a contract
change it adds the smallest possible addition in its *own* header or reports it in its final message.

| Agent | Branch | Owns | Must deliver |
|---|---|---|---|
| A term | `term` | `src/term/*` except `input.*`; `tests/test_term*.cpp` | VT parser, screen + scrollback, SGR, modes, alt screen, scroll regions, OSC title / cwd, replies, char widths, selection text / word bounds |
| B pty | `pty` | `src/pty/*`; `tests/test_pty.cpp` | ConPTY local sessions, exit handling, elevated broker + protocol, `pty_query_cwd`, elevation check |
| C config + shells + settings UI | `config` | `src/config/*`, `src/shell/*`, `src/app/settings_ui.*`; `tests/test_config.cpp`, `tests/test_shell.cpp` | ini parse / write / load / save, profile detection + command lines, settings window (general, bookmarks, profiles) |
| D app shell | `app` | `src/app/main_gui.cpp`, `app.h`, `theme.*`, `tabs.*`, `newtab_ui.*`, `hotkeys.*`, `gui.rc`, `app.manifest` | window + loop + key routing, theme, tab lifecycle wired to pty + term, tab bar, new-tab menu + dialog, tab context menu, hotkeys, dev flags, start-up tab |
| E view + input | `view` | `src/app/term_view.*`, `src/app/schemes.*`, `src/term/input.*`; `tests/test_input.cpp` | Term rendering, fonts / cell metrics, cursor, selection with mouse, scrollback scrolling, clipboard, resize → term + pty, color schemes, key / char / paste → VT bytes |

**Phase 2 — integration (orchestrator).** Merge the five branches into `dev`, build both presets, run the tests, run
the GUI with dev flags + screenshots: start-up tab, every profile, bookmarks, typing, vim / less in Git Bash,
resize, scrollback, selection, settings persistence. Fix or hand back integration bugs.

**Phase 3 — follow-ups** (the open items below, by priority, as separate agent tasks).

## Acceptance (end of Phase 2)

Verified by the orchestrator with `--shot` screenshots (Phase 2): start-up tab with no config (cmd in
`%USERPROFILE%`) and from an ini (Git Bash in its default dir), the `+` dropdown (every profile × Admin), the New tab
dialog, the settings window, vim and less in Git Bash, WSL with `--cd`, colors / box drawing / CJK, ini round trip
with bookmarks. Not verifiable by scripts (real keyboard / mouse input is ignored in scripted runs, and UAC must never
be triggered by automation) — manual check by the user:

- [x] First start: one tab, default shell (cmd) in `%USERPROFILE%`.
- [ ] Start-up tabs: an ini with three `[StartupTab]`s opens three tabs, first active; none → one default tab; command-line `--profile` wins. Settings → Startup: switch modes, edit rows (shell, Admin, directory picker / Browse…, reorder, remove), *Add tab*, *Use the open tabs*; an Admin entry costs one UAC prompt. *(start-up + page rendering verified with `--shot`; editing and the Admin entry manual)*
- [x] `+` dropdown lists cmd / Windows PowerShell / PowerShell 7 / Git Bash / WSL (when present), each with an Admin button, and an *Open in* picker (default dir, bookmarks, Browse). *(clicking manual)*
- [ ] Own title bar: drag, double-click maximize, system menu, Snap Layouts on maximize, top-edge resize, caption buttons, multi-monitor DPI. *(manual)*
- [ ] Admin tab: one UAC prompt per run, tab marked with the red "Admin" pill; declining shows an error, nothing crashes. *(manual)*
- [ ] Look (DESIGN.md §8): hover states (tabs, × on tabs, `+`, gear, caption buttons, menu / combo rows, sidebar, checkboxes, segmented control, slider), tab drag reorder, overflow scrolling (‹ › and the wheel), Light / Dark / Follow Windows switching at runtime. *(rendering of every surface verified with `--shot` in both themes; interaction manual)*
- [ ] Settings: default shell, default admin, default directory, bookmarks (add / edit / remove / reorder / "add current"), custom profiles, font size, scheme, theme, interface zoom, scrollback, close-on-exit. Saved to the ini and restored. *(load / save verified; editing manual)*
- [ ] Interface zoom (Appearance): picking 75 %…200 % rescales the title row, menus, dialogs and the open settings window live (it stays on screen), the terminal text keeps its size, title-row clicks / drag / Snap Layouts still hit the drawn items; also after moving to a monitor with another DPI. *(rendering and the live re-layout verified with `--shot`; real input manual)*
- [ ] Typing, arrows, history, Ctrl+C, tab completion work in cmd, PowerShell (PSReadLine colors), Git Bash; `vim` and `less` render correctly and restore the screen; `htop` in WSL. *(rendering verified; real keys manual)*
- [ ] Resize the window → shell re-wraps prompt (ConPTY), no garbage. *(manual)*
- [ ] Selection + copy / paste, right-click behavior, scrollback with wheel / Shift+PgUp. *(manual)*
- [ ] Ctrl + hover over a URL underlines it (hand cursor), Ctrl+click opens the browser, also wrapped and in mouse mode (htop / vim). *(URL detection unit-tested; clicking manual)*
- [x] Idle = 0 % CPU; tests pass; both presets warning-free.

## Open items (Phase 3+)

- Embed into multi-acc-ade (DESIGN.md §13): submodule + `add_subdirectory`, replace its terminal panel
  (`terminal_open` → `sane::open_command` / `open_profile`, its `APP_MSG_HOOK` → `dispatch_message`,
  `ImGui::NewFrame` → `new_frame`), ship `sane-term-broker.exe` next to Overseer.exe. Open decisions (settings file,
  key routing / hotkey conflicts, strip size, settings page, broker exe, libzcomms in both): [EMBEDDING.md](EMBEDDING.md).
- Bump `third_party/libzcomms` once its local `1a35a84` (term / pty / box_glyphs removed from the library: they live
  here) is pushed; nothing of ours uses those areas, so it is a plain submodule update.

- De-elevated normal tabs when the GUI itself runs elevated (explorer token + `CreateProcessAsUserW` with the
  pseudoconsole attribute).
- Reflow of wrapped lines on resize.
- Find in scrollback (Ctrl+Shift+F).
- Mouse reporting polish (SGR 1006 drag / motion modes for tmux / htop).
- Grapheme clusters / combining marks; color emoji (DirectWrite glyph rendering).
- Explorer integration: "Open sane-term here" context-menu entry (per-user registry, opt-in from settings).
- Single-instance option: a second launch opens a new tab in the running window.
- Per-tab settings override (font size), tab rename persistence.
- Redraw during an interactive window resize (the modal size loop blocks the main loop; render from `WM_SIZE` /
  a timer while `WM_ENTERSIZEMOVE` … `WM_EXITSIZEMOVE`).
- App icon (generated `.ico` in `gui.rc`).
- Security follow-ups (DESIGN.md §12):
  - Optional separate elevated admin window (closes the accepted mixed-window residual risk, BRK-1 / GUI-1).
  - Check by hand that real typing (incl. IME-committed text) into admin tabs counts as trusted input.
  - `GetClipboardData` can block the UI thread when the clipboard owner hangs (GUI-8).
  - Glyph atlas growth from many distinct characters isn't capped, only rate-limited (TERM-6).
  - Scroll / clear still cost rows × cols per operation; a row-index table would make region scrolls O(rows).
  - Authenticode signing / CI-built releases with provenance; SECURITY.md + private vulnerability reporting.
- Maximized window vs an auto-hide taskbar (leave a 2 px edge so it can slide in, as Windows Terminal does).
- WSL is listed whenever `wsl.exe` exists, even with no distro installed (check `wsl -l -q`, off the UI thread).
- Selection isn't cleared when new output overwrites it; middle-click paste outside mouse mode.
- OSC 8 hyperlinks (needs per-cell link ids; show the target on hover before opening). File paths / `file://` links
  (e.g. `path:line` from compilers) are not clickable either.
- Confirm before closing the window / a tab while a child process is still running (optional setting).
