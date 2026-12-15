// The games this program runs (runtime/title.h).
#include "title.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Pikmin 1 and 2 (2023) are the GameCube / Wii games' own code built for the Switch, on Nintendo's Hagi library: its
// "Flipper" part draws what the games ask of the Wii's graphics chip with Vulkan (runtime/hle/gvk.c), and its DSP part
// mixes their sound. Both were built with the same SDK (14.3.0), so they share the SDK module's generated code.
const Title k_titles[TITLE_COUNT] = {
    [TITLE_PIKMIN1] = {"liftoff1", "Liftoff 1", "Pikmin 1", "1.1.0", 0x0100AA80194B0000ull,
                       {0x3a, 0x8e, 0x74, 0x4d, 0x8f, 0x65, 0xcd, 0xea}, false, "pikmin1"},
    [TITLE_PIKMIN2] = {"liftoff2", "Liftoff 2", "Pikmin 2", "1.1.0", 0x0100D680194B2000ull,
                       {0x9a, 0x25, 0x7f, 0xab, 0x83, 0x44, 0x42, 0x14}, false, "pikmin2"},
    // Pikmin 3 Deluxe (2020) is 32-bit ARM code drawing with NVN (runtime/arm32.c, runtime/nvn)
    [TITLE_PIKMIN3] = {"liftoff3", "Liftoff 3", "Pikmin 3 Deluxe", "1.1.3", 0x0100F4C009322000ull,
                       {0xd4, 0x67, 0xf5, 0xad, 0x36, 0x7b, 0xbe, 0xe8}, true, "CMCmn", true},
};

static int g_index = -1;
static bool g_given;

int title_find(const char *key) {
    for (int i = 0; key && i < TITLE_COUNT; i++)
        if (!strcmp(k_titles[i].key, key)) return i;
    return -1;
}

int title_index(void) {
    if (g_index < 0) {
        int e = title_find(getenv("LARECOMP_TITLE"));
        g_index = e >= 0 ? e : TITLE_PIKMIN1;
    }
    return g_index;
}

const Title *title_now(void) { return &k_titles[title_index()]; }
void title_set(int index) { if (index >= 0 && index < TITLE_COUNT) g_index = index, g_given = true; }
bool title_given(void) { return g_given || title_find(getenv("LARECOMP_TITLE")) >= 0; }

const char *title_root(int index) {
    static char root[TITLE_COUNT][64];
    if (index < 0 || index >= TITLE_COUNT) index = title_index();
    snprintf(root[index], sizeof root[index], "extracted/%s", k_titles[index].key);
    return root[index];
}
