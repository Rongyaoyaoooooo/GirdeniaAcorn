// Pictures wider than 16:9 (21:9, 32:9) in Pikmin 1 and 2, which draw with Vulkan themselves (runtime/hle/gvk.c).
//
// The games go on drawing a 16:9 frame buffer; the presenter spreads it over the whole window (output_scale.c), so each
// pixel comes out `shape` times as wide. Here every projection is squeezed by as much: the world then shows `shape` times
// as much to the sides in its right proportions, and the 2D (the HUD, menus, text), which has a projection of its own,
// keeps its shape in the middle 16:9. Points the games project themselves (the life gauges over heads) land right too:
// both projections are squeezed alike. What isn't squeezed is the 2D that covers the picture from side to side: fades,
// backgrounds, the frame buffer drawn back over itself.
//
// Flipper (the games' GameCube graphics, Nintendo's Hagi) sends each draw its projection as push constants: 4 x 4 floats
// by rows at 48, vertex stage. Its positions are three floats (or three shorts) in a vertex buffer of their own, its
// position matrix the first three rows of set 3, binding 0. Both are in memory the game has mapped, so where a 2D draw
// lands can be worked out as it's recorded.
// The games' culling follows the shape in tools/patches.py (rt_wide_*), the HUD's side pieces in runtime/hle/wide_hud.c.
#include "gvk_wide.h"
#include "gvk_frames.h"
#include "gvk_world.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"

double output_scale_shape(void);
uint32_t rt_hagi_width(void), rt_hagi_height(void);
bool movie_on_screen(void);  // movie.c
_Atomic bool g_wide_trace;
static bool g_menu;  // a 2D background has been drawn over the whole picture in this frame
void hud_frame(void);  // wide_hud.c
void wide_frame(void) { g_menu = false; hud_frame(); }

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

// A table from Vulkan handles to what's known of each (open addressing; a handle used again overwrites its entry)
typedef struct { uint64_t key, a, b; } Ent;
typedef struct { Ent *e; uint32_t size, used; } Map;
static Map g_mems, g_bufs, g_pipes, g_sets;  // base | memory, offset | position's format and stride, has indices | g_set's index
// Set 3, binding 0: the GameCube's matrix memory (64 rows of four floats) in four pieces of 16 rows
typedef struct { uint64_t buf[4], off[4], image; VkDescriptorSetLayout layout; } SetInfo;  // (image: a texture set's first)
static SetInfo *g_set;
static uint32_t g_nset, g_cap_set;

static Ent *map_at(Map *m, uint64_t key, bool make) {
    if (make && m->used * 2 >= m->size) {
        Map old = *m;
        m->size = old.size ? old.size * 2 : 1024, m->used = 0;
        m->e = calloc(m->size, sizeof *m->e);
        for (uint32_t i = 0; i < old.size; i++) if (old.e[i].key) *map_at(m, old.e[i].key, true) = old.e[i];
        free(old.e);
    }
    if (!m->size || !key) return NULL;
    for (uint32_t i = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 32) & (m->size - 1);; i = (i + 1) & (m->size - 1)) {
        if (m->e[i].key == key) return &m->e[i];
        if (m->e[i].key) continue;
        if (!make) return NULL;
        m->used++;
        m->e[i] = (Ent){key, 0, 0};
        return &m->e[i];
    }
}
static void put(Map *m, uint64_t key, uint64_t a, uint64_t b) {
    pthread_mutex_lock(&g_lock);
    Ent *e = map_at(m, key, true);
    if (e) e->a = a, e->b = b;
    pthread_mutex_unlock(&g_lock);
}

void wide_mapped(uint64_t mem, void *base) { put(&g_mems, mem, (uint64_t)(uintptr_t)base, 0); }
void wide_buffer(uint64_t buf, uint64_t mem, uint64_t off) { put(&g_bufs, buf, mem, off); }
void wide_buffer_gone(uint64_t buf) { put(&g_bufs, buf, 0, 0); }

void wide_pipelines(uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkPipeline *made) {
    for (uint32_t i = 0; i < n; i++) {
        const VkPipelineVertexInputStateCreateInfo *v = ci[i].pVertexInputState;
        uint32_t format = 0, stride = 0, offset = 0, binding = 0;
        bool indices = false;  // (a matrix of its own for each vertex: models)
        for (uint32_t k = 0; k < v->vertexAttributeDescriptionCount; k++) {
            const VkVertexInputAttributeDescription *a = &v->pVertexAttributeDescriptions[k];
            if (a->location == 0) format = a->format, offset = a->offset, binding = a->binding;
            if (a->format == VK_FORMAT_R32G32B32_UINT) indices = true;
        }
        for (uint32_t k = 0; k < v->vertexBindingDescriptionCount; k++)
            if (v->pVertexBindingDescriptions[k].binding == binding) stride = v->pVertexBindingDescriptions[k].stride;
        if (made[i] && binding == 0 && offset == 0) put(&g_pipes, (uint64_t)made[i], (uint64_t)format << 32 | stride, indices);
    }
}

// (under g_lock)
static SetInfo *set_at(uint64_t set, bool make) {
    Ent *e = map_at(&g_sets, set, make);
    if (!e) return NULL;
    if (!e->b) {  // (a new one)
        if (g_nset == g_cap_set) g_cap_set = g_cap_set ? g_cap_set * 2 : 4096, g_set = realloc(g_set, g_cap_set * sizeof *g_set);
        e->a = g_nset, e->b = 1;
        memset(&g_set[g_nset++], 0, sizeof *g_set);
    }
    return &g_set[e->a];
}
void wide_sets_made(uint32_t n, const VkDescriptorSet *sets, const VkDescriptorSetLayout *layouts) {
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < n; i++) {
        SetInfo *s = set_at((uint64_t)sets[i], true);
        memset(s, 0, sizeof *s);
        s->layout = layouts[i];
    }
    pthread_mutex_unlock(&g_lock);
}
void wide_sets(uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *k) {
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < nw; i++) {
        if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && !w[i].dstBinding && !w[i].dstArrayElement && w[i].descriptorCount)
            set_at((uint64_t)w[i].dstSet, true)->image = (uint64_t)w[i].pImageInfo[0].imageView;
        if (w[i].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || w[i].dstBinding) continue;
        SetInfo *s = set_at((uint64_t)w[i].dstSet, true);
        for (uint32_t j = 0; j < w[i].descriptorCount && w[i].dstArrayElement + j < 4; j++)
            s->buf[w[i].dstArrayElement + j] = (uint64_t)w[i].pBufferInfo[j].buffer, s->off[w[i].dstArrayElement + j] = w[i].pBufferInfo[j].offset;
    }
    for (uint32_t i = 0; i < nc; i++) {
        if (k[i].srcBinding || k[i].dstBinding) continue;
        const SetInfo *f = set_at((uint64_t)k[i].srcSet, false);
        if (!f) continue;
        const SetInfo from = *f;
        SetInfo *s = set_at((uint64_t)k[i].dstSet, true);
        if (!k[i].srcArrayElement && !k[i].dstArrayElement) s->image = from.image;
        for (uint32_t j = 0; j < k[i].descriptorCount && k[i].srcArrayElement + j < 4 && k[i].dstArrayElement + j < 4; j++)
            s->buf[k[i].dstArrayElement + j] = from.buf[k[i].srcArrayElement + j], s->off[k[i].dstArrayElement + j] = from.off[k[i].srcArrayElement + j];
    }
    pthread_mutex_unlock(&g_lock);
}
uint64_t wide_texture(const WideCb *w) {
    uint64_t v = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 3 && !v; i++) {
        const SetInfo *s = w->others[i] ? set_at(w->others[i], false) : NULL;
        if (s) v = s->image;
    }
    pthread_mutex_unlock(&g_lock);
    return v;
}
void wide_bind_sets(WideCb *w, uint32_t first, uint32_t n, const VkDescriptorSet *sets) {
    for (uint32_t i = 0; i < n && first + i < 3; i++) w->others[first + i] = (uint64_t)sets[i];
    if (first <= 3 && first + n > 3) w->set = (uint64_t)sets[3 - first];
}

// (under g_lock) a buffer's bytes
static const uint8_t *bytes(uint64_t buf, uint64_t off) {
    const Ent *b = map_at(&g_bufs, buf, false), *m = b ? map_at(&g_mems, b->a, false) : NULL;
    return m && m->a ? (const uint8_t *)(uintptr_t)(m->a + b->b + off) : NULL;
}

const uint8_t *wide_bytes(uint64_t buf, uint64_t off) {
    pthread_mutex_lock(&g_lock);
    const uint8_t *p = bytes(buf, off);
    pthread_mutex_unlock(&g_lock);
    return p;
}
bool wide_pipe(uint64_t pipe, uint32_t *format, uint32_t *stride, bool *models) {
    pthread_mutex_lock(&g_lock);
    const Ent *p = map_at(&g_pipes, pipe, false);
    if (p) *format = (uint32_t)(p->a >> 32), *stride = (uint32_t)p->a, *models = p->b != 0;
    pthread_mutex_unlock(&g_lock);
    return p != NULL;
}
bool wide_set(uint64_t set, uint64_t buf[4], uint64_t off[4], VkDescriptorSetLayout *layout) {
    pthread_mutex_lock(&g_lock);
    const SetInfo *s = set_at(set, false);
    if (s) memcpy(buf, s->buf, sizeof s->buf), memcpy(off, s->off, sizeof s->off), *layout = s->layout;
    pthread_mutex_unlock(&g_lock);
    return s != NULL;
}

// Where a draw lands across the picture (-1 .. 1) and down it. False: can't tell (a model, memory of the GPU's own).
static bool bounds(const WideCb *w, bool indexed, uint32_t count, uint32_t first, int32_t voff, float out[4]) {
    if (!count || count > 4096) return false;
    pthread_mutex_lock(&g_lock);
    const Ent *p = map_at(&g_pipes, w->pipe, false);
    const SetInfo *s = set_at(w->set, false);
    const uint32_t format = p ? (uint32_t)(p->a >> 32) : 0, stride = p ? (uint32_t)p->a : 0;
    const bool models = p && p->b;
    const float *mtx = s ? (const float *)bytes(s->buf[0], s->off[0]) : NULL;
    const uint8_t *vtx = bytes(w->vb, w->vb_off), *idx = indexed ? bytes(w->ib, w->ib_off) : NULL;
    pthread_mutex_unlock(&g_lock);
    if (models || !mtx || !vtx || (indexed && !idx)) return false;
    if (format != VK_FORMAT_R32G32B32_SFLOAT && format != VK_FORMAT_R32G32_SFLOAT && format != VK_FORMAT_R16G16B16_SSCALED) return false;
    out[0] = out[2] = INFINITY, out[1] = out[3] = -INFINITY;
    const float *P = w->proj;
    for (uint32_t i = 0; i < count; i++) {
        int64_t v = first + i;
        if (indexed) v = voff + (w->ib_type == VK_INDEX_TYPE_UINT16 ? ((const uint16_t *)idx)[first + i] : ((const uint32_t *)idx)[first + i]);
        const uint8_t *at = vtx + v * stride;
        float x, y, z = 0;
        if (format == VK_FORMAT_R16G16B16_SSCALED) {
            const int16_t *q = (const int16_t *)at;
            x = q[0], y = q[1], z = q[2];
        } else {
            const float *q = (const float *)at;
            x = q[0], y = q[1];
            if (format == VK_FORMAT_R32G32B32_SFLOAT) z = q[2];
        }
        const float e[4] = {mtx[0] * x + mtx[1] * y + mtx[2] * z + mtx[3], mtx[4] * x + mtx[5] * y + mtx[6] * z + mtx[7],
                            mtx[8] * x + mtx[9] * y + mtx[10] * z + mtx[11], 1};
        float cx = 0, cy = 0, cw = 0;
        for (int k = 0; k < 4; k++) cx += P[k] * e[k], cy += P[4 + k] * e[k], cw += P[12 + k] * e[k];
        if (cw <= 1e-6f) return false;
        cx /= cw, cy /= cw;
        out[0] = fminf(out[0], cx), out[1] = fmaxf(out[1], cx), out[2] = fminf(out[2], cy), out[3] = fmaxf(out[3], cy);
    }
    return true;
}

// The 2D's projections: flat ones, and the games' 30 degrees over 640 x 480 (Pikmin 1) or 608 x 448 (Pikmin 2)
static bool flat(const float *p) { return fabsf(p[14]) < 0.5f; }  // (a perspective one has -1 there)
static bool is_2d(const float *p) { return flat(p) || (fabsf(p[5] + 3.73205f) < 0.001f && p[0] > 2.7f && p[0] < 2.85f); }

bool wide_is_2d(const float *p) { return is_2d(p); }

bool wide_push(WideCb *w, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t at, uint32_t size, const void *data) {
    if (at != 48 || size != 64) return false;
    w->layout = layout, w->stages = stages;
    memcpy(w->proj, data, 64);
    w->proj_state = 1;
    return true;
}

// The game's viewport and scissor go to the GPU as they are; a draw that needs others sets them (place), and the next
// that doesn't sets them back
void wide_view(WideCb *w, VkCommandBuffer cb, const VkViewport *v) {
    w->view = *v, w->view_set_own = false;
    fr_viewport(cb, v);
    if (ENV("LARECOMP_WIDE_LOG") && fabsf(v->width) < 0.98f * rt_hagi_width()) {
        static VkViewport seen[32];
        static int n;
        for (int i = 0; i < n; i++) if (!memcmp(&seen[i], v, sizeof *v)) return;
        if (n == 32) return;
        seen[n++] = *v;
        LOG("[wide] viewport %g,%g %g x %g in %u x %u\n", v->x, v->y, v->width, v->height, rt_hagi_width(), rt_hagi_height());
    }
}
void wide_clip(WideCb *w, VkCommandBuffer cb, const VkRect2D *r) {
    w->clip = w->clip_set = *r;
    fr_scissor(cb, r);
}
// A window inside the picture (a model in a menu's frame): a viewport smaller than it both ways, and not in the corner,
// where the games draw what becomes a texture. It goes with the frame around it: squeezed itself, not what's in it.
static bool is_window(const WideCb *w) {
    const VkViewport *v = &w->view;
    return v->width > 0 && v->width < 0.98f * rt_hagi_width() && fabsf(v->height) < 0.98f * rt_hagi_height() && (v->x > 0.5f || v->y > 0.5f);
}
static bool is_texture(const WideCb *w) {
    const VkViewport *v = &w->view;
    return v->width > 0 && v->width < 0.98f * rt_hagi_width() && fabsf(v->height) < 0.98f * rt_hagi_height() && !is_window(w);
}
static void place(WideCb *w, VkCommandBuffer cb, float shape, float f, bool window) {
    const float mid = rt_hagi_width() / 2.0f;
    if (window != w->view_set_own) {
        VkViewport v = w->view;
        if (window) v.x = mid + (v.x - mid) / shape, v.width /= shape;
        fr_viewport(cb, &v);
        w->view_set_own = window;
    }
    VkRect2D r = w->clip;
    if (window || f != 1.0f) {
        float x0 = r.offset.x, x1 = x0 + r.extent.width;
        if (window || x1 - x0 < 0.98f * w->view.width) x0 = mid + (x0 - mid) / shape, x1 = mid + (x1 - mid) / shape;  // (part of the picture)
        // A menu: nothing beside the middle 16:9, where the games keep what isn't to be seen yet
        if (!window && g_menu && is_2d(w->proj) && !flat(w->proj)) x0 = fmaxf(x0, mid - mid / shape), x1 = fminf(x1, mid + mid / shape);
        x0 = fmaxf(roundf(x0), 0), x1 = fmaxf(roundf(x1), x0);
        r.offset.x = (int32_t)x0, r.extent.width = (uint32_t)(x1 - x0);
    }
    if (!memcmp(&r, &w->clip_set, sizeof r)) return;
    fr_scissor(cb, &r);
    w->clip_set = r;
}

void wide_draw(WideCb *w, VkCommandBuffer cb, bool indexed, uint32_t count, uint32_t first, int32_t voff) {
    if (!w->proj_state) return;
    const float shape = (float)output_scale_shape();
    float f = 1.0f;
    bool window = false;
    if (shape > 1.001f || g_wide_trace || world_wanted()) {
        float b[4];
        f = 1.0f / shape;
        bool known = is_2d(w->proj) && bounds(w, indexed, count, first, voff, b);
        if (known && b[0] < -0.985f && b[1] > 0.985f) {
            // Across the picture. All of it: a fade, a menu's background. A band of it: a movie's bars when it's flat; in
            // perspective part of a menu's background where there is one (Pikmin 2's file select), else a piece of
            // something in the middle (its message box's shade)
            bool all = b[2] < -0.985f && b[3] > 0.985f;
            if (all && !flat(w->proj)) g_menu = true;
            if (all || flat(w->proj) || g_menu) f = 1.0f;
            if (all && flat(w->proj) && movie_on_screen()) f = 1.0f / shape;  // (a movie's picture: black beside it)
        }
        if (is_texture(w)) f = 1.0f;
        else if (shape > 1.001f && is_window(w)) window = true, f = 1.0f;
        if (g_wide_trace && is_2d(w->proj)) {
            if (known) LOG("[trace]   2D %s: x %.3f .. %.3f, y %.3f .. %.3f, %u vertices%s\n", flat(w->proj) ? "flat" : "perspective", b[0], b[1], b[2],
                           b[3], count, f == 1.0f && shape > 1.001f ? " (not squeezed)" : "");
            else LOG("[trace]   2D: place unknown\n");
        }
    }
    if (is_2d(w->proj) && !flat(w->proj) && world_due(false, g_menu)) {  // (HDR: the world before the HUD goes over it)
        extern void gvk_copy_world(VkCommandBuffer cb);  // gvk.c
        gvk_copy_world(cb);
    }
    place(w, cb, shape, f, window);
    if (w->proj_state == 2 && w->sent == f) return;
    float p[16];
    memcpy(p, w->proj, sizeof p);
    for (int k = 0; k < 4; k++) p[k] *= f;
    fr_projection(cb, w->layout, w->stages, p);
    w->proj_state = 2, w->sent = f;
}

// The games' own culling (tools/patches.py wide): s0, how far out the sides of the view are, as wide as the window's
void rt_wide_aspect(Cpu *c) {
    uint32_t b = (uint32_t)c->v[0];
    float f;
    memcpy(&f, &b, 4);
    f *= (float)output_scale_shape();
    memcpy(&b, &f, 4);
    c->v[0] = b;  // (writing s0 clears the rest of the register)
}

RT_ON_RESET(wide_reset) {
    pthread_mutex_lock(&g_lock);
    Map *all[] = {&g_mems, &g_bufs, &g_pipes, &g_sets};
    for (int i = 0; i < 4; i++) free(all[i]->e), *all[i] = (Map){0};
    free(g_set), g_set = NULL, g_nset = g_cap_set = 0;
    pthread_mutex_unlock(&g_lock);
}
