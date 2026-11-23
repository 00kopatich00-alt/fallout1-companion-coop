#include "int/movie.h"
#include "game/gfx.h"
#include "game/gfx_hd.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <thread>

#include <SDL.h>
#include <unordered_map>
#include <vector>

#include "game/art.h"
#include "game/coop_autotest.h"
#include "game/gconfig.h"
#include "game/light.h"
#include "game/map.h"
#include "game/object.h"
#include "game/scripts.h"
#include "game/tile.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/input.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/svga.h"

namespace fallout {

static int gfx_mode_value = GFX_ORIGINAL;

static const char* const kGfxNames[GFX_MODE_COUNT] = { "ORIGINAL", "ORIGINAL + LIGHTING", "UPSCALED", "UPSCALED + LIGHTING" };

// --- The light field ------------------------------------------------------------------------------------------
// A grid over the screen (a point every kCell pixels) holding the light's colour (r, g, b; 1.0 = as drawn).

static const int kCell = 8;
static int grid_w = 0;
static int grid_h = 0;
static std::vector<float> grid_l;      // brightness from the game's own light (per tile)
static std::vector<float> grid_tint;   // coloured light: r, g, b sums (weighted)
static std::vector<float> grid_tintw;  // and their weights
static std::vector<uint16_t> grid_rgb; // final multiplier per point and channel, x256
static std::vector<uint8_t> grid_roof;  // a roof is drawn at this point
static std::vector<uint8_t> mask;      // 1 = this pixel shows the world
static std::vector<uint32_t> lit;      // the lit picture handed to the screen
static std::vector<uint32_t> big;      // UPSCALED: the 2x picture
static std::vector<uint32_t> last_frame; // the last picture shown (lit or not), for tests
static int last_w = 0;
static int last_h = 0;

// The average colour of an object's picture (what colour its light has); by FID.
struct LightColour {
    float r, g, b;
    bool coloured;
};
static std::unordered_map<int, LightColour> colour_cache;

static LightColour gfx_light_colour(Object* object)
{
    auto it = colour_cache.find(object->fid);
    if (it != colour_cache.end()) {
        return it->second;
    }
    LightColour colour = { 1.0f, 1.0f, 1.0f, false };
    CacheEntry* handle = NULL;
    Art* art = art_ptr_lock(object->fid, &handle);
    if (art != NULL) {
        unsigned char* data = art_frame_data(art, 0, 0);
        int width = art_frame_width(art, 0, 0);
        int height = art_frame_length(art, 0, 0);
        double sr = 0, sg = 0, sb = 0, sw = 0;
        for (int i = 0; data != NULL && i < width * height; i++) {
            int index = data[i];
            if (index == 0) {
                continue;
            }
            double r = cmap[index * 3] / 63.0;
            double g = cmap[index * 3 + 1] / 63.0;
            double b = cmap[index * 3 + 2] / 63.0;
            double hi = std::max(r, std::max(g, b));
            double lo = std::min(r, std::min(g, b));
            // Bright, saturated pixels say most about the light's colour (a flame, not its brazier).
            double weight = hi * hi * (0.2 + (hi - lo));
            sr += r * weight;
            sg += g * weight;
            sb += b * weight;
            sw += weight;
        }
        art_ptr_unlock(handle);
        if (sw > 0) {
            double r = sr / sw, g = sg / sw, b = sb / sw;
            double hi = std::max(r, std::max(g, b));
            double lo = std::min(r, std::min(g, b));
            if (hi > 0.05 && (hi - lo) / hi > 0.18) {
                colour.r = static_cast<float>(r / hi);
                colour.g = static_cast<float>(g / hi);
                colour.b = static_cast<float>(b / hi);
                colour.coloured = true;
            }
        }
    }
    colour_cache[object->fid] = colour;
    return colour;
}

static void gfx_box_blur(std::vector<float>& values, int w, int h, int stride, int channels)
{
    std::vector<float> tmp(values.size());
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                for (int c = 0; c < channels; c++) {
                    float sum = 0;
                    int n = 0;
                    for (int dx = -1; dx <= 1; dx++) {
                        int xx = x + dx;
                        if (xx >= 0 && xx < w) {
                            sum += values[(y * stride + xx) * channels + c];
                            n++;
                        }
                    }
                    tmp[(y * stride + x) * channels + c] = sum / n;
                }
            }
        }
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                for (int c = 0; c < channels; c++) {
                    float sum = 0;
                    int n = 0;
                    for (int dy = -1; dy <= 1; dy++) {
                        int yy = y + dy;
                        if (yy >= 0 && yy < h) {
                            sum += tmp[(yy * stride + x) * channels + c];
                            n++;
                        }
                    }
                    values[(y * stride + x) * channels + c] = sum / n;
                }
            }
        }
    }
}

static unsigned int light_version = 0;

// True when rebuilt (light_version goes up).
static bool gfx_build_light(int width, int height)
{
    static int lastElevation = -99;
    static int lastCenter = -1;
    static int lastAmbient = -1;
    static int lastClock = -1;
    static int lastRoof = -1;
    static int lastW = 0;
    static int lastH = 0;
    static int lastMapIndex = -99;
    static unsigned int lastSerial = ~0u;
    int ambientNow = light_get_ambient();
    int clockNow = game_time_hour();
    int roofNow = tile_roof_visible();
    int mapNow = map_get_index_number();
    unsigned int serialNow = light_tiles_serial;
    if (lastElevation == map_elevation && lastCenter == tile_center_tile && lastAmbient == ambientNow && lastClock == clockNow
        && lastRoof == roofNow && lastW == width && lastH == height && lastMapIndex == mapNow && lastSerial == serialNow && !grid_rgb.empty()) {
        return false;
    }
    lastElevation = map_elevation;
    lastCenter = tile_center_tile;
    lastAmbient = ambientNow;
    lastClock = clockNow;
    lastRoof = roofNow;
    lastW = width;
    lastH = height;
    lastMapIndex = mapNow;
    lastSerial = serialNow;
    light_version++;

    grid_w = width / kCell + 2;
    grid_h = height / kCell + 2;
    size_t points = static_cast<size_t>(grid_w) * grid_h;
    grid_l.assign(points, 1.0f);
    grid_tint.assign(points * 3, 0.0f);
    grid_tintw.assign(points, 0.0f);
    grid_rgb.resize(points * 3);

    int elevation = map_elevation;
    int ambient = light_get_ambient();
    for (int gy = 0; gy < grid_h; gy++) {
        for (int gx = 0; gx < grid_w; gx++) {
            int tile = tile_num(gx * kCell, gy * kCell, elevation, true);
            int light = ambient;
            if (tile >= 0 && tile < HEX_GRID_SIZE) {
                light = std::max(ambient, light_get_tile(elevation, tile));
            }
            grid_l[gy * grid_w + gx] = std::min(light, LIGHT_LEVEL_MAX) / static_cast<float>(LIGHT_LEVEL_MAX);
        }
    }
    gfx_box_blur(grid_l, grid_w, grid_h, grid_w, 1);

    // Roofs: lit by the sky only, as in the original (the lamps inside a house don't light its roof). The game
    // says for any point of the screen whether a roof is drawn there.
    grid_roof.assign(points, 0);
    float ambientLevel = std::min(ambient, LIGHT_LEVEL_MAX) / static_cast<float>(LIGHT_LEVEL_MAX);
    // One pass over the roofs on screen (asking for every point separately was most of the frame time).
    square_roof_grid(elevation, kCell, 3, grid_w, grid_h, grid_roof.data());
    // A lone point between roof points (both sides, or above and below) is roof too.
    std::vector<uint8_t> filled = grid_roof;
    for (int gy = 1; gy < grid_h - 1; gy++) {
        for (int gx = 1; gx < grid_w - 1; gx++) {
            size_t p = static_cast<size_t>(gy) * grid_w + gx;
            if (!grid_roof[p] && ((grid_roof[p - 1] && grid_roof[p + 1]) || (grid_roof[p - grid_w] && grid_roof[p + grid_w]))) {
                filled[p] = 1;
            }
        }
    }
    grid_roof.swap(filled);
    for (size_t p = 0; p < points; p++) {
        if (grid_roof[p]) {
            grid_l[p] = ambientLevel;
        }
    }

    // Coloured light from the things that give light (not the player's own lamp).
    for (Object* object = obj_find_first_at(elevation); object != NULL; object = obj_find_next_at()) {
        if (object->lightDistance <= 0 || object->lightIntensity <= 0 || object->tile < 0 || object == obj_dude
            || (object->flags & OBJECT_HIDDEN) != 0) {
            continue;
        }
        LightColour colour = gfx_light_colour(object);
        if (!colour.coloured) {
            continue;
        }
        int sx = 0;
        int sy = 0;
        tile_coord(object->tile, &sx, &sy, elevation);
        sx += 16;
        sy += 8;
        float radius = static_cast<float>(object->lightDistance) + 1.0f;
        float strength = std::min(object->lightIntensity, LIGHT_LEVEL_MAX) / static_cast<float>(LIGHT_LEVEL_MAX);
        int reachX = static_cast<int>(radius * 24) + kCell;
        int reachY = static_cast<int>(radius * 12) + kCell;
        int gx0 = std::max(0, (sx - reachX) / kCell);
        int gx1 = std::min(grid_w - 1, (sx + reachX) / kCell);
        int gy0 = std::max(0, (sy - reachY) / kCell);
        int gy1 = std::min(grid_h - 1, (sy + reachY) / kCell);
        for (int gy = gy0; gy <= gy1; gy++) {
            for (int gx = gx0; gx <= gx1; gx++) {
                float dx = (gx * kCell - sx) / 24.0f;
                float dy = (gy * kCell - sy) / 12.0f;
                float d = sqrtf(dx * dx + dy * dy) / radius;
                if (d >= 1.0f) {
                    continue;
                }
                float w = strength * (1.0f - d) * (1.0f - d);
                size_t p = static_cast<size_t>(gy) * grid_w + gx;
                grid_tint[p * 3] += colour.r * w;
                grid_tint[p * 3 + 1] += colour.g * w;
                grid_tint[p * 3 + 2] += colour.b * w;
                grid_tintw[p] += w;
            }
        }
    }

    // Night: a cool, moonlit tint -- by the clock (19:00 dusk to full night at 22:00, dawn 5:00 to 7:00), and only
    // where it is dark (a cave is dark all day but has no moon; a lit town at night keeps more of its colour).
    int clock = game_time_hour();
    int minutes = (clock / 100) * 60 + clock % 100;
    float night;
    if (minutes >= 22 * 60 || minutes < 5 * 60) {
        night = 1.0f;
    } else if (minutes >= 19 * 60) {
        night = (minutes - 19 * 60) / 180.0f;
    } else if (minutes < 7 * 60) {
        night = 1.0f - (minutes - 5 * 60) / 120.0f;
    } else {
        night = 0.0f;
    }
    float dark = std::clamp((1.0f - ambient / static_cast<float>(LIGHT_LEVEL_MAX)) / 0.75f, 0.0f, 1.0f);
    float darkness = night * dark;
    float nightR = 1.0f - 0.14f * darkness;
    float nightG = 1.0f - 0.04f * darkness;
    float nightB = 1.0f + 0.12f * darkness;

    for (size_t p = 0; p < points; p++) {
        float l = grid_l[p];
        float r = nightR, g = nightG, b = nightB;
        float w = grid_roof[p] ? 0.0f : grid_tintw[p];
        if (w > 0.0001f) {
            float tr = grid_tint[p * 3] / w;
            float tg = grid_tint[p * 3 + 1] / w;
            float tb = grid_tint[p * 3 + 2] / w;
            float luma = 0.30f * tr + 0.59f * tg + 0.11f * tb;
            if (luma > 0.01f) {
                tr /= luma;
                tg /= luma;
                tb /= luma;
            }
            float s = std::min(0.55f, w * 0.9f);
            r = r * (1.0f - s) + std::min(tr, 1.8f) * s;
            g = g * (1.0f - s) + std::min(tg, 1.8f) * s;
            b = b * (1.0f - s) + std::min(tb, 1.8f) * s;
            // Near a light it is brighter too (a fire lights its surroundings).
            l = std::min(1.0f, l + 0.25f * std::min(w, 1.0f));
        }
        grid_rgb[p * 3] = static_cast<uint16_t>(std::clamp(l * r, 0.0f, 2.0f) * 256);
        grid_rgb[p * 3 + 1] = static_cast<uint16_t>(std::clamp(l * g, 0.0f, 2.0f) * 256);
        grid_rgb[p * 3 + 2] = static_cast<uint16_t>(std::clamp(l * b, 0.0f, 2.0f) * 256);
    }
    return true;
}

// The part of the screen showing the world: the map window, minus every window drawn over it.
static bool gfx_build_mask(int width, int height)
{
    if (display_win == -1) {
        return false;
    }
    Rect world;
    if (win_get_rect(display_win, &world) != 0) {
        return false;
    }
    Rect above[64];
    int count = win_rects_above(display_win, above, 64);
    // The same windows as last time: the same mask.
    static std::vector<Rect> lastRects;
    static int lastW = 0;
    static int lastH = 0;
    std::vector<Rect> rects;
    rects.push_back(world);
    for (int i = 0; i < count; i++) {
        rects.push_back(above[i]);
    }
    if (width == lastW && height == lastH && rects.size() == lastRects.size()
        && memcmp(rects.data(), lastRects.data(), rects.size() * sizeof(Rect)) == 0 && !mask.empty()) {
        return true;
    }
    lastRects = rects;
    lastW = width;
    lastH = height;
    mask.assign(static_cast<size_t>(width) * height, 0);
    auto fill = [width, height](const Rect& r, uint8_t value) {
        int x0 = std::max(0, r.ulx);
        int x1 = std::min(width - 1, r.lrx);
        int y0 = std::max(0, r.uly);
        int y1 = std::min(height - 1, r.lry);
        for (int y = y0; y <= y1; y++) {
            memset(&mask[static_cast<size_t>(y) * width + x0], value, x1 - x0 + 1);
        }
    };
    fill(world, 1);
    for (int i = 0; i < count; i++) {
        fill(above[i], 0);
    }
    return true;
}

// Rows of the picture shared out to the processor's cores (a 2x picture is two million pixels a frame).
template <typename Body>
static void gfx_parallel_rows(int rows, Body&& body)
{
    static const int threads = std::max(1, std::min(8, static_cast<int>(std::thread::hardware_concurrency())));
    if (threads == 1 || rows < 64) {
        body(0, rows);
        return;
    }
    int per = (rows + threads - 1) / threads;
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; t++) {
        int from = t * per;
        int to = std::min(rows, from + per);
        if (from < to) {
            pool.emplace_back([&body, from, to]() { body(from, to); });
        }
    }
    body(0, std::min(rows, per));
    for (std::thread& thread : pool) {
        thread.join();
    }
}

// One pixel row's light (between two grid rows), r g b per grid column.
static void gfx_light_row(int y, uint16_t* row)
{
    int gy = y / kCell;
    int fy = (y % kCell) * 256 / kCell;
    const uint16_t* a = &grid_rgb[static_cast<size_t>(gy) * grid_w * 3];
    const uint16_t* b = &grid_rgb[static_cast<size_t>(std::min(gy + 1, grid_h - 1)) * grid_w * 3];
    for (int i = 0; i < grid_w * 3; i++) {
        row[i] = static_cast<uint16_t>((a[i] * (256 - fy) + b[i] * fy) >> 8);
    }
}

static inline void gfx_light_at(const uint16_t* row, int x, int* lr, int* lg, int* lb)
{
    int gx = x / kCell;
    int fx = (x % kCell) * 256 / kCell;
    const uint16_t* l0 = &row[gx * 3];
    const uint16_t* l1 = &row[std::min(gx + 1, grid_w - 1) * 3];
    *lr = (l0[0] * (256 - fx) + l1[0] * fx) >> 8;
    *lg = (l0[1] * (256 - fx) + l1[1] * fx) >> 8;
    *lb = (l0[2] * (256 - fx) + l1[2] * fx) >> 8;
}

static inline uint32_t gfx_lit(uint32_t p, int lr, int lg, int lb)
{
    int r = std::min(255, static_cast<int>(((p >> 16) & 255) * lr) >> 8);
    int g = std::min(255, static_cast<int>(((p >> 8) & 255) * lg) >> 8);
    int b = std::min(255, static_cast<int>((p & 255) * lb) >> 8);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static const void* gfx_present_filter_inner(const void* pixels, int pitch, int width, int height, int* outPitch, int* outWidth, int* outHeight);

static const void* gfx_present_filter(const void* pixels, int pitch, int width, int height, int* outPitch, int* outWidth, int* outHeight)
{
    *outWidth = width;
    *outHeight = height;
    // A cutscene: shown as it is. Movies have no 2x art, and making the whole 2x picture (and sending it to the
    // graphics card) for each of their frames made the player drop frames: cutscenes were slideshows.
    if (moviePlaying()) {
        *outPitch = pitch;
        return pixels;
    }
    if (gfx_mode_value == GFX_ORIGINAL) {
        // For comparison: frames shown and the longest pause, every 10 seconds.
        static unsigned int origStart = 0;
        static unsigned int origFrames = 0;
        static unsigned int origLast = 0;
        static unsigned int origLongest = 0;
        static unsigned int origSlow = 0;
        unsigned int now = SDL_GetTicks();
        if (origLast != 0 && now - origLast < 5000) {
            origLongest = std::max(origLongest, now - origLast);
            origSlow += now - origLast > 33 ? 1 : 0;
        }
        origLast = now;
        origFrames++;
        if (now - origStart >= 10000) {
            if (origStart != 0) {
                debug_printf("\nCoop-gfx: ORIGINAL, %.1f fps; longest frame %u ms, %u frames over 33 ms\n", origFrames / 10.0, origLongest, origSlow);
            }
            origStart = now;
            origFrames = 0;
            origLongest = 0;
            origSlow = 0;
        }
        return pixels;
    }
    // Nothing on screen changed and the light is the same: the picture made last time.
    static unsigned int lastSerial = ~0u;
    static unsigned int lastLight = ~0u;
    static int lastMode = -1;
    static const void* lastShown = NULL;
    static int lastPitch = 0;
    static int lastOutW = 0;
    static int lastOutH = 0;
    static const void* lastPixels = NULL;
    static unsigned int framesShown = 0;
    framesShown++;
    // The longest pause between two frames, and how many took longer than 1/30 s (stutters).
    static unsigned int lastFrameAt = 0;
    static unsigned int longestGap = 0;
    static unsigned int slowFrames = 0;
    {
        unsigned int now = SDL_GetTicks();
        if (lastFrameAt != 0) {
            unsigned int gap = now - lastFrameAt;
            longestGap = std::max(longestGap, gap);
            slowFrames += gap > 33 ? 1 : 0;
        }
        lastFrameAt = now;
    }
    unsigned int serial = svga_frame_serial();
    bool lightChanged = gfx_lighting() && obj_dude != NULL && map_data.name[0] != '\0' && gfx_build_light(width, height);
    if (!lightChanged && !gfx_hd_ui_has_ready() && serial == lastSerial && light_version == lastLight && gfx_mode_value == lastMode && pixels == lastPixels
        && lastShown != NULL) {
        *outPitch = lastPitch;
        *outWidth = lastOutW;
        *outHeight = lastOutH;
        return lastShown;
    }
    unsigned int started = SDL_GetTicks();
    const void* shown = gfx_present_filter_inner(pixels, pitch, width, height, outPitch, outWidth, outHeight);
    int shownPitch = shown == pixels ? pitch : *outPitch;
    // How much it costs (the log, every 10 seconds): frames shown, pictures made, milliseconds per picture.
    {
        static unsigned int windowStart = 0;
        static unsigned int made = 0;
        static unsigned int spent = 0;
        static unsigned int worst = 0;
        unsigned int took = SDL_GetTicks() - started;
        made++;
        spent += took;
        worst = std::max(worst, took);
        if (SDL_GetTicks() - windowStart >= 10000) {
            if (windowStart != 0) {
                unsigned int loadMs = 0;
                int loads = 0;
                size_t hdBytes = 0;
                gfx_hd_load_stats(&loadMs, &loads, &hdBytes);
                unsigned int blitMs = 0;
                int blits = 0;
                gfx_hd_blit_stats(&blitMs, &blits);
                int ui[7] = { 0 };
                gfx_hd_ui_stats(ui);
                debug_printf("\nCoop-gfx-ui: art copies %d, frame %d, 2x %d, window %d; pixels at 2x %d; layers %d, art files %d\n",
                    ui[0], ui[1], ui[2], ui[3], ui[4], ui[5], ui[6]);
                debug_printf("\nCoop-gfx: %s, %.1f fps, %u pictures made in 10 s, %.1f ms each (worst %u ms), %dx%d; longest frame %u ms, %u frames over 33 ms; 2x art: %d files loaded in %u ms, %u MB in memory; 2x world drawing %u ms (%d pictures)\n",
                    kGfxNames[gfx_mode_value], framesShown / 10.0, made, made > 0 ? spent / static_cast<double>(made) : 0.0, worst, *outWidth, *outHeight,
                    longestGap, slowFrames, loads, loadMs, static_cast<unsigned int>(hdBytes >> 20), blitMs, blits);
            }
            longestGap = 0;
            slowFrames = 0;
            windowStart = SDL_GetTicks();
            framesShown = 0;
            made = 0;
            spent = 0;
            worst = 0;
        }
    }
    lastSerial = serial;
    lastLight = light_version;
    lastMode = gfx_mode_value;
    lastShown = shown;
    lastPitch = shownPitch;
    lastOutW = *outWidth;
    lastOutH = *outHeight;
    lastPixels = pixels;
    if (!autotest_active()) {
        return shown;
    }
    last_w = *outWidth;
    last_h = *outHeight;
    last_frame.resize(static_cast<size_t>(last_w) * last_h);
    for (int y = 0; y < last_h; y++) {
        memcpy(&last_frame[static_cast<size_t>(y) * last_w], static_cast<const uint8_t*>(shown) + static_cast<size_t>(y) * shownPitch, static_cast<size_t>(last_w) * 4);
    }
    return shown;
}

bool gfx_save_last_frame(const char* path)
{
    if (last_frame.empty()) {
        return false;
    }
    FILE* stream = fopen(path, "wb");
    if (stream == NULL) {
        return false;
    }
    int rowSize = (last_w * 3 + 3) & ~3;
    int dataSize = rowSize * last_h;
    uint8_t header[54];
    memset(header, 0, sizeof(header));
    header[0] = 'B';
    header[1] = 'M';
    auto put32 = [&header](int at, uint32_t v) {
        for (int i = 0; i < 4; i++) {
            header[at + i] = static_cast<uint8_t>(v >> (8 * i));
        }
    };
    put32(2, 54 + dataSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, last_w);
    put32(22, last_h);
    header[26] = 1;
    header[28] = 24;
    put32(34, dataSize);
    fwrite(header, 1, sizeof(header), stream);
    std::vector<uint8_t> row(rowSize, 0);
    for (int y = last_h - 1; y >= 0; y--) {
        for (int x = 0; x < last_w; x++) {
            uint32_t p = last_frame[static_cast<size_t>(y) * last_w + x];
            row[x * 3] = p & 255;
            row[x * 3 + 1] = (p >> 8) & 255;
            row[x * 3 + 2] = (p >> 16) & 255;
        }
        fwrite(row.data(), 1, rowSize, stream);
    }
    fclose(stream);
    return true;
}

// Under the mouse pointer: is this screen pixel the world's own (not the pointer's)? The world window's 1x pixel,
// in the current palette, compared with what is on screen.
static inline bool gfx_world_pixel(uint32_t screen, const uint8_t* worldBuf, int worldPitch, int x, int y, const uint32_t* palette)
{
    return worldBuf != NULL && (screen & 0xFFFFFF) == palette[worldBuf[static_cast<size_t>(y) * worldPitch + x]];
}

static const void* gfx_present_filter_inner(const void* pixels, int pitch, int width, int height, int* outPitch, int* outWidth, int* outHeight)
{
    Rect pointerRect;
    mouse_get_rect(&pointerRect);
    const uint8_t* worldBuf = display_win != -1 ? win_get_buf(display_win) : NULL;
    int worldPitch = display_win != -1 ? win_width(display_win) : 0;
    uint32_t screenPalette[256];
    svga_current_palette(screenPalette);
    if (gfx_mode_value == GFX_ORIGINAL) {
        return pixels;
    }
    // A map on screen (the world and its light); without one (menus, the Pip-Boy over a black screen...) only
    // UPSCALED has something to do: the interface.
    bool worldOk = obj_dude != NULL && map_data.name[0] != '\0' && win_is_shown(display_win) && gfx_build_mask(width, height)
        && !(gfx_lighting() && grid_rgb.empty());
    if (!worldOk && !gfx_upscaled()) {
        return pixels;
    }
    const bool lighting = worldOk && gfx_lighting();

    // UPSCALED: a picture twice the size -- the world from the 2x shadow, the interface from its 2x art where
    // there is some (gfx_hd.cc), everything else (text, the mouse pointer) smoothed (Scale2x).
    int shadowW = 0;
    int shadowH = 0;
    const uint8_t* shadowPx = worldOk && gfx_upscaled() && gfx_hd_active() ? gfx_hd_shadow(&shadowW, &shadowH) : NULL;
    if (gfx_upscaled()) {
        Rect pointer;
        mouse_get_rect(&pointer);
        uint32_t palette[256];
        svga_current_palette(palette);
        int W = width * 2;
        int H = height * 2;
        big.resize(static_cast<size_t>(W) * H);
        gfx_parallel_rows(height, [&](int yFrom, int yTo) {
            std::vector<uint16_t> lightRow(static_cast<size_t>(grid_w) * 3);
            for (int y = yFrom; y < yTo; y++) {
                const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pixels) + static_cast<size_t>(y) * pitch);
                const uint32_t* up = y > 0 ? reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(src) - pitch) : src;
                const uint32_t* down = y + 1 < height ? reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(src) + pitch) : src;
                const uint8_t* m = shadowPx != NULL ? &mask[static_cast<size_t>(y) * width] : NULL;
                if (lighting) {
                    gfx_light_row(y, lightRow.data());
                }
                bool pointerRow = y >= pointer.uly && y <= pointer.lry;
                for (int x = 0; x < width; x++) {
                    uint32_t* out0 = &big[static_cast<size_t>(y * 2) * W + x * 2];
                    uint32_t* out1 = out0 + W;
                    bool underPointer = pointerRow && x >= pointer.ulx && x <= pointer.lrx;
                    bool world = m != NULL && m[x] && x * 2 + 1 < shadowW && y * 2 + 1 < shadowH
                        && (!underPointer || gfx_world_pixel(src[x], worldBuf, worldPitch, x, y, screenPalette));
                    if (!world) {
                        // Scale2x: sharp edges for text and pixel art instead of blocks.
                        uint32_t p = src[x];
                        uint32_t a = up[x];
                        uint32_t d = down[x];
                        uint32_t c = x > 0 ? src[x - 1] : p;
                        uint32_t b = x + 1 < width ? src[x + 1] : p;
                        out0[0] = c == a && c != d && a != b ? a : p;
                        out0[1] = a == b && a != c && b != d ? b : p;
                        out1[0] = d == c && d != b && c != a ? c : p;
                        out1[1] = b == d && b != a && d != c ? d : p;
                        continue;
                    }
                    int lr = 256, lg = 256, lb = 256;
                    if (lighting) {
                        gfx_light_at(lightRow.data(), x, &lr, &lg, &lb);
                    }
                    const uint8_t* s0 = &shadowPx[static_cast<size_t>(y * 2) * shadowW + x * 2];
                    const uint8_t* s1 = s0 + shadowW;
                    out0[0] = gfx_lit(palette[s0[0]], lr, lg, lb);
                    out0[1] = gfx_lit(palette[s0[1]], lr, lg, lb);
                    out1[0] = gfx_lit(palette[s1[0]], lr, lg, lb);
                    out1[1] = gfx_lit(palette[s1[1]], lr, lg, lb);
                }
            }
        });
        // The interface's own 2x art.
        gfx_hd_ui_compose(pixels, pitch, width, height, big.data(), palette);
        // A talking head at 2x, where its pixels are still the ones drawn (not the glare, the frame, the pointer).
        Rect headRect;
        const uint8_t* head1 = NULL;
        const uint8_t* head2 = NULL;
        if (gfx_hd_head_area(&headRect, &head1, &head2)) {
            int hw = headRect.lrx - headRect.ulx + 1;
            int hh = headRect.lry - headRect.uly + 1;
            for (int y = 0; y < hh; y++) {
                int sy = headRect.uly + y;
                if (sy < 0 || sy >= height) {
                    continue;
                }
                const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pixels) + static_cast<size_t>(sy) * pitch);
                for (int x = 0; x < hw; x++) {
                    int sx = headRect.ulx + x;
                    if (sx < 0 || sx >= width || (src[sx] & 0xFFFFFF) != palette[head1[y * hw + x]]) {
                        continue;
                    }
                    const uint8_t* h = &head2[static_cast<size_t>(y * 2) * hw * 2 + x * 2];
                    uint32_t* out0 = &big[static_cast<size_t>(sy * 2) * W + sx * 2];
                    uint32_t* out1 = out0 + W;
                    out0[0] = 0xFF000000u | palette[h[0]];
                    out0[1] = 0xFF000000u | palette[h[1]];
                    out1[0] = 0xFF000000u | palette[h[hw * 2]];
                    out1[1] = 0xFF000000u | palette[h[hw * 2 + 1]];
                }
            }
        }
        // The mouse pointer last, over everything.
        gfx_hd_mouse_compose(width, height, big.data(), palette);
        *outWidth = W;
        *outHeight = H;
        *outPitch = W * 4;
        return big.data();
    }

    if (!lighting) {
        return pixels;
    }
    lit.resize(static_cast<size_t>(width) * height);
    gfx_parallel_rows(height, [&](int yFrom, int yTo) {
        std::vector<uint16_t> lightRow(static_cast<size_t>(grid_w) * 3);
        for (int y = yFrom; y < yTo; y++) {
            const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pixels) + static_cast<size_t>(y) * pitch);
            uint32_t* dst = &lit[static_cast<size_t>(y) * width];
            const uint8_t* m = &mask[static_cast<size_t>(y) * width];
            gfx_light_row(y, lightRow.data());
            for (int x = 0; x < width; x++) {
                bool underPointer = y >= pointerRect.uly && y <= pointerRect.lry && x >= pointerRect.ulx && x <= pointerRect.lrx;
                if (!m[x] || (underPointer && !gfx_world_pixel(src[x], worldBuf, worldPitch, x, y, screenPalette))) {
                    dst[x] = src[x];
                    continue;
                }
                int lr, lg, lb;
                gfx_light_at(lightRow.data(), x, &lr, &lg, &lb);
                dst[x] = gfx_lit(src[x], lr, lg, lb);
            }
        }
    });
    *outPitch = width * 4;
    return lit.data();
}

int gfx_debug_lights(bool lookAt)
{
    int coloured = 0;
    int total = 0;
    int firstTile = -1;
    for (Object* object = obj_find_first_at(map_elevation); object != NULL; object = obj_find_next_at()) {
        if (object->lightDistance <= 0 || object->lightIntensity <= 0 || object->tile < 0) {
            continue;
        }
        total++;
        LightColour colour = gfx_light_colour(object);
        if (colour.coloured) {
            coloured++;
            if (firstTile == -1) {
                firstTile = object->tile;
            }
        }
        debug_printf("\nCoop-gfx: light pid %d tile %d distance %d intensity %d -> %s (%.2f %.2f %.2f)\n", object->pid, object->tile,
            object->lightDistance, object->lightIntensity, colour.coloured ? "coloured" : "white", colour.r, colour.g, colour.b);
    }
    debug_printf("\nCoop-gfx: %d light(s), %d coloured\n", total, coloured);
    if (lookAt && firstTile != -1) {
        tile_set_center(firstTile, TILE_SET_CENTER_REFRESH_WINDOW);
    }
    return coloured;
}

// The full-colour lighting is put away for a later update (it still hitches while walking in UPSCALED): every
// mode asked for -- saved settings, the menu, F8, Ctrl+F8 -- comes without it. True brings it back.
static const bool kGfxLightingOffered = false;

static int gfx_offered_mode(int mode)
{
    mode = std::clamp(mode, 0, GFX_MODE_COUNT - 1);
    return kGfxLightingOffered ? mode : (mode & ~GFX_COLOURS);
}

void gfx_init()
{
    int mode = 0;
    if (config_get_value(&game_config, "graphics", "mode", &mode)) {
        gfx_mode_value = gfx_offered_mode(mode);
    }
    svga_set_present_filter(gfx_present_filter);
    debug_printf("\nCoop-gfx: graphics type %s\n", kGfxNames[gfx_mode_value]);
}

int gfx_mode()
{
    return gfx_mode_value;
}

void gfx_set_mode(int mode)
{
    gfx_mode_value = gfx_offered_mode(mode);
    config_set_value(&game_config, "graphics", "mode", gfx_mode_value);
    gconfig_save();
    // UPSCALED starts its 2x picture afresh (the whole view is drawn again into it).
    gfx_hd_reset();
    tile_refresh_display();
    debug_printf("\nCoop-gfx: graphics type %s\n", kGfxNames[gfx_mode_value]);
}

const char* gfx_cycle_mode()
{
    gfx_set_mode(kGfxLightingOffered ? (gfx_mode_value + 1) % GFX_MODE_COUNT : gfx_mode_value ^ GFX_UPSCALED);
    return kGfxNames[gfx_mode_value];
}

int gfx_world_light(int light)
{
    return gfx_lighting() ? LIGHT_LEVEL_MAX : light;
}

bool gfx_upscaled()
{
    return (gfx_mode_value & GFX_UPSCALED) != 0;
}

bool gfx_lighting()
{
    return (gfx_mode_value & GFX_COLOURS) != 0;
}

const char* gfx_toggle_upscaled()
{
    gfx_set_mode(gfx_mode_value ^ GFX_UPSCALED);
    return kGfxNames[gfx_mode_value];
}

const char* gfx_toggle_lighting()
{
    if (!kGfxLightingOffered) {
        return NULL;
    }
    gfx_set_mode(gfx_mode_value ^ GFX_COLOURS);
    return kGfxNames[gfx_mode_value];
}

const char* gfx_mode_name(int mode)
{
    return kGfxNames[std::clamp(mode, 0, GFX_MODE_COUNT - 1)];
}

} // namespace fallout
