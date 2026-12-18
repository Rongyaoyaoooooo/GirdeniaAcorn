// Online co-op (runtime/hle/online.c): a room of up to four, each with a copy of the game that runs in step with the
// others', only the buttons travelling between them.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ONLINE_PLAYERS 4
#define ONLINE_NAME 20

enum {
    ON_OFF,       // no room (message: why the last one ended, if it did by itself)
    ON_OPENING,   // the host's room is being made / the room with the code is being looked for, and joined
    ON_ROOM,      // in a room, waiting for its host to start
    ON_STARTING,  // the host's save and settings going to everyone
    ON_PLAYING,   // the game runs (or is about to)
    ON_ENDED,     // the session broke off in the game: the message shows a moment, then the start screen
};

typedef struct {
    int phase;
    bool host, relay_only;
    char code[8];
    char message[200];
    int players, me;
    struct { char name[ONLINE_NAME + 1]; int ping; char route[8]; bool gone; } p[ONLINE_PLAYERS];
    int delay;           // in play: the steps this player's buttons take to count
    int waiting_for;     // in play: the player the game waits for now (-1: none), and how long already
    int waited_ms;
    bool seeking;        // "Join any public room": looking through the lobby for one
} OnlineView;

// What has to be the same in every copy: the host's, sent as the session starts
typedef struct {
    uint32_t seed;       // the game's random numbers
    uint32_t pad;
    int64_t clock;       // the game's clock at the first step (seconds since 1970)
    uint8_t players, spin_midair, save_every_course, retry_on_death, skip_movies, inf_lives, stop_time, pad2;
    char language[16];
} OnlineRules;

typedef struct { uint32_t buttons; int16_t st[4]; } OnlinePad;  // Switch buttons (bits 0-15), left x, y, right x, y

// ---- the start screen's and the menus' (any thread)
bool online_available(void);             // built with the connection library
void online_host(void);
void online_join(const char *code);
void online_join_any(void);              // the lobby's public room with the most players and space left, joined as
                                         // with its code; none within 8 s: a message (the same in every online port)
void online_start(void);                 // the host: with at least one other player in the room
void online_leave(void);
void online_view(OnlineView *v);
bool online_go(void);                    // true once: everyone has the save; boot the game now
bool online_lost(void);                  // true once: it was about to boot, but the session broke off meanwhile
void online_test_room(void);             // (tests) LARECOMP_ONLINE: a room without the start screen

// ---- the game's
bool online_playing(void);               // a session's game is running (or booting)
const OnlineRules *online_rules(void);   // only while online_playing()
int online_me(void);                     // this copy's player, 0..3
const char *online_save_dir(void);       // a guest's copy of the host's save; NULL: the player's own (the host, no session)
void online_step(const OnlinePad *mine, OnlinePad all[ONLINE_PLAYERS]);  // once per step: hands in this player's buttons,
                                         // waits for everyone's for this step
void online_booted(bool up);             // a game is about to boot (true) / was torn down (false)
int64_t online_clock(void);              // the session's clock now

// a setting every copy must agree on: the session's, else the player's own
#define ONLINE_RULE(rule, own) (online_playing() ? online_rules()->rule : (own))

// ---- what online.c uses of the game's (steps.c, pads.c)
uint64_t steps_state(void);              // this step's state, in a number
typedef struct { uint32_t waits; uint64_t since; } HoldPicture;
void hold_picture(HoldPicture *h);       // a game thread is held: keeps the picture on screen (every ~16 ms)

#ifdef __cplusplus
}
#endif
