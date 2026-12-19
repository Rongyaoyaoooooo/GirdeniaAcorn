// Start screen, shown before a game boots (clean_ui.h's look, 2026-12-16: as the Longshot and Wondershot builders - a
// dark window, one picture, the game's name, what's next and one button for it): Reluxe's icon, Play, and along the top
// Settings, Buy Me a Coffee and Quit. Until the game is set up the button asks for the player's own files instead.
// Nothing of the game ships with Reluxe: the player picks the folder with their own game files (v1.0.0), we check the
// main module's build id, copy the files and build the game code.
//
// Skipped with --play, LARECOMP_NO_LAUNCHER=1, or any scripted test run (LARECOMP_INPUT): tests boot straight in.
// The in-game menu's "Quit to Start Screen" comes back here without leaving the process (runtime/main.c reboots the game).
#include <SDL3/SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <atomic>
#include <thread>

#include "../title.h"
#include "imgui.h"
#include "imgui_internal.h"  // (SetKeyOwner)
#include "option_rows.h"
#include "osk.h"
#include "../hle/online.h"
#include "theme.h"
#include "clean_ui.h"
#include "game_font.h"
#include "menu_look.h"

static clean::Fonts g_fonts;  // (Inter in the start screen's atlas: clean_ui.h load_fonts)
#include "imgui_impl_vulkan.h"
#include "imgui_impl_sdl3.h"

extern "C" {
#include "platform.h"
#include "paths.h"
#include "gamebuild.h"
#include "launcher_cli.h"
#include "gamelib.h"
#include "romfs_build.h"
#include "nup.h"
#include "saveimport.h"
#include "save_sync.h"
#include "glyphs.h"
#include "settings.h"
#include "update.h"
#include "input_bind.h"
void controls_bindings_draw(float scale);  // ui/controls_ui.mm
void ui_window_init(void);
SDL_Window *ui_window(void);
// runtime/nvn/vulkan: window frames and ImGui plumbing
bool vk_frame_begin(const float clear[4]);
void vk_frame_end(const char *shot_path);
void *vk_frame_cmd(void);
bool vk_imgui_backend_init(void);
void vk_imgui_backend_shutdown(void);
void vk_preload_start(void);  // runtime/nvn/vulkan/exec.c: Video > Pre-load shaders
bool vk_preload_progress(int *done, int *total);
void vk_preload_seed_progress(int *done, int *total);  // (its first step: the shipped shader list's programs found)
void vk_log_window_event(const SDL_Event *e, bool start_screen);  // ([window] lines)
}
static GameFonts g_game_fonts;  // (the game's MarioFont, for Settings: game_font.h)
static int g_icons = ICONS_XBOX;  // the button names Settings shows: the device used last (glyphs.h ICONS_*)

// ---- freeze watch: the start screen's loop says which step it's in, and a thread logs a [stall] line when one step
// takes over 250 ms (which step, how long, and on Windows the main thread's stack), then how long it took once it
// goes on. A player's start screen froze for good after they minimized it, and its log said nothing (issue #1).
static std::atomic<const char *> g_ls_step{nullptr};  // (nullptr: not on the start screen)
static std::atomic<uint64_t> g_ls_since{0};           // when that step began (plat_now_ns)
static void ls_step(const char *s) {
    g_ls_since.store(plat_now_ns());  // (before the step: the watch reads the step first)
    g_ls_step.store(s);
}

static void ls_watch_start(void) {
    static bool started;
    if (started) return;
    started = true;
    static PlatThread main_thread = plat_thread_current();
    std::thread([] {
        const uint64_t limit = 250000000ull;
        int logged = 0;
        uint64_t stuck_since = 0;  // (the start of the step reported stuck; 0: none)
        const char *stuck_step = nullptr;
        for (;;) {
            plat_sleep_until_ns(plat_now_ns() + 50000000ull);
            const char *s = g_ls_step.load();
            uint64_t since = g_ls_since.load(), now = plat_now_ns();
            if (stuck_since && (since != stuck_since || !s)) {
                fprintf(stderr, "[stall] start screen went on after about %.0f ms (%s)\n", (now - stuck_since) / 1e6, stuck_step);
                stuck_since = 0;
            }
            if (!s || stuck_since || since > now || now - since < limit || logged >= 20) continue;
            stuck_since = since, stuck_step = s;
            uint64_t pcs[32];
            int n = plat_thread_stack(main_thread, pcs, 32);
            std::string stack;
            for (int i = 0; i < n; i++) {
                char b[128];
                plat_pc_name(pcs[i], b, sizeof b);
                stack += i ? ", " : "; main thread: ";
                stack += b;
            }
            fprintf(stderr, "[stall] start screen stuck %s for %.0f ms so far%s\n", s, (now - since) / 1e6, stack.c_str());
            if (++logged == 20) fprintf(stderr, "[stall] (no more start screen stall lines this session)\n");
        }
    }).detach();
}

#define BUILD_ID (title_now()->build_id)  // (the game picked: runtime/title.c)
// The release tag this build is (also names the release files; Makefile / tools/bundle_macos.sh / make_dmg.sh read
// it): v<major>.<minor>.<patch>; playtest builds add a letter (v0.1.0a). The start screen asks GitHub for the newest
// release (runtime/update.c).
#define LARECOMP_VERSION "v0.0.3i"
extern "C" const char *rt_version(void) { return LARECOMP_VERSION; }  // (the log's first line: runtime/main.c)
extern "C" void input_gamecube_update(void);  // runtime/hle/input.c
// The project's Discord server (the README's invite): the start screen's DISCORD. Chat and news only - bug reports go
// on GitHub Issues (Settings: Report a bug)
#define DISCORD_INVITE "https://discord.gg/AxmxK2dmRR"  // (empty: the start screen shows no DISCORD)
// Where players can support the project (the README's Buy Me a Coffee badge): the start screen's heart button
#define SUPPORT_URL "https://buymeacoffee.com/rengar"

// "Alpha 1" / "Beta 2" / "Version 1.0.0"
static std::string tag_label(const std::string &t) {
    int n;
    char end;
    if (sscanf(t.c_str(), "alpha_%d%c", &n, &end) == 1) return "Alpha " + std::to_string(n);
    if (sscanf(t.c_str(), "beta_%d%c", &n, &end) == 1) return "Beta " + std::to_string(n);
    return "Version " + (t.size() > 1 && t[0] == 'v' ? t.substr(1) : t);
}

// ------------------------------------------------------------------ game files
static std::string g_root;  // extracted game: <root>/exefs, <root>/romfs

static bool file_exists(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

// The copied game files alone ("" = there), without the game code built from them
static std::string check_copied_files(const std::string &root) {
    FILE *f = fopen((root + "/exefs/main").c_str(), "rb");
    if (!f) return "No game files";
    uint8_t id[8] = {0};
    fseek(f, 0x40, SEEK_SET);
    size_t n = fread(id, 1, 8, f);
    fclose(f);
    if (n != 8 || memcmp(id, BUILD_ID, 8)) return std::string("Wrong game version (needs ") + title_now()->name + " v" + title_now()->version + ")";
    if (!file_exists(root + "/romfs/" + title_now()->marker)) return "Game data missing";
    return "";
}

// The game's own data files all in a romfs folder (runtime/romfs_files.h; 9959 stat calls, so not every frame): "" =
// yes, else how many are missing, with the first few (issue #34: a romfs 20 files short crashed as the game started)
static std::string missing_game_data(const std::string &romfs) {
    struct Ctx { std::string names; int n; } c = {"", 0};
    int missing = romfs_check_files(romfs.c_str(), NULL, [](void *p, const char *path, long long have, unsigned long long) {
        Ctx *c = (Ctx *)p;
        if (have >= 0 || c->n++ >= 3) return;
        c->names += (c->names.empty() ? "" : ", ") + std::string(path);
    }, &c);
    if (!missing) return "";
    return std::to_string(missing) + " of the game's " + std::to_string(romfs_game_file_count()) + " files missing: " +
           c.names + (missing > 3 ? "..." : "");
}

static const char *const FILES_INCOMPLETE = "Game files incomplete";  // (check_game_files)

// "" = ready to play, else what is wrong (detail: for FILES_INCOMPLETE, which files)
static std::string check_game_files(const std::string &root, std::string *detail = NULL) {
    std::string why = check_copied_files(root);
    if (why.empty()) {
        std::string m = missing_game_data(root + "/romfs");
        if (!m.empty()) {
            if (detail) *detail = m;
            return FILES_INCOMPLETE;
        }
    }
    if (why.empty() && !gamelib_present(root.c_str())) return "Game code not built yet";
    return why;
}

// The games: each one's state as check_game_files says it ("" ready), kept here so a frame doesn't look at thousands of
// files. The one picked is runtime/title.h's, with its folder in g_root: everything below about "the game" means it.
static std::string g_state[TITLE_COUNT], g_short[TITLE_COUNT];  // (g_short: FILES_INCOMPLETE, which files)
static bool g_has_files[TITLE_COUNT];  // its files are there, of the right version (the game code may not be)
static bool g_tried[TITLE_COUNT];      // its game code was built again by itself once since the program started
static void make_root(void) { mkdir("extracted", 0755), mkdir(g_root.c_str(), 0755); }  // (extracted/<game>)
static void pick_title(int i) { title_set(i), g_root = title_root(i); }
static void check_title(void) {  // the one picked
    int i = title_index();
    g_short[i].clear();
    g_state[i] = check_game_files(g_root, &g_short[i]);
    g_has_files[i] = check_copied_files(g_root).empty() && g_state[i] != FILES_INCOMPLETE;
}
static void check_titles(void) {
    int was = title_index();
    for (int i = 0; i < TITLE_COUNT; i++) pick_title(i), check_title();
    pick_title(was);
}

// v0.0.7 - v0.0.10 could set up from a game package (NSP / XCI), its game data read from the package as the game
// played. That's gone: what such a setup left (romfs.src, which said how to read the package) is deleted, and the start
// screen asks for the extracted folders instead. true: there was one.
static bool remove_package_setup(void) {
    bool had = false;
    for (const char *n : {"romfs.src", "romfs.src.tmp"})
        if (file_exists(g_root + "/" + n)) {
            had = true;
            if (rt_remove_game_file(g_root.c_str(), n)) fprintf(stderr, "[launcher] removed %s (a game package setup)\n", n);
        }
    return had;
}

// Updates keep the game files: in the same data root (macOS, Linux; on Windows a copy unpacked over the earlier one)
// only the game code is built again, by itself on the start screen (an update changes what it's built from); a
// Windows copy unpacked into another folder takes an earlier copy's files instead (paths.h rt_earlier_copies), and
// its saves and settings.
static std::string g_earlier;  // that copy's data root ("" = none: this one has game files, or there's none)
static void find_earlier_copy(void) {
    g_earlier.clear();
    if (check_copied_files(g_root) != "No game files") return;
    char roots[8][1100];
    int n = rt_earlier_copies(roots, 8);
    for (int i = 0; i < n && g_earlier.empty(); i++)
        if (check_copied_files(std::string(roots[i]) + "/" + title_root(title_index())).empty()) g_earlier = roots[i];
}

static std::string parent_dir(const std::string &p) {
    size_t i = p.find_last_of("/\\");
    return i == std::string::npos ? "." : p.substr(0, i);
}

// ------------------------------------------------------------------ setup (background thread)
// The player brings their own game files: a folder holding exefs/ and romfs/. They're copied into the data root (APFS
// clones / hard links where the file system allows); the game reads romfs/ in place (runtime/services/fs.c).
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static std::string g_src;           // the picked folder
static std::string g_job;           // current setup step / result for the status line
static std::string g_job_hint;      // a failure: what to do about it (shown under it)
static bool g_busy, g_job_failed;
static bool g_confirm_delete;       // game-files page: "Delete the game files?" shown

static void set_job(const std::string &s, bool failed = false, const std::string &hint = "") {
    pthread_mutex_lock(&g_lock);
    g_job = s;
    g_job_failed = failed;
    g_job_hint = hint;
    pthread_mutex_unlock(&g_lock);
}

// Setup failures: a short headline and what to do next (also LARECOMP_LAUNCHER_SHOT=<f>:fail<1-11>, screenshots);
// detail: which files, after the hint
enum { FAIL_NOT_FOUND = 1, FAIL_UNUSABLE, FAIL_COPY, FAIL_VERSION, FAIL_MISSING, FAIL_BUILD, FAIL_NO_EXEFS, FAIL_NO_ROMFS,
       FAIL_PACKAGE, FAIL_BUILD_ALL_CORES, FAIL_CUT_SHORT, FAIL_COUNT };
static void set_failure(int k, const std::string &detail = "") {
    static const char *const head[] = {"", "No game files found in that folder", "Those files can't be used",
                                       "Setup didn't finish", "Wrong version of the game", "Game files incomplete",
                                       "The game code didn't build", "Found the romfs, but no exefs",
                                       "Found the exefs, but no romfs", "That game package can't be read",
                                       "The game code didn't build", "Setup didn't finish last time"};
    static const char *const hint[] = {
        "",
        "Choose the folder that holds the game's extracted exefs and romfs folders.",
        "Game packages (NSP, XCI) can't be used: choose the folder that holds the game's extracted exefs and romfs "
        "folders, or a .nup package of the game.",
        "Make sure there's about 16 GB free and try again.",
        "Reluxe needs New Super Mario Bros. U Deluxe version 1.0.0 (the game as it came out; it never had an update): "
        "extract the game's data again from your copy of it (in Ryujinx: right-click the game, Extract Data).",
        "Some of the game's files are missing. Extract the game's romfs again (in Ryujinx: right-click the game, "
        "Extract Data -> RomFS) and choose that folder.",
        "Make sure there's about 2 GB free and try again. If it keeps happening, report it on GitHub.",
        // (issue #8: a romfs alone chosen, "no game files" didn't say what was missing)
        "The game's code is in its exefs folder (main, main.npdm), extracted apart from the romfs: in Ryujinx, "
        "right-click the game, Extract Data -> ExeFS. Put the exefs and romfs folders side by side and choose either "
        "one, or the folder holding both.",
        "The game's data is in its romfs folder (the folders Course, Layout, RDashRes and others inside), "
        "extracted apart from "
        "the exefs: in Ryujinx, right-click the game, Extract Data -> RomFS. Put the exefs and romfs folders side by "
        "side and choose either one, or the folder holding both.",
        "It may be incomplete or damaged: copy it again, or choose the folder with the game's extracted exefs and "
        "romfs instead.",
        // (all cores at full load: what an unstable processor fails under - build_game_code)
        "Setup used all of your processor's cores, which some PCs can't keep up. Turn off \"Use all processor cores\" "
        "and set up again: it takes longer but is easier on the processor. If it still fails, make sure there's about "
        "2 GB free, and report it on GitHub.",
        "Setup was cut short while it was using all of your processor's cores. If your PC froze, restarted or shut "
        "down, turn off \"Use all processor cores\" and set up again: it takes longer but is easier on the processor."};
    static_assert(sizeof head / sizeof *head == FAIL_COUNT && sizeof hint / sizeof *hint == FAIL_COUNT, "a line each");
    if (k >= 1 && k < FAIL_COUNT) set_job(head[k], true, detail.empty() ? hint[k] : std::string(hint[k]) + " (" + detail + ")");
}

static bool is_dir(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// exefs: the folder with main and main.npdm; romfs: the folder with the game's own data folder (Title marker). Found
// in the picked folder or a few levels below it (some folder layouts nest them). unusable: game packages there (NSP,
// XCI, NSZ, XCZ, NCA), which Reluxe doesn't read.
static void find_game(const std::string &dir, int depth, std::string &exefs, std::string &romfs, bool &unusable) {
    if (depth > 4 || (!exefs.empty() && !romfs.empty())) return;
    if (exefs.empty() && file_exists(dir + "/main") && file_exists(dir + "/main.npdm")) exefs = dir;
    if (romfs.empty() && is_dir(dir + "/" + title_now()->marker)) romfs = dir;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    std::vector<std::string> sub;
    while (struct dirent *e = readdir(d)) {
        std::string n = e->d_name;
        if (n[0] == '.') continue;
        std::string ext = n.size() > 4 ? n.substr(n.size() - 4) : "";
        for (auto &ch : ext) ch = (char)tolower((unsigned char)ch);
        if (ext == ".xci" || ext == ".nsp" || ext == ".nca" || ext == ".nsz" || ext == ".xcz") unusable = true;
        if (n != title_now()->marker && is_dir(dir + "/" + n)) sub.push_back(dir + "/" + n);
    }
    closedir(d);
    std::sort(sub.begin(), sub.end());
    for (auto &s : sub) find_game(s, depth + 1, exefs, romfs, unusable);
}

// The ExeFS's own files (main, main.npdm, rtld, sdk, subsdk0-9): an exefs and a romfs extracted into one folder are
// told apart by them (issue #25: setup copied the whole folder as both, 7 GB twice where nothing is shared)
static bool is_exefs_file(const char *n, bool dir) {
    return !dir && (!strcmp(n, "main") || !strcmp(n, "main.npdm") || !strcmp(n, "rtld") || !strcmp(n, "sdk") ||
                    (!strncmp(n, "subsdk", 6) && n[6] >= '0' && n[6] <= '9' && !n[7]));
}
static bool not_exefs_file(const char *n, bool dir) { return !is_exefs_file(n, dir); }

static bool build_id_ok(const std::string &main_path) {
    FILE *f = fopen(main_path.c_str(), "rb");
    if (!f) return false;
    uint8_t id[8] = {0};
    fseek(f, 0x40, SEEK_SET);
    size_t n = fread(id, 1, 8, f);
    fclose(f);
    return n == 8 && !memcmp(id, BUILD_ID, 8);
}

// progress (the overlay's bar): the romfs copy (bytes)
static std::atomic<unsigned long long> g_done, g_total;
// The bar: copying is a tenth, building the game code (runtime/gamebuild.c) the rest (the two can run at once)
static std::atomic<unsigned long long> g_phase_base;
static std::atomic<float> g_build_frac{-1};  // -1: not building
static std::atomic<bool> g_copy_skipped;                  // (only the game code to build: the bar is all of that)
static std::atomic<float> g_copy_share{0.1f};            // (1: an earlier copy's game code is used, nothing to build)
// what the setup does, for the overlay's words: from the player's folder, the game code again after an update, an
// earlier copy's files (find_earlier_copy, or such a folder picked)
enum { SETUP_NEW, SETUP_UPDATE, SETUP_EARLIER };
static std::atomic<int> g_setup_kind{SETUP_NEW};
static void setup_progress(uint64_t done, uint64_t) { g_done = g_phase_base + done; }
static void build_progress(double f, const char *step) {
    g_build_frac = (float)f;
    static const char *last;
    if (step != last) last = step, set_job(step);
}
static float extract_progress(void) {  // (the copy and the build can run at once: copy_romfs)
    unsigned long long t = g_total, d = g_done;
    float s = g_copy_share, b = g_build_frac < 0 ? 0 : g_build_frac.load();
    float copied = t ? (float)((double)d / (double)t) : g_build_frac >= 0 ? 1 : 0;
    float f = g_copy_skipped ? b : s * copied + (1 - s) * b;
    return f < 0 ? 0 : f > 0.99f ? 0.99f : f;
}

// Builds the game code from the copied files (a few minutes); false = failed (the job line says so).
// Compiles at once, a GB of RAM each with 2 left over: with "Use all processor cores" (on by default: the Setup page,
// Settings > Prelaunch) one per logical core else half of them, about
// one per physical core, at most 16: every core at full load for minutes is what brings down a PC with an unstable CPU
// (2026-10-31, an i9-14900K on a 2023 BIOS: 32 compiles, corrected machine-check errors all through, then a fatal one
// and a reboot, twice), and the PC stays usable meanwhile. LARECOMP_BUILD_JOBS=<n> sets it.
// A build on all cores leaves ALL_CORES_MARK until it ends or Reluxe quits: still there at the next start, that
// setup was cut short (a crash, a freeze, a restart), and the start screen says to turn the option off instead of
// setting up again by itself; a headless setup (--prepare) takes half the cores that once.
static const char *const ALL_CORES_MARK = ".reluxe-setup-all-cores";  // (in the data root)
static void remove_all_cores_mark(void) { remove(ALL_CORES_MARK); }
static bool g_half_cores_once;  // (--prepare after a setup on all cores was cut short)
static std::string g_prepare_source;  // headless setup's validated source
static bool note_setup_source(void) {
    if (g_prepare_source.empty()) return true;
    FILE *f = fopen(".reluxe-setup-source.tmp", "wb");
    if (!f) return false;
    bool ok = fwrite(g_prepare_source.data(), 1, g_prepare_source.size(), f) == g_prepare_source.size();
    ok = fclose(f) == 0 && ok;
    return ok && plat_replace_file(".reluxe-setup-source.tmp", ".reluxe-setup-source");
}

static bool build_game_code(void) {
    // Only record a source after its staged files passed validation. A failed pick must never certify old files.
    if (!note_setup_source()) { set_failure(FAIL_COPY); return false; }
    int cores = SDL_GetNumLogicalCPUCores(), ram_gb = SDL_GetSystemRAM() / 1024;
    const char *e = getenv("LARECOMP_BUILD_JOBS");
    bool all = g_settings.setup_all_cores && !g_half_cores_once && !e;
    int jobs = all ? cores : cores / 2 > 16 ? 16 : cores / 2;
    if (jobs > ram_gb - 2) jobs = ram_gb - 2;
    if (e) jobs = atoi(e);
    if (jobs < 1) jobs = 1;
    fprintf(stderr, "[launcher] game code: %d compiles at once (%s; %d logical cores, %d GB of RAM)\n", jobs,
            e ? "LARECOMP_BUILD_JOBS" : all ? "all processor cores" : "half the processor cores", cores, ram_gb);
    remove_all_cores_mark();  // (an earlier setup's, cut short: this one is under way)
    if (all) {
        static bool registered;
        if (!registered) registered = true, atexit(remove_all_cores_mark);  // (quitting mid-setup isn't a crash)
        if (FILE *f = fopen(ALL_CORES_MARK, "wb")) fprintf(f, "%d compiles\n", jobs), fclose(f);
    }
    GameBuildOpts o = {build_progress, jobs};
    char why[256] = "";
    g_build_frac = 0;
    bool ok = gamebuild_run(g_root.c_str(), &o, why, sizeof why);
    if (all) remove_all_cores_mark();
    if (!ok) {
        fprintf(stderr, "[launcher] game code: %s\n", why);
        set_failure(all ? FAIL_BUILD_ALL_CORES : FAIL_BUILD);
    }
    return ok;
}

// A romfs copied into this copy's (the exefs first, by the caller); with build, the game code built meanwhile: the
// generator reads only the exefs, and the copy is disk work while the build is processor work, so a setup takes about as
// long as the build alone (the copy is seconds from an NVMe drive, minutes from a hard disk or an SD card).
// false = failed (the job line says which).
static bool copy_romfs(const std::string &from, bool (*keep)(const char *, bool), bool build) {
    struct Copy {
        std::string from, to;
        bool (*keep)(const char *, bool);
        bool ok;
        std::atomic<bool> done;
    } c{from, g_root + "/romfs", keep, false, {false}};
    auto run = [](void *p) -> void * {
        Copy *c = (Copy *)p;
        uint64_t t0 = plat_now_ns();
        c->ok = romfs_copy_tree_filtered(c->from.c_str(), c->to.c_str(), setup_progress, c->keep);
        fprintf(stderr, "[launcher] romfs %s in %.1f s (%.1f GB)\n", c->ok ? "copied" : "copy failed",
                (double)(plat_now_ns() - t0) / 1e9, (double)g_done / 1e9);
        c->done = true;
        return NULL;
    };
    pthread_t th;
    bool apart = build && pthread_create(&th, NULL, run, &c) == 0;
    if (!apart) run(&c);  // (no thread: one after the other)
    bool built = !build || ((apart || c.ok) && build_game_code());
    if (apart) {
        if (built && !c.done) set_job("Copying the game files...");  // (the build done first: a slow disk)
        pthread_join(th, NULL);
    }
    if (!c.ok) {
        set_failure(FAIL_COPY);
        return false;
    }
    return built;  // (else build_game_code said why)
}

// The game files of another copy (an earlier version's game dir, `from`) as they were set up there: hard links where
// the file system allows (no second copy; that copy stays as it was), and its game code when this build can load it.
// (Not an older version's romfs.bin: the game reads romfs/ itself.)
static bool take_copy(const std::string &from) {
    g_setup_kind = SETUP_EARLIER;
    std::string lib = from + "/" GAMELIB_NAME;
    bool reuse_code = gamelib_current(lib.c_str());
    g_copy_share = reuse_code ? 1.0f : 0.1f;
    rt_remove_game_files(g_root.c_str());  // (an interrupted setup's)
    make_root();
    unsigned long long rbytes = romfs_dir_bytes((from + "/romfs").c_str());
    g_total = rbytes;
    set_job("Bringing over your game files...");
    fprintf(stderr, "[launcher] game files from %s%s\n", from.c_str(), reuse_code ? " (game code too)" : "");
    if (!romfs_copy_tree((from + "/exefs").c_str(), (g_root + "/exefs").c_str(), NULL)) {
        set_failure(FAIL_COPY);
        return false;
    }
    if (!copy_romfs(from + "/romfs", NULL, !reuse_code)) return false;
    g_phase_base = rbytes, g_done = rbytes;
    if (!reuse_code) return true;  // (built meanwhile)
    if (romfs_copy_file(lib.c_str(), (g_root + "/" GAMELIB_NAME).c_str(), NULL) &&
        romfs_copy_file((lib + ".id").c_str(), (g_root + "/" GAMELIB_NAME ".id").c_str(), NULL))
        return true;
    g_copy_share = 0.1f;
    return build_game_code();
}

// A .nup game package (runtime/nup.c: the game's files packed, nothing encrypted) chosen instead of the folders: its
// v1.0.0 title's exefs and romfs unpacked into Reluxe's copy, as a folder's are copied, then the same checks
static void nup_progress(uint64_t done, uint64_t total) { g_total = total, g_done = done; }
static bool take_package(const std::string &path) {
    rt_remove_game_files(g_root.c_str());  // (an earlier or interrupted setup's; removes the folder too)
    make_root();
    set_job("Unpacking the game package...");
    fprintf(stderr, "[launcher] game files from the package %s\n", path.c_str());
    char why[300] = "";
    int r = nup_extract(path.c_str(), BUILD_ID, 8, (g_root + "/exefs").c_str(), (g_root + "/romfs").c_str(),
                        nup_progress, why, sizeof why);
    if (r != NUP_OK) {
        fprintf(stderr, "[launcher] the package: %s\n", why);
        set_failure(r == NUP_VERSION ? FAIL_VERSION : r == NUP_WRITE ? FAIL_COPY : FAIL_PACKAGE, why);
        return false;
    }
    std::string m = missing_game_data(g_root + "/romfs");
    if (!m.empty()) { set_failure(FAIL_MISSING, m); return false; }
    g_phase_base = g_total.load(), g_done = g_total.load();
    return build_game_code();
}

// The one .nup package in a folder, top level ("" = none, or more than one)
static std::string package_in(const std::string &dir) {
    DIR *d = opendir(dir.c_str());
    if (!d) return "";
    std::string found;
    int n = 0;
    while (struct dirent *e = readdir(d)) {
        std::string name = e->d_name, path = dir + "/" + name;
        if (name[0] != '.' && !is_dir(path) && nup_is_package(path.c_str())) found = path, n++;
    }
    closedir(d);
    return n == 1 ? found : "";
}

static void prepare_game(void) {
    std::string src;
    pthread_mutex_lock(&g_lock);
    src = g_src;
    pthread_mutex_unlock(&g_lock);
    g_done = 0, g_total = 0, g_phase_base = 0, g_build_frac = -1, g_copy_skipped = false, g_copy_share = 0.1f;
    g_setup_kind = SETUP_NEW;
    std::string exefs, romfs;
    bool unusable = false;  // (game packages rather than its files)
    if (src.empty() && check_copied_files(g_root).empty()) {  // copied already (an update needs new game code)
        {
            std::string detail;  // (short of files: no use building the game code for them)
            if (check_game_files(g_root, &detail) == FILES_INCOMPLETE) { set_failure(FAIL_MISSING, detail); goto done; }
        }
        g_copy_skipped = true;
        if (file_exists(g_root + "/" GAMELIB_NAME ".id")) g_setup_kind = SETUP_UPDATE;  // (else a first setup cut short)
        if (!build_game_code()) goto done;
        goto check;
    }
    if (src.empty() && !g_earlier.empty()) {  // none here, an earlier copy's (find_earlier_copy)
        if (!take_copy(g_earlier + "/" + title_root(title_index()))) goto done;
        goto check;
    }
    if (!src.empty() && !is_dir(src)) {  // a file chosen: a game package
        if (!nup_is_package(src.c_str())) { set_failure(FAIL_UNUSABLE); goto done; }
        if (!take_package(src)) goto done;
        goto check;
    }
    set_job("Looking for the game files...");
    find_game(src, 0, exefs, romfs, unusable);
    if (exefs.empty() && romfs.empty()) {  // no folders there, but a package (.nup)
        std::string pkg = package_in(src);
        if (!pkg.empty()) {
            if (!take_package(pkg)) goto done;
            goto check;
        }
    }
    // one of the two chosen itself (romfs/ or exefs/): the other is usually beside it (not another game's beside it)
    if (exefs.empty() != romfs.empty()) {
        std::string e = exefs, r = romfs;
        bool u = false;
        find_game(parent_dir(src), 3, e, r, u);
        if (exefs.empty() && !e.empty() && build_id_ok(e + "/main")) exefs = e;
        if (romfs.empty()) romfs = r;
    }
    if (exefs.empty() || romfs.empty()) {
        set_failure(unusable && exefs.empty() && romfs.empty() ? FAIL_UNUSABLE : exefs.empty() && !romfs.empty() ? FAIL_NO_EXEFS :
                    romfs.empty() && !exefs.empty() ? FAIL_NO_ROMFS : FAIL_NOT_FOUND);
        goto done;
    }
    if (!build_id_ok(exefs + "/main")) { set_failure(FAIL_VERSION); goto done; }
    {
        std::string m = missing_game_data(romfs);  // (the chosen romfs short of files: said before copying any)
        if (!m.empty()) { set_failure(FAIL_MISSING, m); goto done; }
    }
    {
        // (the picked folder can't be Reluxe's own copy: setting up again deletes that first)
        char a[4096], b[4096];
        make_root();
        if (realpath(exefs.c_str(), a) && realpath(g_root.c_str(), b) && !strncmp(a, b, strlen(b)) &&
            (a[strlen(b)] == '/' || a[strlen(b)] == '\\' || !a[strlen(b)])) {
            set_failure(FAIL_NOT_FOUND);
            goto done;
        }
        // another Reluxe's folder picked (an earlier version unpacked elsewhere): its files as set up there, and its
        // saves where this copy has none (its settings were read already: the window's)
        std::string dir = parent_dir(exefs);
        if (parent_dir(romfs) == dir && check_copied_files(dir).empty()) {
            if (!take_copy(dir)) goto done;
            rt_copy_saves(parent_dir(parent_dir(dir)).c_str(), false);
            goto check;
        }
        rt_remove_game_files(g_root.c_str());  // (an earlier or interrupted setup's; removes the folder too)
        make_root();
        unsigned long long rbytes = romfs_dir_bytes(romfs.c_str());
        g_total = rbytes;
        set_job("Copying the game files...");
        char re[4096], rr[4096];  // (the exefs and romfs extracted into one folder: each copy only its own files)
        bool one = realpath(exefs.c_str(), re) && realpath(romfs.c_str(), rr) && !strcmp(re, rr);
        if (one) fprintf(stderr, "[launcher] the exefs and romfs are one folder: copied apart\n");
        if (!romfs_copy_tree_filtered(exefs.c_str(), (g_root + "/exefs").c_str(), NULL, one ? is_exefs_file : NULL)) {
            set_failure(FAIL_COPY);
            goto done;
        }
        if (!copy_romfs(romfs, one ? not_exefs_file : NULL, true)) goto done;  // (and the game code built meanwhile)
        g_phase_base = rbytes, g_done = rbytes;
    }
check:
    {
        std::string detail, why = check_game_files(g_root, &detail);
        if (why.empty()) set_job("Game files ready."), rt_note_copy();
        else set_failure(why.find("version") != std::string::npos ? FAIL_VERSION : FAIL_MISSING, detail);
    }
done:
    pthread_mutex_lock(&g_lock);
    g_busy = false;
    pthread_mutex_unlock(&g_lock);
}

static void *extract_thread(void *) {
    prepare_game();
    return NULL;
}

extern "C" bool prime_game_ready(const char *root) { return check_game_files(root).empty(); }

// Reuse the UI's setup state and progress, but never initialize its SDL window, Vulkan, audio or dialogs.
static std::string setup_source(const char *source) {
    std::string path = source ? source : "", result = std::to_string(path.size()) + ":" + path + "\n";
    struct stat st;
    const char *names[] = {"", "/exefs/main", "/exefs/sdk", "/exefs/main.npdm", "/main", "/sdk", "/main.npdm"};
    for (const char *name : names)
        if (!path.empty() && !stat((path + name).c_str(), &st))
            result += std::string(name) + ":" + std::to_string((long long)st.st_size) + ":" +
                      std::to_string((long long)st.st_mtime) + "\n";
    return result + "0:\n0:\n";  // (two empty fields: a stamp written by an earlier version still matches)
}

extern "C" int prime_prepare(const char *source) {
    g_root = title_root(title_index());
    g_src = source ? source : "";
    g_job_failed = false;
    g_job.clear();
    g_job_hint.clear();
    remove_package_setup();
    if (file_exists(ALL_CORES_MARK)) {  // (no one to ask here: half of them, once - build_game_code)
        remove_all_cores_mark();
        g_half_cores_once = true;
        fprintf(stderr, "[launcher] the last setup, on all processor cores, didn't finish: this one uses half of them\n");
    }
    std::string stamp = setup_source(source), previous;
    if (FILE *f = fopen(".reluxe-setup-source", "rb")) {
        char buf[1024]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f))) previous.append(buf, n);
        fclose(f);
    }
    if (previous == stamp && check_copied_files(g_root).empty() &&
        (!is_dir(g_root + "/romfs") || missing_game_data(g_root + "/romfs").empty())) {
        if (prime_game_ready(g_root.c_str())) {
            const char *ini = getenv("LARECOMP_SETTINGS");
            if (!ini || !*ini) ini = "user/reluxe.ini";
            if (!file_exists(ini)) { settings_load(); settings_save(); }
            if (!file_exists(ini)) return 1;
            return printf("progress 1.0000 Game files ready.\n") < 0 || fflush(stdout) ? 1 : 0;
        }
        g_src.clear();  // retry/rebuild game code from the already validated files
    }
    g_prepare_source = stamp;
    g_busy = true;
    pthread_t worker;
    if (pthread_create(&worker, NULL, extract_thread, NULL)) return 1;
    float last = -1;
    std::string last_job;
    uint64_t last_time = 0;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        bool busy = g_busy, failed = g_job_failed;
        std::string job = g_job, hint = g_job_hint;
        pthread_mutex_unlock(&g_lock);
        float progress = extract_progress();
        uint64_t now = plat_now_ns();
        if (progress > last + 0.001f || job != last_job || now - last_time > 1000000000ull || !busy) {
            if (progress < last) progress = last;
            // A disconnected launcher's pipe means cancellation too (Linux SIGPIPE is ignored in main).
            if (printf("progress %.4f %s\n", progress, job.c_str()) < 0 || fflush(stdout))
                exit(130);  // gamebuild's atexit handler ends its subprocess groups
            last = progress, last_job = job, last_time = now;
        }
        if (!busy) {
            pthread_join(worker, NULL);
            if (failed) fprintf(stderr, "[setup] %s: %s\n", job.c_str(), hint.c_str());
            if (failed || !prime_game_ready(g_root.c_str()) || !note_setup_source()) return 1;
            const char *ini = getenv("LARECOMP_SETTINGS");
            if (!ini || !*ini) ini = "user/reluxe.ini";
            if (!file_exists(ini)) { settings_load(); settings_save(); }
            if (!file_exists(ini)) return 1;
            return printf("progress 1.0000 Game files ready.\n") < 0 || fflush(stdout) ? 1 : 0;
        }
        plat_sleep_until_ns(now + 100000000ull);
    }
}

// ------------------------------------------------------------------ folder dialog (SDL calls back on any thread)
// files NULL: the dialog didn't open (SDL_GetError says why). On Linux SDL's dialog is the desktop's file chooser portal
// (xdg-desktop-portal and a backend for the desktop) or else zenity: a desktop with neither got nothing at all, not
// even a log line (issue #4). It's logged and said under the rows now, with the other ways in: typing the path, or
// dropping the folder / package on the window (use_typed_source).
static const char k_pick_failed[] = "The file picker didn't open";
static void picker_failed(void) {
    const char *why = SDL_GetError();
    std::string w = why && *why ? why : "no reason given";
    fprintf(stderr, "[launcher] the file picker didn't open: %s\n", w.c_str());
#if defined(__linux__) && !defined(__ANDROID__)
    set_job(k_pick_failed, true, "Type the path in \"Or type its path\" instead, or drag the folder or package onto this "
            "window. The picker is your desktop's file chooser (xdg-desktop-portal with a backend for your desktop, "
            "such as xdg-desktop-portal-gtk or -kde) or else zenity: installing one brings it back. (" + w + ")");
#else
    set_job(k_pick_failed, true, "Type the path in \"Or type its path\" instead, or drag the folder or package onto this "
            "window. (" + w + ")");
#endif
}
static void picked_source(const std::string &path, const char *how) {
    fprintf(stderr, "[launcher] game files %s: %s\n", how, path.c_str());
    pthread_mutex_lock(&g_lock);
    g_src = path;
    if (g_job == k_pick_failed || g_job_failed) g_job.clear(), g_job_hint.clear(), g_job_failed = false;  // (a new choice)
    pthread_mutex_unlock(&g_lock);
}
static void SDLCALL picked(void *, const char *const *files, int) {
    if (!files) { picker_failed(); return; }
    if (!files[0]) { fprintf(stderr, "[launcher] the file picker closed with nothing chosen\n"); return; }
    picked_source(files[0], "chosen in the file picker");
}

// A path typed in (the "Or type its path" row) or dropped on the window: the game files folder or a .nup package.
// Spaces and quotes around it, a file:// in front (with %20 and the like) and a leading ~ are taken off. False, with
// the reason under the rows, when nothing usable is there.
static void trim_spaces(std::string &p) {
    while (!p.empty() && isspace((unsigned char)p.back())) p.pop_back();
    size_t a = 0;
    while (a < p.size() && isspace((unsigned char)p[a])) a++;
    p.erase(0, a);
}
static bool use_typed_source(std::string p, const char *how) {
    trim_spaces(p);
    if (p.size() >= 2 && (p[0] == '"' || p[0] == '\'') && p.back() == p[0]) p = p.substr(1, p.size() - 2);
    if (p.rfind("file://", 0) == 0) {
        std::string d;
        for (size_t i = 7; i < p.size(); i++) {
            if (p[i] == '%' && i + 2 < p.size() && isxdigit((unsigned char)p[i + 1]) && isxdigit((unsigned char)p[i + 2]))
                d += (char)strtol(p.substr(i + 1, 2).c_str(), NULL, 16), i += 2;
            else d += p[i];
        }
        p = d;
#ifdef _WIN32
        if (p.size() > 3 && p[0] == '/' && isalpha((unsigned char)p[1]) && p[2] == ':') p.erase(0, 1);  // (file:///D:/...)
#endif
        trim_spaces(p);
    }
    if (!p.empty() && p[0] == '~' && (p.size() == 1 || p[1] == '/' || p[1] == '\\')) {
        const char *home = getenv("HOME");
#ifdef _WIN32
        if (!home || !*home) home = getenv("USERPROFILE");
#endif
        if (home && *home) p = home + p.substr(1);
    }
    while (p.size() > 1 && (p.back() == '/' || p.back() == '\\') && !(p.size() == 3 && p[1] == ':')) p.pop_back();
    if (p.empty()) return false;
    pthread_mutex_lock(&g_lock);
    bool busy = g_busy;
    pthread_mutex_unlock(&g_lock);
    if (busy) return false;
    if (!is_dir(p) && !(file_exists(p) && nup_is_package(p.c_str()))) {
        bool there = file_exists(p);
        fprintf(stderr, "[launcher] game files %s: %s - %s\n", how, p.c_str(), there ? "not a folder or a .nup package" : "nothing there");
        set_job(there ? "That's not a folder or a .nup package" : "Nothing is at that path", true, p);
        return false;
    }
    picked_source(p, how);
    return true;
}

// ------------------------------------------------------------------ the fade
// The start screen comes up out of black, and goes back to it on the way into a game
#define FADE_IN_S 0.7
#define FADE_OUT_S 0.45
static double g_fade_t0 = -1;    // the start screen's first frame (seconds)
static double g_close_t0 = -1;   // a game picked: the fade out, then the game
static bool g_fade_instant;      // (tests, autoplay: no fading in or out)

static float smooth01(float x) { x = x < 0 ? 0 : x > 1 ? 1 : x; return x * x * (3 - 2 * x); }

static float fade_open(void) {  // how far it has come in, now: 0 black - 1 all there
    if (g_fade_instant) return 1;
    double now = SDL_GetTicksNS() / 1e9;
    if (g_fade_t0 < 0) g_fade_t0 = now;
    float o = smooth01((float)((now - g_fade_t0) / FADE_IN_S));
    if (g_close_t0 >= 0) o = fminf(o, 1 - smooth01((float)((now - g_close_t0) / FADE_OUT_S)));
    return o;
}

// ------------------------------------------------------------------ screen
static ImFont *g_font_title, *g_font_menu, *g_font_small;
enum Page { MAIN, SETTINGS, SETUP, ONLINE };  // SETTINGS: the in-game menu's tabs (runtime/ui/menu.mm)
static int g_refocus = MAIN;  // back on the main page: select the item of the page we came from (controllers)

// menu.mm: Reluxe's Settings, the whole screen in the menu's look; true when it should close
bool menu_settings_screen(ImVec2 ds, bool in_game, void (*prelaunch)(float), int icons, ImFont *big, ImFont *small);
bool menu_key_event(const SDL_Event *e, void (*emit)(ImGuiKey key, bool down, void *ctx), void *ctx);  // menu.mm
void menu_tabs_focus(bool first_tab);
extern int g_tab_request_ext;
extern "C" void menu_apply_window_requests(void *sdl_window);
extern "C" int g_start_screen;  // runtime/hle/game.c: the start screen is up (no game loaded: don't read its memory)

// The first Play ever (settings.menu_tip_seen): a note on opening the Reluxe menu in game (it isn't obvious),
// OK starts the game. Returns true once OK is pressed. (LAS Recomp asked "authentic 16:9 or unlocked?" first; the
// Aspect ratio setting only matters on windows wider than 16:9, so that isn't asked.)
static bool g_tip_test;  // (LARECOMP_LAUNCHER_SHOT=<frame>:tip)
static bool g_update_test;  // (LARECOMP_LAUNCHER_SHOT=<frame>:update)
static float layout_scale(ImVec2 ds) { return fminf(ds.y / 720.0f, ds.x / 1100.0f); }  // (1 at 1280 x 720)
// A popup's heading (Inter Bold; in Settings, the menu's yellow lettering) and the room it takes
static void popup_heading(const char *t, float size) {
    if (look::active) {
        float px = 27 * look::k, wrap = ImGui::GetContentRegionAvail().x;
        ImVec2 z = look::measure(px, t, wrap);
        look::draw_text(ImGui::GetWindowDrawList(), px, ImGui::GetCursorScreenPos(), look::u32(look::yellow), t, wrap);
        ImGui::Dummy(ImVec2(wrap, z.y + 6 * look::k));
        return;
    }
    ImVec2 p = ImGui::GetCursorScreenPos();
    float wrap = ImGui::GetContentRegionAvail().x;
    ImVec2 z = clean::measure(clean::f_bold, size, t, wrap);
    clean::draw_text(ImGui::GetWindowDrawList(), clean::f_bold, size, p, clean::u32(clean::text), t, wrap);
    ImGui::Dummy(ImVec2(wrap, z.y + size * 0.4f));
}
// A popup's button: the start screen's, or in Settings the menu's (green when it's the one that acts)
static bool popup_button(const char *id, const char *label, ImVec2 size, clean::Kind kind, float s, clean::Icon ic = clean::I_NONE) {
    if (!look::active) return clean::button(id, label, ImGui::GetCursorScreenPos(), size, kind, s, ic);
    bool hot = kind == clean::PRIMARY || kind == clean::DANGER_SOLID;
    if (hot) ImGui::PushStyleColor(ImGuiCol_Button, look::green), ImGui::PushStyleColor(ImGuiCol_ButtonHovered, look::green_dot);
    ImGui::PushID(id);
    bool r = ImGui::Button(label, size);
    ImGui::PopID();
    if (hot) ImGui::PopStyleColor(2);
    return r;
}
static bool popup_begin(const char *id, float w, float s) {
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x - 48 * s, w * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28 * s, 26 * s));
    bool open = ImGui::BeginPopupModal(id, NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar();
    return open;
}
static bool menu_tip(float) {
    bool go = false;
    float s = layout_scale(ImGui::GetIO().DisplaySize);
    if (popup_begin("##menutip", 520, s)) {
        // both sticks pressed in first (Steam keeps the home button for its overlay), then the home button
        static const char *const home[] = {"Home button", "Xbox button", "PlayStation button"};  // (bind_label_family)
        static const char *const sticks[] = {"both sticks pressed in", "LS + RS pressed in", "L3 + R3"};
        popup_heading("Reluxe has its own menu", 21 * s);
        ImGui::PushTextWrapPos(0);
        ImGui::PushStyleColor(ImGuiCol_Text, clean::text_dim);
        ImGui::TextUnformatted("Picture, sound, controls, mods and more.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        int fam = bind_label_family() % 3;
        ImGui::Text("Open it in game with F1, or on a controller with %s (or the %s).", sticks[fam], home[fam]);
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 12 * s));
        float bw = 150 * s;
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 28 * s - bw);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (clean::button("ok", "Play", ImGui::GetCursorScreenPos(), ImVec2(bw, 42 * s), clean::PRIMARY, s, clean::I_PLAY) ||
            ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown)) {
            g_settings.menu_tip_seen = true;
            settings_save();
            ImGui::CloseCurrentPopup();
            go = true;
        }
        ImGui::EndPopup();
    }
    return go;
}

// The start screen's UPDATE item (issue #36, runtime/update.c): what's new, then Update now (installed here, then
// restarted) or, where this copy can't install it, the release page
static void update_popup(float) {
    float s = layout_scale(ImGui::GetIO().DisplaySize);
    if (!popup_begin("##update", 580, s)) return;
    UpdateInfo u;
    char msg[300];
    int st = update_state(&u, NULL, msg, sizeof msg);
    char head[96];
    snprintf(head, sizeof head, "Reluxe %s", u.tag[0] == 'v' ? u.tag + 1 : u.tag);
    popup_heading(head, 21 * s);
    ImGui::PushTextWrapPos(0);
    if (u.name[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, clean::text_dim);
        ImGui::TextUnformatted(u.name);
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    if (st == UPD_FAILED) {
        ImGui::TextColored(clean::warn, "%s", msg);
        ImGui::TextDisabled("Reluxe is as it was. The release page has the download.");
    } else {
        for (int i = 0; i < u.nnews; i++) {
            ImGui::Bullet();
            ImGui::TextWrapped("%s", u.news[i]);
        }
        ImGui::Spacing();
        ImGui::TextDisabled(u.installs ? "Your game files, saves and settings stay. Reluxe restarts by itself."
                                       : "Download it from the release page (this copy can't update itself).");
    }
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 12 * s));
    float bh = 42 * s, gap = 10 * s;
    bool install = st == UPD_AVAILABLE && u.installs;
    const char *page = u.installs && st != UPD_FAILED ? "Release notes" : "Open the release page";
    float w_inst = 150 * s, w_page = clean::measure(clean::f_semibold, 15 * s, page).x + 40 * s, w_not = 110 * s;
    float total = (install ? w_inst + gap : 0) + w_page + gap + w_not;
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 28 * s - total);
    if (install) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (clean::button("now", "Update now", ImGui::GetCursorScreenPos(), ImVec2(w_inst, bh), clean::PRIMARY, s, clean::I_DOWNLOAD))
            update_install_start(), ImGui::CloseCurrentPopup();
        ImGui::SameLine(0, gap);
    }
    if (clean::button("page", page, ImGui::GetCursorScreenPos(), ImVec2(w_page, bh), clean::SECONDARY, s)) SDL_OpenURL(u.page);
    ImGui::SameLine(0, gap);
    if (clean::button("not", "Not now", ImGui::GetCursorScreenPos(), ImVec2(w_not, bh), clean::GHOST, s) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// Controllers, as in the in-game menu (runtime/ui/menu.mm): read straight from SDL; A confirms, B goes back (the face
// buttons as the Face buttons setting has them: bind_face_label); d-pad / left stick move.
// (ImGui's own SDL gamepad handling is switched off: it used the Xbox layout and, per the user, didn't work on the
// start screen.)
static ImGuiKey launcher_pad_key(SDL_JoystickID which, Uint8 b) {
    switch (bind_face_label(which, b)) {
    case BIND_A: return ImGuiKey_GamepadFaceDown;   // activate
    case BIND_B: return ImGuiKey_GamepadFaceRight;  // back
    case BIND_X: return ImGuiKey_GamepadFaceUp;
    case BIND_Y: return ImGuiKey_GamepadR3;  // (not FaceLeft: ImGui's window-switching key - menu.mm key_from_pad)
    default: break;
    }
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

static void launcher_pad_open_all(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; i++) SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
}

// true when the event was a controller event (handled here)
static bool launcher_pad_event(const SDL_Event &e) {
    ImGuiIO &io = ImGui::GetIO();
    switch (e.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        SDL_OpenGamepad(e.gdevice.which);
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        ImGuiKey k = launcher_pad_key(e.gbutton.which, e.gbutton.button);
        // (ImGui takes the first A as "show the cursor" while it's hidden - its focus set from code, as on Play when
        // the screen opens: shown first, so that A plays at once and the cursor's ring is there)
        if (k != ImGuiKey_None && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) ImGui::SetNavCursorVisible(true);
        if (k != ImGuiKey_None) io.AddKeyEvent(k, e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {  // (Settings names its buttons)
            SDL_GamepadType t = SDL_GetGamepadTypeForID(e.gbutton.which);
            g_icons = t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5 ? ICONS_PLAYSTATION
                    : t >= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO && t <= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR ? ICONS_SWITCH
                    : ICONS_XBOX;
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        float v = e.gaxis.value / 32767.0f;
        // the left stick also works as the d-pad (ImGui moves between items with the d-pad only; the stick scrolls):
        // pressed past half way, released under 0.3
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            static bool held[4];  // left, right, up, down
            bool x = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
            int neg = x ? 0 : 2, pos = neg + 1;
            const ImGuiKey keys[4] = {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadUp,
                                      ImGuiKey_GamepadDpadDown};
            for (int i : {neg, pos}) {
                float m = i == neg ? -v : v;
                bool now = held[i] ? m > 0.3f : m > 0.5f;
                if (now != held[i]) { held[i] = now; io.AddKeyEvent(keys[i], now); }
            }
        }
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, v < -0.3f, v < -0.3f ? -v : 0);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, v > 0.3f, v > 0.3f ? v : 0);
        } else if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, v < -0.3f, v < -0.3f ? -v : 0);
            io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, v > 0.3f, v > 0.3f ? v : 0);
        }
        return true;
    }
    default: return false;
    }
}

// Returns when PLAY is chosen; QUIT exits.
// Settings' first tab, on the start screen only: the extracted game files (size, delete) and the user's own Switch
// fonts (import / back to the substitute)
// Open a folder in Finder / Explorer (relative paths are in the data root, the working directory)
static void reveal_folder(const std::string &dir) {
    std::string path = dir;
    bool abs = !path.empty() && (path[0] == '/' || path[0] == '\\' || (path.size() > 1 && path[1] == ':'));
    if (!abs) path = std::string(rt_data_root()) + "/" + path;
    std::string url = "file://";
    if (path[0] != '/') url += "/";  // (Windows: file:///C:/...)
    for (char ch : path) {
        if (ch == '\\') ch = '/';
        if (ch == ' ') url += "%20";
        else if (ch == '%') url += "%25";
        else if (ch == '#') url += "%23";
        else url += ch;
    }
    SDL_OpenURL(url.c_str());
}

static SDL_Window *g_launcher_win;
static bool g_files_deleted;  // set here: the start screen goes back to setting the game files up
// Prelaunch, "Saves": where Reluxe's save is, and a save imported from a Switch emulator or a folder
// (runtime/saveimport.c) - the current one moved aside as a backup, listed with the others to go back to.
// LARECOMP_LAUNCHER_SHOT=<frame>:askimport (test): the list; :askimport<n> the question for its n-th; :import<n> that
// one imported, as if Import was chosen.
static std::string g_save_pick;  // (the folder dialog's pick: SDL calls back on any thread - under g_lock)
static void SDLCALL picked_save_folder(void *, const char *const *files, int) {
    if (!files) {  // (didn't open: the log says why - issue #4)
        const char *why = SDL_GetError();
        fprintf(stderr, "[launcher] the save folder picker didn't open: %s\n", why && *why ? why : "no reason given");
        return;
    }
    if (!files[0]) return;
    pthread_mutex_lock(&g_lock);
    g_save_pick = files[0];
    pthread_mutex_unlock(&g_lock);
}

static std::string when(long long t) {  // "Feb 6, 2026, 23:00"
    time_t tt = (time_t)t;
    struct tm *tm = localtime(&tt);
    char b[64];
    if (!tm || !strftime(b, sizeof b, "%b %d, %Y, %H:%M", tm)) return "?";
    if (b[4] == '0') memmove(b + 4, b + 5, strlen(b + 5) + 1);  // (Feb 6, not Feb 06)
    return b;
}

static std::string save_label(const FoundSave &s) {  // "Eden (joe) - Feb 6, 2026, 23:00 - 266 KB"
    std::string l = !strcmp(s.from, "Backup") ? "Your save before an import" : s.from;
    if (s.user[0]) l += std::string(" (") + s.user + ")";
    char sz[32];
    snprintf(sz, sizeof sz, "%.0f KB", s.bytes / 1024.0 < 1 ? 1 : s.bytes / 1024.0);
    return l + " - " + when(s.mtime) + " - " + sz;
}

static bool own_save(void) {  // (Reluxe has a save: what an import moves aside)
    std::string d = std::string(saves_dir()) + "/save_0";
    DIR *dir = opendir(d.c_str());
    bool any = false;
    struct dirent *e;
    while (dir && !any && (e = readdir(dir))) any = e->d_name[0] != '.';
    if (dir) closedir(dir);
    return any;
}

static void saves_section(float sc) {
    static FoundSave found[24], chosen;
    static int nfound;
    static std::string result;
    static bool result_failed, ask, has_own;
    static const char *shot = getenv("LARECOMP_LAUNCHER_SHOT") ? strchr(getenv("LARECOMP_LAUNCHER_SHOT"), ':') : NULL;
    static bool shot_list = shot && !strcmp(shot, ":askimport");
    static int shot_ask = shot && !strncmp(shot, ":askimport", 10) && shot[10] ? atoi(shot + 10) + 1 : 0;
    static int shot_import = shot && !strncmp(shot, ":import", 7) ? atoi(shot + 7) + 1 : 0;
    auto do_import = [&] {
        char backup[1200], msg[600];
        bool ok = saves_import(&chosen, backup, sizeof backup, msg, sizeof msg);
        result = msg, result_failed = !ok;
        if (ok) recomp_saves_retry();  // (save sync, when on: asks the server again - the imported save goes up)
        if (ok && backup[0]) {
            const char *base = strrchr(backup, '/');
            result += std::string(" The save you had is kept (") + (base ? base + 1 : backup) +
                      "): Import a save lists it as \"Your save before an import\".";
        }
    };
    if (opt_action("Save folder", saves_dir(), "Where Reluxe keeps your save: opens it.", false)) {
        mkdir("user", 0755), mkdir((std::string("user/") + title_now()->key).c_str(), 0755), mkdir(saves_dir(), 0755);
        reveal_folder(saves_dir());
    }
    if (opt_action("Import a save", "", "From Ryujinx, yuzu, suyu, Sudachi, Citron, Eden or torzu, or a folder you choose. The "
                   "save you have is kept as a copy first.", false) || shot_list || shot_ask || shot_import) {
        nfound = saves_find(found, 24);
        if (shot_ask || shot_import) {  // (test: the n-th found)
            int k = (shot_ask ? shot_ask : shot_import) - 1;
            if (k < nfound) {
                chosen = found[k], has_own = own_save();
                if (shot_import) do_import();
                else ask = true;
            }
        } else {
            ImGui::OpenPopup("##importsave");
        }
        shot_list = false, shot_ask = shot_import = 0;
    }
    {   // a folder picked (Choose a folder): its save, then the question
        pthread_mutex_lock(&g_lock);
        std::string pick = g_save_pick;
        g_save_pick.clear();
        pthread_mutex_unlock(&g_lock);
        if (!pick.empty()) {
            if (saves_from_folder(pick.c_str(), &chosen)) ask = true, has_own = own_save();
            else result = std::string("No ") + title_now()->name + " save in " + pick + ".", result_failed = true;
        }
    }
    if (!result.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(result_failed ? theme::warn : theme::accent, "%s", result.c_str());
        ImGui::PopTextWrapPos();
    }
    ImVec2 vs = ImGui::GetMainViewport()->Size;
    ImGui::SetNextWindowSizeConstraints(ImVec2(fminf(760 * sc, vs.x * 0.9f), 0), ImVec2(vs.x * 0.9f, vs.y * 0.85f));
    if (ImGui::BeginPopupModal("##importsave", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        popup_heading("Import a save", 20 * layout_scale(ImGui::GetIO().DisplaySize));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + fminf(760 * sc, vs.x * 0.85f));
        if (!nfound)
            ImGui::TextDisabled("No %s saves found in Ryujinx, yuzu, suyu, Sudachi, Citron, Eden or torzu.", title_now()->name);
        else
            ImGui::TextDisabled("%s saves found on this computer, latest first:", title_now()->name);
        ImGui::Spacing();
        for (int i = 0; i < nfound; i++) {
            ImGui::PushID(i);
            if (ImGui::Selectable(save_label(found[i]).c_str())) {
                chosen = found[i], ask = true, has_own = own_save();
                ImGui::CloseCurrentPopup();
            }
            if (i == 0) ImGui::SetItemDefaultFocus();
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) ImGui::SetItemTooltip("%s", found[i].dir);
            ImGui::PopID();
        }
        ImGui::Spacing();
        ImGui::TextDisabled("From a Switch (a save backup, such as JKSV's) or a portable emulator: choose its folder.");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (ImGui::Button("Choose a folder...", ImVec2(260 * sc, 0))) {
            SDL_ShowOpenFolderDialog(picked_save_folder, NULL, g_launcher_win, NULL, false);
            ImGui::CloseCurrentPopup();
        }
        if (!nfound) ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(220 * sc, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ask) ImGui::OpenPopup("##importask"), ask = false;
    if (ImGui::BeginPopupModal("##importask", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::PushFont(g_font_menu);
        ImGui::TextColored(theme::warn, "Import this save?");
        ImGui::PopFont();
        ImGui::Text("%s", save_label(chosen).c_str());
        ImGui::TextDisabled("%s", chosen.dir);
        ImGui::Spacing();
        if (has_own) {
            ImGui::Text("It replaces Reluxe's save - every slot in it.");
            ImGui::TextDisabled("Yours is kept: moved aside, and listed under Import a save to go back to.");
        } else {
            ImGui::Text("Reluxe has no save yet: this becomes it.");
        }
        ImGui::Spacing();
        if (ImGui::Button("Import", ImVec2(220 * sc, 0))) {
            do_import();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("Cancel", ImVec2(220 * sc, 0)) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// Save sync (runtime/save_sync.c; nothing of it shows unless it's on - user/save_server.json): the save server's latest
// answer, under Settings > Prelaunch. When this device's save and the server's both changed, the main page asks which
// to keep as well (sync_popup); each answer asks first, as Delete game files does.
static const char *sync_word(const RecompSavesStatus &st) {  // (the main page's status line)
    switch (st.phase) {
    case RECOMP_SAVES_CHECKING: return "asking the server...";
    case RECOMP_SAVES_SYNCED: return "up to date";
    case RECOMP_SAVES_UPLOADING: return "uploading...";
    case RECOMP_SAVES_DOWNLOADING: return "downloading the server's save...";
    case RECOMP_SAVES_CONFLICT: return "two different saves - choose one";
    case RECOMP_SAVES_OFFLINE: return "the server isn't reachable";
    default: return "failed (Settings > Prelaunch)";
    }
}

static void sync_sides(const RecompSavesStatus &st) {  // a conflict's two saves
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(theme::warn, "%s", st.text);
    ImGui::Text("This device's save: last changed %s", st.local_when[0] ? st.local_when : "(unknown)");
    ImGui::Text("The server's save: from %s at %s%s%s", st.server_device[0] ? st.server_device : "another device",
                st.server_when, st.server_note[0] ? ", in " : "", st.server_note);
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
}

static int g_sync_ask;  // the answer being asked about: 1 keep this device's save, 2 use the server's
static void sync_answers(float sc) {
    if (ImGui::Button("Keep this device's save")) g_sync_ask = 1, ImGui::OpenPopup("##syncask");
    ImGui::SameLine();
    if (ImGui::Button("Use the server's save")) g_sync_ask = 2, ImGui::OpenPopup("##syncask");
    if (ImGui::BeginPopupModal("##syncask", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        bool keep = g_sync_ask == 1;
        ImGui::PushFont(g_font_menu);
        ImGui::TextColored(theme::warn, "%s", keep ? "Keep this device's save?" : "Use the server's save?");
        ImGui::PopFont();
        ImGui::TextUnformatted(keep ? "It goes up to the server, and your other devices get it at their next start."
                                    : "It replaces this device's save before the game starts.");
        ImGui::TextDisabled("%s", keep ? "The server keeps the other save in its history."
                                       : "This device's save is kept as a copy in user/save-sync/backups.");
        ImGui::Spacing();
        if (ImGui::Button(keep ? "Keep this device's" : "Use the server's", ImVec2(300 * sc, 0))) {
            if (keep) recomp_saves_keep_local();
            else recomp_saves_use_server();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        bool cancel = ImGui::Button("Cancel", ImVec2(220 * sc, 0));
        ImGui::SetItemDefaultFocus();  // (Cancel: a second A press decides nothing)
        if (cancel || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

static void sync_section(float sc) {  // Settings > Prelaunch
    RecompSavesStatus st;
    recomp_saves_status(&st);
    if (st.phase == RECOMP_SAVES_CONFLICT) {
        sync_sides(st);
        sync_answers(sc);
        return;
    }
    bool down = st.phase == RECOMP_SAVES_OFFLINE || st.phase == RECOMP_SAVES_FAILED;
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(down ? theme::warn : theme::text_dim, "%s", st.text);
    ImGui::PopTextWrapPos();
    if (down && recomp_saves_active() && ImGui::Button("Try again")) recomp_saves_retry();  // (not for an unreadable save_server.json)
}

// The main page: the server's answer is that both saves changed - which to keep, before PLAY (asked once for each
// newest save of the server's; Decide later leaves it in Settings > Prelaunch)
static bool g_sync_closed;
static void sync_popup(float s) {
    RecompSavesStatus st;
    recomp_saves_status(&st);
    static int asked_rev = -1;
    if (st.phase == RECOMP_SAVES_CONFLICT && !st.booted && st.server_rev != asked_rev &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        asked_rev = st.server_rev;
        ImGui::OpenPopup("##syncconflict");
    }
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x * 0.85f, 900 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::panel);
    bool open = ImGui::BeginPopupModal("##syncconflict", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (!open) return;
    bool asking = ImGui::IsPopupOpen("##syncask");  // (B / Esc is that question's: Cancel)
    ImGui::SetWindowFontScale(1.15f);
    ImGui::PushFont(g_font_menu);
    ImGui::TextColored(theme::heading, "Save sync: which save?");
    ImGui::PopFont();
    sync_sides(st);
    sync_answers(s);
    ImGui::SameLine();
    bool later = ImGui::Button("Decide later");
    ImGui::SetItemDefaultFocus();  // (a stray A press decides nothing)
    if (later || st.phase != RECOMP_SAVES_CONFLICT ||
        (!asking && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))))
        ImGui::CloseCurrentPopup(), g_sync_closed = true;  // (the controller's cursor back on PLAY)
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Decide later: Play uses this device's save, and nothing goes up to the server until you choose "
                        "(Settings > Prelaunch > Save sync).");
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

// Settings > Prelaunch (the start screen's only): Reluxe's copy of the game files, the saves, save sync, updates, about -
// rows as the other pages (option_rows.h)
static void prelaunch_tab(float sc) {
    opt_begin("##prelaunch", sc);
    opt_section("Game files");  // (the game picked on the main page)
    static double gb = -1;
    static int gb_of = -1;
    if (gb < 0 || gb_of != title_index()) gb = rt_game_files_size(g_root.c_str()) / 1e9, gb_of = title_index();
    char gbs[48];
    snprintf(gbs, sizeof gbs, "%.1f GB", gb);
#ifdef _WIN32
    const char *show = "Show in Explorer";
#elif defined(__linux__)
    const char *show = "Open folder";
#else
    const char *show = "Show in Finder";
#endif
    if (opt_action(show, "", "Opens the folder with Reluxe's copy of the game files.", false)) reveal_folder(g_root);
    static bool shot_del = getenv("LARECOMP_LAUNCHER_SHOT") && strstr(getenv("LARECOMP_LAUNCHER_SHOT"), ":askdelete");
    if (opt_action("Delete game files", gbs, "Frees the space Reluxe's copy of the game files takes. Saves and settings are "
                   "kept, and your own game files aren't touched: you can set the game up again from them.", false) || shot_del)
        ImGui::OpenPopup("##delfiles"), shot_del = false;  // (test: :askdelete)
    {
        float s = layout_scale(ImGui::GetIO().DisplaySize);
        if (popup_begin("##delfiles", 520, s)) {
            popup_heading("Delete the game files?", 20 * s);
            ImGui::PushTextWrapPos(0);
            ImGui::Text("This deletes Reluxe's copy of the game files (%.1f GB).", gb);
            ImGui::TextDisabled("Saves and settings are kept. Your own game files aren't touched.");
            if (rt_dev_mode()) {  // (a source checkout: the files are the project's own extracted/)
                bool abs = !g_root.empty() && (g_root[0] == '/' || (g_root.size() > 1 && g_root[1] == ':'));
                std::string where = abs ? g_root : std::string(rt_data_root()) + "/" + g_root;
                ImGui::TextColored(clean::warn, "Dev checkout: this is %s", where.c_str());
            }
            ImGui::PopTextWrapPos();
            ImGui::Dummy(ImVec2(0, 12 * s));
            float bw = 130 * s, bh = 42 * s, gap = 10 * s;
            ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 28 * s - bw * 2 - gap);
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();  // (Cancel: a stray A press deletes nothing)
            bool cancel = popup_button("cancel", "Cancel", ImVec2(bw, bh), clean::SECONDARY, s);
            ImGui::SameLine(0, gap);
            if (popup_button("delete", "Delete", ImVec2(bw, bh), clean::DANGER_SOLID, s, clean::I_TRASH)) {
                bool ok = rt_remove_game_files(g_root.c_str());  // (runtime/paths.c: only what the extraction made)
                set_job(ok ? "Game files deleted." : "Could not delete the game files (not in Reluxe's data folder?).", !ok);
                g_files_deleted = true, gb = -1;
                ImGui::CloseCurrentPopup();
            }
            if (cancel || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    {
        bool on = g_settings.setup_all_cores;
        if (opt_toggle("Use all processor cores to set up", &on, true, "Setup finishes sooner. Turn it off if setup fails, or "
                       "your PC freezes or restarts during it."))
            g_settings.setup_all_cores = on, settings_save();
    }
    opt_section("Saves");
    saves_section(sc);
    {
        RecompSavesStatus st;
        recomp_saves_status(&st);
        if (st.phase != RECOMP_SAVES_OFF) {
            opt_section("Save sync");
            sync_section(sc);
        }
    }
    opt_section("Updates");  // (runtime/update.c)
    {
        UpdateInfo u;
        char msg[300];
        int st = update_state(&u, NULL, msg, sizeof msg);
        bool on = g_settings.check_updates;
        if (opt_toggle("Check for updates when Reluxe starts", &on, true, "Asks GitHub for the latest release; nothing else is sent.")) {
            g_settings.check_updates = on;
            settings_save();
            if (on) update_check_start(false);
        }
        std::string state = st == UPD_CHECKING ? "Checking..." : st == UPD_AVAILABLE ? tag_label(u.tag) + " is out"
                            : st == UPD_NONE && u.tag[0] ? "Up to date" : st == UPD_FAILED ? "Couldn't check" : "";
        std::string d = st == UPD_NONE && u.tag[0] ? "Reluxe is up to date: the latest is " + tag_label(u.tag) + "."
                        : st == UPD_FAILED ? std::string(msg) : st == UPD_AVAILABLE ? std::string(u.name) : "Asks GitHub now.";
        bool busy = st == UPD_CHECKING || st == UPD_DOWNLOADING || st == UPD_INSTALLING;
        if (busy) opt_disable_next();
        if (opt_action("Check now", state.c_str(), d.c_str(), false) && !busy) update_check_start(true);
        if (st == UPD_AVAILABLE &&
            opt_action(u.installs ? "Update now" : "Open the download page", tag_label(u.tag).c_str(),
                       u.installs ? "Downloads and installs it here: your game files, saves and settings stay, and Reluxe "
                                    "restarts by itself." : "This copy can't update itself: the release page has the download.", false)) {
            if (u.installs) update_install_start();
            else SDL_OpenURL(u.page);
        }
    }
    opt_section("About");
    char about[200];
    snprintf(about, sizeof about, "Reluxe %s", &LARECOMP_VERSION[1]);
    opt_action(about, "", "New Super Mario Bros. U Deluxe, recompiled to run natively on this computer - built from your own "
               "copy of the game (Nintendo Switch, v1.0.0); nothing of the game is included.", false);
    opt_end();
}

static void progress_panel(ImVec2 ds, float, const char *title, const char *line, const char *const *notes, int nnotes,
                           float f);

// "Loading shaders": the shader pre-load (runtime/nvn/vulkan/exec.c vk_preload_start) PLAY waits for - every shader seen
// in an earlier session and the shipped list's, built before the game starts so none hitches or pops in on its first
// draw. done of total; first the shipped list's programs looked for in the game files.
static void shaders_panel(ImVec2 ds, int done, int total) {
    char line[160];
    int sdone, stotal;
    vk_preload_seed_progress(&sdone, &stotal);
    if (total) snprintf(line, sizeof line, "%d of %d   %d%%", done, total, (int)(100.0 * done / total));
    else if (stotal) snprintf(line, sizeof line, "Finding the game's shaders: %d of %d", sdone, stotal);
    else snprintf(line, sizeof line, "Reading the shader record...");
    const char *notes[] = {"Every shader you've seen before and the ones Reluxe knows the game uses, so nothing hitches or "
                           "pops in when it first appears.", "The game starts when they're done."};
    progress_panel(ds, ds.y / 1080.0f, "Loading shaders", line, notes, 2, total ? (float)done / total : 0);
}

// Everything dimmed, a card in front: a title, a progress bar (f: 0..1), a line under it and notes under that
static void progress_panel(ImVec2 ds, float, const char *title, const char *line, const char *const *notes, int nnotes,
                           float f) {
    float s = layout_scale(ds);
    ImDrawList *fg = ImGui::GetForegroundDrawList();
    ImVec2 o = ImGui::GetMainViewport()->Pos;
    fg->AddRectFilled(o, ImVec2(o.x + ds.x, o.y + ds.y), IM_COL32(0, 0, 0, 165));
    float pw = fminf(ds.x - 48 * s, 560 * s), in = 28 * s, tw = pw - 2 * in, tfs = 20 * s, lfs = 14.5f * s, nfs = 13 * s;
    float nh = 0;
    for (int i = 0; i < nnotes; i++) nh += clean::measure(clean::f_regular, nfs, notes[i], tw).y + 4 * s;
    float ph = in + tfs * 1.25f + 20 * s + 8 * s + 16 * s + lfs * 1.25f + (nnotes ? 10 * s + nh : 0) + in;
    ImVec2 a(o.x + (ds.x - pw) * 0.5f, o.y + (ds.y - ph) * 0.5f), b(a.x + pw, a.y + ph);
    clean::card(fg, a, b, s);
    float x = a.x + in, y = a.y + in;
    clean::draw_text(fg, clean::f_bold, tfs, ImVec2(x, y), clean::u32(clean::text), title);
    y += tfs * 1.25f + 20 * s;
    clean::progress(fg, ImVec2(x, y), ImVec2(b.x - in, y + 8 * s), f, s);
    y += 8 * s + 16 * s;
    clean::draw_text(fg, clean::f_regular, lfs, ImVec2(x, y), clean::u32(clean::text), line, tw);
    y += lfs * 1.25f + 10 * s;
    for (int i = 0; i < nnotes; i++) {
        clean::draw_text(fg, clean::f_regular, nfs, ImVec2(x, y), clean::u32(clean::text_dim), notes[i], tw);
        y += clean::measure(clean::f_regular, nfs, notes[i], tw).y + 4 * s;
    }
}

// ------------------------------------------------------------------ the start screen's own pieces (clean_ui.h)
// The picture in the middle: Reluxe's icon (docs/icon/icon_1024.png, shipped as icon.png), made smaller by halves
// (2 x 2 averaged) to the first size at least as big as it's drawn; a soft round light for behind it
static uint64_t g_hero_tex, g_glow_tex;
static int g_hero_px;
extern "C" uint64_t vk_imgui_texture_rgba(const void *rgba, int w, int h);  // runtime/nvn/vulkan/imgui_glue.cpp
extern "C" void vk_imgui_texture_free(uint64_t id);
static void hero_load(int want) {
    static bool tried;
    if ((g_hero_tex && (g_hero_px >= want || g_hero_px >= 1024)) || (tried && !g_hero_tex)) return;
    tried = true;
    char p[1100];
    if (!rt_resource("icon.png", "docs/icon/icon_1024.png", p, sizeof p)) return;
    SDL_Surface *s0 = SDL_LoadPNG(p);
    SDL_Surface *sf = s0 ? SDL_ConvertSurface(s0, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (s0) SDL_DestroySurface(s0);
    if (!sf) return;
    int w = sf->w, h = sf->h;
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (int y = 0; y < h; y++) memcpy(&px[(size_t)y * w * 4], (const uint8_t *)sf->pixels + (size_t)y * sf->pitch, (size_t)w * 4);
    SDL_DestroySurface(sf);
    while (w / 2 >= want && h / 2 >= want && !(w & 1) && !(h & 1)) {  // (each pixel: its four, weighed by how opaque)
        int nw = w / 2, nh = h / 2;
        std::vector<uint8_t> q((size_t)nw * nh * 4);
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                float c[4] = {0, 0, 0, 0};
                for (int k = 0; k < 4; k++) {
                    const uint8_t *o = &px[((size_t)(y * 2 + k / 2) * w + (x * 2 + k % 2)) * 4];
                    float al = o[3] / 255.0f;
                    c[0] += o[0] * al, c[1] += o[1] * al, c[2] += o[2] * al, c[3] += al;
                }
                uint8_t *d = &q[((size_t)y * nw + x) * 4];
                for (int i = 0; i < 3; i++) d[i] = c[3] > 0 ? (uint8_t)(c[i] / c[3] + 0.5f) : 0;
                d[3] = (uint8_t)(c[3] / 4 * 255 + 0.5f);
            }
        px.swap(q), w = nw, h = nh;
    }
    if (g_hero_tex) vk_imgui_texture_free(g_hero_tex);
    g_hero_tex = vk_imgui_texture_rgba(px.data(), w, h), g_hero_px = w;
}
static void glow_load(void) {  // (the gold and how faint it is in the texture, with a grain of noise: no rings)
    if (g_glow_tex) return;
    const int n = 256;
    std::vector<uint8_t> px((size_t)n * n * 4);
    uint32_t seed = 0x9E3779B9u;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            float dx = (x + 0.5f) / n * 2 - 1, dy = (y + 0.5f) / n * 2 - 1, r = sqrtf(dx * dx + dy * dy);
            seed = seed * 1664525u + 1013904223u;
            float noise = ((seed >> 8) & 0xFFFF) / 65535.0f - 0.5f;
            float a = (r >= 1 ? 0 : powf(1 - r, 2.4f)) * 0.11f * 255 + noise;
            uint8_t *o = &px[((size_t)y * n + x) * 4];
            o[0] = 249, o[1] = 188, o[2] = 27, o[3] = (uint8_t)(a < 0 ? 0 : a > 255 ? 255 : a + 0.5f);
        }
    g_glow_tex = vk_imgui_texture_rgba(px.data(), n, n);
}
static void hero_free(void) {
    if (g_hero_tex) vk_imgui_texture_free(g_hero_tex);
    if (g_glow_tex) vk_imgui_texture_free(g_glow_tex);
    g_hero_tex = g_glow_tex = 0, g_hero_px = 0;
}
// The window behind it all: flat, and a faint warm light where the picture is (r 0: none)
static void clean_backdrop(ImDrawList *dl, ImVec2 ds, ImVec2 at, float r) {
    ImVec2 o = ImGui::GetMainViewport()->Pos;
    dl->AddRectFilled(o, ImVec2(o.x + ds.x, o.y + ds.y), clean::u32(clean::bg));
    if (g_glow_tex && r > 0)
        dl->AddImage((ImTextureID)g_glow_tex, ImVec2(at.x - r, at.y - r), ImVec2(at.x + r, at.y + r), ImVec2(0, 0),
                     ImVec2(1, 1), IM_COL32(255, 255, 255, 255));
}
// Reluxe's icon and name, at the top left
static void brand(ImDrawList *dl, ImVec2 p, float s) {
    float z = 30 * s, fs = 17 * s;
    if (g_hero_tex) dl->AddImage((ImTextureID)g_hero_tex, p, ImVec2(p.x + z, p.y + z));
    ImVec2 tz = clean::measure(clean::f_bold, fs, "Reluxe");
    clean::draw_text(dl, clean::f_bold, fs, ImVec2(p.x + z + 10 * s, p.y + (z - tz.y) * 0.5f), clean::u32(clean::text), "Reluxe");
}
// Setup's steps along the top: the game files, setting up, playing (at: the one now)
static void stepper(ImDrawList *dl, float cx, float y, int at, float s) {
    static const char *const names[] = {"Game files", "Set up", "Play"};
    float fs = 14 * s, dz = 22 * s, gap = 16 * s, pad = 7 * s, iw[3], w = pad * 2 + gap * 2 + 8 * s;
    for (int i = 0; i < 3; i++) iw[i] = dz + 12 * s + clean::measure(clean::f_semibold, fs, names[i]).x, w += iw[i];
    ImVec2 a(cx - w * 0.5f, y), b(cx + w * 0.5f, y + dz + pad * 2);
    float r = (b.y - a.y) * 0.5f;
    dl->AddRectFilled(a, b, clean::u32(clean::surface), r);
    dl->AddRect(a, b, clean::u32(clean::border), r, 0, fmaxf(1.0f, s));
    float x = a.x + pad;
    for (int i = 0; i < 3; i++) {
        bool on = i == at, done = i < at;
        if (on) dl->AddRectFilled(ImVec2(x - 3 * s, a.y + 3 * s), ImVec2(x + iw[i] + 10 * s, b.y - 3 * s), clean::u32(clean::surface_hi), r - 3 * s);
        ImVec2 c(x + dz * 0.5f + 1 * s, (a.y + b.y) * 0.5f);
        dl->AddCircleFilled(c, dz * 0.5f, clean::u32(on ? clean::accent : done ? clean::good : clean::border), 24);
        if (done) clean::icon(dl, clean::I_CHECK, c, dz * 0.85f, IM_COL32(255, 255, 255, 255));
        else {
            char n[4];
            snprintf(n, sizeof n, "%d", i + 1);
            ImVec2 nz = clean::measure(clean::f_semibold, fs * 0.9f, n);
            clean::draw_text(dl, clean::f_semibold, fs * 0.9f, ImVec2(c.x - nz.x * 0.5f, c.y - nz.y * 0.5f),
                        clean::u32(on ? clean::text : clean::text_dim), n);
        }
        ImVec2 tz = clean::measure(clean::f_semibold, fs, names[i]);
        clean::draw_text(dl, clean::f_semibold, fs, ImVec2(x + dz + 10 * s, c.y - tz.y * 0.5f),
                    clean::u32(on ? clean::text : clean::text_dim), names[i]);
        x += iw[i] + gap;
    }
}
// A row of the game-files page: a card with an icon, a name and a line under it (ok: a green check before the line,
// which is then in the text's color), and a button on the right. Returns true when the button is pressed.
static bool file_row(const char *id, clean::Icon ic, const char *name, const std::string &line, bool ok, const char *btn,
                     ImVec2 a, float w, float s, bool enabled, bool focus, clean::Kind kind = clean::SECONDARY) {
    float h = 68 * s, bw = 120 * s, bh = 38 * s;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 b(a.x + w, a.y + h);
    clean::card(dl, a, b, s);
    float iz = 24 * s, tx = a.x + 20 * s + iz + 16 * s;
    clean::icon(dl, ic, ImVec2(a.x + 20 * s + iz * 0.5f, a.y + h * 0.5f), iz, clean::u32(clean::text_dim));
    clean::draw_text(dl, clean::f_semibold, 15 * s, ImVec2(tx, a.y + 14 * s), clean::u32(clean::text), name);
    float lx = tx, lw = b.x - 20 * s - bw - 16 * s - tx;
    if (ok) clean::icon(dl, clean::I_CHECK, ImVec2(lx + 7 * s, a.y + 44 * s), 15 * s, clean::u32(clean::good)), lx += 20 * s, lw -= 20 * s;
    std::string l = clean::fit(clean::f_regular, 13 * s, line, lw);
    clean::draw_text(dl, clean::f_regular, 13 * s, ImVec2(lx, a.y + 36 * s), clean::u32(ok ? clean::text : clean::text_dim), l.c_str());
    if (!btn || !*btn) return false;
    if (focus) ImGui::SetKeyboardFocusHere();
    return clean::button(id, btn, ImVec2(b.x - 20 * s - bw, a.y + (h - bh) * 0.5f), ImVec2(bw, bh), kind, s, clean::I_NONE, enabled);
}
// What setup said last: a failure in a card with a red edge (the headline, what to do next), else a line with a check.
// Returns the y under it.
static float job_card(ImDrawList *dl, ImVec2 a, float w, float s, const std::string &job, const std::string &hint, bool failed) {
    if (!failed) {
        clean::icon(dl, clean::I_CHECK, ImVec2(a.x + 9 * s, a.y + 10 * s), 16 * s, clean::u32(clean::good));
        clean::draw_text(dl, clean::f_semibold, 14 * s, ImVec2(a.x + 26 * s, a.y + 1 * s), clean::u32(clean::text), job.c_str());
        return a.y + 30 * s;
    }
    float in = 18 * s, tx = a.x + in + 30 * s, tw = a.x + w - in - tx;
    ImVec2 hz = clean::measure(clean::f_regular, 13.5f * s, hint.c_str(), tw);
    float h = in + 15 * s * 1.3f + (hint.empty() ? 0 : 6 * s + hz.y) + in;
    ImVec2 b(a.x + w, a.y + h);
    clean::card(dl, a, b, s, ImVec4(clean::bad.x * 0.16f + clean::surface.x * 0.84f, clean::bad.y * 0.16f + clean::surface.y * 0.84f,
                                    clean::bad.z * 0.16f + clean::surface.z * 0.84f, 1), clean::mix(clean::border, clean::bad, 0.55f));
    clean::icon(dl, clean::I_WARN, ImVec2(a.x + in + 10 * s, a.y + in + 9 * s), 20 * s, clean::u32(clean::bad));
    clean::draw_text(dl, clean::f_semibold, 15 * s, ImVec2(tx, a.y + in), clean::u32(clean::text), job.c_str(), tw);
    if (!hint.empty())
        clean::draw_text(dl, clean::f_regular, 13.5f * s, ImVec2(tx, a.y + in + 15 * s * 1.3f + 6 * s), clean::u32(clean::text_dim), hint.c_str(), tw);
    return b.y + 14 * s;
}

// ---- Online co-op (runtime/hle/online.c): a room made or joined with a code, who's in it, and the start. True: back to
// the main page.
static void online_text_row(ImDrawList *dl, ImVec2 a, float w, float h, float s, const char *label) {
    clean::card(dl, a, ImVec2(a.x + w, a.y + h), s);
    ImVec2 z = clean::measure(clean::f_semibold, 15 * s, label);
    clean::draw_text(dl, clean::f_semibold, 15 * s, ImVec2(a.x + 20 * s, a.y + (h - z.y) * 0.5f), clean::u32(clean::text), label);
}
static bool online_page(ImVec2 ds, float s, bool typing) {
    static const ImVec4 k_player[ONLINE_PLAYERS] = {clean::accent, clean::good, ImVec4(0.933f, 0.435f, 0.663f, 1), clean::gold};
    ImDrawList *dl = ImGui::GetWindowDrawList();
    OnlineView v;
    online_view(&v);
    bool in_room = v.phase == ON_ROOM || v.phase == ON_STARTING || v.phase == ON_PLAYING, opening = v.phase == ON_OPENING;
    hero_load((int)(30 * s));  // (the icon beside the name)
    brand(dl, ImVec2(28 * s, 21 * s), s);
    float bz = 36 * s;
    bool back = clean::icon_button("close", clean::I_CLOSE, ImVec2(ds.x - 28 * s - bz, 18 * s), bz, s, in_room || opening ? "Leave" : "Back");
    static int seen_frame = -10, seen_phase = -1, focus_first;  // (the controller's cursor on the page's first button)
    int phase = in_room + (in_room && v.players >= 2);  // (and on Start game as the first friend comes in)
    if (seen_frame != ImGui::GetFrameCount() - 1 || seen_phase != phase) focus_first = 4;
    seen_frame = ImGui::GetFrameCount(), seen_phase = phase;
    bool focus = focus_first > 0 && !typing;
    if (focus_first) focus_first--;

    float W = fminf(ds.x - 112 * s, 820 * s), x0 = (ds.x - W) * 0.5f, y = 84 * s, hs = 26 * s, is = 14.5f * s;
    auto para = [&](const char *t, float size, const ImVec4 &col, float gap) {
        clean::draw_text(dl, clean::f_regular, size, ImVec2(x0, y), clean::u32(col), t, W);
        y += clean::measure(clean::f_regular, size, t, W).y + gap;
    };
    if (!in_room) {
        clean::draw_text(dl, clean::f_bold, hs, ImVec2(x0, y), clean::u32(clean::text), "Online co-op");
        y += hs * 1.3f;
        std::string intro = std::string("Two to four players, each on their own computer, in the same course as if you shared a "
                            "couch. Everyone needs Reluxe ") + LARECOMP_VERSION + " and their own copy of the game.";
        para(intro.c_str(), is, clean::text_dim, 20 * s);
        // the name the others see
        float h = 58 * s, fh = 15 * s + 18 * s;
        static char name[ONLINE_NAME + 1];
        static bool have_name;
        if (!have_name) have_name = true, snprintf(name, sizeof name, "%s", g_settings.online_name);
        online_text_row(dl, ImVec2(x0, y), W, h, s, "Your name");
        ImGui::SetCursorScreenPos(ImVec2(x0 + 200 * s, y + (h - fh) * 0.5f));
        ImGui::SetNextItemWidth(W - 220 * s);
        if (ui_input_text("##name", name, sizeof name, 0, "Player", "Your name"))
            snprintf(g_settings.online_name, sizeof g_settings.online_name, "%s", name);
        y += h + 10 * s;
        if (file_row("create", clean::I_PEOPLE, "Create a room", "You host: the game uses your save, and friends join with your room's code.",
                     false, opening && v.host ? "Creating..." : "Create", ImVec2(x0, y), W, s, !opening, focus, clean::PRIMARY)) {
            settings_save();
            online_host();
        }
        y += 68 * s + 10 * s;
        static char code[12];
        float jb = 120 * s;
        online_text_row(dl, ImVec2(x0, y), W, h, s, "Join a room");
        ImGui::SetCursorScreenPos(ImVec2(x0 + 200 * s, y + (h - fh) * 0.5f));
        ImGui::SetNextItemWidth(W - 220 * s - jb - 16 * s);
        bool enter = ui_input_text("##code", code, sizeof code, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsUppercase |
                                   ImGuiInputTextFlags_CharsNoBlank, "The room's code", "Room code");
        bool join = clean::button("join", opening && !v.host ? "Joining..." : "Join", ImVec2(x0 + W - 20 * s - jb, y + (h - 38 * s) * 0.5f),
                                  ImVec2(jb, 38 * s), clean::SECONDARY, s, clean::I_NONE, !opening && strlen(code) >= 6);
        if ((enter || join) && !opening && code[0]) settings_save(), online_join(code);
        y += h + 10 * s;
        if (file_row("any", clean::I_PEOPLE, "Join any public room", "The public room with the most players and space left, "
                     "whoever's it is.", false, opening && v.seeking ? "Looking..." : "Join any", ImVec2(x0, y), W, s, !opening, false))
            settings_save(), online_join_any();
        y += 68 * s + 18 * s;
        {   // how the copies connect
            bool relay = g_settings.online_mode == 0;
            if (clean::toggle("relay", ImVec2(x0, y + 1 * s), &relay, s, !opening)) g_settings.online_mode = relay ? 0 : 1, settings_save();
            float tx = x0 + 56 * s, tw = W - 56 * s;
            clean::draw_text(dl, clean::f_semibold, 14.5f * s, ImVec2(tx, y), clean::u32(clean::text), "Private relay");
            const char *d = "On: everything goes through Reluxe's relay, so players never see each other's internet address. Off: "
                            "connects straight to the other player when it can, which can be quicker, but shows them your "
                            "address.";
            clean::draw_text(dl, clean::f_regular, 13 * s, ImVec2(tx, y + 21 * s), clean::u32(clean::text_dim), d, tw);
            y += 21 * s + clean::measure(clean::f_regular, 13 * s, d, tw).y + 18 * s;
        }
        {   // whether the room this player hosts is listed for "Join any public room"
            bool pub = g_settings.online_public != 0;
            if (clean::toggle("public", ImVec2(x0, y + 1 * s), &pub, s, !opening)) g_settings.online_public = pub, settings_save();
            float tx = x0 + 56 * s, tw = W - 56 * s;
            clean::draw_text(dl, clean::f_semibold, 14.5f * s, ImVec2(tx, y), clean::u32(clean::text), "Public room");
            const char *d = "On: the room you create is listed, so anyone with Reluxe can join it with Join any public room, "
                            "and they see your name. Off: only players you give the code to can join.";
            clean::draw_text(dl, clean::f_regular, 13 * s, ImVec2(tx, y + 21 * s), clean::u32(clean::text_dim), d, tw);
            y += 21 * s + clean::measure(clean::f_regular, 13 * s, d, tw).y + 18 * s;
        }
        if (opening || v.message[0]) y = job_card(dl, ImVec2(x0, y), W, s, v.message[0] ? v.message : "Connecting...", "", !opening);
        if (opening && v.seeking && clean::button("cancel_any", "Cancel", ImVec2(x0, y + 4 * s), ImVec2(120 * s, 38 * s), clean::SECONDARY, s))
            online_leave();
    } else {
        clean::draw_text(dl, clean::f_regular, is, ImVec2(x0, y), clean::u32(clean::text_dim), v.host ? "Your room's code" : "You're in room");
        y += is * 1.4f;
        clean::draw_text(dl, clean::f_bold, 44 * s, ImVec2(x0, y), clean::u32(clean::text), v.code);
        if (v.host) {
            float cw = clean::measure(clean::f_bold, 44 * s, v.code).x;
            static double copied = -10;
            if (clean::button("copy", ImGui::GetTime() - copied < 2 ? "Copied" : "Copy", ImVec2(x0 + cw + 20 * s, y + 8 * s), ImVec2(100 * s, 38 * s),
                              clean::SECONDARY, s))
                SDL_SetClipboardText(v.code), copied = ImGui::GetTime();
        }
        y += 44 * s * 1.25f;
        para(v.host ? "Friends open Online co-op on their start screen and type this code to join." : "The host starts the game when everyone is in.",
             is, clean::text_dim, 18 * s);
        for (int i = 0; i < ONLINE_PLAYERS; i++) {
            float h = 48 * s;
            ImVec2 a(x0, y), b(x0 + W, y + h);
            bool here = i < v.players;
            clean::card(dl, a, b, s);
            ImVec2 c(a.x + 32 * s, a.y + h * 0.5f);
            if (here) dl->AddCircleFilled(c, 13 * s, clean::u32(k_player[i]), 32);
            else dl->AddCircle(c, 13 * s, clean::u32(clean::border), 32, 2 * s);
            char n[4], right[64] = "";
            snprintf(n, sizeof n, "%d", i + 1);
            ImVec2 z = clean::measure(clean::f_bold, 15 * s, n);
            clean::draw_text(dl, clean::f_bold, 15 * s, ImVec2(c.x - z.x * 0.5f, c.y - z.y * 0.5f), clean::u32(here ? clean::bg : clean::text_faint), n);
            std::string who = here ? v.p[i].name : "Open";
            if (here && i == v.me) who += " (you)";
            ImVec2 wz = clean::measure(clean::f_semibold, 15 * s, who.c_str());
            clean::draw_text(dl, clean::f_semibold, 15 * s, ImVec2(a.x + 60 * s, c.y - wz.y * 0.5f), clean::u32(here ? clean::text : clean::text_faint), who.c_str());
            if (here && i != v.me && v.p[i].ping >= 0)
                snprintf(right, sizeof right, "%s%d ms%s", i == 0 ? "Host, " : "", v.p[i].ping, !strcmp(v.p[i].route, "relay") ? ", relay" : "");
            else if (here && i == 0) snprintf(right, sizeof right, "Host");
            ImVec2 rz = clean::measure(clean::f_regular, 13 * s, right);
            clean::draw_text(dl, clean::f_regular, 13 * s, ImVec2(b.x - 20 * s - rz.x, c.y - rz.y * 0.5f), clean::u32(clean::text_dim), right);
            y += h + 8 * s;
        }
        y += 6 * s;
        para("The host's save is used and keeps the progress; everyone else's own save stays as it is. The host's Gameplay "
             "settings count for all. Online, the picture is 16:9 at most, and fast-forward, cheat files and mods of the game's "
             "files are off.", 13 * s, clean::text_dim, 14 * s);
        float bw = 170 * s, bh = 46 * s, by = ds.y - 74 * s;
        const char *status = v.message[0] ? v.message : v.phase != ON_ROOM ? "Starting..." : v.host && v.players < 2 ? "Waiting for a friend to join..."
                             : !v.host ? "Waiting for the host to start..." : "";
        clean::draw_text(dl, clean::f_regular, 14 * s, ImVec2(x0, by + 14 * s), clean::u32(clean::text_dim), status);
        if (v.host) {
            if (focus && v.players >= 2) ImGui::SetKeyboardFocusHere();
            if (clean::button("start", "Start game", ImVec2(x0 + W - bw, by), ImVec2(bw, bh), clean::PRIMARY, s, clean::I_PLAY,
                              v.phase == ON_ROOM && v.players >= 2))
                online_start();
        }
        if (clean::button("leave", v.host ? "Close room" : "Leave", ImVec2(x0 + W - bw * (v.host ? 1.75f : 0.75f) - (v.host ? 12 * s : 0), by),
                          ImVec2(bw * 0.75f, bh), clean::SECONDARY, s, clean::I_NONE, v.phase == ON_ROOM))
            online_leave();
    }
    bool b = !typing && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (in_room) {  // (B doesn't drop everyone out of a room: the Leave button does, and the cross)
        if (back) online_leave();
        return false;
    }
    if (back || b) {
        online_leave();
        settings_save();
        return true;
    }
    return false;
}

extern "C" void launcher_run(const char *root) {
    (void)root;  // (the game's folder: the one picked here - title_root)
    { extern void settings_load(void); settings_load(); }
    if (!title_given()) title_set(g_settings.last_title);  // (none asked for: the one played last)
    g_root = title_root(title_index());
    auto status = []() -> std::string & { return g_state[title_index()]; };  // (the picked game's: "" ready)
    g_start_screen = 1;
    find_earlier_copy();
    if (!g_earlier.empty()) rt_copy_saves(g_earlier.c_str(), true);  // (before the window reads the settings)
    ui_window_init();
    SDL_Window *win = ui_window();
    g_launcher_win = win;

    IMGUI_CHECKVERSION();
    ImGuiContext *prev_ctx = ImGui::GetCurrentContext();  // the in-game menu's, when back here after a reboot
    ImGuiContext *ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = NULL;
    // fonts belong to this context: back here via "Quit to Start Screen" (in-place reboot) the previous run's are gone with
    // its context, so load them again (a stale pointer here aborted in PushFont - user, 0.1 RC)
    g_font_small = g_font_menu = g_font_title = NULL;
    // Baloo 2 SemiBold (OFL, shipped: third_party/fonts/Baloo2) - rounded, game-like; it runs small, hence the sizes
    char baloo[1024];
    std::string own = rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", baloo, sizeof baloo) ? baloo : "";
    const char *fonts[] = {getenv("LARECOMP_LAUNCHER_FONT") ? getenv("LARECOMP_LAUNCHER_FONT") : "",  // (test)
                           own.c_str(), "/System/Library/Fonts/Avenir Next.ttc",
                           "/System/Library/Fonts/Helvetica.ttc", "C:/Windows/Fonts/segoeui.ttf"};
    static const ImWchar ranges[] = {0x20, 0xFF, 0x2039, 0x203A, 0x2192, 0x2192, 0x2713, 0x2713, 0x25B8, 0x25B8, 0};  // + ‹ › → ✓ ▸
    for (const char *p : fonts) {
        if (g_font_menu || !*p || !file_exists(p)) continue;
        bool b2 = p == own.c_str() || getenv("LARECOMP_LAUNCHER_FONT");
        g_font_small = io.Fonts->AddFontFromFileTTF(p, 30 * (b2 ? 1.75f : 1), NULL, ranges);
        g_font_menu = io.Fonts->AddFontFromFileTTF(p, 52 * (b2 ? 1.85f : 1), NULL, ranges);
        g_font_title = io.Fonts->AddFontFromFileTTF(p, 92 * (b2 ? 2.3f : 1), NULL, ranges);
    }
    if (!g_font_menu) g_font_small = g_font_menu = g_font_title = io.Fonts->AddFontDefault();
    // the start screen's own words (clean_ui.h): Inter (OFL, shipped: third_party/fonts/Inter), three weights, made
    // large and drawn smaller (a 4K window's too)
    g_fonts = clean::load_fonts(io.Fonts);  // (clean_ui.h; set again each frame: the in-game menu has its own)
    clean::use(g_fonts);
    if (!clean::f_regular) fprintf(stderr, "[launcher] Inter not found: ImGui's own font instead\n");
    {   // Settings' lettering: the game's own MarioFont from its files once it's set up (game_font.h; last: it builds the
        // atlas)
        bool abs = !g_root.empty() && (g_root[0] == '/' || (g_root.size() > 1 && g_root[1] == ':'));
        std::string romfs = (abs ? g_root : std::string(rt_data_root()) + "/" + g_root) + "/romfs";
        g_game_fonts = game_fonts_load(io.Fonts, romfs.c_str());
    }
    ImGuiStyle &st = ImGui::GetStyle();
    theme::apply(st);  // (theme.h: buttons, popups, their dimming)
    st.Colors[ImGuiCol_Header] = ImVec4(0, 0, 0, 0);
    st.Colors[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.08f);
    st.Colors[ImGuiCol_HeaderActive] = ImVec4(1, 1, 1, 0.14f);
    st.Colors[ImGuiCol_NavCursor] = theme::accent;
    st.FrameRounding = st.WindowRounding = 10;
    static ImGuiStyle style_game;  // (Settings: the in-game menu's look; the other pages: clean::apply over it, per frame)
    style_game = st;
    ImGui_ImplSDL3_InitForVulkan(win);
    vk_imgui_backend_init();
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, NULL, 0);  // (controllers: launcher_pad_event)
    launcher_pad_open_all();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    glow_load();

    update_cleanup();               // (an update's old program files: runtime/update.c)
    // a newer release: the UPDATE item (not in screenshot tests, unless they pretend an older version)
    if (!getenv("LARECOMP_LAUNCHER_SHOT") || getenv("LARECOMP_UPDATE_FROM")) update_check_start(false);
    // an older version's game data image: the game reads the romfs/ folder itself now - 6.8 GB back (issues #11, #15)
    if (check_copied_files(g_root).empty() && file_exists(g_root + "/romfs.bin") &&
        rt_remove_game_file(g_root.c_str(), "romfs.bin"))
        fprintf(stderr, "[launcher] removed the old game data image (romfs.bin)\n");
    bool was_package = remove_package_setup();
    check_titles();
    g_fade_t0 = g_close_t0 = -1;
    for (int i = 0; i < TITLE_COUNT; i++)
        if (g_has_files[i]) rt_note_copy();
    Page page = MAIN;
    if (was_package && !status().empty())
        set_job("Game packages can't be used anymore", true, "Reluxe takes the game's extracted exefs and romfs "
                "folders now: choose the folder that holds them, then Set up. Your saves and settings stay.");
    if (status() == FILES_INCOMPLETE) set_failure(FAIL_MISSING, g_short[title_index()]);  // (not set up by itself: it'd fail the same)
    // the last setup on all processor cores was cut short (build_game_code's mark, kept until a setup starts again):
    // said, and not set up by itself again (a PC that restarted under full load would restart again)
    bool cut_short = file_exists(ALL_CORES_MARK);
    if (cut_short && status().empty()) remove_all_cores_mark(), cut_short = false;  // (set up since: stale)
    if (cut_short) {
        fprintf(stderr, "[launcher] the last setup, on all processor cores, didn't finish: not started again by itself\n");
        set_failure(FAIL_CUT_SHORT);
    }
    bool play = false;
    // LARECOMP_LAUNCHER_SHOT=<frame>[:<page>] (test): save build/launcher.png at that frame and exit; page: settings[:<tab>] / askdelete / setup
    long shot_at = getenv("LARECOMP_LAUNCHER_SHOT") ? atol(getenv("LARECOMP_LAUNCHER_SHOT")) : 0, frame = 0;
    if (shot_at) {
        const char *pg = strchr(getenv("LARECOMP_LAUNCHER_SHOT"), ':');
        if (pg && (!strncmp(pg + 1, "settings", 8) || !strcmp(pg + 1, "askdelete") || !strncmp(pg + 1, "askimport", 9) ||
                   !strncmp(pg + 1, "import", 6)))
            page = SETTINGS, menu_tabs_focus(true);
        if (pg && !strncmp(pg + 1, "bubble", 6)) pick_title(atoi(pg + 7));  // (main page, with that game picked)
        if (pg && !strcmp(pg + 1, "setup")) page = SETUP;
        if (pg && !strncmp(pg + 1, "online", 6)) {  // online, online:host, online:join (LARECOMP_ONLINE_CODE_FILE's code)
            page = ONLINE;
            if (!strcmp(pg + 1, "online:host")) online_host();
            if (!strcmp(pg + 1, "online:join")) {
                char c[16] = "";
                FILE *f = getenv("LARECOMP_ONLINE_CODE_FILE") ? fopen(getenv("LARECOMP_ONLINE_CODE_FILE"), "r") : NULL;
                if (f) { if (!fgets(c, sizeof c, f)) c[0] = 0; fclose(f); }
                online_join(c);
            }
        }
        if (const char *p = getenv("LARECOMP_LAUNCHER_PICK")) g_src = p;  // (as if chosen)
        if (pg && !strncmp(pg + 1, "fail", 4)) page = SETUP, set_failure(atoi(pg + 5));  // (the failure messages)
        if (pg && !strncmp(pg + 1, "settings", 8) && pg[9] == ':') g_tab_request_ext = atoi(pg + 10);  // settings:<tab>
        if (pg && !strcmp(pg + 1, "delete")) page = SETUP, g_confirm_delete = true;
        if (pg && !strcmp(pg + 1, "tip")) g_settings.menu_tip_seen = false, g_tip_test = true;
        if (pg && !strcmp(pg + 1, "update")) g_update_test = true;  // (the UPDATE dialog, once the check has found one)
    }
    {   // back from an online session that ended by itself: its page, saying why
        OnlineView ov;
        online_view(&ov);
        if (ov.phase == ON_OFF && ov.message[0] && status().empty()) page = ONLINE;
    }
    static int runs;  // (test: =once - only the first time, so a "Quit to Start Screen" reboot lands here)
    const char *ap = getenv("LARECOMP_LAUNCHER_AUTOPLAY");
    // (test: PLAY at once - in the first frame, so it waits for a shader pre-load as PLAY does; --preload-shaders,
    // runtime/main.c: so too, the first time only - a "Quit to Start Screen" lands on the start screen as it is)
    extern bool g_cli_preload_shaders;
    bool autoplay = (ap || (g_cli_preload_shaders && !runs)) && status().empty() && !(runs && ap && !strcmp(ap, "once"));
    g_fade_instant = autoplay || shot_at;  // (straight into the game: no fading)
    runs++;
    // an update (game files there, the game code not built for this version) or an earlier copy found: set up by itself
    // (each game that needs it, one after another: the picked one first, the others as each is done - next_update)
    auto needs_update = [&](int i) { return g_has_files[i] && !g_state[i].empty() && !g_tried[i]; };
    bool auto_setup = !cut_short && !shot_at && (needs_update(title_index()) || !g_earlier.empty());
    if (auto_setup) g_tried[title_index()] = true;
    if (const char *t = getenv("LARECOMP_LAUNCHER_EXTRACT")) {  // (test) <folder>, or auto: what the start screen
        g_src = strcmp(t, "auto") ? t : "";                     // starts by itself; set the game files up, log, exit
        g_busy = true;
        extract_thread(NULL);
        fprintf(stderr, "[launcher] setup: %s -> %s\n", g_job.c_str(), check_game_files(g_root).empty() ? "READY" : "NOT READY");
        exit(0);
    }
    const char *setup_env = getenv("LARECOMP_LAUNCHER_SETUP");  // (test) <folder>: Set up started on the start screen
    if (setup_env || auto_setup) {
        g_src = setup_env ? setup_env : "";
        g_busy = true;
        page = SETUP;
        pthread_t th;
        pthread_create(&th, NULL, extract_thread, NULL);
        pthread_detach(th);
    }
    if (getenv("LARECOMP_LAUNCHER_DELETE")) {  // (test) what DELETE GAME FILES does, logged; then the start screen
        double gb = rt_game_files_size(g_root.c_str()) / 1e9;
        bool ok = rt_remove_game_files(g_root.c_str());
        check_title();
        fprintf(stderr, "[launcher] delete %.1f GB: %s -> %s\n", gb, ok ? "ok" : "refused", status().c_str());
    }
    ls_watch_start();
    bool wait_shaders = false, online_start = false;
    while (!play) {
        ls_step("updating the window and the game files' state");
        menu_apply_window_requests(win);  // (the Video tab's Fullscreen)
        if (status().empty()) vk_preload_start();  // (the shader pre-load, once the game is set up: started once)
        if (g_files_deleted) {  // (Settings > Prelaunch deleted them)
            g_files_deleted = false;
            check_title();
            if (!status().empty()) { bind_capture_cancel(); settings_save(); page = MAIN; }
        }
        SDL_Event e;
        input_gamecube_update();  // (the GameCube layout for a GameCube controller here too: its Controls page)
        ls_step("in the window's events (moving or resizing the window holds them up)");
        while (SDL_PollEvent(&e)) {
            vk_log_window_event(&e, true);
            if (page == SETTINGS && bind_capture_event(&e)) continue;  // (waiting for a new binding: controls_ui.mm)
            // the keyboard's menu keys as bound (Space accepts, Left Alt goes back: menu.mm), not while typing
            if (!io.WantTextInput && menu_key_event(&e, [](ImGuiKey k, bool down, void *) { ImGui::GetIO().AddKeyEvent(k, down); }, NULL))
                continue;
            if (e.type == SDL_EVENT_KEY_DOWN) g_icons = ICONS_KEYBOARD;
            if (!launcher_pad_event(e)) ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT) exit(0);
            // a folder or .nup package dropped on the window while the game files aren't set up: chosen as if picked
            // (issue #4), the Game Files window opened to set them up
            if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) {
                if (status().empty()) fprintf(stderr, "[launcher] dropped on the window (the game files are set up): %s\n", e.drop.data);
                else if (use_typed_source(e.drop.data, "dropped on the window") && page != SETUP) {
                    bind_capture_cancel();
                    settings_save();
                    page = SETUP;
                }
            }
        }
        // extraction finished: re-check, load the background
        ls_step("updating the window and the game files' state");
        pthread_mutex_lock(&g_lock);
        bool busy = g_busy;
        pthread_mutex_unlock(&g_lock);
        static bool was_busy;
        if (was_busy && !busy) {
            check_title();
            if (status().empty()) page = MAIN;
            for (int i = 0; i < TITLE_COUNT && status().empty() && !cut_short; i++)  // (after an update: the next game's)
                if (needs_update(i)) {
                    pick_title(i), g_tried[i] = true, g_src.clear();
                    g_busy = busy = true, page = SETUP;
                    pthread_t th;
                    pthread_create(&th, NULL, extract_thread, NULL), pthread_detach(th);
                    break;
                }
        }
        was_busy = busy;

        {
            // one frame per refresh of the window's display: the swapchain presents without waiting (mailbox, for the
            // game's own pacing: device.c), so the start screen alone would draw as fast as the GPU goes
            static uint64_t next_frame;
            const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win));
            uint64_t period = (uint64_t)(1e9 / (dm && dm->refresh_rate > 1 ? dm->refresh_rate : 60.0f)), now = plat_now_ns();
            bool on_time = next_frame > now && next_frame - now <= period;  // (else late, or the rate changed: start over)
            ls_step("waiting for the next frame");
            if (on_time) plat_sleep_until_ns(next_frame);
            next_frame = (on_time ? next_frame : now) + period;
            static const float clear_col[4] = {0.0f, 0.02f, 0.04f, 1};
            ls_step("waiting for a window image to draw in");
            if (!vk_frame_begin(clear_col)) { SDL_Delay(16); continue; }  // (minimized: nothing drawn)
            ls_step("drawing");
            ImGui_ImplVulkan_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            // the backend (manual mode, no gamepads of its own) clears HasGamepad every frame, and ImGui then drops the
            // controller presses launcher_pad_event fed in and turns gamepad navigation off: set it again while a
            // controller is connected
            if (SDL_HasGamepad()) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            {   // (test) LARECOMP_LAUNCHER_KEYS=<frame>:<key>[,...]: a controller press at that start-screen frame,
                // let go the frame after (key: up, down, left, right, a, b, l1, r1); or a keyboard key as SDL events
                // (space, lalt, enter, esc: through the event loop, as typed)
                static struct { long at; ImGuiKey k; int sc; } tk[32];
                static int ntk = -1;
                static long tframe;
                static ImGuiKey held = ImGuiKey_None;
                static int held_sc;
                auto key_ev = [win](int sc, bool down) {  // (the window's: ImGui's backend drops other windows' keys)
                    SDL_Event ev = {};
                    ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                    ev.key.scancode = (SDL_Scancode)sc, ev.key.down = down, ev.key.windowID = SDL_GetWindowID(win);
                    ev.key.key = SDL_GetKeyFromScancode((SDL_Scancode)sc, SDL_KMOD_NONE, false);
                    SDL_PushEvent(&ev);
                };
                if (ntk < 0) {
                    ntk = 0;
                    for (const char *e = getenv("LARECOMP_LAUNCHER_KEYS"); e && *e && ntk < 32;) {
                        char name[16] = "";
                        long at = 0;
                        if (sscanf(e, "%ld:%15[a-z0-9]", &at, name) == 2) {
                            static const struct { const char *n; ImGuiKey k; } map[] = {
                                {"up", ImGuiKey_GamepadDpadUp}, {"down", ImGuiKey_GamepadDpadDown},
                                {"left", ImGuiKey_GamepadDpadLeft}, {"right", ImGuiKey_GamepadDpadRight},
                                {"a", ImGuiKey_GamepadFaceDown}, {"b", ImGuiKey_GamepadFaceRight},
                                {"l1", ImGuiKey_GamepadL1}, {"r1", ImGuiKey_GamepadR1}};
                            static const struct { const char *n; int sc; } kmap[] = {
                                {"space", SDL_SCANCODE_SPACE}, {"lalt", SDL_SCANCODE_LALT}, {"enter", SDL_SCANCODE_RETURN},
                                {"esc", SDL_SCANCODE_ESCAPE}};
                            for (auto &m : map) if (!strcmp(name, m.n)) tk[ntk].at = at, tk[ntk].sc = 0, tk[ntk++].k = m.k;
                            for (auto &m : kmap) if (!strcmp(name, m.n)) tk[ntk].at = at, tk[ntk].k = ImGuiKey_None, tk[ntk++].sc = m.sc;
                        }
                        e = strchr(e, ',');
                        e = e ? e + 1 : NULL;
                    }
                }
                tframe++;
                if (held != ImGuiKey_None) io.AddKeyEvent(held, false), held = ImGuiKey_None;
                if (held_sc) key_ev(held_sc, false), held_sc = 0;
                for (int i = 0; i < ntk; i++)
                    if (tk[i].at == tframe) {
                        if (tk[i].sc) key_ev(tk[i].sc, true), held_sc = tk[i].sc;
                        else ImGui::SetNavCursorVisible(true), io.AddKeyEvent(tk[i].k, true), held = tk[i].k;  // (as a pad's: launcher_pad_event)
                    }
                if (ntk > 0) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
                // (test) LARECOMP_LAUNCHER_DROP=<frame>:<path>: that path dropped on the window at that frame
                static const char *drop = getenv("LARECOMP_LAUNCHER_DROP");
                if (drop && atol(drop) == tframe && strchr(drop, ':')) {
                    static std::string dropped = strchr(drop, ':') + 1;
                    SDL_Event ev = {};
                    ev.type = SDL_EVENT_DROP_FILE, ev.drop.windowID = SDL_GetWindowID(win), ev.drop.data = dropped.c_str();
                    SDL_PushEvent(&ev);
                }
            }
            {   // Settings: the in-game menu's look (theme.h); the start screen's own pages: clean_ui.h's
                ImGuiStyle &cur = ImGui::GetStyle();
                cur = style_game;
                clean::apply(cur, layout_scale(io.DisplaySize));  // (Settings too: the in-game menu's pages in this look)
            }
            ImGui::NewFrame();

            ImVec2 ds = io.DisplaySize;
            float s = layout_scale(ds);  // layout scale: 1 at 1280 x 720
            // (Inter, built at 48 px: read at 15 on the start screen's pages, 17 in Settings' blocks)
            ImGui::GetIO().FontGlobalScale = s * ((page == SETTINGS ? 17.0f : 15.0f) / 48.0f);
            clean::use(g_fonts);  // (the start screen's own atlas: after a game, the in-game menu's were set)
            if (page != MAIN) clean_backdrop(ImGui::GetBackgroundDrawList(), ds, ImVec2(0, 0), 0);
            float open = fade_open();
            if (open < 1) ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(0, 0, 0, (int)(255 * (1 - open))));
            bool closing = g_close_t0 >= 0;

            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ds);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
            ImGui::Begin("##launcher", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::PopStyleVar();
            ImGui::SetScrollX(0);  // (the start screen never scrolls: a stray nav move mustn't shift it)
            ImGui::SetScrollY(0);
            bool inter = clean::f_regular != NULL;
            if (inter) ImGui::PushFont(clean::f_regular);
            // typing in a text field / the on-screen keyboard (osk.h): B / Esc are for it, not "back" (from the frame
            // before too, so the Esc that ends the typing doesn't also leave the page)
            static bool typed_before;
            bool typing = typed_before || ui_text_busy();

            UpdateInfo upd;  // (runtime/update.c: a newer release, or one being installed)
            float upd_f = 0;
            int upd_s = update_state(&upd, &upd_f, NULL, 0);
            bool updating = upd_s == UPD_DOWNLOADING || upd_s == UPD_INSTALLING || upd_s == UPD_DONE;
            if (page == MAIN) {
                // (an update installing: the panel in front has the input; fading out into a game: nothing more to choose)
                ImGui::BeginDisabled(updating || closing);
                ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
                ImDrawList *dl = ImGui::GetWindowDrawList();
                static bool focused_once;
                bool to_game = !focused_once || g_sync_closed || g_refocus == SETUP;
                focused_once = true, g_sync_closed = false;
                int ti = title_index();
                const std::string stt = status();
                bool ready = stt.empty();
                hero_load((int)(168 * s));

                // the top bar: Reluxe's icon and name; on the right a newer release, Discord, Buy Me a Coffee, Settings
                // and Quit (round buttons, their names under them as the cursor comes)
                brand(dl, ImVec2(28 * s, 21 * s), s);
                float bz = 36 * s, by = 18 * s, bx = ds.x - 28 * s - bz;
                bool quit = clean::icon_button("quit", clean::I_CLOSE, ImVec2(bx, by), bz, s, "Quit");
                bx -= bz + 10 * s;
                if (g_refocus == SETTINGS) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;  // (back from Settings: on it)
                bool settings = clean::icon_button("settings", clean::I_GEAR, ImVec2(bx, by), bz, s, "Settings");
                bx -= bz + 10 * s;
                bool coffee = clean::icon_button("coffee", clean::I_HEART, ImVec2(bx, by), bz, s, "Buy Me a Coffee");
                bool discord = false;
                if (*DISCORD_INVITE) bx -= bz + 10 * s, discord = clean::icon_button("discord", clean::I_CHAT, ImVec2(bx, by), bz, s, "Discord");
                bool upd_item = upd_s == UPD_AVAILABLE || (upd_s == UPD_FAILED && upd.tag[0]);  // (a newer release: issue #36)
                if (upd_item) {
                    std::string l = std::string("Update to ") + (upd.tag[0] == 'v' ? upd.tag + 1 : upd.tag);
                    float w = clean::measure(clean::f_semibold, 14 * s, l.c_str()).x + 54 * s;
                    bx -= w + 14 * s;
                    if (clean::button("update", l.c_str(), ImVec2(bx, by), ImVec2(w, bz), clean::SECONDARY, s, clean::I_DOWNLOAD, true, 14 * s) ||
                        g_update_test)
                        ImGui::OpenPopup("##update"), g_update_test = false;
                }

                // the middle: the picture, the game's name, what's next, and the button for it
                std::string sub, btn;
                clean::Icon bic = clean::I_PLAY;
                if (busy) sub = "Setting up the game...", btn = "Show progress", bic = clean::I_NONE;
                else if (ready) sub = std::string("Recompiled from your own copy (Nintendo Switch, version ") + title_now()->version + ").", btn = "Play";
                else if (stt == FILES_INCOMPLETE)
                    sub = "Some of the game's files are missing from Reluxe's copy: choose your game files again.", btn = "Set up", bic = clean::I_DOWNLOAD;
                else if (g_has_files[ti])
                    sub = "This version of Reluxe builds the game code again from your game files, once. Your saves stay.",
                    btn = "Update the game", bic = clean::I_DOWNLOAD;
                else
                    sub = "Reluxe turns your own copy of " + std::string(title_now()->name) + " into a PC game. Setting it "
                          "up takes a few minutes, once.", btn = "Set up", bic = clean::I_DOWNLOAD;
                float hz = 168 * s, hs = 30 * s, ss = 15 * s, bw = 240 * s, bh = 52 * s, wrap = fminf(540 * s, ds.x - 96 * s);
                ImVec2 subz = clean::measure(clean::f_regular, ss, sub.c_str(), wrap);
                bool can_online = ready && !busy && online_available();
                float total = hz + 30 * s + hs * 1.25f + 10 * s + subz.y + 30 * s + bh + 14 * s + 30 * s + (can_online ? 56 * s : 0);
                float top = 70 * s, bottom = ds.y - 44 * s, cx = ds.x * 0.5f;
                float y = top + fmaxf(0, (bottom - top - total) * 0.5f);
                clean_backdrop(ImGui::GetBackgroundDrawList(), ds, ImVec2(cx, y + hz * 0.5f), hz * 1.7f);
                if (g_hero_tex) dl->AddImage((ImTextureID)g_hero_tex, ImVec2(cx - hz * 0.5f, y), ImVec2(cx + hz * 0.5f, y + hz));
                y += hz + 30 * s;
                clean::text_centered(dl, clean::f_bold, hs, cx, y, clean::u32(clean::text), title_now()->name);
                y += hs * 1.25f + 10 * s;
                clean::text_centered(dl, clean::f_regular, ss, cx, y, clean::u32(clean::text_dim), sub.c_str(), wrap);
                y += subz.y + 30 * s;
                if (to_game) ImGui::SetKeyboardFocusHere();
                if (to_game && g_refocus == SETUP) g_refocus = MAIN;
                bool go = clean::button("main", btn.c_str(), ImVec2(cx - bw * 0.5f, y), ImVec2(bw, bh), clean::PRIMARY, s, bic, true, 17 * s);
                y += bh + 12 * s;
                if (can_online) {
                    if (g_refocus == ONLINE) ImGui::SetKeyboardFocusHere(), g_refocus = MAIN;  // (back from it)
                    if (clean::button("online", "Online co-op", ImVec2(cx - bw * 0.5f, y), ImVec2(bw, 44 * s), clean::SECONDARY, s, clean::I_PEOPLE, true, 15 * s))
                        page = ONLINE;
                    y += 56 * s;
                }
                bool files = false;
                if (ready && !busy) {  // (Reluxe's copy of the game files: how much room, Delete)
                    const char *l = "Game files";
                    float w = clean::measure(clean::f_semibold, 13.5f * s, l).x + 48 * s;
                    files = clean::button("files", l, ImVec2(cx - w * 0.5f, y), ImVec2(w, 30 * s), clean::GHOST, s, clean::I_FOLDER, true, 13.5f * s);
                }
                if (go && busy) page = SETUP;
                else if (go) {
                    if (ready) {  // the first time ever: how to reach our menu, then the game
                        if (!g_settings.menu_tip_seen) ImGui::OpenPopup("##menutip");
                        else play = true;
                    } else if (g_has_files[ti]) {  // (its files are there: only the game code to build)
                        g_src.clear(), g_busy = true, page = SETUP;
                        pthread_t th;
                        pthread_create(&th, NULL, extract_thread, NULL), pthread_detach(th);
                    } else {
                        g_src.clear(), g_job.clear(), g_job_hint.clear(), g_job_failed = false, page = SETUP;
                        if (stt == FILES_INCOMPLETE) set_failure(FAIL_MISSING, g_short[ti]);
                    }
                }
                if (files) page = SETUP;
                if (g_tip_test) ImGui::OpenPopup("##menutip"), g_tip_test = false;
                if (menu_tip(s)) play = true;
                if (settings) {
                    static bool opened;
                    menu_tabs_focus(!opened);  // (first time this session: Prelaunch; later: the selected tab)
                    opened = true;
                    page = SETTINGS;
                } else if (discord) {  // (the project's server, as the README links it: chat and news)
                    fprintf(stderr, "[launcher] opening the Discord invite\n");
                    SDL_OpenURL(DISCORD_INVITE);
                } else if (coffee) {  // (supporting the project, as the README's badge links it)
                    fprintf(stderr, "[launcher] opening Buy Me a Coffee\n");
                    SDL_OpenURL(SUPPORT_URL);
                } else if (quit) exit(0);
                {   // (an install that failed: the dialog again, saying so)
                    static int was_upd = UPD_IDLE;
                    if (upd_s == UPD_FAILED && (was_upd == UPD_DOWNLOADING || was_upd == UPD_INSTALLING)) ImGui::OpenPopup("##update");
                    was_upd = upd_s;
                }
                update_popup(s);
                sync_popup(s);  // (save sync: both saves changed - which to keep)
                ImGui::PopStyleVar();
                ImGui::EndDisabled();
            } else if (page == ONLINE) {
                if (online_page(ds, s, typing)) page = MAIN, g_refocus = ONLINE;
                if (online_go()) play = true, online_start = true;  // (everyone has the host's save: the game)
            } else if (page == SETTINGS) {
                // Reluxe's Settings (runtime/ui/menu.mm), as in the game: the whole window in the menu's look - the green
                // tab bar (LB / RB), the pages' rows, the buttons along the bottom; B / Esc or Close back here
                if (menu_settings_screen(ds, false, prelaunch_tab, g_icons, g_game_fonts.big, g_game_fonts.small)) {
                    bind_capture_cancel();
                    settings_save();
                    page = MAIN, g_refocus = SETTINGS;
                }
            } else {
                // SETUP: the game files (clean_ui.h's look, as Longshot's "Your game files"). Until they're set up: where
                // they are - a folder, a .nup package or a typed path - and Set up; set up: the room they take and
                // Delete. Setting up: the progress in front (progress_panel, below).
                ImDrawList *dl = ImGui::GetWindowDrawList();
                hero_load((int)(30 * s));
                pthread_mutex_lock(&g_lock);
                std::string src = g_src, job = g_job, job_hint = g_job_hint;
                bool failed = g_job_failed;
                pthread_mutex_unlock(&g_lock);
                bool ready = status().empty() && !busy;  // (set up: the page offers to delete them)
                static double files_gb = -1;
                bool src_pkg = !src.empty() && !is_dir(src);  // (a package chosen, not a folder)
                const std::string game = std::string(title_now()->name) + " (Nintendo Switch, version " + title_now()->version + ")";

                // the top bar: the icon and name, setup's steps (until set up), a close button (B / Esc too)
                brand(dl, ImVec2(28 * s, 21 * s), s);
                float bz = 36 * s;
                bool back = clean::icon_button("close", clean::I_CLOSE, ImVec2(ds.x - 28 * s - bz, 18 * s), bz, s, "Back", !busy);
                if (!ready) stepper(dl, ds.x * 0.5f, 17 * s, busy ? 1 : 0, s);

                // the controller's cursor starts on the first button, a few frames while the page lays out
                static int seen_frame = -10, focus_first;  // (not drawn last frame: the page has just opened)
                if (seen_frame != ImGui::GetFrameCount() - 1) focus_first = 4;
                seen_frame = ImGui::GetFrameCount();
                bool focus = focus_first > 0;
                if (focus) focus_first--;

                float W = fminf(ds.x - 112 * s, 820 * s), x0 = (ds.x - W) * 0.5f, y = 92 * s;
                float hs = 26 * s, is = 14.5f * s;
                if (!ready) {
                    clean::draw_text(dl, clean::f_bold, hs, ImVec2(x0, y), clean::u32(clean::text), "Your game files");
                    y += hs * 1.3f;
                    std::string intro = "Choose your own copy of " + game + ": the folder with its exefs and romfs, or its "
                                        ".nup package. Reluxe reads it on this PC; the game isn't included with Reluxe.";
                    clean::draw_text(dl, clean::f_regular, is, ImVec2(x0, y), clean::u32(clean::text_dim), intro.c_str(), W);
                    y += clean::measure(clean::f_regular, is, intro.c_str(), W).y + 22 * s;
                    if (src.empty() && !g_earlier.empty()) {  // (an earlier copy of Reluxe: Set up takes its files)
                        file_row("earlier", clean::I_CHECK, "Your earlier copy of Reluxe", "Set up uses its game files, "
                                 "saves and settings (it stays as it is): " + g_earlier, true, "", ImVec2(x0, y), W, s, false, false, clean::GHOST);
                        y += 68 * s + 10 * s;
                    }
                    bool folder_on = !src.empty() && !src_pkg;
                    if (file_row("folder", clean::I_FOLDER, "Game files folder",
                                 folder_on ? src : std::string("The folder with the game's exefs and romfs folders (or either one)"),
                                 folder_on, folder_on ? "Change" : "Choose", ImVec2(x0, y), W, s, !busy, focus)) {
                        fprintf(stderr, "[launcher] the folder picker asked for\n");
                        SDL_ShowOpenFolderDialog(picked, NULL, win, NULL, false);
                    }
                    y += 68 * s + 10 * s;
                    static const SDL_DialogFileFilter nup_filter[] = {{"Switch game package (.nup)", "nup"}};
                    if (file_row("package", clean::I_BOX, "Game package (.nup)", src_pkg ? src : std::string("Or your .nup "
                                 "package of the game: the game files are unpacked from it"), src_pkg, src_pkg ? "Change" : "Choose",
                                 ImVec2(x0, y), W, s, !busy, false)) {
                        fprintf(stderr, "[launcher] the .nup file picker asked for\n");
                        SDL_ShowOpenFileDialog(picked, NULL, win, nup_filter, 1, NULL, false);
                    }
                    y += 68 * s + 10 * s;
                    {   // the path typed in instead (issue #4: a desktop where no picker opens; a Steam Deck in Game Mode,
                        // with the on-screen keyboard), cleared once it's taken
                        static char typed[1024];
                        float h = 60 * s, lx = x0 + 20 * s;
                        clean::card(dl, ImVec2(x0, y), ImVec2(x0 + W, y + h), s);
                        ImVec2 lz = clean::measure(clean::f_semibold, 15 * s, "Or type its path");
                        clean::draw_text(dl, clean::f_semibold, 15 * s, ImVec2(lx, y + (h - lz.y) * 0.5f), clean::u32(clean::text), "Or type its path");
                        float fx = lx + lz.x + 24 * s, fh = 15 * s + 18 * s;
                        ImGui::SetCursorScreenPos(ImVec2(fx, y + (h - fh) * 0.5f));
                        ImGui::SetNextItemWidth(x0 + W - 20 * s - fx);
                        if (busy) ImGui::BeginDisabled();
                        if (ui_input_text("##typed", typed, sizeof typed, ImGuiInputTextFlags_EnterReturnsTrue,
                                          "The folder or the .nup file, then Enter", "Game files path") &&
                            use_typed_source(typed, "typed in"))
                            typed[0] = 0;
                        if (busy) ImGui::EndDisabled();
                        y += h + 18 * s;
                    }
                    {   // all the processor's cores, or half
                        bool all = g_settings.setup_all_cores;
                        if (clean::toggle("cores", ImVec2(x0, y + 1 * s), &all, s, !busy)) g_settings.setup_all_cores = all, settings_save();
                        float tx = x0 + 56 * s, tw = W - 56 * s;
                        clean::draw_text(dl, clean::f_semibold, 14.5f * s, ImVec2(tx, y), clean::u32(clean::text), "Use all processor cores");
                        const char *d = "Sets up sooner. Turn it off if setup fails, or your PC freezes or restarts during it: "
                                        "half the cores, slower but easier on the processor.";
                        clean::draw_text(dl, clean::f_regular, 13 * s, ImVec2(tx, y + 21 * s), clean::u32(clean::text_dim), d, tw);
                        y += 21 * s + clean::measure(clean::f_regular, 13 * s, d, tw).y + 20 * s;
                    }
                    if (!job.empty() && !busy) y = job_card(dl, ImVec2(x0, y), W, s, job, job_hint, failed);
                    // along the bottom: a hint, Back and Set up
                    float fy = ds.y - 74 * s, bw = 140 * s, bh = 44 * s;
                    bool can = !busy && !(src.empty() && g_earlier.empty() &&
                                          (!check_copied_files(g_root).empty() || status() == FILES_INCOMPLETE));
                    clean::draw_text(dl, clean::f_regular, 13 * s, ImVec2(x0, fy + 13 * s), clean::u32(clean::text_faint),
                                "Dropping the folder or the .nup file on this window works too.");
                    if (clean::button("back", "Back", ImVec2(x0 + W - bw * 1.8f - 12 * s, fy), ImVec2(bw * 0.8f, bh), clean::SECONDARY, s,
                                      clean::I_NONE, !busy))
                        back = true;
                    if (clean::button("setup", busy ? "Working..." : "Set up", ImVec2(x0 + W - bw, fy), ImVec2(bw, bh), clean::PRIMARY, s,
                                      clean::I_DOWNLOAD, can)) {
                        pthread_mutex_lock(&g_lock);
                        g_busy = true;
                        pthread_mutex_unlock(&g_lock);
                        pthread_t t;
                        pthread_create(&t, NULL, extract_thread, NULL);
                        pthread_detach(t);
                    }
                    files_gb = -1;  // (re-measured after a setup)
                } else {
                    // DELETE: frees Reluxe's copy (runtime/paths.c removes only what the setup made, only inside the
                    // data root). Saves, settings and the user's own files stay.
                    if (files_gb < 0) files_gb = rt_game_files_size(g_root.c_str()) / 1e9;
                    char gb[64];
                    snprintf(gb, sizeof gb, "%.1f GB on this PC", files_gb);
                    clean::draw_text(dl, clean::f_bold, hs, ImVec2(x0, y), clean::u32(clean::text), "Game files");
                    y += hs * 1.3f;
                    const char *intro = "Reluxe's copy of the game files, and the game code built from them for this PC. "
                                        "Your saves and settings are kept apart.";
                    clean::draw_text(dl, clean::f_regular, is, ImVec2(x0, y), clean::u32(clean::text_dim), intro, W);
                    y += clean::measure(clean::f_regular, is, intro, W).y + 22 * s;
                    if (!g_confirm_delete) {
                        if (file_row("delete", clean::I_FOLDER, "Reluxe's copy of the game files", gb, false, "Delete",
                                     ImVec2(x0, y), W, s, true, focus, clean::DANGER))
                            g_confirm_delete = true;
                        y += 68 * s + 14 * s;
                    } else {
                        float h = 96 * s, in = 20 * s, bw = 120 * s, bh = 38 * s;
                        ImVec2 a(x0, y), b(x0 + W, y + h);
                        clean::card(dl, a, b, s, clean::surface, clean::mix(clean::border, clean::bad, 0.6f));
                        clean::icon(dl, clean::I_WARN, ImVec2(a.x + in + 11 * s, a.y + in + 10 * s), 22 * s, clean::u32(clean::bad));
                        float tx = a.x + in + 36 * s, tw = b.x - in - bw * 2 - 22 * s - tx;
                        clean::draw_text(dl, clean::f_semibold, 15 * s, ImVec2(tx, a.y + in), clean::u32(clean::text), "Delete the game files?");
                        clean::draw_text(dl, clean::f_regular, 13 * s, ImVec2(tx, a.y + in + 22 * s), clean::u32(clean::text_dim),
                                    "Saves and settings stay, and your own game files aren't touched: you can set the game up "
                                    "again from them.", tw);
                        if (clean::button("cancel", "Cancel", ImVec2(b.x - in - bw * 2 - 10 * s, a.y + (h - bh) * 0.5f), ImVec2(bw, bh),
                                          clean::SECONDARY, s))
                            g_confirm_delete = false;
                        if (focus) ImGui::SetKeyboardFocusHere();
                        if (clean::button("yes", "Delete", ImVec2(b.x - in - bw, a.y + (h - bh) * 0.5f), ImVec2(bw, bh), clean::DANGER_SOLID, s,
                                          clean::I_TRASH)) {
                            bool ok = rt_remove_game_files(g_root.c_str());
                            check_title();
                            if (ok) set_job("Game files deleted.");
                            else set_job("Couldn't delete the game files", true, "They aren't in Reluxe's data folder, "
                                         "so they were left alone.");
                            g_confirm_delete = false, files_gb = -1;
                        }
                        y += h + 14 * s;
                    }
                    if (!job.empty()) y = job_card(dl, ImVec2(x0, y), W, s, job, job_hint, failed);
                    float bw = 140 * s, bh = 44 * s;
                    if (clean::button("done", "Done", ImVec2(x0 + W - bw, ds.y - 74 * s), ImVec2(bw, bh), clean::PRIMARY, s)) back = true;
                }
                if (g_confirm_delete && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                                         ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    g_confirm_delete = false;  // (B / Esc: back out of the question first)
                else if (!busy && !typing && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                                              ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
                    back = true;
                if (back && !busy) {
                    settings_save();
                    g_confirm_delete = false;
                    page = MAIN, g_refocus = SETUP;
                }
                static bool test_busy = getenv("LARECOMP_LAUNCHER_SHOT") && strstr(getenv("LARECOMP_LAUNCHER_SHOT"), ":extracting");
                if (busy || test_busy) {  // extracting: everything dimmed, a progress bar in front (input waits)
                    float f = test_busy ? 0.42f : extract_progress();
                    // (while the game code is built: what's happening, on whose files - runtime/gamebuild.c)
                    bool recompiling = g_build_frac >= 0;
                    int kind = test_busy ? SETUP_NEW : (int)g_setup_kind;
                    const char *title = recompiling ? (kind == SETUP_NEW ? "Recompiling the game" : "Updating the game")
                                        : kind == SETUP_EARLIER ? "Bringing over your game files" : "Setting up the game files";
                    const char *notes[] = {
                        !recompiling ? "From your earlier copy of Reluxe, which stays as it is."
                        : kind == SETUP_NEW ? "This only needs to be done once and may take a while."
                                            : "Once for this version; it may take a while. Your game files and saves stay."};
                    char line[200];
                    snprintf(line, sizeof line, "%s   %d%%", test_busy ? "Setting up the game files..." : job.c_str(),
                             (int)(f * 100));
                    progress_panel(ds, s, title, line, notes, recompiling || kind == SETUP_EARLIER ? 1 : 0, f);
                }
            }

            // the version (lower right), and save sync when it's on (lower left) - on the main page
            if (page == MAIN) {
                ImDrawList *dl = ImGui::GetWindowDrawList();
                float fs = 12.5f * s;
                std::string ver = std::string("Reluxe ") + LARECOMP_VERSION;
                ImVec2 vz = clean::measure(clean::f_regular, fs, ver.c_str());
                float fy = ds.y - 24 * s - vz.y;
                clean::draw_text(dl, clean::f_regular, fs, ImVec2(ds.x - 28 * s - vz.x, fy), clean::u32(clean::text_faint), ver.c_str());
                RecompSavesStatus st;
                recomp_saves_status(&st);  // (runtime/save_sync.c)
                if (st.phase != RECOMP_SAVES_OFF) {
                    bool warn = st.phase == RECOMP_SAVES_CONFLICT || st.phase == RECOMP_SAVES_FAILED;
                    std::string t = std::string("Save sync: ") + sync_word(st);
                    clean::draw_text(dl, clean::f_regular, fs, ImVec2(28 * s, fy), clean::u32(warn ? clean::warn : clean::text_faint), t.c_str());
                }
            }
            if (inter) ImGui::PopFont();
            ImGui::End();
            ImGui::PopStyleColor();
            osk_draw(g_font_menu, ds.y / 720.0f * 0.7f);  // (a text field activated with the controller)
            typed_before = ui_text_busy();

            {   // PLAY while the shader pre-load runs: it waits for it (not an online session's start: the others would
                // wait on this player - the pre-load goes on beside the game, its programs taken as they're built)
                int done = 0, total = 0;
                bool loading = vk_preload_progress(&done, &total);
                if (autoplay) play = true, autoplay = false;
                if (play && loading && !online_start) play = false, wait_shaders = true;
                if (wait_shaders && !loading) play = true, wait_shaders = false;
                if (wait_shaders) shaders_panel(ds, done, total);
            }

            {   // an update being installed (runtime/update.c): its progress in front
                if (updating) {
                    char line[160], title[80];
                    snprintf(title, sizeof title, "Updating to %s", upd.tag[0] == 'v' ? upd.tag + 1 : upd.tag);
                    if (upd_s == UPD_DOWNLOADING && upd.size)
                        snprintf(line, sizeof line, "Downloading: %.0f of %.0f MB", upd_f * upd.size / 1e6, upd.size / 1e6);
                    else snprintf(line, sizeof line, upd_s == UPD_DOWNLOADING ? "Downloading..." :
                                                     upd_s == UPD_INSTALLING ? "Installing..." : "Restarting...");
                    const char *notes[] = {"Your game files, saves and settings stay."};
                    progress_panel(ds, ds.y / 1080.0f, title, line, notes, 1, upd_s == UPD_DOWNLOADING ? upd_f : 1);
                }
            }

            ImGui::Render();
            ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)vk_frame_cmd());
            bool shot = shot_at && ++frame == shot_at;
            ls_step("presenting the frame");
            vk_frame_end(shot ? getenv("LARECOMP_SHOT_PATH") ? getenv("LARECOMP_SHOT_PATH") : "build/launcher.png" : NULL);
            ls_step("drawing");
            if (shot) exit(0);
            // a game chosen: the fade out first, then the game (the frames until then keep drawing it)
            static const char *close_test = getenv("LARECOMP_LAUNCHER_CLOSE");  // (test: PLAY at that frame, with
            if (close_test && frame == atol(close_test)) play = true;              //  LARECOMP_LAUNCHER_SHOT's count)
            double now_s = SDL_GetTicksNS() / 1e9;
            if (play && !g_fade_instant && g_close_t0 < 0) g_close_t0 = now_s, play = false;
            else if (g_close_t0 >= 0 && now_s - g_close_t0 >= FADE_OUT_S + 0.05) play = true;
            static int restart_in = 3;  // (installed: "Restarting..." on screen, then the new version)
            if (upd_s == UPD_DONE && --restart_in <= 0) {
                settings_save();
                update_restart();
            }
        }
    }
    // play: hand the window to the game
    g_ls_step.store(nullptr);
    g_settings.last_title = title_index();
    settings_save();
    hero_free();
    vk_imgui_backend_shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(prev_ctx);
    g_start_screen = 0;
}
