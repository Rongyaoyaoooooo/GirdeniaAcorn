// The start screen's pictures (reluxe_ui.h), in the look of New Super Mario Bros. U Deluxe's own menus: a bright sky
// with rounded clouds drifting by, rows of rolling green hills with their stripes of shade, the name in thick white
// letters with a dark outline, the game as a "?" block on a white card, buttons as the game's white pills with yellow
// corner marks for the one picked. All of it is drawn here (the clouds, hills and block painted once into textures);
// nothing of the game ships with Reluxe.
#include "reluxe_ui.h"

#include <SDL3/SDL.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../title.h"

extern "C" {
uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h);  // runtime/nvn/vulkan/imgui_glue.cpp
void vk_imgui_texture_free(uint64_t id);
}

namespace reluxe {
static const float PI = 3.14159265f;
static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static float step01(float a, float b, float x) { x = clamp01((x - a) / (b - a)); return x * x * (3 - 2 * x); }
static float mix(float a, float b, float f) { return a + (b - a) * f; }
static float rnd(unsigned n) {  // 0 - 1, the same each time
    n = (n ^ 61) ^ (n >> 16), n *= 9, n ^= n >> 4, n *= 0x27d4eb2d, n ^= n >> 15;
    return (float)(n & 0xFFFFFF) / 16777216.0f;
}
static ImU32 rgba(float r, float g, float b, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a)); }

// ------------------------------------------------------------------ the painted pictures
struct Px { float r, g, b, a; };
enum { T_CLOUD, T_BLOCK, T_USED, T_DOT, T_COUNT };
static uint64_t g_tex[T_COUNT];

template <typename F> static uint64_t paint(int n, F f) {  // f(x, y): x, y from -1 to 1, y down; 3 x 3 samples a pixel
    std::vector<uint8_t> px((size_t)n * n * 4);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            float r = 0, g = 0, b = 0, a = 0;
            for (int k = 0; k < 9; k++) {
                Px p = f(((x + (k % 3 + 0.5f) / 3) / n) * 2 - 1, ((y + (k / 3 + 0.5f) / 3) / n) * 2 - 1);
                r += p.r * p.a, g += p.g * p.a, b += p.b * p.a, a += p.a;
            }
            uint8_t *o = &px[((size_t)y * n + x) * 4];
            if (a > 0) r /= a, g /= a, b /= a;
            o[0] = (uint8_t)(clamp01(r) * 255 + 0.5f), o[1] = (uint8_t)(clamp01(g) * 255 + 0.5f);
            o[2] = (uint8_t)(clamp01(b) * 255 + 0.5f), o[3] = (uint8_t)(clamp01(a / 9) * 255 + 0.5f);
        }
    return vk_imgui_texture_rgba(px.data(), n, n);
}

// A cloud as the game draws its sky's: round puffs in a row on a flat bottom, white, a pale blue shade underneath
static Px cloud(float x, float y) {
    static const float puff[5][3] = {{-0.55f, 0.18f, 0.36f}, {-0.18f, -0.05f, 0.48f}, {0.24f, 0.02f, 0.42f},
                                     {0.58f, 0.20f, 0.32f}, {0.0f, 0.26f, 0.40f}};
    float in = -1;
    for (auto &p : puff) {
        float d = p[2] - sqrtf((x - p[0]) * (x - p[0]) + (y - p[1]) * (y - p[1]));
        if (d > in) in = d;
    }
    float flat = 0.50f - y;  // (the flat bottom)
    if (flat < in) in = flat;
    if (in <= 0) return {1, 1, 1, 0};
    float shade = step01(0.0f, 0.45f, y + 0.05f);
    return {mix(1.0f, 0.80f, shade), mix(1.0f, 0.90f, shade), 1.0f, step01(0.0f, 0.02f, in)};
}

// A "?" block: rounded yellow square with its four rivets, a white question mark with its dark shadow; used: brown and
// plain (no game files yet)
static float qmark(float x, float y) {  // inside the question mark (x, y: -1 - 1 in the block)
    float r = sqrtf(x * x + (y + 0.22f) * (y + 0.22f));
    bool hook = r > 0.20f && r < 0.40f && !(x < -0.05f && y > -0.22f) && !(y > 0.0f && x < 0.08f && x > -0.3f);
    bool stem = fabsf(x - 0.06f) < 0.10f && y > 0.0f && y < 0.20f;
    bool dot = sqrtf((x - 0.06f) * (x - 0.06f) + (y - 0.38f) * (y - 0.38f)) < 0.11f;
    return hook || stem || dot ? 1.0f : 0.0f;
}
static Px block_px(float x, float y, bool used) {
    float ax = fabsf(x), ay = fabsf(y), m = fmaxf(ax, ay);
    float corner = sqrtf(fmaxf(ax - 0.80f, 0) * fmaxf(ax - 0.80f, 0) + fmaxf(ay - 0.80f, 0) * fmaxf(ay - 0.80f, 0));
    if (m > 0.98f || corner > 0.16f) return {0, 0, 0, 0};
    bool edge = m > 0.88f || corner > 0.08f;
    if (edge) return used ? Px{0.30f, 0.17f, 0.08f, 1} : Px{0.62f, 0.33f, 0.02f, 1};
    float shade = 0.5f + 0.5f * (-x - y) * 0.5f;  // (lit from the upper left)
    Px c = used ? Px{mix(0.55f, 0.72f, shade), mix(0.33f, 0.45f, shade), mix(0.16f, 0.25f, shade), 1}
                : Px{mix(0.96f, 1.0f, shade), mix(0.62f, 0.82f, shade), mix(0.02f, 0.10f, shade), 1};
    for (int i = 0; i < 4; i++) {  // rivets
        float rx = (i & 1 ? 0.66f : -0.66f), ry = (i & 2 ? 0.66f : -0.66f);
        if ((x - rx) * (x - rx) + (y - ry) * (y - ry) < 0.075f * 0.075f) return used ? Px{0.30f, 0.17f, 0.08f, 1} : Px{0.55f, 0.30f, 0.02f, 1};
    }
    if (used) return c;
    if (qmark(x - 0.05f, y - 0.06f) > 0) return {0.58f, 0.30f, 0.02f, 1};  // (its shadow)
    if (qmark(x, y) > 0) return {1, 1, 1, 1};
    return c;
}
static Px block(float x, float y) { return block_px(x, y, false); }
static Px used(float x, float y) { return block_px(x, y, true); }
static Px dot(float x, float y) {
    float r = clamp01(1 - sqrtf(x * x + y * y));
    return {1, 1, 1, r * r * (3 - 2 * r)};
}

// a picture centered on c, r half its side (or rx, ry half its width, height)
static void sprite(ImDrawList *dl, int t, ImVec2 c, float rx, float ry, ImU32 col) {
    dl->AddImage((ImTextureID)g_tex[t], ImVec2(c.x - rx, c.y - ry), ImVec2(c.x + rx, c.y + ry), ImVec2(0, 0), ImVec2(1, 1), col);
}

static double g_t0;  // the start screen's first frame

// ------------------------------------------------------------------ the name
// RELUXE in the game's lettering: thick white letters, a dark outline round them and a deeper shadow below
static void outlined(ImDrawList *dl, ImFont *font, float size, ImVec2 p, const char *t, ImU32 fill, float alpha) {
    float e = size * 0.075f;
    for (int i = 0; i < 16; i++) {
        float a = i * 2 * PI / 16;
        dl->AddText(font, size, ImVec2(p.x + cosf(a) * e, p.y + sinf(a) * e + e * 0.9f), rgba(0.10f, 0.06f, 0.20f, 0.85f * alpha), t);
    }
    for (int i = 0; i < 16; i++) {
        float a = i * 2 * PI / 16;
        dl->AddText(font, size, ImVec2(p.x + cosf(a) * e, p.y + sinf(a) * e), rgba(0.06f, 0.05f, 0.12f, alpha), t);
    }
    dl->AddText(font, size, p, fill, t);
}

float logo(ImDrawList *dl, ImVec2 c, float h) {
    ImFont *font = ImGui::GetFont();
    const char *t = "RELUXE";
    float size = h, w = font->CalcTextSizeA(size, FLT_MAX, 0, t).x;
    float t1 = (float)(ImGui::GetTime() - g_t0);
    float in = step01(0.0f, 0.5f, t1), bob = sinf(t1 * 1.6f) * h * 0.02f;
    ImVec2 p(c.x - w * 0.5f, c.y - size * 0.5f + bob + (1 - in) * h * 0.4f);
    int v0 = dl->VtxBuffer.Size;
    outlined(dl, font, size, p, t, rgba(1, 1, 1, in), in);
    // (the white letters shade a little to a warm cream at their foot, as the game's logo does)
    float y0 = p.y + size * 0.35f, y1 = p.y + size * 0.85f;
    for (int i = v0; i < dl->VtxBuffer.Size; i++) {
        ImDrawVert &v = dl->VtxBuffer[i];
        if ((v.col & 0x00FFFFFF) != 0x00FFFFFF) continue;  // (the outline keeps its color)
        float f = clamp01((v.pos.y - y0) / (y1 - y0));
        v.col = rgba(1.0f, mix(1.0f, 0.90f, f), mix(1.0f, 0.62f, f), in);
    }
    return w;
}

// ------------------------------------------------------------------ the game's card
void bubble(ImDrawList *dl, ImVec2 c, float r, int title, Stage stage, float lit) {
    (void)title;
    float t = (float)(ImGui::GetTime() - g_t0);
    float k = r / 100;
    // the white card the game's menus have: rounded, a gray edge, a soft shadow
    ImVec2 a(c.x - r, c.y - r), b(c.x + r, c.y + r);
    dl->AddRectFilled(ImVec2(a.x + 6 * k, a.y + 10 * k), ImVec2(b.x + 6 * k, b.y + 10 * k), rgba(0.05f, 0.10f, 0.30f, 0.28f), 22 * k);
    dl->AddRectFilled(a, b, rgba(1, 1, 1, 0.97f), 22 * k);
    dl->AddRect(a, b, rgba(0.70f, 0.76f, 0.86f, 1), 22 * k, 0, 3 * k);
    // the block, bobbing as it does when it's the one picked; brown and plain until the game's files are there
    float bob = lit > 0 ? -fabsf(sinf(t * 3.2f)) * 8 * k * lit : 0;
    float s = r * 0.58f;
    if (stage == FLOWER && lit > 0) {  // (ready: a glow round it)
        float g = 0.6f + 0.4f * sinf(t * 3.0f);
        sprite(dl, T_DOT, ImVec2(c.x, c.y + bob), s * 1.9f, s * 1.9f, rgba(1.0f, 0.86f, 0.30f, 0.45f * g * lit));
    }
    sprite(dl, stage == LEAF ? T_USED : T_BLOCK, ImVec2(c.x, c.y + bob), s, s, rgba(1, 1, 1, stage == BUD ? 0.80f : 1));
    // the picked one's yellow corner marks, as the game's menus have them
    if (lit > 0) {
        float m = 10 * k + 4 * k * sinf(t * 5) * lit, len = 26 * k, th = 7 * k;
        ImU32 y = rgba(1.0f, 0.80f, 0.05f, lit), o = rgba(0.55f, 0.32f, 0.02f, lit);
        for (int i = 0; i < 4; i++) {
            float sx = i & 1 ? 1.0f : -1.0f, sy = i & 2 ? 1.0f : -1.0f;
            ImVec2 p(c.x + sx * (r + m), c.y + sy * (r + m));
            ImVec2 pts[3] = {ImVec2(p.x, p.y - sy * len), p, ImVec2(p.x - sx * len, p.y)};
            dl->AddPolyline(pts, 3, o, ImDrawFlags_None, th + 3 * k);
            dl->AddPolyline(pts, 3, y, ImDrawFlags_None, th);
        }
    }
}

// ------------------------------------------------------------------ the backdrop
void load_ground(int title) { (void)title; }  // (nothing of the game's own: the sky and hills are drawn here)
void upload() {}

// The sky: deep blue at the top to a pale horizon; clouds drifting by at three depths; three rows of rolling hills,
// the nearest greenest, each hill with a pale top and darker stripes, as in the game's grasslands
void backdrop(ImDrawList *dl, ImVec2 ds, int title) {
    (void)title;
    float t = (float)(ImGui::GetTime() - g_t0), k = ds.y / 900;
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ds, rgba(0.15f, 0.45f, 0.95f, 1), rgba(0.15f, 0.45f, 0.95f, 1),
                                rgba(0.62f, 0.85f, 1.0f, 1), rgba(0.62f, 0.85f, 1.0f, 1));
    for (int layer = 0; layer < 3; layer++)
        for (int i = 0; i < 6; i++) {
            unsigned n = (unsigned)(layer * 31 + i * 7 + 5);
            float speed = (6 + layer * 7) * k, w = mix(120, 240, rnd(n)) * k * (0.6f + 0.25f * layer);
            float span = ds.x + w * 2, x = fmodf(rnd(n + 1) * span + t * speed, span) - w;
            float y = mix(0.06f, 0.42f, rnd(n + 2)) * ds.y * (1 - 0.18f * layer);
            sprite(dl, T_CLOUD, ImVec2(x, y), w, w * 0.62f, rgba(1, 1, 1, mix(0.55f, 0.95f, layer / 2.0f)));
        }
    static const struct { float base, height, width, r, g, b; } rows[3] = {
        {0.80f, 0.10f, 0.24f, 0.36f, 0.72f, 0.50f}, {0.87f, 0.08f, 0.18f, 0.27f, 0.72f, 0.34f}, {0.94f, 0.07f, 0.14f, 0.22f, 0.78f, 0.22f}};
    for (int row = 0; row < 3; row++) {
        const auto &h = rows[row];
        float w = h.width * ds.x, drift = fmodf(t * (3 + row * 4) * k, w);
        int n = (int)(ds.x / w) + 3;
        for (int i = -1; i < n; i++) {
            float cx = i * w - drift + rnd(row * 17 + i + 40) * w * 0.3f, hh = h.height * ds.y * mix(0.75f, 1.15f, rnd(row * 13 + i + 9));
            float top = h.base * ds.y - hh, bottom = ds.y + 4;
            ImU32 fill = rgba(h.r, h.g, h.b, 1), dark = rgba(h.r * 0.72f, h.g * 0.80f, h.b * 0.72f, 1);
            dl->AddRectFilled(ImVec2(cx - w * 0.55f, top + w * 0.5f), ImVec2(cx + w * 0.55f, bottom), fill);
            dl->AddCircleFilled(ImVec2(cx, top + w * 0.55f), w * 0.55f, fill, 48);
            dl->AddCircle(ImVec2(cx, top + w * 0.55f), w * 0.55f, dark, 48, 3 * k);
            for (int s = 0; s < 3; s++) {  // (the stripes of shade down a hill's side)
                float sx = cx - w * 0.30f + s * w * 0.30f;
                dl->AddLine(ImVec2(sx, top + w * 0.30f + s * 6 * k), ImVec2(sx + w * 0.05f, bottom), rgba(h.r * 0.85f, h.g * 0.90f, h.b * 0.85f, 0.7f), 8 * k);
            }
            dl->AddCircleFilled(ImVec2(cx - w * 0.20f, top + w * 0.22f), w * 0.06f, rgba(1, 1, 1, 0.14f), 24);  // (its pale top)
        }
    }
    dl->AddRectFilledMultiColor(ImVec2(0, ds.y * 0.9f), ds, rgba(0.10f, 0.35f, 0.10f, 0), rgba(0.10f, 0.35f, 0.10f, 0),
                                rgba(0.08f, 0.25f, 0.08f, 0.55f), rgba(0.08f, 0.25f, 0.08f, 0.55f));
}

// ------------------------------------------------------------------ words and pills
// Text as the game's menus put it on the sky: white with a dark outline (lit: a warm yellow, as a picked item's)
void glass_text(ImDrawList *dl, ImFont *font, float size, ImVec2 p, const char *t, float lit, float alpha) {
    float e = size * 0.07f;
    for (int i = 0; i < 12; i++) {
        float a = i * 2 * PI / 12;
        dl->AddText(font, size, ImVec2(p.x + cosf(a) * e, p.y + sinf(a) * e + e * 0.4f), rgba(0.06f, 0.08f, 0.20f, 0.85f * alpha), t);
    }
    dl->AddText(font, size, p, rgba(1.0f, mix(1.0f, 0.88f, lit), mix(1.0f, 0.30f, lit), alpha), t);
}

// A button as the game's map has them (Menu, Map View, Items): a red pill with a paler top and a white edge, white
// words on it; the picked one brighter, its edge yellow
void glass_pill(ImDrawList *dl, ImVec2 a, ImVec2 b, float lit, float k) {
    float r = (b.y - a.y) * 0.5f;
    dl->AddRectFilled(ImVec2(a.x + 2 * k, a.y + 4 * k), ImVec2(b.x + 2 * k, b.y + 5 * k), rgba(0.05f, 0.08f, 0.25f, 0.30f), r);
    dl->AddRectFilled(a, b, rgba(mix(0.80f, 0.95f, lit), mix(0.10f, 0.20f, lit), mix(0.09f, 0.12f, lit), 0.96f), r);
    dl->AddRectFilled(ImVec2(a.x + r * 0.5f, a.y + 2 * k), ImVec2(b.x - r * 0.5f, a.y + r * 0.8f), rgba(1, 1, 1, 0.18f + 0.08f * lit), r * 0.42f);
    dl->AddRect(a, b, lit > 0 ? rgba(1.0f, 0.84f, 0.10f, 1) : rgba(1, 1, 1, 0.92f), r, 0, mix(2.2f, 3.6f, lit) * k);
}

void start() {
    if (!g_tex[T_CLOUD]) {
        g_tex[T_CLOUD] = paint(256, cloud), g_tex[T_BLOCK] = paint(256, block), g_tex[T_USED] = paint(256, used);
        g_tex[T_DOT] = paint(96, dot);
    }
    g_t0 = ImGui::GetTime();
}

void finish() {
    for (auto &t : g_tex) vk_imgui_texture_free(t), t = 0;
}
}  // namespace reluxe
