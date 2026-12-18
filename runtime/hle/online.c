// Online co-op: as local co-op, each player on their own computer.
//
// Every copy runs the whole game, and only the players' buttons travel. The game is the same everywhere as long as its
// steps get the same buttons, its random numbers start the same and its loading takes the same number of steps
// (runtime/hle/steps.c: measured with copies side by side). So:
//   - a room: the host's copy gets a code from the room service (the gminustwo ports' shared one: 3DWorldRecomp's
//     service/relay), the others join with it; the service only introduces the copies, then each has a WebRTC connection
//     to the host's (runtime/hle/netrelay.cpp) - through Cloudflare's relay ("Private relay", the default: no player
//     sees another's address) or directly when it can ("Direct first");
//   - the start: the host's save and the settings that change how the game plays go to everyone; the guests play on a
//     copy of it (online_save_dir), so their own save is never touched; everyone boots from step 0;
//   - each step (one read of player 1's controller: input.c fill_state -> online_step) hands in this player's buttons
//     for a step a little ahead - the delay - and waits until it has everyone's for the step now. A guest's buttons go
//     to the host, who passes them on. Packets may be lost: each repeats all the buttons not yet known to have arrived;
//   - the delay is each player's own: how late their buttons reach the others, as the others report, moves it. A copy
//     ahead of the others (its buttons always early there, theirs just in time here) draws its frames a little slower;
//   - every copy's state (the random numbers, the course timer, the camera) is summed up each step and compared each 60:
//     a difference ends the session - it can't be mended, the port has no save states.
// A guest who's gone holds nothing from then on (the host makes up their buttons); without the host the session ends.
//
// Never logged: addresses, connection descriptions, tokens, relay credentials, whole room codes (2 characters).
#include <SDL3/SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <sys/select.h>
#endif

#include "../hle.h"
#include "../kernel.h"
#include "../rt.h"
#include "../settings.h"
#include "netrelay.h"
#include "online.h"

#define SERVICE "wss://relay.gminustwo.workers.dev"
#define SERVICE_PROTO "1"           // the room service's protocol
#define GAME_ID "0100ea80032ea000"
#define PROTO 1                     // the copies' own: both must have it
#define MAGIC 0x43584c52u           // "RLXC"
enum { DELAY_MIN = 1, DELAY_MAX = 15, RING = 512, HASH_EVERY = 60 };
#define NONE 0xFFFFFFFFu

extern const char *rt_version(void);            // runtime/ui/launcher.mm
extern const char *fs_save_dir(void);           // runtime/services/fs.c: the player's own save folder
const char *json_str(const char *at, const char *key, char *out, size_t n);  // runtime/update.c

// the reliable channel's messages (first byte), and the quick one's
enum { M_HELLO = 1, M_WELCOME, M_REFUSE, M_ROOM, M_START, M_SAVE, M_READY, M_GO, M_HASH, M_GONE, M_END };
enum { Q_INPUT = 64, Q_PING, Q_PONG };

typedef struct {
    int pc, seat;                   // (seat: the room service's number for a joining player)
    bool ch[2], up, hello, ready, gone;
    char name[ONLINE_NAME + 1];
    uint64_t started, last_rx, last_tx, last_ping;
    int rtt, jitter;                // ms (rtt -1: not measured yet)
    uint32_t acked[ONLINE_PLAYERS]; // the steps it has of each player's buttons
    int margin[ONLINE_PLAYERS];     // how many steps early each player's buttons were there (its last word)
    bool margin_known;
    uint32_t hash_step[8];
    uint64_t hash[8];
    int hashes;
    struct { uint8_t desc_out, desc_in, cand_out, cand_in, cand_not, state; } setup;  // (how far connecting got, for the log)
} Peer;

typedef struct { uint32_t step[RING]; OnlinePad pad[RING]; uint32_t upto; } Track;  // (upto: all steps to it known)

static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static _Atomic bool g_playing;      // (read all over the game's code)
extern _Atomic int64_t g_pace_nudge_ns;  // runtime/hle/game.c: how much later the next frame comes
static struct {
    int phase;
    bool host, go, launched;
    char message[200];
    uint64_t said;                  // when the message came
    int tries;                      // a guest: how often connecting was started over
    char code[8];
    int me, players;
    char name[ONLINE_PLAYERS][ONLINE_NAME + 1];
    bool gone[ONLINE_PLAYERS];
    int ping[ONLINE_PLAYERS];       // (a guest: the others' as the host told)
    Peer peer[ONLINE_PLAYERS];      // the host: guests by number (1..3); a guest: [0] the host
    OnlineRules rules;
    uint8_t *save;                  // the host's save, packed (pack_save)
    uint32_t save_size, save_got;
    uint64_t save_sum;
    char save_dir[200];
    uint64_t started, ended;
    // play
    uint32_t step;                  // the step being played
    bool running;                   // the first step came
    Track t[ONLINE_PLAYERS];
    int delay, delay_fixed, early_min, seen, late;
    uint64_t hold, lower_at, own_slow, last_done;
    uint64_t window_at, window_wait;       // (delay_tick's 3 s: since when, and how much of them was waiting for others)
    uint64_t slow_at, slow_said, slow_for[ONLINE_PLAYERS];  // whom the waits were for lately (slow_tick)
    int waiting;
    uint64_t wait_since, waited_ns, wait_worst, stat_at;
    uint32_t stat_step, waits;
    uint64_t sum;                   // the states so far, summed up
    uint32_t hash_step[8];
    uint64_t hash[8];
    int hashes;
} O = {.waiting = -1};

// the room service's socket
static struct {
    int ws;
    bool open, created, joined, failed, have_room;
    char why[48], token[80];
    NrIce ice[6];
    int nice;
    bool relay;
    uint64_t opened, lost_at, retry_at, sent;
    bool dirty;
    bool lobby;                     // "Join any public room": the lobby's open, its list asked for again and again
    uint64_t lobby_until, lobby_asked;
} S;

static uint64_t now_ms(void) { return plat_now_ns() / 1000000ull; }
static bool relay_only(void) {
    const char *e = getenv("LARECOMP_ONLINE_MODE");
    return e ? strcmp(e, "direct") != 0 : g_settings.online_mode == 0;
}
static const char *code2(const char *code) {
    static __thread char b[8];
    snprintf(b, sizeof b, "%.2s..", code[0] ? code : "--");
    return b;
}
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(O.message, sizeof O.message, fmt, ap);
    va_end(ap);
    O.said = now_ms();
}
// a player's name: printable ASCII, no more than ONLINE_NAME
static void clean_name(char out[ONLINE_NAME + 1], const char *s, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n && s[i] && k < ONLINE_NAME; i++)
        if ((unsigned char)s[i] >= 0x20 && (unsigned char)s[i] < 0x7f) out[k++] = s[i];
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
    if (!k) strcpy(out, "Player");
}
static uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 0x9E3779B97F4A7C15ull;
    return h ^ h >> 29;
}

// ---------------------------------------------------------------- the save, as one block: files {path length (2), path,
// size (4), bytes}. Received paths are only ever made inside the session's own folder.
enum { SAVE_MAX = 4 << 20, SAVE_FILES = 64 };
static bool path_ok(const char *p) {
    if (!*p || strlen(p) > 120) return false;
    for (const char *s = p; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_' || *s == '-' || *s == '.' || *s == '/')) return false;
    return p[0] != '/' && p[0] != '.' && !strstr(p, "..") && !strstr(p, "//") && !strstr(p, "/.");
}
static void pack_dir(const char *root, const char *sub, uint8_t **buf, uint32_t *size, int *files) {
    char dir[700];
    snprintf(dir, sizeof dir, "%s%s%s", root, *sub ? "/" : "", sub);
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        char rel[400], full[1200];
        snprintf(rel, sizeof rel, "%s%s%s", sub, *sub ? "/" : "", e->d_name);
        snprintf(full, sizeof full, "%s/%s", root, rel);
        struct stat st;
        if (stat(full, &st)) continue;
        if (S_ISDIR(st.st_mode)) { pack_dir(root, rel, buf, size, files); continue; }
        if (!path_ok(rel) || st.st_size > SAVE_MAX || *size + 6 + strlen(rel) + (uint64_t)st.st_size > SAVE_MAX || *files >= SAVE_FILES) {
            LOG("[online] save file left out: %s\n", rel);
            continue;
        }
        FILE *f = fopen(full, "rb");
        if (!f) continue;
        uint16_t pn = (uint16_t)strlen(rel);
        uint32_t n = (uint32_t)st.st_size;
        uint8_t *b = realloc(*buf, *size + 6u + pn + n);
        if (b) {
            *buf = b, b += *size;
            memcpy(b, &pn, 2), memcpy(b + 2, rel, pn), memcpy(b + 2 + pn, &n, 4);
            if (fread(b + 6 + pn, 1, n, f) == n) *size += 6u + pn + n, (*files)++;
        }
        fclose(f);
    }
    if (d) closedir(d);
}
static uint64_t sum_of(const uint8_t *d, uint32_t n) {
    uint64_t h = 1469598103934665603ull ^ n;
    for (uint32_t i = 0; i < n; i++) h = (h ^ d[i]) * 1099511628211ull;
    return h;
}
static void remove_tree(const char *dir) {
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[900];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (!stat(p, &st) && S_ISDIR(st.st_mode)) remove_tree(p), rmdir(p);
        else remove(p);
    }
    if (d) closedir(d);
}
static void make_dirs(const char *path) {  // (the folders of a file's path)
    char p[900];
    snprintf(p, sizeof p, "%s", path);
    for (char *q = p + 1; *q; q++)
        if (*q == '/') { *q = 0; mkdir(p, 0755); *q = '/'; }
}
static bool unpack(const char *dir, const uint8_t *d, uint32_t n) {
    uint32_t at = 0;
    int files = 0;
    while (at < n) {
        uint16_t pn;
        uint32_t size;
        char rel[128], full[900];
        if (n - at < 6 || (memcpy(&pn, d + at, 2), pn > 120) || n - at < 6u + pn) return false;
        memcpy(rel, d + at + 2, pn), rel[pn] = 0;
        memcpy(&size, d + at + 2 + pn, 4);
        at += 6u + pn;
        if (size > n - at || !path_ok(rel) || ++files > SAVE_FILES) return false;
        snprintf(full, sizeof full, "%s/%s", dir, rel);
        make_dirs(full);
        FILE *f = fopen(full, "wb");
        bool ok = f && fwrite(d + at, 1, size, f) == size;
        if (f) ok &= fclose(f) == 0;
        if (!ok) return false;
        at += size;
    }
    return true;
}
// The guest's copy of the host's save: its own folder, empty each time. The player's own is never used in a session.
static bool guest_save(void) {
    char dir[180];
    if (getenv("LARECOMP_SAVE_DIR")) snprintf(dir, sizeof dir, "%.150s-online", getenv("LARECOMP_SAVE_DIR"));
    else snprintf(dir, sizeof dir, "user/online/save");
    char in[200];
    snprintf(in, sizeof in, "%s/x", dir);
    remove_tree(dir);
    make_dirs(in);
    if (!unpack(dir, O.save, O.save_size)) return false;
    snprintf(O.save_dir, sizeof O.save_dir, "%s", dir);
    return true;
}
// The host plays on their own save; as it was before the session: kept once, in user/online/host-save-before
static void host_backup(void) {
    if (getenv("LARECOMP_SAVE_DIR") || !O.save_size) return;
    static const char dir[] = "user/online/host-save-before";
    remove_tree(dir);
    make_dirs("user/online/host-save-before/x");
    if (!unpack(dir, O.save, O.save_size)) LOG("[online] the save's backup couldn't be written\n");
}

// ---------------------------------------------------------------- messages
static bool send_to(Peer *p, int ch, const void *d, int n) {
    if (!p->pc || !p->ch[ch]) return false;
    p->last_tx = now_ms();
    return nr_pc_send(p->pc, ch, d, n);
}
static void send_all(int ch, const void *d, int n) {
    for (int i = 0; i < ONLINE_PLAYERS; i++)
        if (O.peer[i].hello && !O.peer[i].gone) send_to(&O.peer[i], ch, d, n);
}
// A connection let go: it closes half a second on, so that a last word (why the session ended) still gets out
static struct { int pc; uint64_t at; } g_linger[16];
static void linger(int pc) {
    int i = 0;
    while (i < 15 && g_linger[i].pc) i++;
    if (g_linger[i].pc) nr_pc_close(g_linger[i].pc);
    g_linger[i].pc = pc, g_linger[i].at = now_ms() + 500;
}
static bool linger_tick(void) {  // (true: some are still open)
    bool any = false;
    for (int i = 0; i < 16; i++) {
        if (!g_linger[i].pc) continue;
        if (now_ms() >= g_linger[i].at) nr_pc_close(g_linger[i].pc), g_linger[i].pc = 0;
        else any = true;
    }
    return any;
}
static void setup_log(const Peer *p, const char *what) {
    static const char *const st[] = {"new", "connecting", "connected", "disconnected", "failed", "closed"};
    LOG("[online] %s after %d ms: descriptions %d out, %d in; addresses to try %d out, %d in (%d not relayed, left out); state %s, channels %d\n",
        what, (int)(now_ms() - p->started), p->setup.desc_out, p->setup.desc_in, p->setup.cand_out, p->setup.cand_in,
        p->setup.cand_not, st[p->setup.state < 6 ? p->setup.state : 0], p->ch[0] + p->ch[1]);
}
static void peer_drop(Peer *p) {
    if (p->pc) linger(p->pc);
    memset(p, 0, sizeof *p);
    p->rtt = -1;
}
static void svc_close(void);
static void leave_(const char *why) {  // (g_m held) the room or session over, here
    for (int i = 0; i < ONLINE_PLAYERS; i++) peer_drop(&O.peer[i]);
    svc_close();
    free(O.save), O.save = NULL, O.save_size = O.save_got = 0;
    if (O.phase == ON_PLAYING) {  // in the game: the message over it for a moment, then the start screen
        O.phase = ON_ENDED, O.ended = now_ms();
    } else if (O.phase != ON_ENDED) O.phase = ON_OFF;
    O.go = false;
    if (why) say("%s", why), LOG("[online] over: %s\n", why);
    pthread_cond_broadcast(&g_cv);
}
static void end_all(const char *why) {  // the host: everyone's
    uint8_t b[210];
    b[0] = M_END;
    size_t n = strlen(why) < 200 ? strlen(why) : 200;
    memcpy(b + 1, why, n);
    send_all(0, b, (int)n + 1);
    leave_(why);
}

static int players_now(void) {  // in the room: the host and those who said hello
    int n = 1;
    for (int i = 1; i < ONLINE_PLAYERS; i++) n += O.peer[i].hello;
    return n;
}
// the host: who's in the room, to everyone. {count, then for each: name (ONLINE_NAME), ping (2)}; each gets their own place
static void send_room(void) {
    if (!O.host) return;
    uint8_t b[3 + ONLINE_PLAYERS * (ONLINE_NAME + 2)];
    int n = 0;
    O.players = 0;
    char names[ONLINE_PLAYERS][ONLINE_NAME + 1];
    int pings[ONLINE_PLAYERS], place[ONLINE_PLAYERS] = {0};
    for (int i = 0; i < ONLINE_PLAYERS; i++) {
        if (i && !O.peer[i].hello) continue;
        place[i] = O.players;
        snprintf(names[O.players], sizeof names[0], "%s", i ? O.peer[i].name : O.name[0]);
        pings[O.players++] = i ? O.peer[i].rtt : 0;
    }
    for (int i = 0; i < O.players; i++) memcpy(O.name[i], names[i], sizeof names[0]), O.ping[i] = pings[i];
    b[n++] = M_ROOM, b[n++] = (uint8_t)O.players, b[n++] = 0;
    for (int i = 0; i < O.players; i++) {
        memset(b + n, 0, ONLINE_NAME), memcpy(b + n, names[i], strlen(names[i])), n += ONLINE_NAME;
        int16_t pg = (int16_t)(pings[i] > 30000 ? 30000 : pings[i]);
        memcpy(b + n, &pg, 2), n += 2;
    }
    for (int i = 1; i < ONLINE_PLAYERS; i++)
        if (O.peer[i].hello) b[2] = (uint8_t)place[i], send_to(&O.peer[i], 0, b, n);
}

// the host's word on how the game plays, for everyone
static void make_rules(void) {
    extern const char *settings_language(void);
    OnlineRules *r = &O.rules;
    memset(r, 0, sizeof *r);
    const char *seed = getenv("LARECOMP_STEPS_SEED");  // (tests)
    r->seed = seed ? (uint32_t)atoll(seed) : (uint32_t)(plat_now_ns() ^ plat_now_ns() >> 17 ^ (uint64_t)time(NULL) * 2654435761u);
    r->clock = (int64_t)time(NULL);
    r->players = (uint8_t)O.players;
    r->spin_midair = g_settings.spin_midair, r->save_every_course = g_settings.save_every_course;
    r->retry_on_death = g_settings.retry_on_death, r->skip_movies = g_settings.skip_movies;
    r->inf_lives = g_settings.cheat_inf_lives, r->stop_time = g_settings.cheat_stop_time;
    snprintf(r->language, sizeof r->language, "%s", settings_language());
}

static void track_reset(void) {
    for (int i = 0; i < ONLINE_PLAYERS; i++) {
        O.t[i].upto = NONE;
        for (int k = 0; k < RING; k++) O.t[i].step[k] = NONE;
    }
}
static bool has(const Track *t, uint32_t s) { return t->step[s % RING] == s; }
static void put(Track *t, uint32_t s, const OnlinePad *p) {
    t->step[s % RING] = s, t->pad[s % RING] = *p;
    while (has(t, t->upto + 1)) t->upto++;
}

// A first delay from the pings in the room: half the way there and back (a guest's buttons reach another guest through
// the host: both halves), and some for the jitter. It moves by itself once the game runs.
static int first_delay(void) {
    if (g_settings.online_delay > 0) return g_settings.online_delay > DELAY_MAX ? DELAY_MAX : g_settings.online_delay;
    int a = 0, b = 0, j = 0;
    for (int i = 0; i < ONLINE_PLAYERS; i++) {
        const Peer *p = &O.peer[i];
        if (!p->hello || p->rtt < 0) continue;
        int h = (p->rtt + 1) / 2;
        if (h > a) b = a, a = h;
        else if (h > b) b = h;
        if (p->jitter > j) j = p->jitter;
    }
    if (!O.host)
        for (int i = 1; i < O.players; i++)
            if (i != O.me && O.ping[i] / 2 > b) b = O.ping[i] / 2;
    int d = (int)((a + b + j + 10) / 16.7 + 1);
    return d < DELAY_MIN + 1 ? DELAY_MIN + 1 : d > DELAY_MAX ? DELAY_MAX : d;
}
static void play_begin(void) {
    O.step = 0, O.running = false;
    track_reset();
    O.delay = first_delay(), O.delay_fixed = g_settings.online_delay;
    O.early_min = 1 << 20, O.seen = O.late = 0, O.hold = O.lower_at = O.own_slow = O.last_done = 0;
    O.slow_at = O.slow_said = 0, memset(O.slow_for, 0, sizeof O.slow_for);
    O.waiting = -1, O.waited_ns = O.wait_worst = 0, O.waits = 0, O.stat_at = 0, O.stat_step = 0;
    O.sum = 0x5265u, O.hashes = 0;
    for (int i = 0; i < ONLINE_PLAYERS; i++) {
        Peer *p = &O.peer[i];
        for (int k = 0; k < ONLINE_PLAYERS; k++) p->acked[k] = NONE, p->margin[k] = 0;
        p->margin_known = false, p->hashes = 0, p->last_rx = now_ms();
        O.gone[i] = false;
    }
    O.phase = ON_PLAYING, O.go = true, O.message[0] = 0;
    LOG("[online] the session starts: player %d of %d, first delay %d steps%s\n", O.me + 1, O.players, O.delay,
        O.delay_fixed ? " (fixed)" : "");
}

// the host: everyone has the save: go
static void check_ready(void) {
    if (!O.host || O.phase != ON_STARTING) return;
    for (int i = 1; i < ONLINE_PLAYERS; i++)
        if (O.peer[i].hello && !O.peer[i].ready) return;
    if (players_now() < 2) { O.phase = ON_ROOM; say("The other player left."); return; }
    uint8_t b = M_GO;
    send_all(0, &b, 1);
    play_begin();
    svc_close();  // (the copies are connected: the room's done)
}

static void start_(void) {
    if (!O.host || O.phase != ON_ROOM || players_now() < 2) return;
    // the players in a row: the room's empty places close up (their connection with them)
    for (int i = 1, k = 1; i < ONLINE_PLAYERS; i++)
        if (O.peer[i].hello) {
            if (k != i) O.peer[k] = O.peer[i], memset(&O.peer[i], 0, sizeof O.peer[i]), O.peer[i].rtt = -1;
            k++;
        } else if (O.peer[i].pc) peer_drop(&O.peer[i]);
    send_room();
    O.me = 0;
    free(O.save), O.save = NULL, O.save_size = 0;
    int files = 0;
    pack_dir(fs_save_dir(), "", &O.save, &O.save_size, &files);
    O.save_sum = sum_of(O.save, O.save_size);
    host_backup();
    make_rules();
    O.phase = ON_STARTING, O.started = now_ms();
    say("Sending the save...");
    LOG("[online] starting with %d players: the save is %d file%s, %u KB\n", O.players, files, files == 1 ? "" : "s", O.save_size / 1024);
    uint8_t b[2 + sizeof(OnlineRules) + 12];
    b[0] = M_START;
    memcpy(b + 2, &O.rules, sizeof O.rules);
    memcpy(b + 2 + sizeof O.rules, &O.save_size, 4), memcpy(b + 6 + sizeof O.rules, &O.save_sum, 8);
    for (int i = 1; i < O.players; i++) {
        Peer *p = &O.peer[i];
        p->ready = false;
        b[1] = (uint8_t)i;
        send_to(p, 0, b, sizeof b);
        for (uint32_t at = 0; at < O.save_size; at += 8192) {
            static uint8_t c[5 + 8192];
            uint32_t n = O.save_size - at < 8192 ? O.save_size - at : 8192;
            c[0] = M_SAVE, memcpy(c + 1, &at, 4), memcpy(c + 5, O.save + at, n);
            send_to(p, 0, c, (int)n + 5);
        }
    }
}

// a guest: all of the save came
static void save_done(void) {
    if (O.save_got < O.save_size) return;
    if (sum_of(O.save, O.save_size) != O.save_sum || !guest_save()) { leave_("The host's save couldn't be taken over."); return; }
    uint8_t b = M_READY;
    send_to(&O.peer[0], 0, &b, 1);
    say("Waiting for everyone...");
}

static void note_gone(int who) {  // a guest is gone from the running game
    if (who <= 0 || who >= O.players || O.gone[who]) return;
    O.gone[who] = true;
    say("%s left the game.", O.name[who]);
    LOG("[online] player %d left at step %u\n", who + 1, O.step);
    if (O.host) {
        uint8_t b[2] = {M_GONE, (uint8_t)who};
        send_all(0, b, 2);
    }
    pthread_cond_broadcast(&g_cv);
}

static void drift_check(Peer *p, int who) {
    for (int i = 0; i < 8 && O.host && O.phase == ON_PLAYING; i++)
        for (int k = 0; k < 8; k++) {
            if (i >= O.hashes || k >= p->hashes || O.hash_step[i] != p->hash_step[k]) continue;
            if (O.hash[i] == p->hash[k]) continue;
            LOG("[online] DRIFT: player %d's game isn't the host's any more, between step %u and %u\n", who + 1,
                O.hash_step[i] - HASH_EVERY, O.hash_step[i]);
            end_all("The players' games stopped matching, so the session ended. What the game saved is kept on the host.");
            return;
        }
}

// ---- the buttons: {Q_INPUT, sender, step (4), known steps of each player (4 x 4), how early each player's buttons were
// (4), blocks: {player, first step (4), count, records}}. A record: 0x80 the same as the one before, else 10 bytes:
// the sticks that aren't at rest as a mask, the buttons (2), those sticks (2 each)
static int put_record(uint8_t *b, const OnlinePad *p, const OnlinePad *prev) {
    if (prev && p->buttons == prev->buttons && !memcmp(p->st, prev->st, sizeof p->st)) { b[0] = 0x80; return 1; }
    int n = 3;
    uint16_t bt = (uint16_t)p->buttons;
    b[0] = 0;
    memcpy(b + 1, &bt, 2);
    for (int i = 0; i < 4; i++)
        if (p->st[i]) b[0] |= (uint8_t)(1 << i), memcpy(b + n, &p->st[i], 2), n += 2;
    return n;
}
static int get_record(const uint8_t *b, int left, OnlinePad *p, const OnlinePad *prev) {  // (0: malformed)
    if (left < 1) return 0;
    if (b[0] == 0x80) { if (!prev) return 0; *p = *prev; return 1; }
    if (b[0] > 15 || left < 3) return 0;
    uint16_t bt;
    int n = 3;
    memcpy(&bt, b + 1, 2);
    memset(p, 0, sizeof *p);
    p->buttons = bt;
    for (int i = 0; i < 4; i++)
        if (b[0] >> i & 1) {
            if (left < n + 2) return 0;
            memcpy(&p->st[i], b + n, 2), n += 2;
        }
    return n;
}
static int margin_here(int who) {  // how many steps ahead this copy has that player's buttons
    int64_t m = O.t[who].upto == NONE ? -1 : (int64_t)O.t[who].upto - (int64_t)O.step;
    return m > 100 ? 100 : m < -20 ? -20 : (int)m;
}
static void send_input(int to) {
    Peer *p = &O.peer[to];
    if (!p->hello || p->gone) return;
    uint8_t b[1150];
    int n = 0;
    b[n++] = Q_INPUT, b[n++] = (uint8_t)O.me;
    memcpy(b + n, &O.step, 4), n += 4;
    for (int i = 0; i < ONLINE_PLAYERS; i++) memcpy(b + n, &O.t[i].upto, 4), n += 4;
    for (int i = 0; i < ONLINE_PLAYERS; i++) {
        int m = i < O.players ? margin_here(i) : 100;
        for (int k = 1; O.host && k < O.players; k++)  // (the host's word for all: the latest of anyone's)
            if (k != to && k != i && i < O.players && O.peer[k].margin_known && !O.gone[k] && O.peer[k].margin[i] < m) m = O.peer[k].margin[i];
        b[n++] = (uint8_t)(int8_t)m;
    }
    for (int who = 0; who < O.players; who++) {
        if (O.host ? who == to : who != O.me) continue;
        const Track *t = &O.t[who];
        uint32_t first = p->acked[who] == NONE ? 0 : p->acked[who] + 1;
        if (t->upto == NONE || first > t->upto) continue;
        if (t->upto - first >= RING / 2) first = t->upto - RING / 2 + 1;  // (can't be: it would have stopped long ago)
        int at = n, count = 0;
        const OnlinePad *prev = NULL;
        b[n++] = (uint8_t)who, memcpy(b + n, &first, 4), n += 4, b[n++] = 0;
        for (uint32_t s = first; s <= t->upto && count < 120 && n < (int)sizeof b - 12; s++, count++) {
            n += put_record(b + n, &t->pad[s % RING], prev);
            prev = &t->pad[s % RING];
        }
        b[at + 5] = (uint8_t)count;
    }
    send_to(p, 1, b, n);
}
static void input_in(Peer *p, int from, const uint8_t *d, int n) {
    if (O.phase != ON_PLAYING || n < 26 || d[1] != from) return;
    const uint8_t *e = d + n;
    d += 6;
    for (int i = 0; i < ONLINE_PLAYERS; i++, d += 4) {
        uint32_t a;
        memcpy(&a, d, 4);
        if (a != NONE && (p->acked[i] == NONE || a > p->acked[i]) && (O.t[i].upto != NONE && a <= O.t[i].upto)) p->acked[i] = a;
    }
    for (int i = 0; i < ONLINE_PLAYERS; i++) p->margin[i] = (int8_t)*d++;
    p->margin_known = true;
    bool fresh = false;
    while (e - d >= 6) {
        int who = d[0], count = d[5];
        uint32_t first;
        memcpy(&first, d + 1, 4), d += 6;
        bool ok = who < O.players && who != O.me && (O.host ? who == from : true);  // (a guest speaks only for itself)
        OnlinePad pad, prev;
        for (int i = 0; i < count; i++) {
            int k = get_record(d, (int)(e - d), &pad, i ? &prev : NULL);
            if (!k) return;
            d += k, prev = pad;
            uint32_t s = first + (uint32_t)i;
            if (!ok || O.gone[who] || (O.t[who].upto != NONE && s <= O.t[who].upto) || has(&O.t[who], s)) continue;
            if (s >= O.step + RING / 2) continue;  // (too far ahead to keep)
            put(&O.t[who], s, &pad), fresh = true;
        }
    }
    if (!fresh) return;
    pthread_cond_broadcast(&g_cv);
    if (O.host)  // (passed on at once)
        for (int i = 1; i < O.players; i++)
            if (i != from) send_input(i);
}

// ---- what came on a connection
static void ctrl_in(Peer *p, int from, const uint8_t *d, int n) {
    if (O.host) {
        if (d[0] == M_HELLO && !p->hello) {
            uint32_t magic = 0;
            char ver[17] = "", why[160] = "";
            if (n >= 5 + 16 + ONLINE_NAME) memcpy(&magic, d + 1, 4), memcpy(ver, d + 6, 16);
            if (magic != MAGIC || n < 6 + 16 + ONLINE_NAME) snprintf(why, sizeof why, "The host has another version of Reluxe.");
            else if (d[5] != PROTO || strcmp(ver, rt_version()))
                snprintf(why, sizeof why, "The host has Reluxe %s and you have %.16s: both need the same version.", rt_version(), ver);
            else if (O.phase != ON_ROOM) snprintf(why, sizeof why, "The host's game has already started.");
            if (why[0]) {
                uint8_t b[170];
                b[0] = M_REFUSE, memcpy(b + 1, why, strlen(why));
                send_to(p, 0, b, (int)strlen(why) + 1);
                LOG("[online] a player was turned away: %s\n", why);
                p->seat = 0, p->started = now_ms() - 28500;  // (let go in a moment: tick)
                return;
            }
            clean_name(p->name, (const char *)d + 22, ONLINE_NAME);
            p->hello = true;
            uint8_t b = M_WELCOME;
            send_to(p, 0, &b, 1);
            LOG("[online] a player joined the room (%d now)\n", players_now());
            S.dirty = true;
            send_room();
        } else if (d[0] == M_READY && O.phase == ON_STARTING && p->hello) {
            p->ready = true;
            check_ready();
        } else if (d[0] == M_HASH && n == 13 && O.phase == ON_PLAYING) {
            int k = p->hashes < 8 ? p->hashes++ : 7;
            if (k == 7 && p->hash_step[7]) memmove(p->hash_step, p->hash_step + 1, 7 * 4), memmove(p->hash, p->hash + 1, 7 * 8);
            memcpy(&p->hash_step[k], d + 1, 4), memcpy(&p->hash[k], d + 5, 8);
            drift_check(p, from);
        }
        return;
    }
    switch (d[0]) {
    case M_WELCOME:
        if (O.phase == ON_OPENING) O.phase = ON_ROOM, O.message[0] = 0, LOG("[online] in the room\n");
        svc_close();
        break;
    case M_REFUSE: case M_END: {
        char why[200];
        int k = n - 1 < 199 ? n - 1 : 199;
        memcpy(why, d + 1, (size_t)k), why[k] = 0;
        for (char *c = why; *c; c++) if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7e) *c = ' ';
        leave_(why);
        break;
    }
    case M_ROOM:
        if (n < 3 || d[1] > ONLINE_PLAYERS || n != 3 + d[1] * (ONLINE_NAME + 2) || O.phase == ON_PLAYING) break;
        O.players = d[1], O.me = d[2] < O.players ? d[2] : 0;
        for (int i = 0; i < O.players; i++) {
            const uint8_t *q = d + 3 + i * (ONLINE_NAME + 2);
            int16_t pg;
            clean_name(O.name[i], (const char *)q, ONLINE_NAME);
            memcpy(&pg, q + ONLINE_NAME, 2), O.ping[i] = pg;
        }
        break;
    case M_START: {
        if (n != 14 + (int)sizeof(OnlineRules) || O.phase != ON_ROOM || d[1] < 1 || d[1] >= ONLINE_PLAYERS) break;
        memcpy(&O.rules, d + 2, sizeof O.rules);
        O.rules.language[sizeof O.rules.language - 1] = 0;
        uint32_t size;
        memcpy(&size, d + 2 + sizeof O.rules, 4), memcpy(&O.save_sum, d + 6 + sizeof O.rules, 8);
        if (size > SAVE_MAX || O.rules.players < 2 || O.rules.players > ONLINE_PLAYERS || d[1] >= O.rules.players) { leave_("The host's game couldn't be started here."); break; }
        O.me = d[1], O.players = O.rules.players;
        free(O.save), O.save = malloc(size + 1), O.save_size = size, O.save_got = 0;
        if (!O.save) { leave_("Out of memory."); break; }
        O.phase = ON_STARTING, O.started = now_ms();
        say("Receiving the host's save...");
        save_done();
        break;
    }
    case M_SAVE: {
        uint32_t at;
        if (O.phase != ON_STARTING || n < 6 || !O.save) break;
        memcpy(&at, d + 1, 4);
        uint32_t k = (uint32_t)n - 5;
        if (at != O.save_got || k > O.save_size - at) { leave_("The host's save came damaged."); break; }
        memcpy(O.save + at, d + 5, k), O.save_got += k;
        save_done();
        break;
    }
    case M_GO: if (O.phase == ON_STARTING) play_begin(); break;
    case M_GONE: if (n == 2 && O.phase == ON_PLAYING) note_gone(d[1]); break;
    }
}
static void quick_in(Peer *p, int from, const uint8_t *d, int n) {
    if (d[0] == Q_INPUT) input_in(p, from, d, n);
    else if (d[0] == Q_PING && n == 9) {
        uint8_t b[9];
        memcpy(b, d, 9), b[0] = Q_PONG;
        send_to(p, 1, b, 9);
    } else if (d[0] == Q_PONG && n == 9) {
        uint64_t t, us = plat_now_ns() / 1000;
        memcpy(&t, d + 1, 8);
        if (t > us || us - t > 10000000) return;
        int ms = (int)((us - t + 500) / 1000), dj = p->rtt < 0 ? 0 : abs(ms - p->rtt);
        p->jitter += ((dj << 2) - p->jitter) / 8;  // (about four times the usual wobble)
        p->rtt = p->rtt < 0 ? ms : (p->rtt * 7 + ms + 4) / 8;
    }
}

// (tests) LARECOMP_NET_DELAY=<ms>[:<jitter ms>[:<loss %>]]: quick packets arrive that much later here, some never
typedef struct Late { struct Late *next; uint64_t due; int pc, n; uint8_t d[]; } Late;
static Late *g_late;
static struct { bool read; int delay, jitter, loss; } g_sim;
static Peer *peer_of(int pc, int *who) {
    for (int i = 0; i < ONLINE_PLAYERS; i++)
        if (pc && O.peer[i].pc == pc) { *who = i; return &O.peer[i]; }
    return NULL;
}
static void packet_in(int pc, int ch, const uint8_t *d, int n) {
    int who = 0;
    Peer *p = peer_of(pc, &who);
    if (!p || n < 1) return;
    p->last_rx = now_ms();
    if (ch == 0) ctrl_in(p, who, d, n);
    else if (p->hello) quick_in(p, who, d, n);
}
static void sim_in(int pc, const uint8_t *d, int n) {
    if (!g_sim.read) {
        g_sim.read = true;
        const char *e = getenv("LARECOMP_NET_DELAY");
        if (e) sscanf(e, "%d:%d:%d", &g_sim.delay, &g_sim.jitter, &g_sim.loss);
    }
    if (!g_sim.delay && !g_sim.jitter && !g_sim.loss) { packet_in(pc, 1, d, n); return; }
    static uint32_t r = 12345;
    r = r * 1664525u + 1013904223u;
    if ((int)(r >> 8 & 0xffff) % 100 < g_sim.loss) return;
    Late *l = malloc(sizeof *l + (size_t)n);
    if (!l) return;
    l->due = now_ms() + (uint64_t)g_sim.delay + (g_sim.jitter ? (r >> 4 & 0xfff) % (unsigned)g_sim.jitter : 0);
    l->pc = pc, l->n = n, memcpy(l->d, d, (size_t)n);
    l->next = g_late, g_late = l;
}
static void sim_tick(void) {
    uint64_t t = now_ms();
    for (Late **q = &g_late; *q;) {
        Late *l = *q;
        if (l->due > t) { q = &l->next; continue; }
        *q = l->next;
        packet_in(l->pc, 1, l->d, l->n);
        free(l);
    }
}

// ---------------------------------------------------------------- the room service (its messages: 3DWorldRecomp's
// service/relay/src/room.js)
static long json_int(const char *j, const char *key, long def) {
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(j, pat);
    return p ? strtol(p + strlen(pat), NULL, 10) : def;
}
static bool json_true(const char *j, const char *key) {
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\":true", key);
    return strstr(j, pat) != NULL;
}
static void json_esc(char *out, size_t cap, const char *s) {
    size_t k = 0;
    for (; *s && k + 7 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') out[k++] = '\\', out[k++] = (char)c;
        else if (c == '\n') out[k++] = '\\', out[k++] = 'n';
        else if (c == '\r') out[k++] = '\\', out[k++] = 'r';
        else if (c < 0x20) k += (size_t)snprintf(out + k, cap - k, "\\u%04x", c);
        else out[k++] = (char)c;
    }
    out[k] = 0;
}
static void json_ice(const char *j) {  // ice: [{urls: [...], username, credential}, ...]
    S.nice = 0;
    const char *p = strstr(j, "\"ice\":[");
    if (!p) return;
    p += 7;
    while (*p && *p != ']' && S.nice < 6) {
        const char *o = strchr(p, '{'), *end = o ? strchr(o, '}') : NULL;
        if (!o || !end) break;
        char obj[2048];
        size_t n = (size_t)(end - o + 1) < sizeof obj - 1 ? (size_t)(end - o + 1) : sizeof obj - 1;
        memcpy(obj, o, n), obj[n] = 0;
        char user[256] = "", pass[256] = "";
        json_str(obj, "username", user, sizeof user);
        json_str(obj, "credential", pass, sizeof pass);
        const char *q = strstr(obj, "\"urls\":");
        q = q ? strchr(q, '[') : NULL;
        const char *stop = q ? strchr(q, ']') : NULL;
        while (q && stop && S.nice < 6) {
            const char *a = strchr(q, '"'), *b = a ? strchr(a + 1, '"') : NULL;
            if (!b || b > stop) break;
            NrIce *ice = &S.ice[S.nice];
            size_t un = (size_t)(b - a - 1) < sizeof ice->url - 1 ? (size_t)(b - a - 1) : sizeof ice->url - 1;
            memcpy(ice->url, a + 1, un), ice->url[un] = 0;
            snprintf(ice->user, sizeof ice->user, "%s", user), snprintf(ice->pass, sizeof ice->pass, "%s", pass);
            if (!strncmp(ice->url, "stun:", 5) || !strncmp(ice->url, "turn:", 5)) S.nice++;
            q = b + 1;
        }
        p = end + 1;
    }
}
static const char *svc_why(const char *w) {
    if (!strcmp(w, "update")) return "This version of Reluxe is too old for the room service: update it.";
    if (!strcmp(w, "no-room")) return "No open room has that code.";
    if (!strcmp(w, "full")) return "That room is full.";
    if (!strcmp(w, "closed")) return "That room's game has already started.";
    if (!strcmp(w, "game")) return "The room service doesn't take this game yet.";
    if (!strcmp(w, "busy") || !strcmp(w, "limit") || !strcmp(w, "rate") || !strcmp(w, "capacity")) return "The room service is busy: try again in a minute.";
    if (!strcmp(w, "host-closed") || !strcmp(w, "host-left")) return "The host closed the room.";
    if (!strcmp(w, "expired")) return "The room was open too long: make a new one.";
    return "The room service can't be reached. Check your internet connection.";
}
static void svc_send(const char *json) { if (S.ws && S.open) nr_ws_send(S.ws, json); }
static void svc_open(const char *path) {
    if (S.ws) nr_ws_close(S.ws);
    S.ws = 0, S.open = false;
    char url[400];
    const char *e = getenv("LARECOMP_ONLINE_SERVICE");  // (tests)
    snprintf(url, sizeof url, "%s%s", e && *e ? e : SERVICE, path);
    S.ws = nr_ws_open(url), S.opened = now_ms();
    if (!S.ws) S.failed = true, snprintf(S.why, sizeof S.why, "unreachable");
}
static void svc_close(void) {
    if (S.ws) {
        if (O.host && S.created) svc_send("{\"t\":\"close\"}");
        nr_ws_close(S.ws);
    }
    memset(&S, 0, sizeof S);
}
static void svc_signal(int seat, bool desc, const char *text) {  // ours, to the other copy: "<type or mid>\n<text>"
    const char *nl = strchr(text, '\n');
    if (!nl) return;
    size_t n = strlen(text) * 2 + 64;
    char *a = malloc(n), *b = malloc(n), *msg = malloc(2 * n + 160), head[64], to[24] = "";
    if (a && b && msg) {
        snprintf(head, sizeof head, "%.*s", (int)(nl - text), text);
        json_esc(a, n, head), json_esc(b, n, nl + 1);
        if (O.host) snprintf(to, sizeof to, "\"to\":%d,", seat);
        snprintf(msg, 2 * n + 160, desc ? "{\"t\":\"signal\",%s\"data\":{\"type\":\"%s\",\"sdp\":\"%s\"}}"
                                        : "{\"t\":\"signal\",%s\"data\":{\"mid\":\"%s\",\"cand\":\"%s\"}}", to, a, b);
        svc_send(msg);
    }
    free(a), free(b), free(msg);
}
static Peer *seat_peer(int seat, bool make) {  // the host: a joining player's place
    for (int i = 1; i < ONLINE_PLAYERS; i++) if (seat && O.peer[i].seat == seat) return &O.peer[i];
    for (int i = 1; make && i < ONLINE_PLAYERS; i++)
        if (!O.peer[i].seat && !O.peer[i].pc) {
            peer_drop(&O.peer[i]);
            O.peer[i].seat = seat, O.peer[i].started = O.peer[i].last_rx = now_ms();
            return &O.peer[i];
        }
    return NULL;
}
// With the private relay on, only the other copy's relayed candidates are taken, whatever its own setting. (The library's
// relay policy only keeps this side's other candidates to itself: it still tried the addresses the other side offered,
// from this computer's own - a player on Direct first got a direct connection, and with it this player's address.)
static bool cand_ok(const char *c) { return !relay_only() || strstr(c, " typ relay"); }
static void relayed_only(char *sdp) {
    if (!relay_only()) return;
    char *out = sdp;
    for (char *p = sdp; *p;) {
        char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) + 1 : strlen(p);
        char last = p[n];
        p[n] = 0;
        bool keep = strncmp(p, "a=candidate:", 12) || cand_ok(p);
        p[n] = last;
        if (keep) memmove(out, p, n), out += n;
        p += n;
    }
    *out = 0;
}
static void signal_in(int from, const char *j) {
    Peer *p = O.host ? seat_peer(from, true) : &O.peer[0];
    size_t n = strlen(j) + 1;
    char *v = malloc(n), type[16] = "", mid[32] = "";
    if (!p || !v) { free(v); return; }
    if (json_str(j, "cand", v, n)) {
        json_str(j, "mid", mid, sizeof mid);
        if (cand_ok(v)) p->setup.cand_in++;
        else p->setup.cand_not++;
        if (p->pc && cand_ok(v)) nr_pc_candidate(p->pc, mid, v);
        else if (!p->pc) LOG("[online] an address came before the connection it's for\n");
    } else if (json_str(j, "type", type, sizeof type) && json_str(j, "sdp", v, n)) {
        relayed_only(v);
        p->setup.desc_in++;
        if (!strcmp(type, "offer") && O.host && !p->pc) {
            if (relay_only() && !S.relay) LOG("[online] a player can't connect: no relay (%s)\n", S.why[0] ? S.why : "no credentials");
            else if ((p->pc = nr_pc_new(S.ice, S.nice, relay_only(), false))) p->started = now_ms(), nr_pc_remote(p->pc, "offer", v);
        } else if (!strcmp(type, "answer") && !O.host && p->pc) nr_pc_remote(p->pc, "answer", v);
    }
    free(v);
}
static void svc_message(const char *j) {
    char t[24];
    if (!json_str(j, "t", t, sizeof t)) return;
    if (!strcmp(t, "hello")) {
        char name[60], msg[200];
        json_str(j, "code", O.code, sizeof O.code);
        json_esc(name, sizeof name, O.name[0]);
        const char *pe = getenv("LARECOMP_ONLINE_PUBLIC");  // (tests)
        bool pub = pe ? atoi(pe) != 0 : g_settings.online_public != 0;
        snprintf(msg, sizeof msg, "{\"t\":\"create\",\"scene\":1,\"max\":%d,\"name\":\"%s\",\"public\":%s,\"info\":\"\"}", ONLINE_PLAYERS,
                 name, pub ? "true" : "false");
        svc_send(msg);
    } else if (!strcmp(t, "created") || !strcmp(t, "joined")) {
        json_ice(j);
        S.relay = json_true(j, "relay");
        if (!S.relay) json_str(j, "why", S.why, sizeof S.why);
        if (relay_only() && !S.relay) {
            LOG("[online] no relay: %s\n", S.why[0] ? S.why : "no credentials");
            leave_("The private relay isn't available right now. Try again later, or set Connection to Direct first.");
            return;
        }
        if (O.host) {
            json_str(j, "token", S.token, sizeof S.token);
            S.created = true;
            O.phase = ON_ROOM, O.players = 1, O.message[0] = 0;
            LOG("[online] room %s open in %d ms (%s)\n", code2(O.code), (int)(now_ms() - S.opened), relay_only() ? "private relay" : "direct first");
            const char *f = getenv("LARECOMP_ONLINE_CODE_FILE");  // (tests)
            FILE *cf = f ? fopen(f, "w") : NULL;
            if (cf) fprintf(cf, "%s\n", O.code), fclose(cf);
        } else {
            Peer *p = &O.peer[0];
            S.joined = true;
            peer_drop(p);
            p->pc = nr_pc_new(S.ice, S.nice, relay_only(), true), p->started = p->last_rx = now_ms();
            say("Connecting to the host...");
            if (!p->pc) leave_("The connection couldn't be made.");
        }
    } else if (!strcmp(t, "rooms") && S.lobby) {  // the lobby: {t: "rooms", rooms: [{code, name, players, max, info}]}
        char best[8] = "";
        long most = -1;
        int listed = 0;
        for (const char *p = strstr(j, "\"rooms\":["); p;) {
            const char *o = strchr(p + 1, '{'), *end = o ? strchr(o, '}') : NULL;
            if (!o || !end) break;
            size_t n = (size_t)(end - o + 1);
            char *obj = malloc(n + 1), code[8] = "";
            if (!obj) break;
            memcpy(obj, o, n), obj[n] = 0;
            long players = json_int(obj, "players", 0), max = json_int(obj, "max", ONLINE_PLAYERS);
            if (json_str(obj, "code", code, sizeof code) && strlen(code) == 6) {
                listed++;
                if (players < max && players > most) most = players, snprintf(best, sizeof best, "%s", code);  // (ties: the first)
            }
            free(obj);
            p = end;
        }
        if (best[0]) {
            char path[64];
            LOG("[online] public rooms: %d listed; joining the fullest with space (%ld players)\n", listed, most);
            S.lobby = false;
            snprintf(O.code, sizeof O.code, "%s", best);
            say("Looking for the room...");
            snprintf(path, sizeof path, "/v1/join/%s?proto=" SERVICE_PROTO, best);
            svc_open(path);
            if (S.failed) leave_(svc_why(S.why));
        }
    } else if (!strcmp(t, "resumed")) S.lost_at = 0, S.dirty = true;
    else if (!strcmp(t, "member")) seat_peer((int)json_int(j, "id", 0), true);
    else if (!strcmp(t, "left")) {
        Peer *p = seat_peer((int)json_int(j, "id", 0), false);
        if (p && !p->hello && !(p->ch[0] && p->ch[1])) peer_drop(p);
    } else if (!strcmp(t, "signal")) signal_in((int)json_int(j, "from", 0), j);
    else if (!strcmp(t, "room")) {
        if (!S.have_room && !O.host) S.have_room = true, svc_send("{\"t\":\"join\"}");
    } else if (!strcmp(t, "closed") || !strcmp(t, "error")) {
        char why[48] = "";
        json_str(j, "why", why, sizeof why);
        LOG("[online] the room service: %s\n", why);
        if (O.phase == ON_OPENING || (O.host && O.phase == ON_ROOM && players_now() < 2)) leave_(svc_why(why));
        else S.failed = true;
    }
}
static void svc_lost(void) {
    if (S.ws) nr_ws_close(S.ws);
    S.ws = 0, S.open = false;
    if (S.lobby) return;  // (opened again by tick until it finds a room or the time is up)
    if (O.host && S.created && O.phase == ON_ROOM) {  // (the room waits a minute for its host)
        if (!S.lost_at) S.lost_at = now_ms(), LOG("[online] the room service's connection dropped: reconnecting\n");
        S.retry_at = now_ms() + 3000;
    } else if (O.phase == ON_OPENING && !O.peer[0].ch[0]) leave_(svc_why(S.failed && S.why[0] ? S.why : "unreachable"));
}

// ---------------------------------------------------------------- connections
static void link_lost(Peer *p, int who, const char *how) {
    bool was = p->hello;
    if (p->pc) LOG("[online] connection to %s: %s\n", O.host ? "a player" : "the host", how);
    if (!O.host) {
        leave_(O.phase == ON_PLAYING || O.phase == ON_STARTING || O.phase == ON_ROOM ? "The connection to the host was lost."
               : "Couldn't connect to the host. If it keeps happening, both try the other Connection setting.");
        return;
    }
    if (O.phase == ON_PLAYING) {
        if (p->pc) nr_pc_close(p->pc);
        p->pc = 0, p->ch[0] = p->ch[1] = false, p->gone = true;
        note_gone(who);
        return;
    }
    peer_drop(p);
    S.dirty = true;
    if (was) send_room();
    if (was && O.phase == ON_STARTING) check_ready();
}
static void channel_open(Peer *p, int ch) {
    bool had = p->ch[0] && p->ch[1];
    p->ch[ch & 1] = true;
    if (had || !p->ch[0] || !p->ch[1]) return;
    char route[16];
    nr_pc_route(p->pc, route, sizeof route, NULL);
    LOG("[online] connected to %s in %d ms (%s)\n", O.host ? "a player" : "the host", (int)(now_ms() - p->started), route[0] ? route : "?");
    p->last_rx = now_ms();
    if (O.host) return;
    uint8_t b[22 + ONLINE_NAME] = {M_HELLO};
    uint32_t magic = MAGIC;
    memcpy(b + 1, &magic, 4), b[5] = PROTO;
    snprintf((char *)b + 6, 16, "%s", rt_version());
    memcpy(b + 22, O.name[O.me < ONLINE_PLAYERS ? O.me : 0], strlen(O.name[O.me]));
    p->hello = true;  // (the host takes pings from here on)
    send_to(p, 0, b, sizeof b);
}
static void events(void) {
    nr_wake_drain();
    NrEvent e;
    while (nr_next(&e)) {
        int who = 0;
        Peer *p = e.kind >= NR_PC_DESC ? peer_of(e.id, &who) : NULL;
        switch (e.kind) {
        case NR_WS_OPEN: if (e.id == S.ws) S.open = true; break;
        case NR_WS_TEXT: if (e.id == S.ws && e.text) svc_message(e.text); break;
        case NR_WS_CLOSED: if (e.id == S.ws) svc_lost(); break;
        case NR_PC_DESC: case NR_PC_CAND:
            if (!p || !e.text) break;
            if (e.kind == NR_PC_DESC) p->setup.desc_out++;
            else {
                // (test) LARECOMP_ONLINE_FAIL_FIRST=1: the relay gives this copy no address the first time
                static int fail = -1;
                if (fail < 0) fail = getenv("LARECOMP_ONLINE_FAIL_FIRST") ? e.id : 0;
                if (fail && e.id == fail) break;
                p->setup.cand_out++;
            }
            svc_signal(p->seat, e.kind == NR_PC_DESC, e.text);
            break;
        case NR_PC_STATE:
            if (p) p->setup.state = (uint8_t)e.value;
            if (p && e.value == 4) link_lost(p, who, p->up ? "failed" : "no path found");
            else if (p && e.value == 5 && p->up) link_lost(p, who, "closed");
            else if (p && e.value == 2) p->up = true;
            break;
        case NR_CH_OPEN: if (p) channel_open(p, e.value); break;
        case NR_CH_CLOSED: if (p && e.value == 0 && p->ch[0]) link_lost(p, who, "closed"); break;
        case NR_CH_MSG:
            if (e.data && e.len > 0) {
                if (e.value == 0) packet_in(e.id, 0, e.data, e.len);
                else sim_in(e.id, e.data, e.len);
            }
            break;
        }
        free(e.text), free(e.data);
    }
}

// The delay moves with what the others say (g_m held, once a step). early: how many steps this player's buttons were
// ahead where they're latest. Every 3 s: late more than now and then (one step in twenty) - a step more of delay; with
// steps to spare the whole time - one less, but not soon after it had to grow (longer each time it did). A computer that
// can't run the game at full speed is late whatever the delay: it stays near the first one then.
static void delay_tick(void) {
    int early = 1 << 20;
    for (int i = 0; i < O.players; i++)
        if (i != O.me && (O.host || i == 0) && O.peer[i].margin_known && !O.gone[i] && O.peer[i].margin[O.me] < early) early = O.peer[i].margin[O.me];
    if (early == 1 << 20) return;
    uint64_t t = now_ms();
    if (t < O.own_slow) {  // (late because this copy itself was busy - loading -, not because of the way there)
        O.seen = O.late = 0, O.early_min = 1 << 20;
        return;
    }
    if (!O.seen) O.window_at = plat_now_ns(), O.window_wait = 0;
    O.seen++, O.late += early < 1;
    if (early < O.early_min) O.early_min = early;
    if (O.seen >= 180 || (O.late >= 30 && O.seen >= 60)) {
        bool slow = (double)(plat_now_ns() - O.window_at - O.window_wait) > O.seen * 16.67e6 * 1.07;
        if (!O.delay_fixed && slow) {
            if (O.delay > first_delay()) O.delay--;
        } else if (!O.delay_fixed && O.late * 20 > O.seen && O.delay < DELAY_MAX) {
            O.delay++;
            O.hold = O.hold ? (O.hold * 2 > 60000 ? 60000 : O.hold * 2) : 10000;
            O.lower_at = t + O.hold;
        } else if (!O.delay_fixed && O.early_min >= 2 && t >= O.lower_at && O.delay > DELAY_MIN + 1) O.delay--;
        O.seen = O.late = 0, O.early_min = 1 << 20;
    }
    // ahead of the others (their buttons here only just in time, ours there early): this copy's frames come a little
    // later, until it's even (runtime/hle/game.c game_pace_present)
    int theirs = 1 << 20;
    for (int i = 0; i < O.players; i++)
        if (i != O.me && !O.gone[i] && margin_here(i) < theirs) theirs = margin_here(i);
    if (early - theirs >= 2 && O.step > 60) atomic_fetch_add(&g_pace_nudge_ns, 1000000);
}

// The game held up again and again for the same player: said, now and then (g_m held, once a step)
static void slow_tick(void) {
    uint64_t t = now_ms();
    if (!O.slow_at) O.slow_at = t;
    if (t - O.slow_at < 6000) return;
    for (int i = 0; i < O.players; i++)
        if (O.slow_for[i] > 900000000ull && O.slow_for[i] < 5000000000ull && !O.gone[i] && (!O.slow_said || t - O.slow_said > 40000)) {
            say("%s's computer or connection can't keep up: the game slows down for everyone.", O.name[i]);
            LOG("[online] slowed down by player %d: waited %.1f of the last %.1f s\n", i + 1, O.slow_for[i] / 1e9, (t - O.slow_at) / 1e3);
            O.slow_said = t;
        }
    memset(O.slow_for, 0, sizeof O.slow_for);
    O.slow_at = t;
}

static void tick(void) {
    uint64_t t = now_ms();
    if (S.created && S.open && S.dirty && t - S.sent > 1000) {  // the room's changes, to the service
        char msg[120];
        snprintf(msg, sizeof msg, "{\"t\":\"info\",\"players\":%d,\"open\":%s}", players_now(),
                 O.phase == ON_ROOM && players_now() < ONLINE_PLAYERS ? "true" : "false");
        svc_send(msg);
        S.dirty = false, S.sent = t;
    }
    if (S.lobby) {  // "Join any public room": the lobby's list every 2 s, 8 s in all
        if (t >= S.lobby_until) {
            LOG("[online] no public room with space found in 8 s\n");
            leave_("No public rooms right now: host one, or try again.");
        } else if (!S.ws && t - S.opened > 1500) svc_open("/v1/lobby?game=" GAME_ID "&proto=" SERVICE_PROTO);
        else if (S.ws && S.open && t - S.lobby_asked >= 2000) svc_send("{\"t\":\"list\"}"), S.lobby_asked = t;
    }
    if (S.lost_at && !S.ws && t >= S.retry_at) {
        char path[200];
        snprintf(path, sizeof path, "/v1/host/%s?token=%s&proto=" SERVICE_PROTO, O.code, S.token);
        if (t - S.lost_at > 55000) {
            S.lost_at = 0;
            if (players_now() < 2) leave_(svc_why("unreachable"));
        } else svc_open(path);
    }
    // A connection takes well under a second. Now and then the relay gives one side no address (1 in 24, measured
    // 2026-12-17: nothing was ever sent to try): the guest starts over - a new seat, new relay credentials, a new
    // connection on both sides
    Peer *h = &O.peer[0];
    if (!O.host && O.phase == ON_OPENING && h->pc && !(h->ch[0] && h->ch[1]) && t - h->started > 6000 && O.tries < 5) {
        char path[64];
        O.tries++;
        setup_log(h, "not connected");
        LOG("[online] trying again (%d)\n", O.tries);
        peer_drop(h);
        svc_close();
        snprintf(path, sizeof path, "/v1/join/%s?proto=" SERVICE_PROTO, O.code);
        svc_open(path);
        say("Connecting to the host... (trying again)");
    }
    if (O.phase == ON_OPENING && O.started && t - O.started > 45000) {
        LOG("[online] not connected: room service %s, room %s, seat %s\n", S.ws ? S.open ? "open" : "opening" : "closed",
            O.host ? S.created ? "made" : "not made" : S.have_room ? "found" : "not found", S.joined ? "given" : "none");
        if (O.peer[0].pc) setup_log(&O.peer[0], "the connection to the host didn't come up");
        leave_("Couldn't connect in time. Try again.");
    }
    if (O.phase == ON_STARTING && t - O.started > 60000) {
        if (O.host) end_all("A player took too long to get the save.");
        else leave_("The host didn't start the game.");
    }
    static uint64_t room_sent;
    if (O.host && O.phase == ON_ROOM && t - room_sent > 1000 && players_now() > 1) room_sent = t, send_room();
    for (int i = 0; i < ONLINE_PLAYERS; i++) {
        Peer *p = &O.peer[i];
        if (!p->pc && !p->seat) continue;
        if (!p->hello && t - p->started > 30000) {  // (turned away, or never came up)
            if (O.host && p->seat) setup_log(p, "a player didn't get connected");
            if (O.host) peer_drop(p);
            continue;
        }
        if (!p->hello || p->gone || !p->ch[1]) continue;
        if (t - p->last_ping > 250) {
            uint8_t b[9] = {Q_PING};
            uint64_t us = plat_now_ns() / 1000;
            memcpy(b + 1, &us, 8);
            p->last_ping = t;
            send_to(p, 1, b, 9);
        }
        if (t - p->last_rx > 8000) { link_lost(p, i, "silent for 8 s"); continue; }
        if (O.phase == ON_PLAYING && O.running && t - p->last_tx >= 20) send_input(i);  // (the game waits: again, if lost)
    }
    if (O.phase == ON_ENDED && t - O.ended > 6000) {
        O.phase = ON_OFF;
        if (g_playing) rt_request_reboot(RT_REBOOT_TITLE);
    }
}

static void *net_thread(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_m);
        while (O.phase == ON_OFF && !S.ws && !linger_tick()) pthread_cond_wait(&g_cv, &g_m);
        linger_tick();
        events();
        sim_tick();
        tick();
        int phase = O.phase;
        pthread_mutex_unlock(&g_m);
        fd_set r;
        FD_ZERO(&r);
        intptr_t s = nr_wake_socket();
#ifdef _WIN32
        FD_SET((SOCKET)s, &r);
#else
        FD_SET((int)s, &r);
#endif
        struct timeval tv = {0, phase == ON_PLAYING ? (g_sim.delay || g_sim.jitter ? 1000 : 4000) : 20000};
        select((int)s + 1, &r, NULL, NULL, &tv);
    }
    return NULL;
}
static void at_exit(void) {  // the program closes: the others are told, not left waiting
    pthread_mutex_lock(&g_m);
    bool in = O.phase != ON_OFF && O.phase != ON_ENDED;
    pthread_mutex_unlock(&g_m);
    if (!in) return;
    online_leave();
    SDL_Delay(250);
}
static void net_start(void) {  // (g_m held)
    static bool on;
    if (on) return;
    on = true;
    pthread_t th;
    pthread_create(&th, NULL, net_thread, NULL), pthread_detach(th);
    atexit(at_exit);
}

// ---------------------------------------------------------------- the menus'
bool online_available(void) { return nr_available(); }
static void begin(bool host) {
    leave_(NULL);
    O.phase = ON_OPENING, O.host = host, O.message[0] = 0, O.started = now_ms(), O.code[0] = 0;
    O.me = 0, O.players = 0, O.waiting = -1, O.tries = 0;
    memset(O.name, 0, sizeof O.name);
    for (int i = 0; i < ONLINE_PLAYERS; i++) O.ping[i] = -1, O.gone[i] = false;
    const char *e = getenv("LARECOMP_ONLINE_NAME");
    clean_name(O.name[0], e ? e : g_settings.online_name, ONLINE_NAME);
    net_start();
}
void online_host(void) {
    if (!nr_available()) return;
    pthread_mutex_lock(&g_m);
    begin(true);
    say("Making a room...");
    svc_open("/v1/host?game=" GAME_ID "&proto=" SERVICE_PROTO);
    if (S.failed) leave_(svc_why(S.why));
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_m);
}
void online_join(const char *code) {
    char c[8], path[64];
    int k = 0;
    for (; *code && k < 7; code++)
        if (isalnum((unsigned char)*code)) c[k++] = (char)toupper((unsigned char)*code);
    c[k] = 0;
    if (!nr_available()) return;
    pthread_mutex_lock(&g_m);
    begin(false);
    if (k != 6) leave_("A room code has six letters and digits.");
    else {
        snprintf(O.code, sizeof O.code, "%s", c);
        say("Looking for the room...");
        snprintf(path, sizeof path, "/v1/join/%s?proto=" SERVICE_PROTO, c);
        svc_open(path);
        if (S.failed) leave_(svc_why(S.why));
    }
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_m);
}
void online_join_any(void) {
    if (!nr_available()) return;
    pthread_mutex_lock(&g_m);
    begin(false);
    say("Looking for a public room...");
    LOG("[online] looking for a public room\n");
    S.lobby = true, S.lobby_until = now_ms() + 8000, S.lobby_asked = 0;
    svc_open("/v1/lobby?game=" GAME_ID "&proto=" SERVICE_PROTO);
    if (S.failed) S.lobby = false, leave_(svc_why(S.why));
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_m);
}
void online_start(void) {
    pthread_mutex_lock(&g_m);
    start_();
    pthread_mutex_unlock(&g_m);
}
void online_leave(void) {
    pthread_mutex_lock(&g_m);
    if (O.phase != ON_OFF) {
        if (O.host && O.phase != ON_ENDED) end_all("The host left, so the session ended.");
        else leave_(NULL);
    }
    O.phase = ON_OFF, O.message[0] = 0;
    pthread_mutex_unlock(&g_m);
}
bool online_go(void) {
    pthread_mutex_lock(&g_m);
    bool go = O.go;
    O.go = false, O.launched |= go;
    pthread_mutex_unlock(&g_m);
    return go;
}
bool online_lost(void) {
    pthread_mutex_lock(&g_m);
    bool lost = O.launched && O.phase != ON_PLAYING;
    if (lost) O.phase = ON_OFF;
    O.launched = false;
    pthread_mutex_unlock(&g_m);
    return lost;
}
void online_view(OnlineView *v) {
    memset(v, 0, sizeof *v);
    pthread_mutex_lock(&g_m);
    v->phase = O.phase, v->host = O.host, v->relay_only = relay_only();
    snprintf(v->code, sizeof v->code, "%s", O.code);
    if (O.phase != ON_PLAYING || now_ms() - O.said < 5000) snprintf(v->message, sizeof v->message, "%s", O.message);
    v->players = O.players, v->me = O.me, v->delay = O.delay;
    for (int i = 0; i < O.players; i++) {
        snprintf(v->p[i].name, sizeof v->p[i].name, "%s", O.name[i]);
        const Peer *p = &O.peer[i];
        v->p[i].ping = i == O.me ? 0 : O.host || i == 0 ? p->rtt : O.ping[i];
        v->p[i].gone = O.gone[i];
        if (p->pc) nr_pc_route(p->pc, v->p[i].route, sizeof v->p[i].route, NULL);
    }
    v->waiting_for = O.waiting;
    v->seeking = S.lobby;
    v->waited_ms = O.waiting >= 0 ? (int)(now_ms() - O.wait_since) : 0;
    pthread_mutex_unlock(&g_m);
}

// (tests) LARECOMP_ONLINE=host:<players> | join | any: a room without the start screen; the host starts once that many are in.
// LARECOMP_ONLINE_CODE_FILE: the host writes the code there, a guest reads it there
void online_test_room(void) {
    const char *e = getenv("LARECOMP_ONLINE"), *cf = getenv("LARECOMP_ONLINE_CODE_FILE");
    if (!e) return;
    int want = !strncmp(e, "host", 4) ? (strchr(e, ':') ? atoi(strchr(e, ':') + 1) : 2) : 0;
    if (want) online_host();
    else if (!strcmp(e, "any")) online_join_any();  // (LARECOMP_ONLINE=any: Join any public room)
    else {
        char code[16] = "";
        for (int i = 0; i < 600 && strlen(code) < 6; i++) {
            FILE *f = cf ? fopen(cf, "r") : NULL;
            if (f) { if (!fgets(code, sizeof code, f)) code[0] = 0; fclose(f); }
            if (strlen(code) < 6) SDL_Delay(100);
        }
        online_join(code);
    }
    uint64_t full = 0;
    bool only = getenv("LARECOMP_ONLINE_CONNECT") != NULL;  // (the connection alone: then out)
    for (int i = 0; i < 1800; i++) {
        OnlineView v;
        online_view(&v);
        if (online_go()) return;
        if (only && v.phase == ON_ROOM && v.players >= 2) { SDL_Delay(800); LOG("[online] test: connected\n"); exit(0); }
        if (v.phase == ON_OFF) { LOG("[online] test: no session: %s\n", v.message); exit(3); }
        if (want && v.phase == ON_ROOM && v.players >= want && !full) full = now_ms();
        if (full && now_ms() - full > 2500) online_start(), full = 0, want = 0;  // (some pings first)
        SDL_Delay(50);
    }
    LOG("[online] test: the session didn't start\n");
    exit(3);
}

// ---------------------------------------------------------------- the game's
bool online_playing(void) { return atomic_load_explicit(&g_playing, memory_order_relaxed); }
const OnlineRules *online_rules(void) { return &O.rules; }
int online_me(void) { return O.me; }
const char *online_save_dir(void) { return g_playing && !O.host ? O.save_dir : NULL; }
int64_t online_clock(void) { return O.rules.clock + O.step / 60; }
void online_booted(bool up) {
    if (up) {
        pthread_mutex_lock(&g_m);
        g_playing = O.phase == ON_PLAYING;
        pthread_mutex_unlock(&g_m);
        if (g_playing)
            LOG("[online] this game is the session's: %s; spin %d, save after courses %d, retry %d, infinite lives %d, timer stopped %d, %s\n",
                O.host ? "host" : "guest", O.rules.spin_midair, O.rules.save_every_course, O.rules.retry_on_death,
                O.rules.inf_lives, O.rules.stop_time, O.rules.language);
        return;
    }
    if (!g_playing) return;
    g_playing = false;
    char why[200];
    pthread_mutex_lock(&g_m);
    snprintf(why, sizeof why, "%s", O.phase == ON_PLAYING ? "" : O.message);  // (it broke off: the start screen says why)
    pthread_mutex_unlock(&g_m);
    online_leave();
    pthread_mutex_lock(&g_m);
    snprintf(O.message, sizeof O.message, "%s", why);
    pthread_mutex_unlock(&g_m);
}

static void stats(uint64_t t) {  // (g_m held) every 30 s: how the session goes
    if (!O.stat_at) { O.stat_at = t, O.stat_step = O.step; return; }
    if (t - O.stat_at < 30000) return;
    char line[160] = "";
    for (int i = 0; i < O.players; i++)
        if (i != O.me && (O.host || i == 0) && !O.gone[i])
            snprintf(line + strlen(line), sizeof line - strlen(line), ", player %d ping %d ms (wobble %d)", i + 1, O.peer[i].rtt, O.peer[i].jitter / 4);
    LOG("[online] the last 30 s: %.1f steps a second, delay %d, waited %u times (%.0f ms in all, %.0f ms at most)%s\n",
        (O.step - O.stat_step) * 1000.0 / (double)(t - O.stat_at), O.delay, O.waits, O.waited_ns / 1e6, O.wait_worst / 1e6, line);
    O.stat_at = t, O.stat_step = O.step, O.waits = 0, O.waited_ns = O.wait_worst = 0;
}

void online_step(const OnlinePad *mine, OnlinePad all[ONLINE_PLAYERS]) {
    memset(all, 0, ONLINE_PLAYERS * sizeof *all);
    uint64_t state = steps_state();
    HoldPicture hold = {0};
    pthread_mutex_lock(&g_m);
    if (O.phase == ON_PLAYING) {
        if (O.running) O.step++;
        O.running = true;
        if (O.last_done && now_ms() - O.last_done > 40) O.own_slow = now_ms() + 800;
        uint32_t s = O.step;
        O.sum = mix(O.sum, state);
        if (s && s % HASH_EVERY == 0) {
            if (O.hashes == 8) memmove(O.hash_step, O.hash_step + 1, 7 * 4), memmove(O.hash, O.hash + 1, 7 * 8), O.hashes = 7;
            O.hash_step[O.hashes] = s, O.hash[O.hashes++] = O.sum;
            if (O.host) for (int i = 1; i < O.players; i++) drift_check(&O.peer[i], i);
            else {
                uint8_t b[13] = {M_HASH};
                memcpy(b + 1, &s, 4), memcpy(b + 5, &O.sum, 8);
                send_to(&O.peer[0], 0, b, 13);
            }
        }
        // this player's buttons, for the step the delay says: all the steps up to it not handed in yet (more than one
        // when the delay just grew; none when it shrank)
        Track *own = &O.t[O.me];
        static const OnlinePad rest;
        for (uint32_t k = own->upto + 1; k <= s + (uint32_t)O.delay; k++) put(own, k, k < (uint32_t)O.delay ? &rest : mine);
        for (int i = 0; i < O.players; i++)
            if (i != O.me && (O.host || i == 0)) send_input(i);
        delay_tick();
    }
    uint64_t t0 = 0;
    bool host_side = false;
    int last = -1;
    if (O.phase == ON_PLAYING) slow_tick();
    while (O.phase == ON_PLAYING || O.phase == ON_ENDED) {
        int missing = -1;
        for (int i = 0; i < O.players && O.phase == ON_PLAYING; i++) {
            if (has(&O.t[i], O.step)) continue;
            if (O.gone[i] && O.host) {  // (gone: nothing held, for everyone alike - told to the others as theirs)
                static const OnlinePad none;
                while (O.t[i].upto == NONE || O.t[i].upto < O.step + (uint32_t)O.delay) put(&O.t[i], O.t[i].upto + 1, &none);
                for (int k = 1; k < O.players; k++) send_input(k);
                continue;
            }
            missing = i;
            break;
        }
        if ((O.phase == ON_PLAYING && missing < 0) || g_rt_unwind) break;
        if (!t0) t0 = plat_now_ns(), O.wait_since = now_ms(), kernel_host(true), host_side = true;
        O.waiting = missing;
        if (missing >= 0) last = missing;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 16000000;
        if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
        pthread_cond_timedwait(&g_cv, &g_m, &ts);
        if (plat_now_ns() - t0 > 100000000ull) {  // (a while: the window goes on drawing)
            pthread_mutex_unlock(&g_m);
            hold_picture(&hold);
            pthread_mutex_lock(&g_m);
        }
    }
    if (t0) {
        uint64_t took = plat_now_ns() - t0;
        O.waited_ns += took, O.waits++, O.window_wait += took;
        if (last >= 0) O.slow_for[last] += took;
        // (the frames' schedule moves by as much: rushing to make up for the wait would only put this copy ahead again.
        // A long one starts the schedule over by itself: game_pace_present)
        if (took < 50000000ull) atomic_fetch_add(&g_pace_nudge_ns, (int64_t)took);
        if (took > O.wait_worst) O.wait_worst = took;
    }
    O.waiting = -1, O.last_done = now_ms();
    if (O.phase == ON_PLAYING)
        for (int i = 0; i < O.players; i++) all[i] = O.t[i].pad[O.step % RING];
    stats(now_ms());
    pthread_mutex_unlock(&g_m);
    if (host_side) kernel_host(false);
}
