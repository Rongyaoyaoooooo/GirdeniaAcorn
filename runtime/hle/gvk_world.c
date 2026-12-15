// The world without the HUD: what HDR needs of Pikmin 1 and 2 (runtime/hle/gvk.c).
//
// The games draw in 8-bit color, the GameCube's way: white is as bright as it gets, for a sheet of snow, a glow at its
// core and the HUD's numbers alike. An HDR display can show the glow brighter than the rest, but has to be told which is
// which. So just before a frame's first HUD draw its picture is copied; the presenter compares the two (present_hdr.frag
// in runtime/nvn/vulkan/shaders.c): where they're still the same it's the world's, and what's bright there and stands out
// from around it goes on past paper white. The HUD, menus and movies stay at paper white.
#include "gvk_world.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "gvk_frames.h"
#include "hagi.h"

bool movie_on_screen(void);  // movie.c

typedef struct { uint64_t key; VkImage image; VkFormat format; } Note;
static Note g_view[4096], g_fb[1024];  // (the latest ones; a view or framebuffer is looked up soon after it's made, or often)
static uint32_t g_nview, g_nfb;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static World g_work;        // this frame's copy (no mipmaps)
static VkImage g_from;      // the frame buffer being drawn into
static VkFormat g_format;
static bool g_done, g_menu;

bool world_wanted(void) { return g_vk.hdr_out != HDR_OUT_NONE; }

void world_view_made(VkImageView view, VkImage image, VkFormat format) {
    pthread_mutex_lock(&g_lock);
    g_view[g_nview++ % 4096] = (Note){(uint64_t)view, image, format};
    pthread_mutex_unlock(&g_lock);
}
void world_framebuffer_made(VkFramebuffer fb, uint32_t n, const VkImageView *views) {
    if (n < 2) return;  // (the frame buffer has depth too; a picture on its way to a texture or the screen hasn't)
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 4096; i++)
        if (g_view[i].key == (uint64_t)views[0]) { g_fb[g_nfb++ % 1024] = (Note){(uint64_t)fb, g_view[i].image, g_view[i].format}; break; }
    pthread_mutex_unlock(&g_lock);
}
void world_pass(VkFramebuffer fb) {
    static VkFramebuffer last;
    if (!world_wanted() || (fb == last && g_from)) return;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < 1024; i++) if (g_fb[i].key == (uint64_t)fb) { last = fb, g_from = g_fb[i].image, g_format = g_fb[i].format; break; }
    pthread_mutex_unlock(&g_lock);
}

bool world_due(bool last, bool menu) {
    (void)last;
    if (menu) g_menu = true;  // (a screen of its own: nothing of it is the world)
    if (g_done || g_menu || !g_from || !world_wanted()) return false;
    return g_done = true;
}

static void make(World *w, VkFormat f, uint32_t wd, uint32_t ht, uint32_t levels) {
    if (w->image && (w->w != wd || w->h != ht || w->back.format != f)) world_free(w);
    if (w->image) return;
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {wd, ht, 1},
                            .mipLevels = levels, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO, .flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ii, &ai, &w->image, &w->mem, NULL));
    w->w = wd, w->h = ht;
    TexBackend *b = &w->back;
    b->image = w->image, b->mem = w->mem, b->format = f, b->base_type = VK_IMAGE_VIEW_TYPE_2D, b->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    b->width = wd, b->height = ht, b->depth = b->layers = b->samples = 1, b->levels = levels, b->refs = 1;
    b->gpu_owned = b->uploaded = true, b->sx = b->sy = 1;
}
static void to_general(VkCommandBuffer cb, VkImage image, uint32_t levels) {
    VkImageMemoryBarrier m = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &m);
}

void world_copy(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    if (!g_work.image || g_work.back.format != g_format) {
        fr_idle();  // (the old one, of another format)
        make(&g_work, g_format, rt_hagi_most_width(), rt_hagi_most_height(), 1);
        to_general(cb, g_work.image, 1);
    }
    const VkImageCopy r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                           .extent = {w < g_work.w ? w : g_work.w, h < g_work.h ? h : g_work.h, 1}};
    fr_barrier(cb);
    fr_copy_image(cb, g_from, g_work.image, 1, &r);
    fr_barrier(cb);
}

bool world_take(void) {
    bool is = g_done && !g_menu && !movie_on_screen();
    g_done = g_menu = false;
    return is;
}

void world_keep(VkCommandBuffer cb, World *to, uint32_t iw, uint32_t ih, uint32_t w, uint32_t h) {
    uint32_t levels = 1;
    while (levels < 7 && (w >> levels) && (h >> levels)) levels++;
    make(to, g_format, iw, ih, levels);
    to_general(cb, to->image, levels);
    const VkImageCopy r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {w, h, 1}};
    vkCmdCopyImage(cb, g_work.image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    const VkMemoryBarrier m = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    for (uint32_t l = 1; l < levels; l++) {
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
        const VkImageBlit q = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1},
                               .srcOffsets = {{0, 0, 0}, {(int32_t)(w >> (l - 1)), (int32_t)(h >> (l - 1)), 1}},
                               .dstOffsets = {{0, 0, 0}, {(int32_t)(w >> l), (int32_t)(h >> l), 1}}};
        vkCmdBlitImage(cb, to->image, VK_IMAGE_LAYOUT_GENERAL, to->image, VK_IMAGE_LAYOUT_GENERAL, 1, &q, VK_FILTER_LINEAR);
    }
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}

void world_free(World *w) {
    if (!w->image) return;
    vk_views_forget(&w->back);
    vk_defer_image(w->image, w->mem);
    memset(w, 0, sizeof *w);
}

RT_ON_RESET(world_reset) {
    memset(g_view, 0, sizeof g_view), memset(g_fb, 0, sizeof g_fb);
    g_nview = g_nfb = 0, g_from = VK_NULL_HANDLE, g_done = g_menu = false;
}
