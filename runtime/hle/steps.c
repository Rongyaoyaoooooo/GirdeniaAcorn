// The game's steps, made the same in every copy that gets the same buttons: what online co-op stands on (online.c). A
// step is one read of player 1's controller: the game does one per update, 60 a second. In a session
//   - the random numbers start from the session's seed instead of the clock: sead::Random's seeding (main 0xb0ebb4, the
//     only function that does) takes the low half of the system tick;
//   - each step begins once the game's other threads have done what they were given (loading, mostly), so a load takes
//     as many steps on any computer.
// Neither runs in a player's game otherwise.
//
// Tests:
//   LARECOMP_INPUT_STEPS=1        the scripts' frames are steps, not frames presented (input.c)
//   LARECOMP_STEPS_SEED=<n>       the random numbers start from n, as in a session
//   LARECOMP_STEPS_SETTLE=1       the steps settle, as in a session
//   LARECOMP_STEPS_SLOW_READS=<n> each read of a game file takes up to n ms longer, at random (a slow disk)
//   LARECOMP_STEPS_LOG=<file>     a line per step: the step, the course timer, lives, the course camera's box (its bits),
//                                 the random numbers' state
//   LARECOMP_STEPS_DRIFT=<step>   the random numbers changed at that step: a copy that isn't the others' any more
//   LARECOMP_STEPS_DUMP=<step>:<file>  the game's memory at that step, to compare two runs' (zero pages left out)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdatomic.h>

#include "../hle.h"
#include "../kernel.h"
#include "../rt.h"
#include "online.h"

#ifdef _WIN32
#include <windows.h>
#endif

#define RANDOM_SEED_LR 0xb0ebc8u  // (after sead::Random's clock read)
#define RANDOM_PTR 0xecf4e4u      // sead::GlobalRandom's instance: four words

uint32_t g_bgscroll;  // BgScrollMgr, as of its last update (runtime/hle/game.c rt_bgscroll_wide32)

// nn::os::GetSystemTick() -> Tick, in memory at x0
HLE_FUNC("_ZN2nn2os13GetSystemTickEv", os_system_tick) {
    static int64_t seed = -2;
    if (seed == -2) seed = getenv("LARECOMP_STEPS_SEED") ? atoll(getenv("LARECOMP_STEPS_SEED")) : -1;
    uint64_t t = rt_ticks();
    if (c->r[14] == RANDOM_SEED_LR) {
        if (online_playing()) t = online_rules()->seed;
        else if (seed >= 0) t = (uint64_t)seed;
    }
    ST64(c->x[0], t);
}

#ifdef _WIN32
static void dump_memory(const char *path, uint64_t step) {
    FILE *f = fopen(path, "wb");
    if (!f) { LOG("[steps] can't write %s\n", path); return; }
    setvbuf(f, NULL, _IOFBF, 1 << 20);
    static const uint8_t zero[4096];
    uint64_t kept = 0;
    for (uint64_t a = GUEST_LO; a < GUEST_LO + 0x100000000ull;) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) { a += 0x10000; continue; }
        uint64_t end = (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
        DWORD p = mi.Protect & 0xff;
        if (mi.State == MEM_COMMIT && !(mi.Protect & PAGE_GUARD) && p != PAGE_NOACCESS && p)
            for (uint64_t q = a & ~0xfffull; q < end; q += 4096) {
                if (!memcmp((const void *)(uintptr_t)q, zero, 4096)) continue;
                uint32_t at = (uint32_t)(q - GUEST_LO);
                fwrite(&at, 4, 1, f), fwrite((const void *)(uintptr_t)q, 4096, 1, f);
                kept++;
            }
        a = end;
    }
    fclose(f);
    LOG("[steps] step %llu: %llu MB of the game's memory in %s\n", (unsigned long long)step, (unsigned long long)(kept >> 8), path);
}
#else
static void dump_memory(const char *path, uint64_t step) { (void)path, (void)step; }
#endif

void steps_slow_read(void) {  // (services/fs.c)
    static int ms = -1;
    if (ms < 0) ms = getenv("LARECOMP_STEPS_SLOW_READS") ? atoi(getenv("LARECOMP_STEPS_SLOW_READS")) : 0;
    if (ms <= 0) return;
    static _Atomic uint32_t r;
    uint32_t x = (atomic_fetch_add(&r, 1) + (uint32_t)plat_now_ns()) * 2654435761u;
    plat_sleep_until_ns(plat_now_ns() + (uint64_t)(x >> 16) * (uint64_t)ms * 1000000ull / 65536);
}

static void settle(uint64_t step) {
    extern KThread *_Atomic g_present_thread;  // runtime/hle/game.c
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_STEPS_SETTLE") && atoi(getenv("LARECOMP_STEPS_SETTLE"));
    if (!on && !online_playing()) return;
    KThread *late;
    uint64_t took = kernel_settle(g_present_thread, online_playing() ? 30000000000ull : 2000000000ull, &late);
    static uint64_t sum, most, n, slow;
    static int said;
    sum += took, n++, slow += took > 1000000;
    if (took > most) most = took;
    if (late && said++ < 20) LOG("[steps] step %llu: thread %x (prio %d, core %d) was still busy: not waited for any longer\n", (unsigned long long)step, late->handle, late->prio, late->core);
    if (n == 1200) {
        LOG("[steps] settling, the last 1200 steps: %.3f ms on average, %.1f ms at most, %llu over 1 ms\n", sum / 1200 / 1e6, most / 1e6, (unsigned long long)slow);
        sum = most = n = slow = 0;
    }
}

// What this step's state is, as far as it tells copies apart: the random numbers, the course's timer, its camera's height
// (its sides depend on the window's shape)
uint64_t steps_state(void) {
    extern uint32_t cheats_course_timer(void);
    uint32_t w[8] = {0}, rnd = LD32(GUEST_WINDOW + RANDOM_PTR), tm = cheats_course_timer(), m = tm ? g_bgscroll : 0;
    if (rnd >= 0x10000000u && rnd < 0xF0000000u && !(rnd & 3))
        for (int i = 0; i < 4; i++) w[i] = LD32(GUEST_WINDOW + rnd + 4 * i);
    if (tm) w[4] = LD32(GUEST_WINDOW + tm + 0x14);
    if (m >= 0x10000000u && m < 0xF0000000u && !(m & 3)) w[5] = LD32(GUEST_WINDOW + m + 0x2c), w[6] = LD32(GUEST_WINDOW + m + 0x34);
    uint64_t h = 14695981039346656037ull;
    for (int i = 0; i < 8; i++) h = (h ^ w[i]) * 1099511628211ull;
    return h;
}
RT_ON_RESET(steps_reset) { g_bgscroll = 0; }

void steps_step(uint64_t step) {  // (input.c fill_state: before the game gets this step's buttons)
    settle(step);
    static long long drift = -1;
    if (drift < 0) drift = getenv("LARECOMP_STEPS_DRIFT") ? atoll(getenv("LARECOMP_STEPS_DRIFT")) : 0;
    uint32_t rs = drift && step == (uint64_t)drift ? LD32(GUEST_WINDOW + RANDOM_PTR) : 0;
    if (rs) ST32(GUEST_WINDOW + rs, LD32(GUEST_WINDOW + rs) ^ 1), LOG("[steps] test: the random numbers changed at step %llu\n", (unsigned long long)step);
    static FILE *log;
    static const char *dump;
    static unsigned long long dump_at;
    static bool init;
    if (!init) {
        init = true;
        const char *l = getenv("LARECOMP_STEPS_LOG");
        if (l && !(log = fopen(l, "w"))) LOG("[steps] can't write %s\n", l);
        dump = getenv("LARECOMP_STEPS_DUMP");
        if (dump) dump_at = strtoull(dump, NULL, 10), dump = strchr(dump, ':') ? strchr(dump, ':') + 1 : NULL;
    }
    if (log) {
        extern uint32_t cheats_course_timer(void);
        extern int cheats_lives(void);
        uint32_t tm = cheats_course_timer(), m = tm ? g_bgscroll : 0, box[4] = {0};
        if (m >= 0x10000000u && m < 0xF0000000u && !(m & 3))
            for (int i = 0; i < 4; i++) box[i] = LD32(GUEST_WINDOW + m + 0x28 + 4 * i);
        uint32_t rnd = LD32(GUEST_WINDOW + RANDOM_PTR);
        rnd = rnd >= 0x10000000u && rnd < 0xF0000000u && !(rnd & 3) ? LD32(GUEST_WINDOW + rnd + 12) : 0;
        fprintf(log, "%llu %u %d %08x %08x %08x %08x %08x\n", (unsigned long long)step,
                tm ? LD32(GUEST_WINDOW + tm + 0x14) : 0, cheats_lives(), box[0], box[1], box[2], box[3], rnd);
        if (!(step % 60)) fflush(log);
    }
    if (dump && step == dump_at) dump_memory(dump, step);
}
