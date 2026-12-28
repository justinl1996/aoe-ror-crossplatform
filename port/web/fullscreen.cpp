// Full screen in the browser: the start menu's button (src/scr_main.cpp) and
// Alt+Enter. The whole page goes full screen, and shell.html's style scales
// the canvas to fit.

#include "../../include/surface.h"

#include <emscripten.h>

int surface_can_fullscreen(void) {
    return EM_ASM_INT({ return document.fullscreenEnabled ? 1 : 0; });
}

int surface_is_fullscreen(void) {
    return EM_ASM_INT({ return document.fullscreenElement ? 1 : 0; });
}

void surface_toggle_fullscreen(void) {
    // The game handles a click or key in the next frame, soon enough for the
    // browser to count it as the user's.
    EM_ASM({
        if (document.fullscreenElement) {
            document.exitFullscreen();
            return;
        }
        document.documentElement.requestFullscreen().then(function() {
            // Escape is a key in the game. Where the browser allows it, a
            // press goes to the game and holding it leaves full screen.
            if (navigator.keyboard && navigator.keyboard.lock)
                return navigator.keyboard.lock(['Escape']);
        }).catch(function(err) { console.warn('Full screen failed', err); });
    });
}
