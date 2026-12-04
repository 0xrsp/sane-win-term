#pragma once
// New-tab menu (shell × admin × directory) and the New Tab dialog (DESIGN.md §8). Owner: agent D (app shell).
#include "core/types.h"

namespace sane {

void newtab_menu_items();       // ImGui menu items (inside a BeginPopup / BeginMenu the caller opened)
void newtab_dialog_open();
void newtab_dialog_draw();      // every frame (no-op while closed)

}  // namespace sane
