// Reluxe's menu look (2026-12-16; user: "snappy like" the Super Mario Bros. Wonder port's menu; in this game's greens
// since 2026-12-18, user: "change the colors on it to match the green themes from this game"): a green tab bar with
// polka dots, deep green rows - the name on the left, the value on the right - the selected row green with its value
// on a yellow plate, yellow section headings, the selected row's explanation on a card at the right, the buttons along the
// bottom; all in the game's own MarioFont (game_font.h), and quick: the selection, the open tab's plate and a page
// ease to their places in about a tenth of a second. Settings on the start screen (launcher.mm) and in the game
// (menu.mm) both.
#pragma once
#include <math.h>
#include <string.h>

#include <string>

#include "imgui.h"
#include "imgui_internal.h"

namespace look {
// The game's greens, as it draws them (its course card before a course, measured in a test's shot): the pill-shaped
// banner (#009636), the zigzag band with its polka dots (#00b454), the deep green edging its lettering (#005a18) and
// the card's mint (#e4fce4); the rows in deep greens of the same hue; the yellow of its selection corners
static const ImVec4 green(0.000f, 0.588f, 0.212f, 1);        // the selected row, the card's top (the banner)
static const ImVec4 green_bar(0.000f, 0.706f, 0.329f, 1);    // the tab bar (the zigzag band)
static const ImVec4 green_dot(0.180f, 0.800f, 0.447f, 1);    // the bar's polka dots
static const ImVec4 green_dark(0.000f, 0.447f, 0.165f, 1);   // a switch's chosen side
static const ImVec4 yellow(1.000f, 0.839f, 0.149f, 1);       // the selected value's plate, headings
static const ImVec4 yellow_lo(0.973f, 0.706f, 0.071f, 1);    // ... its lower edge
static const ImVec4 backdrop(0.008f, 0.125f, 0.051f, 0.82f); // over the game
static const ImVec4 row_fill(0.043f, 0.298f, 0.125f, 1);     // a row
static const ImVec4 row_hot(0.059f, 0.369f, 0.157f, 1);      // ... under the mouse
static const ImVec4 row_value(0.024f, 0.227f, 0.094f, 1);    // its value's side
static const ImVec4 line(0.118f, 0.557f, 0.255f, 1);         // rows' and cards' edges
static const ImVec4 card(0.020f, 0.180f, 0.078f, 0.97f);     // the explanation's card
static const ImVec4 ink(0.000f, 0.247f, 0.071f, 1);          // words on yellow
static const ImVec4 text(1, 1, 1, 1);
static const ImVec4 dim(0.612f, 0.788f, 0.659f, 1);          // a switch's other side, grayed-out rows
static const ImVec4 sand(0.894f, 0.988f, 0.894f, 1);         // the buttons' caps along the bottom (the card's mint)
static const ImVec4 changed(1.000f, 0.839f, 0.149f, 1);      // a value not the default (on a green row)

inline ImU32 u32(const ImVec4 &c, float alpha = 1) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}

// the lettering in the ImGui context drawing now (each context loads its own: game_font.h) and the frame's scale
// (1 at 720 lines)
inline ImFont *f_big = nullptr, *f_small = nullptr;
inline float k = 1;
inline bool active = false;  // (Settings is being drawn: the start screen's popups in it take this look too)
// the font for words px tall (px: a line's height): the 42 px font drawn up to a little past its size, else the 86
inline ImFont *font_for(float px) {
    if (!f_small) return ImGui::GetFont();
    return f_big && px > f_small->FontSize * 1.15f ? f_big : f_small;
}
inline ImVec2 measure(float px, const char *t, float wrap = 0) {
    ImFont *f = font_for(px);
    return f->CalcTextSizeA(px, FLT_MAX, wrap, t);
}
inline void draw_text(ImDrawList *dl, float px, ImVec2 p, ImU32 col, const char *t, float wrap = 0) {
    dl->AddText(font_for(px), px, ImVec2(floorf(p.x), floorf(p.y)), col, t, NULL, wrap);
}
// t cut to w with "..." at its end
inline std::string fit(float px, const std::string &t, float w) {
    if (measure(px, t.c_str()).x <= w) return t;
    std::string s = t;
    while (!s.empty() && measure(px, (s + "...").c_str()).x > w) s.pop_back();
    return s + "...";
}
// how far a quick ease goes this frame (about 90% of the way in a tenth of a second)
inline float ease(void) { return 1.0f - expf(-ImGui::GetIO().DeltaTime * 24.0f); }

// a key cap or a controller button along the bottom: its name on a sand plate ("up" / "down" / "left" / "right": an
// arrow drawn instead, "circle": a ring - PlayStation's Circle)
inline float cap(ImDrawList *dl, ImVec2 p, float h, const char *name, bool draw = true) {
    float px = h * 0.78f;
    int dir = !strcmp(name, "up") ? 0 : !strcmp(name, "right") ? 1 : !strcmp(name, "down") ? 2 : !strcmp(name, "left") ? 3 : -1;
    bool ring = !strcmp(name, "circle");
    float w = dir >= 0 || ring ? h : fmaxf(h, measure(px, name).x + h * 0.5f);
    if (!draw) return w;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), u32(sand), h * 0.22f);
    ImVec2 m(p.x + w * 0.5f, p.y + h * 0.5f);
    if (dir >= 0) {
        static const float dx[4] = {0, 1, 0, -1}, dy[4] = {-1, 0, 1, 0};
        float s = h * 0.26f, fx = dx[dir], fy = dy[dir];  // (the tip that way, the base across)
        dl->AddTriangleFilled(ImVec2(m.x + fx * s, m.y + fy * s), ImVec2(m.x - fx * s * 0.7f - fy * s, m.y - fy * s * 0.7f + fx * s),
                              ImVec2(m.x - fx * s * 0.7f + fy * s, m.y - fy * s * 0.7f - fx * s), u32(ink));
    } else if (ring) {
        dl->AddCircle(m, h * 0.28f, u32(ink), 20, fmaxf(1.5f, h * 0.09f));
    } else {
        ImVec2 z = measure(px, name);
        draw_text(dl, px, ImVec2(p.x + (w - z.x) * 0.5f, p.y + (h - z.y) * 0.5f), u32(ink), name);
    }
    return w;
}

// ImGui's own widgets in the menu (the Controls page's bindings, text fields, popups) in its colors
inline void apply(ImGuiStyle &st, float s) {
    ImVec4 *c = st.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(backdrop.x, backdrop.y, backdrop.z, 1);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = card;
    c[ImGuiCol_Border] = line;
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = dim;
    c[ImGuiCol_FrameBg] = row_value;
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = row_hot;
    c[ImGuiCol_Button] = row_fill;
    c[ImGuiCol_ButtonHovered] = row_hot;
    c[ImGuiCol_ButtonActive] = green;
    c[ImGuiCol_Header] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_HeaderHovered] = row_hot;
    c[ImGuiCol_HeaderActive] = green;
    c[ImGuiCol_CheckMark] = yellow;
    c[ImGuiCol_SliderGrab] = yellow;
    c[ImGuiCol_SliderGrabActive] = yellow_lo;
    c[ImGuiCol_NavCursor] = yellow;
    c[ImGuiCol_Separator] = line;
    c[ImGuiCol_TextSelectedBg] = ImVec4(green.x, green.y, green.z, 0.5f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = yellow;
    c[ImGuiCol_ScrollbarGrabHovered] = c[ImGuiCol_ScrollbarGrabActive] = yellow_lo;
    c[ImGuiCol_TableHeaderBg] = row_value;
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.04f);
    c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_TableBorderLight] = line;
    for (ImGuiCol t : {ImGuiCol_Tab, ImGuiCol_TabHovered, ImGuiCol_TabSelected, ImGuiCol_TabSelectedOverline, ImGuiCol_TabDimmed,
                       ImGuiCol_TabDimmedSelected, ImGuiCol_TabDimmedSelectedOverline})
        c[t] = ImVec4(0, 0, 0, 0);
    st.WindowRounding = st.PopupRounding = 10 * s;
    st.ChildRounding = 0;
    st.FrameRounding = st.GrabRounding = 6 * s;
    st.WindowBorderSize = st.PopupBorderSize = 1.5f;
    st.FrameBorderSize = 0;
    st.WindowPadding = ImVec2(18 * s, 16 * s);
    st.FramePadding = ImVec2(12 * s, 6 * s);
    st.ItemSpacing = ImVec2(10 * s, 8 * s);
    st.ItemInnerSpacing = ImVec2(8 * s, 6 * s);
    st.ScrollbarSize = 6 * s;
    st.ScrollbarRounding = 3 * s;
    st.GrabMinSize = 10 * s;
    st.DisabledAlpha = 0.45f;
}
}  // namespace look
