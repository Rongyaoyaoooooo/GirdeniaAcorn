// Players 2 to 4: local co-op's controllers.
//
// Player 1 is runtime/hle/input.c's: the keyboard, the mouse and the first controller. Every other controller is opened
// here and waits; a button pressed on it makes it the next free player's, as a Switch controller connects. (So one lying
// by doesn't join by itself; and if player 1's hasn't been touched yet, the first one pressed is player 1's.) With
// "Keyboard plays as: Player 2" the keyboard is player 2 and the controllers after player 1's are 3 and 4.
//
// The buttons go through player 1's bindings. The game asks for a number of controllers with the console's sign-in
// screen (nn::hid::ShowControllerSupport, main 0x65a2e0 and 0x65a498), which holds it until it's answered: done at once
// when enough are there, else the port's own words over the picture say what's missing (runtime/ui/menu.mm coop_draw)
// until they are, or until B (canceled: the game goes back, or asks again in a course).
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../glyphs.h"
#include "../hle.h"
#include "../input_bind.h"
#include "../kernel.h"
#include "../settings.h"
#include "online.h"
#include "pads.h"

extern bool menu_input_captured(void);  // runtime/ui/menu.mm
extern bool game_in_play(void);         // runtime/hle/game.c

typedef struct {
    SDL_Gamepad *pad;  // (the event loop's)
    SDL_JoystickID id;
    uint32_t was;      // the controller's buttons at the last look, and which face buttons were pressed in a menu
    uint8_t menu[4];
    _Atomic bool on;
    _Atomic uint64_t buttons;
    _Atomic int32_t st[4];  // left x, y, right x, y
    int64_t sampling;       // (the game's thread)
    _Atomic float vib[2][2];  // [left, right side][low, high band]
    uint16_t sent[2];
    uint64_t sent_ns;
    // a test's: LARECOMP_INPUT2 / 3 / 4
    const char *script;
    _Atomic bool script_on;
    _Atomic uint64_t script_b;
    _Atomic int32_t script_st[4];
} Player;
static Player g_p[PADS_PLAYERS];  // (0 isn't used: player 1)

#define MAX_WAITING 12
static struct { SDL_Gamepad *pad; SDL_JoystickID id; } g_wait[MAX_WAITING];
static int g_nwait;

static _Atomic int g_notice_player, g_notice_left;
static _Atomic uint64_t g_notice_ns;
static char g_names[PADS_PLAYERS][64];  // (each player's controller; written on the event loop, only shown)

#ifdef __ANDROID__
static _Atomic bool lower_cancel;
void pads_lower_cancel(void);
#endif
static _Atomic int g_want;  // the controllers the game is held for (0: it isn't)

static bool keyboard_is(int player) { return player == 1 && g_settings.keyboard_player == 1; }

static void notice(int player, bool left) {
    g_notice_player = player, g_notice_left = left, g_notice_ns = SDL_GetTicksNS();
}
int pads_notice(char *text, size_t cap) {
    uint64_t t = g_notice_ns;
    if (!t || SDL_GetTicksNS() - t > 3000000000ull) return 0;
    int p = g_notice_player;
    snprintf(text, cap, "%s %s", g_names[p][0] ? g_names[p] : "Controller", g_notice_left ? "disconnected" : "connected");
    return p;
}

// ---- controllers coming and going (the event loop)
static int waiting_at(SDL_JoystickID id) {
    for (int i = 0; i < g_nwait; i++)
        if (g_wait[i].id == id) return i;
    return -1;
}
static int player_of(SDL_JoystickID id) {
    for (int p = 1; p < PADS_PLAYERS; p++)
        if (g_p[p].pad && g_p[p].id == id) return p;
    return 0;
}
bool pads_owns(SDL_JoystickID id) { return waiting_at(id) >= 0 || player_of(id) > 0; }

void pads_wait(SDL_Gamepad *pad) {
    if (!pad) return;
    if (g_nwait == MAX_WAITING) { SDL_CloseGamepad(pad); return; }
    g_wait[g_nwait].pad = pad, g_wait[g_nwait].id = SDL_GetGamepadID(pad), g_nwait++;
}

void pads_added(SDL_JoystickID id) {
    if (!g_settings.coop_controllers || input_leave_pads() || pads_owns(id)) return;
    SDL_Gamepad *pad = SDL_OpenGamepad(id);
    if (!pad) { LOG("[input] another controller: not opened (%s)\n", SDL_GetError()); return; }
    LOG("[input] another controller: %s (%04x:%04x, %s), the next player's once a button is pressed on it\n",
        SDL_GetGamepadName(pad), SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad),
        SDL_GetGamepadConnectionState(pad) == SDL_JOYSTICK_CONNECTION_WIRELESS ? "wireless" : "wired");
    pads_wait(pad);
}

static void player_clear(int p) {
    Player *q = &g_p[p];
    q->on = false, q->buttons = 0;
    for (int i = 0; i < 4; i++) q->st[i] = 0;
    for (int d = 0; d < 2; d++) q->vib[d][0] = q->vib[d][1] = 0;
    q->pad = NULL, q->id = 0, q->was = 0, q->sent[0] = q->sent[1] = 0;
    memset(q->menu, 0, sizeof q->menu);
}

void pads_removed(SDL_JoystickID id) {
    int i = waiting_at(id), p = player_of(id);
    if (i >= 0) {
        SDL_CloseGamepad(g_wait[i].pad);
        g_wait[i] = g_wait[--g_nwait];
    }
    if (p) {
        LOG("[input] player %d's controller is gone\n", p + 1);
        SDL_CloseGamepad(g_p[p].pad);
        player_clear(p);
        notice(p, true);
    }
}

SDL_Gamepad *pads_pressed(SDL_JoystickID id, bool p1_free) {
    int i = waiting_at(id);
    if (i < 0) return NULL;
    SDL_Gamepad *pad = g_wait[i].pad;
    int p = 1;
    while (p < PADS_PLAYERS && (g_p[p].pad || g_p[p].on || keyboard_is(p))) p++;
    if (!p1_free && (p == PADS_PLAYERS || online_playing())) return NULL;  // (four are playing, or online: it keeps waiting)
    g_wait[i] = g_wait[--g_nwait];
    if (p1_free) return pad;
    Player *q = &g_p[p];
    q->pad = pad, q->id = id;
    snprintf(g_names[p], sizeof g_names[p], "%s", SDL_GetGamepadName(pad) ? SDL_GetGamepadName(pad) : "Controller");
    SDL_SetGamepadPlayerIndex(pad, p);  // (its player lights)
    q->on = true;
    LOG("[input] player %d: %s (%04x:%04x)\n", p + 1, g_names[p], SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad));
    notice(p, false);
    return NULL;
}

// ---- buttons and sticks, through player 1's bindings (input.c recompute_pad, for another controller)
static void player_read(Player *q) {
    uint32_t host = 0;
    for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
        if (SDL_GetGamepadButton(q->pad, (SDL_GamepadButton)i)) host |= 1u << i;
    if (SDL_GetGamepadAxis(q->pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) host |= 1u << PADB_LTRIGGER;
    if (SDL_GetGamepadAxis(q->pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000) host |= 1u << PADB_RTRIGGER;
    uint32_t pressed = host & ~q->was, in_menu = 0;
    q->was = host;
    // (in the game's menus the face buttons go by this controller's own labels: A or Cross confirms)
    for (int f = 0; f < 4; f++) {
        if (pressed >> f & 1) q->menu[f] = g_settings.face_buttons == FACE_LABELS && !game_in_play();
        if ((host >> f & 1) && q->menu[f]) in_menu |= 1u << f;
    }
    uint64_t b = 0;
    for (int i = 0; i < BIND_PAD_COUNT; i++)
        if (g_bind_pad[i] >= 0 && g_bind_pad[i] < PADB_HOST_COUNT && ((host & ~in_menu) >> g_bind_pad[i] & 1)) b |= 1ull << i;
    for (int f = 0; f < 4; f++) {
        int slot = in_menu >> f & 1 ? bind_face_label(q->id, f) : -1;
        if (slot >= 0) b |= 1ull << slot;
    }
    int32_t x = SDL_GetGamepadAxis(q->pad, SDL_GAMEPAD_AXIS_LEFTX), y = -SDL_GetGamepadAxis(q->pad, SDL_GAMEPAD_AXIS_LEFTY);
    input_stick(&x, &y, g_settings.deadzone[0]);
    q->st[0] = x, q->st[1] = y;
    x = SDL_GetGamepadAxis(q->pad, SDL_GAMEPAD_AXIS_RIGHTX), y = -SDL_GetGamepadAxis(q->pad, SDL_GAMEPAD_AXIS_RIGHTY);
    input_stick(&x, &y, g_settings.deadzone[1]);
    q->st[2] = x, q->st[3] = y;
    q->buttons = b;
}

// The game's vibration on the two motors (HD rumble and the DualSense's haptics are player 1's: rumble.c)
static void player_rumble(Player *q, bool off) {
    uint64_t now = SDL_GetTicksNS();
    if (now - q->sent_ns < 15000000ull) return;
    uint16_t v[2];
    for (int d = 0; d < 2; d++) {
        float a = fmaxf(q->vib[d][0], q->vib[d][1]), s = off || !g_settings.rumble ? 0 : g_settings.rumble_strength;
        v[d] = a > 0 && s > 0 ? (uint16_t)(fminf(1, s * sqrtf(a)) * 65535.0f) : 0;
    }
    if (v[0] == q->sent[0] && v[1] == q->sent[1] && (!(v[0] | v[1]) || now - q->sent_ns < 100000000ull)) return;
    SDL_RumbleGamepad(q->pad, v[0], v[1], 200);
    q->sent[0] = v[0], q->sent[1] = v[1], q->sent_ns = now;
}
void pads_vibration(int player, int side, float low, float high) {
    if (player < 1 || player >= PADS_PLAYERS) return;
    g_p[player].vib[side & 1][0] = low, g_p[player].vib[side & 1][1] = high;
}

void pads_pump(SDL_Gamepad *p1, bool no_rumble) {
    static int was = -1;
    if (g_settings.coop_controllers != was) {  // the setting changed (or the first pass)
        was = g_settings.coop_controllers;
        if (!was) {  // every controller but player 1's is let go of
            while (g_nwait) SDL_CloseGamepad(g_wait[--g_nwait].pad);
            for (int p = 1; p < PADS_PLAYERS; p++)
                if (g_p[p].pad) { SDL_CloseGamepad(g_p[p].pad); player_clear(p); }
        } else if (!input_leave_pads()) {
            int n = 0;
            SDL_JoystickID *ids = SDL_GetGamepads(&n), mine = p1 ? SDL_GetGamepadID(p1) : 0;
            for (int i = 0; ids && i < n; i++)
                if (ids[i] != mine && p1) pads_added(ids[i]);
            SDL_free(ids);
        }
    }
    static bool kb;
    if (keyboard_is(1) != kb) {  // the keyboard became player 2, or gave the place back
        kb = !kb;
        if (kb && g_p[1].pad) pads_wait(g_p[1].pad);  // (that controller joins again as the next player)
        player_clear(1);
        g_p[1].on = kb;
        if (kb) snprintf(g_names[1], sizeof g_names[1], "Keyboard");
        LOG("[input] the keyboard plays as player %d\n", kb ? 2 : 1);
    }
    for (int p = 1; p < PADS_PLAYERS; p++)
        if (g_p[p].pad) player_read(&g_p[p]), player_rumble(&g_p[p], no_rumble);
}

// ---- tests: LARECOMP_INPUT2 / 3 / 4, as LARECOMP_INPUT is for player 1 ("frame:BUTTON:frames,..."). The player is
// there from the start, or with "frame:CONNECT:frames" only then.
void pads_script_frame(uint64_t frame) {
    static bool init;
    if (!init) {
        init = true;
        static const char *const names[PADS_PLAYERS] = {"", "LARECOMP_INPUT2", "LARECOMP_INPUT3", "LARECOMP_INPUT4"};
        for (int p = 1; p < PADS_PLAYERS; p++) g_p[p].script = getenv(names[p]);
    }
    for (int p = 1; p < PADS_PLAYERS; p++) {
        Player *q = &g_p[p];
        if (!q->script) continue;
        uint64_t b;
        int32_t st[4];
        bool on = input_parse_script(q->script, frame, &b, st);
        if (on != q->script_on) {
            snprintf(g_names[p], sizeof g_names[p], "Test controller");
            LOG("[input] test: player %d's controller %s\n", p + 1, on ? "connected" : "gone");
            notice(p, !on);
        }
        q->script_b = b;
        for (int i = 0; i < 4; i++) q->script_st[i] = st[i];
        q->script_on = on;
    }
}

// ---- what the game reads
static OnlinePad g_online[PADS_PLAYERS];  // (a session's buttons for this step: the game's thread only)
void pads_online(const OnlinePad all[PADS_PLAYERS]) { memcpy(g_online, all, sizeof g_online); }
bool pads_connected(int p) {
    if (online_playing()) return p >= 0 && p < online_rules()->players;  // (each on a computer of their own: always there)
    return p == 0 || (p > 0 && p < PADS_PLAYERS && (g_p[p].on || g_p[p].script_on));
}
int pads_count(void) {
    int n = 1;
    for (int p = 1; p < PADS_PLAYERS; p++) n += pads_connected(p);
    return n;
}

void pads_state(int p, uint8_t *s) {
    Player *q = &g_p[p];
    *(int64_t *)s = ++q->sampling;
    if (!pads_connected(p)) return;
    uint64_t b = q->script_b;
    int32_t st[4];
    for (int i = 0; i < 4; i++) st[i] = q->script_st[i];
    if (online_playing()) {
        b = g_online[p].buttons;
        for (int i = 0; i < 4; i++) st[i] = g_online[p].st[i];
    } else if (!menu_input_captured()) {
        if (keyboard_is(p)) {
            uint64_t kb;
            int32_t ks[4];
            input_keyboard_state(&kb, ks);
            b |= kb;
            for (int i = 0; i < 4; i++) st[i] += ks[i];
        } else {
            b |= q->buttons;
            for (int i = 0; i < 4; i++) st[i] += q->st[i];
        }
    }
    for (int i = 0; i < 4; i++) st[i] = st[i] > 32767 ? 32767 : st[i] < -32767 ? -32767 : st[i];
    // stick directions also appear as buttons (bits 16-23), as player 1's
    if (st[0] < -16000) b |= 1ull << 16;
    if (st[1] > 16000) b |= 1ull << 17;
    if (st[0] > 16000) b |= 1ull << 18;
    if (st[1] < -16000) b |= 1ull << 19;
    if (st[2] < -16000) b |= 1ull << 20;
    if (st[3] > 16000) b |= 1ull << 21;
    if (st[2] > 16000) b |= 1ull << 22;
    if (st[3] < -16000) b |= 1ull << 23;
    *(uint64_t *)(s + 8) = b;
    memcpy(s + 16, st, sizeof st);
    *(uint32_t *)(s + 32) = 1;  // IsConnected
}

// ---- the sign-in screen
bool pads_wanted(int *want, int *have) {
    *want = g_want, *have = pads_count();
    return *want && *have < *want;
}
RT_ON_RESET(pads_reset) { g_want = 0; }

// A thread of the game is held (for a controller here, for another player's buttons in online.c): called every 16 ms or
// so, the picture stays on screen. On the main menu another thread may go on presenting the game's frames: nothing to do.
// In a course that one is held itself, or sleeps until this one is done: then the last picture is shown again from here,
// as the name entry does (menu.mm menu_keyboard_run) - never while the other may be presenting (both drew at once: a crash).
void hold_picture(HoldPicture *h) {
    extern void backend_represent(void);
    extern KThread *_Atomic g_present_thread;  // runtime/hle/game.c
    KThread *shows = g_present_thread;
    uint64_t t = SDL_GetTicksNS();
    if (!shows) return;
    if (shows != kernel_current_thread()) {  // asleep in one and the same wait for 50 ms: it waits for this thread
        if (!atomic_load(&shows->asleep) || shows->waits != h->waits || !h->since) h->waits = shows->waits, h->since = t;
        if (!atomic_load(&shows->asleep) || t - h->since <= 50000000ull) return;
    }
    backend_represent();
}

// Holds the thread that asked until enough controllers are there; false: B pressed, by player 1 or anyone
#ifdef __ANDROID__
void pads_lower_cancel(void) { if(g_want)lower_cancel=true; }
#endif
static bool wait_for(int want) {
    HoldPicture hold = {0};
    uint64_t t0 = SDL_GetTicksNS();
    bool up = false, ok = true;
#ifdef __ANDROID__
    lower_cancel=false;
#endif
    g_want = want;
    while (pads_count() < want && !g_rt_unwind) {
        uint64_t t = SDL_GetTicksNS(), b = input_player1_buttons();
        for (int p = 1; p < PADS_PLAYERS; p++) b |= g_p[p].buttons | g_p[p].script_b;
#ifdef __ANDROID__
        if(atomic_exchange(&lower_cancel,false)){ok=false;break;}
#endif
        bool back = b >> BIND_B & 1;
        if (!back) up = true;  // (let go since the screen came)
        else if (up) { ok = false; break; }
        hold_picture(&hold);
        uint64_t dt = SDL_GetTicksNS() - t;
        if (dt < 16000000ull) SDL_DelayNS(16000000ull - dt);
    }
    g_want = 0;
    LOG("[input] waited %.1f s for %d controllers: %s\n", (SDL_GetTicksNS() - t0) / 1e9, want, ok ? "all there" : "canceled with B");
    return ok;
}

// nn::hid::ShowControllerSupport(ControllerSupportResultInfo *{int8 players, u32 selected id at 4}, const
// ControllerSupportArg &{int8 fewest, int8 most, ... +5 one player only}) -> nn::Result
HLE_FUNC("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", hid_controller_support) {
    uint8_t *out = (uint8_t *)(uintptr_t)c->x[0];
    const int8_t *arg = (const int8_t *)(uintptr_t)c->x[1];
    int want = arg[0] < 1 ? 1 : arg[0] > PADS_PLAYERS ? PADS_PLAYERS : arg[0], have = pads_count();
    LOG("[input] the game asks for %d controller%s: %d there\n", want, want == 1 ? "" : "s", have);
    if (have >= want || (!online_playing() && wait_for(want))) {  // (in a session: as many as are in it, no more)
        memset(out, 0, 8);
        out[0] = (uint8_t)(arg[5] ? 1 : want);
        c->x[0] = 0;
    } else c->x[0] = 202 | 3101u << 9;  // nn::hid::ResultControllerSupportCanceled
}
