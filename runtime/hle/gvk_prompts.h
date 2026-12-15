// The button prompts of Pikmin 1 and 2 drawn for the controller in use (gvk_prompts.c); put in place by gvk_pack.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "../nvn/glyph_art.h"
#include "../nvn/vulkan/texmods.h"

int prompt_find(uint64_t hash);                             // by Hagi's hash of the texture; -1: not a prompt
bool prompt_spec(int i, GaSpec *s);                         // what it is now; false: the game's own picture stays
void prompts_dump(void);                                    // (debug)
bool prompt_draw(int i, const GaSpec *s, ModImage *m);      // that, drawn (m: as texmods_load_file leaves it)
