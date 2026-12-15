// The world without the HUD, for HDR (runtime/hle/gvk_world.c)
#pragma once
#include "../nvn/vulkan/vk.h"

typedef struct { VkImage image; VmaAllocation mem; TexBackend back; uint32_t w, h; } World;

void world_view_made(VkImageView view, VkImage image, VkFormat format);   // (the games' objects: which image a pass draws into)
void world_framebuffer_made(VkFramebuffer fb, uint32_t n, const VkImageView *views);
void world_pass(VkFramebuffer fb);     // a render pass of the game's frame buffer begins
bool world_wanted(void);               // frames go out as HDR
// Before the first of the HUD's draws, and before the picture goes to the screen (last: nothing was drawn over it):
// true when the frame's copy is still to be made (world_copy, outside a render pass)
bool world_due(bool last, bool menu);
void world_copy(VkCommandBuffer cb, uint32_t w, uint32_t h);
bool world_take(void);                 // the frame is done: is there a world for it? (starts over)
// The copy (w x h) into an image for the presenter, with mipmaps, iw x ih as the picture's is
void world_keep(VkCommandBuffer cb, World *to, uint32_t iw, uint32_t ih, uint32_t w, uint32_t h);
void world_free(World *w);             // (GPU idle)
