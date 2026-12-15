// Reluxe's UI colors - start screen (launcher.mm, reluxe_ui.mm), in-game menu (menu.mm, option_rows.mm, controls_ui.mm):
// New Super Mario Bros. U Deluxe's own menus - white cards with a pale blue-gray edge, dark blue words, Mario's red for
// headings, and the gold of the yellow corner marks for what's picked.
#pragma once
#include <math.h>

#include "imgui.h"

namespace theme {
static const ImVec4 accent(0.950f, 0.700f, 0.020f, 1);  // gold: selection, focus, progress
static const ImVec4 accent_dim(0.800f, 0.550f, 0.050f, 1);
static const ImVec4 heading(0.860f, 0.100f, 0.080f, 1);  // Mario's red: titles, section headings
static const ImVec4 text(0.100f, 0.140f, 0.260f, 1);
static const ImVec4 text_dim(0.350f, 0.420f, 0.560f, 1);
static const ImVec4 panel(0.970f, 0.980f, 1.000f, 0.97f);  // windows: the game's white cards
static const ImVec4 panel_inner(0.930f, 0.950f, 0.990f, 0.95f);
static const ImVec4 frame(0.880f, 0.920f, 0.980f, 1);  // buttons, fields, tabs
static const ImVec4 frame_hot(1.000f, 0.950f, 0.700f, 1);
static const ImVec4 frame_on(1.000f, 0.840f, 0.250f, 1);
static const ImVec4 line(0.700f, 0.760f, 0.860f, 1);  // separators: the cards' edge
static const ImVec4 good(0.100f, 0.620f, 0.200f, 1);  // "ready", done
static const ImVec4 bad(0.850f, 0.120f, 0.100f, 1);  // failures
static const ImVec4 warn(0.850f, 0.550f, 0.000f, 1);

inline ImU32 u32(const ImVec4 &c, float alpha = -1) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, alpha < 0 ? c.w : alpha));
}

// The in-game menu (menu.mm, option_rows.mm, controls_ui.mm): white cards with rounded corners; the picked button edged
// in the corner marks' gold
static const ImVec4 mp_line(0.660f, 0.730f, 0.860f, 1);  // frames: the cards' edge
static const ImVec4 mp_bright(1.000f, 0.780f, 0.050f, 1);  // the selected button's outline
static const ImVec4 mp_fill(0.920f, 0.950f, 1.000f, 0.95f);  // a button
static const ImVec4 mp_fill_hot(1.000f, 0.950f, 0.700f, 0.98f);
static const ImVec4 mp_bg(0.970f, 0.980f, 1.000f, 0.97f);  // panels
static const ImVec4 mp_text(0.100f, 0.140f, 0.260f, 1);
static const ImVec4 mp_text_dim(0.860f, 0.120f, 0.080f, 1);  // section headings, hints

// A card's outline: a rectangle with rounded corners (cut: their radius)
inline void chamfer_path(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut) {
    dl->PathRect(a, b, cut, ImDrawFlags_RoundCornersAll);
}
inline void chamfer_fill(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut, ImU32 col) {
    chamfer_path(dl, a, b, cut);
    dl->PathFillConvex(col);
}
inline void chamfer_line(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut, ImU32 col, float thick) {
    chamfer_path(dl, a, b, cut);
    dl->PathStroke(col, ImDrawFlags_Closed, thick);
}
// the outline with a glow: wider, fainter copies of it around (k: the UI's scale)
inline void chamfer_glow(ImDrawList *dl, ImVec2 a, ImVec2 b, float cut, const ImVec4 &c, float thick, float k,
                         float strength = 1) {
    for (int i = 3; i >= 1; i--) {
        float g = i * 1.6f * k;
        chamfer_line(dl, ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), cut + g * 0.6f,
                     u32(c, 0.07f * strength), thick + i * 1.5f * k);
    }
    chamfer_line(dl, a, b, cut, u32(c), thick);
}
// the panels' backdrop: the faint diamonds of the game's cards, every other row shifted half a step
inline void dot_grid(ImDrawList *dl, ImVec2 a, ImVec2 b, float step, ImU32 col) {
    step *= 2.4f;
    float r = step * 0.07f > 1.6f ? step * 0.07f : 1.6f;
    int row = 0;
    for (float y = a.y + step * 0.5f; y < b.y - r * 2; y += step * 0.86f, row++)
        for (float x = a.x + step * (row & 1 ? 1.0f : 0.5f); x < b.x - r * 2; x += step)
            dl->AddQuadFilled(ImVec2(x, y - r), ImVec2(x + r, y), ImVec2(x, y + r), ImVec2(x - r, y), col);
}
// a check box (s: its side): a cut-corner box, filled and ticked when on; lit: selected; off: grayed out
inline void check_box(ImDrawList *dl, ImVec2 c, float s, bool on, bool lit, bool off, float k) {
    ImVec2 a(c.x - s * 0.5f, c.y - s * 0.5f), b(c.x + s * 0.5f, c.y + s * 0.5f);
    float cut = s * 0.22f;
    chamfer_fill(dl, a, b, cut, IM_COL32(255, 255, 255, 235));
    ImVec4 edge = off ? ImVec4(0.72f, 0.75f, 0.80f, 1) : lit ? mp_bright : mp_line;
    chamfer_line(dl, a, b, cut, u32(edge), (lit ? 2.2f : 1.6f) * k);
    if (!on) return;
    float in = s * 0.17f;
    chamfer_fill(dl, ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), cut * 0.6f,
                 off ? IM_COL32(190, 196, 206, 255) : u32(lit ? mp_bright : ImVec4(1.0f, 0.84f, 0.25f, 1)));
    ImVec2 t[3] = {ImVec2(c.x - s * 0.22f, c.y + s * 0.01f), ImVec2(c.x - s * 0.05f, c.y + s * 0.17f),
                   ImVec2(c.x + s * 0.24f, c.y - s * 0.18f)};
    dl->AddPolyline(t, 3, IM_COL32(26, 36, 66, 255), ImDrawFlags_None, 2.6f * k);
}

// ImGui's colors in this palette (the in-game menu's style, the start screen's buttons and popups)
inline void apply(ImGuiStyle &s) {
    ImVec4 *c = s.Colors;
    c[ImGuiCol_WindowBg] = panel;
    c[ImGuiCol_ChildBg] = panel_inner;
    c[ImGuiCol_PopupBg] = ImVec4(panel.x, panel.y, panel.z, 0.98f);
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = text_dim;
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = frame_hot;
    c[ImGuiCol_FrameBgActive] = frame_on;
    c[ImGuiCol_Button] = frame;
    c[ImGuiCol_ButtonHovered] = frame_hot;
    c[ImGuiCol_ButtonActive] = frame_on;
    c[ImGuiCol_Header] = frame_hot;
    c[ImGuiCol_HeaderHovered] = frame_on;
    c[ImGuiCol_HeaderActive] = frame_on;
    c[ImGuiCol_Tab] = frame;
    c[ImGuiCol_TabHovered] = frame_hot;
    c[ImGuiCol_TabSelected] = frame_on;
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent_dim;
    c[ImGuiCol_SliderGrabActive] = accent;
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_Separator] = line;
    c[ImGuiCol_Border] = ImVec4(line.x, line.y, line.z, 0.6f);
    c[ImGuiCol_TableHeaderBg] = frame;
    c[ImGuiCol_TableRowBgAlt] = ImVec4(0.10f, 0.20f, 0.45f, 0.04f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.02f, 0.06f, 0.18f, 0.55f);  // (ImGui's own: a light gray veil)
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_WindowBg];
}
}  // namespace theme
