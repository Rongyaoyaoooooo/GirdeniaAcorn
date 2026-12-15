// Texture packs for Pikmin 1 and 2 (Mods tab), in Dolphin's format: the games still draw the GameCube's textures, byte
// for byte, so the packs made for the GameCube and Wii games name them the same way.
//
// Hagi names a texture by its contents too (a hash of its own, for Nintendo's sharper pictures in data/texture_replace);
// where it works that out for a texture it hasn't seen (tools/patches.py), Dolphin's name is made from the same bytes:
//   tex1_<width>x<height>[_m]_<XXH64 of the first level>[_<XXH64 of the palette's used part>]_<GX format>.png / .dds
// ("$" for a hash: any; _mip<n>: that mipmap as a file of its own; _arb: ignored.) The files are found by those names in
// any folders under mods/. Where a texture is bound, its picture is swapped for the pack's once that is loaded - in the
// background, when first asked for, or all of them ahead of time ("Load texture packs ahead"). Until then the game's
// own shows. A pack's picture is drawn even where Nintendo has a sharper one.
// Dump textures writes each one the game shows to dump/<game>/ under its name, as Dolphin would.
#include "gvk_pack.h"
#include "gvk_prompts.h"

#include <SDL3/SDL.h>
#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../third_party/zstd/common/xxhash.h"
#include "../glyphs.h"
#include "../hle.h"
#include "../nvn/vulkan/texmods.h"
#include "../settings.h"
#include "../title.h"

bool movie_on_screen(void);  // movie.c

// ---- a texture as the games set it up (the part of Hagi's record of one that its contents depend on)
typedef struct {
    uint32_t w, h, fmt, tmem_even, pad[2], tmem_odd, pad2[2], tlut, tlut_fmt, addr;
    uint8_t in_tmem, pad3[31];
    float max_lod;
} GxTex;
_Static_assert(offsetof(GxTex, tmem_odd) == 0x18 && offsetof(GxTex, tlut) == 0x24 && offsetof(GxTex, addr) == 0x2c &&
               offsetof(GxTex, max_lod) == 0x50, "Hagi's texture record");

enum { GX_I4, GX_I8, GX_IA4, GX_IA8, GX_RGB565, GX_RGB5A3, GX_RGBA8, GX_C4 = 8, GX_C8, GX_C14, GX_CMPR = 14 };
static bool shape_of(uint32_t fmt, uint32_t *bw, uint32_t *bh, uint32_t *bits) {  // (a block of it, and bits a pixel)
    switch (fmt) {
    case GX_I4: case GX_C4: case GX_CMPR: return *bw = 8, *bh = 8, *bits = 4, true;
    case GX_I8: case GX_IA4: case GX_C8: return *bw = 8, *bh = 4, *bits = 8, true;
    case GX_IA8: case GX_RGB565: case GX_RGB5A3: case GX_C14: return *bw = 4, *bh = 4, *bits = 16, true;
    case GX_RGBA8: return *bw = 4, *bh = 4, *bits = 32, true;
    }
    return false;
}

// ---- its name
typedef struct { uint64_t tex, tlut; uint32_t w, h, fmt; bool has_tlut; } Name;
#define ANY 0x24ull  // ("$")
static uint64_t mix(uint64_t tex, uint64_t tlut, uint32_t w, uint32_t h, uint32_t fmt) {
    uint64_t k = tex * 0x9E3779B97F4A7C15ull ^ (tlut + 0x632BE59BD9B4E019ull) * 0xC2B2AE3D27D4EB4Full;
    k = (k ^ ((uint64_t)w << 32 | h << 8 | fmt)) * 0xFF51AFD7ED558CCDull;
    k ^= k >> 32;
    return k ? k : 1;
}
static void palette_used(const uint8_t *p, size_t n, uint32_t fmt, uint32_t *lo, uint32_t *hi) {
    uint32_t a = 0xffff, b = 0;
    for (size_t i = 0; i < n; i += fmt == GX_C14 ? 2 : 1) {
        uint32_t v[2] = {p[i], p[i]};
        if (fmt == GX_C4) v[0] = p[i] & 15, v[1] = p[i] >> 4;
        if (fmt == GX_C14) v[0] = v[1] = (p[i] << 8 | p[i + 1]) & 0x3fff;
        for (int k = 0; k < 2; k++) { if (v[k] < a) a = v[k]; if (v[k] > b) b = v[k]; }
    }
    *lo = a, *hi = b;
}
static size_t level_bytes(const GxTex *t) {
    uint32_t bw, bh, bits;
    if (!shape_of(t->fmt, &bw, &bh, &bits) || !t->w || !t->h || t->w > 1024 || t->h > 1024) return 0;
    return (size_t)((t->w + bw - 1) / bw * bw) * ((t->h + bh - 1) / bh * bh) * bits / 8;
}
static bool name_of(const GxTex *t, const uint8_t *p, const uint8_t *tlut, Name *n) {
    size_t size = level_bytes(t);
    if (!size || !p) return false;
    *n = (Name){.tex = XXH64(p, size, 0), .w = t->w, .h = t->h, .fmt = t->fmt};
    if (t->fmt >= GX_C4 && t->fmt <= GX_C14) {
        uint32_t lo, hi;
        palette_used(p, size, t->fmt, &lo, &hi);
        n->has_tlut = true, n->tlut = XXH64(tlut + 2 * lo, 2 * (size_t)(hi + 1 - lo), 0);
    }
    return true;
}
static void name_text(const Name *n, bool mips, char *out, size_t cap) {
    char tl[24] = "";
    if (n->has_tlut) snprintf(tl, sizeof tl, "_%016llx", (unsigned long long)n->tlut);
    snprintf(out, cap, "tex1_%ux%u%s_%016llx%s_%u", n->w, n->h, mips ? "_m" : "", (unsigned long long)n->tex, tl, n->fmt);
}

// ---- the pack's files
enum { P_IDLE, P_ASKED, P_READY, P_FAILED };
typedef struct Pic {
    struct Pic *next;  // (the loaders' list)
    uint64_t key;
    char *path;
    _Atomic int state;
    VkImage image;
    VmaAllocation mem;
    VkImageView view;
    bool over;  // in place of one of Nintendo's
    int prompt;       // path NULL: a button prompt drawn here (gvk_prompts.c), as spec says
    GaSpec spec;
} Pic;
static Pic **g_pics;  // by key: open addressing
static size_t g_cap, g_n;
static bool g_any, g_use, g_dump, g_on;  // ("$" names among them; the pack is on; Dump textures; either of the two)

static Pic *pic_find(uint64_t key) {
    if (!g_cap) return NULL;
    for (size_t s = key & (g_cap - 1); g_pics[s]; s = (s + 1) & (g_cap - 1)) if (g_pics[s]->key == key) return g_pics[s];
    return NULL;
}
static void pic_put(Pic *p) {
    if ((g_n + 1) * 2 > g_cap) {
        size_t cap = g_cap ? g_cap * 2 : 1024;
        Pic **t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < g_cap; i++) {
            if (!g_pics[i]) continue;
            size_t s = g_pics[i]->key & (cap - 1);
            while (t[s]) s = (s + 1) & (cap - 1);
            t[s] = g_pics[i];
        }
        free(g_pics);
        g_pics = t, g_cap = cap;
    }
    size_t s = p->key & (g_cap - 1);
    while (g_pics[s]) s = (s + 1) & (g_cap - 1);
    g_pics[s] = p, g_n++;
}

static bool hash_part(const char *s, uint64_t *v) {
    if (!strcmp(s, "$")) return *v = ANY, true;
    char *e;
    if (strlen(s) != 16) return false;
    *v = strtoull(s, &e, 16);
    return !*e;
}
static void take_file(const char *dir, const char *file) {
    char name[160], *part[10];
    const char *dot = strrchr(file, '.');
    if (strncmp(file, "tex1_", 5) || !dot || dot - file >= (long)sizeof name || (strcasecmp(dot, ".png") && strcasecmp(dot, ".dds"))) return;
    snprintf(name, sizeof name, "%.*s", (int)(dot - file), file);
    int n = 0;
    for (char *s = name; s && n < 10;) {
        part[n++] = s;
        if ((s = strchr(s, '_'))) *s++ = 0;
    }
    unsigned w, h;
    if (n < 4 || sscanf(part[1], "%ux%u", &w, &h) != 2) return;
    int i = 2;
    if (!strcmp(part[i], "m")) i++;
    while (n > i && (!strcmp(part[n - 1], "arb") || !strncmp(part[n - 1], "mip", 3))) {
        if (part[n - 1][0] == 'm') return;  // (found again with its first level: load_levels)
        n--;
    }
    uint64_t tex, tlut = 0;
    if ((n - i != 2 && n - i != 3) || !hash_part(part[i], &tex) || (n - i == 3 && !hash_part(part[i + 1], &tlut))) return;
    if (tex == ANY || tlut == ANY) g_any = true;
    uint64_t key = mix(tex, tlut, w, h, (uint32_t)atoi(part[n - 1]));
    if (pic_find(key)) return;  // (two files for one texture: the first found)
    Pic *p = calloc(1, sizeof *p);
    size_t l = strlen(dir) + strlen(file) + 2;
    p->key = key, p->path = malloc(l);
    snprintf(p->path, l, "%s/%s", dir, file);
    pic_put(p);
}
static void scan(const char *dir, int depth) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        if (!strncmp(e->d_name, "tex1_", 5)) { take_file(dir, e->d_name); continue; }
        char path[1024];
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (depth < 10 && !strchr(e->d_name, '.') ? stat(path, &st) == 0 && S_ISDIR(st.st_mode) : false) scan(path, depth + 1);
    }
    closedir(d);
}

static pthread_mutex_t g_scan = PTHREAD_MUTEX_INITIALIZER;
static bool g_scanned;
static void look(bool again) {
    pthread_mutex_lock(&g_scan);
    if (!g_scanned || again) g_scanned = true, scan("mods", 0);
    pthread_mutex_unlock(&g_scan);
}
int pack_count(void) { look(false); return (int)g_n; }  // (the Mods tab, also before a game has started)

// ---- loading: a few threads, each with its own command buffer
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static Pic *g_first, *g_ahead, *g_ahead_end;  // (what's on the screen comes first, the latest at the front; then the rest)
static int g_threads;
static _Atomic uint64_t g_loaded, g_bytes, g_over;
static _Atomic bool g_full;

static bool load_levels(ModImage *m, const char *path) {
    if (!texmods_load_file(m, path)) return false;
    if (m->kind != MOD_RGBA8 || strcasecmp(strrchr(path, '.'), ".png")) return true;
    for (uint32_t l = 1; l < m->levels; l++) {  // (mipmaps as files of their own)
        char p[1100];
        snprintf(p, sizeof p, "%.*s_mip%u.png", (int)(strrchr(path, '.') - path), path, l);
        struct stat st;
        if (stat(p, &st) != 0) break;
        ModImage s = {0};
        if (!texmods_load_file(&s, p)) break;
        if (s.len[0] == m->len[l] && s.w == (m->w >> l ? m->w >> l : 1)) memcpy(m->data + m->off[l], s.data, s.len[0]);
        free(s.data);
    }
    return true;
}

static bool room_for(uint64_t bytes) {
    VmaBudget b[VK_MAX_MEMORY_HEAPS];
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    vmaGetHeapBudgets(g_vk.vma, b);
    uint64_t left = 0;
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++) {
        uint64_t most = b[i].budget / 100 * 85;
        if ((mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && most > b[i].usage && most - b[i].usage > left) left = most - b[i].usage;
    }
    if (left > bytes) return true;
    if (!atomic_exchange(&g_full, true))
        LOG("[mods] texture pack: the graphics card's memory is nearly full, so the rest stay the game's own (%llu loaded, %llu MB)\n",
            (unsigned long long)g_loaded, (unsigned long long)(g_bytes >> 20));
    return false;
}

static bool upload(Pic *p, const ModImage *m, VkCommandPool pool, VkCommandBuffer cb, VkFence fence) {
    static const VkFormat f[] = {[MOD_RGBA8] = VK_FORMAT_R8G8B8A8_UNORM, [MOD_BC1] = VK_FORMAT_BC1_RGBA_UNORM_BLOCK, [MOD_BC2] = VK_FORMAT_BC2_UNORM_BLOCK,
                                 [MOD_BC3] = VK_FORMAT_BC3_UNORM_BLOCK, [MOD_BC4] = VK_FORMAT_BC4_UNORM_BLOCK, [MOD_BC5] = VK_FORMAT_BC5_UNORM_BLOCK,
                                 [MOD_BC7] = VK_FORMAT_BC7_UNORM_BLOCK};
    VkFormat format = f[m->kind];
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, format, &fp);
    uint32_t most = g_vk.props.limits.maxImageDimension2D;
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) || m->w > most || m->h > most) {
        LOG("[mods] %s: this graphics card can't show it (%ux%u, format %d)\n", p->path ? p->path : "a button prompt", m->w, m->h, format);
        return false;
    }
    uint64_t total = m->off[m->levels - 1] + m->len[m->levels - 1];
    if (!room_for(total)) return false;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = total, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo ba = {.usage = VMA_MEMORY_USAGE_AUTO, .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VkBuffer buf;
    VmaAllocation bm;
    VmaAllocationInfo info;
    if (vmaCreateBuffer(g_vk.vma, &bi, &ba, &buf, &bm, &info) != VK_SUCCESS) return false;
    memcpy(info.pMappedData, m->data, total);
    vmaFlushAllocation(g_vk.vma, bm, 0, VK_WHOLE_SIZE);
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {m->w, m->h, 1},
                            .mipLevels = m->levels, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ia = {.usage = VMA_MEMORY_USAGE_AUTO};
    if (vmaCreateImage(g_vk.vma, &ii, &ia, &p->image, &p->mem, NULL) != VK_SUCCESS) { vmaDestroyBuffer(g_vk.vma, buf, bm); return false; }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = p->image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, m->levels, 0, 1}};
    bool ok = vkCreateImageView(g_vk.dev, &vi, NULL, &p->view) == VK_SUCCESS;

    vkResetCommandPool(g_vk.dev, pool, 0);
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &begin);
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = p->image, .subresourceRange = vi.subresourceRange};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy r[16];
    for (uint32_t l = 0; l < m->levels; l++)
        r[l] = (VkBufferImageCopy){.bufferOffset = m->off[l], .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1},
                                   .imageExtent = {m->w >> l ? m->w >> l : 1, m->h >> l ? m->h >> l : 1, 1}};
    vkCmdCopyBufferToImage(cb, buf, p->image, VK_IMAGE_LAYOUT_GENERAL, m->levels, r);  // (all its descriptors say GENERAL: gvk.c)
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT, b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    vkEndCommandBuffer(cb);
    const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    vkResetFences(g_vk.dev, 1, &fence);
    vk_queue_lock();
    ok = vkQueueSubmit(g_vk.queue, 1, &si, fence) == VK_SUCCESS && ok;
    vk_queue_unlock();
    if (ok) ok = vkWaitForFences(g_vk.dev, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS;
    vmaDestroyBuffer(g_vk.vma, buf, bm);
    if (p->path) g_loaded++, g_bytes += total;
    return ok;
}

static void *loader(void *arg) {
    (void)arg;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = g_vk.qfam};
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &pool));
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1};
    VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ai, &cb));
    VK_CHECK(vkCreateFence(g_vk.dev, &fi, NULL, &fence));
    for (;;) {
        pthread_mutex_lock(&g_lock);
        while (!g_first && !g_ahead) pthread_cond_wait(&g_cond, &g_lock);
        Pic *p = g_first;
        if (p) g_first = p->next;
        else if (!(g_ahead = (p = g_ahead)->next)) g_ahead_end = NULL;
        pthread_mutex_unlock(&g_lock);
        ModImage m = {0};
        bool ok = p->path ? !g_full && load_levels(&m, p->path) : prompt_draw(p->prompt, &p->spec, &m);
        ok = ok && upload(p, &m, pool, cb, fence);
        free(m.data);
        atomic_store(&p->state, ok ? P_READY : P_FAILED);
        if (!ok && !g_full) LOG("[mods] %s: not loaded\n", p->path ? p->path : "a button prompt");
        pthread_mutex_lock(&g_lock);
        static uint64_t said;
        static int times;
        if (!g_first && !g_ahead && g_loaded >= said + (said < 100 ? 25 : said / 2) && times++ < 20)
            said = g_loaded, LOG("[mods] texture pack: %llu textures loaded, %llu MB; %llu so far drawn in place of sharper ones the game comes with\n",
                                 (unsigned long long)said, (unsigned long long)(g_bytes >> 20), (unsigned long long)g_over);
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}
static void ask(Pic *p, bool ahead) {
    int want = P_IDLE;
    if (!atomic_compare_exchange_strong(&p->state, &want, P_ASKED)) return;
    pthread_mutex_lock(&g_lock);
    p->next = NULL;
    if (!ahead) p->next = g_first, g_first = p;
    else if (g_ahead_end) g_ahead_end->next = p, g_ahead_end = p;
    else g_ahead = g_ahead_end = p;
    int most = SDL_GetNumLogicalCPUCores() / 4;
    if (most < 2) most = 2;
    if (most > 6) most = 6;
    if (g_threads < most) {
        pthread_t t;
        if (pthread_create(&t, NULL, loader, NULL) == 0) pthread_detach(t), g_threads++;
    }
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

static Pic *pic_for(const Name *n) {
    Pic *p = pic_find(mix(n->tex, n->tlut, n->w, n->h, n->fmt));
    if (p || !g_any) return p;
    if (n->has_tlut && (p = pic_find(mix(n->tex, ANY, n->w, n->h, n->fmt)))) return p;
    return pic_find(mix(ANY, n->tlut, n->w, n->h, n->fmt));
}

// ---- Dump textures: decoded and written on a thread of its own
typedef struct Dump { struct Dump *next; GxTex t; Name n; uint8_t *data; uint16_t tlut[16384]; } Dump;
static Dump *g_dumps;
static pthread_cond_t g_dump_cond = PTHREAD_COND_INITIALIZER;

static uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; }
static uint32_t from565(uint32_t v) {
    uint32_t r = v >> 11, g = v >> 5 & 63, b = v & 31;
    return rgba(r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2, 255);
}
static uint32_t from5a3(uint32_t v) {
    if (v & 0x8000) { uint32_t r = v >> 10 & 31, g = v >> 5 & 31, b = v & 31; return rgba(r << 3 | r >> 2, g << 3 | g >> 2, b << 3 | b >> 2, 255); }
    uint32_t a = v >> 12 & 7;
    return rgba((v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17, a << 5 | a << 2 | a >> 1);
}
static uint32_t from_ia(uint32_t v) { return rgba(v & 255, v & 255, v & 255, v >> 8); }
static uint32_t pixel16(uint32_t v, uint32_t fmt) { return fmt == 0 ? from_ia(v) : fmt == 1 ? from565(v) : from5a3(v); }  // (a palette's formats)
static void cmpr_block(const uint8_t *p, uint32_t *out, uint32_t stride, uint32_t w, uint32_t h) {  // (4x4, of the w x h there's room for)
    uint32_t a = p[0] << 8 | p[1], b = p[2] << 8 | p[3], c[4] = {from565(a), from565(b)};
    for (int k = 2; k < 4; k++) {
        uint32_t v = 0;
        for (int s = 0; s < 24; s += 8) {
            uint32_t x = c[0] >> s & 255, y = c[1] >> s & 255;
            v |= (a > b ? (k == 2 ? (5 * x + 3 * y) >> 3 : (3 * x + 5 * y) >> 3) : (x + y) / 2) << s;
        }
        c[k] = v | (a > b || k == 2 ? 0xFF000000u : 0);
    }
    for (uint32_t y = 0; y < 4 && y < h; y++) for (uint32_t x = 0; x < 4 && x < w; x++) out[y * stride + x] = c[p[4 + y] >> (6 - 2 * x) & 3];
}
static uint32_t *decode(const Dump *d) {
    const GxTex *t = &d->t;
    uint32_t bw, bh, bits, *out = calloc((size_t)t->w * t->h, 4);
    shape_of(t->fmt, &bw, &bh, &bits);
    const uint8_t *p = d->data;
    for (uint32_t by = 0; by < t->h; by += bh)
        for (uint32_t bx = 0; bx < t->w; bx += bw, p += bw * bh * bits / 8) {
            if (t->fmt == GX_CMPR) {
                for (uint32_t k = 0; k < 4; k++) {
                    uint32_t x = bx + (k & 1) * 4, y = by + (k >> 1) * 4;
                    if (x < t->w && y < t->h) cmpr_block(p + 8 * k, out + (size_t)y * t->w + x, t->w, t->w - x, t->h - y);
                }
                continue;
            }
            for (uint32_t y = 0; y < bh && by + y < t->h; y++)
                for (uint32_t x = 0; x < bw && bx + x < t->w; x++) {
                    uint32_t i = y * bw + x, v = 0, v16 = bits == 16 ? (uint32_t)(p[2 * i] << 8 | p[2 * i + 1]) : 0;
                    uint32_t n4 = bits == 4 ? p[i / 2] >> (i & 1 ? 0 : 4) & 15 : 0;
                    switch (t->fmt) {
                    case GX_I4: v = rgba(n4 * 17, n4 * 17, n4 * 17, n4 * 17); break;
                    case GX_I8: v = rgba(p[i], p[i], p[i], p[i]); break;
                    case GX_IA4: v = rgba((p[i] & 15) * 17, (p[i] & 15) * 17, (p[i] & 15) * 17, (p[i] >> 4) * 17); break;
                    case GX_IA8: v = from_ia(v16); break;
                    case GX_RGB565: v = from565(v16); break;
                    case GX_RGB5A3: v = from5a3(v16); break;
                    case GX_RGBA8: v = rgba(p[2 * i + 1], p[32 + 2 * i], p[32 + 2 * i + 1], p[2 * i]); break;
                    default: {
                        uint16_t e = d->tlut[t->fmt == GX_C4 ? n4 : t->fmt == GX_C8 ? p[i] : v16 & 0x3fff];
                        v = pixel16((uint32_t)((e & 255) << 8 | e >> 8), t->tlut_fmt);
                    }
                    }
                    out[(size_t)(by + y) * t->w + bx + x] = v;
                }
        }
    return out;
}
static void *dumper(void *arg) {
    (void)arg;
    char dir[64];
    snprintf(dir, sizeof dir, "dump/%s", title_now()->key);
    mkdir("dump", 0755), mkdir(dir, 0755);
    for (int n = 0;;) {
        pthread_mutex_lock(&g_lock);
        while (!g_dumps) pthread_cond_wait(&g_dump_cond, &g_lock);
        Dump *d = g_dumps;
        g_dumps = d->next;
        pthread_mutex_unlock(&g_lock);
        char name[128], path[256];
        name_text(&d->n, d->t.max_lod > 0, name, sizeof name);
        snprintf(path, sizeof path, "%s/%s.png", dir, name);
        struct stat st;
        if (stat(path, &st) != 0) {
            uint32_t *px = decode(d);
            SDL_Surface *s = SDL_CreateSurfaceFrom((int)d->t.w, (int)d->t.h, SDL_PIXELFORMAT_ABGR8888, px, (int)d->t.w * 4);
            bool ok = s && SDL_SavePNG(s, path);
            if (!ok && n < 3) LOG("[mods] dump: %s: %s\n", path, SDL_GetError());
            SDL_DestroySurface(s);
            free(px);
            if (ok && !n++) LOG("[mods] dumping the game's textures to %s/\n", dir);
        }
        free(d->data), free(d);
    }
    return NULL;
}
static void dump(const GxTex *t, const uint8_t *p, const uint8_t *tlut, const Name *n) {
    static uint64_t seen[16384];
    uint64_t k = mix(n->tex, n->tlut, n->w, n->h, n->fmt);
    size_t s = k & 16383, tries = 0;
    for (; seen[s] && seen[s] != k && tries < 64; tries++) s = (s + 1) & 16383;
    if (seen[s] == k) return;
    seen[s] = k;
    Dump *d = malloc(sizeof *d);
    size_t size = level_bytes(t);
    d->t = *t, d->n = *n, d->data = malloc(size);
    memcpy(d->data, p, size);
    if (n->has_tlut) memcpy(d->tlut, tlut, t->fmt == GX_C4 ? 32 : t->fmt == GX_C8 ? 512 : 32768);
    pthread_mutex_lock(&g_lock);
    d->next = g_dumps, g_dumps = d;
    static bool started;
    pthread_t th;
    if (!started && pthread_create(&th, NULL, dumper, NULL) == 0) pthread_detach(th), started = true;
    pthread_cond_signal(&g_dump_cond);
    pthread_mutex_unlock(&g_lock);
}

// ---- the game's textures: Hagi's hash of one -> its file, then the view it's drawn through -> its file
// The pictures of one prompt so far, one for each thing it was (a few hundred KB each; they stay)
typedef struct Prompts { struct Prompts *next; int prompt; uint32_t gen; Pic *now; Pic *all[24]; int n; } Prompts;
static Pic *prompt_pic(Prompts *q) {  // what it is now; NULL: the game's own
    uint32_t gen = glyph_generation();
    if (q->gen == gen) return q->now;
    q->gen = gen, q->now = NULL;
    GaSpec s;
    if (!prompt_spec(q->prompt, &s)) return NULL;
    for (int i = 0; i < q->n; i++) if (!memcmp(&q->all[i]->spec, &s, sizeof s)) return q->now = q->all[i];
    if (q->n == 24) return NULL;
    Pic *p = calloc(1, sizeof *p);
    p->prompt = q->prompt, p->spec = s;
    return q->now = q->all[q->n++] = p;
}

typedef struct { uint64_t key; Pic *pic; Prompts *prompt; } Known;  // (one of the two)
typedef struct { Known *t; size_t cap, n; } Table;
static Table g_hash, g_view;  // (only textures a pack has; the games' Vulkan thread's)
static void put(Table *t, uint64_t key, Pic *pic, Prompts *prompt) {
    if ((t->n + 1) * 2 > t->cap) {
        Table big = {calloc(t->cap ? t->cap * 2 : 1024, sizeof(Known)), t->cap ? t->cap * 2 : 1024, 0};
        for (size_t i = 0; i < t->cap; i++) if (t->t[i].pic || t->t[i].prompt) put(&big, t->t[i].key, t->t[i].pic, t->t[i].prompt);
        free(t->t);
        *t = big;
    }
    size_t s = key * 0x9E3779B97F4A7C15ull >> 20 & (t->cap - 1);
    while (t->t[s].key && t->t[s].key != key) s = (s + 1) & (t->cap - 1);
    if (!t->t[s].key) t->n++;
    t->t[s] = (Known){key, pic, prompt};  // (neither: a view that's gone; its place stays taken until the table grows)
}
static const Known *get(const Table *t, uint64_t key) {
    if (!t->n) return NULL;
    for (size_t s = key * 0x9E3779B97F4A7C15ull >> 20 & (t->cap - 1); t->t[s].key; s = (s + 1) & (t->cap - 1)) if (t->t[s].key == key) return t->t[s].pic || t->t[s].prompt ? &t->t[s] : NULL;
    return NULL;
}
static pthread_mutex_t g_view_lock = PTHREAD_MUTEX_INITIALIZER;
void pack_view_gone(VkImageView v) {
    if (!g_on) return;
    pthread_mutex_lock(&g_view_lock);
    if (get(&g_view, (uint64_t)v)) put(&g_view, (uint64_t)v, NULL, NULL);
    pthread_mutex_unlock(&g_view_lock);
}
static Table g_ours;  // (the packs' views)
bool pack_view(VkImageView v) { return g_ours.n && get(&g_ours, (uint64_t)v); }

static void start(void) {  // (at a game's first texture)
    g_dump = g_settings.dump_textures;
    if (g_settings.texture_mods) {
        uint64_t t0 = SDL_GetTicksNS();
        look(true);
        if (g_n) LOG("[mods] texture pack: %zu textures in mods/ (found in %.0f ms)%s\n", g_n, (SDL_GetTicksNS() - t0) / 1e6,
                     g_settings.texture_prefetch ? ", loading them all ahead" : "");
        if (g_settings.texture_prefetch) for (size_t i = 0; i < g_cap; i++) if (g_pics[i]) ask(g_pics[i], true);
    }
    g_use = g_settings.texture_mods && g_n;
    g_on = true;  // (the button prompts, if nothing else)
    prompts_dump();
}

// The hooks (tools/patches.py), in the function that finds the texture for one of the eight slots of a draw:
static bool g_started;
static __thread const uint8_t *t_data;  // where the contents of the one being hashed are
static __thread uint64_t t_hash;        // what's being bound, when it's new
void rt_pack_data(Cpu *c) { t_data = (const uint8_t *)c->x[0]; }   // its address in memory, worked out for hashing it
void rt_pack_hashed(Cpu *c) {  // Hagi's hash of it: x0. x22: its record
    if (!g_started) g_started = true, start();
    const uint8_t *data = t_data;
    t_data = NULL;
    int prompt = prompt_find(c->x[0]);
    if (prompt >= 0 && !get(&g_hash, c->x[0])) {
        static Prompts *all;
        Prompts *q = all;
        while (q && q->prompt != prompt) q = q->next;
        if (!q) q = calloc(1, sizeof *q), q->prompt = prompt, q->next = all, all = q;
        put(&g_hash, c->x[0], NULL, q);
    }
    if ((!g_use && !g_dump) || movie_on_screen()) return;  // (a movie's pictures: new ones all the time)
    const GxTex *t = (const GxTex *)c->x[22];
    const uint8_t *tmem = *(const uint8_t *const *)(*(const uint64_t *)(c->x[20] + 0x10));  // (the first argument: the texture memory)
    if (t->in_tmem) data = t->fmt == GX_RGBA8 ? NULL : tmem + t->tmem_even;
    Name n;
    if (!name_of(t, data, tmem + t->tlut, &n)) return;
    if (g_dump) dump(t, data, tmem + t->tlut, &n);
    Pic *p = g_use ? pic_for(&n) : NULL;
    if (p) put(&g_hash, c->x[0], p, NULL);
}
void rt_pack_new(Cpu *c) { t_hash = *(const uint64_t *)c->sp; }  // its hash, worked out now or before, for a texture about to be made
void rt_pack_bound(Cpu *c) {  // x25: the slot { what kind it is, .., 0x18: its view, .. }
    uint64_t hash = t_hash;
    t_hash = 0;
    if (!g_hash.n) return;
    const uint32_t kind = *(const uint32_t *)c->x[25];
    uint64_t *view = (uint64_t *)(c->x[25] + 0x18);
    if (kind != 1 && kind != 2) return;  // (nothing, or a picture the game drew itself)
    // The eight slots' own views, where they have one of ours: to look it up by, and to go back to
    static struct { uint64_t slot, own, ours; } held[16];
    int at = (int)(c->x[25] / 0x28 & 15);
    uint64_t own = held[at].slot == c->x[25] && held[at].ours == *view ? held[at].own : *view;
    pthread_mutex_lock(&g_view_lock);
    const Known *k = hash ? get(&g_hash, hash) : NULL;
    if (k && own) put(&g_view, own, k->pic, k->prompt);
    else if (own) k = get(&g_view, own);
    Pic *p = !k ? NULL : k->prompt ? prompt_pic(k->prompt) : k->pic;
    pthread_mutex_unlock(&g_view_lock);
    if (!p || (p->state != P_READY && own != *view)) *view = own;  // (the game's, till the new one is there)
    if (!p) return;
    if (kind == 2 && !p->over && p->path) p->over = true, g_over++;
    if (p->state == P_IDLE) ask(p, false);
    if (p->state != P_READY) return;
    if (!get(&g_ours, (uint64_t)p->view)) put(&g_ours, (uint64_t)p->view, p, NULL);
    held[at].slot = c->x[25], held[at].own = own, held[at].ours = (uint64_t)p->view;
    *view = (uint64_t)p->view;
}

RT_ON_RESET(pack_reset) {  // (what's loaded stays: names are by contents)
    free(g_hash.t), free(g_view.t);
    g_hash = g_view = (Table){0};
    g_started = false, t_hash = 0, t_data = NULL;
}
