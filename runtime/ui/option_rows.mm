// Two-pane settings pages (see option_rows.h): rows on the left, the selected / hovered row's description on the right.
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"  // (SetKeyOwner, NavCursorVisible)

#include "option_rows.h"
#include "osk.h"
#include "theme.h"
#include "clean_ui.h"

static float g_scale = 1;
static std::string g_desc_hover, g_desc_focus, g_desc_shown;  // this frame's hovered / selected row, and the last shown
static std::string g_desc_first;  // the page's first row (shown until a row is selected or hovered)

static const ImU32 kAccent = theme::u32(theme::mp_bright);  // (a selected choice: theme.h's pause-screen orange)
static bool g_next_disabled;
void opt_disable_next(void) { g_next_disabled = true; }
void opt_desc_refresh(void) { g_desc_shown.clear(); }
static int g_indent;
static bool g_focus_req, g_take_first;  // (opt_focus_first: requested / this page's first row takes it)
void opt_focus_first(bool on) { g_focus_req = on; }
static bool g_held;  // the last row's left / right has been held a while (steppers go faster)
static float g_value_width, g_value_widest;  // between the arrows: the page's widest value, last frame's and this one's

// ◀ value ▶ rows, drawn at the end of the page: the width between the arrows is then known even on its first frame
struct ArrowRow {
    float right, y;
    std::string value;
    ImU32 arrow_color, value_color;
};
static std::vector<ArrowRow> g_arrow_rows;

struct Arrows { float left, right, width, gap; };  // the two arrows' x, and their size and distance from the value
static Arrows place_arrows(float row_right, float value_width) {
    float fs = ImGui::GetFontSize(), width = fs * 0.42f, gap = fs * 0.55f, right = row_right - width;
    return {right - gap - value_width - gap - width, right, width, gap};
}

static void draw_arrow_rows(void) {  // drawn as triangles: the fonts have no arrow glyphs
    ImDrawList *dl = ImGui::GetWindowDrawList();
    for (const ArrowRow &row : g_arrow_rows) {
        Arrows a = place_arrows(row.right, g_value_widest);
        float cy = row.y + ImGui::GetFontSize() * 0.52f, w = a.width, half = a.width * 0.75f;
        dl->AddTriangleFilled(ImVec2(a.left, cy), ImVec2(a.left + w, cy - half), ImVec2(a.left + w, cy + half), row.arrow_color);
        dl->AddTriangleFilled(ImVec2(a.right + w, cy), ImVec2(a.right, cy - half), ImVec2(a.right, cy + half), row.arrow_color);
        float center = (a.left + w + a.right) * 0.5f;
        dl->AddText(ImVec2(center - ImGui::CalcTextSize(row.value.c_str()).x * 0.5f, row.y), row.value_color, row.value.c_str());
    }
    g_arrow_rows.clear();
}

void opt_indent(int step) { g_indent = g_indent + step < 0 ? 0 : g_indent + step; }

static bool g_clean;      // (opt_set_clean: the start screen's look)
static bool g_as_switch;  // (opt_toggle: its row shows a switch, not a check box)
void opt_set_clean(bool on) { g_clean = on; }
bool opt_is_clean(void) { return g_clean; }
static float clean_k(void) { return ImGui::GetFontSize() / 17.0f; }  // (the start screen's scale: its words at 17 px)

// the grid of tiles (opt_begin sets it up): a tile goes beside the one before unless the line is full or something else
// was drawn after it (a page's own text or buttons between its rows)
static float g_grid_w, g_tile_w, g_tile_h, g_gap;
static int g_cols, g_col;
static ImVec2 g_grid_next, g_grid_right;
static float g_info_h;       // (the bar under the grid: its height, eased to the shown explanation's)
static bool g_info_moving;   // (... still on its way: the selected tile kept in view)
static std::string g_name_hover, g_name_focus, g_name_shown, g_name_first;
static const char *g_hint = "";  // (the selected tile's controller hint, in the bar)
static ImGuiID g_edit;           // the tile whose value left / right change (row_clean)
static int g_edit_back = -1;     // (the frame B ended a change: not Settings' Back too)
bool opt_busy(void) { return g_edit != 0 || g_edit_back == ImGui::GetFrameCount(); }
static void grid_place(void) {
    ImVec2 cur = ImGui::GetCursorScreenPos();
    if (g_col > 0 && fabsf(cur.x - g_grid_next.x) < 0.5f && fabsf(cur.y - g_grid_next.y) < 0.5f) ImGui::SetCursorScreenPos(g_grid_right);
    else g_col = 0;
}
static void grid_placed(void) {
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    g_col = (g_col + 1) % (g_cols > 0 ? g_cols : 1);
    g_grid_right = ImVec2(b.x + g_gap, a.y);
    g_grid_next = ImGui::GetCursorScreenPos();
}

void opt_begin(const char *id, float scale) {
    g_scale = scale;
    g_take_first = g_focus_req;
    g_focus_req = false;
    if (g_take_first) ImGui::NavMoveRequestCancel();  // (this frame's Down goes to the first row instead)
    g_indent = 0;
    g_desc_hover.clear(), g_desc_focus.clear();
    static std::string page;  // another page: its own first row's description, not the last page's
    if (page != id) page = id, g_desc_shown.clear(), g_name_shown.clear(), g_value_widest = 0, g_info_h = 0;
    g_value_width = g_value_widest, g_value_widest = 0;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::PushID(id);
    float k = clean_k(), rows_h = avail.y;
    if (g_clean) {  // (room under the grid for the bar with the explanation: as tall as the shown one needs, eased)
        float need = g_desc_shown.empty() ? 0 : clean::measure(clean::f_regular, 15 * k, g_desc_shown.c_str(), avail.x - 48 * k).y;
        float target = fminf(fmaxf(need, 15 * k * 1.3f * 2) + 56 * k, avail.y * 0.42f);
        g_info_moving = g_info_h > 0 && fabsf(target - g_info_h) > 0.5f;
        g_info_h = g_info_h > 0 ? g_info_h + (target - g_info_h) * fminf(1.0f, ImGui::GetIO().DeltaTime * 16) : target;
        rows_h = avail.y - g_info_h - ImGui::GetStyle().ItemSpacing.y - 1;
        g_name_hover.clear(), g_name_focus.clear(), g_name_first.clear(), g_hint = "";
    }
    ImGui::BeginChild("##rows", ImVec2(g_clean ? avail.x : avail.x * 0.48f, rows_h), ImGuiChildFlags_None, ImGuiWindowFlags_NavFlattened);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, g_clean ? 12 * k : 4 * scale));
    if (g_clean) {  // the grid: 3 tiles a line on a wide window, 2 on a narrower one
        g_grid_w = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize - 6 * k;
        g_cols = g_grid_w >= 960 * k ? 3 : g_grid_w >= 600 * k ? 2 : 1;
        g_gap = 12 * k;
        g_tile_w = floorf((g_grid_w - g_gap * (g_cols - 1)) / g_cols);
        g_tile_h = 112 * k;
        g_col = 0;
    }
    g_desc_first.clear();
}

void opt_section(const char *title) {
    std::string t = title;
    for (char &c : t) c = (char)toupper((unsigned char)c);
    if (g_clean) {  // (a small gray heading over its tiles, as Longshot's "FOUND ON THIS PC")
        g_col = 0;
        float k = clean_k(), fs = 13 * k;
        if (ImGui::GetCursorPosY() > ImGui::GetStyle().WindowPadding.y + 1) ImGui::Dummy(ImVec2(0, 16 * k));
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImVec2 z = clean::measure(clean::f_semibold, fs, t.c_str());
        clean::draw_text(ImGui::GetWindowDrawList(), clean::f_semibold, fs, ImVec2(p.x + 2 * k, p.y), clean::u32(clean::text_faint), t.c_str());
        ImGui::Dummy(ImVec2(z.x, z.y + 2 * k));
        return;
    }
    if (ImGui::GetCursorPosY() > ImGui::GetStyle().WindowPadding.y + 1) ImGui::Dummy(ImVec2(0, 10 * g_scale));
    ImGui::TextColored(theme::mp_text_dim, "%s", t.c_str());
    {   // (a thin line on from the heading, as the pause screens' frames run on from their titles)
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        float x0 = b.x + 12 * g_scale, x1 = a.x + ImGui::GetContentRegionAvail().x, y = (a.y + b.y) * 0.5f;
        if (x1 > x0) ImGui::GetWindowDrawList()->AddLine(ImVec2(x0, y), ImVec2(x1, y), theme::u32(theme::mp_line, 0.35f), 1.0f);
    }
}

// One row: draws it, handles A / click and left / right while selected. Returns 2 (A / click), -1 / +1 (left / right) or 0.
// arrows: ◀ value ▶ (a choice of several, or a stepper): left / right step it, and the arrows click too
// check: a check box on the right (0 unticked, 1 ticked; -1 none), the value (if any) before it
// widest_value: the widest text a choice can show, if known
static int row_clean(const char *label, const std::string &value_in, bool changed, const char *desc, bool upper, bool arrows,
                     int check, float widest_value);
static int row(const char *label, const std::string &value, bool changed, const char *desc, bool upper = true,
               bool arrows = false, int check = -1, float widest_value = 0) {
    if (g_clean) return row_clean(label, value, changed, desc, upper, arrows, check, widest_value);
    ImGui::PushID(label);
    if (g_indent) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + g_indent * 28 * g_scale);  // (an option of the row above)
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetFontSize() * 1.9f;
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));  // (the row's own border shows the selection)
    bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    if (g_take_first) {  // (opt_focus_first)
        g_take_first = false;
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
        ImGui::SetScrollHereY(0);
    }
    bool off = g_next_disabled;  // (greyed out: still selectable, so its description shows, but it can't change)
    g_next_disabled = false;
    bool hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible;
    int step = clicked && !off ? 2 : 0;
    g_held = false;
    if (foc && !off) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft) ||
            ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
            step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight) ||
            ImGui::IsKeyPressed(ImGuiKey_RightArrow))
            step = 1;
        for (ImGuiKey k : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickLeft,
                           ImGuiKey_GamepadLStickRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow})
            if (ImGui::GetKeyData(k)->DownDuration > 1.0f) g_held = true;
        // left / right belong to the row (navigation would otherwise try to move sideways)
        for (ImGuiKey k : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow})
            ImGui::SetKeyOwner(k, ImGui::GetItemID());
    }
    if (foc) g_desc_focus = desc ? desc : "";
    if (hov) g_desc_hover = desc ? desc : "";
    if (g_desc_first.empty() && desc) g_desc_first = desc;

    // (as the game's pause screen buttons: a cut-corner box, dim orange-brown; selected, lit with a glowing outline)
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float pad = 16 * g_scale, fs = ImGui::GetFontSize(), cut = h * 0.26f;
    ImVec2 q(p.x + w, p.y + h);
    bool lit = hov || foc;
    ImVec4 fill = lit && !off ? theme::mp_fill_hot : theme::mp_fill;
    if (off) fill.w *= 0.55f;
    theme::chamfer_fill(dl, p, q, cut, theme::u32(fill));
    if (lit) theme::chamfer_glow(dl, p, q, cut, off ? theme::mp_line : theme::mp_bright, 2.0f * g_scale, g_scale, off ? 0.5f : 1);
    else theme::chamfer_line(dl, p, q, cut, theme::u32(theme::mp_line, off ? 0.25f : 0.55f), 1.2f * g_scale);
    std::string t = label;
    if (upper)
        for (char &c : t) c = (char)toupper((unsigned char)c);
    float ty = p.y + (h - fs) * 0.5f;
    ImU32 label_col = off ? IM_COL32(150, 160, 178, 255) : theme::u32(theme::mp_text);  // (greyed out: clearly dim)
    dl->AddText(ImVec2(p.x + pad, ty), label_col, t.c_str());
    float right = p.x + w - pad;  // (the value's right edge)
    if (check >= 0) {  // a check box at the right end; the value (a number, say) before it
        float s = fs * 0.95f;
        theme::check_box(dl, ImVec2(right - s * 0.5f, p.y + h * 0.5f), s, check > 0, lit, off, g_scale);
        right -= s + fs * 0.5f;
    }
    ImU32 value_col = off ? IM_COL32(150, 160, 178, 255) : changed ? IM_COL32(200, 30, 20, 255)
                                                                  : IM_COL32(40, 60, 110, 255);
    if (arrows && !value.empty()) {  // ◀ value ▶; a click on an arrow steps
        float own = fmaxf(widest_value, ImGui::CalcTextSize(value.c_str()).x);
        g_value_widest = fmaxf(g_value_widest, own);
        if (clicked && !off) {  // (where the last frame drew them)
            Arrows a = place_arrows(right, fmaxf(g_value_width, own));
            float mx = ImGui::GetIO().MousePos.x;
            if (mx >= a.left - a.gap && mx <= a.left + a.width + a.gap) step = -1;
            else if (mx >= a.right - a.gap && mx <= a.right + a.width + a.gap) step = 1;
        }
        ImU32 arrow_col = off ? IM_COL32(150, 160, 178, 255) : lit ? theme::u32(theme::mp_bright) : theme::u32(theme::mp_line);
        g_arrow_rows.push_back({right, ty, value, arrow_col, value_col});
    } else if (!value.empty()) {
        dl->AddText(ImVec2(right - ImGui::CalcTextSize(value.c_str()).x, ty), value_col, value.c_str());
    }
    ImGui::PopID();
    return step;
}

// A row of the start screen's Settings (opt_set_clean): a tile in a grid across the window - its name at the top, its
// value or switch along the bottom - lit under the cursor, ringed in gold under the controller's; the explanation is in
// the bar under the grid (opt_end). Returns as row().
static int row_clean(const char *label, const std::string &value_in, bool changed, const char *desc, bool upper, bool arrows,
                     int check, float widest_value) {
    (void)upper, (void)widest_value;  // (the start screen writes names as they're given; values fit their tile)
    float k = clean_k();
    ImGui::PushID(label);
    grid_place();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = g_tile_w, h = g_tile_h, pad = 18 * k, nfs = 17 * k, vfs = 17 * k;
    bool sw = g_as_switch;
    g_as_switch = false;
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));  // (the ring is drawn here)
    bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    float q_bottom = ImGui::GetItemRectMax().y;
    grid_placed();
    if (g_take_first) {  // (opt_focus_first: the page's top in view, its first heading too)
        g_take_first = false;
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
        ImGui::SetScrollY(0);
    }
    bool off = g_next_disabled;
    g_next_disabled = false;
    bool hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible;
    int step = clicked && !off ? 2 : 0;
    g_held = false;
    // The controller and the keys move across the grid with left / right too, so a value (arrows) changes in two steps:
    // A (Enter) on its tile starts changing it, left / right change it, A or B (Esc) again - or moving off it - ends.
    // A switch or a check box flips with A; the mouse steps a value at once (the ‹ button back, the rest on).
    ImGuiID id = ImGui::GetItemID();
    if (g_edit == id && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        g_edit = 0, g_edit_back = ImGui::GetFrameCount();  // (B ends the change, it doesn't close Settings: opt_busy)
    if (g_edit == id && (!foc || off)) g_edit = 0;
    bool by_mouse = clicked && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && hov;
    if (arrows && clicked && !by_mouse && !off) {
        g_edit = g_edit == id ? 0 : id;
        step = 0;
    }
    bool editing = g_edit == id;
    if (editing) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft) ||
            ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
            step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight) ||
            ImGui::IsKeyPressed(ImGuiKey_RightArrow))
            step = 1;
        for (ImGuiKey key : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickLeft,
                             ImGuiKey_GamepadLStickRight, ImGuiKey_LeftArrow, ImGuiKey_RightArrow}) {
            if (ImGui::GetKeyData(key)->DownDuration > 1.0f) g_held = true;
            ImGui::SetKeyOwner(key, id);  // (not the grid's: the value's)
        }
        for (ImGuiKey key : {ImGuiKey_GamepadFaceRight, ImGuiKey_Escape})
            ImGui::SetKeyOwner(key, id);  // (ImGui's own Back would take the cursor off the tile first)
    }
    std::string d = desc ? desc : "";
    if (foc) g_desc_focus = d, g_name_focus = label, g_hint = !arrows || off ? "" : editing ? "Left / right: change it.  Select again: done."
                                                                           : "Select it to change it.";
    if (hov) g_desc_hover = d, g_name_hover = label;
    if (g_desc_first.empty() && !d.empty()) g_desc_first = d, g_name_first = label;
    if (foc && g_info_moving && q_bottom > ImGui::GetWindowPos().y + ImGui::GetWindowHeight()) ImGui::SetScrollHereY(1.0f);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 q(p.x + w, p.y + h);
    bool lit = (hov || foc) && !off;
    float alpha = off ? 0.42f : 1.0f, r = 14 * k;
    dl->AddRectFilled(p, q, clean::u32(lit ? clean::surface_hi : clean::surface), r);
    dl->AddRect(p, q, clean::u32(lit ? clean::mix(clean::border, clean::text_faint, 0.5f) : clean::border), r, 0, fmaxf(1.0f, k));
    if (foc) clean::focus_ring(dl, p, q, r, k);
    // the name, at the top (two lines at most)
    {
        std::string n = label;
        float nw = w - pad * 2;
        ImVec2 z = clean::measure(clean::f_semibold, nfs, n.c_str(), nw);
        while (z.y > nfs * 2.6f && n.size() > 4) n = n.substr(0, n.size() - 4) + "\xE2\x80\xA6", z = clean::measure(clean::f_semibold, nfs, n.c_str(), nw);
        clean::draw_text(dl, clean::f_semibold, nfs, ImVec2(p.x + pad, p.y + pad - 2 * k), clean::u32(clean::text, alpha), n.c_str(), nw);
    }
    // along the bottom: the value on the left, the control on the right
    float cy = q.y - pad - 13 * k, left = p.x + pad, right = q.x - pad, cw = 0;
    ImU32 vcol = clean::u32(changed ? clean::gold : clean::text_dim, alpha);
    if (check >= 0 && sw) {  // a switch, On / Off beside it
        float sw_w = 46 * k, sw_h = 26 * k;
        ImVec2 a(right - sw_w, cy - sw_h * 0.5f), b(right, cy + sw_h * 0.5f);
        dl->AddRectFilled(a, b, clean::u32(check ? clean::accent : clean::border, alpha), sw_h * 0.5f);
        dl->AddCircleFilled(ImVec2(check ? b.x - sw_h * 0.5f : a.x + sw_h * 0.5f, cy), sw_h * 0.5f - 3 * k, clean::u32(clean::text, alpha), 24);
        const char *t = check ? "On" : "Off";
        ImVec2 z = clean::measure(clean::f_semibold, vfs, t);
        clean::draw_text(dl, clean::f_semibold, vfs, ImVec2(left, cy - z.y * 0.5f), clean::u32(check ? (changed ? clean::gold : clean::text) : clean::text_dim, alpha), t);
        cw = sw_w;
    } else if (check >= 0) {  // a check box
        float z = 24 * k;
        ImVec2 a(right - z, cy - z * 0.5f), b(right, cy + z * 0.5f);
        if (check) {
            dl->AddRectFilled(a, b, clean::u32(clean::accent, alpha), 6 * k);
            clean::icon(dl, clean::I_CHECK, ImVec2((a.x + b.x) * 0.5f, cy), z * 0.95f, clean::u32(ImVec4(1, 1, 1, 1), alpha));
        } else
            dl->AddRect(a, b, clean::u32(clean::text_faint, alpha), 6 * k, 0, fmaxf(1.5f, 1.5f * k));
        cw = z;
    } else if (arrows) {  // two round buttons, ‹ and ›: a click on the left one steps back, anywhere else on
        float br = 14 * k, ch = 5 * k, t = fmaxf(1.5f, 2 * k);
        ImVec2 c0(right - br * 3 - 6 * k, cy), c1(right - br, cy);
        bool on_left = ImGui::GetIO().MousePos.x < c0.x + br + 3 * k && ImGui::GetIO().MousePos.x > c0.x - br - 6 * k &&
                       fabsf(ImGui::GetIO().MousePos.y - cy) < br + 6 * k;
        if (by_mouse && !off) step = on_left ? -1 : 1;
        ImU32 fill = clean::u32(editing ? clean::accent : lit ? clean::border : clean::mix(clean::surface, clean::border, 0.6f), alpha);
        ImU32 acol = clean::u32(lit || editing ? clean::text : clean::text_dim, alpha);
        dl->AddCircleFilled(c0, br, fill, 24);
        dl->AddCircleFilled(c1, br, fill, 24);
        dl->AddLine(ImVec2(c0.x + ch * 0.45f, cy - ch), ImVec2(c0.x - ch * 0.55f, cy), acol, t);
        dl->AddLine(ImVec2(c0.x - ch * 0.55f, cy), ImVec2(c0.x + ch * 0.45f, cy + ch), acol, t);
        dl->AddLine(ImVec2(c1.x - ch * 0.45f, cy - ch), ImVec2(c1.x + ch * 0.55f, cy), acol, t);
        dl->AddLine(ImVec2(c1.x + ch * 0.55f, cy), ImVec2(c1.x - ch * 0.45f, cy + ch), acol, t);
        cw = br * 4 + 6 * k;
        vcol = clean::u32(changed ? clean::gold : clean::text, alpha);
    }
    if (!value_in.empty()) {
        std::string v = clean::fit(clean::f_semibold, vfs, value_in, right - left - cw - (cw > 0 ? 12 * k : 0));
        ImVec2 z = clean::measure(clean::f_semibold, vfs, v.c_str());
        clean::draw_text(dl, clean::f_semibold, vfs, ImVec2(left, cy - z.y * 0.5f), vcol, v.c_str());
    }
    ImGui::PopID();
    return step;
}

bool opt_toggle(const char *label, bool *v, bool def, const char *desc) {
    g_as_switch = true;
    if (!row(label, "", *v != def, desc, true, false, *v)) return false;  // (any step flips it)
    *v = !*v;
    return true;
}

bool opt_check(const char *label, bool on, const char *value, const char *desc, bool upper) {
    return row(label, value ? value : "", false, desc, upper, false, on) == 2;
}

bool opt_choice(const char *label, int *v, const char *const *names, int n, int def, const char *desc, bool wrap) {
    int cur = *v >= 0 && *v < n ? *v : 0;
    float widest = 0;
    for (int i = 0; i < n; i++) widest = fmaxf(widest, ImGui::CalcTextSize(names[i]).x);
    int step = row(label, names[cur], cur != def, desc, true, true, -1, widest);
    if (!step) return false;
    int nv = cur + (step == 2 ? 1 : step);
    nv = wrap ? (nv + n) % n : nv < 0 ? 0 : nv >= n ? n - 1 : nv;
    if (nv == cur) return false;
    *v = nv;
    return true;
}

bool opt_slider(const char *label, float *v, float lo, float hi, float step, float def, const char *fmt, const char *desc) {
    char buf[32];
    snprintf(buf, sizeof buf, fmt, *v);
    int s = row(label, buf, fabsf(*v - def) > step * 0.01f, desc, true, true);
    if (!s) return false;
    float eps = step * 0.01f, n = roundf(*v / step) * step + (s == 2 ? step : s * step);
    if (s == 2 && n > hi + eps) n = lo;  // (A / click past the top wraps to the bottom; left / right stop at the ends)
    *v = n < lo ? lo : n > hi ? hi : n;
    return true;
}

bool opt_int(const char *label, int *v, int lo, int hi, int step, int def, const char *fmt, const char *desc,
             const char *lo_name) {
    char buf[48];
    if (lo_name && *v == lo) snprintf(buf, sizeof buf, "%s", lo_name);
    else snprintf(buf, sizeof buf, fmt, *v);
    int s = row(label, buf, *v != def, desc, true, true);
    if (!s) return false;
    int d = s == 2 ? step : s * step * (g_held && hi - lo > 40 * step ? 10 : 1);
    int n = *v + d;
    if (s == 2 && n > hi) n = lo;  // (A / click past the top wraps; left / right stop at the ends)
    n = n < lo ? lo : n > hi ? hi : n;
    if (n == *v) return false;
    *v = n;
    return true;
}

bool opt_button(const char *label, const char *desc) { return row(label, "", false, desc) == 2; }

bool opt_radio(const char *label, bool selected, const char *desc) {
    bool off = g_next_disabled;
    bool chosen = row(label, "", false, desc) == 2;
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (g_clean) {  // (a ring at the tile's bottom right, filled when chosen)
        float k = clean_k(), rr = 11 * k, cx = b.x - 18 * k - rr, cy = b.y - 18 * k - 13 * k;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        ImU32 col = clean::u32(selected ? clean::accent : clean::text_faint, off ? 0.42f : 1.0f);
        dl->AddCircle(ImVec2(cx, cy), rr, col, 24, fmaxf(1.5f, 2 * k));
        if (selected) dl->AddCircleFilled(ImVec2(cx, cy), rr * 0.55f, col, 24);
        return chosen && !selected;
    }
    float r = ImGui::GetFontSize() * 0.32f, cx = b.x - 16 * g_scale - r, cy = (a.y + b.y) * 0.5f;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImU32 col = off ? IM_COL32(150, 160, 178, 255) : selected ? kAccent : theme::u32(theme::mp_line);
    dl->AddCircle(ImVec2(cx, cy), r, col, 0, 2.0f);
    if (selected) dl->AddCircleFilled(ImVec2(cx, cy), r * 0.55f, col);
    return chosen && !selected;
}

bool opt_action(const char *label, const char *value, const char *desc, bool upper) {
    return row(label, value ? value : "", false, desc, upper) == 2;
}

static ImGuiID g_text_editing;  // the text row turned into a field (one at a time)
bool opt_text_editing(const char *label) { return g_text_editing && g_text_editing == ImGui::GetID(label); }

bool opt_text(const char *label, char *buf, size_t cap, const char *hint, const char *desc) {
    ImGuiID &editing = g_text_editing;
    static int focus;        // frames left to give it the keyboard focus
    ImGuiID id = ImGui::GetID(label);
    if (editing != id) {
        // (a long text: as much as fits beside the label, then "..." - the whole of it shows while it's edited)
        std::string shown = buf[0] ? buf : (hint ? hint : "");
        float maxw = ImGui::GetContentRegionAvail().x * 0.55f, fs = ImGui::GetFontSize();
        ImFont *font = ImGui::GetFont();
        if (font->CalcTextSizeA(fs, FLT_MAX, 0, shown.c_str()).x > maxw) {
            const char *rest = NULL;
            float dots = font->CalcTextSizeA(fs, FLT_MAX, 0, "...").x;
            font->CalcTextSizeA(fs, fmaxf(maxw - dots, 0), 0, shown.c_str(), NULL, &rest);
            shown = std::string(shown.c_str(), rest) + "...";
        }
        if (row(label, shown, false, desc) == 2) editing = id, focus = 2;
        return false;
    }
    ImGui::PushID(label);
    ImVec2 p0;
    if (g_clean) {  // (the field along the bottom of its tile, the name over it: the tile keeps its size in the grid)
        float k = clean_k(), pad = 18 * k, r = 14 * k;
        grid_place();
        p0 = ImGui::GetCursorScreenPos();
        ImVec2 q(p0.x + g_tile_w, p0.y + g_tile_h);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, q, clean::u32(clean::surface_hi), r);
        clean::focus_ring(dl, p0, q, r, k);
        clean::draw_text(dl, clean::f_semibold, 17 * k, ImVec2(p0.x + pad, p0.y + pad - 2 * k), clean::u32(clean::text), label,
                         g_tile_w - pad * 2);
        ImGui::SetCursorScreenPos(ImVec2(p0.x + pad, q.y - pad - ImGui::GetFrameHeight() + 4 * k));
        ImGui::SetNextItemWidth(g_tile_w - pad * 2);
    } else
        ImGui::SetNextItemWidth(-1);
    if (focus > 0) ImGui::SetKeyboardFocusHere(), focus--;
    bool done = ui_input_text("##text", buf, cap, ImGuiInputTextFlags_EnterReturnsTrue, hint, label);
    bool field_focused = ImGui::IsItemFocused(), field_active = ImGui::IsItemActive();
    if (g_clean) {
        ImGui::SetCursorScreenPos(p0);
        ImGui::Dummy(ImVec2(g_tile_w, g_tile_h));
        grid_placed();
    }
    if (field_focused) g_desc_focus = desc ? desc : "", g_name_focus = label;
    if (done || ui_input_text_cancelled() || (focus == 0 && !field_active && !osk_is_open())) editing = 0;
    ImGui::PopID();
    return done;
}

void opt_end(void) {
    draw_arrow_rows();
    ImGui::PopStyleVar();
    if (const char *t = getenv("LARECOMP_OPT_SCROLL")) ImGui::SetScrollY(ImGui::GetScrollMaxY() * (float)atof(t));  // (test)
    ImGui::EndChild();
    if (g_clean) {  // the bar under the grid: the hovered tile's name and explanation, else the selected one's
        bool pad = ImGui::GetCurrentContext()->NavCursorVisible;  // (the controller's tile while its cursor shows)
        if (pad && !g_desc_focus.empty()) g_desc_shown = g_desc_focus, g_name_shown = g_name_focus;
        else if (!g_desc_hover.empty()) g_desc_shown = g_desc_hover, g_name_shown = g_name_hover, g_hint = "";
        else if (!g_desc_focus.empty()) g_desc_shown = g_desc_focus, g_name_shown = g_name_focus;
        else if (g_desc_shown.empty()) g_desc_shown = g_desc_first, g_name_shown = g_name_first;
        float k = clean_k();
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImVec2 q(p.x + ImGui::GetContentRegionAvail().x, p.y + g_info_h);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, q, clean::u32(clean::mix(clean::bg, clean::surface, 0.55f)), 14 * k);
        dl->AddRect(p, q, clean::u32(clean::border), 14 * k, 0, fmaxf(1.0f, k));
        if (!g_desc_shown.empty()) {
            dl->PushClipRect(p, q, true);
            float x = p.x + 24 * k, y = p.y + 16 * k;
            clean::draw_text(dl, clean::f_semibold, 15 * k, ImVec2(x, y), clean::u32(clean::text), g_name_shown.c_str());
            if (g_hint[0] && pad) {
                ImVec2 z = clean::measure(clean::f_regular, 14 * k, g_hint);
                clean::draw_text(dl, clean::f_regular, 14 * k, ImVec2(q.x - 24 * k - z.x, y), clean::u32(clean::gold), g_hint);
            }
            clean::draw_text(dl, clean::f_regular, 15 * k, ImVec2(x, y + 15 * k * 1.3f + 4 * k), clean::u32(clean::text_dim),
                             g_desc_shown.c_str(), q.x - p.x - 48 * k);
            dl->PopClipRect();
        }
        ImGui::Dummy(ImVec2(q.x - p.x, g_info_h - 1));
        ImGui::PopID();
        return;
    }
    // the description: the hovered row (mouse) wins, else the selected one (controller), else the last shown
    if (!g_desc_hover.empty()) g_desc_shown = g_desc_hover;
    else if (!g_desc_focus.empty()) g_desc_shown = g_desc_focus;
    else if (g_desc_shown.empty()) g_desc_shown = g_desc_first;
    ImGui::SameLine(0, 0);
    ImVec2 p = ImGui::GetCursorScreenPos(), avail = ImGui::GetContentRegionAvail();
    float gap = 24 * g_scale;
    {   // the description in a pause-screen panel: a cut-corner frame with the dot grid behind
        ImDrawList *dl = ImGui::GetWindowDrawList();
        ImVec2 a(p.x + gap, p.y + 2 * g_scale), b(p.x + avail.x - 2 * g_scale, p.y + avail.y - 2 * g_scale);
        float cut = 22 * g_scale;
        theme::chamfer_fill(dl, a, b, cut, IM_COL32(232, 240, 252, 235));
        theme::dot_grid(dl, a, b, 22 * g_scale, theme::u32(theme::mp_line, 0.10f));
        theme::chamfer_line(dl, a, b, cut, theme::u32(theme::mp_line, 0.70f), 1.5f * g_scale);
        float in = 6 * g_scale;  // (a second, fainter line inside, as the game's frames)
        theme::chamfer_line(dl, ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), cut - in * 0.4f,
                            theme::u32(theme::mp_line, 0.22f), 1.0f);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x + gap, p.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(26 * g_scale, 18 * g_scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##desc", ImVec2(0, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoNav);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::SetWindowFontScale(1.3f);  // (the description reads at a glance)
    ImGui::PushTextWrapPos(0);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::mp_text);
    ImGui::TextUnformatted(g_desc_shown.c_str());
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::SetWindowFontScale(1.0f);
    ImGui::EndChild();
    ImGui::PopID();
}
