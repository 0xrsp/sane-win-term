# sane-win-term — design

A lightweight tabbed terminal for Windows in the spirit of ConEmu: each tab hosts one shell (cmd.exe, Windows
PowerShell, PowerShell 7, Git Bash, WSL, or a custom command line), optionally **as administrator**, started in the
default directory or one of the user's **bookmarked directories**. At start the window opens one tab with the
**default shell in the default directory**.

Conventions (code style, library policy, build) follow `K:\source\peregrine-decomp` — see [CLAUDE.md](../CLAUDE.md).
What is left to do is in [PLAN.md](PLAN.md).

## 1. Goals / non-goals

Goals: small native exe (one file, no runtime dependencies beyond Windows 11), fast start (< 150 ms to first frame),
idle at 0 % CPU, correct enough VT emulation for cmd / PowerShell / PSReadLine / Git Bash (readline, less, vim) / WSL
(htop, vim, tmux), mixed elevated and normal tabs in one window, everything configurable from a settings window and
stored in one ini file.

Non-goals (for now): splits / panes, sixel / images, ligatures, reflow on resize, color emoji, plugins, Quake mode.

## 2. Architecture

```
            ┌──────────────── sane-term.exe (GUI, medium integrity) ─────────────────┐
            │  app/main_gui    Win32 window, D3D11, ImGui loop, title bar = the host  │
            │  ── sane_term lib (include/sane_term.h): any ImGui app can host it ──   │
            │  ui/host*        host contract: key routing, input trust, settings file │
            │  ui/tabs         Tab table: Term + Pty per tab, lifecycle               │
            │  ui/term_view    renders a Term, mouse selection, scroll, clipboard     │
            │  ui/newtab_ui    "+" dropdown and New Tab dialog (shell × admin × dir)  │
            │  ui/settings_ui  default shell / dir, bookmarks, custom profiles, look  │
            │        │ feeds output              ▲ input bytes                        │
            │  term/  VT parser + screen + scrollback (pure, no Win32) ── tests       │
            │  pty/   ConPTY sessions (reader + exit-wait threads)                    │
            │  shell/ shell profile detection + command lines                          │
            │  config/ ini parse / write (pure) + load / save                          │
            └───────────────┬──────────────────────────────────────────────────────────┘
                            │ named pipe (framed protocol, §5)
            ┌───────────────▼──────────────────────────────────────────────────────────┐
            │ sane-term.exe --pty-broker ...  (elevated, started once via UAC "runas")  │
            │  hosts the ConPTY sessions of every admin tab of that GUI instance        │
            └──────────────────────────────────────────────────────────────────────────┘
```

Source areas (one directory each, picked up by glob — no central lists to edit):

| Dir | Contents | Win32? | Tested by |
|---|---|---|---|
| `third_party/libzcomms` | shared code (git submodule, decision 16): types, `Vec<T>`, UTF-8 ↔ UTF-16, timer, ini, file I/O, path checks, file trust, hardening, `zc_ui` window / D3D11 / fonts / clipboard / dialogs, test runner | yes | its own tests |
| `src/term` | VT parser, screen / scrollback model, char widths, selection text, key → VT bytes | **no** | `tests/test_term*.cpp`, `test_input.cpp` |
| `src/pty` | ConPTY spawn / IO / resize / close, elevated broker + protocol, cwd query | yes | `tests/test_pty.cpp` |
| `src/shell` | built-in profile detection (cmd, powershell, pwsh, Git Bash, WSL), command line + env | yes | `tests/test_shell.cpp` |
| `src/config` | `Config` struct, ini parse / write (pure), file load / save | parse: no | `tests/test_config.cpp` |
| `src/ui` | the terminal UI as a library: tabs, tab strip, term view, menus, settings, hotkeys, theme, host contract (§13) | yes | dev flags (§9) |
| `src/app` | sane-term.exe only: window, D3D11, loop, title bar, dev flags | yes | dev flags (§9) |
| `src/broker` | sane-term-broker.exe: the elevated helper alone, for embedding hosts (§13) | yes | `tests/test_pty.cpp` |
| `include` | `sane_term.h`, the only public header (§13) | — | — |

`sane_core` (static lib) = term + pty + shell + config on top of libzcomms' `zc_core` / `zc_text` / `zc_fs` / `zc_os` (no
ImGui); `sane_term` (static lib) = `src/ui` on top of it + `zc_ui` + ImGui: what a host links. `sane-term` (GUI) links `sane_term`; `sane-term-tests` and `sane-term-broker` link
`sane_core` only. Everything is in namespace `sane`.

## 3. Build

CMake ≥ 3.29 + Ninja + clang-cl + lld + llvm-rc (presets `debug`, `release`). C++20, `/EHs-c- /GR-`, `/W4`
warning-free, static CRT. Built on its own it makes `sane-term.exe`, `sane-term-broker.exe` and the tests; as a
subproject of a host (`add_subdirectory`, §13) only the `sane_term` library (options `SANE_TERM_BUILD_APP` /
`SANE_TERM_BUILD_TESTS`, default on only at top level; the broker exe builds when the host depends on it). Dear
ImGui (v1.93.1-docking, vendored) is built with `IMGUI_USE_WCHAR32` so every Unicode scalar can be a glyph. Inter Regular is embedded as an `RCDATA` resource (`src/app/gui.rc`); the terminal font comes
from `%WINDIR%\Fonts` (Cascadia Mono → Consolas).

The app icon is deliberately simple pixel art: a square, borderless black terminal window a little wider than tall
(14 × 12 in the 16 grid) with a gray header, three small monochrome window-control dots at the top right, and two
chunky (2 px) lines of mock terminal text (a green prompt marker + white words, then gray output). `tools/gen_icon.py` (Python 3, stdlib only) holds it as a 16 px
master grid plus the same drawing at 20 px for 125 %; every size is a nearest-neighbor integer scale of the largest
grid that divides it (24 = the 20 grid with a 2 px transparent margin). It writes `src/app/sane-term.ico` (16–256 px
PNG entries, incl. the 125 % / 150 % sizes 20 / 40 / 24 / 48), `assets/icon.svg` (the 16 grid) and
`assets/icon-256.png`; all three are committed, so the build needs no Python. The `.ico` is resource `1 ICON` in
`gui.rc` (Explorer / taskbar icon of the exe); the window class gets it at the primary monitor's DPI and the window
at its own DPI (`WM_SETICON`, again on `WM_DPICHANGED`), always an exact entry, never a rescale.

## 4. Terminal model (`src/term`)

- `Cell` = 12 bytes: code point (21 bits) + attribute bits (11 bits), fg, bg. Colors are tagged `u32`
  (`COLOR_DEFAULT`, palette index 0..255, or 24-bit RGB) and resolved to RGB only when drawing, with the active
  color scheme — so changing the scheme recolors existing output.
- Wide characters (East Asian wide, emoji) take two cells; the right one holds `CELL_WIDE_TAIL`. Widths come from
  a compact range table (`charwidth.cpp`) that must agree with conhost's (Unicode 15 east-asian-width W/F + emoji
  presentation). Zero-width / combining marks are dropped (no grapheme clusters).
- Main screen + scrollback share one ring of lines (`ring_cap = rows + scrollback`); the alternate screen is a
  separate `rows` buffer without scrollback. Lines are addressed **absolutely**: `abs = dropped + index`, where
  `dropped` counts lines evicted from the ring, so selections / scroll positions stay stable while output scrolls.
- Resize does not reflow: lines are cut / padded at the new width, the cursor is clamped, the screen keeps its
  bottom rows (ConPTY repaints the viewport after a resize anyway).
- Parser: Paul Williams' DEC ANSI state machine (ground / escape / CSI / OSC / DCS-ignore / SOS-PM-APC ignore) +
  an incremental UTF-8 decoder (invalid → U+FFFD). Implemented sequences (target = what ConPTY + common TUIs emit):
  - C0: BEL, BS, HT, LF, VT, FF, CR, (SO / SI ignored); ESC 7 / 8, ESC D / E / M, ESC c, ESC = / >, ESC ( 0 / B
    (DEC line drawing → box-drawing code points).
  - CSI: CUU CUD CUF CUB CNL CPL CHA CUP HVP VPA HPA, ED (0–3, 3 = clear scrollback), EL, ECH, ICH, DCH, IL, DL,
    SU, SD, DECSTBM, SGR, DSR 5 / 6 (replies), DA1 / DA2 (replies), DECSET / DECRST (1 DECCKM, 6 DECOM, 7 DECAWM,
    12 blink, 25 DECTCEM, 47 / 1047 / 1049 alt screen, 1000 / 1002 / 1003 / 1006 mouse, 1004 focus, 2004 bracketed
    paste; 9001 win32-input-mode is ignored → ConPTY falls back to VT input), SM / RM 4 (IRM) / 20 (LNM),
    DECSCUSR (cursor shape), CSI s / u, TBC, CBT / CHT, REP, DECSTR (soft reset).
  - SGR: 0, 1, 2, 3, 4 (incl. 4:x), 5, 7, 8, 9, 21, 22–29, 30–37, 38;5;n, 38;2;r;g;b (also `:` forms), 39,
    40–47, 48;…, 49, 53 / 55, 90–97, 100–107.
  - OSC: 0 / 2 (title), 7 (`file://host/path` cwd), 9;9 (ConEmu cwd: `ESC ] 9 ; 9 ; "C:\path" ST`), 8 (hyperlinks:
    parsed, ignored), 52 ignored (no clipboard writes from the shell), 4 / 10 / 11 / 104 ignored. Terminated by BEL
    or ST; overly long OSC strings are truncated, never overflow.
- Replies (DSR, DA) are queued in `Term.reply` and sent to the pty by the caller after `term_feed`.
- Everything is bounded: parameter counts, OSC length, cursor coordinates. Malformed input never crashes.

## 5. Processes (`src/pty`)

- **Local tabs**: `CreatePseudoConsole` + two anonymous pipes + `CreateProcessW` with
  `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE` (`EXTENDED_STARTUPINFO_PRESENT`, no inherited handles, environment =
  current environment + profile extras, e.g. `CHERE_INVOKING=1` for Git Bash so the login shell stays in the start
  directory). One reader thread per tab (`ReadFile` on the output pipe → `on_output` callback) and a wait on the
  process handle: when the child exits, `ClosePseudoConsole` is called **while the reader keeps draining** (it blocks
  otherwise), then the reader sees EOF and `on_exit(code)` fires last.
- **Admin tabs** (GUI not elevated): one **broker** per GUI instance — the same exe started with
  `ShellExecuteExW("runas", "--pty-broker <pipe> <gui-pid> <gui-creation-filetime-hex16>")` when an admin session
  is needed. It lives only while an admin session is pending, starting or running: when the last one closes or its
  child exits, the GUI closes the pipe and the broker exits, so the next admin tab asks UAC again (declined → the tab
  shows the error). The GUI creates the named pipe `\\.\pipe\sane-term-<gui-pid>-<random 128 bit>` (one instance,
  `FILE_FLAG_FIRST_PIPE_INSTANCE`, `PIPE_REJECT_REMOTE_CLIENTS`, DACL: current user + Administrators only) and the
  broker connects as the client (`SECURITY_IDENTIFICATION`); the GUI checks `GetNamedPipeClientProcessId` == the
  broker it launched (impostor clients are disconnected), the broker validates its argv strictly, checks
  `GetNamedPipeServerProcessId` == `<gui-pid>` and the GUI's creation time (PID reuse), and exits when the GUI exits.
  These checks stop impostor *connections*; they don't stop same-user code acting *through* the GUI while an admin
  session is live (posted / injected input, handle duplication, injection) — the mixed-window design accepts that
  residual risk and narrows it (§12).
- Framed protocol (both directions, little endian): `u32 session, u8 type, u32 length, payload`.
  GUI → broker: `SPAWN` (cols, rows, cmdline, cwd, env extras), `INPUT` (bytes), `RESIZE` (cols, rows), `CLOSE`.
  Broker → GUI: `SPAWNED` / `SPAWN_FAILED` (message), `OUTPUT` (bytes), `EXITED` (code). Lengths are bounded
  (1 MiB); a malformed frame ends the connection.
- **Broker exe**: by default the GUI's own exe (`GetModuleFileNameW`). Embedding hosts can name another one
  (`pty_set_broker_exe`, public `set_broker_exe`), normally `sane-term-broker.exe` — hardening + `broker_main`, linked
  against `sane_core` only — so the host's own (bigger) exe never runs elevated.
- **GUI already elevated**: admin tabs are local ConPTYs; normal tabs also run elevated (de-elevation is an open
  item, PLAN.md) and the new-tab menu says so.
- `pty_spawn` for admin tabs is asynchronous: the UAC prompt runs on a worker thread; failure arrives through
  `on_exit` with an error string.
- Current directory of a tab (for "Duplicate tab" and "Bookmark this directory"): cmd / Git Bash / custom tabs use
  the child's PEB `CurrentDirectory` (`NtQueryInformationProcess` + `ReadProcessMemory`), then OSC 7 / 9;9, then
  the start dir; PowerShell / pwsh / WSL (whose location ≠ the process directory) use OSC first. Shell-reported
  paths are untrusted (§12): only local drive paths (`X:\…`, not on a network drive) or POSIX paths for WSL, used
  literally (never `%VAR%`-expanded), never probed on the UI thread. Admin tabs never take an OSC-reported
  directory (PEB of a local elevated GUI's child, else the start dir).
- Program resolution (`pty_resolve.cpp`): a bare program name is searched in System32, the Windows directory and
  absolute PATH entries only (never the exe directory or the current directory) and passed as `lpApplicationName`;
  relative paths with a directory part are refused; an unquoted path with spaces uses the longest existing match
  (admin sessions refuse it). Children without a start dir start in `%USERPROFILE%`. Elevated children get
  `NoDefaultCurrentDirectoryInExePath=1` and lose injection-prone variables (`COR_*` profiler, `CORECLR_*`,
  `DOTNET_STARTUP_HOOKS`, `NODE_OPTIONS`, `BASH_ENV`, `ENV`, `PYTHONSTARTUP`, `PYTHONINSPECT`, `PERL5OPT`, `RUBYOPT`).

## 6. Shell profiles (`src/shell`)

Built-ins, detected at start (only those present are listed):

| id | Name | Command line |
|---|---|---|
| `cmd` | Command Prompt | `%ComSpec%` (→ `%SystemRoot%\System32\cmd.exe`) |
| `powershell` | Windows PowerShell | `%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe -NoLogo` |
| `pwsh` | PowerShell 7 | `pwsh.exe -NoLogo` found via `%ProgramFiles%\PowerShell\*\pwsh.exe` or PATH |
| `git-bash` | Git Bash | `<Git>\bin\bash.exe --login -i`; `<Git>` from `HKLM\SOFTWARE\GitForWindows\InstallPath` (also HKCU, `%ProgramFiles%\Git`, `%LocalAppData%\Programs\Git`); env `CHERE_INVOKING=1`, `MSYSTEM=MINGW64` |
| `wsl` | WSL | `%SystemRoot%\System32\wsl.exe` (start dir passed with `--cd <dir>`) |

Custom profiles (name + command line + optional env) come from the config with id `custom:<name>`. Admin is not a
profile property but a launch flag: every profile is offered both ways.

## 7. Config (`src/config`)

One ini file: `sane-term.ini` next to the exe when it exists there (portable), else
`%APPDATA%\sane-term\sane-term.ini`. Written atomically (temp file + `MoveFileExW(REPLACE_EXISTING)`). Parsing is a pure
function over text (tests use strings); unknown keys are ignored, invalid values keep defaults, list sections repeat.

```ini
[General]
DefaultProfile=cmd
DefaultAdmin=0
DefaultDir=C:\Users\me          ; empty = %USERPROFILE%
Scrollback=10000
FontSize=15
UiScale=1.00                    ; interface zoom 0.75..2 (whole %), not the terminal text
Scheme=campbell
Theme=system
CopyOnSelect=0
CloseOnExit=clean               ; always | clean | never
CheckForUpdates=1               ; standalone sane-term.exe only
Window=100,100,1200,750,0

[Bookmark]
Name=Source
Path=K:\source

[Profile]
Name=Python
Command=py.exe -q
Env=PYTHONUTF8=1

[StartupTab]                    ; none = one tab with the default shell / dir
Profile=git-bash
Admin=0
Dir=K:\source                   ; empty = DefaultDir
```

`[StartupTab]` sections (≤ 16) list the tabs opened at start-up, in order; a section without `Profile` is dropped.

## 8. GUI (`src/ui`, `src/app`)

- Window: `WS_OVERLAPPEDWINDOW` with our own title bar (`app/titlebar.cpp`): `WM_NCCALCSIZE` removes only the
  caption (DefWindowProc's left / right / bottom frame kept; inset by the frame thickness at the top when maximized),
  so snap, animations, the taskbar and DWM dark mode / rounded corners / border stay native. One row at the top,
  32 px at 100 % (× the UI scale, below): our own tab strip (`ui/tabbar.cpp`, bottom-aligned; drag to reorder, middle-click /
  × closes, right-click menu; admin tabs carry a small red "Admin" pill — a dot when the tab is too narrow; label
  `[n] <short> <title>` — n = position for Ctrl+n, drawn dimmer, short = the title's last `/` or `\` component,
  omitted for renamed tabs and path-less titles; tabs shrink to share the width down to 88 px, then the strip
  scrolls with ‹ › buttons and the mouse wheel and keeps the active tab in view), `+` (new-tab dropdown) right after
  the tabs, free space, the settings gear, then our minimize / maximize-restore / close buttons (46 px each, drawn
  with ImDrawList; close hover #C42B1C). The gear is the Settings glyph (U+E713, 16 px) of Segoe Fluent Icons
  (`SegoeIcons.ttf`, Windows 11) or Segoe MDL2 Assets, a separate small ImFont, em box centered on whole pixels;
  a vector gear only when neither font exists. The row dims while the window is inactive; a 1 px top line in the border
  color when not maximized.
  `WM_NCHITTEST`: top band (frame thickness, not maximized) → `HTTOP*`; caption buttons → `HTMINBUTTON` /
  `HTMAXBUTTON` (Windows 11 Snap Layouts flyout) / `HTCLOSE`; clickable items the UI published last frame (tabs,
  `+`, the strip's scroll buttons, the gear) and ImGui windows reaching into the row (popups, settings) → `HTCLIENT`; the
  rest of the row → `HTCAPTION` (drag, double-click maximize, right-click system menu, Aero Snap from
  DefWindowProc). The caption buttons' hover / press come from `WM_NCMOUSEMOVE` / `WM_NCLBUTTON*` /
  `WM_NCMOUSELEAVE`; DefWindowProc never sees a click on them. A click on the caption closes open ImGui popups.
  Window text (taskbar, Alt+Tab): `<active tab title> - sane-term` (`Administrator: ` prefix when elevated). The
  rest of the window is the active tab's terminal.
- Look (`ui/theme.cpp`, `ui/ui_draw.cpp`): two palettes, Light and Dark; *Follow Windows* (default) picks one
  from `AppsUseLightTheme` and follows `WM_SETTINGCHANGE`. One neutral ramp + one accent per mode:

  | | page (title row) | surface (popups, settings) | field | border / strong | text / secondary | accent |
  |---|---|---|---|---|---|---|
  | Dark | #1B1B1B | #181818 | #202020 | #2E2E2E / #4C4C4C | #E6E6E6 / #8A8A8A | #4A90E2 |
  | Light | #F3F3F3 | #FFFFFF | #F7F7F7 | #E5E5E5 / #BDBDBD | #1A1A1A / #737373 | #0A64D8 |

  The title row keeps a step brighter hairline / secondary text (#383838 / #9B9B9B dark, #DEDEDE / #6B6B6B light)
  and 6 px hover rounding. Hover / press are overlays of the text color (≈ 6 % / 10 %), so they work on any
  background. Flat and quiet everywhere, no elevation: 1 px hairline borders and no shadows, 4 px control
  rounding, 6 px popups / settings / dialogs, thin rounded scrollbars, no ImGui title bars or grips; the accent only
  marks focus / selection, checked state and the one primary button. Inter 14 px for UI text, Segoe UI Semibold
  16 px for window titles, section labels and table headers Inter 12 px in the secondary color. Forms use one label
  column on every settings page. The terminal area keeps its scheme colors; the active tab is filled with the
  scheme background (rounded top, flared bottom corners) so it flows into the terminal, with the scheme foreground
  as text; inactive tabs are unfilled with secondary text, a rounded hover fill and hairline separators between
  quiet tabs.
  Custom-drawn: tabs, vector icons (+, ×, chevrons, check, caption glyphs; the gear is a font glyph, above), menu / combo rows (rounded hover highlight inset
  from the popup edge, thin accent bar on the selected row, shortcut / path right-aligned in the secondary color),
  combo fields (chevron, accent outline while open), text fields' accent outline while focused, checkboxes /
  radios (hairline square / circle, checked = accent outline + accent check / dot, no fill), segmented control
  (theme: hairline outline and dividers, the chosen option on a faint overlay), slider (font size: 2 px track,
  small accent knob, Ctrl+click / Enter types a value), sidebar entries (no fill: secondary text, primary when
  hovered / selected, thin accent bar on the selected page), pill buttons, dialog headers (title + ×). Custom
  profiles are plain form rows separated by hairlines (no cards). Settings and the New tab / rename dialogs use
  them; plain ImGui buttons are hairline-bordered with no fill, inputs and tables styled flat by the theme.
- UI scale / interface zoom: everything that is chrome — the ImGui style sizes and UI fonts, the title row (height,
  tabs, `+`, gear, caption buttons and the hit-test rects published from them), menus, popups, dialogs, toasts and
  the settings window (default / minimum size too) — derives from one value, `theme_scale()` = window DPI scale ×
  `Config.ui_scale` (Settings → Appearance → *Interface zoom*: a compact combo with 75 / 90 / 100 / 110 / 125 / 150 /
  175 / 200 %, + Reset), through `ui_px()` / `ui_font_size()`. The terminal text, its padding and scrollbar use the
  DPI alone (term_view asks PushFont for `round(FontSize × DPI) / theme_scale()`, which ImGui scales back), so zoom
  never changes the grid. NC metrics (resize band, maximized inset) stay system metrics at the window DPI. A change
  rebuilds the style between frames (like a theme or DPI change); an open settings window is rescaled by the same
  factor around its center and kept inside the main window. When the page is too narrow for the label column
  (small window, large zoom), form labels stack above their widgets, the sidebar narrows and the segmented control
  shrinks with ellipsized labels. No hotkeys: Ctrl+Shift+= is already font-bigger (where `+` is shifted).
- Start-up: `--profile` / `--admin` / `--dir` on the command line open that one tab. Otherwise the `[StartupTab]`
  list opens in order (unknown profile → the default profile, empty dir → the default dir), the first one active;
  with no list (or when none could open) one tab with the default shell / admin / directory. Settings → Startup:
  *One tab with the default shell and directory* / *These tabs:* (rows: shell, Admin, directory with a Default /
  bookmark / Browse… picker and a missing-folder marker, up / down / remove; *Add tab*, *Use the open tabs*).
- The default shell / admin / directory are only used for the default start-up tab and the new-tab hotkey
  (Ctrl+Shift+T); `+` always asks which shell. Its dropdown: *Open in* combo on top (Default directory, the bookmarks, *Browse…*;
  reset to the default each time it opens), then one row per profile — click the name to open it, its **Admin**
  button to open it elevated. Plus *New tab…* (dialog: shell combo, Admin checkbox, directory combo / text + Browse),
  *Settings…*, *Manage bookmarks…*.
- Tab context menu: Duplicate, Restart, Rename, Bookmark current directory, Close.
- Exit: when the process ends with code 0 the tab closes (`CloseOnExit=clean`), else it shows
  `[process exited with code N — Enter: restart, Esc: close]`. Closing the last tab closes the window.
- Keyboard: while the terminal has focus, `WM_KEYDOWN` / `WM_SYSKEYDOWN` / `WM_CHAR` / `WM_SYSCHAR` go to the app
  hotkey table first (`ui/hotkeys.cpp`), then to `term/input.cpp`, never to ImGui. When an ImGui popup / window
  has focus, keys go to ImGui as usual. The routing happens in the message loop before `TranslateMessage`, so a key
  the terminal consumed makes no `WM_CHAR`. AltGr (LeftCtrl + RightAlt) counts as neither Ctrl nor Alt; modifier
  keys, Alt+F4 and Alt+Space always reach the window. On an exited / failed tab Enter restarts and Esc closes.
- Hotkeys: Ctrl+Shift+T new tab, Ctrl+Shift+N New tab dialog, Ctrl+Shift+W close tab, Ctrl+Shift+D duplicate,
  Ctrl+Tab / Ctrl+Shift+Tab next / previous, Ctrl+1..9 go to tab [1]..[9] (so the shell doesn't get Ctrl+digit
  codes; NUL is still Ctrl+Space), Ctrl+C copy (when a selection exists, else
  ^C to the shell), Ctrl+V / Shift+Insert / Ctrl+Shift+V paste, Ctrl+Shift+C copy, Shift+PgUp / PgDn scroll,
  Ctrl+Shift+Home / End top / bottom, Ctrl+= / Ctrl+- / Ctrl+0 font size, Ctrl+wheel zoom, Ctrl+, settings.
- Mouse: drag selects (Alt+drag = block), double-click word, triple-click line, right-click = copy if selection else
  paste (conhost / ConEmu behavior), wheel scrolls the scrollback (or reports to the app in mouse mode, Shift
  overrides). Ctrl + mouse over an `http://` / `https://` URL underlines it with a hand cursor; Ctrl+click opens it
  in the default browser (`shell_open`, zc/shellopen.h; also in mouse mode: the click isn't reported). URLs are
  found in the shown text (`term_url_at`, `src/term/link.cpp`), across wrapped lines; only those that also pass
  `url_web_safe` (zc/pathsafe.h) are links, so the tooltip shows exactly what a click opens.
- Render: ImGui draw list per visible row — background runs merged, glyphs placed per cell at `col × cell_w`
  (fallback glyphs never shift the grid), bold = bright color + 1 px faux-bold, underline / strike as lines, cursor
  block / bar / underline (blinking, hollow when unfocused), selection overlay. Cell size from the mono font at the
  current size, snapped to whole pixels. Fallback fonts merged into the mono and UI fonts (files memory-mapped,
  glyphs baked on first use): Segoe UI Symbol, MS Gothic, Microsoft YaHei, Malgun Gothic, Segoe UI Emoji
  (monochrome).
- Frame pacing: sleep in `MsgWaitForMultipleObjectsEx` when idle; reader threads wake the UI with one coalesced
  `PostMessage(WM_APP_WAKE)`; the cursor blink uses a timeout, not a busy loop. Frames run at vsync while there is
  user input and for 1 s after it (hover delays); otherwise one frame per wake-up or due `app_wake_in` deadline.
- Threading: each Tab owns an `SRWLOCK`. Reader threads take it exclusively for `term_feed`; the UI takes it to
  draw and to resize. Tabs are heap objects that live until their pty is closed (`pty_close` joins the callbacks).

## 9. Testing

- `build/<preset>/sane-term-tests.exe [filter...] [-v] [-l] [-k]` — unit tests for term (byte streams → expected grid, cursor,
  attributes, replies), input translation, config round trips, profile command lines, and live ConPTY tests
  (`cmd.exe /c echo` → text appears in a Term; resize; exit code; broker protocol through a non-elevated broker
  started with `--pty-broker` via `CreateProcess`, so no UAC prompt in tests; the same through
  `sane-term-broker.exe`).
- Dev flags (`--type`, `--shot`, `--after`, `--exit-after`, `--open`, `--tabs`, `--fake-admin`, `--look-active`)
  only work with `SANE_TERM_DEV=1` in the environment; a bad / too-long `--ini`, `--shot` or `--dir` path exits with
  code 2 (never falls back to the real config); `--type` never types into an admin tab; scripted runs ignore real
  keyboard and mouse input.
- GUI flags: `--ini <file>` (use this config; `none` = defaults, nothing saved), `--type "<text>"` (sent to
  the first tab once it runs; `\r`, `\n`, `\e`, `\t` escapes), `--shot <file.png> [--after <ms>]` (PrintWindow of the
  app window only), `--exit-after <ms>`, `--profile <id> [--admin] [--dir <path>]` (initial tab instead of the
  defaults and the start-up list; also the user-facing command line), `--open
  menu|dialog|settings[-startup|-bookmarks|-profiles|-appearance|-about]|tabmenu|rename` (opens the `+` dropdown, the New
  tab dialog, a settings page, or the active tab's context menu / rename popup once the start-up tab settled, then
  draws a few more frames so auto-sized windows fit, for screenshots), `--maximized`
  (start maximized; in a scripted run the maximized geometry is applied without activating the window),
  `--theme system|light|dark` (overrides the config's theme, not saved), `--tabs N` (N more default tabs after the
  start-up ones), and for scripted runs only: `--fake-admin N` (tab N is drawn as an admin tab; nothing is
  elevated — scripted runs ignore input, so the flag is never acted on), `--look-active` (draw the title row as in
  the foreground window instead of dimmed). `--shot` / `--exit-after` runs show the window without activating it
  and ignore real mouse / keyboard input (the caption buttons don't react; their area hit-tests as client).

## 10. Decision log

1. ConPTY instead of a hidden console + screen scraping (ConEmu's way): one supported API, VT output, works for
   every console program on Windows 10 1809+.
2. Own VT emulator (`src/term`) instead of libvterm: the library policy allows only Dear ImGui / Inter; the needed
   subset is small and testable.
3. One elevated broker per GUI instance instead of one helper per admin tab. The broker is the pipe *client*, so
   no impostor can connect to it — but a medium GUI holding an elevated capability can be driven by same-user code
   while it is live (security review 2026-12, BRK-1). Kept by user decision (ConEmu-style mixed window) with the
   mitigations of §12; the broker now lives only while admin sessions exist (re-prompt accepted).
4. Own ini (not ImGui's ini handler as in peregrine): there is no docking layout to persist, and pure parse /
   write functions are testable.
5. No reflow on resize: simplest correct behavior; ConPTY repaints the visible screen.
6. Tab order lives in `ui/tabs.cpp`, not in ImGui: the tab bar is not `Reorderable`; each frame ImGui's order of
   known tabs is overwritten with ours (ImGui only sorts by submission order when a tab is added), and dragging is
   done by `ui/tabbar.cpp`. So "Duplicate" can insert next to its source and hotkeys can activate any tab, with
   ImGui following via `SetSelected`. (The ImGui tab bar is gone since 12; the order still lives in tabs.cpp.)
7. Box drawing / block elements (U+2500–U+259F) and Powerline arrows (U+E0B0–E0B3) are drawn as shapes
   (`ui/box_glyphs.cpp`), not font glyphs: font glyphs leave seams between cells and Cascadia Mono has no
   Powerline glyphs.
8. Each local pty session has a writer thread with a queue (≤ 32 MiB): `pty_write` never blocks, even when the
   child doesn't read its input or when called from inside `on_output`.
9. Cursor blink stops 30 s after the last input (cursor stays solid) so an idle window draws nothing.
10. Own title bar instead of the system caption + a separate tab strip (~61 px at 100 %: 31 px caption + 30 px
    strip → one 32 px row, like Windows Terminal). Standard custom-frame technique (`WM_NCCALCSIZE` /
    `WM_NCHITTEST` on a `WS_OVERLAPPEDWINDOW`) rather than `WS_POPUP` or `DwmExtendFrameIntoClientArea`, so snap,
    animations, Snap Layouts and the DWM frame stay native. The hit test reads rects the UI published in the last
    frame, so it matches what is on screen. The top 1 px border is drawn by us (the client area now reaches the
    window top); where DWM draws its own border there, it simply covers ours.
11. Start-up tabs are their own list (`[StartupTab]`), separate from the default shell / dir, which keep serving
    Ctrl+Shift+T; an empty list means "one default tab", so existing configs behave as before. Settings has a
    Startup page (a 16-row table would crowd General). Switching to "one tab" empties the list but keeps a copy while
    the settings window is open, so switching back restores it. Renaming a custom profile updates the entries that
    use it, like the default profile.
12. Own look instead of styled stock ImGui widgets (§8): ImGui's tab bar, combo arrow, checkbox, title bar, selectable
    and separator looks can't be made flat / Windows-11-like by colors and sizes alone, so the title row and the
    widgets that showed through are custom-drawn on ImGui's item protocol (ItemAdd / ButtonBehavior: ids, disabled
    state, tooltips, keyboard navigation keep working) in `ui/ui_draw.cpp`; plain buttons, text fields and tables
    stay ImGui's, styled flat. The tab strip is our own (supersedes the ImGui tab bar of 6): tabs.cpp's order is
    drawn as is and selection is simply `tabs_active()`, so the order overwrite and the `SetSelected` forcing are
    gone; shrinking / scrolling and the close / middle-click / context-menu / drag behavior are reimplemented in
    `ui/tabbar.cpp`. Only Light and Dark exist (+ Follow Windows); headings use Segoe UI Semibold from
    `%WINDIR%\Fonts` because Inter is embedded in one weight only. Icons are vector geometry (crisp at any DPI), not
    font glyphs. After the first round the panels went darker and flatter on the user's request ("less material"):
    surface close to the title row's darkness, no shadows, smaller radii, no filled pills / cards, hairline
    checkboxes / buttons, accent only for focus, selection and the primary action. The approved title row keeps its
    own hairline / secondary colors (`row_border`, `row_text_dim`) and 6 px rounding so it didn't change.
13. Interface zoom multiplies the DPI scale for all chrome through the one `theme_scale()` accessor (everything was
    already routed through it), instead of a separate factor applied per widget; the terminal font compensates, so
    zoom and terminal font size stay independent. The settings gear uses Segoe Fluent Icons (supersedes "icons are
    vector" in 12 for the gear only): its rounded teeth can't be drawn as clean strokes at 16 px, and the font glyph
    is the one Windows itself uses. The caption buttons, `+` and tab × stay vector: compared 1:1 at 100 / 125 / 150 %,
    the unhinted (stb_truetype) Fluent caption / plus glyphs land their 1 px strokes between pixels at some sizes
    (a grey 2 px minimize bar at 125 %, a soft `+` at 100 %), the pixel-exact vector shapes are crisp at all scales.

14. sane-win-term is also a library (§13) for other ImGui apps (first: multi-acc-ade, as a git submodule, replacing
    its own terminal fork). Everything but the window host became the `sane_term` static library; the symbols are
    isolated with one namespace (`sane`) and private include paths rather than prefixes or a DLL (a host shares one
    ImGui and its context with us; the code stays as it was). sane-term.exe is the first host and goes through the
    same calls (`wnd_proc`, `dispatch_message`, `tick`, `new_frame`, the panel, `end_frame`), using internal headers
    only for what no embedder gets: the title-row hook, its own ImGui style / interface zoom and the dev flags. The
    library keeps owning the settings file (a host passes its path). A separate `sane-term-broker.exe` exists for hosts
    so their exe never runs elevated; sane-term.exe stays one file and its own broker. The split was checked against
    the previous build: `--shot` screenshots of 11 dev-flag scenarios (menus, dialogs, settings pages, admin pill,
    light theme, maximized) are byte-identical, and so are `--type` output and the saved ini.
15. Clickable links are plain-text URLs under Ctrl+click (Windows Terminal's gesture; a plain click stays a
    selection). Only `http` / `https` and printable ASCII (no spaces, quotes, `<>` etc., no concealed cells), so
    what opens is exactly the text shown: no look-alike Unicode hosts, no other URL schemes / file paths handed to
    the shell, nothing that could split a command line. Trailing sentence punctuation and unbalanced `)` / `]` are
    dropped. OSC 8 hyperlinks stay ignored (their target is hidden behind arbitrary text and would need per-cell
    link storage).
16. The code the apps share (core types and strings, ini, file I/O, path checks, file trust, hardening, the window /
    D3D11 / placement / fonts / clipboard / dialog pieces) comes from libzcomms, a git submodule
    (`third_party/libzcomms`), instead of our own copies. The terminal itself (VT emulator, ConPTY + broker, shells,
    box glyphs) stays here: this library is how the other apps get it. Behaviour is unchanged (libzcomms'
    `docs/migration/*.md` settings: the ini dialect flags, `HARDEN_DEFAULT`, 1100 × 700 / 200 × 150 placement, 1 MiB
    paste limit, ...) except where its hardening differs on bad input: path conversions that don't fit fail instead of
    truncating, error text for codes Windows has no message for reads `error 0x...`, the folder picker never changes
    the working directory.
17. Embedding in multi-acc-ade (EMBEDDING.md): its own `sane-term.ini` in the ADE's data folder (`ini_none` with its
    `--ini none`); `dispatch_message` runs for every message of its loop; the ADE's own shortcuts win over our
    hotkeys through `Host.host_key` (it keeps only the keys it binds: Ctrl+, Ctrl+J, Ctrl+`); admin tabs through
    `sane-term-broker.exe` shipped next to Overseer.exe (no ADE / CEF code runs elevated); our floating settings
    window for now; new tabs start in the ADE's active project unless the settings name a default directory
    (`Host.work_dir`). Both repositories keep `third_party/libzcomms` on the same commit.
18. Self-update via `libextupdate` (`third_party/libextupdate`, git submodule): added and linked ONLY inside
    `SANE_TERM_BUILD_APP` for standalone `sane-term.exe` (`src/app/update_ui.*`), never into `sane_core` or
    `sane_term` (embedding hosts run their own updater and do not initialize the submodule). Version lives in
    `src/version.h` (used by C++ and the `VERSIONINFO` resources in `gui.rc` / `broker.rc`). `--pty-broker` returns
    before `extup_init`, so the elevated broker never runs the updater; `winhttp.dll` and `version.dll` are
    delay-loaded. Settings → About exposes the version, the startup-check toggle (`CheckForUpdates`), skipped tag
    (`SkipUpdateTag`), and a manual check button through a small `UpdateHook` so `src/ui` stays free of `extupdate`.

## 11. Implementation notes (Phase 1 interpretations)

- term: DECRQM (`CSI ? Ps $ p`) is answered (`?9001` reported as not recognized) and DECALN (`ESC # 8`) is
  implemented. RIS also clears scrollback (title / cwd kept). Shrinking rows drops lines from the top only down to the
  cursor row. SU on a full-height region of the main screen pushes into scrollback like LF. OSC 7 paths that are not
  drive paths (WSL `/home/...`) are kept as-is. `term_text` joins a wrapped line without trimming at the wrap, so a word
  split by the wrap copies whole. Parsed and ignored: DECCOLM, DECSCNM, mouse 1005 / 1015, `?2026`, left / right
  margins; OSC 10 / 11 color queries get no reply.
- pty: the GUI disconnects a wrong pipe client and keeps waiting (15 s) instead of failing; the broker connects with
  `SECURITY_IDENTIFICATION` so the GUI can't impersonate it. `pty_query_cwd` uses the spawn's process handle (no pid
  reuse). Elevated spawns without a cwd get the GUI's directory (the broker's is System32); input written before the
  broker is up is buffered (64 KiB). Admin tabs are labeled by the requested flag — `pty_is_elevated` is true for
  every session when the GUI itself is elevated. If `on_exit` hasn't run yet, it runs during `pty_close`.
- config: a `;` / `#` after whitespace starts a comment; double-quoted values are taken literally; `Command` / `Env`
  are never comment-stripped; Env `;` splits only before `NAME=`; files are written with CRLF. Custom profiles without
  Name or Command are dropped; duplicate custom names keep the first; custom env `%VARS%` are expanded. WSL `--cd`
  doubles trailing backslashes so the closing quote isn't escaped.
- input: in bracketed paste only the ESC of an embedded `ESC[201~` is removed (removing the whole marker could join
  the remaining pieces into a new one). F21–F24 send `CSI 42~`–`45~` (non-standard).

## 12. Security model (review 2026-12)

Five parallel reviews (broker, terminal output, config / launching, GUI, build / release) and their fixes; findings
IDs (BRK-, TERM-, CFG-, GUI-, BLD-) are referenced in code comments. Threat model: hostile bytes printed by any child
(`type` / `cat` of a file, curl, ssh, `git log`), other users on the machine, files dropped by a browser, and
same-user code trying to borrow elevation through the GUI.

- **Binary / loading**: `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)` + `SetDllDirectoryW(L"")` are the
  first calls of `wWinMain` (before the broker branch); linked with `/DEPENDENTLOADFLAG:0x800`, `/guard:cf`,
  `/CETCOMPAT`, `/Brepro`; d3d11 / dwmapi / d3dcompiler_47 are delay-loaded (broker mode never loads them); ImGui's
  gamepad (xinput) support is off. A DLL planted next to the exe is not loaded (verified against v0.1.0, which did).
- **Process lockdown** (`zc/harden.h` (libzcomms), GUI and broker): the process DACL denies the same user
  `PROCESS_DUP_HANDLE`, `VM_READ` / `VM_WRITE` / `VM_OPERATION`, `CREATE_THREAD`, `WRITE_DAC`, `READ_CONTROL`
  (an `OWNER RIGHTS` ACE removes the owner's implicit rights; query / synchronize / terminate stay, so taskkill
  works); a TLS callback + start-up sweep lock every thread the same way (the token default DACL is left alone:
  children copy it and break). Mitigation policies: image load (no remote / low-label images, prefer System32) and
  extension-point disable. Side effect: same-user debuggers can't attach; `Stop-Process` needs `-Force`.
- **Input trust** (`app_last_input_trusted`): `GetCurrentInputMessageSource` per keyboard / mouse message; posted
  (`PostMessage` / `SendMessage`) or injected (`SendInput`) input is refused for admin tabs (typing, paste, mouse
  reports, Enter-to-restart) and for every action that starts or acts on an admin tab (+ menu Admin, New tab
  dialog, duplicate / restart / rename / bookmark of admin tabs, Ctrl+Shift+T with a default admin shell), with a
  toast. Start-up admin tabs (command line, `[StartupTab] Admin=1`, default admin) wait for Enter before the UAC
  prompt, so nothing outside the window can make sane-term ask for elevation.
- **Broker**: see §5 (lifetime tied to admin sessions, strict argv, creation-time check, private pipe DACL, exited
  sessions freed, env denylist, safe program resolution). **Residual risk (accepted, mixed window)**: while an admin
  tab is open, same-user code that can get around the lockdown (e.g. hardware-level input automation, a kernel /
  admin attacker) can still type into it; Windows Terminal's separate elevated window would close this.
- **Terminal output**: replies are numeric only (no title / OSC / DECRQSS echo); OSC 8 / 52 ignored; Ctrl+click
  opens only visible ASCII `http(s)` URLs and only on trusted input (§10.15); OSC 7 / 9;9
  accepted only as local drive or POSIX paths (OSC 7 host must be empty, `localhost` or this machine) and
  re-validated by the GUI (`zc/pathsafe.h`); titles are cleaned of C0 / C1 / bidi / format characters
  (`zc/text.h`) and a non-elevated tab can't claim `Administrator:`; output is fed in 1 KiB slices with the lock
  yielded every 4 ms, and REP / insert mode are linear, so hostile output can't freeze the window.
- **Paste / copy**: one filter for all pastes keeps only TAB / CR / LF of the control characters (no ESC, ^C, C1);
  multi-line or > 5 KB pastes ask first (`WarnPaste`, "Don't ask again"); a single copied line loses its trailing
  newline; > 1 MB is refused; concealed (SGR 8) text copies as spaces; X10 mouse reports stop at column / row 93.
- **Config / shells**: built-in shells come from system locations only (System32, `FOLDERID_ProgramFiles`, HKLM;
  per-user Git / pwsh installs flagged), never `%ComSpec%` / environment variables; custom program paths are quoted
  when unambiguous, else the Profiles page warns; a portable `sane-term.ini` is used only without a Mark of the Web,
  with a trusted owner and no write access for other users (else `%APPDATA%` + a 10 s notice); an unreadable config
  is moved to `.bad-<stamp>` instead of being overwritten; saves go through a random `CREATE_NEW` temp file; `%VAR%`
  expansion never returns truncated text.
- **Dev flags**: need `SANE_TERM_DEV=1` (§9).
- **Embedded** (§13): the same trust rules (the host routes its messages through `wnd_proc` / `dispatch_message`);
  tabs the host opens through the API never prompt for elevation by themselves. The host's process isn't locked
  down by us (CEF, debuggers): an embedded admin tab inherits whatever its host allows, so hosts that offer admin
  tabs should use `sane-term-broker.exe` and harden what they can.
- **Release**: SHA-256 in the release notes, `THIRD_PARTY_NOTICES.txt` attached; editor swap files are ignored
  (`.CMakeLists.txt.swp` was untracked; it stays in the v0.1.0 history by user decision). Unsigned exe (SmartScreen).

## 13. Embedding (library)

The terminal is also a static library for other Dear ImGui applications on Win32 (first user: multi-acc-ade, as a
git submodule). The host adds this repository with `add_subdirectory` and links `sane_term`; `include/sane_term.h` is
the whole contract (its header comment shows the call sequence). sane-term.exe makes the same calls (decision 14).

- **Isolation**: all code is in namespace `sane`; `src/` is a private include path, so the host's own `term/term.h`,
  `Config`, `g_config` ... never meet ours. The shared code is libzcomms (global names, no namespace): a host that
  has it too keeps one copy (we `add_subdirectory` it only when `zc_core` doesn't exist yet), and a host must not
  carry its own global copies of the same names (`Vec`, `str_copy`, `timer_now`, ...). Compile flags stay private and link options
  (CFG, CET, DLL search) stay on our exes. ImGui: the host's `imgui` target when it exists (same Dear ImGui version
  with `IMGUI_USE_WCHAR32`: one ImGui, one context), else the vendored copy. The CRT must match (static).
- **Host → library** (`Host`): the HWND (clipboard, folder picker parent, key routing; `set_window` when created
  after `init`), wake-ups from any thread and timed redraws, the DPI, whether the window is active; optionally a
  callback for "last tab closed", the settings file (`ini_path`, default sane-term's own; `ini_none`) and the keys
  the host keeps (`host_key`: its own shortcuts; that key press and its characters go to ImGui, not to our hotkeys or
  the shell) and the host's work folder (`work_dir`: where new tabs start while the settings name no default
  directory).
- **Per message / iteration / frame**: `wnd_proc` wraps the host's window procedure (input trust, §12);
  `dispatch_message` replaces TranslateMessage + DispatchMessageW (key routing: hotkeys, then the shell, never ImGui,
  while the terminal has the keyboard); `tick` every iteration (ended tabs, settings save; `tick_due_in` for the
  wait); `new_frame` instead of `ImGui::NewFrame`; `draw` inside the host's window; `draw_windows` (settings, New tab
  dialog); `end_frame`; `after_frame` (folder picker, outside the frame); `shutdown` before the ImGui context goes.
- **Look**: our ImGui style is never applied: the host's style rules ImGui's widgets; ours (the strip, menus,
  settings, dialogs) use our Light / Dark palette and the chrome scale the host passes (`set_look`: its style's
  FontScaleDpi). Fonts: the host's (`set_fonts`), missing ones from `%WINDIR%\Fonts` (Segoe UI instead of the
  embedded Inter; Cascadia Mono + fallbacks). The terminal text is the DPI-scaled font size divided by the host style's
  FontScaleMain × FontScaleDpi, so a host UI zoom never changes the grid. The settings window hides Theme and
  Interface zoom (the host's).
- **The panel**: the tab strip at the window's cursor (32 px at 100 %, the gear at its right end, no caption
  buttons), then the active terminal filling the rest of the content region; toasts at the bottom right of the
  viewport. The terminal has the keyboard while the panel's (root) window has ImGui focus, no popup is open and no
  text field is active; without tabs it keeps it for the hotkeys (Ctrl+Shift+T), and `tabs_empty` lets the host hide
  the panel.
- **Tabs from the host**: `open_start_tabs`, `open_profile`, and command tabs (`open_command`: command line, env,
  title, start folder, close-on-exit; never elevated — tool sign-ins); `activate_tab`, `close_tab`, `active_title`,
  `open_settings`, `zoom_font`. Admin tabs opened through the API wait for Enter in the tab before the UAC prompt
  (BRK-2), like start-up tabs. For the host's dev runs: `send_input` (raw input, never into admin tabs),
  `tab_has_output`, `select_all` / `select_cells`.
- **Admin tabs**: `set_broker_exe` points the elevation at `sane-term-broker.exe` (target built when the host
  depends on it; ship it next to the host's exe). An exe that serves as the broker must hand `--pty-broker` command
  lines to `broker_main` first thing (`is_broker_command_line`), after hardening itself.
- **Only in sane-term.exe**: the title bar and caption buttons (`app/titlebar.cpp`, through the strip's `TitleRow`
  hook), window placement (`Window=` in the ini), theme / interface zoom, process lockdown, safe working directory,
  dev flags.
