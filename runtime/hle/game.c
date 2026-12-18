// What the runtime asks about the running game: the renderers' frame logs, frame pacing and the window's framing.
// New Super Mario Bros. U Deluxe (v1.0.0) has no symbols of its own for the game's code: hooks are found by address as
// they're worked out. Until then the answers here are the neutral ones.
#include <SDL3/SDL_timer.h>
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
#include "online.h"
#include "../title.h"
#include "atmocheats.h"

int g_start_screen;  // runtime/ui/launcher.mm: the start screen is up - before the first boot nothing is loaded

// Where the player is, for the logs and the Discord status: by the files the game opens as it goes somewhere - a
// level is Course/<world>-<number>.sarc (worlds 1-9 the game's, 11 and up the other modes': the challenges, Boost Rush,
// Coin Battle), New Super Luigi U's are RDashRes/Course/<world>-<number>.sarc (its own folder: issue #5's log called
// them Boost Rush), the title screen's own course is 1-39, the world map loads its CS_W models
static const char *const k_worlds[10] = {"", "Acorn Plains", "Layer-Cake Desert", "Sparkling Waters", "Frosted Glacier",
                                         "Soda Jungle", "Rock-Candy Mines", "Meringue Clouds", "Peach's Castle", "Superstar Road"};
static char g_place_buf[2][96];
static _Atomic(const char *) g_place;
const char *game_level_name(void) { const char *p = g_place; return p ? p : "-"; }
const char *game_map_now(void) { return game_level_name(); }
bool game_in_battle(void) { return false; }

static _Atomic uint64_t g_title_ns;  // when the title screen's course was loaded (spin_switch)
static void place_set(const char *name) {
    if (!strcmp(name, "the title") && !g_title_ns) g_title_ns = SDL_GetTicksNS();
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
        else snprintf(name, sizeof name, "Challenges and extras, course %d-%d", w, n);
        place_set(name);
    } else if (sscanf(path, "RDashRes/Course/%d-%d.sarc", &w, &n) == 2) {
        if (w >= 1 && w <= 9) snprintf(name, sizeof name, "New Super Luigi U: %s, course %d-%d", k_worlds[w], w, n);
        else snprintf(name, sizeof name, "New Super Luigi U, course %d-%d", w, n);
        place_set(name);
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
    bool held = !g_start_screen && input_ff_held() && !online_playing();  // (online: everyone's game goes at the same speed)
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
// Map View: B leaves it (main 0x36f7b4: the map's update asks the HUD's command object, main 0x6c7c2c, for its
// "return" - action 3), but only with the HUD's Return button (N_Return_00, the object's 7th pane: main 0xe89e18 ->
// +0xb40, panes from +0x35bc) at full alpha, and Map View's own HUD (main 0x6c3b44: the zoom panel, N_Zoom_00 - the
// 10th - and no Return) never shows it: B did nothing and the player was stuck in Map View (a Steam Deck, 2026-12-15;
// the PC alike). While the zoom panel is up and Return is hidden, Return's alpha is made full - it stays undrawn (its
// visible flag clear), and B goes back to the map the game's own way.
#define CMD_OBJ_PTR 0xe89e18u
static void map_view_return(void) {
    uint32_t g = *(volatile uint32_t *)(uintptr_t)(GUEST_WINDOW + CMD_OBJ_PTR);
    if (g < 0x200000u || g >= 0xF0000000u) return;
    uint32_t o = g + 0xb40;
    volatile uint8_t *on = (volatile uint8_t *)(uintptr_t)(GUEST_WINDOW + o + 0x36b4);  // (each pane shown: 11)
    uint32_t ret = *(volatile uint32_t *)(uintptr_t)(GUEST_WINDOW + o + 0x35bc + 6 * 4);
    if (!on[9] || on[6] || ret < 0x200000u || ret >= 0xF0000000u) return;
    volatile uint8_t *pane = (volatile uint8_t *)(uintptr_t)(GUEST_WINDOW + ret);
    if ((pane[0x40] & 1) || pane[0x41] == 0xff) return;  // (shown, or already)
    pane[0x41] = 0xff;
    static int said;
    if (!said++) LOG("[input] Map View: B goes back to the map (the hidden Return button counted as shown)\n");
}
void game_online_step(void) {  // (runtime/hle/input.c: a session's step)
    extern void cheats_frame(void);
    cheats_frame();
    map_view_return();
}
static void projections_frame(void);
_Atomic int64_t g_pace_nudge_ns;  // (online.c: this copy is ahead of the others - its next frame a little later)
KThread *_Atomic g_present_thread;  // the game's thread that presents its frames (pads.c)
void game_pace_present(int interval) {
    static int once;
    g_present_thread = kernel_current_thread();
    game_ff_frame();
    // (not movie.c's movie_skip_frame: these games' HD videos are only the picture of the original's movie, which keeps the
    // time, the sound and the subtitles - ended by itself, the picture stood still under them. They skip movies themselves.)
    if (!once++) {
        KThread *t = kernel_current_thread();
        LOG("[pace] frames presented by thread %x\n", t ? t->handle : 0);
    }
    extern void cheats_frame(void);  // runtime/hle/cheats.c: the Cheats tab's, on the game's data
    projections_frame();
    if (!online_playing()) {  // (online: at the step, the same one in every copy - game_online_step -, and no cheat files)
        atmo_cheats_frame();
        cheats_frame();
        if (g_guest.a32) map_view_return();
    }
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
    next += period + (uint64_t)atomic_exchange(&g_pace_nudge_ns, 0);
    g_ticks_total++;
    g_sim_ns += vsyncs;
}

// What these games have no hooks for yet
int rt_skip_cinematics(void) { return 0; }
int rt_fov(void) { return g_settings.fov; }
// (in a level: the place a course's, and its timer there - a course's own object, gone as it ends)
bool game_in_play(void) {
    extern uint32_t cheats_course_timer(void);
    const char *p = g_place;
    return p && strstr(p, "course") && cheats_course_timer();
}
bool game_played_recently(uint64_t frames) { (void)frames; return false; }
uint64_t game_screens_seen_ns(void) { return 0; }
void game_gui_screen(int *now, int *before) { *now = *before = 0; }
bool game_message_screen(void) { return false; }
bool game_map_screen(void) { return false; }
float rt_gun_view_scale(void) { return 1.0f; }
uint64_t game_player(void) { return 0; }
bool game_temporal_upscalers(void) { return false; }  // (DLSS, FSR 3 / 4: they need the scene's depth and motion)

// 16:10 (Video tab "Aspect ratio", Unlocked): a window taller than 16:9 - a Steam Deck's 1280 x 800 - gets the whole
// of it: the renderer makes the game's screen-shaped targets that shape (runtime/nvn/output_scale.c reshape) and the
// game's view keeps its full height there, a little of its sides trimmed (a 16:10 screen: 5% each side). Everything
// the game draws covers its 16:9 view - the course's tiles and backgrounds, the distant view, the camera kept within
// the area - so the trimmed one has all of it; the HUD and menus (the game's 2D on its 1280 x 720 and 1920 x 1080
// screens) stay whole in the window's 16:9 middle (exec.c ui_boxed), and full-screen fades and pictures fill the window.
// Every camera's projection - a course's (orthographic), the world map's and the actors' (perspective), the layouts' -
// is a sead::Projection, whose matrix (at +8; "dirty" at +4) becomes the device's through the classes' shared
// doUpdateDeviceMatrix (main 0xb0c034: this r0, the device matrix r1, the matrix r2), which calls
// rt_projection_device32 first (tools/gen32.py HOOKS): a 16:9 matrix (|m11 / m00|, the aspect, for either kind) has its
// x row divided by the window's shape (output_scale_shape: 0.9 at 16:10), in place - the game's own uses of it (what's
// on screen) see the same view. The screens' own (orthographic, 1280 or 1920 wide) and other shapes (pictures of
// their own, shadows) are left alone.
// A wider window (21:9, 32:9, 2026-12-16) the same way: the x row divided by its shape (1.33 at 21:9) shows more to
// the sides, the full height kept; the course's BgScrollMgr is told the view is that wide (rt_bgscroll_wide32: the
// tiles and enemies past the 16:9 view are drawn and woken), and the HUD's groups go out to the window's sides
// (rt_ui2d_pane_calc32). (Before, a set() hook - main 0xb0c42c, 2026-12-14 - changed nothing: the game takes its
// aspect from elsewhere, and the 16:9 picture was stretched across the window.)
// Wider than 16:9 is off for now (2026-12-18, user: "for now remove the ultrawide, we'll come back to it"): such a
// window shows the game's 16:9 with bars, its row gone from the menu; all of the above stays for when it comes back
// ((test) LARECOMP_WIDE=1 turns it on). LARECOMP_NO_WIDE=1: 16:9 always. Online: no wider than 16:9 either way - the
// enemies a wide window wakes early would make it another game than the others' (a taller one only trims the
// picture's sides).
_Atomic bool g_window_wide;  // (runtime/nvn/vulkan/device.c: the window is wider than 16:9)
bool widescreen_allowed(void) {
    static int off = -1, wide = -1;
    if (off < 0) off = getenv("LARECOMP_NO_WIDE") != NULL;
    if (wide < 0) wide = getenv("LARECOMP_WIDE") && atoi(getenv("LARECOMP_WIDE"));
    if (g_window_wide && (!wide || online_playing())) return false;
    return g_settings.aspect == ASPECT_UNLOCKED && !off;
}
#define PROJ_DEVICE_FN 0xb0c034u
#define PROJ_MAX 256
static uint32_t g_proj[PROJ_MAX];  // projections changed: made again when the shape changes
static int g_nproj;
static float g_proj_shape = 1;     // the shape they were made for
static inline volatile uint32_t *gw32(uint32_t a) { return (volatile uint32_t *)(uintptr_t)(GUEST_WINDOW + a); }
static float view_shape(void) {
    extern double output_scale_shape(void);
    return widescreen_allowed() ? (float)output_scale_shape() : 1.0f;
}
void rt_projection_device32(Cpu *c) {
    if (!g_guest.a32) return;
    float *m = (float *)(uintptr_t)(GUEST_WINDOW + c->r[2]);  // (row-major: m[0] = m00, m[5] = m11)
    const float base = 16.0f / 9.0f;
    if (!(m[0] != 0)) return;
    // The scenery behind the course - the distant view, with its own camera - is drawn with a flicker: its projection
    // offset a hair one way, then the other, every frame (row 0 / 1's z terms, m02 / m12: +-0.0003 / 0.0005, half a
    // pixel of the Switch's 1080 lines - there a blur; the Wii U game's DistantViewMgr::calcView_ adds it too, and its
    // recompilation scales it down). Drawn at 4K or 5K it shook by a pixel and more - the title screen's tree, hills and
    // blocks vibrating behind the steady course (user, 2026-12-16). A perspective projection whose offsets swing back and
    // forth gets their middle: each frame's averaged with the one before (a steady one stays as it is) - whatever its
    // shape (one rt_persp_set32 made wide arrives here wide).
    if (m[15] == 0 && c->r[2] == c->r[0] + 8) {
        static struct { uint32_t obj; float m2, m6; } last[32];
        static int next;
        int i = 0;
        while (i < 32 && last[i].obj != c->r[0]) i++;
        float m2 = m[2], m6 = m[6];
        if (i < 32 && fabsf(m2 - last[i].m2) < 4e-3f && fabsf(m6 - last[i].m6) < 4e-3f)
            m[2] = (m2 + last[i].m2) * 0.5f, m[6] = (m6 + last[i].m6) * 0.5f;
        if (i == 32) i = next, next = (next + 1) % 32, last[i].obj = c->r[0];
        last[i].m2 = m2, last[i].m6 = m6;
    }
    if (fabsf(fabsf(m[5] / m[0]) / base - 1) > 1e-3f) return;
    if (m[15] == 1.0f && m[14] == 0.0f) {  // (orthographic: the 1280 x 720 and 1920 x 1080 screens' own stay)
        float w = 2.0f / fabsf(m[0]);
        if (fabsf(w - 1280.0f) < 0.5f || fabsf(w - 1920.0f) < 0.5f) return;
    }
    {   // (test) LARECOMP_LOG_PROJ=<n>: the first n 16:9 matrices made, with their offsets (row 0 / 1, z terms)
        static long left = -1;
        if (left < 0) left = getenv("LARECOMP_LOG_PROJ") ? atol(getenv("LARECOMP_LOG_PROJ")) : 0;
        extern uint64_t renderer_present_count(void);
        if (left > 0 && renderer_present_count() >= 990)
            left--, LOG("[proj] frame %llu this %#x m %#x: %g %g %g %g | %g %g %g %g | %g %g\n",
                        (unsigned long long)renderer_present_count(), c->r[0], c->r[2], m[0], m[1], m[2], m[3], m[4], m[5],
                        m[6], m[7], m[14], m[15]);
    }
    float shape = view_shape();
    if (c->r[2] == c->r[0] + 8) {  // (the projection's own matrix: remembered, to be made again for a new shape)
        int i = 0;
        while (i < g_nproj && g_proj[i] != c->r[0]) i++;
        if (i == g_nproj && g_nproj < PROJ_MAX) g_proj[g_nproj++] = c->r[0];
    }
    g_proj_shape = shape;
    if (shape != 1.0f) for (int k = 0; k < 4; k++) m[k] /= shape;
    static float logged = 1;
    if (shape != logged) {
        LOG("[wide] the game's 16:9 views made %.3f:1 (%s)\n", base * shape, shape > 1 ? "wider" : shape < 1 ? "the sides trimmed" : "16:9");
        logged = shape;
    }
}
// The world map and the title (2026-12-16, user: at 21:9 the map's left side was missing until Toad walked over there):
// their camera's perspective projection is set every frame - sead::PerspectiveProjection::set (main 0xb0c42c: this r0,
// near s0, far s1, fovy s2, aspect s3; tools/gen32.py HOOKS) with the 16:9 aspect - and the game culls the map's
// pieces to that 16:9 view before the matrix reaches rt_projection_device32 to be widened: past the 16:9 view the
// window showed the water under the land, jagged, and no trees or flowers. The aspect is made the window's as it's set
// (the Wii U game's recompilation does the same: its PerspectiveProjection::set and constructor hooks), so the matrix
// and everything the game works out from the projection are the window's (and the device hook, seeing no 16:9 matrix,
// leaves it as it is). The vertical field of view stays: more to the sides, as everywhere.
void rt_persp_set32(Cpu *c) {
    if (!g_guest.a32) return;
    float *s = (float *)c->v, shape = view_shape();
    const float base = 16.0f / 9.0f;
    if (shape != 1.0f && fabsf(s[3] / base - 1) < 1e-3f) s[3] = base * shape;
}

// A wider window's course: the course's camera shows the window's width (above), but what the game draws and wakes is
// what its BgScrollMgr says is on screen - the camera's 16:9 view in the area, made again each frame from the camera
// (main 0x9fc54c: 398.22 x 224 units times the zoom): the tiles past it weren't drawn (1-1's ground ended a tile past
// the 16:9 edge, a rock pillar cut in half), nor its enemies. At the update's end (tools/gen32.py SITES: main 0x9fc9cc,
// the manager r4) its boxes are widened about their middles to the window's shape, as the Wii U game's recompilation
// does (nsmbu-recomp's bg_scroll_wide.cpp - the same fields): the screen's (+0x28: left, bottom, right, top), the
// last frame's (+0x38), the zoom's (+0x48), the default view's (+0x58), its width, left, middle and right (+0x68, +0x70,
// +0x74, +0x78) and the backgrounds' two (+0x88, +0x98: y down). Only a 16:9 box: one already widened - an update
// that returned early, leaving last frame's - stays as it is. The camera still keeps its 16:9 view in the area, so at
// an area's ends the window shows a little past them (the backdrop, as the Wii U game's does).
static inline float gwf(uint32_t a) { union { uint32_t u; float f; } v = {*gw32(a)}; return v.f; }
static inline void gwf_set(uint32_t a, float f) { union { float f; uint32_t u; } v = {f}; *gw32(a) = v.u; }
static bool widen_box(uint32_t m, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, float kx) {
    float l = gwf(m + x0), r = gwf(m + x1), w = fabsf(r - l), h = fabsf(gwf(m + y1) - gwf(m + y0));
    if (!(w > 1 && h > 1 && w < 1e6f) || fabsf(w / h / (16.0f / 9.0f) - 1) > 0.02f) return false;
    float mid = (l + r) * 0.5f;
    gwf_set(m + x0, mid + (l - mid) * kx), gwf_set(m + x1, mid + (r - mid) * kx);
    return true;
}
void rt_bgscroll_wide32(Cpu *c) {
    if (!g_guest.a32) return;
    float kx = view_shape();
    uint32_t m = c->r[4];
    extern uint32_t g_bgscroll;  // (steps.c)
    g_bgscroll = m;
    if (!(kx > 1.0001f) || m < 0x10000000u || m >= 0xF0000000u || (m & 3)) return;
    bool screen = widen_box(m, 0x28, 0x2c, 0x30, 0x34, kx);
    widen_box(m, 0x38, 0x3c, 0x40, 0x44, kx);
    widen_box(m, 0x48, 0x4c, 0x50, 0x54, kx);
    widen_box(m, 0x58, 0x5c, 0x60, 0x64, kx);
    widen_box(m, 0x88, 0x8c, 0x90, 0x94, kx);
    widen_box(m, 0x98, 0x9c, 0xa0, 0xa4, kx);
    float l = gwf(m + 0x70), r = gwf(m + 0x78), h = fabsf(gwf(m + 0x6c));
    if (h > 1 && fabsf(fabsf(r - l) / h / (16.0f / 9.0f) - 1) <= 0.02f) {
        float mid = gwf(m + 0x74), nl = mid + (l - mid) * kx, nr = mid + (r - mid) * kx;
        gwf_set(m + 0x70, nl), gwf_set(m + 0x78, nr), gwf_set(m + 0x68, nr - nl);
    }
    static float logged;
    if (screen && logged != kx) {
        logged = kx;
        LOG("[wide] the course's view (BgScrollMgr @%#x) widened %.3fx: x %.1f .. %.1f, y %.1f .. %.1f\n", m, kx,
            gwf(m + 0x28), gwf(m + 0x30), gwf(m + 0x2c), gwf(m + 0x34));
    }
}

// A wider window's HUD (Video tab "HUD": at the window's edges, or 21:9's): the game lays its HUD out for the 16:9
// screen, boxed into the window's 16:9 middle by the renderer (exec.c ui_boxed) - the lives, coins, score and time
// sat that far in from the window's sides. The groups at the screen's sides - each layout's own panes (its root's
// children) by name, as the Wii U game's recompilation moves them (nsmbu-recomp's aspect_panes.h edge_anchor) - go out
// to the window's sides whole, the rest (menus, messages, the course card) staying in the middle.
// nn::ui2d's Pane::Calculate (main 0xa58d50, the pane r8) makes a pane's global matrix (+0x50, 3x4 rows) when it or
// its parent changed, then its children's from it; at 0xa58ef0, after the pane's own (tools/gen32.py SITES), a group's
// gets a mark the renderer reads from each draw's constants (exec.c ui2d_pane_edge_side): its z scale (row 2's z term,
// +0x78) 4 - a layout's vertices are all at z 0, so it changes nothing drawn, and its children's carry it (a pane's
// own is 1, less turned in depth). (Not a term that moves z: the layouts' projection puts z 0 on the near plane - a
// pane's right half, z a hair nearer, was cut away: the map's course name came out as its first letter.) The renderer
// moves a marked draw's 16:9 box to the window's side its origin is on. (Matrices are made again only when something
// changes: the mark stays.) LARECOMP_NO_HUD_MARK=1: no marks (the HUD stays in the middle).
#define UI2D_EDGE_MARK 4.0f
// (a layout's own panes - its root's children; the map's Map View arrows one level further down)
static const char *const k_edge_panes[] = {
    "N_ZankiAll_00", "N_Coin_00", "N_TimerScore_00", "N_Light_00",  // a course's: lives, coins, score and time
    "N_VSPlayer_00", "N_FreeZanki_00", "N_Free_00",                  // (more players', Boost Rush's)
    "N_L_00", "N_R_00",  // the world map's: the course's name, star coins, lives, Map View / Menu, Items, zoom
    "N_Return_00", "Pa_Return_00", "Pa_ReturnBtn_00", "Pa_Cancel_00",  // the menus' back buttons at the bottom left
};
static const char *const k_edge_panes2[] = {"P_ArrowL_00", "P_ArrowR_00"};  // (Map View's arrows: N_Arrow_00's)
static inline bool ui2d_ptr(uint32_t a) { return a >= 0x10000000u && a < 0xF0000000u && !(a & 3); }
void rt_ui2d_pane_calc32(Cpu *c) {
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_NO_HUD_MARK") != NULL;
    uint32_t p = c->r[8];
    if (off || !g_guest.a32 || !ui2d_ptr(p)) return;
    const char *name = (const char *)(uintptr_t)(GUEST_WINDOW + p + 0x88);
    if ((name[0] != 'N' && name[0] != 'P') || (name[1] != '_' && (name[1] != 'a' || name[2] != '_'))) return;
    uint32_t parent = *gw32(p + 0xc), grand = ui2d_ptr(parent) ? *gw32(parent + 0xc) : 1;
    if (!ui2d_ptr(parent)) return;
    const char *const *list = k_edge_panes;
    size_t n = sizeof k_edge_panes / sizeof *k_edge_panes;
    if (grand) {  // (one level further down: only the arrows, under a root's own N_Arrow_00)
        if (!ui2d_ptr(grand) || *gw32(grand + 0xc) ||
            strncmp((const char *)(uintptr_t)(GUEST_WINDOW + parent + 0x88), "N_Arrow_00", 24))
            return;
        list = k_edge_panes2, n = sizeof k_edge_panes2 / sizeof *k_edge_panes2;
    }
    for (size_t i = 0; i < n; i++)
        if (!strncmp(name, list[i], 24)) {
            gwf_set(p + 0x78, UI2D_EDGE_MARK);
            return;
        }
}

// Each frame (game_pace_present): a new shape (the window resized, fullscreen, the setting) - the projections seen are
// marked dirty, so the game makes their matrices again and rt_projection_device32 changes them for it. One that is
// gone (its memory no longer a sead::Projection: its class's doUpdateDeviceMatrix isn't 0xb0c034) is forgotten.
static void projections_frame(void) {
    float shape = view_shape();
    if (shape == g_proj_shape || !g_nproj) return;
    int kept = 0, marked = 0;
    for (int i = 0; i < g_nproj; i++) {
        uint32_t o = g_proj[i], vt = *gw32(o);
        if (vt < 0x200000u || vt >= 0x2200000u || *gw32(vt + 0x30) != PROJ_DEVICE_FN) continue;
        *(volatile uint8_t *)gw32(o + 4) = 1;  // (mDirty)
        g_proj[kept++] = o, marked++;
    }
    g_nproj = kept;
    LOG("[wide] the window's shape changed (%.3f -> %.3f): %d views made again\n", g_proj_shape, shape, marked);
    g_proj_shape = shape;
}

// ------------------------------------------------------------------ the buttons the game gets (runtime/hle/input.c)
// The mid-air spin on the jump buttons (Deluxe's: A or B pressed again in the air spins - often by accident) is turned
// off the game's own way: on the title screen the left stick's button held for at least three seconds while L + R
// starts the game (Nabbit cheers); it lasts until the game is closed. With "Mid-air spin on the jump buttons" off (the
// default), the stick's button is held for the player from the start until that L + R, and a quicker L + R waits
// until it has been held long enough (6 s of the game's own time - 360 of its steps, so the same at any speed, and in
// two copies playing together - after the title's course loaded: the title takes a moment to take input).
#define BTN_BIT(n) (1ull << (n))
enum { GB_A = 0, GB_B, GB_X, GB_Y, GB_LSTICK, GB_RSTICK, GB_L, GB_R, GB_ZL, GB_ZR, GB_PLUS, GB_MINUS };
// An L + R pressed sooner is kept and let through then (it was dropped: the player pressed again, or started some other
// way). The game left the title without it (a scene change - rt_scene_switch32): the stick's button is let go - held
// for a whole session, a Steam Deck's 2026-12-15 - and the game's spin stays on.
static int g_spin_stage;  // 0 holding the stick's button, 1 L + R let through (a few frames more), 2 done
static bool g_spin_early;  // (an L + R pressed before the 6 s: let through when they're up)
static void spin_switch_title_left(void) {
    if (g_spin_stage != 0 || !g_title_ns) return;
    g_spin_stage = 2;
    LOG("[input] the game left the title without L + R: the mid-air spin on the jump buttons stays on\n");
}
static int g_spin_after, g_spin_steps;  // (steps: since the title's course loaded; once per step, as player 1's
                                        // controller is read)
RT_ON_RESET(spin_switch_reset) {  // (a new game: from its title again)
    g_spin_stage = g_spin_after = g_spin_steps = 0, g_spin_early = false, g_title_ns = 0;
}
static uint64_t spin_switch(uint64_t b) {
    int stage = g_spin_stage;
    if (g_title_ns && g_spin_steps < 360) g_spin_steps++;
    if (stage == 2) return b;
    if (stage == 0 && ONLINE_RULE(spin_midair, g_settings.spin_midair)) { g_spin_stage = 2; return b; }  // (the game's own spin, as it starts)
    b |= BTN_BIT(GB_LSTICK);
    uint64_t lr = BTN_BIT(GB_L) | BTN_BIT(GB_R);
    if (stage == 0 && ((b & lr) == lr || g_spin_early)) {
        if (g_spin_steps < 360) {  // (not yet: kept for then)
            if ((b & lr) == lr && !g_spin_early) LOG("[input] L + R on the title: let through in a moment\n");
            g_spin_early = (b & lr) == lr || g_spin_early;
            return b & ~lr;
        }
        g_spin_early = false;
        g_spin_stage = stage = 1, g_spin_after = 20;
        LOG("[input] the mid-air spin on the jump buttons turned off (the left stick's button held through the title)\n");
    }
    if (stage == 1) {
        b |= lr;  // (pressed long enough to count, even if let go at once)
        if (--g_spin_after <= 0) g_spin_stage = 2;
    }
    return b;
}
// ---- Pictures of the game's followed on screen: when one is drawn (runtime/nvn/vulkan: matched as it's uploaded, by
// FNV-1a of level 0 as linear blocks - private/tools/bntx.py lists them - and noted as a draw samples it)
// 1: Yellow Toad on the character select (PaCharacterSelector's CharaIllustYKino_00, 375 x 423 ASTC 4x4)
// 2: Blue Toad there (CharaIllustBKino_00)
static const struct { uint64_t hash; uint32_t w, h; } k_watch[] = {
    {0x33d3081c30d1aaffull, 375, 423},
    {0x1935a95ec798c251ull, 375, 423},
};
static _Atomic uint64_t g_watch_seen[1 + sizeof k_watch / sizeof *k_watch];
bool game_texture_watch_candidate(uint32_t w, uint32_t h, uint32_t format) {
    static int lg = -1;
    if (lg < 0) lg = getenv("LARECOMP_LOG_WATCH") != NULL;
    if (lg && w >= 300 && w <= 450 && h >= 300 && h <= 450) LOG("[watch] seen %ux%u f%#x\n", w, h, format);
    if (format != 0x79 && format != 0x87) return false;  // (ASTC 4x4)
    for (size_t i = 0; i < sizeof k_watch / sizeof *k_watch; i++) if (k_watch[i].w == w && k_watch[i].h == h) return true;
    return false;
}
int game_texture_watch(uint32_t w, uint32_t h, uint32_t format, const uint8_t *lin, uint64_t size) {
    if (!lin || !game_texture_watch_candidate(w, h, format)) return 0;
    uint64_t f = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < size; i++) f = (f ^ lin[i]) * 0x100000001b3ull;
    for (size_t i = 0; i < sizeof k_watch / sizeof *k_watch; i++)
        if (k_watch[i].hash == f && k_watch[i].w == w) return (int)i + 1;
    if (getenv("LARECOMP_LOG_WATCH")) LOG("[watch] %ux%u f%#x: %016llx\n", w, h, format, (unsigned long long)f);
    return 0;
}
void game_texture_drawn(int id) {
    extern uint64_t renderer_present_count(void);
    if (id > 0 && id <= (int)(sizeof k_watch / sizeof *k_watch)) g_watch_seen[id] = renderer_present_count() + 1;
}
// drawn in the last few frames
static bool watch_shown(int id) {
    extern uint64_t renderer_present_count(void);
    uint64_t s = g_watch_seen[id];
    return s && renderer_present_count() + 1 - s <= 3;
}

// ---- Blue Toad and Yellow Toad: Toad's card on the character select shows the other Toad while L is held, and A
// picks the one shown - Blue Toad from Yellow Toad's card, Yellow Toad from Blue Toad's (the card a file starts on is
// its last Toad's). A button over the card does that for the player (runtime/ui/menu.mm toad_swap_button): Y on the
// controller - or a click on it - holds L and presses A.
// The card in the middle: the character select's choice (0 Mario, 1 Luigi, 2 Yellow Toad, 3 Blue Toad, 4 Toadette...),
// at +0x5ea4 in the object main + 0xca1468 points to (found by narrowing on it - LARECOMP_MEMSCAN nar -, then the
// statics pointing near it); the cards beside it are drawn too, so the picture alone isn't enough
#define CHAR_SEL_PTR 0xca1468u
#define CHAR_SEL_OFF 0x5ea4u
static int char_select_choice(void) {
    uint32_t o = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + CHAR_SEL_PTR);
    if (o < 0x10000000u || o >= 0xF0000000u || (o & 3)) return -1;
    int v = (int)*(volatile uint32_t *)(uintptr_t)(GUEST_WINDOW + o + CHAR_SEL_OFF);
    static int last = -2, lg = -1;
    if (lg < 0) lg = getenv("LARECOMP_LOG_WATCH") != NULL;
    if (lg && v != last) LOG("[watch] character select choice %d\n", v), last = v;
    return v;
}
static _Atomic int g_toad_req;
static int bt_frames;
// Toad's card in the middle of the character select: 1 Yellow Toad's (the button picks Blue Toad), 2 Blue Toad's (it
// picks Yellow Toad), 0 neither
static int toad_card(void) {
    if (!g_guest.a32 || online_playing()) return 0;  // (it goes by what's been drawn: not the same step in every copy)
    int c = char_select_choice();
    return c == 2 && watch_shown(1) ? 1 : c == 3 && watch_shown(2) ? 2 : 0;
}
int game_toad_swap_shown(void) { return bt_frames ? 0 : toad_card(); }
void game_toad_swap_press(void) { int k = game_toad_swap_shown(); if (k) g_toad_req = k; }
static uint64_t toad_swap(uint64_t b) {
    static bool y_was;
    bool y = b & BTN_BIT(GB_Y);
    int card = toad_card();
    if (card) {
        if (y && !y_was && !bt_frames) g_toad_req = card;
        b &= ~BTN_BIT(GB_Y);  // (Y is the button's)
    }
    y_was = y;
    int req = g_toad_req;
    if (req && !bt_frames) {
        g_toad_req = 0, bt_frames = 30;
        LOG("[input] %s picked (L held, A)\n", req == 1 ? "Blue Toad" : "Yellow Toad");
    }
    if (bt_frames) {
        bt_frames--;
        b |= BTN_BIT(GB_L);
        if (bt_frames >= 14 && bt_frames < 22) b |= BTN_BIT(GB_A);
    }
    return b;
}

// ---- Courses: how each ends. The course timer (runtime/hle/cheats.c) exists only while one runs, and the first
// player's lives drop when they die in it. A course left without a life lost (cleared, or exited from the pause
// menu) is saved a few seconds after the map takes over (Save after every course): the map's own save, as after a
// tower or castle (main 0xa29578, the save manager - the global at main + 0xcc6e04 - and the file's slot, its save
// data's byte 7: the progress put in the file's slot, then written by the save thread).
// Only the story's courses (worlds 1-9, New Super Luigi U): not the title screen's, Boost Rush or the challenges.
//
// Retry after losing a life: the game changes scenes through main 0x9f6028 (the scene switcher, the scene now, a
// request: type 2 and the next scene - its descriptor, 0x2248e8 the world map, 0x2246fc a course; the course to start
// is the game's own record of it, the map's last choice). When every player is out of a course the game's handler for
// that (main 0x5fa57c) asks for the map from 0x5fac9c (back at 0x5faca0); with this on, in a story course, with a
// life to spare, it asks for the course instead, so after the wipe the course starts again: from its start, or its
// midway flag if it was reached (as the map would start it). rt_scene_switch32 runs at the switcher's start
// (tools/gen32.py HOOKS). The same handler and call take a player who quits from the pause menu to the map: the
// game's record of how the course is being left (the object at main 0xec6d78, +0x20 - the handler's own test, main
// 0x5fa5dc) says which: 3 a life lost (1 quit). Quitting went straight back into the course (2026-12-15). Its lives
// are one less by then already. Every request for the map also says where the player is going (the map's models stay
// loaded after the first visit: the file read that told it didn't come again, and the controls kept the course's
// layout on the map).
#define SAVE_MGR_PTR 0xcc6e04u
#define SAVE_SLOT_FN 0xa29578u
enum { CW_NONE, CW_SAVE };
#define SCENE_MAP 0x2248e8u
#define SCENE_COURSE 0x2246fcu
#define MISS_RETURN 0x5faca0u
static bool story_course(const char *place);
#define EXIT_KIND_PTR 0xec6d78u
#define EXIT_LIFE_LOST 3
void rt_scene_switch32(Cpu *c) {
    if (!g_guest.a32) return;
    uint32_t *q = (uint32_t *)(uintptr_t)(GUEST_WINDOW + c->r[2]);
    if (q[0] != 2) return;
    spin_switch_title_left();
    uint32_t back = *(const uint32_t *)(uintptr_t)(GUEST_WINDOW + c->r[13] + 4);  // (0x9f5ff8's caller: its saved lr)
    if (q[1] != SCENE_MAP || back != MISS_RETURN) {
        if (q[1] == SCENE_MAP) place_set("the world map");
        return;
    }
    extern int cheats_lives(void);
    int lives = cheats_lives();  // (already one less for a life lost)
    uint32_t ek = *(const uint32_t *)(uintptr_t)(GUEST_WINDOW + EXIT_KIND_PTR), kind = 0;
    if (ek >= 0x200000u && ek < 0xF0000000u) kind = *(const uint32_t *)(uintptr_t)(GUEST_WINDOW + ek + 0x20);
    bool story = story_course(g_place);
    if (kind != EXIT_LIFE_LOST) {
        LOG("[state] the course left (quit): back to the map\n");
        place_set("the world map");
        return;
    }
    bool retry = ONLINE_RULE(retry_on_death, g_settings.retry_on_death);
    if (!retry || !story || lives < 1) {
        LOG("[state] a life lost: back to the map%s\n", !retry || !story ? "" : " (the last life)");
        place_set("the world map");
        return;
    }
    q[1] = SCENE_COURSE;  // (only the scene: this request is two words - what follows it is the handler's own)
    LOG("[state] a life lost: straight back into the course\n");
}
static struct {
    bool in, died, story;
    int lives;
    long since;  // frames since the course ended
    int pending;
} cw;

static bool story_course(const char *place) {
    return place && strstr(place, "course") && strncmp(place, "Challenges", 10) != 0;
}

static void call_save(Cpu *c) {
    uint32_t mgr = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + SAVE_MGR_PTR);
    if (mgr < 0x10000000u || mgr >= 0xF0000000u || (mgr & 3)) { LOG("[save] no save manager: not saved\n"); return; }
    uint32_t data = *(volatile uint32_t *)(uintptr_t)(GUEST_WINDOW + mgr + 0x28);
    if (data < 0x10000000u || data >= 0xF0000000u) { LOG("[save] no save data: not saved\n"); return; }
    uint32_t slot = *(volatile uint8_t *)(uintptr_t)(GUEST_WINDOW + data + 7);
    // (a call into the game from its own controller read: everything the read's caller may count on is put back)
    uint64_t x[4], nzcv = c->nzcv, pc = c->pc;
    uint32_t r[16], fpscr = c->fpscr;
    __uint128_t v[16];
    memcpy(x, c->x, sizeof x), memcpy(r, c->r, sizeof r), memcpy(v, c->v, sizeof v);
    c->x[0] = mgr, c->x[1] = slot;
    guest_call32(c, SAVE_SLOT_FN);
    memcpy(c->x, x, sizeof x), memcpy(c->r, r, sizeof r), memcpy(c->v, v, sizeof v);
    c->nzcv = nzcv, c->pc = pc, c->fpscr = fpscr;
    LOG("[save] the course over: the game saved (file %u)\n", slot + 1);
}

static uint64_t course_watch(Cpu *c, uint64_t b) {
    extern uint32_t cheats_course_timer(void);
    extern int cheats_lives(void);
    uint32_t tm = cheats_course_timer();
    {   // (test) LARECOMP_TEST_TIMEOUT=<frame>: the course's time left set to 2 s then (a death by the clock)
        static long at = -1;
        if (at < 0) at = getenv("LARECOMP_TEST_TIMEOUT") ? atol(getenv("LARECOMP_TEST_TIMEOUT")) : 0;
        extern uint64_t renderer_present_count(void);
        if (at && tm && renderer_present_count() == (uint64_t)at) {
            *(volatile uint32_t *)(uintptr_t)(GUEST_WINDOW + tm + 0x14) = 2 * 4096;
            LOG("[test] the course's time left set to 2 s\n");
        }
    }
    int lives = cheats_lives();
    if (!cw.in && tm) {
        cw.in = true, cw.died = false, cw.story = story_course(g_place), cw.lives = lives, cw.pending = CW_NONE;

    } else if (cw.in && tm) {
        if (lives >= 0 && cw.lives >= 0 && lives < cw.lives) cw.died = true;
        if (lives >= 0) cw.lives = lives;
    } else if (cw.in && !tm) {
        cw.in = false, cw.since = 0;
        static int test_save = -1;  // (test) LARECOMP_TEST_SAVE_ON_END=1: saved after any course, a life lost or not
        if (test_save < 0) test_save = getenv("LARECOMP_TEST_SAVE_ON_END") != NULL;
        cw.pending = test_save && cw.story ? CW_SAVE
                   : !cw.story || cw.died ? CW_NONE
                   : ONLINE_RULE(save_every_course, g_settings.save_every_course) ? CW_SAVE : CW_NONE;
        if (cw.story)
            LOG("[state] the course ended: %s%s\n", cw.died ? "a life lost" : "cleared or left",
                cw.pending == CW_SAVE ? " - saving once the map is up" : "");
    } else if (!cw.in && cw.pending) {
        cw.since++;
        if (cw.pending == CW_SAVE && cw.since >= 300) {  // (5 s: the map's own course-clear steps done)
            cw.pending = CW_NONE;
            call_save(c);
        }
    }
    if (cw.in) cw.pending = CW_NONE;
    return b;
}

uint64_t game_buttons(Cpu *c, uint64_t b) {
    if (!g_guest.a32) return b;
    b = spin_switch(b);
    b = toad_swap(b);
    return course_watch(c, b);
}
RT_ON_RESET(course_watch_reset) { memset(&cw, 0, sizeof cw); }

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
// The game's 2D isn't drawn in the window's shape by the game (its screens' views stay 16:9: rt_projection_device32):
// the renderer boxes it into the window's 16:9 middle (exec.c ui_boxed)
double game_ui_widened(void) { return 1.0; }
// (its 3D tests depth, its 2D - the layouts - doesn't: exec.c ui_boxed fills the window with the one, boxes the other)
bool game_ui_3d_by_depth(void) { return true; }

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
