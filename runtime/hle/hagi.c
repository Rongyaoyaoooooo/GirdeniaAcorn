// Nintendo's Hagi library, which Pikmin 1 and 2 are built on: what Liftoff changes in it. Its "Flipper" draws the
// GameCube's 640-wide frame buffer (the EFB) a whole number of times larger - hagi.config's Nx.Gpu.Console.Upscale, 3 on
// a docked Switch (1920 wide), 2 in handheld - with every texture the game copies out of it at that size too, and fits
// the picture to the screen's 1920 x 1080. It takes a new factor and screen size while the game runs: that's how it
// follows a Switch in and out of its dock. tools/patches.py has it ask here for both (hagi_patches).
#include "hagi.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../nvn/vulkan/vk.h"
#include "../settings.h"

// The Video tab's resolutions: lines of the 16:9 picture (360 a step of the factor)
const int g_hagi_lines[HAGI_RES] = {1080, 1440, 2160, 2880, 4320};
const char *const g_hagi_names[HAGI_RES] = {"1080p (Switch)", "1440p", "4K", "5K (2880p)", "8K"};

bool widescreen_allowed(void);  // game.c
static int factor_wanted(void) {
    static int env = -1;  // (test) LARECOMP_UPSCALE=<n>: that factor
    if (env < 0) env = getenv("LARECOMP_UPSCALE") ? atoi(getenv("LARECOMP_UPSCALE")) : 0;
    {   // (test) LARECOMP_UPSCALE_AT=<game frame>:<n>: that factor from there on
        static long at = -1;
        static int to;
        if (at < 0) { at = 0; if (getenv("LARECOMP_UPSCALE_AT")) sscanf(getenv("LARECOMP_UPSCALE_AT"), "%ld:%d", &at, &to); }
        extern uint64_t renderer_present_count(void);
        if (at && (long)renderer_present_count() >= at) return to;
    }
    if (env > 0) return env;
    if (g_settings.res_mode == RES_FIXED) {
        int k = (g_settings.res_lines + 180) / 360;
        return k < 2 ? 2 : k > 12 ? 12 : k;
    }
    // Match display: the first size at least as large as the picture is on the screen (the whole width where it's wider
    // than 16:9: gvk_wide.c)
    double w = g_vk.sc_extent.width, h = g_vk.sc_extent.height, pic = widescreen_allowed() ? w : fmin(w, h * 16 / 9);
    int k = pic > 0 ? (int)ceil(pic / 640 - 0.02) : 3;
    return k < 2 ? 2 : k > 8 ? 8 : k;
}

// The EFB is made once, as a game starts: large enough for the setting, the display and 4K, so changes up to there apply
// at once (a larger one from the next start). Two 32-bit images of 640 x 528 times the factor squared: 97 MB at 4K.
static _Atomic int g_efb;
static int efb_factor(void) {
    if (!g_efb) {
        int k = factor_wanted(), most = g_vk.props.limits.maxImageDimension2D / 640;
        if (k < 6) k = 6;
        g_efb = k > most ? most : k;
    }
    return g_efb;
}
uint32_t rt_hagi_efb_width(void) { return (uint32_t)efb_factor() * 640; }
uint32_t rt_hagi_efb_height(void) { return (uint32_t)efb_factor() * 528; }
uint32_t rt_hagi_most_width(void) { return (uint32_t)efb_factor() * 640; }
uint32_t rt_hagi_most_height(void) { return (uint32_t)efb_factor() * 360; }
uint32_t rt_float_bits(uint32_t v) {
    float f = (float)v;
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}
static int factor_now(void) { int k = factor_wanted(), most = efb_factor(); return k < most ? k : most; }

static _Atomic int g_factor;  // what the game was last told (0: not asked yet)
int hagi_factor(void) {
    if (!g_factor) g_factor = factor_now();
    return g_factor;
}
bool hagi_drawing(void) { return g_factor != 0; }
uint32_t rt_hagi_width(void) { return (uint32_t)hagi_factor() * 640; }
uint32_t rt_hagi_height(void) { return (uint32_t)hagi_factor() * 360; }
uint32_t rt_hagi_upscale(uint32_t own) {
    static int said;
    int k = hagi_factor();
    if (ENV("LARECOMP_HAGI_LOG")) LOG("[hagi] factor read: %d\n", k);  // (debug)
    if (said != k) said = k, LOG("[hagi] drawing at %d x %d (%d times the GameCube's 640; the Switch: %u)\n", k * 640, k * 360, k, own);
    return (uint32_t)k;
}

// Each presented frame: a new setting or window size, once it has stayed for a moment (a window being dragged larger
// passes through many), goes to the game as a change of the Switch's mode. So does the first one: the library starts at
// the docked Switch's 3, whatever the config says, until it's told of a change.
static int g_told = 3;
void hagi_frame(void) {
    static int next, since;
    int k = factor_now();
    if (k == g_told) { since = 0; return; }
    if (k != next) next = k, since = 0;
    if (++since < 12 && g_told == hagi_factor()) return;
    since = 0;
    g_factor = g_told = k;
    am_switch_mode_changed();
}

RT_ON_RESET(hagi_reset) { g_factor = g_efb = 0, g_told = 3; }
