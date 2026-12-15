// The games this program runs (runtime/title.h).
#include "title.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// New Super Mario Bros. U Deluxe (2019) is 32-bit ARM code (runtime/arm32.c, tools/gen32.py) drawing with NVN
// (runtime/nvn), built with SDK 4.4.0
const Title k_titles[TITLE_COUNT] = {
    [TITLE_RELUXE] = {"reluxe", "Reluxe", "New Super Mario Bros. U Deluxe", "1.0.0", 0x0100EA80032EA000ull,
                      {0xae, 0xe6, 0xdc, 0xcc, 0x06, 0xd9, 0xc0, 0x5b}, true, "RDashRes", true},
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
        g_index = e >= 0 ? e : TITLE_RELUXE;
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
