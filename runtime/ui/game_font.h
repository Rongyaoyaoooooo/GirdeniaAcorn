// The game's own lettering for Reluxe's menus (2026-12-16; user: "snappy like" a Wonder port's menu, which sets its
// menu in its game's font): New Super Mario Bros. U Deluxe's MarioFont (redpro_MarioFontSolid, at its two sizes), read
// from the player's own game files (romfs Font/BmpFont_US.szs) into an ImGui font atlas. Nothing of the game is shipped;
// without the game files (the start screen before setup) the shipped Baloo 2 stands in.
#pragma once
#include "imgui.h"

struct GameFonts {
    ImFont *big, *small;  // the 86 and 42 px fonts (each sized as its cell: FontSize = a line's height), or Baloo 2
    bool from_game;
};
// Call after the atlas's other fonts are added: it adds these, builds the atlas and puts the game's glyphs in.
// romfs_dir: the game's romfs (NULL or not there: Baloo 2 alone).
GameFonts game_fonts_load(ImFontAtlas *atlas, const char *romfs_dir);
