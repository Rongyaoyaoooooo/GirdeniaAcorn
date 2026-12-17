// The in-game menu's lettering (runtime/ui/menu.mm), in the look of New Super Mario Bros. U Deluxe's own menus. (The
// start screen has its own, plainer look since 2026-12-16: clean_ui.h.)
#pragma once
#include "imgui.h"

namespace reluxe {
// Text as the game's menus have it: white, dark around the edge (lit: 0 - 1, a warm yellow as a picked item's)
void glass_text(ImDrawList *dl, ImFont *font, float size, ImVec2 p, const char *t, float lit = 0, float alpha = 1);
}  // namespace reluxe
