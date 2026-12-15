// What the runtime asks about the running game: the renderers' frame logs, frame pacing and the window's framing.
// New Super Mario Bros. U Deluxe (v1.0.0) has no symbols of its own for the game's code: hooks are found by address as
// they're worked out. Until then the answers here are the neutral ones.
#include <math.h>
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

// Where the player is, for the logs and the Discord status: by the files the game opens as it goes somewhere - a
// level is Course/<world>-<number>.sarc (worlds 1-9 the game's, 11-19 New Super Luigi U's, 40 and up the challenges,
// Boost Rush and Coin Battle), the title screen's own course is 1-39, the world map loads its CS_W models
static const char *const k_worlds[10] = {"", "Acorn Plains", "Layer-Cake Desert", "Sparkling Waters", "Frosted Glacier",
                                         "Soda Jungle", "Rock-Candy Mines", "Meringue Clouds", "Peach's Castle", "Superstar Road"};
static char g_place_buf[2][96];
static _Atomic(const char *) g_place;
const char *game_level_name(void) { const char *p = g_place; return p ? p : "-"; }
const char *game_map_now(void) { return game_level_name(); }
bool game_in_battle(void) { return false; }

static void place_set(const char *name) {
    const char *now = g_place;
    if (now && !strcmp(now, name)) return;
    static int k;
    k ^= 1;
    snprintf(g_place_buf[k], sizeof g_place_buf[k], "%s", name);
    g_place = g_place_buf[k];
    extern uint64_t renderer_present_count(void);
    LOG("[state] %s (frame %llu)\n", g_place_buf[k], (unsigned long long)renderer_present_count());
}

// Each file the game opens (services/fs.c)
void game_romfs_read(const char *path) {
    if (ENV("LARECOMP_FILES_LOG")) LOG("[files] %s\n", path);  // (debug)
    if (*path == '/') path++;
    int w, n;
    char name[96];
    if (sscanf(path, "Course/%d-%d.sarc", &w, &n) == 2) {
        if (w == 1 && n == 39) snprintf(name, sizeof name, "the title");
        else if (w >= 1 && w <= 9) snprintf(name, sizeof name, "%s, course %d-%d", k_worlds[w], w, n);
        else if (w >= 11 && w <= 19) snprintf(name, sizeof name, "New Super Luigi U: %s, course %d-%d", k_worlds[w - 10], w - 10, n);
        else snprintf(name, sizeof name, "Challenges and extras, course %d-%d", w, n);
        place_set(name);
    } else if (!strncmp(path, "RDashRes/Course/", 16)) {
        place_set("Boost Rush");
    } else if (!strncmp(path, "Model/CS_W1.", 12)) {
        place_set("the world map");
    }
}
RT_ON_RESET(place_reset) { g_place = NULL; }

// The game's frames per second: its own (60)
int game_frame_rate(void) { return 60; }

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
    extern void cheats_frame(void);  // runtime/hle/cheats.c: the Cheats tab's, on the game's data
    cheats_frame();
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

// What these games have no hooks for yet
int rt_skip_cinematics(void) { return 0; }
int rt_fov(void) { return g_settings.fov; }
bool game_in_play(void) { const char *p = g_place; return p && strstr(p, "course"); }  // (in a level)
bool game_played_recently(uint64_t frames) { (void)frames; return false; }
uint64_t game_screens_seen_ns(void) { return 0; }
void game_gui_screen(int *now, int *before) { *now = *before = 0; }
bool game_message_screen(void) { return false; }
bool game_map_screen(void) { return false; }
float rt_gun_view_scale(void) { return 1.0f; }
uint64_t game_player(void) { return 0; }
bool game_temporal_upscalers(void) { return false; }  // (DLSS, FSR 3 / 4: they need the scene's depth and motion)

// Ultrawide (Video tab "Aspect ratio"): with a window wider than 16:9 the renderer makes the game's screen-shaped targets
// that much wider (runtime/nvn/output_scale.c reshape) and the game's cameras see that much more to the sides. Every
// camera's projection - the gameplay's, the backgrounds', the HUD layouts' - is set through sead's
// PerspectiveProjection::set (main 0xb0c42c: near s0, far s1, vertical field of view s2, aspect s3), which calls
// rt_projection_aspect32 first (tools/gen32.py HOOKS): a 16:9 aspect becomes 16:9 times the window's extra width
// (output_scale_shape: 1 at 16:9 or with Original 16:9), the vertical field of view stays, so the view widens. Other
// aspect ratios (pictures of their own) are left alone. LARECOMP_NO_WIDE=1: 16:9 always.
bool widescreen_allowed(void) {
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_NO_WIDE") != NULL;
    return g_settings.aspect == ASPECT_UNLOCKED && !off;
}
void rt_projection_aspect32(Cpu *c) {
    extern double output_scale_shape(void);
    uint32_t *s = (uint32_t *)c->v;  // (s0.. as 32-bit lanes)
    float a;
    memcpy(&a, &s[3], 4);
    const float base = 16.0f / 9.0f;
    if (fabsf(a - base) > 1e-4f || !widescreen_allowed()) return;
    float shape = (float)output_scale_shape(), want = base * shape;
    if (want == a) return;
    memcpy(&s[3], &want, 4);
    static float logged;
    if (want != logged) LOG("[wide] projections 16:9 -> %.3f:1\n", want), logged = want;
}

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
// The game's 2D drawn in the window's shape by itself: its layouts' cameras are widened like the world's
// (rt_projection_aspect32), so the renderer boxes none of it (exec.c ui_boxed)
double game_ui_widened(void) {
    extern double output_scale_shape(void);
    double k = widescreen_allowed() ? output_scale_shape() : 1.0;
    return k > 1.0 ? k : 1.0;
}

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
