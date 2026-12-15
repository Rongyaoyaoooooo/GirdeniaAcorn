// The start screen's pictures (liftoff_ui.h). The flowers, leaves, buds and bubbles are painted here, once, into
// textures; only the grounds are the games': a picture of each one's title screen, read from the player's own files
// (romfs data/texture_replace/*.har + .hix - PNGs one after another, and an index by the hash of the texture each
// stands in for). Nothing of the games ships with Liftoff.
#include "liftoff_ui.h"

#include <SDL3/SDL.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "../title.h"

extern "C" {
uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h);  // runtime/nvn/vulkan/imgui_glue.cpp
void vk_imgui_texture_free(uint64_t id);
}

namespace liftoff {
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
enum { T_PETALS, T_EYE, T_LEAF, T_MAPLE, T_BUD, T_GLASS, T_DOT, T_COUNT };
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

static Px petals(float x, float y) {  // five round petals, each with its own dark edge
    float r = sqrtf(x * x + y * y), best = 9, second = 9;
    for (int k = 0; k < 5; k++) {
        float a = -PI / 2 + k * 2 * PI / 5, u = x * cosf(a) + y * sinf(a), v = -x * sinf(a) + y * cosf(a);
        float e = sqrtf((u - 0.50f) * (u - 0.50f) / (0.39f * 0.39f) + v * v / (0.335f * 0.335f)), d = (e - 1) * 0.35f;
        if (d < best) second = best, best = d;
        else if (d < second) second = d;
    }
    if (r < 0.2f) best = fminf(best, r - 0.2f);
    if (best > 0.075f) return {0, 0, 0, 0};
    if (best > 0) return {0.05f, 0.07f, 0.05f, 1};
    float s = mix(0.74f, 1.0f, step01(0.16f, 0.62f, r));          // (shaded toward the middle)
    s *= 1 - 0.30f * step01(0.05f, 0.0f, fabsf(second - best)) * (second < 0.02f ? 1.0f : 0.0f);  // (where two meet)
    s *= 1 - 0.10f * step01(0.10f, 0.0f, -best);                  // (rounded over at the edge)
    return {s, s, s * 0.985f, 1};
}
static Px eye(float x, float y) {  // the flower's yellow middle (over petals, at the same size)
    float r = sqrtf(x * x + y * y) / 0.235f;
    if (r > 1.16f) return {0, 0, 0, 0};
    if (r > 1) return {0.42f, 0.24f, 0.02f, 1};
    float hi = step01(0.55f, 0.0f, hypotf(x + 0.07f, y + 0.08f) / 0.235f);
    return {mix(0.98f, 1, hi), mix(0.70f, 0.95f, (1 - r) * 0.7f + hi * 0.5f), mix(0.04f, 0.55f, hi * 0.8f), 1};
}
static Px leaf(float x, float y) {  // a leaf on its stem, the tip up; gray, for a color of its own
    float t = (0.95f - y) / 1.80f;                                // 0 at the stem, 1 at the tip
    float bend = 0.10f * sinf(t * PI), px = x - bend;
    float w = t > 0.10f && t < 1 ? 0.50f * powf(sinf(PI * powf((t - 0.10f) / 0.90f, 0.82f)), 0.85f) : 0;
    float d = fabsf(px) - w;
    bool stem = fabsf(px) < 0.028f && t > -0.02f && t < 0.2f;
    if (d > 0.035f && !stem) return {0, 0, 0, 0};
    if (d > 0 && !stem) return {0.16f, 0.16f, 0.16f, 1};
    float rib = step01(0.028f, 0.008f, fabsf(px)), side = fabsf(px);
    float v = fmodf(t * 7.5f - side * 2.6f + 8, 1);               // (the side veins, slanting up from the rib)
    float vein = step01(0.10f, 0.02f, fabsf(v - 0.5f)) * step01(0.02f, 0.08f, side) * 0.35f;
    float s = mix(0.66f, 0.92f, px > 0 ? 0.25f : 0.9f) - 0.12f * step01(0.12f, 0, -d) + 0.22f * rib + 0.16f * vein;
    return {s, s, s, 1};
}
static Px maple(float x, float y) {  // a maple leaf: seven pointed lobes; gray
    float r = sqrtf(x * x + (y + 0.08f) * (y + 0.08f)), a = atan2f(x, -(y + 0.08f)), reach = 0;
    static const struct { float a, len, w; } lobe[7] = {{0, 0.90f, 0.30f}, {0.72f, 0.84f, 0.27f}, {-0.72f, 0.84f, 0.27f},
                                                        {1.42f, 0.70f, 0.25f}, {-1.42f, 0.70f, 0.25f}, {2.15f, 0.42f, 0.26f},
                                                        {-2.15f, 0.42f, 0.26f}};
    float rib = 9;
    for (const auto &l : lobe) {
        float da = a - l.a;
        while (da > PI) da -= 2 * PI;
        while (da < -PI) da += 2 * PI;
        float k = fabsf(da) / l.w;
        if (k < 1.6f) reach = fmaxf(reach, l.len * powf(clamp01(1 - k / 1.6f), 0.78f));
        if (fabsf(da) < 1 && r < l.len * 0.9f) rib = fminf(rib, fabsf(sinf(da)) * r);
    }
    reach = fmaxf(reach, 0.20f);
    bool stem = fabsf(x - 0.06f * (y - 0.1f)) < 0.022f && y > 0 && y < 0.92f;
    if (r > reach + 0.03f && !stem) return {0, 0, 0, 0};
    float s = mix(0.95f, 0.70f, r) + 0.16f * step01(0.022f, 0.004f, rib) - 0.18f * step01(0.10f, 0, reach - r);
    if (stem && r > reach) s = 0.6f;
    return {s, s, s, 1};
}
static Px bud(float x, float y) {  // a bud about to open: pale petals folded to a point, out of a green cup
    float t = (0.80f - y) / 1.62f;
    float w = t > 0 && t < 1 ? 0.60f * powf(sinf(PI * powf(t, 0.62f)), 0.80f) : 0, d = fabsf(x) - w;
    bool stem = fabsf(x) < 0.045f && y > 0.7f && y < 0.98f;
    if (d > 0.055f && !stem) return {0, 0, 0, 0};
    if (d > 0 || (stem && d > 0)) return stem ? Px{0.22f, 0.44f, 0.10f, 1} : Px{0.05f, 0.09f, 0.04f, 1};
    float cup = 0.26f + 0.16f * fabsf(sinf(x * 7.5f));
    float round = 1 - 0.28f * step01(0.2f, 0, -d);
    if (t < cup) return {0.34f * round, 0.66f * round, 0.16f * round, 1};
    float fold = 1 - 0.16f * step01(0.05f, 0.0f, fabsf(x - 0.22f * (1 - t)));
    float g = step01(1.0f, 0.62f, t);  // (greener toward the tip)
    return {mix(0.72f, 0.97f, g) * round * fold, mix(0.92f, 0.99f, g) * round * fold, mix(0.56f, 0.93f, g) * round * fold, 1};
}
static Px glass(float x, float y) {  // a glass bubble: a bright rim, heavier below, and a light in its upper left
    float r = sqrtf(x * x + y * y) / 0.96f;
    if (r > 1) return {1, 1, 1, 0};
    float rim = powf(r, 7) * step01(1.0f, 0.955f, r), low = step01(-0.1f, 0.95f, y) * powf(r, 3.2f) * step01(1, 0.93f, r);
    float hi = step01(0.215f, 0.10f, hypotf((x + 0.40f) * 0.94f + (y + 0.47f) * 0.20f, (y + 0.47f) * 1.12f));
    float hi2 = step01(0.09f, 0.0f, hypotf(x - 0.46f, y - 0.56f)) * 0.5f;
    float a = 0.05f + 0.62f * rim + 0.40f * low + 0.95f * hi + hi2;
    return {1, 1, 1, clamp01(a)};
}
static Px dot(float x, float y) {
    float r = clamp01(1 - sqrtf(x * x + y * y));
    return {1, 1, 1, r * r * (3 - 2 * r)};
}

// a picture centered on c, r half its side, turned by a
static void sprite(ImDrawList *dl, int t, ImVec2 c, float r, float a, ImU32 col) {
    float ca = cosf(a) * r, sa = sinf(a) * r;
    dl->AddImageQuad((ImTextureID)g_tex[t], ImVec2(c.x - ca + sa, c.y - sa - ca), ImVec2(c.x + ca + sa, c.y + sa - ca),
                     ImVec2(c.x + ca - sa, c.y + sa + ca), ImVec2(c.x - ca - sa, c.y - sa + ca), ImVec2(0, 0), ImVec2(1, 0),
                     ImVec2(1, 1), ImVec2(0, 1), col);
}

// ------------------------------------------------------------------ letters of flowers
// Each character as strokes (points along lines and arcs, 1 high), and the flowers set along them in two rows, a
// little out of line and of different sizes, as if planted
typedef std::vector<ImVec2> Line;
static Line arc(float cx, float cy, float rx, float ry, float a0, float a1) {
    Line l;
    for (int i = 0; i <= 24; i++) {
        float a = (a0 + (a1 - a0) * i / 24) * PI / 180;
        l.push_back(ImVec2(cx + rx * cosf(a), cy + ry * sinf(a)));
    }
    return l;
}
static void add(Line &l, const Line &more) { l.insert(l.end(), more.begin(), more.end()); }
static std::vector<Line> strokes(char ch, float *w) {
    std::vector<Line> s;
    switch (ch) {
    case 'L': s = {{{0, 0}, {0, 1}, {0.50f, 1}}}, *w = 0.50f; break;
    case 'I': s = {{{0.04f, 0}, {0.04f, 1}}}, *w = 0.12f; break;
    case 'F': s = {{{0.50f, 0}, {0, 0}, {0, 1}}, {{0.13f, 0.48f}, {0.42f, 0.48f}}}, *w = 0.50f; break;
    case 'T': s = {{{0, 0}, {0.64f, 0}}, {{0.32f, 0.13f}, {0.32f, 1}}}, *w = 0.64f; break;
    case 'O': s = {arc(0.40f, 0.5f, 0.40f, 0.5f, -90, 262)}, *w = 0.80f; break;
    case '1': s = {{{0.23f, 0}, {0.23f, 1}}, {{0.02f, 0.17f}, {0.13f, 0.08f}}, {{0, 1}, {0.46f, 1}}}, *w = 0.46f; break;
    case '2': {
        Line b = arc(0.30f, 0.29f, 0.30f, 0.29f, -165, 38);
        b.push_back({0.0f, 1.0f}), b.push_back({0.62f, 1.0f});
        s = {b}, *w = 0.62f;
        break;
    }
    default: {  // '3'
        Line b = arc(0.27f, 0.26f, 0.30f, 0.26f, -160, 90), c = arc(0.27f, 0.74f, 0.34f, 0.26f, -90, 160);
        s = {b, c}, *w = 0.61f;
    }
    }
    return s;
}

struct Spot { float x, y, r, turn, phase, at; };  // (in heights of the word; at: when it opens, 0 - 1)
struct Word { std::vector<Spot> spots; float w; };
static Word plant(const char *text, float gap, float step, float row, float size) {
    Word out = {{}, 0};
    float x0 = 0;
    unsigned seed = 7;
    for (const char *c = text; *c; c++) {
        float w = 0;
        for (const Line &l : strokes(*c, &w)) {
            float len = 0, next = 0;
            int n = 0;
            for (size_t i = 0; i + 1 < l.size(); i++) {
                float dx = l[i + 1].x - l[i].x, dy = l[i + 1].y - l[i].y, d = hypotf(dx, dy);
                if (d < 1e-5f) continue;
                for (; next <= len + d + 1e-4f; next += step, n++) {
                    float f = clamp01((next - len) / d), side = n & 1 ? row : -row;
                    seed += 11;
                    side += (rnd(seed) - 0.5f) * row * 0.5f;
                    Spot s;
                    s.x = x0 + l[i].x + dx * f - dy / d * side + (rnd(seed + 1) - 0.5f) * step * 0.3f;
                    s.y = l[i].y + dy * f + dx / d * side + (rnd(seed + 2) - 0.5f) * step * 0.3f;
                    s.r = size * (0.86f + 0.30f * rnd(seed + 3));
                    s.turn = rnd(seed + 4) * 2 * PI, s.phase = rnd(seed + 5) * 2 * PI;
                    s.at = 0;
                    out.spots.push_back(s);
                }
                len += d;
            }
        }
        x0 += w + (c[1] ? gap : 0);
    }
    out.w = x0;
    for (size_t i = 0; i < out.spots.size(); i++)  // (they open from the left, not quite in order)
        out.spots[i].at = clamp01(out.spots[i].x / fmaxf(x0, 0.1f) * 0.8f + 0.2f * rnd((unsigned)i * 31 + 5));
    return out;
}

static double g_t0;  // the start screen's first frame
static float opened(float at, float start, float span) {  // how far a flower is out: it springs a little past its size
    float t = (float)(ImGui::GetTime() - g_t0) - start - at * span, x = clamp01(t / 0.42f);
    if (x >= 1) return 1;
    float y = x - 1;
    return 1 + 2.4f * y * y * y + 1.4f * y * y;
}

// the word's plants, each one of a stage, in a color
static void draw_word(ImDrawList *dl, const Word &w, ImVec2 c, float h, Stage stage, const ImVec4 &tint, float start,
                      float span, float alpha) {
    ImVec2 o(c.x - w.w * h * 0.5f, c.y - h * 0.5f);
    float t = (float)ImGui::GetTime();
    for (const Spot &s : w.spots) {  // (their shadows on the ground, under all of them)
        float k = opened(s.at, start, span) * s.r * h;
        if (k <= 0) continue;
        sprite(dl, T_DOT, ImVec2(o.x + s.x * h + k * 0.20f, o.y + s.y * h + k * 0.50f), k * 1.75f, 0, rgba(0, 0, 0, 0.55f * alpha));
    }
    ImU32 col = rgba(tint.x, tint.y, tint.z, alpha), white = rgba(1, 1, 1, alpha);
    for (const Spot &s : w.spots) {
        float k = opened(s.at, start, span) * s.r * h, sway = 0.07f * sinf(t * 1.3f + s.phase);
        if (k <= 0) continue;
        ImVec2 p(o.x + s.x * h + k * 0.10f * sinf(t * 0.9f + s.phase * 2), o.y + s.y * h);
        if (stage == FLOWER) {
            sprite(dl, T_PETALS, p, k, s.turn + sway, col);
            sprite(dl, T_EYE, p, k, 0, white);
        } else if (stage == BUD) {
            sprite(dl, T_BUD, p, k * 1.05f, (s.phase - PI) * 0.18f + sway, white);
        } else {
            sprite(dl, T_LEAF, p, k * 1.2f, (s.phase - PI) * 0.5f + sway, rgba(0.42f + 0.16f * sinf(s.phase), 0.74f, 0.24f, alpha));
        }
    }
}

float logo(ImDrawList *dl, ImVec2 c, float h) {
    static const Word w = plant("LIFTOFF", 0.33f, 0.066f, 0.062f, 0.100f);
    sprite(dl, T_DOT, c, h * 2.6f, 0, rgba(0, 0, 0, 0.30f));  // (the ground a little darker behind it)
    draw_word(dl, w, c, h, FLOWER, ImVec4(1, 1, 1, 1), 0.15f, 1.0f, 1);
    return w.w * h;
}

void bubble(ImDrawList *dl, ImVec2 c, float r, int title, Stage stage, float lit) {
    static const Word num[] = {plant("1", 0, 0.118f, 0.016f, 0.128f), plant("2", 0, 0.118f, 0.016f, 0.128f),
                               plant("3", 0, 0.118f, 0.016f, 0.128f)};
    // (the number's flowers: red for 1, the title screen's purple for 2)
    static const ImVec4 tint[] = {ImVec4(1.0f, 0.42f, 0.34f, 1), ImVec4(0.86f, 0.42f, 0.98f, 1), ImVec4(1.0f, 0.62f, 0.80f, 1)};
    float t = (float)ImGui::GetTime(), k = clamp01((float)(t - g_t0) / 0.6f);
    r *= (1 + 0.10f * lit) * (0.6f + 0.4f * k * (2 - k));
    c.y -= (4 + 3 * sinf(t * 1.7f + title * 1.9f)) * r / 100 * (0.4f + lit);
    float dim = 0.62f + 0.38f * lit;
    sprite(dl, T_DOT, ImVec2(c.x, c.y + r * 1.18f), r * 0.95f, 0, rgba(0, 0, 0, 0.42f));
    if (lit > 0.01f) sprite(dl, T_DOT, c, r * 1.75f, 0, rgba(0.80f, 1.0f, 0.55f, 0.34f * lit));
    dl->AddCircleFilled(c, r * 0.95f, rgba(0.02f, 0.07f, 0.10f, 0.42f + 0.10f * lit), 64);
    draw_word(dl, num[title % 3], c, r * 1.02f, stage, tint[title % 3], 0.5f + 0.12f * title, 0.5f, dim);
    sprite(dl, T_GLASS, c, r, 0, rgba(0.93f + 0.07f * lit, 1, 0.97f, (0.70f + 0.30f * lit) * k));
    if (lit > 0.01f) {  // (the selected one: a ring of light, breathing)
        float g = 0.75f + 0.25f * sinf(t * 3.2f);
        dl->AddCircle(c, r * 1.02f, rgba(0.85f, 1, 0.60f, 0.85f * lit * g), 72, r * 0.030f);
        dl->AddCircle(c, r * 1.06f, rgba(0.75f, 1, 0.45f, 0.30f * lit * g), 72, r * 0.040f);
    }
}

// ------------------------------------------------------------------ the ground
// Liftoff 1: the leaves around Pikmin 1's title; Liftoff 2: the maple leaves of Pikmin 2's
static const struct { const char *file; uint64_t hash; ImVec4 uv; } k_ground[TITLE_COUNT] = {  // (TITLE_PIKMIN1, 2)
    {"title", 0x6b81712e99a8f2d0ull, ImVec4(0.04f, 0.08f, 0.96f, 0.90f)},
    {"Title", 0xd26f0399716387b0ull, ImVec4(0.06f, 0.13f, 0.95f, 0.93f)},
};
static struct { uint64_t id; int w, h; std::vector<uint8_t> px; std::atomic<int> state; } g_ground[TITLE_COUNT];
static std::thread g_readers[TITLE_COUNT];  // (state: 0 not asked, 1 being read, 2 read, 3 on the GPU or not there)

static std::vector<uint8_t> har_file(const std::string &base, uint64_t hash) {
    std::vector<uint8_t> png;
    FILE *ix = fopen((base + ".hix").c_str(), "rb"), *ar = fopen((base + ".har").c_str(), "rb");
    uint8_t h[8];
    if (ix && ar && fread(h, 1, 8, ix) == 8 && !memcmp(h, "HIDX", 4)) {
        uint32_t n;
        memcpy(&n, h + 4, 4);
        for (uint8_t e[17]; n-- && fread(e, 1, sizeof e, ix) == sizeof e;) {  // (hash, a byte, offset, size)
            uint64_t k;
            uint32_t off, size;
            memcpy(&k, e, 8), memcpy(&off, e + 9, 4), memcpy(&size, e + 13, 4);
            if (k != hash || size > (64u << 20)) continue;
            png.resize(size);
            if (fseek(ar, 12 + (long)off, SEEK_SET) || fread(png.data(), 1, size, ar) != size) png.clear();
            break;
        }
    }
    if (ix) fclose(ix);
    if (ar) fclose(ar);
    return png;
}

void load_ground(int i) {
    if (i < 0 || i >= TITLE_COUNT || g_ground[i].state || getenv("LARECOMP_NO_GAME_ART")) return;  // (test: none set up)
    if (!k_ground[i].file) { g_ground[i].state = 3; return; }  // (none known: Liftoff 3)
    g_ground[i].state = 1;
    std::string base = std::string(title_root(i)) + "/romfs/data/texture_replace/" + k_ground[i].file;
    if (g_readers[i].joinable()) g_readers[i].join();
    g_readers[i] = std::thread([i, base] {
        std::vector<uint8_t> png = har_file(base, k_ground[i].hash);
        SDL_Surface *s = png.empty() ? NULL : SDL_LoadPNG_IO(SDL_IOFromConstMem(png.data(), png.size()), true);
        SDL_Surface *c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888) : NULL;  // (R, G, B, A bytes)
        if (c) {
            g_ground[i].w = c->w, g_ground[i].h = c->h;
            g_ground[i].px.resize((size_t)c->w * c->h * 4);
            for (int y = 0; y < c->h; y++)
                memcpy(&g_ground[i].px[(size_t)y * c->w * 4], (uint8_t *)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
        } else fprintf(stderr, "[launcher] %s's title picture isn't in its files (%s.har): drawn leaves instead\n", k_titles[i].name, base.c_str());
        SDL_DestroySurface(c), SDL_DestroySurface(s);
        g_ground[i].state = 2;
    });
}

void upload() {
    for (int i = 0; i < TITLE_COUNT; i++)
        if (g_ground[i].state == 2) {
            if (!g_ground[i].px.empty()) g_ground[i].id = vk_imgui_texture_rgba(g_ground[i].px.data(), g_ground[i].w, g_ground[i].h);
            std::vector<uint8_t>().swap(g_ground[i].px);
            g_ground[i].state = 3;
        }
}

static ImU32 season(int title, float k, float light, float a) {  // a leaf's color: k 0 - 1 picks it
    if (title == TITLE_PIKMIN1) return rgba(mix(0.16f, 0.50f, k) * light, mix(0.42f, 0.78f, k) * light, mix(0.10f, 0.22f, k) * light, a);
    static const ImVec4 c[4] = {{0.78f, 0.13f, 0.12f, 1}, {0.90f, 0.36f, 0.12f, 1}, {0.92f, 0.66f, 0.18f, 1}, {0.56f, 0.10f, 0.12f, 1}};
    const ImVec4 &v = c[(int)(k * 3.99f)];
    return rgba(v.x * light, v.y * light, v.z * light, a);
}

static void one_ground(ImDrawList *dl, ImVec2 ds, int i, float a) {
    bool green = i == TITLE_PIKMIN1;
    float t = (float)ImGui::GetTime();
    ImU32 soil0 = green ? rgba(0.10f, 0.12f, 0.06f, a) : rgba(0.19f, 0.11f, 0.06f, a);
    ImU32 soil1 = green ? rgba(0.05f, 0.07f, 0.03f, a) : rgba(0.10f, 0.05f, 0.03f, a);
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ds, soil0, soil0, soil1, soil1);
    sprite(dl, T_DOT, ImVec2(ds.x * 0.5f, ds.y * 0.30f), ds.x * 0.42f, 0, green ? rgba(0.42f, 0.40f, 0.24f, 0.75f * a) : rgba(0.52f, 0.36f, 0.20f, 0.75f * a));
    if (g_ground[i].id) {  // cover the window with the lit part of the picture, drifting a little
        ImVec4 uv = k_ground[i].uv;
        float iw = (uv.z - uv.x) * g_ground[i].w, ih = (uv.w - uv.y) * g_ground[i].h, wa = ds.x / ds.y, ia = iw / ih;
        float uw = uv.z - uv.x, vh = uv.w - uv.y, z = 0.965f + 0.02f * sinf(t * 0.11f);
        if (wa > ia) vh *= ia / wa;
        else uw *= wa / ia;
        uw *= z, vh *= z;
        float cu = (uv.x + uv.z) * 0.5f + 0.008f * sinf(t * 0.09f), cv = (uv.y + uv.w) * 0.5f + 0.006f * cosf(t * 0.07f);
        if (green) cv = uv.y + vh * 0.5f + 0.09f;  // (its clearing behind the name)
        dl->AddImage((ImTextureID)g_ground[i].id, ImVec2(0, 0), ds, ImVec2(cu - uw / 2, cv - vh / 2), ImVec2(cu + uw / 2, cv + vh / 2),
                     rgba(1, 1, 1, a));
        return;
    }
    // no game files yet: its season's leaves around the same clearing, the ones further out darker and on top
    const int n = (int)(260 * fmaxf(1, ds.x / ds.y / 1.78f));
    for (int k = 0; k < n; k++) {
        float ring = (float)k / n, ang = rnd(k * 7 + i * 1000) * 2 * PI;
        float far = mix(0.62f, 1.28f, ring) * (0.92f + 0.16f * rnd(k * 7 + 1));
        ImVec2 p(ds.x * (0.5f + 0.5f * far * cosf(ang)), ds.y * (0.42f + 0.62f * far * sinf(ang)));
        float size = ds.y * mix(0.060f, 0.135f, rnd(k * 7 + 2)), light = mix(1.0f, 0.22f, clamp01((far - 0.55f) / 0.65f));
        float turn = rnd(k * 7 + 3) * 2 * PI + 0.05f * sinf(t * 0.8f + k);
        int tex = green ? T_LEAF : T_MAPLE;
        sprite(dl, tex, ImVec2(p.x + size * 0.10f, p.y + size * 0.16f), size * 1.03f, turn, rgba(0, 0, 0, 0.40f * a));
        sprite(dl, tex, p, size, turn, season(i, rnd(k * 7 + 4), light, a));
    }
}

void backdrop(ImDrawList *dl, ImVec2 ds, int title) {
    static int now = -1, last = -1;
    static double since;
    double t = ImGui::GetTime();
    if (title != now) last = now, now = title, since = t;
    float in = last < 0 ? 1 : step01(0, 0.55f, (float)(t - since));
    if (in < 1) one_ground(dl, ds, last, 1);
    one_ground(dl, ds, now, in);
    // darker toward the edges and the bottom, where the words are
    ImU32 c0 = IM_COL32(0, 0, 0, 0), c1 = IM_COL32(0, 4, 8, 175), c2 = IM_COL32(0, 4, 8, 120);
    dl->AddRectFilledMultiColor(ImVec2(0, ds.y * 0.55f), ds, c0, c0, c1, c1);
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(ds.x, ds.y * 0.16f), c2, c2, c0, c0);
    dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(ds.x * 0.2f, ds.y), c2, c0, c0, c2);
    dl->AddRectFilledMultiColor(ImVec2(ds.x * 0.8f, 0), ds, c0, c2, c2, c0);
    // in the air: specks of pollen drifting up, and now and then a leaf coming down
    float k = ds.y / 720, f = (float)fmod(t, 100000);
    for (int i = 0; i < 46; i++) {
        float sp = mix(9, 26, rnd(i * 5)), y = ds.y * 1.05f - fmodf(f * sp * k + rnd(i * 5 + 1) * ds.y * 1.1f, ds.y * 1.1f);
        float x = rnd(i * 5 + 2) * ds.x + 26 * k * sinf(f * mix(0.2f, 0.6f, rnd(i * 5 + 3)) + i);
        sprite(dl, T_DOT, ImVec2(x, y), mix(1.6f, 4.2f, rnd(i * 5 + 4)) * k, 0,
               rgba(1, 0.97f, 0.74f, (0.35f + 0.35f * sinf(f * 1.6f + i * 2.4f)) * clamp01(y / (ds.y * 0.2f))));
    }
    for (int i = 0; i < 7; i++) {
        float period = mix(13, 22, rnd(i * 9 + 400)), ph = fmodf(f / period + rnd(i * 9 + 401), 1);
        float x = ds.x * rnd(i * 9 + 402 + (int)(f / period + rnd(i * 9 + 401)) * 77) + 60 * k * sinf(ph * 9 + i);
        float s = mix(9, 16, rnd(i * 9 + 403)) * k, turn = ph * 7 + i + 0.6f * sinf(ph * 11);
        sprite(dl, title == TITLE_PIKMIN1 ? T_LEAF : T_MAPLE, ImVec2(x, mix(-30 * k, ds.y + 30 * k, ph)), s, turn,
               season(title, rnd(i * 9 + 404), 0.95f, 0.9f));
    }
}

// ------------------------------------------------------------------ words and pills
void glass_text(ImDrawList *dl, ImFont *font, float size, ImVec2 p, const char *t, float lit, float alpha) {
    float e = size * 0.055f;
    for (int i = 0; i < 12; i++) {
        float a = i * 2 * PI / 12;
        dl->AddText(font, size, ImVec2(p.x + cosf(a) * e, p.y + sinf(a) * e + e * 0.35f), rgba(0.01f, 0.05f, 0.07f, 0.62f * alpha), t);
    }
    int v0 = dl->VtxBuffer.Size;
    dl->AddText(font, size, p, rgba(1, 1, 1, alpha), t);
    ImVec4 top(1, 1, 1, alpha), low(mix(0.70f, 0.82f, lit), mix(0.84f, 1.0f, lit), mix(0.92f, 0.38f, lit), alpha);
    float y0 = p.y + size * 0.30f, y1 = p.y + size * 0.82f;
    for (int i = v0; i < dl->VtxBuffer.Size; i++) {
        float f = clamp01((dl->VtxBuffer[i].pos.y - y0) / (y1 - y0));
        dl->VtxBuffer[i].col = rgba(mix(top.x, low.x, f), mix(top.y, low.y, f), mix(top.z, low.z, f), alpha);
    }
}

void glass_pill(ImDrawList *dl, ImVec2 a, ImVec2 b, float lit, float k) {
    float r = (b.y - a.y) * 0.5f;
    dl->AddRectFilled(ImVec2(a.x, a.y + 3 * k), ImVec2(b.x, b.y + 4 * k), rgba(0, 0, 0, 0.28f), r);
    dl->AddRectFilled(a, b, rgba(mix(0.02f, 0.16f, lit), mix(0.08f, 0.36f, lit), mix(0.11f, 0.06f, lit), mix(0.52f, 0.86f, lit)), r);
    dl->AddRectFilled(ImVec2(a.x + r * 0.5f, a.y + 2 * k), ImVec2(b.x - r * 0.5f, a.y + r * 0.85f), rgba(1, 1, 1, 0.07f + 0.07f * lit), r * 0.42f);
    dl->AddRect(a, b, rgba(mix(0.86f, 0.86f, lit), 1, mix(0.96f, 0.56f, lit), mix(0.55f, 1.0f, lit)), r, 0, mix(1.4f, 2.4f, lit) * k);
    sprite(dl, T_DOT, ImVec2(a.x + r * 0.80f, a.y + r * 0.62f), r * 0.30f, 0, rgba(1, 1, 1, 0.75f));
}

void start() {
    if (!g_tex[T_PETALS]) {
        g_tex[T_PETALS] = paint(192, petals), g_tex[T_EYE] = paint(192, eye), g_tex[T_LEAF] = paint(192, leaf);
        g_tex[T_MAPLE] = paint(192, maple), g_tex[T_BUD] = paint(160, bud), g_tex[T_GLASS] = paint(512, glass);
        g_tex[T_DOT] = paint(96, dot);
    }
    g_t0 = ImGui::GetTime();
}

void finish() {
    for (int i = 0; i < TITLE_COUNT; i++) {
        if (g_readers[i].joinable()) g_readers[i].join();
        upload();
        vk_imgui_texture_free(g_ground[i].id);
        g_ground[i].id = 0, g_ground[i].state = 0;
    }
    for (auto &t : g_tex) vk_imgui_texture_free(t), t = 0;
}
}  // namespace liftoff
