// What the runtime asks about the running game: the renderers' frame logs, frame pacing and the window's framing.
// Pikmin 1 and 2 (v1.1.0) have no symbols of their own for the game's code: hooks are found by address, per game, as
// they're worked out. Until then the answers here are the neutral ones - no area name, never "in play", the game's
// own frame rate and picture shape.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../kernel.h"
#include "../platform.h"
#include "../settings.h"
#include "../title.h"
#include "atmocheats.h"

int g_start_screen;  // runtime/ui/launcher.mm: the start screen is up - before the first boot nothing is loaded

// Where the player is, for the logs and the Discord status: by the files the games open as they go somewhere
typedef struct { int game; const char *in, *name; } Place;
static const Place g_places[] = {
    {1, "/courses/practice/", "The Impact Site"}, {1, "/courses/stage1/", "The Forest of Hope"},
    {1, "/courses/stage2/", "The Forest Navel"}, {1, "/courses/stage3/", "The Distant Spring"},
    {1, "/courses/laststage/", "The Final Trial"}, {1, "/cinemas/titles/", "the title"}, {1, "/cinemas/opening/", "the opening"},
    // (a cave's layout is read as it's entered, the area around it on the way back out)
    {2, "/caveinfo/us/tutorial_1", "Emergence Cave"}, {2, "/caveinfo/us/tutorial_2", "Subterranean Complex"},
    {2, "/caveinfo/us/tutorial_3", "Frontier Cavern"}, {2, "/caveinfo/us/forest_1", "Hole of Beasts"},
    {2, "/caveinfo/us/forest_2", "White Flower Garden"}, {2, "/caveinfo/us/forest_3", "Bulblax Kingdom"},
    {2, "/caveinfo/us/forest_4", "Snagret Hole"}, {2, "/caveinfo/us/yakushima_1", "Citadel of Spiders"},
    {2, "/caveinfo/us/yakushima_2", "Glutton's Kitchen"}, {2, "/caveinfo/us/yakushima_3", "Shower Room"},
    {2, "/caveinfo/us/yakushima_4", "Submerged Castle"}, {2, "/caveinfo/us/last_1", "Cavern of Chaos"},
    {2, "/caveinfo/us/last_2", "Hole of Heroes"}, {2, "/caveinfo/us/last_3", "Dream Den"},
    {2, "/caveinfo/us/ch_", "challenge mode"}, {2, "/caveinfo/us/vs_", "2-player battle"},
    {2, "/map/tutorial/", "Valley of Repose"}, {2, "/map/forest/", "Awakening Wood"}, {2, "/map/yakushima/", "Perplexing Pool"},
    {2, "/map/last", "Wistful Wild"}, {2, "/map/zukan/", "the Piklopedia"}, {2, "/worldmap.szs", "the world map"}, {2, "/title.szs", "the title"},
};
static _Atomic(const char *) g_place;
const char *game_level_name(void) { const char *p = g_place; return p ? p : "-"; }
const char *game_map_now(void) { return game_level_name(); }
bool game_in_battle(void) { return false; }

// Each file the game opens (services/fs.c)
void game_romfs_read(const char *path) {
    if (ENV("LARECOMP_FILES_LOG")) LOG("[files] %s\n", path);  // (debug)
    const int game = !strcmp(title_now()->key, "liftoff1") ? 1 : !strcmp(title_now()->key, "liftoff2") ? 2 : 0;
    for (size_t i = 0; i < sizeof g_places / sizeof *g_places; i++) {
        if (g_places[i].game != game || !strstr(path, g_places[i].in)) continue;
        if (g_place == g_places[i].name) return;
        g_place = g_places[i].name;
        extern uint64_t renderer_present_count(void);
        LOG("[state] %s (frame %llu)\n", g_places[i].name, (unsigned long long)renderer_present_count());
        return;
    }
}
RT_ON_RESET(place_reset) { g_place = NULL; }

// The game's frames per second: its own (both run at 30)
int game_frame_rate(void) { return 30; }

// Built-in mods (tools/patches.py VARIANTS) and the code patches that are theirs (runtime/mods.c): none
int rt_mod(int id) { (void)id; return 0; }
int rt_known_patch(uint64_t addr, uint32_t word) { (void)addr, (void)word; return 0; }

// Changes to the game's own files as it opens them (services/fs.c builtin_file_changes): none
int rt_file_changes(const char *path, const RtWordChange **out) { (void)path, (void)out; return 0; }

// The simulation's stats (runtime/nvn/vulkan/exec.c renderer_stats): not hooked yet, so presented frames stand in
static _Atomic uint64_t g_ticks_total, g_sim_ns;
uint64_t game_ticks_total(void) { return g_ticks_total; }
uint64_t game_sim_ns(void) { return g_sim_ns; }
uint64_t game_update_busy_ns(void) { return 0; }  // (the update thread's work per frame: not known yet)

// Fast-forward (Gameplay tab; its binding on the Controls tab: the right stick's press, ` on the keyboard): while it's
// held - or from one press to the next, with Fast-forward: Press - the game's frames come g_settings.ff_speed times
// as often (0: as fast as the computer goes), game_pace_present's deadline and the display's vsync (runtime/hle/vi.c)
// both sooner. Not on the start screen, nor while the overlay menu is up.
// With it on, A held repeats (input.c fill_state): text goes by without pressing A for every line.
_Atomic int g_game_turbo;  // fast-forward's speed now: 0 off, else times the game's own (FF_UNPACED: unpaced)
#define FF_UNPACED 1000
static void game_ff_frame(void) {
    extern bool input_ff_held(void);  // runtime/hle/input.c: the binding held (not while the overlay menu is up)
    extern bool menu_input_captured(void);
    bool held = !g_start_screen && input_ff_held();
    static bool was_held, toggled;
    if (!g_settings.ff_toggle) toggled = false;
    else if (held && !was_held) toggled = !toggled;
    was_held = held;
    if (menu_input_captured() || g_start_screen) toggled = false;
    bool on = g_settings.ff_toggle ? toggled : held;
    int speed = !on ? 0 : g_settings.ff_speed <= 0 ? FF_UNPACED : g_settings.ff_speed;
    static uint64_t since, frames;
    if (speed) frames++;
    if (speed == g_game_turbo) return;
    static int nlog;
    if (nlog < 400) {
        nlog++;
        if (!g_game_turbo) {
            since = plat_now_ns(), frames = 0;
            char sp[16];
            snprintf(sp, sizeof sp, "%dx", speed);
            LOG("[ff] fast-forward on (%s, %s) in %s\n", speed == FF_UNPACED ? "as fast as it goes" : sp,
                g_settings.ff_toggle ? "pressed" : "held", game_level_name());
        } else if (!speed) {
            double secs = (plat_now_ns() - since) / 1e9;
            LOG("[ff] fast-forward off after %.1f s: %llu frames, %.0f a second\n", secs, (unsigned long long)frames,
                secs > 0 ? frames / secs : 0.0);
        } else LOG("[ff] fast-forward speed %d\n", speed);
        if (nlog == 400) LOG("[ff] (no more lines about fast-forward)\n");
    }
    g_game_turbo = speed;
}

// The Switch presents at the display's vsync times the window's present interval and blocks until then; the host
// waits for the frame's deadline the same way (runtime/hle/gvk.c vkQueuePresentKHR). A frame later than a few periods
// starts the schedule over instead of rushing to catch up. The present is also the game's one known per-frame point:
// the mods' Atmosphere cheats run there (runtime/hle/atmocheats.c).
void game_pace_present(int interval) {
    static int once;
    game_ff_frame();
    // (not movie.c's movie_skip_frame: these games' HD videos are only the picture of the original's movie, which keeps the
    // time, the sound and the subtitles - ended by itself, the picture stood still under them. They skip movies themselves.)
    if (!once++) {
        extern KThread *kernel_current_thread(void);
        KThread *t = kernel_current_thread();
        LOG("[pace] frames presented by thread %x\n", t ? t->handle : 0);
    }
    atmo_cheats_frame();
    {   // (test) LARECOMP_MEMSCAN: runtime/hle/memscan.c
        extern void memscan_frame(uint64_t);
        extern uint64_t renderer_present_count(void);
        memscan_frame(renderer_present_count());
    }
    static uint64_t next;
    int ff = g_game_turbo;
    uint64_t vsyncs = (uint64_t)(1e9 * (interval > 0 ? interval : 1) / 60), period = vsyncs;
    if (ff) period = ff >= FF_UNPACED ? 0 : vsyncs / (uint64_t)ff;
    uint64_t now = plat_now_ns();
    if (!next || now > next + 4 * period) next = now;
    else plat_sleep_until_ns(next);
    // (idle, not work: the frame pacing's busy time - runtime/nvn/vulkan/exec.c vk_pace_frame - leaves it out)
    extern __thread uint64_t g_blocked_ns;
    g_blocked_ns += plat_now_ns() - now;
    next += period;
    g_ticks_total++;
    g_sim_ns += vsyncs;
}

// Hagi's assertion reporter was called (tools/patches.py): its arguments, the ones that are text as text. Most are the
// library stopping itself; the caller's address says which check it was.
void rt_hagi_assert(Cpu *c) {
    static _Atomic int n;
    if (n++ >= 50) return;
    char line[1200];
    int l = snprintf(line, sizeof line, "[game] Hagi assertion from %llx:", (unsigned long long)c->x[30]);
    for (int i = 0; i < 8 && l < (int)sizeof line - 1; i++) {
        uint64_t v = c->x[i];
        const char *t = v >= MAIN_BASE + 0x1000 && v < SDK_BASE ? (const char *)(uintptr_t)v : NULL;  // (main's own data)
        int k = 0;
        while (t && k < 300 && (unsigned char)t[k] >= 0x20 && (unsigned char)t[k] < 0x7F) k++;
        if (k >= 2 && (!t[k] || t[k] == '\n')) l += snprintf(line + l, sizeof line - (size_t)l, " \"%.*s\"", k, t);
        else l += snprintf(line + l, sizeof line - (size_t)l, " %llx", (unsigned long long)v);
    }
    LOG("%s\n", line);
}

// What these games have no hooks for yet
int rt_skip_cinematics(void) { return 0; }
int rt_fov(void) { return g_settings.fov; }
bool hud_in_play(void);  // wide_hud.c
bool game_in_play(void) { return hud_in_play(); }
bool game_played_recently(uint64_t frames) { (void)frames; return false; }
uint64_t game_screens_seen_ns(void) { return 0; }
void game_gui_screen(int *now, int *before) { *now = *before = 0; }
bool game_message_screen(void) { return false; }
bool game_map_screen(void) { return false; }
float rt_gun_view_scale(void) { return 1.0f; }
uint64_t game_player(void) { return 0; }
bool game_temporal_upscalers(void) { return false; }  // (DLSS, FSR 3 / 4: they need the scene's depth and motion)

// Cheats (Cheats tab; where the games' code asks: tools/patches.py)
static float s_reg(const Cpu *c, int r) {
    uint32_t b = (uint32_t)c->v[r];
    float f;
    memcpy(&f, &b, 4);
    return f;
}
static void cheat_used(const char *what, float n) {
    static int said;
    if (said++ < 20) LOG("[cheat] %s (%g)\n", what, n);
}
int rt_cheat_hit(Cpu *c, int fixed) {  // Pikmin 1: a captain is hit for s0 (fixed: 10)
    if (!g_settings.cheat_inf_hp) return 0;
    cheat_used("a captain's hit not taken", fixed ? 10 : s_reg(c, 0));
    return 1;
}
void rt_cheat_damage2(Cpu *c) {  // Pikmin 2: the same
    if (!g_settings.cheat_inf_hp) return;
    cheat_used("a captain's hit not taken", s_reg(c, 0));
    c->v[0] = 0;
}
static void clock_log(uint64_t at) {  // (debug) LARECOMP_CLOCK_LOG=1: the game's time of day now and then
    static int n;
    if (ENV("LARECOMP_CLOCK_LOG") && n++ % 300 == 0) LOG("[clock] %.4f o'clock%s\n", *(const float *)(uintptr_t)at, g_settings.cheat_stop_day ? " (stopped)" : "");
}
void rt_cheat_clock1(Cpu *c) {  // Pikmin 1's clock, about to go on at s0 times its speed
    clock_log(c->x[0] + 0x18);
    if (g_settings.cheat_stop_day) c->v[0] = 0;
}
int rt_cheat_clock2(Cpu *c) {  // Pikmin 2's: stays where it is
    clock_log(c->x[0] + 0x2ec);
    return g_settings.cheat_stop_day;
}

// The picture's shape: wider than the games' 16:9 in a window that is, unless the Video tab says otherwise
// (runtime/hle/gvk_wide.c)
bool widescreen_allowed(void) { return !title_now()->nvn && g_settings.aspect == ASPECT_UNLOCKED; }

// The NVN renderer's questions about the game's 2D (runtime/nvn/vulkan/exec.c): these games draw with Vulkan
// themselves (runtime/hle/gvk.c), so nothing of theirs goes through it
bool game_hud_near(float x0, float x1, float y0, float y1) { (void)x0, (void)x1, (void)y0, (void)y1; return false; }
void game_hud_learn(float x0, float x1, float y0, float y1, float tx, float ty) {
    (void)x0, (void)x1, (void)y0, (void)y1, (void)tx, (void)ty;
}
bool game_hud_holds(float x0, float x1, float y0, float y1, float tx, float ty) {
    (void)x0, (void)x1, (void)y0, (void)y1, (void)tx, (void)ty;
    return false;
}
int game_ui_hide_parked(void) { return 0; }
bool game_ui_menu(void) { return false; }
float game_hud_shift(void) { return 0; }
double game_ui_widened(void) { return 1.0; }

void game_hooks_init(void) {  // (each boot, after dispatch_init)
    extern void motion_hooks_init(void);  // runtime/hle/motion.c
    motion_hooks_init();
}

// The Discord status (runtime/discord.c): which of the games is being played. False: none yet.
bool game_presence(char *details, size_t dcap, char *state, size_t scap) {
    extern uint64_t renderer_present_count(void);
    if (g_start_screen || !renderer_present_count()) return false;
    snprintf(details, dcap, "%s", title_now()->port);
    const char *at = g_place;
    if (scap) snprintf(state, scap, "%s", at && at[0] >= 'A' && at[0] <= 'Z' ? at : "");  // (an area, not "the title")
    return true;
}
