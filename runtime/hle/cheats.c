// Cheats (the menu's Cheats tab): infinite lives and a course timer that stands still. All from the runtime, on the
// game's own data each frame (runtime/hle/game.c game_pace_present calls cheats_frame): the game code players built
// stays as it is (no patch, no new game code id).
//
// Where the game keeps them (v1.0.0; found with runtime/hle/memscan.c: the lives' value through two deaths, the
// timer's through its count-down, then the statics pointing at them). Two of the game's managers, each kept by a static
// of main's:
//   - main + 0xc99de8: the players' manager (its class's vtable at 0xdf96b0), the first player's lives at +0x28 (up to
//     99, as the HUD shows them);
//   - main + 0xc99de0: the course timer (vtable 0xdf96a0): the time left at +0x14 in 1/4096 units (the HUD shows it
//     rounded up), the course's time at the start at +0x18 (400 for most).
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../settings.h"
#include "online.h"

#define PLAYERS_PTR 0xc99de8u
#define PLAYERS_VT 0xdf96b0u
#define TIMER_PTR 0xc99de0u
#define TIMER_VT 0xdf96a0u
#define MAX_LIVES 99

static inline volatile uint32_t *g32(uint32_t a) { return (volatile uint32_t *)(uintptr_t)(GUEST_WINDOW + a); }

// The object a static of main's holds, when it's the class expected (its vtable): else 0
static uint32_t object_at(uint32_t ptr, uint32_t vt) {
    if (!g_guest.a32) return 0;
    uint32_t o = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + ptr);
    if (o < 0x10000000u || o >= 0xF0000000u || (o & 3)) return 0;
    return *g32(o) == vt ? o : 0;
}

// The course timer's object (0: no course running - the title screen's own course has one too) and the first player's
// lives (-1: no players yet): runtime/hle/game.c follows courses with them
uint32_t cheats_course_timer(void) { return object_at(TIMER_PTR, TIMER_VT); }
int cheats_lives(void) {
    uint32_t pm = object_at(PLAYERS_PTR, PLAYERS_VT);
    return pm ? (int)*g32(pm + 0x28) : -1;
}

static void cheat_used(const char *what) {
    static int said;
    if (said++ < 20) LOG("[cheat] %s\n", what);
}

// ---- Infinite lives: the first player's lives stay at 99. Only that word: the three after it aren't lives the game
// takes at any value (a save with 8 7 3 0 there, all four at 99 crashed the world map's loading, on a call through a
// null function pointer at main 0x3b1b84, 2026-12-15)
static void lives_frame(void) {
    if (!ONLINE_RULE(inf_lives, g_settings.cheat_inf_lives)) return;
    uint32_t pm = object_at(PLAYERS_PTR, PLAYERS_VT);
    if (!pm) return;
    volatile uint32_t *l = g32(pm + 0x28);
    if (*l > 0 && *l < MAX_LIVES) *l = MAX_LIVES, cheat_used("lives set to 99");
}

// ---- The course timer stands still: it keeps the time it had when the cheat came on (or the course began); a new
// course, or the same one again, starts it from its own time.
// Never kept on 100 (shown rounded up: over 99 s, up to 100), where the game hurries the music: entering an area with
// the time there, its music never starts. Every New Super Luigi U course starts at 100, so with the cheat on the cave
// behind 1-2's pipe was silent (2026-12-18; held at 99.0002 s: silent, at 99.0000 s: plays; it isn't the course's own
// starting time the game compares, a start moved to 150 changed nothing). Once the timer runs it is kept at 99
// instead, as it would show a second later anyway.
#define HURRY_TIME (100u << 12)  // (the timer's 1/4096 s)
static void timer_frame(void) {
    static uint32_t kept;
    uint32_t tm = object_at(TIMER_PTR, TIMER_VT);
    if (!tm || !ONLINE_RULE(stop_time, g_settings.cheat_stop_time)) { kept = 0; return; }
    volatile uint32_t *t = g32(tm + 0x14);
    uint32_t now = *t;
    if (kept && now < kept && kept - now < 0x10000u) {
        if (kept > HURRY_TIME - 0x1000u && kept <= HURRY_TIME) kept = HURRY_TIME - 0x1000u;
        *t = kept, cheat_used("the course timer kept");
    } else {
        kept = now;
    }
}

// (debug) LARECOMP_LOG_SCENE=1: the course timer's object and the lives as they change
static void scene_log(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_LOG_SCENE") != NULL;
    if (!on) return;
    static uint32_t last_tm = 1, last_raw = 1, last_lives = 1000;
    uint32_t raw = *(volatile uint32_t *)(uintptr_t)(MAIN_BASE + TIMER_PTR), tm = object_at(TIMER_PTR, TIMER_VT);
    uint32_t pm = object_at(PLAYERS_PTR, PLAYERS_VT), lives = pm ? *g32(pm + 0x28) : 999;
    extern uint64_t renderer_present_count(void);
    if (tm != last_tm || raw != last_raw || lives != last_lives)
        LOG("[scene] frame %llu: timer global %x object %x (time %u), lives %u\n", (unsigned long long)renderer_present_count(),
            raw, tm, tm ? *g32(tm + 0x14) >> 12 : 0, lives);
    last_tm = tm, last_raw = raw, last_lives = lives;
    static uint32_t last_w[16];
    if (pm && memcmp(last_w, (const void *)g32(pm + 0x20), sizeof last_w)) {
        memcpy(last_w, (const void *)g32(pm + 0x20), sizeof last_w);
        LOG("[scene] frame %llu: players +20: %x %x %x %x | %x %x %x %x | %x %x %x %x | %x %x %x %x\n",
            (unsigned long long)renderer_present_count(), last_w[0], last_w[1], last_w[2], last_w[3], last_w[4], last_w[5],
            last_w[6], last_w[7], last_w[8], last_w[9], last_w[10], last_w[11], last_w[12], last_w[13], last_w[14], last_w[15]);
    }
}

void cheats_frame(void) {
    scene_log();
    lives_frame();
    timer_frame();
}
