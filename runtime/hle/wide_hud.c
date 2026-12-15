// The HUD's side pieces out to the sides of a picture wider than 16:9 (Video > HUD position; runtime/hle/gvk_wide.c has
// the rest). Both games build the HUD from layout files (.blo), each a screen of its own with one piece or side of it:
// noted by name as it's loaded, and moved as it's drawn (tools/patches.py).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../settings.h"
#include "../title.h"

double output_scale_shape(void);

typedef enum { MIDDLE = 0, LEFT = -1, RIGHT = 1 } Side;
static const struct { const char *name; Side side; } g_files[] = {
    // Pikmin 1: the captain; the counters and the day (challenge mode: its own)
    {"screen/blo/play10.blo", LEFT}, {"screen/blo/play_day.blo", RIGHT}, {"screen/blo/play_cha.blo", RIGHT},
    // Pikmin 2: the captains, the sprays; the counters and the day, the treasure sensor, the Pokos; two players' own
    {"orima.blo", LEFT}, {"doping.blo", LEFT}, {"gr_pikmin.blo", RIGHT}, {"cave_pikmin.blo", RIGHT}, {"sensor.blo", RIGHT},
    {"grand_cave_poko.blo", RIGHT}, {"2P_challenge_poko.blo", RIGHT}, {"challenge_1P.blo", LEFT}, {"challenge_2P.blo", LEFT},
    // (in the middle: both games' sun)
};
// Screens on the screen now (the last ones loaded: a place of them used again is another one's)
static struct { uint64_t screen; Side side; } g_screens[16];
static int g_next;

// Every screen's file, and which were drawn this frame and the last: what the player is doing (hud_in_play)
#define SCREENS 512
static struct { uint64_t screen; char name[20]; uint32_t drawn; } g_all[SCREENS];  // (by address: open addressing, the oldest goes)
static uint32_t g_frame = 1;
static _Atomic bool g_play;
static int all_slot(uint64_t screen) {
    int s = (int)(screen / 8 * 2654435761u >> 12 & (SCREENS - 1));
    for (int i = 0; i < 24; i++, s = (s + 1) & (SCREENS - 1)) if (g_all[s].screen == screen || !g_all[s].screen) return s;
    return s;
}
static void seen(uint64_t screen) {
    int s = all_slot(screen);
    if (g_all[s].screen == screen) g_all[s].drawn = g_frame;
}
void hud_frame(void) {  // (a picture is done: gvk_wide.c wide_frame)
    if (ENV("LARECOMP_WIDE_LOG")) {
        static char last[600];
        char now[600] = "";
        for (int i = 0; i < SCREENS; i++)
            if (g_all[i].screen && g_all[i].drawn == g_frame && !strstr(now, g_all[i].name)) strncat(now, g_all[i].name, sizeof now - strlen(now) - 2), strcat(now, " ");
        if (strcmp(now, last)) LOG("[wide] drawn: %s\n", now), strcpy(last, now);
    }
    // In play: the HUD is there and no other screen is. (Pikmin 1 draws its menus, messages and pictures of them over the
    // HUD, or without it; Pikmin 2's HUD goes while anything else is up. The games draw every other picture.)
    static uint32_t hud, other;
    for (int i = 0; i < SCREENS; i++) {
        if (!g_all[i].screen || g_all[i].drawn != g_frame) continue;
        const char *n = g_all[i].name;
        if (!strncmp(n, "play", 4) ? strcmp(n, "play_day") != 0 : !strcmp(n, "orima") || !strncmp(n, "challenge_", 10)) hud = g_frame;
        else if (title_index() == TITLE_PIKMIN1 && strncmp(n, "play", 4) && strncmp(n, "count", 5) && strncmp(n, "sund", 4)) other = g_frame;
    }
    g_play = hud && g_frame - hud < 6 && !(other && g_frame - other < 6);
    g_frame++;
}
bool hud_in_play(void) { return g_play; }

static void note(uint64_t screen, uint64_t name_at) {
    const char *name = (const char *)(uintptr_t)name_at;
    {
        const char *file = name ? strrchr(name, '/') : NULL;
        int s = all_slot(screen);
        g_all[s].screen = screen, g_all[s].drawn = 0;
        snprintf(g_all[s].name, sizeof g_all[s].name, "%s", file ? file + 1 : name ? name : "");
        char *dot = strrchr(g_all[s].name, '.');
        if (dot) *dot = 0;
    }
    Side side = MIDDLE;
    if (name)
        for (size_t i = 0; i < sizeof g_files / sizeof *g_files; i++) if (!strcmp(name, g_files[i].name)) side = g_files[i].side;
    if (ENV("LARECOMP_WIDE_LOG")) LOG("[wide] screen %llx: %s, side %d\n", (unsigned long long)screen, name ? name : "?", side);
    for (int i = 0; i < 16; i++) if (g_screens[i].screen == screen) g_screens[i].screen = 0;
    if (!side) return;
    g_screens[g_next].screen = screen, g_screens[g_next].side = side;
    g_next = (g_next + 1) % 16;
}
// How far out in the games' 2D, whose 16:9 is `width` units wide
static float shift(uint64_t screen, float width) {
    Side side = MIDDLE;
    for (int i = 0; i < 16; i++) if (g_screens[i].screen == screen) side = g_screens[i].side;
    if (!side || g_settings.hud == HUD_MIDDLE) return 0;
    double shape = output_scale_shape();
    if (g_settings.hud == HUD_21_9) shape = fmin(shape, 4.0 / 3);
    return (float)(side * (shape - 1) * width / 2);
}

void rt_hud_load1(Cpu *c) { note(c->x[0], c->x[1]); }  // (the screen, the file's name)
void rt_hud_load2(Cpu *c) { note(c->x[2], c->x[1]); }  // (the group it's added to, the file's name, the screen)
static bool g_moved;  // Pikmin 1's screen being drawn is one moved out
void rt_hud_draw1(Cpu *c) {  // (screen, x, y, ..)
    seen(c->x[0]);
    float d = shift(c->x[0], 640);
    g_moved = d != 0;
    c->x[1] = (uint32_t)((int32_t)c->x[1] + (int32_t)lroundf(d));
}
void rt_hud_draw2(Cpu *c) {  // (screen; x and y as floats)
    seen(c->x[0]);
    uint32_t b = (uint32_t)c->v[0];
    float x;
    memcpy(&x, &b, 4);
    x += shift(c->x[0], 608);
    memcpy(&b, &x, 4);
    c->v[0] = b;
}

// Pikmin 1 parks parts of its menus beside the 16:9 picture, where a wider one would show them: a picture, window or text
// wholly out there isn't drawn. (Pikmin 2's: gvk_wide.c place.) Its pane (P2DPane) has its kind at 0x10 (0x10: a group),
// its box at 0x20 (four shorts, in its parent's units), its own matrix at 0x90 (4 x 4 by rows, the last frame's) and its
// place in the tree at 0x110 (the parent's, whose pane is at 0x18).
int rt_pane_off(Cpu *c) {
    if (g_moved || output_scale_shape() < 1.001) return false;
    const uint8_t *p = (const uint8_t *)(uintptr_t)c->x[0];
    const uint64_t tree = *(const uint64_t *)(p + 0x110);
    if (*(const uint16_t *)(p + 0x10) <= 0x10 || !tree) return false;
    const float *own = (const float *)(p + 0x90);
    if (fabsf(own[11]) > 1) return false;  // (nearer or farther than the 2D's plane)
    const uint8_t *up = (const uint8_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(tree + 0x18);
    if (!up) return false;
    const float *m = (const float *)(up + 0x90);
    const int16_t *box = (const int16_t *)(p + 0x20);
    float lo = INFINITY, hi = -INFINITY;
    for (int i = 0; i < 4; i++) {
        float x = box[i & 1 ? 2 : 0] + (float)(int32_t)c->x[1], y = box[i & 2 ? 3 : 1] + (float)(int32_t)c->x[2], at = m[0] * x + m[1] * y + m[3];
        lo = fminf(lo, at), hi = fmaxf(hi, at);
    }
    return lo > 648 || hi < -8;
}

RT_ON_RESET(wide_hud_reset) { memset(g_screens, 0, sizeof g_screens), g_next = 0; }
