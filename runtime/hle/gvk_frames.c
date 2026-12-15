// More frames than the games draw: 60, 90, 120 or 144 a second in Pikmin 1 and 2, whose worlds step 30 times a second
// (their menus and titles 60).
//
// The games themselves go on as they are, to the frame: nothing in them runs faster or is told another time step. What's
// added are the pictures in between. Every drawing command a game records (runtime/hle/gvk.c) is noted on its way to the
// GPU, with a copy of each draw's matrices. As the game presents a frame, each of its draws is paired with the same one a
// frame earlier (match), and the frame is drawn again a few times with the matrices part of the way between the two
// (replay) into images kept here, which a thread of its own puts on the screen at exact times (presenter). The picture
// is that much later: what's shown moves from the last frame to this one while the game works on the next.
//
// Pairing: draws with the same pipeline and shape (the key) in the same order, checked by how far they'd have moved.
// How the camera moved comes from the still world: most of its draws agree on one motion (camera_motion). What has no
// partner (it just came into view, or is made anew each frame) stands still in the world while the camera moves on. A
// cut to another view isn't blended.
//
// The GameCube's matrix memory, as Flipper hands it to the shaders (gvk_wide.c): 64 rows of four floats, position
// matrices (world and camera in one) in rows 0-29, three rows each, texture matrices from row 30. Where the games make
// the corners anew each frame (glows, trails, ripples), those are blended too (corners).
#include "gvk_frames.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../nvn/renderer.h"
#include "../settings.h"
#include "gvk_world.h"
#include "hagi.h"

// ------------------------------------------------------------------ the notes of a frame
typedef enum { C_PASS, C_PASS_END, C_BARRIER, C_PIPE, C_SETS, C_VB, C_IB, C_VIEW, C_CLIP, C_PUSH, C_DRAW, C_DRAWI, C_COPY } Op;
typedef struct {
    uint8_t op;
    uint32_t at;  // its data in the frame's `data` (lists, rectangles, clear values)
    union {
        struct { VkRenderPass pass; VkFramebuffer fb; VkRect2D area; uint32_t nclear; } pass;
        struct { VkPipelineBindPoint point; VkPipeline pipe; } pipe;
        struct { VkPipelineLayout layout; uint32_t first, n; VkPipelineBindPoint point; } sets;
        struct { uint32_t first, n; } vb;
        struct { VkBuffer buf; VkDeviceSize off; VkIndexType type; } ib;
        VkViewport view;
        VkRect2D clip;
        struct { VkPipelineLayout layout; VkShaderStageFlags stages; uint32_t at, size; } push;
        struct { uint32_t count, inst, first, first_inst, draw; int32_t voff; } draw;
        struct { VkImage src, dst; uint32_t n; } copy;
    };
} Cmd;

typedef struct {
    uint64_t shape_key, pipe_key;         // pipeline, count and corners; pipeline and count
    uint64_t texture;
    VkDescriptorSet set;                  // set 3, as the game bound it, and how
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout sets_layout, layout;  // (layout: the projection's)
    VkShaderStageFlags stages;
    uint32_t mats;                        // its matrix memory in `mats` (MAT floats)
    float proj[16];
    bool has_proj, has_mats, flat, models;  // flat: the 2D
    uint8_t m;                            // the matrix its first corner uses
    int32_t prev;                         // the same draw a frame earlier (-1: none)
    uint64_t pipe, vb, vb_off, ib, ib_off;  // its corners: where, and how they're numbered
    VkIndexType ib_type;
    uint32_t count, first, stride, format;
    int32_t voff;
    bool indexed, reshaped;               // reshaped: paired with one whose corners were elsewhere
    bool in_view;                         // its matrix does nothing: its corners are in the camera's space
    uint32_t corner, ncorner, lo;         // blended corners: in g_corner, how many, the first one's number (corners)
    uint8_t known;                        // which quarters of the matrix memory could be read (a bit each)
} Draw;
#define ROWS 64
#define MAT (ROWS * 4)

typedef struct {
    Cmd *cmd;
    Draw *draw;
    uint8_t *data;
    float *mats;
    uint32_t ncmd, cap_cmd, ndraw, cap_draw, ndata, cap_data, nmats, cap_mats;
    bool bad;       // something in it can't be drawn again
    bool whole;     // noted from its start
} Frame;
static Frame g_frame[2];
static int g_now;                 // the one being noted; the other is the one before
static bool g_noting;
static VkCommandBuffer g_cb;      // the command buffer being recorded
static struct { float proj[16]; VkPipelineLayout layout; VkShaderStageFlags stages; bool set; } g_proj;

bool fr_on(void) { return g_noting; }

static void *room(void **p, uint32_t *cap, uint32_t need, size_t size) {
    if (need > *cap) {
        *cap = need + need / 2 + 1024;
        *p = realloc(*p, *cap * size);
        if (!*p) FATAL("out of memory for the in-between frames\n");
    }
    return *p;
}
#define NOTE (g_noting && note_ok(cb))
static bool note_ok(VkCommandBuffer cb) {
    if (cb == g_cb) return true;
    g_frame[g_now].bad = true;  // (two at once: the order they run in isn't known here)
    return false;
}
static Cmd *cmd(Op op) {
    Frame *f = &g_frame[g_now];
    room((void **)&f->cmd, &f->cap_cmd, f->ncmd + 1, sizeof *f->cmd);
    Cmd *c = &f->cmd[f->ncmd++];
    c->op = op, c->at = 0;
    return c;
}
static uint32_t data(const void *p, size_t size) {
    Frame *f = &g_frame[g_now];
    uint32_t at = (f->ndata + 7) & ~7u;
    room((void **)&f->data, &f->cap_data, at + (uint32_t)size, 1);
    memcpy(f->data + at, p, size);
    f->ndata = at + (uint32_t)size;
    return at;
}

void fr_begin(VkCommandBuffer cb) {
    g_cb = cb;
    g_proj.set = false;
}
void fr_pass_begin(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi) {
    vkCmdBeginRenderPass(cb, bi, VK_SUBPASS_CONTENTS_INLINE);
    if (!NOTE) return;
    uint32_t at = bi->clearValueCount ? data(bi->pClearValues, bi->clearValueCount * sizeof *bi->pClearValues) : 0;
    Cmd *c = cmd(C_PASS);
    c->at = at, c->pass.pass = bi->renderPass, c->pass.fb = bi->framebuffer, c->pass.area = bi->renderArea, c->pass.nclear = bi->clearValueCount;
}
void fr_pass_end(VkCommandBuffer cb) {
    vkCmdEndRenderPass(cb);
    if (NOTE) cmd(C_PASS_END);
}
static void full_barrier(VkCommandBuffer cb) {
    const VkMemoryBarrier m = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}
void fr_barrier(VkCommandBuffer cb) {
    full_barrier(cb);
    if (NOTE) cmd(C_BARRIER);
}
void fr_pipeline(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipeline p) {
    vkCmdBindPipeline(cb, point, p);
    if (!NOTE) return;
    Cmd *c = cmd(C_PIPE);
    c->pipe.point = point, c->pipe.pipe = p;
}
void fr_sets(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *sets) {
    vkCmdBindDescriptorSets(cb, point, l, first, n, sets, 0, NULL);
    if (!NOTE) return;
    uint32_t at = data(sets, n * sizeof *sets);
    Cmd *c = cmd(C_SETS);
    c->at = at, c->sets.layout = l, c->sets.first = first, c->sets.n = n, c->sets.point = point;
}
void fr_vertex_buffers(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *off) {
    vkCmdBindVertexBuffers(cb, first, n, b, off);
    if (!NOTE) return;
    uint32_t at = data(b, n * sizeof *b);
    data(off, n * sizeof *off);  // (right after: both are 8 bytes each)
    Cmd *c = cmd(C_VB);
    c->at = at, c->vb.first = first, c->vb.n = n;
}
void fr_index_buffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkIndexType t) {
    vkCmdBindIndexBuffer(cb, b, off, t);
    if (!NOTE) return;
    Cmd *c = cmd(C_IB);
    c->ib.buf = b, c->ib.off = off, c->ib.type = t;
}
void fr_viewport(VkCommandBuffer cb, const VkViewport *v) {
    vkCmdSetViewport(cb, 0, 1, v);
    if (NOTE) cmd(C_VIEW)->view = *v;
}
void fr_scissor(VkCommandBuffer cb, const VkRect2D *r) {
    vkCmdSetScissor(cb, 0, 1, r);
    if (NOTE) cmd(C_CLIP)->clip = *r;
}
void fr_push(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, uint32_t at, uint32_t size, const void *p) {
    vkCmdPushConstants(cb, l, st, at, size, p);
    if (!NOTE) return;
    uint32_t d = data(p, size);
    Cmd *c = cmd(C_PUSH);
    c->at = d, c->push.layout = l, c->push.stages = st, c->push.at = at, c->push.size = size;
}
void fr_projection(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, const float p[16]) {
    vkCmdPushConstants(cb, l, st, 48, 64, p);
    if (!NOTE) return;
    memcpy(g_proj.proj, p, sizeof g_proj.proj);
    g_proj.layout = l, g_proj.stages = st, g_proj.set = true;
}
void fr_copy_image(VkCommandBuffer cb, VkImage src, VkImage dst, uint32_t n, const VkImageCopy *r) {
    vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, n, r);
    if (!NOTE) return;
    uint32_t at = data(r, n * sizeof *r);
    Cmd *c = cmd(C_COPY);
    c->at = at, c->copy.src = src, c->copy.dst = dst, c->copy.n = n;
}

// The game destroys something: a temporary image a texture was filled from (that needn't happen again), or something a
// frame drawn again would need
static void frames_wait(void);
void fr_image_gone(VkImage image) {
    Frame *f = &g_frame[g_now];
    frames_wait();
    for (uint32_t i = 0; g_noting && i < f->ncmd; i++)
        if (f->cmd[i].op == C_COPY && (f->cmd[i].copy.src == image || f->cmd[i].copy.dst == image)) f->cmd[i].op = C_BARRIER;
}
void fr_object_gone(void) { g_frame[g_now].bad = true; frames_wait(); }

static uint64_t mix64(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ h >> 32;
}

// A draw's matrices and what tells it from others

// The key of a draw's shape: its pipeline, its size and four of its corners, spread over it
static uint64_t shape_of(const Draw *d, int64_t *v0) {
    uint64_t k = d->pipe_key;
    const uint8_t *vtx = wide_bytes(d->vb, d->vb_off), *idx = d->indexed ? wide_bytes(d->ib, d->ib_off) : NULL;
    if (!vtx || (d->indexed && !idx)) return k;
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t at = d->first + (uint32_t)((uint64_t)(d->count - 1) * i / 3);
        int64_t v = !d->indexed ? at : d->voff + (d->ib_type == VK_INDEX_TYPE_UINT16 ? ((const uint16_t *)idx)[at] : ((const uint32_t *)idx)[at]);
        uint64_t q[2] = {0, 0};
        memcpy(q, vtx + v * d->stride, d->stride < 12 ? d->stride : 12);
        k = mix64(mix64(k, q[0]), q[1]);
        if (!i && v0) *v0 = v;
    }
    return k;
}

static uint32_t note_draw(const WideCb *w, bool indexed, uint32_t count, uint32_t first, int32_t voff) {
    Frame *f = &g_frame[g_now];
    room((void **)&f->draw, &f->cap_draw, f->ndraw + 1, sizeof *f->draw);
    Draw *d = &f->draw[f->ndraw];
    memset(d, 0, sizeof *d);
    d->prev = -1;
    if (g_proj.set) {
        memcpy(d->proj, g_proj.proj, sizeof d->proj);
        d->layout = g_proj.layout, d->stages = g_proj.stages, d->has_proj = true;
        g_proj.set = false;
    }
    uint32_t format = 0, stride = 0;
    uint64_t buf[4], off[4];
    if (d->has_proj && wide_pipe(w->pipe, &format, &stride, &d->models) && wide_set(w->set, buf, off, &d->set_layout)) {
        d->flat = wide_is_2d(w->proj);
        d->set = (VkDescriptorSet)w->set, d->sets_layout = w->sets_layout;
        // the matrix memory, unless it's the last draw's
        static __thread struct { uint64_t buf[4], off[4]; uint32_t at, draw; const Frame *f; uint8_t known; } last;
        if (last.f == f && last.draw && last.draw == f->ndraw && !memcmp(last.buf, buf, sizeof buf) && !memcmp(last.off, off, sizeof off)) {
            d->mats = last.at, d->has_mats = true, d->known = last.known;
        } else {
            const uint8_t *p[4];
            bool ok = true;
            for (int i = 0; i < 4; i++) if (!(p[i] = buf[i] ? wide_bytes(buf[i], off[i]) : NULL) && (!i || d->models)) ok = false;
            if (ok) {
                room((void **)&f->mats, &f->cap_mats, f->nmats + MAT, sizeof *f->mats);
                for (int i = 0; i < 4; i++) {
                    if (p[i]) memcpy(f->mats + f->nmats + i * MAT / 4, p[i], MAT), d->known |= (uint8_t)(1 << i);
                    else memset(f->mats + f->nmats + i * MAT / 4, 0, MAT);
                }
                d->mats = f->nmats, d->has_mats = true;
                f->nmats += MAT;
                memcpy(last.buf, buf, sizeof buf), memcpy(last.off, off, sizeof off), last.at = d->mats, last.f = f, last.known = d->known;
            }
        }
        if (d->has_mats) last.draw = f->ndraw + 1;
        d->pipe = w->pipe, d->vb = w->vb, d->vb_off = w->vb_off, d->ib = w->ib, d->ib_off = w->ib_off, d->ib_type = w->ib_type;
        d->count = count, d->first = first, d->stride = stride, d->format = format, d->voff = voff, d->indexed = indexed;
        d->pipe_key = mix64(mix64(0x9E3779B97F4A7C15ull, w->pipe), (uint64_t)count << 1 | indexed);
        d->texture = wide_texture(w);
        static const float still[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        d->in_view = d->has_mats && !d->flat && !d->models && !memcmp(f->mats + d->mats, still, sizeof still);
        int64_t v0 = -1;
        d->shape_key = shape_of(d, &v0);
        const uint8_t *mi = v0 >= 0 && d->models && w->mi ? wide_bytes(w->mi, w->mi_off) : NULL;
        if (mi) {  // (its matrix: an input of its own, the row it starts at)
            uint32_t row = 0;
            memcpy(&row, mi + v0 * 12, 4);
            d->m = row < 30 ? (uint8_t)(row / 3) : 0;
        }
    }
    return f->ndraw++;
}
void fr_draw(const WideCb *w, VkCommandBuffer cb, uint32_t count, uint32_t inst, uint32_t first, uint32_t first_inst) {
    vkCmdDraw(cb, count, inst, first, first_inst);
    if (!NOTE || !count) return;
    uint32_t n = note_draw(w, false, count, first, 0);
    Cmd *c = cmd(C_DRAW);
    c->draw.count = count, c->draw.inst = inst, c->draw.first = first, c->draw.first_inst = first_inst, c->draw.draw = n;
}
void fr_draw_indexed(const WideCb *w, VkCommandBuffer cb, uint32_t count, uint32_t inst, uint32_t first, int32_t voff, uint32_t first_inst) {
    vkCmdDrawIndexed(cb, count, inst, first, voff, first_inst);
    if (!NOTE || !count) return;
    uint32_t n = note_draw(w, true, count, first, voff);
    Cmd *c = cmd(C_DRAWI);
    c->draw.count = count, c->draw.inst = inst, c->draw.first = first, c->draw.voff = voff, c->draw.first_inst = first_inst, c->draw.draw = n;
}

// ------------------------------------------------------------------ matrices (3 rows of 4: a turn and stretch, then a move)
static void mul34(float *o, const float *a, const float *b) {  // a after b
    float r[12];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + (j == 3 ? a[i * 4 + 3] : 0);
    memcpy(o, r, sizeof r);
}
static bool inv34(float *o, const float *m) {
    const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    const float A = e * i - f * h, B = f * g - d * i, C = d * h - e * g, det = a * A + b * B + c * C;
    if (!(fabsf(det) > 1e-12f)) return false;
    const float k = 1 / det;
    float r[12] = {A * k, (c * h - b * i) * k, (b * f - c * e) * k, 0, B * k, (a * i - c * g) * k, (c * d - a * f) * k, 0,
                   C * k, (b * g - a * h) * k, (a * e - b * d) * k, 0};
    for (int q = 0; q < 3; q++) r[q * 4 + 3] = -(r[q * 4] * m[3] + r[q * 4 + 1] * m[7] + r[q * 4 + 2] * m[11]);
    memcpy(o, r, sizeof r);
    return true;
}
// Part of the way from p to q. The axes keep their length: two turned ones blended would come out short.
static void blend34(float *o, const float *p, const float *q, float t) {
    float r[12];
    for (int i = 0; i < 12; i++) r[i] = p[i] + (q[i] - p[i]) * t;
    for (int j = 0; j < 3; j++) {
        const float lp = sqrtf(p[j] * p[j] + p[4 + j] * p[4 + j] + p[8 + j] * p[8 + j]), lq = sqrtf(q[j] * q[j] + q[4 + j] * q[4 + j] + q[8 + j] * q[8 + j]),
                    lr = sqrtf(r[j] * r[j] + r[4 + j] * r[4 + j] + r[8 + j] * r[8 + j]);
        if (lr < 1e-9f) continue;
        const float k = (lp + (lq - lp) * t) / lr;
        if (k > 2) continue;  // (turned all the way around: it shrinks and comes back)
        r[j] *= k, r[4 + j] *= k, r[8 + j] *= k;
    }
    memcpy(o, r, sizeof r);
}

// ------------------------------------------------------------------ the same draw a frame earlier
typedef struct { uint64_t key; uint32_t i; } Key;
static int by_key(const void *a, const void *b) {
    const Key *x = a, *y = b;
    return x->key != y->key ? (x->key < y->key ? -1 : 1) : x->i < y->i ? -1 : x->i > y->i;
}
static struct {
    float cam[12], back[12];  // from where things stood in the last frame's view to this one's, and the other way
    bool ok;                  // known; a cut: not
    uint32_t paired, alone, n;
    uint32_t asked, votes;    // (for the log)
    float turn, far;
} g_match;

static const float *pos(const Frame *f, const Draw *d) { return f->mats + d->mats + d->m * 12; }
// How far a draw has moved in the world since the last frame
static float moved(const Frame *c, const Draw *q, const Frame *b, const Draw *p) {
    if (q->in_view || p->in_view) return q->in_view && p->in_view ? 0 : INFINITY;
    const float *a = pos(c, q), *o = pos(b, p), *k = g_match.cam;
    float s = 0;
    for (int i = 0; i < 3; i++) {
        float at = q->flat ? o[i * 4 + 3] : k[i * 4] * o[3] + k[i * 4 + 1] * o[7] + k[i * 4 + 2] * o[11] + k[i * 4 + 3];
        float d = a[i * 4 + 3] - at;
        s += d * d;
    }
    return s == s ? sqrtf(s) : INFINITY;
}

// The camera's motion: each still thing's matrix now, after the inverse of its matrix then, is the same one. Draws whose
// shape comes up once in each frame are asked, and the answer most of them agree on is it.
#define ASK 96
static void camera_motion(const Frame *c, const Frame *b, const Key *kc, uint32_t nc, const Key *kb, uint32_t nb) {
    static float ans[ASK][12];
    uint32_t n = 0, once = 0;
    for (int pass = 0; pass < 2; pass++) {  // (counted first, to take them from all over the frame)
        uint32_t step = once > ASK ? once / ASK : 1, seen = 0;
        for (uint32_t i = 0, j = 0; i < nc && n < ASK; i++) {
            if ((i && kc[i - 1].key == kc[i].key) || (i + 1 < nc && kc[i + 1].key == kc[i].key)) continue;
            while (j < nb && kb[j].key < kc[i].key) j++;
            if (j == nb) break;
            if (kb[j].key != kc[i].key || (j + 1 < nb && kb[j + 1].key == kc[i].key)) continue;
            const Draw *q = &c->draw[kc[i].i], *p = &b->draw[kb[j].i];
            if (q->flat || p->flat || q->in_view || p->in_view) continue;
            if (!pass) { once++; continue; }
            if (seen++ % step) continue;
            float inv[12];
            if (!inv34(inv, pos(b, p))) continue;
            mul34(ans[n], pos(c, q), inv);
            n++;
        }
    }
    uint32_t best = 0, votes = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = 0;
        for (uint32_t j = 0; j < n; j++) {
            bool same = true;
            for (int k = 0; k < 12 && same; k++) {
                float d = fabsf(ans[i][k] - ans[j][k]);
                same = k % 4 == 3 ? d < 1.0f + 0.004f * fabsf(ans[i][k]) : d < 0.003f;
            }
            v += same;
        }
        if (v > votes) votes = v, best = i;
    }
    // (a few of many will do: each thing that moves has a motion of its own)
    g_match.ok = votes >= 3 && (votes >= 8 || votes * 5 >= n);
    g_match.asked = n, g_match.votes = votes;
    if (!g_match.ok) return;
    memcpy(g_match.cam, ans[best], sizeof g_match.cam);
    const float *k = g_match.cam;
    // A cut: turned over 25 degrees, or over 400 units away
    const float turn = (k[0] + k[5] + k[10] - 1) / 2, far = sqrtf(k[3] * k[3] + k[7] * k[7] + k[11] * k[11]);
    // (in degrees; a cutscene's camera may sweep faster for a while: no cut either, when it moves about as it just did)
    static float last_turn, last_far;
    const float deg = acosf(fmaxf(fminf(turn, 1), -1)) * 57.29578f;
    const bool cut = (deg > 25 || far > 400) && !(deg < 100 && deg < last_turn * 1.6f + 4 && far < last_far * 2.2f + 40);
    last_turn = deg, last_far = far;
    g_match.turn = deg, g_match.far = far;
    if (cut || !inv34(g_match.back, k)) g_match.ok = false;
}

static void pair(const Frame *c, const Frame *b, Key *kc, uint32_t nc, Key *kb, uint32_t nb, uint8_t *used) {
    for (uint32_t i = 0, j = 0; i < nc;) {
        uint32_t i1 = i, j0, j1;
        while (i1 < nc && kc[i1].key == kc[i].key) i1++;
        while (j < nb && kb[j].key < kc[i].key) j++;
        for (j0 = j1 = j; j1 < nb && kb[j1].key == kc[i].key;) j1++;
        // Both in the order they were drawn. Some may have left or come in between: the nearest of the next few.
        const uint32_t nq = i1 - i, np = j1 - j0, window = 1 + (np > nq ? np - nq : 0) + (np == nq ? 0 : 4);
        uint32_t next = j0;
        for (uint32_t q = i; q < i1; q++) {
            Draw *d = &c->draw[kc[q].i];
            const float most = d->flat ? 60 : 70;
            float near = most;
            int32_t at = -1;
            for (uint32_t p = next; p < j1 && p < next + window; p++) {
                if (used[kb[p].i] || b->draw[kb[p].i].flat != d->flat || b->draw[kb[p].i].models != d->models) continue;
                float m = moved(c, d, b, &b->draw[kb[p].i]);
                if (m < near) near = m, at = (int32_t)p;
                if (m < 0.01f) break;
            }
            if (at < 0 && np == nq && next < j1) { next++; continue; }
            if (at < 0) continue;
            d->prev = (int32_t)kb[at].i;
            d->reshaped = d->shape_key != b->draw[d->prev].shape_key;
            used[kb[at].i] = 1;
            next = (uint32_t)at + 1;
        }
        i = i1, j = j1;
    }
}

// ------------------------------------------------------------------ corners
// Where the games make a draw's corners anew each frame, they're blended as well. Pikmin 2's particles are made in the
// camera's space (their matrix does nothing), a draw for all of an emitter's: puffs of four corners that come and go, so
// each is looked for among the last frame's.
#define CORNERS 12288
static struct { float *v; uint32_t n, cap; } g_corner;  // of the draws being blended: where they were, then where they are

static bool number(const Draw *d, const uint8_t *idx, uint32_t i, int64_t *v) {
    uint32_t at = d->first + i;
    *v = !d->indexed ? at : d->voff + (int64_t)(d->ib_type == VK_INDEX_TYPE_UINT16 ? ((const uint16_t *)idx)[at] : ((const uint32_t *)idx)[at]);
    return *v >= 0;
}
static void apply(float *o, const float *m, const float *v) {
    const float x = v[0], y = v[1], z = v[2];
    for (int i = 0; i < 3; i++) o[i] = m[i * 4] * x + m[i * 4 + 1] * y + m[i * 4 + 2] * z + m[i * 4 + 3];
}
// Puffs: six numbers each over four corners of their own
static bool puffs(const Draw *d, const uint8_t *idx) {
    if (!d->indexed || d->count % 6) return false;
    const uint32_t n = d->count / 6;
    int64_t base = INT64_MAX;
    for (uint32_t k = 0; k < 6; k++) {
        int64_t v;
        if (!number(d, idx, k, &v)) return false;
        base = v < base ? v : base;
    }
    for (uint32_t q = 0; q < n; q++)
        for (uint32_t k = 0; k < 6; k++) {
            int64_t v;
            if (!number(d, idx, q * 6 + k, &v) || v < base + q * 4 || v > base + q * 4 + 3) return false;
        }
    return true;
}
static void middle(float *o, const uint8_t *vtx, int64_t first) {
    float c[12];
    memcpy(c, vtx + first * 12, sizeof c);
    for (int k = 0; k < 3; k++) o[k] = (c[k] + c[3 + k] + c[6 + k] + c[9 + k]) / 4;
}
static float apart(const float *a, const float *b) {
    float s = 0;
    for (int k = 0; k < 3; k++) s += (a[k] - b[k]) * (a[k] - b[k]);
    return s == s ? sqrtf(s) : INFINITY;
}

static void corners(Draw *d, const Frame *c, const Frame *b) {
    d->ncorner = 0;
    if (!d->has_mats || d->models || d->format != VK_FORMAT_R32G32B32_SFLOAT || d->stride != 12 || d->count > CORNERS) return;
    if (d->prev < 0 ? !d->in_view : !d->reshaped) return;
    const uint8_t *vq = wide_bytes(d->vb, d->vb_off), *iq = d->indexed ? wide_bytes(d->ib, d->ib_off) : NULL;
    if (!vq || (d->indexed && !iq)) return;
    int64_t lo = INT64_MAX, hi = 0, v;
    for (uint32_t i = 0; i < d->count; i++) {
        if (!number(d, iq, i, &v)) return;
        lo = v < lo ? v : lo, hi = v > hi ? v : hi;
    }
    const uint32_t n = (uint32_t)(hi - lo + 1);
    if (hi - lo >= CORNERS) return;
    room((void **)&g_corner.v, &g_corner.cap, g_corner.n + n * 6, sizeof *g_corner.v);
    float *was = g_corner.v + g_corner.n, *is = was + n * 3;
    memcpy(is, vq + lo * 12, n * 12);
    // `there`: from the draw's own space a frame ago to its own now, for what stands still in the world; `back`: the other way
    static const float still[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    const Draw *p = d->prev < 0 ? NULL : &b->draw[d->prev];
    float there[12], back[12], inv[12];
    if (d->flat) memcpy(there, still, sizeof there);
    else {
        const float *q = pos(c, d), *o = p ? pos(b, p) : q;
        mul34(there, g_match.cam, o);
        if (!inv34(inv, q)) return;
        mul34(there, inv, there);
    }
    if (!inv34(back, there)) return;
    for (uint32_t i = 0; i < n; i++) apply(was + i * 3, back, is + i * 3);
    const uint8_t *vp = p ? wide_bytes(p->vb, p->vb_off) : NULL, *ip = p && p->indexed ? wide_bytes(p->ib, p->ib_off) : NULL;
    // (the last frame's are still in the game's memory, whose buffers are for more frames than one: checked)
    if (p && p->format == d->format && p->stride == 12 && vp && (ip || !p->indexed) && p->count <= CORNERS && shape_of(p, NULL) == p->shape_key) {
        if (puffs(d, iq) && puffs(p, ip)) {
            const int nq = (int)(d->count / 6), np = (int)(p->count / 6);
            static float old[CORNERS / 6][3], moved_to[CORNERS / 6][3], now[CORNERS / 6][3];
            int64_t base = INT64_MAX;
            for (uint32_t k = 0; k < 6; k++) if (number(p, ip, k, &v) && v < base) base = v;
            for (int i = 0; i < np; i++) middle(old[i], vp, base + i * 4), apply(moved_to[i], there, old[i]);
            for (int i = 0; i < nq; i++) middle(now[i], vq, lo + i * 4);
            // New ones come at one end of the list and the oldest go at the other: by how many it has shifted
            const float most = d->flat ? 60 : 45;
            int shift = 0;
            float best = INFINITY;
            for (int s = -24; s <= 24; s++) {
                float sum = 0;
                int k = 0;
                for (int i = s > 0 ? s : 0; i < nq && i - s < np; i++, k++) sum += fminf(apart(now[i], moved_to[i - s]), most);
                if (k * 2 < (np < nq ? np : nq) || !k) continue;
                sum = sum / k + 0.05f * abs(s);
                if (sum < best) best = sum, shift = s;
            }
            for (int i = 0; i < nq; i++) {
                int at = -1;
                float near = most;
                for (int e = -2; e <= 2; e++) {
                    const int j = i - shift + e;
                    if (j < 0 || j >= np) continue;
                    const float a = apart(now[i], moved_to[j]) + abs(e);
                    if (a < near) near = a, at = j;
                }
                if (at < 0) continue;
                for (int k = 0; k < 4; k++)  // (as it is now, where it was: it may have turned)
                    for (int x = 0; x < 3; x++) was[(i * 4 + k) * 3 + x] = is[(i * 4 + k) * 3 + x] + old[at][x] - now[i][x];
            }
        } else if (p->count == d->count && p->indexed == d->indexed) {
            for (uint32_t i = 0; i < d->count; i++) {
                int64_t u;
                float x[3], y[3];
                if (!number(d, iq, i, &v) || !number(p, ip, i, &u)) continue;
                memcpy(x, vp + u * 12, 12);
                apply(y, there, x);
                if (apart(y, is + (v - lo) * 3) < 70) memcpy(was + (v - lo) * 3, x, 12);
            }
        }
    }
    d->corner = g_corner.n, d->ncorner = n, d->lo = (uint32_t)lo;
    g_corner.n += n * 6;
}

// What draws are paired by: shape and texture; pipeline, size and texture (corners made anew); for batches of particles,
// whose number changes, pipeline and texture; shape alone (a texture that changed: an eye that blinks)
static bool key_of(const Draw *d, int pass, uint64_t *key) {
    switch (pass) {
    case 0: *key = mix64(d->shape_key, d->texture); return true;
    case 1: *key = mix64(d->pipe_key, d->texture); return true;
    case 2: *key = mix64(mix64(0xD6E8FEB86659FD93ull, d->pipe), d->texture); return !d->models && d->indexed && d->count % 6 == 0;
    default: *key = d->shape_key; return true;
    }
}

static void match(Frame *c, const Frame *b) {
    static Key *kc, *kb;
    static uint8_t *used;
    static uint32_t cap;
    uint32_t most = c->ndraw > b->ndraw ? c->ndraw : b->ndraw;
    if (most > cap) cap = most * 2, kc = realloc(kc, cap * sizeof *kc), kb = realloc(kb, cap * sizeof *kb), used = realloc(used, cap);
    memset(used, 0, b->ndraw);
    memset(&g_match, 0, sizeof g_match);
    for (int pass = 0; pass < 4; pass++) {
        uint32_t nc = 0, nb = 0;
        for (uint32_t i = 0; i < c->ndraw; i++)
            if (c->draw[i].has_mats && c->draw[i].prev < 0 && key_of(&c->draw[i], pass, &kc[nc].key)) kc[nc++].i = i;
        for (uint32_t i = 0; i < b->ndraw; i++)
            if (b->draw[i].has_mats && !used[i] && key_of(&b->draw[i], pass, &kb[nb].key)) kb[nb++].i = i;
        qsort(kc, nc, sizeof *kc, by_key), qsort(kb, nb, sizeof *kb, by_key);
        if (!pass) {
            camera_motion(c, b, kc, nc, kb, nb);
            uint32_t solid = 0;
            for (uint32_t i = 0; i < c->ndraw; i++) solid += c->draw[i].has_mats && !c->draw[i].flat;
            if (!g_match.ok) {
                if (solid > 4) return;  // (a cut, or a view that can't be followed)
                static const float still[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // (a menu: 2D only)
                memcpy(g_match.cam, still, sizeof still), memcpy(g_match.back, still, sizeof still);
                g_match.ok = true;
            }
        }
        pair(c, b, kc, nc, kb, nb, used);
    }
    g_corner.n = 0;
    for (uint32_t i = 0; i < c->ndraw; i++) corners(&c->draw[i], c, b);
    for (uint32_t i = 0; i < c->ndraw; i++) if (c->draw[i].has_mats) g_match.n++, *(c->draw[i].prev < 0 ? &g_match.alone : &g_match.paired) += 1;
}

// A draw's matrix memory part of the way (t) from the last frame's to this one's
static void blend(float *o, const Frame *c, const Draw *d, const Frame *b, float t) {
    const float *q = c->mats + d->mats, *p = d->prev < 0 ? NULL : b->mats + b->draw[d->prev].mats;
    memcpy(o, q, MAT * sizeof *o);
    for (int m = 0; m < (d->models ? 10 : 1); m++) {
        const float *to = q + m * 12;
        float was[12];
        bool known = p != NULL;
        if (known) {
            memcpy(was, p + m * 12, sizeof was);
            if (!d->flat && d->models) {  // (each part on its own: some aren't this draw's, but an older one's)
                float s = 0;
                for (int i = 0; i < 3; i++) {
                    const float *k = g_match.cam;
                    float at = k[i * 4] * was[3] + k[i * 4 + 1] * was[7] + k[i * 4 + 2] * was[11] + k[i * 4 + 3], x = to[i * 4 + 3] - at;
                    s += x * x;
                }
                known = s < 100 * 100;
            }
        }
        if (!known) {
            if (d->flat || d->in_view) continue;  // (where it is now)
            mul34(was, g_match.back, to);
        }
        blend34(o + m * 12, was, to, t);
    }
    if (!p) return;
    // Texture matrices, whole or not at all: a scrolling one starts over at some point, which isn't a motion back, and a
    // puff of smoke paired with another one is turned its own way
    const uint8_t both = d->known & b->draw[d->prev].known;
    for (int m = 0; m < 10; m++) {
        const int r = 30 + m * 3;
        const float *x = p + r * 4, *y = q + r * 4;
        if (!(both >> (r / 16) & 1) || !(both >> ((r + 2) / 16) & 1)) continue;
        bool jump = false;
        for (int k = 0; k < 12; k++) jump |= !(fabsf(y[k] - x[k]) < (k % 4 == 3 ? 0.25f + fabsf(y[k]) * 0.1f : 0.1f + fabsf(y[k]) * 0.05f));
        if (!jump) blend34(o + r * 4, x, y, t);
    }
}

// ------------------------------------------------------------------ images, and the thread that shows them
typedef struct {
    VkImage image;
    VmaAllocation mem;
    NvnTexture tex;
    TexBackend back;
    World world;       // HDR: the same without its HUD
    bool busy;         // being drawn, or waiting to be shown
    uint64_t seen;     // the presenter's submission that read it last
} Pic;
#define PICS 24
#define PER_FRAME 8
#define JOBS 3
static Pic g_pic[PICS];
static int g_npic;
static uint32_t g_pic_w, g_pic_h;
static VkFormat g_pic_format;

typedef struct { int n, pic[PER_FRAME]; uint64_t at[PER_FRAME]; } Job;
static Job g_job[JOBS];
static int g_jobs, g_first;
static bool g_showing, g_thread, g_stop;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

static _Atomic uint32_t g_late, g_restarts;  // pictures over 2 ms late; frames of the game that came too late for their place
static _Atomic uint64_t g_latest;

void backend_present_window(NvnTexture *t);  // runtime/nvn/vulkan/device.c: the window's part of backend_present

// (test) LARECOMP_FRAMES_SHOTS=<game frame>:<count>:<name>,...: that many pictures in a row from there on, as
// build/<name>_00.png, _01, ...
static void test_shots(void) {
    static const char *e = (const char *)1;
    static int n;
    if (e == (const char *)1) e = getenv("LARECOMP_FRAMES_SHOTS");
    long from, count;
    char name[64];
    if (!e || sscanf(e, "%ld:%ld:%63[^,]", &from, &count, name) != 3) return;
    extern uint64_t renderer_present_count(void);
    extern char g_window_shot_request[256];
    if ((long)renderer_present_count() < from) return;
    snprintf(g_window_shot_request, 256, "build/%s_%02d.png", name, n++);
    if (n >= count) n = 0, e = strchr(e, ','), e = e ? e + 1 : NULL;
}

static void *presenter(void *arg) {
    (void)arg;
    plat_thread_realtime(1000000000ull / 120);
    pthread_mutex_lock(&g_lock);
    for (;;) {
        while (!g_jobs) pthread_cond_wait(&g_cond, &g_lock);
        Job j = g_job[g_first];
        g_first = (g_first + 1) % JOBS, g_jobs--;
        g_showing = true;
        pthread_cond_broadcast(&g_cond);
        for (int i = 0; i < j.n; i++) {
            Pic *p = &g_pic[j.pic[i]];
            bool skip = g_stop;
            pthread_mutex_unlock(&g_lock);
            if (!skip) {
                plat_sleep_until_ns(j.at[i]);
                const uint64_t off = plat_now_ns() - j.at[i];
                if (off > 2000000) g_late++;
                if (off > g_latest) g_latest = off;
                uint64_t seq = vk_pending_seq();
                test_shots();
                extern void backend_present_crop(const int crop[4]);  // (these are the picture's own size)
                backend_present_crop((const int[4]){0, 0, 0, 0});
                backend_present_window(&p->tex);
                p->seen = seq;
            }
            pthread_mutex_lock(&g_lock);
            p->busy = false;
            pthread_cond_broadcast(&g_cond);
        }
        g_showing = false;
        pthread_cond_broadcast(&g_cond);
    }
    return NULL;
}
void fr_drain(void) {
    if (!g_thread) return;
    pthread_mutex_lock(&g_lock);
    while (g_jobs || g_showing) pthread_cond_wait(&g_cond, &g_lock);
    pthread_mutex_unlock(&g_lock);
}

static int pic_free(VkFormat format, uint32_t w, uint32_t h) {
    if (g_npic && (g_pic_w != w || g_pic_h != h || g_pic_format != format)) {
        fr_drain();
        extern void backend_forget_presented(void);
        backend_forget_presented();
        vk_queue_lock();
        vkDeviceWaitIdle(g_vk.dev);
        vk_queue_unlock();
        for (int i = 0; i < g_npic; i++) world_free(&g_pic[i].world), vk_views_forget(&g_pic[i].back), vmaDestroyImage(g_vk.vma, g_pic[i].image, g_pic[i].mem);
        memset(g_pic, 0, sizeof g_pic);
        g_npic = 0;
    }
    g_pic_w = w, g_pic_h = h, g_pic_format = format;
    pthread_mutex_lock(&g_lock);
    int got = -1;
    for (;;) {
        for (int i = 0; i < g_npic && got < 0; i++) if (!g_pic[i].busy) got = i;
        if (got >= 0 || g_npic < PICS) break;
        pthread_cond_wait(&g_cond, &g_lock);
    }
    if (got < 0) got = g_npic;
    Pic *p = &g_pic[got];
    p->busy = true;
    pthread_mutex_unlock(&g_lock);
    if (got < g_npic) { vk_wait_seq(p->seen); return got; }
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                            .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO, .flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ii, &ai, &p->image, &p->mem, NULL));
    gvk_wrap_image(&p->tex, &p->back, p->image, p->mem, format, w, h, "in-between frame");
    g_npic++;
    return got;
}

// ------------------------------------------------------------------ drawing a frame again
typedef struct {
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    bool used;
    VkDescriptorPool sets[16];
    int nsets, set_at;      // pools, and the one being used
    uint32_t in_pool;
    VkBuffer buf;
    VmaAllocation mem;
    uint8_t *map;
    VkDeviceSize size, at;
    uint64_t frame;
} Slot;
#define SLOTS 4
#define SETS 4096
static Slot g_slot[SLOTS];
static uint64_t g_frames;  // frames of the game presented here

static void slot_wait(Slot *s) {
    if (!s->used) return;
    VkResult r = vkWaitForFences(g_vk.dev, 1, &s->fence, VK_TRUE, 10000000000ull);
    if (r == VK_ERROR_DEVICE_LOST) VK_CHECK(r);
}
static void frames_wait(void) { for (int i = 0; g_frames && i < SLOTS; i++) slot_wait(&g_slot[i]); }
void fr_idle(void) {
    g_frame[g_now].bad = true;
    fr_drain();
    frames_wait();
}
static void slot_begin(Slot *s, VkDeviceSize bytes) {
    if (!s->pool) {
        VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = g_vk.qfam};
        VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &s->pool));
        VkCommandBufferAllocateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->pool, .commandBufferCount = 1};
        VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ci, &s->cb));
        VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK_CHECK(vkCreateFence(g_vk.dev, &fi, NULL, &s->fence));
    }
    slot_wait(s);
    if (s->used) VK_CHECK(vkResetFences(g_vk.dev, 1, &s->fence));
    VK_CHECK(vkResetCommandPool(g_vk.dev, s->pool, 0));
    for (int i = 0; i < s->nsets; i++) VK_CHECK(vkResetDescriptorPool(g_vk.dev, s->sets[i], 0));
    s->set_at = 0, s->in_pool = 0, s->at = 0;
    if (bytes > s->size) {
        if (s->buf) vmaDestroyBuffer(g_vk.vma, s->buf, s->mem);
        s->size = bytes + bytes / 2;
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = s->size, .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO, .requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &s->buf, &s->mem, &info));
        s->map = info.pMappedData;
    }
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(s->cb, &bi));
    s->used = true;
}
// A copy of the game's set 3 with other matrices
static VkDescriptorSet set_with(Slot *s, const Draw *d, const float *mats) {
    if (s->set_at == s->nsets || s->in_pool == SETS) {
        if (s->set_at < s->nsets) s->set_at++, s->in_pool = 0;
        if (s->set_at == 16) return d->set;
        if (s->set_at == s->nsets) {
            VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SETS * 9};
            VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS, .poolSizeCount = 1, .pPoolSizes = &ps};
            VK_CHECK(vkCreateDescriptorPool(g_vk.dev, &pi, NULL, &s->sets[s->nsets++]));
        }
    }
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s->sets[s->set_at],
                                      .descriptorSetCount = 1, .pSetLayouts = &d->set_layout};
    VkDescriptorSet set;
    VK_CHECK(vkAllocateDescriptorSets(g_vk.dev, &ai, &set));
    s->in_pool++;
    memcpy(s->map + s->at, mats, MAT * 4);
    VkDescriptorBufferInfo b[4];
    for (int i = 0; i < 4; i++) b[i] = (VkDescriptorBufferInfo){s->buf, s->at + (VkDeviceSize)i * MAT, MAT};
    s->at += MAT * 4;
    VkWriteDescriptorSet w[4];
    VkCopyDescriptorSet k[3 + 4];
    uint32_t nw = 0, nk = 3;
    for (uint32_t i = 0; i < 4; i++) {  // (a quarter that couldn't be read: the game's own)
        if (d->known >> i & 1)
            w[nw++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstArrayElement = i, .descriptorCount = 1,
                                             .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &b[i]};
        else
            k[nk++] = (VkCopyDescriptorSet){.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, .srcSet = d->set, .srcArrayElement = i, .dstSet = set,
                                            .dstArrayElement = i, .descriptorCount = 1};
    }
    static const uint32_t count[3] = {2, 2, 1};
    for (uint32_t i = 0; i < 3; i++)
        k[i] = (VkCopyDescriptorSet){.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, .srcSet = d->set, .srcBinding = i + 1, .dstSet = set,
                                     .dstBinding = i + 1, .descriptorCount = count[i]};
    vkUpdateDescriptorSets(g_vk.dev, nw, w, nk, k);
    return set;
}

static void replay(Slot *s, const Frame *c, const Frame *b, float t) {
    VkCommandBuffer cb = s->cb;
    VkDescriptorSet bound = VK_NULL_HANDLE, own = VK_NULL_HANDLE;
    const Draw *own_of = NULL;
    full_barrier(cb);
    for (uint32_t i = 0; i < c->ncmd; i++) {
        const Cmd *q = &c->cmd[i];
        const uint8_t *d = c->data + q->at;
        switch ((Op)q->op) {
        case C_PASS: {
            const VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = q->pass.pass, .framebuffer = q->pass.fb,
                                              .renderArea = q->pass.area, .clearValueCount = q->pass.nclear,
                                              .pClearValues = q->pass.nclear ? (const VkClearValue *)d : NULL};
            vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
            break;
        }
        case C_PASS_END: vkCmdEndRenderPass(cb); break;
        case C_BARRIER: full_barrier(cb); break;
        case C_PIPE: vkCmdBindPipeline(cb, q->pipe.point, q->pipe.pipe); break;
        case C_SETS:
            vkCmdBindDescriptorSets(cb, q->sets.point, q->sets.layout, q->sets.first, q->sets.n, (const VkDescriptorSet *)d, 0, NULL);
            if (q->sets.first <= 3 && q->sets.first + q->sets.n > 3) bound = ((const VkDescriptorSet *)d)[3 - q->sets.first];
            break;
        case C_VB: vkCmdBindVertexBuffers(cb, q->vb.first, q->vb.n, (const VkBuffer *)d, (const VkDeviceSize *)(d + q->vb.n * sizeof(VkBuffer))); break;
        case C_IB: vkCmdBindIndexBuffer(cb, q->ib.buf, q->ib.off, q->ib.type); break;
        case C_VIEW: vkCmdSetViewport(cb, 0, 1, &q->view); break;
        case C_CLIP: vkCmdSetScissor(cb, 0, 1, &q->clip); break;
        case C_PUSH: vkCmdPushConstants(cb, q->push.layout, q->push.stages, q->push.at, q->push.size, d); break;
        case C_COPY: vkCmdCopyImage(cb, q->copy.src, VK_IMAGE_LAYOUT_GENERAL, q->copy.dst, VK_IMAGE_LAYOUT_GENERAL, q->copy.n, (const VkImageCopy *)d); break;
        case C_DRAW:
        case C_DRAWI: {
            const Draw *w = &c->draw[q->draw.draw];
            if (w->has_proj) {
                float p[16];
                memcpy(p, w->proj, sizeof p);
                if (w->prev >= 0) {  // (a zoom)
                    const float *o = b->draw[w->prev].proj;
                    if (fabsf(o[0] - p[0]) < 0.2f * fabsf(p[0]) && fabsf(o[5] - p[5]) < 0.2f * fabsf(p[5]) && fabsf(o[14] - p[14]) < 0.1f)
                        for (int k = 0; k < 16; k++) p[k] = o[k] + (p[k] - o[k]) * t;
                }
                vkCmdPushConstants(cb, w->layout, w->stages, 48, sizeof p, p);
            }
            VkDescriptorSet want = w->has_mats ? w->set : bound;
            if (w->has_mats && !(w->flat && w->prev < 0)) {
                if (!own_of || own_of->mats != w->mats || own_of->prev != w->prev || own_of->set != w->set || own_of->models != w->models) {
                    float m[MAT];
                    blend(m, c, w, b, t);
                    own = set_with(s, w, m);
                    own_of = w;
                }
                want = own;
            }
            if (want != bound && want) {
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, w->sets_layout, 3, 1, &want, 0, NULL);
                bound = want;
            }
            bool moved_corners = false;
            if (w->ncorner && s->at + w->ncorner * 12 <= s->size && s->at >= (VkDeviceSize)w->lo * 12) {
                const float *was = g_corner.v + w->corner, *is = was + w->ncorner * 3;
                float *o = (float *)(void *)(s->map + s->at);
                for (uint32_t k = 0; k < w->ncorner * 3; k++) o[k] = was[k] + (is[k] - was[k]) * t;
                const VkDeviceSize off = s->at - (VkDeviceSize)w->lo * 12;
                vkCmdBindVertexBuffers(cb, 0, 1, &s->buf, &off);
                moved_corners = true;
                s->at += (w->ncorner * 12 + 255) & ~255u;
            }
            if (q->op == C_DRAW) vkCmdDraw(cb, q->draw.count, q->draw.inst, q->draw.first, q->draw.first_inst);
            else vkCmdDrawIndexed(cb, q->draw.count, q->draw.inst, q->draw.first, q->draw.voff, q->draw.first_inst);
            if (moved_corners) vkCmdBindVertexBuffers(cb, 0, 1, (const VkBuffer *)&w->vb, &w->vb_off);
            break;
        }
        }
    }
    full_barrier(cb);
}
static void keep(VkCommandBuffer cb, VkImage from, Pic *p, uint32_t w, uint32_t h, bool world) {
    VkImageMemoryBarrier m = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = p->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &m);
    const VkImageCopy r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {w, h, 1}};
    vkCmdCopyImage(cb, from, VK_IMAGE_LAYOUT_GENERAL, p->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    if (world) world_keep(cb, &p->world, w, h, w, h);
    p->back.world = world ? &p->world.back : NULL;
    full_barrier(cb);
}

// ------------------------------------------------------------------ the game's memory stays until a frame is drawn again
#define FENCES 64
static struct { VkFence f; uint64_t frame; } g_fence[FENCES];
void fr_submit(uint32_t n, const VkSubmitInfo *si, VkFence fence) {
    (void)n, (void)si;
    if (!g_noting || !fence) return;
    int at = 0;
    for (int i = 0; i < FENCES; i++) {
        if (g_fence[i].f == fence) { at = i; break; }
        if (g_fence[i].frame < g_fence[at].frame) at = i;
    }
    g_fence[at].f = fence, g_fence[at].frame = g_frames + 1;  // (the frame being noted)
}
void fr_fences_waited(uint32_t n, const VkFence *f) {
    if (!g_frames) return;
    for (uint32_t i = 0; i < n; i++)
        for (int k = 0; k < FENCES; k++)
            if (g_fence[k].f == f[i])
                for (int s = 0; s < SLOTS; s++) if (g_slot[s].used && g_slot[s].frame <= g_fence[k].frame) slot_wait(&g_slot[s]);
}

// ------------------------------------------------------------------ presenting
static int fps_wanted(void) {
    extern _Atomic int g_game_turbo;  // game.c: fast-forward (the game's frames come fast enough)
    static int env = -1;              // (test) LARECOMP_FRAMES=<n>: that many a second
    if (env < 0) env = getenv("LARECOMP_FRAMES") ? atoi(getenv("LARECOMP_FRAMES")) : 0;
    int fps = env > 0 ? env : g_settings.frame_rate;
    return g_game_turbo ? 0 : fps > 30 ? fps : 0;
}

static struct { uint64_t start, next_out, last; int vsyncs, odd; } g_clock;  // the last frame's time on the screen, the next picture's

// When the frame that has just come is shown: `period` long, from start on
static uint64_t schedule(uint64_t now, uint64_t *period) {
    const uint64_t vsync = 1000000000ull / 60;
    int k = g_clock.last ? (int)((now - g_clock.last + vsync / 2) / vsync) : 2;
    g_clock.last = now;
    if (k < 1) k = 1;
    if (k > 3) k = g_clock.vsyncs ? g_clock.vsyncs : 2;  // (loading)
    // (a game changes between 30 and 60 now and then; a frame that's late or early once hasn't)
    if (k == g_clock.vsyncs) g_clock.odd = 0;
    else if (!g_clock.vsyncs || ++g_clock.odd >= 3) g_clock.vsyncs = k, g_clock.odd = 0;
    *period = vsync * (uint64_t)g_clock.vsyncs;
    const uint64_t margin = 3000000;
    uint64_t start = g_clock.start;
    static uint64_t spare = ~0ull;  // how early the frames have come lately, at least
    static int seen;
    if (start < now + margin / 2 || start > now + *period * 3 / 2) start = now + margin, spare = ~0ull, seen = 0, g_restarts++;
    else {
        if (start - now < spare) spare = start - now;
        if (++seen == 60) {  // (later than need be: nearer, a little at a time)
            if (spare > 2 * margin) start -= spare - margin > 500000 ? 500000 : spare - margin;
            spare = ~0ull, seen = 0;
        }
    }
    g_clock.start = start + *period;
    return start;
}

static struct { uint32_t frames, pics, cuts; uint64_t ns; } g_stat;

static uint32_t partly(const Frame *f) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < f->ndraw; i++) n += f->draw[i].has_mats && f->draw[i].known != 15;
    return n;
}

bool fr_present(VkImage image, VkFormat format, uint32_t w, uint32_t h) {
    const int fps = fps_wanted();
    Frame *c = &g_frame[g_now], *b = &g_frame[g_now ^ 1];
    if (!fps) {
        if (g_noting) {
            g_noting = false, c->whole = b->whole = false;
            fr_drain();
            LOG("[frames] in-between frames off\n");
        }
        return false;
    }
    const uint64_t now = plat_now_ns(), out = 1000000000ull / (uint64_t)fps;
    uint64_t period, start = schedule(now, &period);
    if (!g_noting) {
        g_noting = true;  // (from the next frame on)
        LOG("[frames] %d frames a second: the game's and those in between\n", fps);
        if (!g_thread) {
            pthread_t t;
            g_thread = true, g_stop = false;
            pthread_create(&t, NULL, presenter, NULL);
            pthread_detach(t);
        }
    }
    // The pictures due while this frame is the latest, and how far along each is
    float t[PER_FRAME];
    Job j = {0};
    if (g_clock.next_out + out < start || g_clock.next_out > start + 2 * out) g_clock.next_out = start + out;
    while (g_clock.next_out <= start + period + out / 8 && j.n < PER_FRAME) {
        float at = g_clock.next_out > start ? (float)((double)(g_clock.next_out - start) / (double)period) : 0;
        t[j.n] = at > 0.99f ? 1.0f : at;
        j.at[j.n++] = g_clock.next_out;
        g_clock.next_out += out;
    }
    g_frames++;
    const bool world = world_take() && world_wanted();
    bool again = false;
    for (int i = 0; i < j.n; i++) again |= t[i] < 1;
    if (again && c->whole && b->whole && !c->bad && c->ndraw) match(c, b);
    else g_match.ok = false;
    {   // (debug) LARECOMP_FRAMES_DUMP=<frame>: its draws that have no partner or other corners than theirs
        static long at = -1;
        if (at < 0) at = getenv("LARECOMP_FRAMES_DUMP") ? atol(getenv("LARECOMP_FRAMES_DUMP")) : 0;
        if (at && (long)g_frames == at) {
            const float *k = g_match.cam;
            LOG("[frames] dump: camera %.3f %.3f %.3f %.1f / %.3f %.3f %.3f %.1f / %.3f %.3f %.3f %.1f\n", k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7], k[8], k[9], k[10], k[11]);
            for (uint32_t i = 0; i < c->ndraw; i++) {
                const Draw *d = &c->draw[i];
                if (!d->has_mats || (d->prev >= 0 && !d->reshaped)) continue;
                const float *m = pos(c, d);
                const uint8_t *v = wide_bytes(d->vb, d->vb_off);
                const float *x = (const float *)v;
                LOG("[frames]   %u %s%s%s %u corners fmt %u: %.3f %.3f %.3f %.1f / %.3f %.3f %.3f %.1f / %.3f %.3f %.3f %.1f; first %.1f %.1f %.1f\n", i, d->prev < 0 ? "alone" : "reshaped",
                    d->flat ? " 2D" : "", d->models ? " model" : "", d->count, d->format, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], x ? x[0] : 0, x ? x[1] : 0, x ? x[2] : 0);
            }
        }
    }
    const bool cut = again && !g_match.ok;
    if (cut && ENV("LARECOMP_FRAMES_LOG")) {
        static int said;
        if (said++ < 60)
            LOG("[frames] frame %llu not blended: %u draws, %s; camera: %u of %u agree, turn %.3f, %.1f away\n", (unsigned long long)g_frames, c->ndraw,
                !c->whole || !b->whole ? "not noted whole" : c->bad ? "something in it was destroyed" : "a cut", g_match.votes, g_match.asked,
                g_match.turn, g_match.far);
    }
    if (cut) {  // (nothing in between: this frame as it is, once)
        if (j.n > 1) j.n = 1;
        if (j.n) t[0] = 1;
    }
    if (j.n) {
        Slot *s = &g_slot[g_frames % SLOTS];
        VkDeviceSize need = 65536;
        if (!cut) for (uint32_t i = 0; i < c->ndraw; i++) need += MAT * 4 + (c->draw[i].ncorner ? c->draw[i].ncorner * 12 + 256 : 0);
        slot_begin(s, need * (VkDeviceSize)j.n + 65536);
        s->frame = g_frames;
        full_barrier(s->cb);
        for (int pass = 0; pass < 2; pass++)  // the game's own first: drawing it again goes over its image
            for (int i = 0; i < j.n; i++) {
                if ((t[i] < 1) != (pass == 1)) continue;
                if (pass) replay(s, c, b, t[i]);
                j.pic[i] = pic_free(format, w, h);
                keep(s->cb, image, &g_pic[j.pic[i]], w, h, world);
            }
        VK_CHECK(vkEndCommandBuffer(s->cb));
        const VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s->cb};
        vk_queue_lock();
        VkResult r = vkQueueSubmit(g_vk.queue, 1, &si, s->fence);
        vk_queue_unlock();
        VK_CHECK(r);
        pthread_mutex_lock(&g_lock);
        while (g_jobs == JOBS) pthread_cond_wait(&g_cond, &g_lock);
        g_job[(g_first + g_jobs++) % JOBS] = j;
        pthread_cond_broadcast(&g_cond);
        pthread_mutex_unlock(&g_lock);
    }
    g_stat.frames++, g_stat.pics += (uint32_t)j.n, g_stat.cuts += cut, g_stat.ns += plat_now_ns() - now;
    if (g_stat.frames == 300) {
        if (ENV("LARECOMP_FRAMES_LOG"))
            LOG("[frames] %u pictures of %u frames (%u not blended), %.2f ms a frame; the last: %u draws, %u paired, %u alone, %u partly unread; %u late (the worst %.1f ms), %u out of step%s%s\n", g_stat.pics,
                g_stat.frames, g_stat.cuts, g_stat.ns / 300 / 1e6, c->ndraw, g_match.paired, g_match.alone, partly(c), atomic_exchange(&g_late, 0),
                (double)atomic_exchange(&g_latest, 0) / 1e6, atomic_exchange(&g_restarts, 0), c->bad ? ", can't be drawn again" : "",
                c->whole && b->whole ? "" : ", not noted whole");
        memset(&g_stat, 0, sizeof g_stat);
    }
    g_now ^= 1;
    Frame *f = &g_frame[g_now];
    f->ncmd = f->ndraw = f->ndata = f->nmats = 0, f->bad = false, f->whole = true;
    return true;
}

RT_ON_RESET(frames_reset) {
    if (g_thread) {
        pthread_mutex_lock(&g_lock);
        g_stop = true;
        pthread_mutex_unlock(&g_lock);
        fr_drain();
        g_stop = false;
    }
    for (int i = 0; i < SLOTS; i++) slot_wait(&g_slot[i]);
    g_noting = false;
    for (int i = 0; i < 2; i++) g_frame[i].whole = false, g_frame[i].ncmd = g_frame[i].ndraw = 0;
    memset(g_fence, 0, sizeof g_fence);
    memset(&g_clock, 0, sizeof g_clock);
    g_frames = 0;
    for (int i = 0; i < SLOTS; i++) g_slot[i].frame = 0;
}
