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
#ifdef __ANDROID__
static _Atomic uint64_t course_deadline;
static void course_camera_frame(void);
void course_late_sample(void) {
    if (kernel_current_thread() == g_present_thread || online_playing()) return;
    uint64_t deadline = atomic_load(&course_deadline);
    if (!deadline) return;
    uint64_t now = plat_now_ns();
    // The update thread normally polls as the previous render starts.
    // Reserve 2.5 ms for simulation and never wait on missed frames.
    uint64_t poll = deadline + 14200000;
    if (poll > now && poll - now <= 15000000) {
        plat_sleep_until_ns(poll);
        static int n;
        if (n++ < 3) LOG("[pace] sample deferred %.2f ms\n", (poll-now)/1e6);
    }
}
#endif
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
#ifdef __ANDROID__
    extern bool game_in_play(void);
    course_camera_frame();
    atomic_store(&course_deadline, !ff && interval == 1 && game_in_play() ? next : 0);
#endif
    next += period + (uint64_t)atomic_exchange(&g_pace_nudge_ns, 0);
#ifdef __ANDROID__
    // Lock slowly to the panel. Ignore stale callbacks on suspend and avoid
    // sudden timing changes as a course loads.
    extern _Atomic int64_t rg_display_ns;
    int64_t edge = atomic_load(&rg_display_ns);
    // A display callback may have arrived during the pacing sleep.
    now = plat_now_ns();
    if (edge && atomic_load(&course_deadline) && !online_playing() &&
        now >= (uint64_t)edge && now - edge < 50000000) {
        const int64_t p = 16666667;
        // Budget the rest of the refresh for the render thread and GPU.
        // On RG DDS, offsets near 4 ms miss the compositor latch in 1-2.
        const int64_t offset = 1150000;
        int64_t phase = ((int64_t)next - edge - offset + 10*p + p/2) % p - p/2;
        next -= phase > 180000 ? 180000 : phase < -180000 ? -180000 : phase;
    }
#endif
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
#ifdef __ANDROID__
        // Only fixed-size blur targets already contain the aspect correction.
        // The intro camera sweeps through widths near 480 on its way to 483.56.
        float h = 2.0f / fabsf(m[5]);
        static int projections;
        if ((fabsf(w - 480.0f) < 1.0f || fabsf(w - 960.0f) < 1.0f) && projections++ < 32)
            LOG("[proj7] %.6f x %.6f offset %.4f %.4f obj %x\n", w,h,m[3],m[7],c->r[0]);
        if ((fabsf(w - 960.0f) < 0.001f && fabsf(h - 540.0f) < 0.001f) ||
            (fabsf(w - 480.0f) < 0.001f && fabsf(h - 270.0f) < 0.001f)) return;
#endif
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
#ifdef __ANDROID__
#include <jni.h>
#endif
// Deluxe 1.0.0: the ordinary item actor's duplicate branch, just before
// writing result 2. Tag a stored pickup for the score guard in gen32.py.
#ifdef __ANDROID__
static _Atomic int stock, stock_ready, stock_request, stock_seq;
static int stock_owner=-1;
static bool stock_down;
static unsigned stock_open;
static bool actor_ptr(uint32_t a){return a>=0x10000000u && a<0xefff0000u && !(a&3);}
static bool storable(unsigned n){return (n>=1 && n<=7) || n==9;}
static uint32_t first_player(void){
    uint32_t actors=*gw32(0xec436c);
    if(!actor_ptr(actors))return 0;
    uint32_t p=*gw32(actors+0x30);
    return actor_ptr(p)?p:0;
}
static int stock_key(void){
    uint32_t mgr=*gw32(0x200000+0xcc6e04);
    if(!actor_ptr(mgr))return -1;
    uint32_t data=*gw32(mgr+0x28);
    if(!actor_ptr(data))return -1;
    unsigned slot=*gw32(data+4)>>24;
    const char *place=g_place;
    return slot<3 && place ? (int)slot+(strstr(place,"Luigi U")?3:0) : -1;
}
static void stock_io(bool write){
    if(stock_owner<0)return;
    extern const char *fs_save_dir(void);
    char file[1024],tmp[1032];
    if(snprintf(file,sizeof file,"%s.acorn-%d",fs_save_dir(),stock_owner)>=(int)sizeof file)return;
    if(!write){
        FILE *f=fopen(file,"rb");
        if(f){int n=fgetc(f);fclose(f);stock=storable(n)?n:0;}
        return;
    }
    snprintf(tmp,sizeof tmp,"%s.tmp",file);
    FILE *f=fopen(tmp,"wb");
    if(!f)return;
    int n=fputc(stock,f);
    if(!fclose(f) && n!=EOF)rename(tmp,file);
}
static void stock_set(int n){
    stock=n;stock_seq++;stock_request=0;
    stock_io(true);
    LOG("[reserve] owner=%d item=%d\n",stock_owner,n);
}
static void stock_gate(bool active){
    stock_open=active ? (stock_open<5?stock_open+1:5):0;
    stock_ready=stock_open>=4;
    if(!active)stock_request=0;
}
JNIEXPORT void JNICALL Java_io_github_reluxe_CourseScreen_releaseItem(JNIEnv *e,jclass cls){
    (void)e;(void)cls;
    if(stock_ready && stock)stock_request=stock;
}
static _Atomic bool dual_active;
static _Atomic int delivery;
static int drop_frames,store_sound;
JNIEXPORT void JNICALL Java_io_github_reluxe_CourseScreen_dual(JNIEnv *env,jclass cls,jboolean active){
    (void)env;(void)cls;
    dual_active=active;
}
static void stock_sound(Cpu *c,bool give){
    uint32_t audio=*gw32(0xec6af8);
    if(!actor_ptr(audio))return;
    Cpu saved=*c;
    c->x[0]=audio;
    c->x[1]=give ? 0xcd3ad1 : 0xccdc53;
    c->x[2]=0;c->x[3]=1;
    guest_call32(c,0xa07ef0);
    *c=saved;
}
// Same factory and owner as the last red coin reward at 0x8c8a98.
// These are reward table indices, NOT the actor profile or player form.
static bool stock_drop(Cpu *c,uint32_t p,int n){
    static const unsigned reward[]={0,0,4,1,7,6,5,10,0,22};
    uint32_t camera=*gw32(0xec6484),mgr=*gw32(0xe9d3e4);
    if(!actor_ptr(camera) || !actor_ptr(mgr) || c->r[13]<0x10000)return false;
    float top=gwf(camera+0x7c)+2.f, py=gwf(p+0x70);
    if(!(fabsf(top-py)<4096 && fabsf(gwf(p+0x6c))<65536))return false;
    Cpu saved=*c;
    uint32_t pos=(c->r[13]-32)&~15u;
    c->r[13]=pos;
    *gw32(pos)=*gw32(p+0x6c);
    gwf_set(pos+4,n==4?fminf(top,py+80):top);
    *gw32(pos+8)=0;
    c->x[0]=mgr;c->x[1]=pos;c->x[2]=reward[n];c->x[3]=0;
    guest_call32(c,0x6668fc);
    uint32_t actor=c->x[0];
    *c=saved;
    LOG("[reserve] reward=%d actor=%x top=%.1f player=%.1f\n",n,actor,top,py);
    return actor!=0;
}
static uint64_t stock_input(Cpu *c,uint64_t b,bool story){
    bool down=(b&(1ull<<11))!=0,edge=down&&!stock_down;
    stock_down=down;
    int request=atomic_exchange(&stock_request,0);
    if(!story || !dual_active){delivery=drop_frames=store_sound=0;return b;}
    if(stock_owner<0){
        stock_owner=stock_key();
        if(stock_owner>=0){stock=0;stock_io(false);LOG("[reserve] slot=%d loaded=%d\n",stock_owner,stock);}
    }
    if(!stock_ready)return b;
    if(store_sound && !--store_sound)stock_sound(c,false);
    int n=stock;
    if(!storable(n))return b;
    if(down)b&=~(1ull<<11);
    if((!delivery && !edge && request!=n) || (b&(1ull<<10)) || stock_owner!=stock_key())return b;
    uint32_t p=first_player();
    if(!p || (*gw32(p+0x4c0)&0x08000000u)){delivery=0;return b;}
    if(!delivery){
        delivery=n;drop_frames=19;
        stock_sound(c,true);
    }else if(delivery!=n)delivery=0;
    else if(--drop_frames==0){
        if(stock_drop(c,p,n))stock_set(0);
        delivery=0;
    }
    return b;
}
RT_ON_RESET(stock_reset){
    delivery=drop_frames=store_sound=0;stock_owner=-1;stock=0;stock_down=false;stock_gate(false);
}
#endif
void rt_stock32(Cpu *c){
#ifdef __ANDROID__
    unsigned n=c->r[8];
    LOG("[reserve] duplicate=%u owner=%d ready=%d key=%d player=%x/%x\n",n,stock_owner,stock_ready,stock_key(),c->r[10],first_player());
    if(c->r[0]!=2 || !storable(n) || stock_owner<0 ||
       c->r[10]!=first_player() || !c->r[10] || stock_owner!=stock_key())return;
    if(stock && (n==1 || stock==(int)n))return;
    if(!dual_active)return;
    delivery=0;stock_set(n);store_sound=27;
    c->r[0]=0x53544f52u; // STOR, consumed only by the item result handler
#else
    (void)c;
#endif
}
#ifdef __ANDROID__
// The map is requested ~60 frames before the old course disappears. Latch
// the current view through that interval, including a death while running.
// Evaluate once per present, even if the world composite is absent in a fade.
// Only the game thread touches guest memory. Android reads a small copy.
static uint32_t hud_panes[6];
static _Atomic int hud_character;
static const char *const hud_names[] = {"T_Score_00","T_Coin_00","T_Zanki_00",
    "P_StarCoinOn_00","P_StarCoinOn_01","P_StarCoinOn_02"};
static pthread_mutex_t hud_lock = PTHREAD_MUTEX_INITIALIZER;
static jint hud_copy[64];
static _Atomic int iris_sample;
static _Atomic unsigned title_drawn;
static _Atomic bool title_live,title_tap;
void rg_title_draw(int layer){atomic_fetch_or(&title_drawn,layer);}
JNIEXPORT void JNICALL Java_io_github_reluxe_CourseScreen_titleStart(JNIEnv *env,jclass cls){
    (void)env;(void)cls;
    if(title_live && dual_active)title_tap=true;
}
// Deluxe 1.0.0 has separate file selectors. Read the live wait state, not
// the texture of the campaign button (both layouts can be drawn at once).
static _Atomic int file_request,file_active;
// Deluxe 1.0.0 title selectors. Only accept taps in an input wait state.
static _Atomic int choice_active,choice_request;
// Apply only to the freshly calculated upper-screen card matrix. Its children
// inherit the same transform, and input and the layout's local pose stay intact.
static struct { uint64_t start; float x,y; bool live; } card_motion;
static void card_switch(int from,int to,int dir){
    extern uint64_t renderer_present_count(void);
    if(from==to || (unsigned)from>=6 || (unsigned)to>=6)return;
    float x=0,y=0;
    if(dir&5)x=dir&1?-32.f:32.f;
    else if(dir)y=dir&2?24.f:-24.f;
    else{
        x=(to%3-from%3)*17.f;
        y=(from/3-to/3)*22.f;
    }
    card_motion.start=renderer_present_count();
    card_motion.x=x;card_motion.y=y;card_motion.live=true;
}
static void card_pose(uint32_t p){
    extern uint64_t renderer_present_count(void);
    if(choice_active!=2)return;
    // Pane::Calculate consumes bit 4 before this hook. Keep the root fresh
    // while choosing, including the first input after a long idle.
    *gw32(p+0x40)|=0x10;
    if(!card_motion.live)return;
    uint64_t age=renderer_present_count()-card_motion.start;
    // Input is sampled one present before the first card layout.
    if(age>=11){card_motion.live=false;return;}
    float t=age?(age-1)*.1f:0.f,rem=1.f-t;
    float offset=rem*rem*(1.f-2.95f*t);
    float scale=1.f-.072f*rem*rem*(1.f-3.6f*t);
    for(unsigned i=0;i<2;i++){
        uint32_t row=p+0x50+16*i;
        gwf_set(row,gwf(row)*scale);
        gwf_set(row+4,gwf(row+4)*scale);
        gwf_set(row+12,gwf(row+12)+(i?card_motion.y:card_motion.x)*offset);
    }
}
static _Atomic bool tips_live;
static _Atomic uint32_t help_page;
static _Atomic uint32_t menu_owner;
static _Atomic bool to_files;
void rt_title_menu32(Cpu *c){
    uint32_t t=c->r[0];
    if(actor_ptr(t) && *gw32(t)==0xe26ebc && menu_owner!=t){
        menu_owner=t;
    }
}
static uint32_t title_parent(void){
    uint32_t t=menu_owner;
    if(actor_ptr(t) && *gw32(t)==0xe26ebc)return t;
    uint32_t child=*gw32(0xeabde4);
    if(actor_ptr(child) && *gw32(child)==0xe0058c){
        t=*gw32(child+8)-0xd0;
        if(actor_ptr(t) && *gw32(t)==0xe26ebc)return menu_owner=t;
    }
    return 0;
}
static int choice_selector(uint32_t *cursor,int *focus,int *first,int *who){
    uint32_t c=*gw32(0xea1468),t=title_parent();
    if(!actor_ptr(c)||*gw32(c)!=0xdfddc0)return 0;
    unsigned st=*gw32(c+0x24),ch=*gw32(c+0x5ea4);
    if(*gw32(c+0x444b8)==1 && ch<6){
        *who=ch;
        if(st==0xea14d0 && (*gw32(c+0x5ed4)&255)==0){
            *cursor=c+0x5ea4;*focus=ch;return 2;
        }
        if(st==0xea1550 && *gw32(c+0x153c8)<=3){
            *cursor=c+0x153c8;*focus=*gw32(*cursor)&1;return 3;
        }
    }
    uint32_t dl=*gw32(0xeab438);
    if(actor_ptr(dl) && *gw32(dl)==0xe0047c && *gw32(dl+0x30)==0xeab8b4 &&
       *gw32(dl+0x4150)==0x1000000 && !*gw32(dl+0x1463c))return 6;
    // Only the source slot page accepts a direct choice. Never synthesize
    // an approval in the subsequent delete or overwrite prompt.
    for(int luigi=0;luigi<2;luigi++){
        uint32_t root=luigi?dl:*gw32(0xeaada8);
        if(!actor_ptr(root)||*gw32(root)!=(luigi?0xe0047c:0xe003fc))continue;
        uint32_t op=*gw32(root+(luigi?0x1463c:0x1467c));
        if(op!=1 && op!=2)continue;
        if(*gw32(root+0x30)!=(luigi?0xeab614:0xeaafa4)+(op==2?0x120:0))continue;
        if(*gw32(root+(luigi?0x4150:0x4164))!=1)continue;
        uint32_t addr=root+(luigi?0x4144:0x4158);
        if(*gw32(addr)<1||*gw32(addr)>3)continue;
        *cursor=addr;*focus=*gw32(addr);*first=op;
        for(int k=0;k<3;k++)if(*gw32(root+0xfd0+k*0xfac))*who|=1<<k;
        return 7;
    }
    if(!actor_ptr(t)||*gw32(t)!=0xe26ebc)return 0;
    uint32_t p=t+0x3828,v=t+0x424;
    if(*gw32(p)!=0xdff944||*gw32(p+0x3a88)!=0xdff96c)return 0;
    if(!(*gw32(p+0x7514)&255))p+=0x3a88;
    unsigned i=*gw32(p+0x1210);
    if((*gw32(p+0x3a7c)&0xffff)==0x100 && *gw32(p+0x14)==0xea8608 && i>=1 && i<=7){
        *cursor=p+0x1210;*first=i>4;*focus=i>4?i-4:i-1;return 1;
    }
    i=*gw32(v+0x121c);
    if(*gw32(v)==0xe00fc8 && *gw32(v+0x10)==0xeadc34 && (i==1||i==2)){
        *cursor=v+0x121c;*focus=2-i;return 4;
    }
    return 0;
}
static _Atomic int campaign_page=1;
static void choice_frame(jint *s,int iris){

    if(file_active)campaign_page=file_active;
    uint32_t sf=*gw32(0xeaada8);
    if(actor_ptr(sf)&&*gw32(sf)==0xe003fc && *gw32(sf+0x30)==0xeaaf84 && *gw32(sf+0x4158)==8)tips_live=true;
    if(file_active||s[0]==1||s[0]==2||s[0]==3||!dual_active){tips_live=false;help_page=0;}
    if(tips_live){
        unsigned n=0,p=help_page;
        if(actor_ptr(p)&&!strncmp((const char*)(uintptr_t)(GUEST_WINDOW+p+136),"T_PageNum_00",24)){
            unsigned a=*gw32(p+0xac);
            if(actor_ptr(a))for(int k=0;k<2;k++){
                unsigned ch=*(volatile uint16_t*)(uintptr_t)(GUEST_WINDOW+a+k*2);
                if(ch<'0'||ch>'9')break;
                n=n*10+ch-'0';
            }
        }
        choice_active=8;
        s[0]=5;s[1]=8;s[2]=-1;s[3]=1;s[4]=0;s[5]=n<=17?n:0;s[6]=1;s[11]=iris?iris-1:255;
        return;
    }
    int focus=0,first=0,who=0;
    uint32_t cursor=0;
    int step=dual_active && !file_active && (!s[0]||s[0]==4)
        ?choice_selector(&cursor,&focus,&first,&who):0;
    if(step!=choice_active)choice_request=0;
    if(step!=2)card_motion.live=false;
    choice_active=step;
    if(!step)return;
    s[0]=5;s[1]=step;s[2]=focus;s[3]=1;s[4]=first;s[5]=who;s[6]=step==6?2:campaign_page;
    s[11]=iris?iris-1:255;
}
static uint32_t file_selector(int campaign){
    bool dl=campaign==2;
    uint32_t p=*gw32(dl?0xeab438:0xeaada8);
    if(!actor_ptr(p)||*gw32(p)!=(dl?0xe0047c:0xe003fc))return 0;
    uint32_t state=*gw32(p+0x30);
    if(dl ? (state!=0xeab554 && state!=0xeab4d4) : (state!=0xeaae44 && state!=0xeaaec4))return 0;
    if((*gw32(p+(dl?0x4150:0x4164))&0xffffff)!=1)return 0;
    uint32_t cursor=p+(dl?0x4144:0x4158);
    return *gw32(cursor)<=(dl?3:8)?cursor:0;
}
JNIEXPORT void JNICALL Java_io_github_reluxe_CourseScreen_fileTap(JNIEnv *env,jclass cls,jint campaign,jint target){
    (void)env;(void)cls;
    if(dual_active && campaign==9 && target==9){
        extern void pads_lower_cancel(void);
        pads_lower_cancel();
    }else if(dual_active && campaign>=5 && campaign<=12 && campaign-4==choice_active && target>=0 && target<=9)
        choice_request=(campaign-4)*16+target;
    else if(dual_active && campaign==file_active && campaign && target>=0 && target<=11 && target!=7)
        file_request=campaign*16+target;
}
static void title_frame(jint *s,const char *place,int iris){
    static int grace,page;
    extern uint32_t g_bgscroll;
    unsigned drawn=atomic_exchange(&title_drawn,0);
    // The title preloads world-map models, so the last ROM path cannot identify it.
    uint32_t a=0,b=0;
    if(dual_active && place && !s[0] && !(drawn&1)){
        a=file_selector(1);b=file_selector(2);
    }
    file_active=a?1:b?2:0;
    if(file_active){
        // The handheld has one bottom-row submode. Never park the
        // native cursor on the removed web applet, even on D-pad input.
        if(a && *gw32(a)==7)*gw32(a)=8;
        s[1]=file_active;s[2]=*gw32(a?a:b);s[3]=1;
        // The selector has already resolved regular and quick saves for this campaign.
        uint32_t root=a?a-0x4158:b-0x4144;
        for(int k=0;k<3;k++)s[4+k]=*gw32(root+0xfd0+k*0xfac);
        drawn|=2;
    }else{
        file_request=0;
        if(!s[0]){
            s[3]=0;
            // Keep the native maintenance flow in charge of every confirmation.
            if(dual_active && !(drawn&1))for(int dl=0;dl<=1;dl++){
                uint32_t p=*gw32(dl?0xeab438:0xeaada8);
                if(!actor_ptr(p)||*gw32(p)!=(dl?0xe0047c:0xe003fc))continue;
                uint32_t op=*gw32(p+(dl?0x1463c:0x1467c)),state=*gw32(p+0x30);
                if((op==1||op==2) && state>=(dl?0xeab614:0xeaafa4) && state<=(dl?0xeab874:0xeab204)){
                    s[1]=dl+1;s[3]=op+1;drawn|=2;
                    break;
                }
            }
        }
    }
    if(!place || !dual_active || s[0])grace=0;
    else if(drawn){page=(drawn&1)?3:4;grace=2;}
    else if(grace)grace--;
    title_live=grace>0 && page==3;
    if(!title_live)title_tap=false;
    if(!grace)return;
    if(page==4){
        s[0]=4;s[11]=iris?iris-1:255;
        return;
    }
    uint32_t m=g_bgscroll;
    float x=actor_ptr(m)?gwf(m+0x74):0,width=actor_ptr(m)?gwf(m+0x68):0;
    extern uint64_t renderer_present_count(void);
    s[0]=3;s[1]=1;s[11]=iris?iris-1:255;
    s[9]=(jint)(renderer_present_count()%200);
    if(fabsf(x)<100000 && width>1 && width<4096){
        s[8]=lroundf(x*256);s[10]=lroundf(width*256);
    }

}
void rg_iris(float diameter) {
    iris_sample = 1 + (int)(255 * fminf(1, fmaxf(0, diameter / 2.40f)));
}
JNIEXPORT void JNICALL Java_io_github_reluxe_CourseScreen_snapshot(JNIEnv *env, jclass cls, jintArray out) {
    (void)cls;
    if ((*env)->GetArrayLength(env,out) < 64) return;
    jint tmp[64];
    pthread_mutex_lock(&hud_lock);
    memcpy(tmp,hud_copy,sizeof(tmp));
    pthread_mutex_unlock(&hud_lock);
    // ShowControllerSupport blocks the normal HUD tick while joining.
    extern bool pads_wanted(int *,int *);
    int want,have;
    if(dual_active && pads_wanted(&want,&have)){
        tmp[0]=5;tmp[1]=5;tmp[2]=-1;tmp[3]=1;tmp[4]=want;tmp[5]=have;tmp[6]=campaign_page;tmp[11]=255;
    }
    (*env)->SetIntArrayRegion(env,out,0,64,tmp);
}
// v1.0.0 TextBox stores its UTF-16 HUD digits inline. Validate both the
// pane's identity and the buffer before reading through a cached handle.
static int hud_value(int k) {
    uint32_t p = hud_panes[k];
    if (!p || strncmp((const char *)(uintptr_t)(GUEST_WINDOW+p+0x88),hud_names[k],24)) return -1;
    if (k >= 3) return (*gw32(p+0x40) & 0xff00) != 0;
    if (*gw32(p+0xac) != p+0x164) return -1;
    int n = *gw32(p+0xd4)>>16, result=0;
    if (n < 1 || n > (k==0 ? 9 : 2)) return -1;
    for (int i=0;i<n;i++) {
        unsigned d = *(volatile uint16_t *)(uintptr_t)(GUEST_WINDOW+p+0x164+2*i) - '0';
        if (d>9) return -1;
        result=result*10+d;
    }
    return result;
}
static uint32_t map_camera(void){
    // CS camera handle lookup, main 0x3fee28 and 0x208dfc.
    uint32_t cs=*gw32(0xe8c188),mgr=*gw32(0xe7b400);
    if(!actor_ptr(cs)||!actor_ptr(mgr))return 0;
    uint32_t id=*gw32(cs+0xc78),tab=*gw32(mgr+0x6a24);
    if(!id || !actor_ptr(tab))return 0;
    uint32_t p=*gw32(tab+(id>>22)*4);
    return actor_ptr(p) && *gw32(p+8)==id && !(*gw32(p+0x10)>>24)?p:0;
}
static _Atomic uint32_t map_labels[2];
static _Atomic int map_request,map_panel;
static _Atomic unsigned menu_confirm;
static _Atomic bool map_live,map_look;

JNIEXPORT void JNICALL Java_io_github_reluxe_CourseScreen_mapButton(JNIEnv *env,jclass cls,jint bit){
    (void)env;(void)cls;
    if(map_live && (bit==6 || bit==7 || bit==10))map_request=bit;
}

static void map_text(jint *out,int slot,int limit){
    uint32_t p=map_labels[slot];
    memset(out,0,limit*sizeof(jint));
    const char *name=slot?"T_CourseNum_00":"T_CourseName_00";
    if(!actor_ptr(p)||strncmp((const char*)(uintptr_t)(GUEST_WINDOW+p+0x88),name,24))return;
    uint32_t buf=*gw32(p+0xac);
    if(buf!=p+0x164)return;
    unsigned n=*gw32(p+0xd4)>>16;
    for(unsigned i=0;i<n && i<limit;i++){
        unsigned ch=*(volatile uint16_t*)(uintptr_t)(GUEST_WINDOW+buf+2*i);
        if(ch<32 || ch==0xfffc || ch>=0xe000)break;
        out[i]=ch;
    }
}

static _Atomic unsigned map_node,map_indices;
// Deluxe uses different orderings for completion bytes and packed star coins.
// Resolve both once per stop on the guest thread using the game's own lookup.
static void map_lookup(Cpu *c){
    unsigned node=map_node;
    if(!node || (map_indices>>16)==node)return;
    Cpu saved=*c;
    unsigned packed=node<<16;
    for(unsigned k=0;k<2;k++){
        c->x[0]=(node>>8)-1;c->x[1]=node&255;c->x[2]=k;
        guest_call32(c,0x60e5b0);
        packed|=(c->x[0]&255)<<(8*k);
        *c=saved;
    }
    map_indices=packed;
}
static bool map_frame(jint *s,int iris){
    uint32_t stage=*gw32(0xe89e18),camera=map_camera();
    if(!camera || !actor_ptr(stage) || *gw32(stage)!=0xdd5ebc || !map_labels[1])return false;
    int index=*gw32(stage+20);
    map_text(s+20,0,28);
    map_text(s+48,1,16);
    if(!s[48] || (unsigned)index>=256)return false;
    // Key the two game tables by the displayed world, even during camera pans.
    static const unsigned initials[]={0x6a61,0x751c,0x8584,0x51b0,0x82cf,0x5ca9,0x68c9,0x6843,0x7279};
    unsigned w=0;
    while(w<9 && initials[w]!=s[48])w++;
    if(w==9)return false;
    map_node=(w+1)*256+index;
    s[0]=2;s[1]=1;s[2]=index+1;s[5]=map_panel;
    extern int cheats_lives(void);
    s[3]=cheats_lives();
    unsigned idx=map_indices,entry=idx&255,coins=(idx>>8)&255;
    uint32_t progress=*gw32(0xec6d78);
    s[6]=(idx>>16)==map_node;
    s[4]=s[7]=-1;
    if((idx>>16)==map_node && actor_ptr(progress)){
        const volatile uint8_t *data=(const volatile uint8_t *)(uintptr_t)(GUEST_WINDOW+progress);
        if(entry<123)s[4]=data[0x31c+entry];
        if(coins<82)s[7]=(data[0x38+coins/2]>>(4*(coins&1)))&7;
    }
    s[11]=iris?iris-1:255;s[13]=hud_character;
    return true;
}
static void hud_frame(const char *place, uint32_t timer, uint32_t tick, bool moving) {
    static int light=255, world, number, held_black;
    static const char *prev;
    static jint state[64];
    int iris=atomic_exchange(&iris_sample,0);
    if (place!=prev) {
        prev=place;
        const char *tag=place ? strstr(place,"course ") : NULL;
        world=number=held_black=0;
        light=255;
        memset(state,0,sizeof(state));
        if (tag) sscanf(tag,"course %d-%d",&world,&number);
    }

    if (!world || !timer) {
        if (!world) memset(hud_panes,0,sizeof(hud_panes));
        state[0]=0;
    } else {
        if (iris) { light=iris-1; held_black=0; }
        else if (light>20 || ++held_black>150) light=255;
        else light=0;
        int points=hud_value(0), coins=hud_value(1), lives=hud_value(2);
        if (points>=0 && coins>=0 && lives>=0) {
            state[1]=world; state[2]=number; state[3]=lives; state[4]=coins;
            state[5]=points; state[6]=(tick+4095)>>12;
            for(int k=0;k<3;k++) {
                int v=hud_value(3+k);
                if(v>=0) state[7]=(state[7]&~(1<<k))|(v<<k);
            }
            extern uint32_t g_bgscroll;
            uint32_t m=g_bgscroll;
            if(m>=0x10000000u && m<0xf0000000u && !(m&3)){
                float x=gwf(m+0x74), y=-gwf(m+0x80), w=gwf(m+0x68);
                if (fabsf(x)<65536 && fabsf(y)<65536 && w>1 && w<4096) {
                    state[8]=lroundf(x);state[9]=lroundf(y);state[10]=lroundf(w);
                }
            }
            if (moving) { state[0]=1; }

            state[11]=light;
            state[12]=strstr(place,"Luigi U")!=NULL;
            state[13]=hud_character;
        }
    }
    bool at_map=place && !strcmp(place,"the world map") && !timer;
    if(!at_map)map_labels[0]=map_labels[1]=0;
    map_live=at_map && map_frame(state,iris);
    if(map_live)state[12]=0;
    title_frame(state,place,iris);
    choice_frame(state,iris);
    stock_gate(world>=1 && world<=9 && timer && moving && light==255 && state[0] && tick>4096);
    state[14]=stock;state[15]=stock_ready;state[16]=stock_seq;
    state[17]=delivery;
    if(world && timer && state[0] && light==255 && moving){
        uint32_t p=first_player(),cam=*gw32(0xec6484);
        if(p && actor_ptr(cam) && gwf(cam+0x68)>1 && gwf(cam+0x6c)>1){
            float x=.5f+(gwf(p+0x6c)-gwf(cam+0x74))/gwf(cam+0x68);
            float y=.5f-(gwf(p+0x70)+16-gwf(cam+0x80))/gwf(cam+0x6c);
            if(x>=0 && x<=1 && y>=0 && y<=1){state[18]=lroundf(x*960);state[19]=lroundf(y*576);}
        }
    }
    pthread_mutex_lock(&hud_lock);
    // Junctions keep the world header and controls but have no course card.
    bool junction = at_map && !state[0] && hud_copy[0]==2;
    if(junction){
        hud_copy[12]=-1;
        hud_copy[5]=map_panel;
        hud_copy[11]=iris?iris-1:255;
        hud_copy[19]=menu_confirm;
    }else memcpy(hud_copy,state,sizeof(state));
    // Only publish transitional pages to the display. The stock gate, input
    // and game HUD keep using the actual scene, even during a slow load.
    static int last_scene,loading,leaving,arrival,course_world,intro_end;
    static bool map_iris;
    static int closing_iris;
    if(state[0]){
        last_scene=state[0];
        if(last_scene==1)course_world=world;
        loading=leaving=arrival=intro_end=0;
        map_iris=false;closing_iris=0;
    }else if(world && last_scene==2 && world<=9){
        // Course archive opens before the coloured wipe. A pipe keeps its
        // course; never replace it with a new course intro.
        ++loading;
        // The clock is frozen for the spawn pose. Publish the real HUD once
        // populated, without advancing last_scene or enabling gameplay input.
        if(timer && state[1]==world && state[6]>0 && loading>140){
            if(!intro_end)LOG("[lower] course HUD ready at present %d, aperture %d\n",loading,iris);
            ++intro_end;
            hud_copy[0]=1;
            hud_copy[11]=iris?iris-1:255;
            extern int cheats_lives(void);
            int lives=cheats_lives();
            if(lives>=0 && lives<=99)hud_copy[3]=lives;
            hud_copy[15]=0;
        }else{
            hud_copy[0]=7;hud_copy[1]=world;hud_copy[2]=number;
            hud_copy[3]=loading;hud_copy[4]=0;
            hud_copy[5]=iris;
            hud_copy[11]=255;
        }
    }else if(!junction && place && !strcmp(place,"the world map")){
        if(last_scene==1 && !arrival && leaving<55){
            // Scene switch precedes the actual mask (including a lost life).
            hud_copy[0]=8;hud_copy[3]=++leaving;
            // Follow the rendered iris until fully closed. Only the
            // non-circular loss mask needs the scene-relative fallback.
            if(iris)closing_iris=iris;
            hud_copy[11]=closing_iris?closing_iris-1:
                (int)fminf(255,fmaxf(0,(45-leaving)*255.f/36.f));
        }else if(at_map && map_labels[1] && map_camera()){
            // The camera and wipe are live well before the localized course
            // label. Draw the field, without exposing placeholder glyphs.
            hud_copy[0]=6;hud_copy[1]=last_scene==1?course_world:0;
            hud_copy[3]=++arrival;
            if(iris)map_iris=true;
            hud_copy[11]=iris?iris-1:map_iris?255:
                (int)fminf(255,fmaxf(0,(arrival-26)*9));
        }
    }
    // The old map HUD remains allocated under the closing mask, and the
    // new selector isn't interactive until after its opening animation.
    if(state[0]==2)hud_copy[19]=menu_confirm;
    static unsigned exit_age,field_age;
    if(atomic_exchange(&to_files,false)){
        exit_age=1;field_age=0;
        map_request=0;choice_request=0;file_request=0;
    }
    if(exit_age){
        if(state[0]==1 || state[0]==3 || state[0]==5 ||
           (state[0]==4 && state[3]) || ++exit_age>360){
            exit_age=field_age=0;
        }else if(field_age || (title_parent() && !map_live && actor_ptr(*gw32(0xeaada8)))){
            hud_copy[0]=9;hud_copy[1]=campaign_page;
            hud_copy[11]=(int)fminf(255,fmaxf(0,(int)++field_age*9.f-243));
        }else{
            hud_copy[0]=8;
            hud_copy[11]=0;
        }
    }
    pthread_mutex_unlock(&hud_lock);
}

static _Atomic float course_scale = 1.0f;
float course_zoom(void) { return course_scale; }
static void course_camera_frame(void) {
    extern uint32_t cheats_course_timer(void);
    extern _Atomic uint64_t g_input_buttons;
    static uint32_t last_timer, tick;
    static int held, coast;
    static float blend, enter;
    static bool active;
    const char *place = g_place;
    bool course = place && strstr(place, "course");
    uint32_t timer = cheats_course_timer();
    uint32_t now = timer ? *gw32(timer + 0x14) : 0;
    if (course && !active) {
        active = true;
        held = coast = 0;
        blend = 0;
        LOG("[camera] loading course at %.3f\n", (double)course_scale);
    }
    if (!course && active && !timer) {
        active = false;
        LOG("[camera] course retired at %.3f\n", (double)course_scale);
    }
    if (course && timer && timer == last_timer && now < tick && tick - now < 4096) {
        uint64_t keys = g_input_buttons;
        bool run = (keys & 0xcu) && (keys & 0x55000u); // X/Y and horizontal stick or d-pad
        if (run) {
            if (held < 60) ++held;
            if (held == 60 || coast) coast = 42;
        } else {
            held = 0;
            if (coast) --coast;
        }
        float prev = blend;
        blend = coast ? fminf(1, blend + 1.0f/78) : fmaxf(0, blend - 1.0f/84);
        if ((prev == 0 && blend > 0) || (prev < 1 && blend == 1) || (prev > 0 && blend == 0))
            LOG("[camera] run blend %.3f\n", blend);
    }
    hud_frame(place, timer, now, timer && timer==last_timer && now<tick && tick-now<4096);
    last_timer = timer;
    tick = now;
    enter = active ? fminf(1, enter + 1.0f/30) : fmaxf(0, enter - 1.0f/30);
    course_scale = 1.0f + 0.12f * enter * enter * (3 - 2 * enter) * (1 - 0.42f * blend * blend * (3 - 2 * blend));
}
#endif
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
#ifdef __ANDROID__
    if(dual_active && (name[0]=='N'||name[0]=='P'||name[0]=='T')){
        // Move only calculated matrices. Leave source coordinates, focus and
        // the game's copy/delete dialogs intact for native navigation.
        uint32_t u=*gw32(p+12);
        const char *par=actor_ptr(u)?(const char*)(uintptr_t)(GUEST_WINDOW+u+136):"";
        if(!strcmp(name,"N_CharaBtn_00"))card_pose(p);
        if(!strcmp(name,"T_PageNum_00") && tips_live)help_page=p;
        if(!strcmp(par,"N_Touch_00")&&!strcmp(name,"N_CaptureName_00"))
            gwf_set(p+0x6c,gwf(p+0x6c)-20.f);
        if((!strcmp(par,"N_CharaBtn_00")&&!strcmp(name,"N_ArrowBtn_00"))||
           (!strcmp(par,"N_Selector_00")&&!strcmp(name,"N_Guide_00"))||
           (!strcmp(par,"N_CharaWin_00")&&!strcmp(name,"N_Arrow_00"))||
           (!strcmp(par,"N_Touch_00")&&!strcmp(name,"N_Indicator_00"))||
           (!strncmp(par,"N_Mode_0",8)&&(!strncmp(name,"Pa_BtnL_",8)||!strncmp(name,"Pa_BtnR_",8)))||
           (!strcmp(par,"N_Center_00")&&(!strcmp(name,"N_Story_00")||!strcmp(name,"N_VS_00")||!strcmp(name,"N_Choice_00")))||
           (tips_live&&(!strcmp(name,"Pa_Close_00")||!strcmp(name,"Pa_ArrowBtnR_00")||!strcmp(name,"Pa_ArrowBtnL_00")))||
           (choice_active==7&&(!strcmp(name,"Pa_CancelDelete_00")||!strcmp(name,"Pa_CancelCopy_00")))||
           ((file_active||choice_active||actor_ptr(*gw32(0xea1468)))&&
            (!strcmp(name,"Pa_ReturnBtn_00")||!strcmp(name,"Pa_Return_00")))||
           (choice_active && !strcmp(name,"N_Cursor_00")))
            gwf_set(p+0x5c,-8192.f);
        static uint32_t file_roots[2];
        if(!strcmp(name,"Pa_Return_00")){
            uint32_t group=*gw32(p+12);
            uint32_t root=actor_ptr(group)?*gw32(group+12):0;
            if(actor_ptr(root) && (root==file_roots[0]||root==file_roots[1]) &&
                (file_active||file_selector(1)||file_selector(2)))
                gwf_set(p+0x5c,-8192.f);
        }
        if(file_active && !strcmp(name,"N_Cursor_00"))
            gwf_set(p+0x5c,-8192.f);
        else if(!strcmp(name,"Pa_DLBtn_00")||!strcmp(name,"Pa_MarioUBtn_00")||
                !strcmp(name,"N_ModeBtn_00")||!strcmp(name,"N_Delete_00")||
                !strcmp(name,"N_Copy_00")||!strncmp(name,"Pa_SaveData_",12)||!strcmp(name,"T_Index_00")){
            uint32_t up=*gw32(p+12);
            if(actor_ptr(up)){
                const char *parent=(const char*)(uintptr_t)(GUEST_WINDOW+up+136);
                if(!strcmp(parent,"N_SaveData_00")){
                    if(!strncmp(name,"Pa_SaveData_",12)){
                        uint32_t group=*gw32(up+12);
                        if(actor_ptr(group))file_roots[gwf(p+0x6c)>50]=*gw32(group+12);
                        gwf_set(p+0x6c,10.f);
                    }
                    else if(!strcmp(name,"T_Index_00"))gwf_set(p+0x6c,197.f);
                    else gwf_set(p+0x5c,-8192.f);
                }else if(!strcmp(parent,"N_Btn_00") && name[0]=='N')gwf_set(p+0x5c,-8192.f);
            }
        }
    }
    if(dual_active && name[0]=='N' && !strcmp(name,"N_TitleText_00"))
        gwf_set(p+0x5c,-8192.f);
    if(dual_active && name[0]=='N' && name[1]=='_' && !map_look &&
       (!strcmp(name,"N_Menu_00") || !strcmp(name,"N_Camera_00") ||
        !strcmp(name,"N_Item_00") || !strcmp(name,"N_L_00")) &&
       !strcmp(game_level_name(),"the world map"))
        gwf_set(p+0x5c,-8192.f);
    if(!strcmp(name,"T_CourseName_00"))map_labels[0]=p;
    if(!strcmp(name,"T_CourseNum_00"))map_labels[1]=p;
    if(dual_active && name[1]=='_' && (name[0]=='N'||name[0]=='T') && strstr(game_level_name(),"course ")){
        // Move the calculated matrices, leaving the source alpha and digits
        // intact for the lower screen and allowing the game to animate them.
        if(!strcmp(name,"N_ZankiAll_00") || !strcmp(name,"N_StarCoinNum_00") ||
           !strcmp(name,"N_Score_00") || !strcmp(name,"T_1UP_00"))
            gwf_set(p+0x5c,-8192.f);
        else if(!strcmp(name,"N_Coin_00") && gwf(p+0x5c)<-400)
            gwf_set(p+0x6c,gwf(p+0x6c)+119.f);
    }
    if ((name[0]=='T' || name[0]=='P') && name[1]=='_' && strstr(game_level_name(),"course "))
        for (int i=0;i<6;i++) if (!strncmp(name,hud_names[i],24)) { hud_panes[i]=p; break; }
#endif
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
int game_toad_swap_shown(void) {
#ifdef __ANDROID__
    if(dual_active && choice_active==2)return 0;
#endif
    return bt_frames ? 0 : toad_card();
}
void game_toad_swap_press(void) { int k = game_toad_swap_shown(); if (k) g_toad_req = k; }
static uint64_t toad_swap(uint64_t b) {
    static bool y_was;
    bool y = b & BTN_BIT(GB_Y);
    int card = toad_card();
#ifdef __ANDROID__
    if ((b & BTN_BIT(GB_A)) && !game_in_play()) {
        int choice=char_select_choice();
        if ((unsigned)choice<6) hud_character=choice;
    }
#endif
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
#ifndef __ANDROID__
void rt_title_menu32(Cpu *c){(void)c;}
#endif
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
#ifdef __ANDROID__
    // main+0x24808 constructs the title / file selector, including quick-save return.
    if(q[1]==0x224808 && map_live)to_files=true;
#endif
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
#ifdef __ANDROID__
    if(!tm){stock_owner=-1;stock=0;}
    b=stock_input(c,b,cw.in && cw.story && !cw.died && story_course(g_place));
#endif
    if (cw.in) cw.pending = CW_NONE;
    return b;
}

#ifdef __ANDROID__
// The command HUD hides for both the menu and the item list. Remember the
// opening edge only until its transition completes; the zoom HUD is distinct.
static uint64_t map_panel_input(uint64_t b){
    extern uint64_t renderer_present_count(void);
    static unsigned pulse,left,opening,active,previous;
    static bool close_queued;
    static uint64_t started;
    unsigned tap=atomic_exchange(&map_request,0);
    uint32_t stage=*gw32(CMD_OBJ_PTR);
    if(!map_live || !actor_ptr(stage) || *gw32(stage)!=0xdd5ebc){
        left=opening=active=previous=0;
        close_queued=false;map_panel=0;map_look=false;
        return b;
    }
    uint32_t state=*gw32(stage+0xb40+0x14);
    bool home=state==0xea2c4c,look=state==0xea2dcc,panel=state==0xea2e8c;
    uint64_t now=renderer_present_count();
    unsigned source=opening?opening:active;
    if(look || (panel && (source==GB_R || source==GB_PLUS))){
        active=look?GB_L:source;
        opening=0;
    }else if(active || (opening && now-started>90)){
        active=opening=0;
        close_queued=false;
    }
    if((b&BTN_BIT(GB_B)) || (active==GB_PLUS && (b&BTN_BIT(GB_PLUS))))close_queued=false;
    if(tap){
        if(tap==active || tap==opening)close_queued=true;
        else if(!active && !opening && home){
            pulse=tap;left=3;
        }
    }
    // A second tap during the opening wipe waits for the native close handler.
    // The menu and item list lock input longer than the map camera.
    if(active && close_queued && now-started>=(active==GB_L?30u:54u)){
        pulse=active==GB_PLUS?GB_PLUS:GB_B;left=3;close_queued=false;
    }
    if(left){b|=BTN_BIT(pulse);left--;}
    unsigned edge=(unsigned)b&~previous;
    previous=(unsigned)b;
    if(home && !opening && (edge&(BTN_BIT(GB_L)|BTN_BIT(GB_R)|BTN_BIT(GB_PLUS)))){
        opening=(edge&BTN_BIT(GB_PLUS))?GB_PLUS:(edge&BTN_BIT(GB_L))?GB_L:GB_R;
        started=now;
    }
    map_look=look||opening==GB_L;
    if(active==GB_PLUS && (edge&BTN_BIT(GB_A)))++menu_confirm;
    map_panel=active;
    return b;
}
bool rg_grid_active(void){return dual_active && choice_active==2;}
static void bind_card(Cpu *c,uint32_t cursor,unsigned target){
    // Card layout, portrait, difficulty and name use a separate native refresh.
    Cpu saved=*c;
    uint32_t card=cursor-0x5010;
    *gw32(cursor)=target;
    c->x[0]=card;c->x[1]=*gw32(card+0x500c);c->x[2]=target;
    guest_call32(c,0x6a5e98);
    *c=saved;
}
static uint64_t grid_move(Cpu *c,uint64_t b){
    static unsigned held;
    static bool blue;
    static uint64_t next;
    extern uint64_t renderer_present_count(void);
    if(!dual_active || choice_active!=2){held=0;blue=false;return b;}
    if(choice_request)blue=false;
    if(blue)b|=BTN_BIT(GB_L);
    unsigned dirs=((b>>12)|(b>>16))&15;
    b&=~(0xffull<<12);
    if(!dirs || (b&3)){held=0;return b;}
    uint64_t now=renderer_present_count();
    if(held==dirs && now<next)return b;
    next=now+(held==dirs?10:20);held=dirs;
    int focus=0,first=0,who=0;
    uint32_t cursor=0;
    if(choice_selector(&cursor,&focus,&first,&who)!=2)return b;
    int start=campaign_page==2?1:0,target;
    if(dirs&5){
        int left=focus<3?start:3,count=focus<3?3-start:3;
        target=left+(focus-left+((dirs&1)?count-1:1))%count;
    }else target=focus<3?focus+3:(focus-3<start?start:focus-3);
    blue=target==3;
    if(blue)b|=BTN_BIT(GB_L);else b&=~BTN_BIT(GB_L);
    card_switch(focus,target,dirs);
    bind_card(c,cursor,target);
    return b;
}
#endif
uint64_t game_buttons(Cpu *c, uint64_t b) {
    if (!g_guest.a32) return b;
#ifdef __ANDROID__
    if(map_live)map_lookup(c);
    b=map_panel_input(b);
#endif
#ifdef __ANDROID__
    extern uint64_t renderer_present_count(void);
    static uint64_t pending_start;
    static int pending_target=-1;
    if(choice_request || (b&0xff000))pending_target=-1;
    b=grid_move(c,b);
    if(pending_target>=0){
        int focus=0,first=0,who=0;
        uint32_t cursor=0;
        uint64_t age=renderer_present_count()-pending_start;
        if((b&0xffff)||!dual_active||age>22||choice_selector(&cursor,&focus,&first,&who)!=2)pending_target=-1;
        else{
            bool toad=pending_target==2||pending_target==3;
            if(toad && (focus==2||focus==3) && focus!=pending_target && age>=2)b|=BTN_BIT(GB_L);
            if(age>=6 && (focus==pending_target || (toad && (focus==2||focus==3))))
                b|=BTN_BIT(GB_A);
        }
    }
    int req=atomic_exchange(&choice_request,0);
    if(req && dual_active && req/16==choice_active && !(b&0xffff)){
        int focus=0,first=0,who=0,target=req%16;
        uint32_t cursor=0;
        int step=choice_selector(&cursor,&focus,&first,&who);
        if(step && step==req/16){
            if(target==9 || (step==3 && target==0))b|=BTN_BIT(GB_B);
            else if(step==2 && target<6){
                if(target==0 && campaign_page==2)return b;
                card_switch(focus,target,0);
                bind_card(c,cursor,target);
                pending_target=target;pending_start=renderer_present_count();
            }
            else if(step==7){
                if(target>=1 && target<=3 && (who&(1<<(target-1)))){
                    *gw32(cursor)=target;
                    b|=BTN_BIT(GB_A);
                }
            }
            else if(step==6 && !target)b|=BTN_BIT(GB_A);
            else if(cursor && target>=first && target<(step==1?4:2)){
                *gw32(cursor)=step==1?target+(first?4:1):step==4?2-target:(*gw32(cursor)&2)|target;
                b|=BTN_BIT(GB_A);
            }
        }
    }
    int choice=atomic_exchange(&file_request,0);
    if(choice && dual_active && choice/16==file_active){
        int target=choice%16;
        uint32_t cursor=file_selector(choice/16);
        if(cursor && !(b&0xffff)){
            if(target==9)b|=BTN_BIT(GB_B);
            else if(target==10)b|=BTN_BIT(GB_L);
            else if(target==11)b|=BTN_BIT(GB_R);
            else if(target!=7 && target<=(choice/16==2?3:8)){
                *gw32(cursor)=target;
                b|=BTN_BIT(GB_A);
            }
        }
    }
    uint32_t sel=file_active==1?file_selector(1):0;
    if(sel && *gw32(sel)==7)*gw32(sel)=8;
    if(sel && (b&1) && *gw32(sel)==8)tips_live=true;
    if(choice_active==8 && tips_live){
        if(req==128)b|=BTN_BIT(12);
        if(req==129)b|=BTN_BIT(14);
        if(req==137)b|=BTN_BIT(GB_B);
    }
    static int touch_frames;
    if(!title_live)touch_frames=0;
    else if(atomic_exchange(&title_tap,false))touch_frames=3;
    if(touch_frames){b|=BTN_BIT(GB_L)|BTN_BIT(GB_R);touch_frames--;}
#endif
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
