// Frames between the games' own (runtime/hle/gvk_frames.c). The game's drawing commands go through here on their way to
// the GPU: each fr_ call is the vkCmd one of its name, noted as well while in-between frames are on.
#pragma once
#include "../nvn/nvn.h"
#include "../nvn/vulkan/vk.h"
#include "gvk_wide.h"

void fr_begin(VkCommandBuffer cb);
void fr_submit(uint32_t n, const VkSubmitInfo *si, VkFence fence);      // (after the game's own submission)
void fr_fences_waited(uint32_t n, const VkFence *f);                     // the game is about to use that frame's memory again

void fr_pass_begin(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi);
void fr_pass_end(VkCommandBuffer cb);
void fr_barrier(VkCommandBuffer cb);
void fr_pipeline(VkCommandBuffer cb, VkPipelineBindPoint at, VkPipeline p);
void fr_sets(VkCommandBuffer cb, VkPipelineBindPoint at, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *sets);
void fr_vertex_buffers(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *off);
void fr_index_buffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkIndexType t);
void fr_viewport(VkCommandBuffer cb, const VkViewport *v);
void fr_scissor(VkCommandBuffer cb, const VkRect2D *r);
void fr_push(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, uint32_t at, uint32_t size, const void *data);
void fr_projection(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, const float p[16]);  // (the next draw's)
void fr_draw(const WideCb *w, VkCommandBuffer cb, uint32_t count, uint32_t inst, uint32_t first, uint32_t first_inst);
void fr_draw_indexed(const WideCb *w, VkCommandBuffer cb, uint32_t count, uint32_t inst, uint32_t first, int32_t voff, uint32_t first_inst);
void fr_image_gone(VkImage image);
void fr_object_gone(void);
void fr_copy_image(VkCommandBuffer cb, VkImage src, VkImage dst, uint32_t n, const VkImageCopy *r);

// The game presents: true when this module shows the frame (and those before it) itself
bool fr_present(VkImage image, VkFormat format, uint32_t w, uint32_t h);
void fr_drain(void);   // everything handed over is shown, and the presenter is the caller's again
void fr_idle(void);    // and nothing is being drawn again: what it uses may go
bool fr_on(void);

// runtime/hle/gvk.c: an image of ours as the presenter takes one
void gvk_wrap_image(NvnTexture *t, TexBackend *b, VkImage image, VmaAllocation mem, VkFormat format, uint32_t w, uint32_t h, const char *label);
