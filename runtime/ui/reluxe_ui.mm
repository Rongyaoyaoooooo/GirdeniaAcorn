// The in-game menu's lettering (reluxe_ui.h): the game's menus put their words on the sky white, with a dark outline.
#include "reluxe_ui.h"

#include <cmath>

namespace reluxe {
static const float PI = 3.14159265f;
static float mix(float a, float b, float f) { return a + (b - a) * f; }
static ImU32 rgba(float r, float g, float b, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a)); }

void glass_text(ImDrawList *dl, ImFont *font, float size, ImVec2 p, const char *t, float lit, float alpha) {
    float e = size * 0.07f;
    for (int i = 0; i < 12; i++) {
        float a = i * 2 * PI / 12;
        dl->AddText(font, size, ImVec2(p.x + cosf(a) * e, p.y + sinf(a) * e + e * 0.4f), rgba(0.06f, 0.08f, 0.20f, 0.85f * alpha), t);
    }
    dl->AddText(font, size, p, rgba(1.0f, mix(1.0f, 0.88f, lit), mix(1.0f, 0.30f, lit), alpha), t);
}
}  // namespace reluxe
