// Players 2 to 4 (runtime/hle/pads.c): local co-op's controllers.
#pragma once
#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "online.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PADS_PLAYERS 4

// ---- the event loop's (it owns the controllers)
void pads_added(SDL_JoystickID id);       // a controller that isn't player 1's: opened, waiting for a button
void pads_removed(SDL_JoystickID id);
bool pads_owns(SDL_JoystickID id);        // it's player 2, 3 or 4's, or waiting
// a button pressed on a waiting controller: it's the next player's. Given back instead (not NULL), for player 1 to take,
// when player 1 has no controller or hasn't touched theirs (p1_free)
SDL_Gamepad *pads_pressed(SDL_JoystickID id, bool p1_free);
void pads_wait(SDL_Gamepad *pad);         // player 1's old controller: waits for a button like the others
void pads_pump(SDL_Gamepad *p1, bool no_rumble);  // each pass: the buttons and sticks, rumble, the setting
void pads_script_frame(uint64_t frame);   // (test) LARECOMP_INPUT2 / 3 / 4

// ---- the game's
bool pads_connected(int player);          // player 1..3 (0 is player 1: always)
int pads_count(void);                     // how many players have a controller, player 1 included
void pads_state(int player, uint8_t *npad_state);  // its NpadFullKeyState
void pads_online(const OnlinePad all[PADS_PLAYERS]);  // a session's step: everyone's buttons (online.c)
void pads_vibration(int player, int side, float low, float high);

// ---- the menus'
// The game waits for this many players' controllers (its sign-in screen): true while it does
bool pads_wanted(int *want, int *have);
// A controller that just joined or left (the last 3 s): its player (0: none), words for it
int pads_notice(char *text, size_t cap);

// ---- input.c's, for pads.c
void input_stick(int32_t *x, int32_t *y, float dz);  // a stick through its dead zone
void input_keyboard_state(uint64_t *buttons, int32_t st[4]);
uint64_t input_player1_buttons(void);  // held now: the keyboard, the controller, a test's script
bool input_parse_script(const char *spec, uint64_t frame, uint64_t *buttons, int32_t st[4]);  // false: CONNECT says not yet
bool input_leave_pads(void);

#ifdef __cplusplus
}
#endif
