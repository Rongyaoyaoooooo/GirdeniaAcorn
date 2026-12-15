// The games this program runs (runtime/title.c), and the one it runs now. Everything that depends on the game - its
// title and build ids, its folder under extracted/ and user/, its name on the screen - comes from here.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const char *key;       // its folder: extracted/<key>/{exefs,romfs}, user/<key>/, build/<key>/ (the game library)
    const char *port;      // what it's called here: "Liftoff 1"
    const char *name;      // the game it runs, whose files the player brings: "Pikmin 1"
    const char *version;   // the version its game code is made from ("1.1.0")
    uint64_t title_id;
    uint8_t build_id[8];   // of its main: the first bytes (NSO header, 0x40)
    bool nvn;              // it draws with NVN (runtime/nvn); else with Vulkan itself (runtime/hle/gvk.c), where the
                           // settings that act on NVN's textures and render targets do nothing and aren't shown
    const char *marker;    // a folder at the top of its romfs, and only its
    bool a32;              // 32-bit code (runtime/arm32.c, tools/gen32.py)
} Title;

enum { TITLE_PIKMIN1, TITLE_PIKMIN2, TITLE_PIKMIN3, TITLE_COUNT };
extern const Title k_titles[TITLE_COUNT];

#ifdef __cplusplus
extern "C" {
#endif
const Title *title_now(void);          // the game picked (Pikmin 1 until something picks another)
int title_index(void);                 // ... as TITLE_*
void title_set(int index);             // before boot (the start screen, --title, LARECOMP_TITLE)
bool title_given(void);                // one was asked for (--title, LARECOMP_TITLE), or picked already
int title_find(const char *key);       // "liftoff1" -> TITLE_PIKMIN1; -1: no such game
const char *title_root(int index);     // "extracted/<key>" (relative to the data root)
#ifdef __cplusplus
}
#endif
