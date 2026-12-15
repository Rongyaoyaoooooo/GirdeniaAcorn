// The start screen's pictures (runtime/ui/launcher.mm), in the look of the game's own menus: Reluxe's name in the
// game's lettering, the game as a "?" block on a white card, and the sky and hills behind them.
#pragma once
#include "imgui.h"

namespace reluxe {
// How far along the game is: no game files yet (a used, brown block), its files are there but the game code isn't
// built for this version (a "?" block, faded), ready to play (a "?" block)
enum Stage { LEAF, BUD, FLOWER };

void start();                       // (each start screen) the drawn pictures, and the start of the flowers' opening
void load_ground(int title);        // the game's title picture, read from its own files on a thread (once)
void upload();                      // each frame: pictures read since go to the GPU
void finish();                      // leaving the start screen: everything freed

// The sky, clouds and hills behind it all
void backdrop(ImDrawList *dl, ImVec2 ds, int title);
// RELUXE in the game's lettering, centered on c, h high; returns its width
float logo(ImDrawList *dl, ImVec2 c, float h);
// The game's card: its "?" block. lit: 0 - 1, how selected it is.
void bubble(ImDrawList *dl, ImVec2 c, float r, int title, Stage stage, float lit);

// Text as the game's menus have it: white, dark around the edge
void glass_text(ImDrawList *dl, ImFont *font, float size, ImVec2 p, const char *t, float lit = 0, float alpha = 1);
// A red pill behind a label, as the game's map buttons. lit: 0 - 1.
void glass_pill(ImDrawList *dl, ImVec2 a, ImVec2 b, float lit, float k);
}  // namespace reluxe
