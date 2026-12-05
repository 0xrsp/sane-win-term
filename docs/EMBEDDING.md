# Embedding in multi-acc-ade — open decisions

How the library works: [DESIGN.md §13](DESIGN.md). These are the choices left for the integration into
`K:\source\multi-acc-ade` (submodule + `import .../sane_term.sb`, replacing its own terminal panel). Remove each one from
here once it is decided and recorded (DESIGN.md decision log / §13). Decided: decision 17.

## 1. The embedded tab strip's size

Embedded, the strip is 32 px high at 100 % (as sane-term's title row) with a 36 px settings gear at its right end.
Both are a first guess for a docked panel.

- Decide after seeing it in the ADE's side panel: keep, or make it smaller (e.g. 28 px) / let the host pass it.

## 2. Settings: floating window or a page of the ADE's settings

The gear opens sane-term's own floating settings window (General, Startup, Bookmarks, Profiles, Appearance; Theme /
Interface zoom hidden when embedded). The first integration keeps it (decision 17).

- Later, if it feels out of place next to the ADE's settings: the library draws its pages into a region the host
  gives it, so they appear as a "Terminal" page there (needs a `draw_settings_page` style API).
