// Button prompts for the controller, keyboard or mouse in use, in Pikmin 1 and 2 (Controls tab "Button icons").
//
// Each button the games show is a picture of its own: a texture of the GameCube's that Hagi replaces with a sharper one
// of the Switch's button (data/texture_replace), found by the texture's hash. Those hashes are listed here with the
// Switch button each one shows and how it sits in its picture. Where one is bound, what the player presses for that
// button (runtime/hle/glyphs.c: their bindings, the set of icons) is drawn the same way - the gray buttons of the HUD and
// menus, the white ones in text - and put in its place as a texture pack's picture would be (gvk_pack.c). A Switch
// controller's stay the game's own, as do the sticks' on any controller.
#include "gvk_prompts.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

#include "../glyphs.h"
#include "../hle.h"
#include "../input_bind.h"
#include "../nvn/glyph_art.h"
#include "../title.h"

#include <SDL3/SDL.h>

enum { PE_WHOLE = 100, PE_UPDOWN, PE_TILT_UP, PE_TILT_DOWN, PE_ARROW, PE_GLOW };  // (a stick or the d-pad as a whole, the
// right stick up and down, the left one's moving picture, an arrow with the button's name, a button with rays around it)
typedef struct {
    uint64_t hash;
    int title, style;
    GlyphIcon icon;       // what it shows (extra: filled in from below)
    int extra;            // PE_*, or a d-pad direction (GD_*)
    float cx, cy, r, sx;  // as GaButton's
} Prompt;
static const Prompt k_prompts[] = {
    {0x963084839055321eull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_B, 0}, 0, 0.500f, 0.500f, 0.500f, 0.750f},  // 64x64
    {0x970189b0094c92f4ull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_PLUS, 0}, 0, 0.500f, 0.500f, 0.500f, 0.750f},  // 64x64
    {0x9eb6672e860f3e26ull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_MINUS, 0}, 0, 0.500f, 0.500f, 0.500f, 0.750f},  // 64x64
    {0x327671a42dddf87eull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_A, 0}, 0, 0.500f, 0.500f, 0.419f, 0.761f},  // 160x160
    {0xbefa8cc898cab26aull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_A, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0x508e6878467ba66dull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_X, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0x7d4468852658cfe4ull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_Y, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0x5dfd1a847a2311cbull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_PLUS, 0}, 0, 0.500f, 0.500f, 0.500f, 1.000f},  // 64x64
    {0x7b3dfa7b02c1ee54ull, 0, GB_GRAY, {0, GA_CIRCLE, BIND_MINUS, 0}, 0, 0.500f, 0.500f, 0.500f, 1.000f},  // 64x64
    {0xddb111e72f624dd3ull, 0, GB_GRAY, {0, GA_TRIGGER, BIND_ZL, 0}, 0, 0.500f, 0.500f, 0.500f, 1.000f},  // 64x64
    {0xf8ea1373442a4f42ull, 0, GB_GRAY, {0, GA_STICK, BIND_RSTICK, 0}, PE_UPDOWN, 0.500f, 0.500f, 0.480f, 0.750f},  // 128x128
    {0x34de7fc37b87b4ffull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.480f, 0.750f},  // 128x128
    {0xce7e7ad4461d697aull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_UP, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0xdef77256a683a1a1ull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0xe4cc6d90fde8a804ull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0xe8491fd21bdd8ad5ull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0xeaa517f23712164dull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_DOWN, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x1cc57e51c01eda23ull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x26baf9b507469426ull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x51256ff6005e0ebeull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_DOWN, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x7b347c437067576dull, 0, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_UP, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x8ba70604b6690c1bull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_B, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0xe66053c43480e024ull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_A, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0xa948bff318369447ull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_Y, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0x2e2ba2d253a3105aull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_X, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0x07139e1b2e1ad441ull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_A, 0}, 0, 0.500f, 0.500f, 0.450f, 0.841f},  // 128x140
    {0xcb31773ea91262c6ull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_B, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0x8d5719a7333f4d09ull, 1, GB_WHITE, {0, GA_CIRCLE, BIND_A, 0}, 0, 0.500f, 0.500f, 0.484f, 0.742f},  // 128x128
    {0x9d79625301e8ccfaull, 1, GB_WHITE, {0, GA_CIRCLE, BIND_B, 0}, 0, 0.500f, 0.500f, 0.484f, 0.742f},  // 128x128
    {0xaa422671a94791e4ull, 1, GB_WHITE, {0, GA_CIRCLE, BIND_Y, 0}, 0, 0.500f, 0.500f, 0.484f, 0.742f},  // 128x128
    {0xec935c95d7004019ull, 1, GB_WHITE, {0, GA_CIRCLE, BIND_PLUS, 0}, 0, 0.500f, 0.500f, 0.484f, 0.742f},  // 128x128
    {0x08e8cc278d970849ull, 1, GB_WHITE, {0, GA_CIRCLE, BIND_X, 0}, 0, 0.500f, 0.500f, 0.484f, 0.742f},  // 128x128
    {0x732c07421b9601c1ull, 1, GB_WHITE, {0, GA_CIRCLE, BIND_MINUS, 0}, 0, 0.500f, 0.500f, 0.484f, 0.742f},  // 128x128
    {0x6d0bed2b66c4d325ull, 1, GB_GRAY, {0, GA_TRIGGER, BIND_ZL, 0}, 0, 0.500f, 0.500f, 0.500f, 0.750f},  // 128x128
    {0xc1c747ff1b3274fcull, 1, GB_WHITE, {0, GA_TRIGGER, BIND_ZR, 0}, 0, 0.500f, 0.500f, 0.461f, 0.750f},  // 128x128
    {0x30ddf6177fdd4a06ull, 1, GB_WHITE, {0, GA_TRIGGER, BIND_ZL, 0}, 0, 0.500f, 0.500f, 0.461f, 0.750f},  // 128x128
    {0xd66fc97e6fd9c77cull, 1, GB_WHITE, {0, GA_RECT, BIND_R, 0}, 0, 0.500f, 0.500f, 0.430f, 0.750f},  // 128x128
    {0xf04ed8449911609bull, 1, GB_WHITE, {0, GA_RECT, BIND_L, 0}, 0, 0.500f, 0.500f, 0.430f, 0.750f},  // 128x128
    {0xf7267b849a5da5a6ull, 1, GB_GRAY, {0, GA_RECT, BIND_R, 0}, PE_ARROW, 0.523f, 0.520f, 0.480f, 0.750f},  // 128x128
    {0x0a7412c9113e4542ull, 1, GB_GRAY, {0, GA_RECT, BIND_L, 0}, PE_ARROW, 0.484f, 0.520f, 0.480f, 0.750f},  // 128x128
    {0x4ebfd57b11ec3d4dull, 1, GB_GRAY, {0, GA_DOTS, BIND_RIGHT, 0}, GD_RIGHT, 0.504f, 0.500f, 0.406f, 0.750f},  // 128x128
    {0x508e6878467ba66dull, 1, GB_GRAY, {0, GA_DOTS, BIND_DOWN, 0}, GD_DOWN, 0.500f, 0.500f, 0.500f, 0.750f},  // 128x128
    {0x7d4468852658cfe4ull, 1, GB_GRAY, {0, GA_DOTS, BIND_UP, 0}, GD_UP, 0.500f, 0.500f, 0.500f, 0.750f},  // 128x128
    {0xd5912d1208ac462bull, 1, GB_GRAY, {0, GA_DOTS, BIND_LEFT, 0}, GD_LEFT, 0.492f, 0.500f, 0.406f, 0.750f},  // 129x128
    {0x3f35bfb78370240bull, 1, GB_WHITE, {0, GA_DOTS, BIND_UP, 0}, PE_WHOLE, 0.500f, 0.500f, 0.500f, 0.750f},  // 128x128
    {0x2e4b1f24a9c26470ull, 1, GB_WHITE, {0, GA_STICK, BIND_RSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.480f, 0.750f},  // 128x128
    {0x6d630a3a9a61a118ull, 1, GB_WHITE, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.480f, 0.750f},  // 128x128
    {0xf8ea1373442a4f42ull, 1, GB_GRAY, {0, GA_STICK, BIND_RSTICK, 0}, PE_UPDOWN, 0.500f, 0.500f, 0.480f, 0.750f},  // 128x128
    {0x7f69a858b3200637ull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_Y, 0}, PE_GLOW, 0.348f, 0.500f, 0.460f, 1.000f},  // 528x137
    {0xd16fe8e94d259974ull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 128x128
    {0xe58a8f1a408cbc45ull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 128x128
    {0x04ba69fb5f03fc2eull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 128x128
    {0x33c40d9aca36f260ull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_DOWN, 0.500f, 0.500f, 0.420f, 0.750f},  // 128x128
    {0x34de7fc37b87b4ffull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_UP, 0.500f, 0.500f, 0.420f, 0.750f},  // 128x128
    {0x086286c854c6dd3dull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_UP, 0.500f, 0.500f, 0.420f, 0.750f},  // 128x128
    {0x6a2aa88e9bf971f4ull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_DOWN, 0.500f, 0.500f, 0.420f, 0.750f},  // 128x128
    {0x7b347c437067576dull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_UP, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x991da07ecf1e5e56ull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0xce7e7ad4461d697aull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_UP, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0xdef77256a683a1a1ull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0xeaa517f23712164dull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_DOWN, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x26baf9b507469426ull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_WHOLE, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x51256ff6005e0ebeull, 1, GB_GRAY, {0, GA_STICK, BIND_LSTICK, 0}, PE_TILT_DOWN, 0.500f, 0.500f, 0.420f, 0.750f},  // 224x224
    {0x63c4d25d760a6977ull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_PLUS, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
    {0x1cd007b3dcd6d44bull, 1, GB_GRAY, {0, GA_CIRCLE, BIND_MINUS, 0}, 0, 0.500f, 0.500f, 0.492f, 0.746f},  // 128x128
};
enum { N = sizeof k_prompts / sizeof *k_prompts };


// The pages that show the controls: one big picture for each language, their buttons drawn in it, always in the same places
// - but for the + or - after "Motion controls", which comes where the words end. What each does is said for play.
enum { PG_1, PG_2, PG_LEADER, PAGES };
typedef struct { GlyphIcon icon; float x, y, r; } Spot;
static const Spot k_spots[PAGES][12] = {
    [PG_1] = {{{0, GA_TRIGGER, BIND_ZL, 0}, 627, 223, 25}, {{0, GA_STICK, BIND_LSTICK, 1}, 627, 339, 27}, {{0, GA_STICK, BIND_LSTICK, 0}, 627, 715, 26},
              {{0, GA_TRIGGER, BIND_ZR, 0}, 1291, 223, 25}, {{0, GA_CIRCLE, BIND_X, 0}, 1291, 385, 26}, {{0, GA_CIRCLE, BIND_A, 0}, 1291, 495, 26},
              {{0, GA_CIRCLE, BIND_B, 0}, 1291, 606, 26}, {{0, GA_RECT, BIND_L, 0}, 1291, 716, 25}, {{0, GA_STICK, BIND_RSTICK, 0}, 1400, 715, 26},
              {{0, GA_STICK, BIND_RSTICK, 0}, 1291, 879, 26}, {{0, GA_CIRCLE, BIND_MINUS, 0}, 0, 815, 24}},
    [PG_2] = {{{0, GA_TRIGGER, BIND_ZL, 0}, 626, 223, 27}, {{0, GA_STICK, BIND_LSTICK, 1}, 628, 514, 30}, {{0, GA_STICK, BIND_LSTICK, 0}, 628, 616, 28},
              {{0, GA_TRIGGER, BIND_ZR, 0}, 1291, 223, 27}, {{0, GA_CIRCLE, BIND_X, 0}, 1291, 474, 28}, {{0, GA_CIRCLE, BIND_A, 0}, 1291, 577, 28},
              {{0, GA_CIRCLE, BIND_B, 0}, 1291, 680, 28}, {{0, GA_RECT, BIND_L, 0}, 1291, 829, 27}, {{0, GA_STICK, BIND_RSTICK, 0}, 1397, 829, 28},
              {{0, GA_STICK, BIND_RSTICK, 0}, 1291, 933, 28}, {{0, GA_CIRCLE, BIND_PLUS, 0}, 0, 750, 24}},
    [PG_LEADER] = {{{0, GA_CIRCLE, BIND_Y, 0}, 0, 369, 28}},  // (Pikmin 2 with both captains: a line of its own)
};
static const struct { uint64_t hash; int title, page; float x; } k_pages[] = {
    {0xa9db35d3b5122c1eull, 0, PG_1, 456},
    {0x2b2d0b01b2c29fe5ull, 0, PG_1, 272},
    {0x2caa7deb00d67616ull, 0, PG_1, 274},
    {0x69f9df41c598fe60ull, 0, PG_1, 274},
    {0x9292eed919b60ab9ull, 0, PG_1, 480},
    {0xa030d209ad209e54ull, 0, PG_1, 534},
    {0xb786033acf5a8e48ull, 0, PG_1, 534},
    {0xb8bfb9f3ead98781ull, 0, PG_1, 386},
    {0xba3bac38c572f794ull, 0, PG_1, 302},
    {0xda7884355a416b69ull, 0, PG_1, 634},
    {0x2349018eae66ff3aull, 0, PG_1, 386},
    {0x276f1527445d2c14ull, 0, PG_1, 302},
    {0x5d35bb10aaa92afeull, 0, PG_1, 518},
    {0x715b8d67f30c88d4ull, 0, PG_1, 634},
    {0xb4aad8837091efbdull, 1, PG_2, 272},
    {0xa5dea850fb26d8efull, 1, PG_2, 380},
    {0x3c16819aed41a2baull, 1, PG_2, 381},
    {0xbee2c7b9691630c8ull, 1, PG_2, 525},
    {0xca8e7a5ad3e766fdull, 1, PG_2, 614},
    {0x47cba4a886191094ull, 1, PG_2, 504},
    {0x68345c5f5d5c15a8ull, 1, PG_2, 525},
    {0x3cd83cbffd9edd38ull, 1, PG_2, 614},
    {0x5b138546bfddd116ull, 1, PG_2, 476},
    {0x306a21edae01eaacull, 1, PG_2, 476},
    {0xb5b3ff7b706dfea0ull, 1, PG_2, 302},
    {0xef6d22aa305598b1ull, 1, PG_2, 282},
    {0x313d846bdbc2cd45ull, 1, PG_2, 272},
    {0x821efb54f1eec1dbull, 1, PG_LEADER, 330},
    {0xda742b48749f961eull, 1, PG_LEADER, 330},
    {0x3fe90091c3c82326ull, 1, PG_LEADER, 330},
    {0x95238afab0258814ull, 1, PG_LEADER, 330},
    {0xa68f4444d22d8212ull, 1, PG_LEADER, 330},
    {0xc0d56a7cbc7ea511ull, 1, PG_LEADER, 330},
    {0xc81f042d866a2909ull, 1, PG_LEADER, 330},
    {0xdd7c228b9aae8ab4ull, 1, PG_LEADER, 330},
    {0x577feaf6d1fb9461ull, 1, PG_LEADER, 332},
    {0x8ecfe9b928ccce3cull, 1, PG_LEADER, 330},
    {0x7b90efc6a9f11865ull, 1, PG_LEADER, 330},
    {0xeb14e8a055c42332ull, 1, PG_LEADER, 330},
    {0x466dac23f34f6163ull, 1, PG_LEADER, 330},
};
enum { NPAGES = sizeof k_pages / sizeof *k_pages };

int prompt_find(uint64_t hash) {  // (a page: N on)
    int t = title_index();
    for (int i = 0; i < N; i++) if (k_prompts[i].hash == hash && k_prompts[i].title == t) return i;
    for (int i = 0; i < NPAGES; i++) if (k_pages[i].hash == hash && k_pages[i].title == t) return N + i;
    return -1;
}

static bool page_specs(int i, GaSpec s[12], bool on[12]) {
    bool any = false;
    for (int k = 0; k < 12; k++) {
        const Spot *p = &k_spots[k_pages[i].page][k];
        on[k] = p->r > 0 && glyph_icon_spec_play(&p->icon, &s[k]);
        if (!on[k]) memset(&s[k], 0, sizeof s[k]);
        any |= on[k];
    }
    return any;
}

bool prompt_spec(int i, GaSpec *s) {
    if (i >= N) {  // (a page: its buttons' symbols, told apart by a number made of them all)
        GaSpec all[12];
        bool on[12];
        if (!page_specs(i - N, all, on)) return false;
        uint64_t h = 0xcbf29ce484222325ull;
        for (size_t k = 0; k < sizeof all; k++) h = (h ^ ((const uint8_t *)all)[k]) * 0x100000001b3ull;
        memset(s, 0, sizeof *s);
        memcpy(s->keys, &h, sizeof h);
        return true;
    }
    const Prompt *p = &k_prompts[i];
    GlyphIcon ic = p->icon;
    ic.extra = p->extra == PE_WHOLE && ic.shape == GA_DOTS ? -1 : p->extra < PE_WHOLE ? (int8_t)p->extra : 0;
    if (!glyph_icon_spec(&ic, s)) return false;
    if (p->extra == PE_UPDOWN && s->sym == GS_KEYS4) s->sym = GS_KEYS2;
    return true;
}

// The game's own sharp picture for a hash (a PNG in data/texture_replace's archives), NULL: none
static SDL_Surface *game_picture(uint64_t hash) {
    char dir[512], path[800];
    snprintf(dir, sizeof dir, "%s/romfs/data/texture_replace", title_root(-1));
    DIR *d = opendir(dir);
    SDL_Surface *s = NULL;
    for (struct dirent *e; d && !s && (e = readdir(d));) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcmp(e->d_name + l - 4, ".hix")) continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *ix = fopen(path, "rb");
        if (!ix) continue;
        uint8_t head[8], r[17];
        uint32_t n = 0, off = 0, size = 0;
        if (fread(head, 1, 8, ix) == 8) memcpy(&n, head + 4, 4);
        for (; n && fread(r, 1, 17, ix) == 17; n--)
            if (!memcmp(r, &hash, 8)) { memcpy(&off, r + 9, 4), memcpy(&size, r + 13, 4); break; }
        fclose(ix);
        if (!size || size > 64u << 20) continue;
        memcpy(path + strlen(path) - 3, "har", 3);
        FILE *ar = fopen(path, "rb");
        uint8_t *b = malloc(size);
        if (ar && !fseek(ar, 12 + (long)off, SEEK_SET) && fread(b, 1, size, ar) == size) {
            SDL_Surface *p = SDL_LoadPNG_IO(SDL_IOFromConstMem(b, size), true);
            if (p) s = SDL_ConvertSurface(p, SDL_PIXELFORMAT_ABGR8888), SDL_DestroySurface(p);
        }
        if (ar) fclose(ar);
        free(b);
    }
    if (d) closedir(d);
    return s;
}

// Pictures drawn for a 4K screen: a page (the game's own picture, made for 1080p) twice its size with the buttons drawn
// sharp in it at that size; a button PROMPT_PX square.
#define PROMPT_PX 512
#define PAGE_PX 3840  // (a page's width at least)

static bool page_draw(int i, ModImage *m) {
    GaSpec s[12];
    bool on[12];
    page_specs(i, s, on);
    SDL_Surface *g = game_picture(k_pages[i].hash);
    if (!g) return false;
    int K = g->w < PAGE_PX ? (PAGE_PX + g->w - 1) / g->w : 1;  // (the page's coordinates below are the 1080p picture's)
    if (K > 1) {
        SDL_Surface *big = SDL_ScaleSurface(g, g->w * K, g->h * K, SDL_SCALEMODE_LINEAR);
        if (big && big->format != SDL_PIXELFORMAT_ABGR8888) {
            SDL_Surface *c = SDL_ConvertSurface(big, SDL_PIXELFORMAT_ABGR8888);
            SDL_DestroySurface(big);
            big = c;
        }
        if (big) SDL_DestroySurface(g), g = big;
        else K = 1;
    }
    for (int k = 0; k < 12; k++) {
        const Spot *p = &k_spots[k_pages[i].page][k];
        if (!on[k]) continue;
        float X = (p->x ? p->x : k_pages[i].x) * K, Y = p->y * K, R = p->r * K;
        int r = (int)(R * 1.36f), h = (int)R + K, w = 2 * r, x0 = (int)X - r, y0 = (int)Y - h;
        bool press = p->icon.shape == GA_STICK && p->icon.extra == 1;  // (an arrow above it, for the press)
        int from = (int)(X + R + 7 * K), up = (press ? 10 : 3) * K;  // (the bar goes on plain to the right of each: the old one's place is filled from there)
        for (int y = y0 - up; y < y0 + 2 * h + 4 * K; y++) {
            if (y < 0 || y >= g->h) continue;
            uint8_t *row = (uint8_t *)g->pixels + (size_t)y * g->pitch;
            for (int x = (int)(X - R - 4 * K); x <= (int)(X + R + 4 * K); x++)
                if (x >= 0 && x < g->w && from < g->w) memcpy(row + x * 4, row + from * 4, 4);
        }
        GaButton b = {GB_GRAY, 0.5f, 0.5f, 0.5f, 1, -1, 0};
        uint8_t *px = malloc((size_t)w * 2 * h * 4);
        glyph_art_button(px, w, 2 * h, &b, &s[k], glyph_font());
        for (int y = 0; y < 2 * h; y++)
            for (int x = 0; x < w; x++) {
                if (y0 + y < 0 || y0 + y >= g->h || x0 + x < 0 || x0 + x >= g->w) continue;
                const uint8_t *q = px + ((size_t)y * w + x) * 4;
                uint8_t *o = (uint8_t *)g->pixels + (size_t)(y0 + y) * g->pitch + (x0 + x) * 4;
                int a = q[3], rest = o[3] * (255 - a) / 255, sum = a + rest;
                for (int c = 0; c < 3 && sum; c++) o[c] = (uint8_t)((q[c] * a + o[c] * rest) / sum);
                o[3] = (uint8_t)sum;
            }
        free(px);
    }
    bool ok = texmods_set_rgba(m, (const uint8_t *)g->pixels, (uint32_t)g->w, (uint32_t)g->h, (uint64_t)g->pitch);
    if (ok) m->levels = 1;  // (a page fills the screen: as sharp as the game's own, which has no smaller levels either)
    SDL_DestroySurface(g);
    return ok;
}

bool prompt_draw(int i, const GaSpec *s, ModImage *m) {
    if (i >= N) return page_draw(i - N, m);
    const Prompt *p = &k_prompts[i];
    GaButton b = {p->style, p->cx, p->cy, p->r, p->sx, p->extra == PE_TILT_UP ? GD_UP : p->extra == PE_TILT_DOWN ? GD_DOWN : -1,
                  p->extra == PE_ARROW && s->sym == GS_TEXT ? (p->icon.input == BIND_L ? -1 : 1) : 0};
    int w = PROMPT_PX, h = PROMPT_PX;
    SDL_Surface *under = p->extra == PE_GLOW ? game_picture(p->hash) : NULL;
    if (under && under->h < PROMPT_PX) {  // (its rays: scaled up to the button's size)
        int k = (PROMPT_PX + under->h - 1) / under->h;
        SDL_Surface *big = SDL_ScaleSurface(under, under->w * k, under->h * k, SDL_SCALEMODE_LINEAR);
        if (big && big->format != SDL_PIXELFORMAT_ABGR8888) {
            SDL_Surface *c = SDL_ConvertSurface(big, SDL_PIXELFORMAT_ABGR8888);
            SDL_DestroySurface(big);
            big = c;
        }
        if (big) SDL_DestroySurface(under), under = big;
    }
    if (under) w = under->w, h = under->h;
    else if (p->extra == PE_GLOW) return false;
    uint8_t *px = malloc((size_t)w * h * 4);
    glyph_art_button(px, w, h, &b, s, glyph_font());
    if (under) {  // (its rays stay; where its own button was, the new one)
        float X = b.cx * w, Y = b.cy * h, R = b.r * h + 2;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const uint8_t *u = (const uint8_t *)under->pixels + (size_t)y * under->pitch + x * 4;
                uint8_t *o = px + ((size_t)y * w + x) * 4;
                if (o[3] < u[3] && hypotf(x - X, y - Y) > R) memcpy(o, u, 4);
            }
        SDL_DestroySurface(under);
    }
    bool ok = texmods_set_rgba(m, px, (uint32_t)w, (uint32_t)h, (uint64_t)w * 4);
    free(px);
    return ok;
}

// (debug) LARECOMP_PROMPTS_DUMP=<folder>: every one of the game's, as it'd be drawn now
void prompts_dump(void) {
    const char *dir = ENV("LARECOMP_PROMPTS_DUMP");
    for (int i = 0; dir && i < N + NPAGES; i++) {
        uint64_t hash = i < N ? k_prompts[i].hash : k_pages[i - N].hash;
        GaSpec s;
        ModImage m = {0};
        if ((i < N ? k_prompts[i].title : k_pages[i - N].title) != title_index() || !prompt_spec(i, &s) || !prompt_draw(i, &s, &m)) continue;
        char path[600];
        snprintf(path, sizeof path, "%s/%d_%03d_%016llx.png", dir, title_index() + 1, i, (unsigned long long)hash);
        SDL_Surface *o = SDL_CreateSurfaceFrom((int)m.w, (int)m.h, SDL_PIXELFORMAT_ABGR8888, m.data, (int)m.w * 4);
        if (o) SDL_SavePNG(o, path), SDL_DestroySurface(o);
        free(m.data);
    }
}
