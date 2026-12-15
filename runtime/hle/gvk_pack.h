// Texture packs for Pikmin 1 and 2, in Dolphin's format, and Dump textures (gvk_pack.c).
#pragma once
#include <stdbool.h>

#include "../nvn/vulkan/vk.h"

#ifdef __cplusplus
extern "C" {
#endif
int pack_count(void);                 // replacement files found at the game's start
bool pack_view(VkImageView view);     // one of a pack's textures (it has mipmaps whatever the game's had: sampler_now)
void pack_view_gone(VkImageView v);   // a view of the game's destroyed: its name with it
#ifdef __cplusplus
}
#endif
