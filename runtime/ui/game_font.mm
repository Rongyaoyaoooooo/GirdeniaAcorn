// The game's MarioFont for the menus (game_font.h): Font/BmpFont_US.szs (Yaz0) is a SARC of BFFNT fonts whose glyph
// sheets are a BNTX texture's layers, BC4 (one channel: the glyph's coverage), block-linear as the GPU keeps them, each
// sheet stored bottom row first. Only the fonts' part of the archive is unpacked (they're near its start: ~14 MB of its ~70), and only the
// sheets with the characters the menus use are decoded. Each character becomes a custom glyph of an ImGui font whose
// size is the font's cell height, so a glyph is its cell's ink, 1:1.
#include "game_font.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "imgui_internal.h"

extern "C" {
#include "../nvn/glyph_art.h"
#include "../nvn/tegra.h"
#include "../paths.h"
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// Yaz0, its first `limit` bytes (0: all)
static bool yaz0(const std::vector<uint8_t> &in, std::vector<uint8_t> &out, size_t limit) {
    const uint8_t *s = in.data();
    size_t n = in.size();
    if (n < 16 || memcmp(s, "Yaz0", 4)) return false;
    size_t size = be32(s + 4);
    if (limit && limit < size) size = limit;
    out.assign(size, 0);
    size_t o = 0, i = 16;
    while (o < size && i < n) {
        uint8_t code = s[i++];
        for (int b = 0; b < 8 && o < size; b++) {
            if (code & (0x80 >> b)) {
                if (i >= n) return false;
                out[o++] = s[i++];
                continue;
            }
            if (i + 1 >= n) return false;
            uint8_t b1 = s[i], b2 = s[i + 1];
            i += 2;
            size_t dist = (size_t)((b1 & 0xF) << 8 | b2) + 1, len = b1 >> 4;
            if (len == 0) {
                if (i >= n) return false;
                len = (size_t)s[i++] + 0x12;
            } else
                len += 2;
            if (dist > o) return false;
            for (size_t k = 0; k < len && o < size; k++, o++) out[o] = out[o - dist];
        }
    }
    return o == size;
}

struct SarcFile { std::string name; uint32_t start, end; };  // (from the archive's data)
static bool sarc_list(const std::vector<uint8_t> &d, uint32_t *data_off, std::vector<SarcFile> &files) {
    if (d.size() < 0x20 || memcmp(d.data(), "SARC", 4) || d[6] != 0xFF || d[7] != 0xFE) return false;  // (little-endian)
    *data_off = rd32(&d[0xC]);
    if (memcmp(&d[0x14], "SFAT", 4)) return false;
    uint32_t n = rd16(&d[0x1A]), names = 0x20 + n * 16 + 8;
    if (names > d.size()) return false;
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t *e = &d[0x20 + k * 16];
        uint32_t no = (rd32(e + 4) & 0xFFFFFF) * 4;
        std::string nm;
        for (size_t j = names + no; j < d.size() && d[j]; j++) nm += (char)d[j];
        files.push_back({nm, rd32(e + 8), rd32(e + 12)});
    }
    return true;
}

// the characters the menus set: ASCII, Latin-1, and the typographic dashes, quotes, bullet and ellipsis
static const ImWchar k_ranges[] = {0x20, 0x7E, 0xA0, 0xFF, 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2022,
                                   0x2026, 0x2026, 0};

struct Pending { ImFontAtlas *atlas; int rect; int w, h; std::vector<uint8_t> px; };
static std::vector<Pending> g_pending;

// One BFFNT font as an ImGui font: false if it isn't one this reads (the caller then has Baloo 2 alone)
static ImFont *add_font(ImFontAtlas *atlas, const uint8_t *f, size_t size, const char *baloo) {
    if (size < 0x20 || memcmp(f, "FFNT", 4) || f[4] != 0xFF || f[5] != 0xFE) return NULL;
    uint32_t hsize = rd16(f + 6);
    uint32_t cw = 0, ch = 0, nsheets = 0, sheet_size = 0, fmt = 0, cols = 0, rows = 0, sw = 0, sh = 0, data = 0;
    struct Width { int8_t left; uint8_t glyph, chr; };
    std::vector<Width> widths;
    std::vector<int> cmap(0x2030, -1);  // (the codes the menus use, all below 0x2030)
    Width defw = {0, 0, 0};
    for (uint32_t off = hsize; off + 8 <= size;) {
        const uint8_t *b = f + off;
        uint32_t bs = rd32(b + 4);
        if (bs < 8 || bs > size - off) break;
        if (!memcmp(b, "FINF", 4) && bs >= 0x20) {
            defw = {(int8_t)b[0x10], b[0x11], b[0x12]};
        } else if (!memcmp(b, "TGLP", 4) && bs >= 0x20) {
            cw = b[8], ch = b[9], nsheets = b[10], sheet_size = rd32(b + 12), fmt = rd16(b + 18);
            cols = rd16(b + 20), rows = rd16(b + 22), sw = rd16(b + 24), sh = rd16(b + 26), data = rd32(b + 28);
        } else if (!memcmp(b, "CWDH", 4) && bs >= 16) {
            uint32_t g0 = rd16(b + 8), g1 = rd16(b + 10);
            if (g1 >= g0 && 16 + 3 * (g1 - g0 + 1) <= bs) {
                if (widths.size() < g1 + 1) widths.resize(g1 + 1, {0, 0, 0});
                for (uint32_t g = g0; g <= g1; g++) widths[g] = {(int8_t)b[16 + 3 * (g - g0)], b[17 + 3 * (g - g0)], b[18 + 3 * (g - g0)]};
            }
        } else if (!memcmp(b, "CMAP", 4) && bs >= 24) {
            uint32_t first = rd32(b + 8), last = rd32(b + 12), meth = rd16(b + 16);
            const uint8_t *body = b + 24;
            if (meth == 0 && bs >= 26) {
                uint32_t g0 = rd16(body);
                for (uint32_t c = first; c <= last && c < cmap.size(); c++) cmap[c] = (int)(g0 + c - first);
            } else if (meth == 1 && last >= first && 24 + 2 * (last - first + 1) <= bs) {
                for (uint32_t c = first; c <= last && c < cmap.size(); c++) {
                    uint32_t g = rd16(body + 2 * (c - first));
                    if (g != 0xFFFF) cmap[c] = (int)g;
                }
            } else if (meth == 2 && bs >= 28) {
                uint32_t n = rd32(body);
                for (uint32_t i = 0; i < n && 28 + 8 * (i + 1) <= bs; i++) {
                    uint32_t c = rd32(body + 4 + 8 * i), g = rd16(body + 8 + 8 * i);
                    if (c < cmap.size()) cmap[c] = (int)g;
                }
            }
        }
        off += bs;
    }
    // BC4 sheets (format 12) of whole blocks, the cells in a grid with a texel between them. The sheets are the layers
    // of a BNTX texture at the sheets' offset: its texels from its BRTD block on, a layer every whole GOB block
    // (16 GOBs high) apart.
    uint32_t per = cols * rows, wb = sw / 4, hb = sh / 4;
    (void)sheet_size;
    if (data + 0x20 <= size && !memcmp(f + data, "BNTX", 4)) {
        uint32_t at = data;
        while (at + 0x10 <= size && at < data + 0x10000 && memcmp(f + at, "BRTD", 4)) at += 0x10;
        if (at + 0x10 > size || memcmp(f + at, "BRTD", 4)) return NULL;
        data = at + 0x10;
    }
    uint64_t layer = (uint64_t)((wb * 8 + 63) / 64 * 64) * ((hb + 127) / 128 * 128);
    if (fmt != 12 || !cw || !ch || !per || !nsheets || sw % 4 || sh % 4 || (uint64_t)data + nsheets * layer > size) return NULL;
    ImFontConfig cfg;
    cfg.SizePixels = (float)ch;  // (a line: the cell's height; the glyphs are placed in it as in the cell)
    cfg.OversampleH = 2;
    ImFont *font = baloo ? atlas->AddFontFromFileTTF(baloo, (float)ch, &cfg, k_ranges) : NULL;  // (for what it lacks)
    if (!font) font = atlas->AddFontDefault(&cfg);
    std::vector<std::vector<uint8_t>> sheets(nsheets);  // (decoded as needed: 8-bit coverage, rows as stored)
    std::vector<uint8_t> lin((size_t)wb * hb * 8);
    for (const ImWchar *r = k_ranges; r[0]; r += 2)
        for (uint32_t c = r[0]; c <= r[1]; c++) {
            int g = c < cmap.size() ? cmap[c] : -1;
            if (g < 0 || (uint32_t)g / per >= nsheets) continue;
            Width w = (uint32_t)g < widths.size() && (widths[g].chr || widths[g].glyph) ? widths[g] : defw;
            if (c == ' ') {  // (no ink: just its width)
                atlas->AddCustomRectFontGlyph(font, (ImWchar)c, 1, 1, (float)w.chr, ImVec2(0, 0));
                continue;
            }
            uint32_t s = (uint32_t)g / per, k = (uint32_t)g % per, col = k % cols, row = k / cols;
            std::vector<uint8_t> &img = sheets[s];
            if (img.empty()) {
                tegra_deswizzle(f + data + (size_t)(s * layer), lin.data(), wb, hb, 1, 8, 4, 0);
                img.assign((size_t)sw * sh, 0);
                for (uint32_t by = 0; by < hb; by++)
                    for (uint32_t bx = 0; bx < wb; bx++) {
                        uint8_t px[16];
                        glyph_bc4_decode(&lin[((size_t)by * wb + bx) * 8], px);
                        for (int t = 0; t < 16; t++) img[(size_t)(by * 4 + t / 4) * sw + bx * 4 + t % 4] = px[t];
                    }
            }
            int gw = w.glyph ? w.glyph : (int)cw, x0 = (int)(col * (cw + 1) + 1);
            int y0 = (int)sh - (int)(row * (ch + 1) + 1) - (int)ch;  // (stored bottom row first)
            if (x0 + gw > (int)sw || y0 < 0) continue;
            Pending p = {atlas, 0, gw, (int)ch, std::vector<uint8_t>((size_t)gw * ch)};
            for (uint32_t y = 0; y < ch; y++)
                for (int x = 0; x < gw; x++) p.px[(size_t)y * gw + x] = img[(size_t)(y0 + (int)ch - 1 - (int)y) * sw + x0 + x];
            p.rect = atlas->AddCustomRectFontGlyph(font, (ImWchar)c, gw, (int)ch, (float)w.chr, ImVec2((float)w.left, 0));
            g_pending.push_back(std::move(p));
        }
    return font;
}

GameFonts game_fonts_load(ImFontAtlas *atlas, const char *romfs_dir) {
    GameFonts out = {NULL, NULL, false};
    char baloo_path[1024];
    const char *baloo = rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", baloo_path,
                                    sizeof baloo_path) ? baloo_path : NULL;
    std::vector<uint8_t> szs, d;
    std::string path = romfs_dir ? std::string(romfs_dir) + "/Font/BmpFont_US.szs" : "";
    if (FILE *fp = romfs_dir ? fopen(path.c_str(), "rb") : NULL) {
        fseek(fp, 0, SEEK_END);
        long n = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (n > 0 && n < (64l << 20)) {
            szs.resize((size_t)n);
            if (fread(szs.data(), 1, szs.size(), fp) != szs.size()) szs.clear();
        }
        fclose(fp);
    }
    uint32_t data_off = 0;
    std::vector<SarcFile> files;
    const SarcFile *small = NULL, *big = NULL;
    if (!szs.empty() && yaz0(szs, d, 0x10000) && sarc_list(d, &data_off, files)) {
        for (const SarcFile &fl : files) {
            if (fl.name == "redpro_MarioFontSolid_42.bffnt") small = &fl;
            if (fl.name == "redpro_MarioFontSolid_86.bffnt") big = &fl;
        }
        size_t end = 0;
        for (const SarcFile *fl : {small, big})
            if (fl && fl->end > fl->start) end = end > data_off + fl->end ? end : data_off + fl->end;
        if (end && yaz0(szs, d, end)) {  // (only up to the fonts' end)
            if (small) out.small = add_font(atlas, d.data() + data_off + small->start, small->end - small->start, baloo);
            if (big) out.big = add_font(atlas, d.data() + data_off + big->start, big->end - big->start, baloo);
        }
    }
    out.from_game = out.small || out.big;
    if (!out.small) out.small = out.big;
    if (!out.big) out.big = out.small;
    if (!out.small) {  // (no game files yet: Baloo 2, large and drawn smaller)
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        out.small = out.big = baloo ? atlas->AddFontFromFileTTF(baloo, 72, &cfg, k_ranges) : atlas->AddFontDefault();
    }
    fprintf(stderr, "[menu] lettering: %s\n", out.from_game ? "the game's MarioFont (from its files)" : "Baloo 2 (no game files yet)");
    // the atlas built, the game's glyphs put in their places
    atlas->Build();
    unsigned char *a8 = atlas->TexPixelsAlpha8;
    unsigned int *rgba = atlas->TexPixelsRGBA32;
    for (const Pending &p : g_pending) {
        if (p.atlas != atlas) continue;
        const ImFontAtlasCustomRect *r = atlas->GetCustomRectByIndex(p.rect);
        if (!r || !r->IsPacked()) continue;
        for (int y = 0; y < p.h; y++)
            for (int x = 0; x < p.w; x++) {
                size_t at = (size_t)(r->Y + y) * atlas->TexWidth + r->X + x;
                uint8_t v = p.px[(size_t)y * p.w + x];
                if (a8) a8[at] = v;
                if (rgba) rgba[at] = IM_COL32(255, 255, 255, v);
            }
    }
    for (size_t i = g_pending.size(); i-- > 0;)
        if (g_pending[i].atlas == atlas) g_pending.erase(g_pending.begin() + (long)i);
    return out;
}
