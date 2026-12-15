// The start screen's pictures (runtime/ui/launcher.mm): Liftoff's name spelled in flowers, as the games spell theirs, a
// glass bubble per game like the ones their files are picked in, and the ground behind them.
#pragma once
#include "imgui.h"

namespace liftoff {
// How far along a game is, as its Pikmin would be: a leaf (no game files yet), a bud (its files are there, the game
// code isn't built for this version), a flower (ready to play)
enum Stage { LEAF, BUD, FLOWER };

void start();                       // (each start screen) the drawn pictures, and the start of the flowers' opening
void load_ground(int title);        // the game's title picture, read from its own files on a thread (once)
void upload();                      // each frame: pictures read since go to the GPU
void finish();                      // leaving the start screen: everything freed

// The ground behind it all: the game's own title picture, or leaves of its season drawn here until its files are there.
// Another title: the new one fades in over the last.
void backdrop(ImDrawList *dl, ImVec2 ds, int title);
// LIFTOFF in flowers, centered on c, h high; returns its width
float logo(ImDrawList *dl, ImVec2 c, float h);
// A game's bubble with its number in it. lit: 0 - 1, how selected it is.
void bubble(ImDrawList *dl, ImVec2 c, float r, int title, Stage stage, float lit);

// Text as the games' menus have it: white glass, dark around the edge
void glass_text(ImDrawList *dl, ImFont *font, float size, ImVec2 p, const char *t, float lit = 0, float alpha = 1);
// A pill of glass behind a label. lit: 0 - 1.
void glass_pill(ImDrawList *dl, ImVec2 a, ImVec2 b, float lit, float k);
}  // namespace liftoff
