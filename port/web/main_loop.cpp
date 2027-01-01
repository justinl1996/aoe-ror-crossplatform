// The browser build's main loop (workflow/docs/emscripten_port.md, Task 3).
//
// A browser page cannot loop forever: it runs a function once per frame
// and returns. RGE_Base_Game::run() is therefore driven here one pass at a
// time (RGE_Base_Game::run_step): each frame handles the waiting messages
// and does the game's idle work once, within a time budget, then returns to
// the browser.
//
// Browsers stop calling the frame function in a tab that is not visible. That
// would freeze a game in progress, and in multiplayer, which runs in lockstep,
// stall every player. During a game, and in multiplayer's menus too, a timer in
// a Web Worker, which browsers do not slow down in a hidden tab, takes over when
// the frame function has not been called for a while. While the page is visible
// the frame function runs the game, so that drawing keeps the display's pace; a
// timer drifts against it, which shows as uneven motion.

#include "../../include/basegame.h"
#include "../../include/surface.h"

#include <emscripten.h>

static RGE_Base_Game* web_game = 0;

// Files the game writes (settings, saved games, scenarios) reach IndexedDB
// when the main loop syncs /game, two seconds after the last write began
// (port/linux/crt.cpp and win32.cpp report writes).
enum { SYNC_DELAY_MS = 2000 };
static double web_last_write = 0;
static int web_sync_pending = 0;

extern "C" void web_note_file_write(void) {
    web_last_write = emscripten_get_now();
    web_sync_pending = 1;
}

static void web_sync_if_due(void) {
    if (web_sync_pending == 0 || emscripten_get_now() - web_last_write < SYNC_DELAY_MS)
        return;
    web_sync_pending = 0;
    EM_ASM({
        FS.syncfs(false, function(err) {
            if (err)
                console.warn('Saving the game folder to IndexedDB failed', err);
        });
    });
}

enum { FRAME_BUDGET_MS = 16 };

// One pass of the game: its waiting messages, then its idle work.
static void web_run_pass(void) {
    if (web_game == 0)
        return;
    web_sync_if_due();
    double start = emscripten_get_now();
    for (;;) {
        int exit_code = 0;
        int step = web_game->run_step(&exit_code);
        if (step == RGE_Base_Game::RunStepQuit) {
            emscripten_cancel_main_loop();
            RGE_Base_Game* game = web_game;
            web_game = 0;
            delete game;
            EM_ASM({
                if (Module.onGameExit)
                    Module.onGameExit($0);
            }, exit_code);
            return;
        }
        if (step == RGE_Base_Game::RunStepIdle || emscripten_get_now() - start > FRAME_BUDGET_MS)
            return;
    }
}

// The worker waits for a request, so that ticks never pile up while the game
// is busy (loading a map, say).
enum { WORKER_INTERVAL_MS = 16, FRAMES_SILENT_MS = 100 };

static int web_worker_running = 0;
static double web_last_frame = 0;

// clang-format off
EM_JS(int, web_worker_start, (int delay), {
    try {
        const source = 'onmessage = (e) => setTimeout(() => postMessage(0), e.data);';
        const url = URL.createObjectURL(new Blob([source], { type: 'text/javascript' }));
        const worker = Module.gameTimer = new Worker(url);
        URL.revokeObjectURL(url);
        worker.onmessage = () => {
            if (Module.gameTimer !== worker || ABORT)
                return;
            const next = _web_worker_tick();
            if (next > 0 && Module.gameTimer === worker)
                worker.postMessage(next);
        };
        worker.onerror = (e) => console.warn('The game timer failed', e.message);
        worker.postMessage(delay);
        return 1;
    } catch (e) {
        console.warn('No worker timer: the game stops while the tab is hidden', e);
        return 0;
    }
});

EM_JS(void, web_worker_stop, (void), {
    if (Module.gameTimer)
        Module.gameTimer.terminate();
    Module.gameTimer = null;
});
// clang-format on

// Start or stop the worker as games and multiplayer start and end.
static void web_update_driver(void) {
    int wanted = web_game != 0 && web_game->runs_in_background() != 0;
    if (wanted == web_worker_running)
        return;
    web_worker_running = wanted;
    if (wanted != 0)
        web_worker_start(WORKER_INTERVAL_MS);
    else
        web_worker_stop();
}

// Tell the page when a game starts and ends, for its statistics (shell.html).
static void web_report_game(void) {
    static int reported = 0;
    int playing = web_game != 0 ? web_game->game_in_progress() : 0;
    // A multiplayer game that loses its session is still the same game.
    if ((playing != 0) == (reported != 0))
        return;
    reported = playing;
    EM_ASM({
        if (Module.onGameState)
            Module.onGameState($0);
    }, playing);
}

// Returns the delay before the next tick, 0 for none.
extern "C" EMSCRIPTEN_KEEPALIVE int web_worker_tick(void) {
    double start = emscripten_get_now();
    if (start - web_last_frame < FRAMES_SILENT_MS)
        return WORKER_INTERVAL_MS;
    web_run_pass();
    web_report_game();
    web_update_driver();
    surface_set_background_running(web_worker_running);
    if (web_worker_running == 0) {
        // In a hidden tab the game has just become inactive, and no frame
        // will come: let it handle that now.
        web_run_pass();
        return 0;
    }
    double left = WORKER_INTERVAL_MS - (emscripten_get_now() - start);
    return left > 1 ? (int) left : 1;
}

static void web_frame(void) {
    web_run_pass();
    // After the pass: loading a map can take longer than FRAMES_SILENT_MS.
    web_last_frame = emscripten_get_now();
    web_report_game();
    web_update_driver();
    surface_set_background_running(web_worker_running);
}

void web_run_game(RGE_Base_Game* game) {
    web_game = game;
    // 0: the browser's frame rate; 1: never return (unwinds WinMain).
    emscripten_set_main_loop(web_frame, 0, 1);
}
