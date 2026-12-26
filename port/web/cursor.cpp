// The game's cursor, shown by the browser (surface_show_game_cursor).
//
// The game draws its cursor into the frame, at most every 34 ms during a
// game, and the browser shows the frame later still, so the drawn cursor
// trails the pointer. Here the cursor's picture becomes the canvas's CSS
// cursor, which the browser moves by itself, even while the game is busy.

#include "../../include/surface.h"
#include "../sdl/sdl_internal.h"

#include <emscripten.h>
#include <emscripten/html5.h>

// Browsers replace a larger cursor with the arrow wherever it would reach
// past the edge of the page, which is where the game scrolls the map.
enum { CURSOR_MAX_CSS_PIXELS = 32, CURSOR_MAX_SIDE = 64 };

static unsigned int shown_key = 0;  // 0: no game cursor shown

// clang-format off
EM_JS(void, web_cursor_set, (const unsigned int* pixels, int width, int height, int hot_x, int hot_y, double scale, double ratio), {
    // Scaled to device pixels here, without smoothing, like the canvas.
    const w = Math.max(1, Math.round(width * scale * ratio));
    const h = Math.max(1, Math.round(height * scale * ratio));
    const source = document.createElement('canvas');
    source.width = width;
    source.height = height;
    const image = new ImageData(width, height);
    const from = Number(pixels);
    image.data.set(HEAPU8.subarray(from, from + width * height * 4));
    source.getContext('2d').putImageData(image, 0, 0);
    const target = document.createElement('canvas');
    target.width = w;
    target.height = h;
    const context = target.getContext('2d');
    context.imageSmoothingEnabled = false;
    context.drawImage(source, 0, 0, w, h);
    const url = 'url("' + target.toDataURL() + '")';
    const hot = ' ' + Math.floor((hot_x + 0.5) * scale) + ' ' + Math.floor((hot_y + 0.5) * scale) + ', default';
    let css = 'image-set(' + url + ' ' + ratio + 'x)' + hot;
    if (ratio === 1 || !CSS.supports('cursor', css))
        css = url + hot;
    // shell.html applies the variable over the inline cursor SDL sets.
    Module.canvas.style.setProperty('--game-cursor', css);
    Module.canvas.classList.add('game-cursor');
});
// clang-format on

void surface_hide_game_cursor(void) {
    if (shown_key == 0)
        return;
    shown_key = 0;
    EM_ASM({ Module.canvas.classList.remove('game-cursor'); });
}

static unsigned int mix(unsigned int key, unsigned int value) {
    return (key ^ value) * 16777619u;
}

void surface_show_game_cursor(const unsigned char* bits, long pitch, long width, long height, long hot_x, long hot_y) {
    static unsigned int pixels[CURSOR_MAX_SIDE * CURSOR_MAX_SIDE];
    if (map_active() == 0 || width > CURSOR_MAX_SIDE || height > CURSOR_MAX_SIDE)
        return;

    // The part of the picture that is not transparent (index 0).
    long left = width;
    long top = height;
    long right = 0;
    long bottom = 0;
    for (long y = 0; y < height; ++y)
        for (long x = 0; x < width; ++x)
            if (bits[y * pitch + x] != 0) {
                if (x < left) left = x;
                if (x >= right) right = x + 1;
                if (y < top) top = y;
                bottom = y + 1;
            }
    if (left >= right)
        return;
    // The hot spot has to be inside the picture.
    if (hot_x < left) left = hot_x < 0 ? 0 : hot_x;
    if (hot_x >= right) right = hot_x >= width ? width : hot_x + 1;
    if (hot_y < top) top = hot_y < 0 ? 0 : hot_y;
    if (hot_y >= bottom) bottom = hot_y >= height ? height : hot_y + 1;
    int w = (int) (right - left);
    int h = (int) (bottom - top);

    double css_width = 0;
    double css_height = 0;
    emscripten_get_element_css_size("#canvas", &css_width, &css_height);
    double scale = css_width / map_game_width();
    if (css_height / map_game_height() < scale)
        scale = css_height / map_game_height();
    int longest = w > h ? w : h;
    if (scale <= 0)
        scale = 1;
    if (longest * scale > CURSOR_MAX_CSS_PIXELS)
        scale = (double) CURSOR_MAX_CSS_PIXELS / longest;
    double ratio = emscripten_get_device_pixel_ratio();

    // Hand it over only when something changed; that includes the palette.
    unsigned int key = 2166136261u;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            unsigned char index = bits[(top + y) * pitch + left + x];
            unsigned int argb = index != 0 ? present_color(index) : 0;
            unsigned int rgba = (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFF) | ((argb & 0xFF) << 16);
            pixels[y * w + x] = rgba;
            key = mix(key, rgba);
        }
    key = mix(mix(key, w), h);
    key = mix(mix(key, (unsigned int) (hot_x - left)), (unsigned int) (hot_y - top));
    key = mix(mix(key, (unsigned int) (scale * 4096)), (unsigned int) (ratio * 4096));
    if (key == 0)
        key = 1;
    if (key == shown_key)
        return;
    shown_key = key;
    web_cursor_set(pixels, w, h, (int) (hot_x - left), (int) (hot_y - top), scale, ratio);
}
