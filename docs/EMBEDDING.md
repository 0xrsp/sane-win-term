# Embedding in multi-acc-ade — open decisions

How the library works: [DESIGN.md §13](DESIGN.md). The work item: [PLAN.md](PLAN.md) (open items). These are the
choices left for the integration into `K:\source\multi-acc-ade` (submodule + `add_subdirectory`, replacing its own
terminal panel). Remove each one from here once it is decided and recorded (DESIGN.md decision log / §13).

## 1. Where the settings file lives

The library loads and saves its own ini (bookmarks, custom profiles, default shell / dir, scheme, font size, start-up
tabs). Without `Host.ini_path` it uses sane-term's location (portable ini, else `%APPDATA%\sane-term\sane-term.ini`),
i.e. it would share settings with a standalone sane-term.

- Options: (a) a separate `sane-term.ini` in the ADE's data dir, (b) share sane-term's file, (c) the ADE stores the
  values itself (would need a config API instead of the file).
- Suggested: (a). It follows the ADE's `--data-dir` and `--ini none` rules for scripted runs (`Host.ini_none`), and
  needs no new API.

## 2. Keyboard routing in the ADE's message loop

`sane::dispatch_message` must replace the ADE's `TranslateMessage` + `DispatchMessageW` for every message, not just be
registered as one of its `APP_MSG_HOOK`s: it credits the `WM_CHAR`s that TranslateMessage makes from a real key press
with that key's trust, which admin tabs need to accept typed text. The window procedure must be wrapped with
`sane::wnd_proc` and `ImGui::NewFrame` replaced by `sane::new_frame`.

- Decide: call it unconditionally in the ADE's loop (after its own msg hooks), and drop the ADE's
  `terminal_keys.cpp` hook.
- The ADE leaves some keys to ImGui on purpose (Ctrl+Shift+letters for its own commands, Ctrl+Tab, Ctrl+,). sane's
  hotkey table takes several of those while the terminal has the keyboard (Ctrl+Shift+T/N/W/D/C/V, Ctrl+Tab,
  Ctrl+,). Decide which side wins for each conflict; if the ADE's commands must win, the library needs a "keys the
  host keeps" hook.

## 3. The embedded tab strip's size

Embedded, the strip is 32 px high at 100 % (as sane-term's title row) with a 36 px settings gear at its right end.
Both are a first guess for a docked panel.

- Decide after seeing it in the ADE's bottom dock: keep, or make it smaller (e.g. 28 px) / let the host pass it.

## 4. Settings: floating window or a page of the ADE's settings

The gear (and Ctrl+,) opens sane-term's own floating settings window (General, Startup, Bookmarks, Profiles,
Appearance; Theme / Interface zoom hidden when embedded).

- Options: (a) keep the floating window, (b) the library draws its pages into a region the host gives it, so they
  appear as a "Terminal" page in the ADE's settings (needs a `draw_settings_page` style API).
- Suggested: (a) for the first integration, (b) later if it feels out of place next to the ADE's settings.

## 5. Admin tabs and the broker exe

Admin tabs need an exe that runs as the elevated broker. Default: the host's own exe (Overseer.exe, CEF's bootstrap),
which would then have to recognize `--pty-broker` first thing and call `sane::broker_main`.

- Options: (a) ship `sane-term-broker.exe` next to Overseer.exe and call `sane::set_broker_exe` (no ADE / CEF code
  ever runs elevated), (b) use Overseer.exe, (c) no admin tabs in the ADE (hide the Admin buttons; needs a host flag).
- Suggested: (a). The ADE process itself isn't locked down like sane-term.exe (CEF, debuggers), so a live admin tab
  inside it is more exposed than in sane-term (DESIGN.md §12 "Embedded"); decide whether that is acceptable or (c).

## 6. libzcomms in both

We use libzcomms (DESIGN.md decision 16) and so will the ADE (libzcomms' `docs/MIGRATION.md`). Its names are global,
so one process can hold only one copy, and nothing else may define the same names.

- Decide: the ADE adds libzcomms itself, `add_subdirectory`s it *before* ours (our CMake then skips its copy) and
  keeps both submodules on the same commit. The ADE's own global copies that clash with libzcomms (`Vec`, `str_copy`,
  `utf8_from_wide`, `timer_now`, `ini_*`, ...) have to go first — at least its `core` migration lands before the embed.
- Suggested: migrate the ADE's core / text / fs / os / ui to libzcomms first (its plan in libzcomms), then embed.
