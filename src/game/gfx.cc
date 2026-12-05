#include "int/movie.h"
#include "game/gfx.h"
#include "game/gfx_hd.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <thread>

#include <SDL.h>
#include <unordered_map>
#include <vector>

#include "game/art.h"
#include "game/coop_autotest.h"
#include "game/critter.h"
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
static bool world_ready = false;

void gfx_set_world_ready(bool ready)
{
    world_ready = ready;
}

static const char* const kGfxNames[GFX_MODE_COUNT] = { "ORIGINAL", "ORIGINAL + LIGHTING", "UPSCALED", "UPSCALED + LIGHTING" };

// --- The light field ------------------------------------------------------------------------------------------
// A grid over the screen (a point every kCell pixels) holding the light's colour (r, g, b; 1.0 = as drawn).

static const int kCell = 8;
static int grid_w = 0;
static int grid_h = 0;
static std::vector<float> grid_l;      // brightness from the game's own light (per tile)
static std::vector<float> grid_tint;   // coloured light: r, g, b sums (weighted)
static std::vector<float> grid_tintw;  // and their weights
// Per point 4 values: the light's colour r, g, b (x256, 256 = white light) and its level (x256, 256 = full light,
// more = brighter than drawn). The level darkens through the game's own colour table, as the original does (its
// dark reds and browns at night), the colour tints on top.
static std::vector<uint16_t> grid_rgb;
static std::vector<uint16_t> grid_add; // light added per point and channel (the glow around a lamp or a fire), 0..255
// The parts that flicker (fires) kept apart, so each frame can make them anew cheaply.
static std::vector<float> pt_level;    // the level without the sources' lift
static std::vector<float> pt_lift;     // lift from steady sources (lamps, screens)
static std::vector<float> pt_lift_fire; // lift from fires
static std::vector<float> pt_glow;     // glow (r, g, b) from steady sources
static std::vector<float> pt_glow_fire; // and from fires
static bool fire_on_screen = false;
// The sun's colour (warm, golden at sunrise and sunset), x256: put into the palette once a frame, not every pixel.
static int sun_tint[3] = { 256, 256, 256 };
static float fire_flicker = 1.0f;
// The light sources on screen (where the pool's centre is, how far it reaches, how strong): people near one throw
// a shadow away from it (gfx_build_sun).
struct LightPoint {
    int x;
    int y;
    float radius; // hexes
    float power;
    Object* owner;
};
static std::vector<LightPoint> light_points;
static std::vector<int> grid_tile;      // the floor hex under each point (-1 off the map)
static std::vector<uint32_t> reach_stamp; // per hex: which source's light reached it (walls stop it)
static uint32_t reach_id = 0;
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

// --- Light sources ----------------------------------------------------------------------------------------------
// What gives light, by its picture: street lamps, floor and wall lamps, the bases' lights (by name); fires and
// screens (pictures with the palette's animated fire or monitor colours); anything the game itself gives a light
// to. Each throws a pool of light around it on the ground (warm for lamps and fires, cold for screens), strong at
// night and faint by day, and a soft glow at the source itself.

struct Emitter {
    bool gives = false;
    float r = 1.0f, g = 1.0f, b = 1.0f;
    float radius = 0.0f; // hexes
    float power = 0.0f;  // 0..1
    int glowX = 0;       // the glowing part, in the frame (from its top-left corner)
    int glowY = 0;
    int glowRadius = 0;  // pixels
    bool fire = false;   // flickers
    const char* kind = "";
};
static std::unordered_map<int, Emitter> emitter_cache;

static Emitter gfx_emitter_of(Object* object)
{
    auto it = emitter_cache.find(object->fid);
    if (it != emitter_cache.end()) {
        return it->second;
    }
    Emitter e;
    int type = (FID_TYPE(object->fid));
    CacheEntry* handle = NULL;
    Art* art = (type == OBJ_TYPE_SCENERY || type == OBJ_TYPE_WALL || type == OBJ_TYPE_ITEM || type == OBJ_TYPE_MISC)
        ? art_ptr_lock(object->fid, &handle)
        : NULL;
    if (art != NULL) {
        char* path = art_get_name(object->fid);
        std::string name = path != NULL ? path : "";
        size_t slash = name.find_last_of("\\/");
        if (slash != std::string::npos) {
            name = name.substr(slash + 1);
        }
        for (char& ch : name) {
            ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
        }
        unsigned char* data = art_frame_data(art, 0, 0);
        int w = art_frame_width(art, 0, 0);
        int h = art_frame_length(art, 0, 0);
        long fireX = 0, fireY = 0, fire = 0, screenX = 0, screenY = 0, screen = 0, slimeX = 0, slimeY = 0, slime = 0, blueX = 0, blueY = 0, blue = 0, brightX = 0, brightY = 0, bright = 0;
        for (int y = 0; data != NULL && y < h; y++) {
            for (int x = 0; x < w; x++) {
                int c = data[y * w + x];
                if (c >= 238 && c <= 247) {
                    fireX += x;
                    fireY += y;
                    fire++;
                } else if (c >= 229 && c <= 232) {
                    slimeX += x;
                    slimeY += y;
                    slime++;
                } else if (c >= 248 && c <= 253) {
                    screenX += x;
                    screenY += y;
                    screen++;
                } else if (c != 0 && c < 229 && cmap[c * 3 + 2] >= 34 && cmap[c * 3 + 2] > cmap[c * 3] + 8) {
                    // A bright blue pixel: a screen showing something.
                    blueX += x;
                    blueY += y;
                    blue++;
                } else if (c != 0 && y < h / 2) {
                    int luma = cmap[c * 3] * 3 + cmap[c * 3 + 1] * 6 + cmap[c * 3 + 2];
                    if (luma > 480) {
                        brightX += x;
                        brightY += y;
                        bright++;
                    }
                }
            }
        }
        auto has = [&name](const char* part) { return name.find(part) != std::string::npos; };
        auto starts = [&name](const char* part) { return name.compare(0, strlen(part), part) == 0; };
        static const char* const kLamps[] = { "strlit", "stplit", "flamp", "wlamp", "mblight", "junklit" };
        bool lamp = false;
        for (const char* prefix : kLamps) {
            lamp = lamp || name.compare(0, strlen(prefix), prefix) == 0;
        }
        if (lamp) {
            e.gives = true;
            e.r = 1.0f;
            e.g = 0.86f;
            e.b = 0.62f;
            e.radius = 6.5f;
            e.power = 1.0f;
            e.glowX = bright > 0 ? static_cast<int>(brightX / bright) : w / 2;
            e.glowY = bright > 0 ? static_cast<int>(brightY / bright) : h / 6;
            e.glowRadius = 30;
            e.kind = "lamp";
        } else if ((has("comp") || has("monitr") || has("screens") || has("term") || has("console") || starts("scrblk") || has("secr") || has("secur"))
            && (screen >= 4 || blue >= 6 || bright >= 12)) {
            // (only a screen that is on: one showing a picture in the monitor colours or bright blue; a dark one
            // gives no light)
            // A computer, a bank of monitors: their screens' cold blue light (a computer's red buttons are drawn in
            // the fire colours: not a fire).
            e.gives = true;
            e.r = 0.45f;
            e.g = 0.75f;
            e.b = 1.0f;
            e.radius = has("screens") || has("monitr") ? 3.5f : 3.0f;
            e.power = 0.8f;
            long px = screen >= blue && screen >= bright ? screen : (blue >= bright ? blue : bright);
            e.glowX = static_cast<int>((px == screen ? screenX : (px == blue ? blueX : brightX)) / px);
            e.glowY = static_cast<int>((px == screen ? screenY : (px == blue ? blueY : brightY)) / px);
            e.glowRadius = 18;
            e.kind = "screen";
        } else if (starts("woodfire") || has("brazier") || has("torch") || (starts("barrel") && fire >= 40)) {
            // A camp fire, a burning barrel.
            e.gives = true;
            e.r = 1.0f;
            e.g = 0.58f;
            e.b = 0.28f;
            e.radius = 5.0f;
            e.power = 1.1f;
            e.fire = true;
            e.glowX = fire > 0 ? static_cast<int>(fireX / fire) : w / 2;
            e.glowY = fire > 0 ? static_cast<int>(fireY / fire) : h / 2;
            e.glowRadius = 34;
            e.kind = "fire";
        } else if (starts("glow")) {
            // The Glow's glowing doors and lifts: a sick green.
            e.gives = true;
            e.r = 0.55f;
            e.g = 1.0f;
            e.b = 0.45f;
            e.radius = 3.5f;
            e.power = 0.9f;
            e.glowX = w / 2;
            e.glowY = h / 2;
            e.glowRadius = 22;
            e.kind = "glow";
        } else if (has("sign") && (fire + screen + slime) >= 10) {
            // A neon sign (its tubes in the palette's animated colours): light in its own colour.
            // (red and orange tubes in the fire colours, blue ones in the screens')
            LightColour colour = gfx_light_colour(object);
            e.gives = true;
            e.r = fire >= screen + slime ? 1.0f : (colour.coloured ? colour.r : 0.6f);
            e.g = fire >= screen + slime ? 0.42f : (colour.coloured ? colour.g : 0.8f);
            e.b = fire >= screen + slime ? 0.32f : (colour.coloured ? colour.b : 1.0f);
            e.radius = 3.5f;
            e.power = 0.9f;
            long n = fire + screen + slime;
            e.glowX = static_cast<int>((fireX + screenX + slimeX) / n);
            e.glowY = static_cast<int>((fireY + screenY + slimeY) / n);
            e.glowRadius = 26;
            e.kind = "sign";
        } else if (fire >= 40 && !has("firehy") && !has("door")) {
            // Red warning lamps and the like (drawn in the fire colours): a small red glow, no fire.
            e.gives = true;
            e.r = 1.0f;
            e.g = 0.3f;
            e.b = 0.22f;
            e.radius = 2.0f;
            e.power = 0.45f;
            e.glowX = static_cast<int>(fireX / fire);
            e.glowY = static_cast<int>(fireY / fire);
            e.glowRadius = 18;
            e.kind = "redlight";
        } else if (screen >= 12) {
            e.gives = true;
            e.r = 0.45f;
            e.g = 0.75f;
            e.b = 1.0f;
            e.radius = 4.0f;
            e.power = 1.1f;
            e.glowX = static_cast<int>(screenX / screen);
            e.glowY = static_cast<int>(screenY / screen);
            e.glowRadius = 24;
            e.kind = "screen";
        } else if (slime >= 30) {
            // Glowing green goo.
            e.gives = true;
            e.r = 0.5f;
            e.g = 1.0f;
            e.b = 0.35f;
            e.radius = 3.0f;
            e.power = 0.8f;
            e.glowX = static_cast<int>(slimeX / slime);
            e.glowY = static_cast<int>(slimeY / slime);
            e.glowRadius = 20;
            e.kind = "slime";
        }
        art_ptr_unlock(handle);
        if (autotest_active() && (e.gives || bright + blue + screen > 0)) {
            debug_printf("\nCoop-gfx-source: %s -> %s (fire px %ld, screen px %ld, blue %ld, bright %ld, %dx%d)\n", name.c_str(),
                e.gives ? e.kind : "none", fire, screen, blue, bright, w, h);
        }
    }
    if (!e.gives && object->lightDistance > 0 && object->lightIntensity > 0 && object != obj_dude) {
        LightColour colour = gfx_light_colour(object);
        e.gives = true;
        e.r = colour.coloured ? colour.r : 1.0f;
        e.g = colour.coloured ? colour.g : 0.88f;
        e.b = colour.coloured ? colour.b : 0.70f;
        e.radius = static_cast<float>(object->lightDistance) + 1.0f;
        e.power = std::min(object->lightIntensity, LIGHT_LEVEL_MAX) / static_cast<float>(LIGHT_LEVEL_MAX);
        e.glowRadius = 0;
        // (not cached: the game's own light can change, a lamp switched off)
        return e;
    }
    emitter_cache[object->fid] = e;
    return e;
}

static unsigned int light_version = 0;
static float gfx_sun_strength(float* dayPart);
static float gfx_cloud(int wx, int wy);
static bool gfx_map_has_sky();
static float gfx_value_noise(float x, float y);

// The final level and glow per point: the steady part plus the fires' part at this frame's flicker.
static void gfx_apply_sources()
{
    size_t points = pt_level.size();
    for (size_t p = 0; p < points; p++) {
        float l = pt_level[p];
        float lift = pt_lift[p] + pt_lift_fire[p] * fire_flicker;
        if (lift > 0.0f) {
            // The dark is lifted most (a lamp at night), a lit place a little (a lamp by day hardly shows).
            l = std::min(1.35f, l + (1.0f - std::min(l, 1.0f)) * std::min(1.0f, lift * 1.3f) + 0.14f * std::min(lift, 1.0f));
        }
        grid_rgb[p * 4 + 3] = static_cast<uint16_t>(std::clamp(l, 0.0f, 2.0f) * 256);
        for (int c = 0; c < 3; c++) {
            float g = pt_glow[p * 3 + c] + pt_glow_fire[p * 3 + c] * fire_flicker;
            grid_add[p * 3 + c] = static_cast<uint16_t>(std::min(g, 170.0f));
        }
    }
}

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
        // Fires flicker: about 12 times a second, only while one is on screen.
        static unsigned int lastFlicker = 0;
        unsigned int now = SDL_GetTicks();
        if (fire_on_screen && now - lastFlicker >= 80) {
            lastFlicker = now;
            float t = now / 1000.0f;
            fire_flicker = 0.78f + 0.22f * (0.6f * gfx_value_noise(t * 7.0f, 0.5f) + 0.4f * gfx_value_noise(t * 17.0f, 3.5f));
            gfx_apply_sources();
            light_version++;
            return true;
        }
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
    grid_tile.assign(points, -1);
    grid_tint.assign(points * 3, 0.0f);
    grid_tintw.assign(points, 0.0f);
    grid_rgb.resize(points * 4);

    int elevation = map_elevation;
    int ambient = light_get_ambient();
    for (int gy = 0; gy < grid_h; gy++) {
        for (int gx = 0; gx < grid_w; gx++) {
            int tile = tile_num(gx * kCell, gy * kCell, elevation, true);
            grid_tile[gy * grid_w + gx] = tile >= 0 && tile < HEX_GRID_SIZE ? tile : -1;
            int light = ambient;
            if (tile >= 0 && tile < HEX_GRID_SIZE) {
                light = std::max(ambient, light_get_tile(elevation, tile));
            }
            grid_l[gy * grid_w + gx] = std::min(light, LIGHT_LEVEL_MAX) / static_cast<float>(LIGHT_LEVEL_MAX);
        }
    }
    // Softened a little but keeping its peaks: the game's own pools of light as bright as in the original.
    {
        std::vector<float> soft = grid_l;
        gfx_box_blur(soft, grid_w, grid_h, grid_w, 1);
        for (size_t p = 0; p < points; p++) {
            grid_l[p] = std::max(grid_l[p] * 0.85f, soft[p]) * 0.5f + std::max(grid_l[p], soft[p]) * 0.5f;
        }
    }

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

    // How dark it is here (0 broad day .. 1 a dark night or cave): lights matter more the darker it is. Indoors
    // (vaults, caves) the lamps and screens always count for something.
    float dark = std::clamp((1.0f - ambient / static_cast<float>(LIGHT_LEVEL_MAX)) / 0.75f, 0.0f, 1.0f);
    bool sky = gfx_map_has_sky();
    float sourceDark = sky ? dark : std::max(dark, 0.6f);

    // The light sources: a pool of light on the ground around each, a glow at the source.
    pt_lift.assign(points, 0.0f);
    pt_lift_fire.assign(points, 0.0f);
    pt_glow.assign(points * 3, 0.0f);
    pt_glow_fire.assign(points * 3, 0.0f);
    fire_on_screen = false;
    light_points.clear();
    // The player's own light (a lantern's worth, the pool around them at night): it throws other people's shadows.
    if (obj_dude != NULL && obj_dude->tile >= 0 && obj_dude->lightDistance > 0 && obj_dude->lightIntensity > 0) {
        int dudeX = 0;
        int dudeY = 0;
        tile_coord(obj_dude->tile, &dudeX, &dudeY, elevation);
        float power = std::min(obj_dude->lightIntensity, LIGHT_LEVEL_MAX) / static_cast<float>(LIGHT_LEVEL_MAX);
        light_points.push_back({ dudeX + 16 + obj_dude->x, dudeY + 8 + obj_dude->y, static_cast<float>(obj_dude->lightDistance) + 1.0f,
            power * dark, obj_dude });
    }
    for (Object* object = obj_find_first_at(elevation); object != NULL; object = obj_find_next_at()) {
        if (object->tile < 0 || object == obj_dude || (object->flags & OBJECT_HIDDEN) != 0) {
            continue;
        }
        Emitter e = gfx_emitter_of(object);
        if (!e.gives) {
            continue;
        }
        CacheEntry* handle = NULL;
        Art* art = art_ptr_lock(object->fid, &handle);
        if (art == NULL) {
            continue;
        }
        int fw = art_frame_width(art, object->frame, object->rotation);
        int fh = art_frame_length(art, object->frame, object->rotation);
        int footX = 0;
        int footY = 0;
        tile_coord(object->tile, &footX, &footY, elevation);
        footX += 16 + art->xOffsets[object->rotation] + object->x;
        footY += 8 + art->yOffsets[object->rotation] + object->y;
        art_ptr_unlock(handle);
        int left = footX - fw / 2;
        int top = footY - (fh - 1);
        // The pool lies on the ground under the glowing part (a street lamp's head hangs over the road).
        int sx = e.glowRadius > 0 ? left + e.glowX : footX;
        int sy = footY;
        float radius = e.radius;
        int reachX = static_cast<int>(radius * 24) + kCell;
        int reachY = static_cast<int>(radius * 12) + kCell;
        if (sx + reachX < 0 || sx - reachX > width || sy + reachY < 0 || top - 64 > height) {
            continue;
        }
        bool fire = e.fire;
        fire_on_screen = fire_on_screen || fire;
        std::vector<float>& lift = fire ? pt_lift_fire : pt_lift;
        std::vector<float>& glow = fire ? pt_glow_fire : pt_glow;
        float poolPower = e.power * (0.06f + 0.94f * sourceDark);
        light_points.push_back({ sx, sy, radius, poolPower, object });
        // Where its light gets to: hex by hex from the source, stopped by walls and solid scenery (the hex of a
        // wall itself is lit: its face is).
        if (reach_stamp.size() != HEX_GRID_SIZE) {
            reach_stamp.assign(HEX_GRID_SIZE, 0);
        }
        reach_id++;
        {
            static std::vector<std::pair<int, int>> queue;
            queue.clear();
            int maxSteps = static_cast<int>(radius * 1.6f) + 2;
            reach_stamp[object->tile] = reach_id;
            queue.push_back({ object->tile, 0 });
            for (size_t qi = 0; qi < queue.size(); qi++) {
                int tile = queue[qi].first;
                int steps = queue[qi].second;
                if (steps > 0 && obj_sight_blocking_at(object, tile, elevation) != NULL) {
                    continue;
                }
                if (steps >= maxSteps) {
                    continue;
                }
                for (int rotation = 0; rotation < ROTATION_COUNT; rotation++) {
                    int next = tile_num_in_direction(tile, rotation, 1);
                    if (next >= 0 && next < HEX_GRID_SIZE && reach_stamp[next] != reach_id) {
                        reach_stamp[next] = reach_id;
                        queue.push_back({ next, steps + 1 });
                    }
                }
            }
        }
        auto reached = [&](int gx, int gy, int below) {
            for (int k = 0; k <= below && gy + k < grid_h; k++) {
                int tile = grid_tile[static_cast<size_t>(gy + k) * grid_w + gx];
                if (tile >= 0 && reach_stamp[tile] == reach_id) {
                    return true;
                }
            }
            return false;
        };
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
                if (!reached(gx, gy, 9)) {
                    continue;
                }
                // Bright near the source, a long soft tail (closer to how a real light falls off than a cone).
                float fall = (1.0f - d * d) * (1.0f - d * d) * (0.6f + 0.4f / (1.0f + 6.0f * d * d));
                float w = poolPower * fall;
                size_t p = static_cast<size_t>(gy) * grid_w + gx;
                grid_tint[p * 3] += e.r * w;
                grid_tint[p * 3 + 1] += e.g * w;
                grid_tint[p * 3 + 2] += e.b * w;
                grid_tintw[p] += w;
                lift[p] += w;
                // A little light in the air too: a pool shows even on black asphalt (which no light can brighten).
                float air = 40.0f * w * sourceDark;
                glow[p * 3] += e.r * air;
                glow[p * 3 + 1] += e.g * air;
                glow[p * 3 + 2] += e.b * air;
            }
        }
        if (e.glowRadius > 0) {
            int cx = left + e.glowX;
            int cy = top + e.glowY;
            float amount = 115.0f * e.power * (0.08f + 0.92f * sourceDark);
            int r = e.glowRadius;
            for (int gy = std::max(0, (cy - r) / kCell); gy <= std::min(grid_h - 1, (cy + r) / kCell + 1); gy++) {
                for (int gx = std::max(0, (cx - r) / kCell); gx <= std::min(grid_w - 1, (cx + r) / kCell + 1); gx++) {
                    float dx = static_cast<float>(gx * kCell - cx);
                    float dy = static_cast<float>(gy * kCell - cy);
                    float d = sqrtf(dx * dx + dy * dy) / r;
                    if (d >= 1.0f) {
                        continue;
                    }
                    if (!reached(gx, gy, 20)) {
                        continue;
                    }
                    // A bright core and a wide halo.
                    float w = amount * ((1.0f - d) * (1.0f - d) * 0.6f + 0.4f / (1.0f + 30.0f * d * d) * (1.0f - d));
                    size_t p = static_cast<size_t>(gy) * grid_w + gx;
                    glow[p * 3] += e.r * w;
                    glow[p * 3 + 1] += e.g * w;
                    glow[p * 3 + 2] += e.b * w;
                }
            }
        }
    }

    // Day in the open: the sun's light a little warm (golden near sunrise and sunset), and the clouds' broad
    // patches on the ground (fixed to the world: they move with it when the view scrolls). The night keeps the
    // game's own colours (its dark reds and browns): no tint of its own.
    float dayPart = 0.0f;
    float sun = gfx_sun_strength(&dayPart);
    float golden = sun * std::clamp(1.0f - std::min(dayPart, 1.0f - dayPart) / 0.14f, 0.0f, 1.0f);
    float sunR = 1.0f + 0.04f * sun + 0.08f * golden;
    float sunG = 1.0f + 0.01f * sun + 0.01f * golden;
    float sunB = 1.0f - 0.05f * sun - 0.12f * golden;
    sun_tint[0] = static_cast<int>(sunR * 256);
    sun_tint[1] = static_cast<int>(sunG * 256);
    sun_tint[2] = static_cast<int>(sunB * 256);
    int worldX = 0;
    int worldY = 0;
    tile_coord(0, &worldX, &worldY, elevation);

    grid_add.assign(points * 3, 0);
    pt_level.assign(points, 1.0f);
    for (size_t p = 0; p < points; p++) {
        float l = grid_l[p];
        if (sun > 0.0f && !grid_roof[p]) {
            int gx = static_cast<int>(p % grid_w);
            int gy = static_cast<int>(p / grid_w);
            l *= 1.0f + 0.08f * sun * gfx_cloud(gx * kCell - worldX, gy * kCell - worldY);
        }
        float r = 1.0f;
        float g = 1.0f;
        float b = 1.0f;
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
            // The light's colour shows the more the nearer.
            float s = std::min(0.55f, w * 0.85f);
            r = r * (1.0f - s) + std::min(tr, 1.7f) * s;
            g = g * (1.0f - s) + std::min(tg, 1.7f) * s;
            b = b * (1.0f - s) + std::min(tb, 1.7f) * s;
        }
        if (grid_roof[p]) {
            pt_lift[p] = 0.0f;
            pt_lift_fire[p] = 0.0f;
            for (int c = 0; c < 3; c++) {
                pt_glow[p * 3 + c] = 0.0f;
                pt_glow_fire[p * 3 + c] = 0.0f;
            }
        }
        pt_level[p] = l;
        grid_rgb[p * 4] = static_cast<uint16_t>(std::clamp(r, 0.0f, 2.0f) * 256);
        grid_rgb[p * 4 + 1] = static_cast<uint16_t>(std::clamp(g, 0.0f, 2.0f) * 256);
        grid_rgb[p * 4 + 2] = static_cast<uint16_t>(std::clamp(b, 0.0f, 2.0f) * 256);
    }
    gfx_apply_sources();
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

// --- Sunlight (the lighting modes, outdoors by day) -----------------------------------------------------------
// The things standing in the world (people, scenery, walls) throw shadows on the ground, their direction and
// length by the clock (long to the left in the morning, short at noon, long to the right in the evening), soft at
// the edges and fainter towards their tips; the ground has broad, faint patches of light and shade (clouds). Only
// on the open-air maps, and fading out at dusk and when the map is dark.

// Maps under a roof or under ground: no sun.
static bool gfx_map_has_sky()
{
    static const char* const kIndoor[] = {
        "BROHD12", "BROHD34", "CAVES", "CHILDRN2", "DETHCLAW", "GLOW1", "GLOW2", "MBSTRG12", "MBVATS12", "MSTRLR12",
        "MSTRLR34", "VAULT13", "VAULTBUR", "VAULTNEC", "V13ENT",
    };
    char name[16];
    int n = 0;
    for (; map_data.name[n] != '\0' && map_data.name[n] != '.' && n < 15; n++) {
        name[n] = static_cast<char>(toupper(static_cast<unsigned char>(map_data.name[n])));
    }
    name[n] = '\0';
    for (const char* indoor : kIndoor) {
        if (strcmp(name, indoor) == 0) {
            return false;
        }
    }
    return true;
}

// 0 (night, under ground, a dark map) .. 1 (full day in the open); and the clock's place in the day (0 sunrise .. 1 sunset).
static float gfx_sun_strength(float* dayPart)
{
    int clock = game_time_hour();
    int minutes = (clock / 100) * 60 + clock % 100;
    const int rise = 6 * 60;
    const int set = 19 * 60 + 30;
    *dayPart = std::clamp((minutes - rise) / static_cast<float>(set - rise), 0.0f, 1.0f);
    if (map_data.name[0] == '\0' || !gfx_map_has_sky() || minutes <= rise || minutes >= set) {
        return 0.0f;
    }
    float ramp = std::min(1.0f, std::min(minutes - rise, set - minutes) / 60.0f);
    float ambient = light_get_ambient() / static_cast<float>(LIGHT_LEVEL_MAX);
    return ramp * std::clamp((ambient - 0.5f) / 0.35f, 0.0f, 1.0f);
}

static float gfx_hash01(int x, int y)
{
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return ((h ^ (h >> 16)) & 0xFFFF) / 65535.0f;
}

static float gfx_value_noise(float x, float y)
{
    int xi = static_cast<int>(floorf(x));
    int yi = static_cast<int>(floorf(y));
    float fx = x - xi;
    float fy = y - yi;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    float a = gfx_hash01(xi, yi) + (gfx_hash01(xi + 1, yi) - gfx_hash01(xi, yi)) * fx;
    float b = gfx_hash01(xi, yi + 1) + (gfx_hash01(xi + 1, yi + 1) - gfx_hash01(xi, yi + 1)) * fx;
    return a + (b - a) * fy;
}

// The clouds' light at a point of the world (screen pixel + the world's offset): -1 (shade) .. 1 (light).
static float gfx_cloud(int wx, int wy)
{
    float c = 0.65f * gfx_value_noise(wx / 170.0f, wy / 85.0f) + 0.35f * gfx_value_noise(wx / 60.0f + 17.3f, wy / 30.0f + 5.1f);
    return std::clamp((c - 0.5f) * 2.4f, -1.0f, 1.0f);
}

static std::vector<uint8_t> sun_shade; // per 1x screen pixel: the sun's shadow there (0 none .. 255 full)
static int sun_scale = 0;              // how dark a full shadow is (x256)

// True when the shadows changed.
static bool gfx_build_sun(int width, int height)
{
    static uint64_t lastSignature = 0;
    float dayPart = 0.0f;
    float strength = gfx_upscaled() ? gfx_sun_strength(&dayPart) : 0.0f;
    if (!gfx_upscaled()) {
        bool had = !sun_shade.empty();
        sun_shade.clear();
        sun_scale = 0;
        lastSignature = 0;
        return had;
    }
    // Long to the left in the morning, short and below at noon, long to the right in the evening.
    float arc = 3.14159265f * dayPart;
    float length = 0.35f + 0.55f * (1.0f - sinf(arc));
    float shearX = -cosf(arc) * length;
    float shearY = 0.30f;
    int elevation = map_elevation;

    // What throws a shadow, and where. Walls and scenery stand still: their shadows are made once for a view (and
    // a time of day); the people's are made again whenever one of them moves, and only around them.
    uint64_t staticSig = 1469598103934665603ull;
    uint64_t dynamicSig = 1469598103934665603ull;
    auto mixInto = [](uint64_t& sig, int64_t v) {
        sig = (sig ^ static_cast<uint64_t>(v)) * 1099511628211ull;
    };
    mixInto(staticSig, width);
    mixInto(staticSig, height);
    mixInto(staticSig, elevation);
    mixInto(staticSig, static_cast<int>(dayPart * 200));
    mixInto(staticSig, static_cast<int>(strength * 32));
    struct Caster {
        Object* object;
        int left;
        int top;
    };
    static std::vector<Caster> sceneryCasters;
    static std::vector<Caster> people;
    people.clear();
    int reach = static_cast<int>(400 * std::max(1.0f, fabsf(shearX)));
    // Where the screen is in the world (tile 0's place on screen moves when the view scrolls).
    int worldX = 0;
    int worldY = 0;
    tile_coord(0, &worldX, &worldY, elevation);
    int viewX = -worldX;
    int viewY = -worldY;
    const int kMargin = 256;
    static int bufX = 0;
    static int bufY = 0;
    static int bufW = 0;
    static int bufH = 0;
    static int bufElevation = -1;
    bool moveBuffer = bufElevation != elevation || bufW != width + 2 * kMargin || bufH != height + 2 * kMargin
        || viewX < bufX || viewY < bufY || viewX + width > bufX + bufW || viewY + height > bufY + bufH;
    if (moveBuffer) {
        bufElevation = elevation;
        bufW = width + 2 * kMargin;
        bufH = height + 2 * kMargin;
        bufX = viewX - kMargin;
        bufY = viewY - kMargin;
    }
    mixInto(staticSig, bufX);
    mixInto(staticSig, bufY);
    // Walls and scenery looked at twice a second (or when the view, the map or the time of day changes): looking
    // at every one of them every frame was most of the cost.
    static uint64_t keptStaticSig = 0;
    static uint64_t lastScanKey = 0;
    static unsigned int lastScan = 0;
    unsigned int nowTicks = SDL_GetTicks();
    bool scanScenery = staticSig != lastScanKey || nowTicks - lastScan >= 500;
    if (scanScenery) {
        sceneryCasters.clear();
        lastScanKey = staticSig;
        lastScan = nowTicks;
    }
    for (Object* object = obj_find_first_at(elevation); object != NULL; object = obj_find_next_at()) {
        int type = (FID_TYPE(object->fid));
        if (!scanScenery && type != OBJ_TYPE_CRITTER) {
            continue;
        }
        // Without the sun only the people have a shadow (the soft one under their feet, and away from lamps).
        if (strength <= 0.0f && type != OBJ_TYPE_CRITTER) {
            continue;
        }
        if ((type != OBJ_TYPE_CRITTER && type != OBJ_TYPE_SCENERY && type != OBJ_TYPE_WALL)
            || (object->flags & (OBJECT_HIDDEN | OBJECT_FLAT | OBJECT_TRANS_GLASS | OBJECT_TRANS_STEAM | OBJECT_TRANS_ENERGY | OBJECT_TRANS_RED)) != 0
            || object->tile < 0) {
            continue;
        }
        // Where it is drawn now (object->sx/sy are only updated when it is drawn: stale for things off screen).
        CacheEntry* handle = NULL;
        Art* art = art_ptr_lock(object->fid, &handle);
        if (art == NULL) {
            continue;
        }
        int fw = art_frame_width(art, object->frame, object->rotation);
        int fh = art_frame_length(art, object->frame, object->rotation);
        int screenX = 0;
        int screenY = 0;
        tile_coord(object->tile, &screenX, &screenY, object->elevation);
        screenX += 16 + art->xOffsets[object->rotation] + object->x;
        screenY += 8 + art->yOffsets[object->rotation] + object->y;
        art_ptr_unlock(handle);
        int left = screenX - fw / 2;
        int top = screenY - (fh - 1);
        bool person = type == OBJ_TYPE_CRITTER;
        if (person) {
            if (left > width + reach || left + fw < -reach || top > height + 64 || screenY < -reach) {
                continue;
            }
        } else {
            // (in the scenery's buffer's place: fixed to the world, not to the screen)
            left += viewX - bufX;
            top += viewY - bufY;
            screenY += viewY - bufY;
            if (left > bufW + reach || left + fw < -reach || top > bufH + 64 || screenY < -reach) {
                continue;
            }
        }
        (person ? people : sceneryCasters).push_back({ object, left, top });
        uint64_t& sig = person ? dynamicSig : staticSig;
        mixInto(sig, object->fid);
        mixInto(sig, object->frame);
        mixInto(sig, object->rotation);
        mixInto(sig, left);
        mixInto(sig, top);
    }
    if (scanScenery) {
        keptStaticSig = staticSig;
    } else {
        staticSig = keptStaticSig;
    }
    for (const LightPoint& light : light_points) {
        mixInto(dynamicSig, light.x);
        mixInto(dynamicSig, light.y);
        mixInto(dynamicSig, static_cast<int>(light.power * 64));
    }
    mixInto(dynamicSig, static_cast<int64_t>(staticSig));
    // (the shadows' darkness is in sun_shade itself: the sun's by its strength, the feet's always)
    sun_scale = static_cast<int>(256 * 0.40f);
    size_t pixels = static_cast<size_t>(width) * height;
    if (dynamicSig == lastSignature && sun_shade.size() == pixels) {
        return false;
    }
    lastSignature = dynamicSig;

    // One thing's shadows drawn into a buffer; the box they cover grows to take them in.
    struct Box {
        int x0, y0, x1, y1;
    };
    auto project = [&](const Caster& caster, std::vector<uint8_t>& into, int W, int H, Box* box) {
        Object* object = caster.object;
        CacheEntry* handle = NULL;
        Art* art = art_ptr_lock(object->fid, &handle);
        if (art == NULL) {
            return;
        }
        unsigned char* data = art_frame_data(art, object->frame, object->rotation);
        int fw = art_frame_width(art, object->frame, object->rotation);
        int fh = art_frame_length(art, object->frame, object->rotation);
        auto put = [&](int xx, int yy, uint8_t value) {
            uint8_t* cell = &into[static_cast<size_t>(yy) * W + xx];
            if (*cell < value) {
                *cell = value;
            }
            box->x0 = std::min(box->x0, xx);
            box->y0 = std::min(box->y0, yy);
            box->x1 = std::max(box->x1, xx + 1);
            box->y1 = std::max(box->y1, yy);
        };
        bool alive = (FID_TYPE(object->fid)) == OBJ_TYPE_CRITTER && !critter_is_dead(object);
        // A person's soft shadow right under the feet (the sky's, all day and night, indoors too).
        if (alive && data != NULL && fw > 0 && fh > 1) {
            int cx = caster.left + fw / 2;
            int cy = caster.top + fh - 2;
            int rx = std::max(8, fw * 2 / 5);
            const int ry = 5;
            for (int dy = -ry; dy <= ry; dy++) {
                int yy = cy + dy;
                if (yy < 0 || yy >= H) {
                    continue;
                }
                for (int dx = -rx; dx <= rx; dx++) {
                    int xx = cx + dx;
                    if (xx < 0 || xx >= W) {
                        continue;
                    }
                    float d = sqrtf((dx * dx) / static_cast<float>(rx * rx) + (dy * dy) / static_cast<float>(ry * ry));
                    if (d < 1.0f) {
                        put(xx, yy, static_cast<uint8_t>(150 * (1.0f - d * d)));
                    }
                }
            }
        }
        // Which way its shadows fall: the sun's (anything, by day in the open); and for a person, away from each
        // light near enough (longer the further from it, darker the stronger it is there).
        struct Ray {
            float shX;
            float shY;
            float power;
        };
        Ray rays[4];
        int rayCount = 0;
        if (strength > 0.0f) {
            rays[rayCount++] = { shearX, shearY, strength };
        }
        if (alive && fw > 0 && fh > 1) {
            int footX = caster.left + fw / 2;
            int footY = caster.top + fh - 1;
            for (const LightPoint& light : light_points) {
                if (light.owner == object || rayCount >= 4) {
                    continue;
                }
                // (a hex is 32 x 16 on screen; a light's pool shows about 1.7 times its radius in hexes)
                float ex = (footX - light.x) / 32.0f;
                float ey = (footY - light.y) / 16.0f;
                float d = sqrtf(ex * ex + ey * ey) / (light.radius * 1.7f);
                if (d >= 1.0f || d < 0.04f) {
                    continue;
                }
                float power = std::min(1.0f, light.power * 1.3f) * (1.0f - d) * (1.0f + d);
                if (power < 0.12f) {
                    continue;
                }
                // Direction on the ground (the screen's y is squeezed by half), back onto the screen.
                float gx = static_cast<float>(footX - light.x);
                float gy = static_cast<float>(footY - light.y) * 2.0f;
                float len = sqrtf(gx * gx + gy * gy);
                float along = 0.35f + 1.1f * d;
                rays[rayCount++] = { gx / len * along, gy / len * along * 0.5f, power };
            }
        }
        if (data != NULL && fw > 0 && fh > 1 && rayCount > 0) {
            // Each column stands on its own lowest pixel (a wall's foot runs along a slant, a tree's is its trunk);
            // a pixel's height is how far above that it is (capped: a tall wall's shadow doesn't cross the screen).
            static std::vector<int> foot;
            static std::vector<int> head;
            foot.assign(fw, -1);
            head.assign(fw, 0);
            for (int x = 0; x < fw; x++) {
                for (int ry = fh - 1; ry >= 0; ry--) {
                    if (data[static_cast<size_t>(ry) * fw + x] != 0) {
                        foot[x] = ry;
                        break;
                    }
                }
                while (foot[x] >= 0 && head[x] < foot[x] && data[static_cast<size_t>(head[x]) * fw + x] == 0) {
                    head[x]++;
                }
            }
            const int kMaxHeight = 64;
            for (int ri = 0; ri < rayCount; ri++) {
                const Ray& ray = rays[ri];
                for (int x = 0; x < fw; x++) {
                    if (foot[x] < 0) {
                        continue;
                    }
                    for (int ry = std::max(head[x], foot[x] - kMaxHeight); ry <= foot[x]; ry++) {
                        if (data[static_cast<size_t>(ry) * fw + x] == 0) {
                            continue;
                        }
                        int above = std::min(foot[x] - ry, kMaxHeight);
                        int dy = caster.top + foot[x] + static_cast<int>(above * ray.shY);
                        int dx = caster.left + x + static_cast<int>(lroundf(above * ray.shX));
                        if (dy < 0 || dy >= H || dx < 0 || dx + 1 >= W) {
                            continue;
                        }
                        // Fainter away from the foot (dark where it touches, soft at the tip, like a real shadow).
                        uint8_t value = static_cast<uint8_t>((235 - 165 * above / kMaxHeight) * ray.power);
                        // (rows squeezed together leave gaps sideways when the shadow leans: the next pixel too)
                        put(dx, dy, value);
                        put(dx + 1, dy, value);
                    }
                }
            }
        }
        art_ptr_unlock(handle);
    };

    // Soft edges: a box blur (radius 2, twice) across and down, inside a box of the buffer (the box's edges are
    // left empty around what is in it). Writes the blurred box into out (max with what is there when merging).
    const int r = 2;
    static std::vector<uint8_t> tmp;
    static std::vector<uint8_t> tmp2;
    auto blur = [&](std::vector<uint8_t>& buf, std::vector<uint8_t>& out, int W, Box b, bool merge) {
        int bw = b.x1 - b.x0;
        int bh = b.y1 - b.y0;
        if (bw <= 0 || bh <= 0) {
            return;
        }
        bool big = bw * bh > 40000;
        auto rows = [&](int count, auto&& body) {
            if (big) {
                gfx_parallel_rows(count, body);
            } else {
                body(0, count);
            }
        };
        // across: buf -> tmp -> tmp2, down: tmp2 -> tmp -> (buf as scratch) -> out
        for (int pass = 0; pass < 2; pass++) {
            std::vector<uint8_t>& from = pass == 0 ? buf : tmp;
            std::vector<uint8_t>& to = pass == 0 ? tmp : tmp2;
            rows(bh, [&](int yFrom, int yTo) {
                for (int y = b.y0 + yFrom; y < b.y0 + yTo; y++) {
                    const uint8_t* in = &from[static_cast<size_t>(y) * W];
                    uint8_t* o = &to[static_cast<size_t>(y) * W];
                    int sum = 0;
                    for (int x = b.x0 - r; x <= b.x0 + r; x++) {
                        sum += in[std::clamp(x, b.x0, b.x1 - 1)];
                    }
                    for (int x = b.x0; x < b.x1; x++) {
                        o[x] = static_cast<uint8_t>(sum / (2 * r + 1));
                        sum += in[std::min(x + r + 1, b.x1 - 1)] - in[std::max(x - r, b.x0)];
                    }
                }
            });
        }
        for (int pass = 0; pass < 2; pass++) {
            std::vector<uint8_t>& from = pass == 0 ? tmp2 : tmp;
            rows(bw, [&](int xFrom, int xTo) {
                for (int x = b.x0 + xFrom; x < b.x0 + xTo; x++) {
                    int sum = 0;
                    for (int y = b.y0 - r; y <= b.y0 + r; y++) {
                        sum += from[static_cast<size_t>(std::clamp(y, b.y0, b.y1 - 1)) * W + x];
                    }
                    for (int y = b.y0; y < b.y1; y++) {
                        uint8_t v = static_cast<uint8_t>(sum / (2 * r + 1));
                        sum += from[static_cast<size_t>(std::min(y + r + 1, b.y1 - 1)) * W + x]
                            - from[static_cast<size_t>(std::max(y - r, b.y0)) * W + x];
                        if (pass == 0) {
                            tmp[static_cast<size_t>(y) * W + x] = v;
                        } else {
                            uint8_t* cell = &out[static_cast<size_t>(y) * W + x];
                            *cell = merge ? std::max(*cell, v) : v;
                        }
                    }
                }
            });
        }
    };

    // Walls and scenery: once for this view and time of day.
    static std::vector<uint8_t> static_shade;
    static uint64_t lastStatic = 0;
    size_t bufPixels = static_cast<size_t>(bufW) * bufH;
    if (tmp.size() < bufPixels) {
        tmp.assign(bufPixels, 0);
        tmp2.assign(bufPixels, 0);
    }
    if (staticSig != lastStatic || static_shade.size() != bufPixels) {
        lastStatic = staticSig;
        if (autotest_active()) {
            debug_printf("\nCoop-gfx-sun-static: moved %d, view %d,%d, buffer %d,%d, %d casters, day %.3f, sun %.2f\n", moveBuffer ? 1 : 0, viewX, viewY,
                bufX, bufY, static_cast<int>(sceneryCasters.size()), dayPart, strength);
        }
        static std::vector<uint8_t> raw;
        raw.assign(bufPixels, 0);
        static_shade.assign(bufPixels, 0);
        Box all = { bufW, bufH, 0, 0 };
        for (const Caster& caster : sceneryCasters) {
            project(caster, raw, bufW, bufH, &all);
        }
        if (all.x1 > all.x0) {
            blur(raw, static_shade, bufW, { 0, 0, bufW, bufH }, false);
        }
    }

    // The people: each into its own box, blurred there, merged over the scenery's (the screen's part of it).
    sun_shade.resize(pixels);
    for (int y = 0; y < height; y++) {
        memcpy(&sun_shade[static_cast<size_t>(y) * width], &static_shade[static_cast<size_t>(y + viewY - bufY) * bufW + (viewX - bufX)], width);
    }
    static std::vector<uint8_t> dyn;
    if (dyn.size() != pixels) {
        dyn.assign(pixels, 0);
    }
    const int margin = 2 * r + 1;
    for (const Caster& caster : people) {
        Box box = { width, height, 0, 0 };
        project(caster, dyn, width, height, &box);
        if (box.x1 <= box.x0) {
            continue;
        }
        box.x0 = std::max(0, box.x0 - margin);
        box.y0 = std::max(0, box.y0 - margin);
        box.x1 = std::min(width, box.x1 + margin);
        box.y1 = std::min(height, box.y1 + 1 + margin);
        blur(dyn, sun_shade, width, box, true);
        for (int y = box.y0; y < box.y1; y++) {
            memset(&dyn[static_cast<size_t>(y) * width + box.x0], 0, box.x1 - box.x0);
        }
    }
    light_version++;
    return true;
}

// One pixel row's light (between two grid rows), r g b and level per grid column.
static void gfx_light_row(int y, uint16_t* row)
{
    int gy = y / kCell;
    int fy = (y % kCell) * 256 / kCell;
    const uint16_t* a = &grid_rgb[static_cast<size_t>(gy) * grid_w * 4];
    const uint16_t* b = &grid_rgb[static_cast<size_t>(std::min(gy + 1, grid_h - 1)) * grid_w * 4];
    for (int i = 0; i < grid_w * 4; i++) {
        row[i] = static_cast<uint16_t>((a[i] * (256 - fy) + b[i] * fy) >> 8);
    }
}

static inline void gfx_light_at4(const uint16_t* row, int x, int* lr, int* lg, int* lb, int* level)
{
    int gx = x / kCell;
    int fx = (x % kCell) * 256 / kCell;
    const uint16_t* l0 = &row[gx * 4];
    const uint16_t* l1 = &row[std::min(gx + 1, grid_w - 1) * 4];
    *lr = (l0[0] * (256 - fx) + l1[0] * fx) >> 8;
    *lg = (l0[1] * (256 - fx) + l1[1] * fx) >> 8;
    *lb = (l0[2] * (256 - fx) + l1[2] * fx) >> 8;
    *level = (l0[3] * (256 - fx) + l1[3] * fx) >> 8;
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

// The glow added (grid_add), one pixel row; and at a pixel of it.
static void gfx_add_row(int y, uint16_t* row)
{
    int gy = y / kCell;
    int fy = (y % kCell) * 256 / kCell;
    const uint16_t* a = &grid_add[static_cast<size_t>(gy) * grid_w * 3];
    const uint16_t* b = &grid_add[static_cast<size_t>(std::min(gy + 1, grid_h - 1)) * grid_w * 3];
    for (int i = 0; i < grid_w * 3; i++) {
        row[i] = static_cast<uint16_t>((a[i] * (256 - fy) + b[i] * fy) >> 8);
    }
}

static inline uint32_t gfx_lit(uint32_t p, int lr, int lg, int lb, int ar = 0, int ag = 0, int ab = 0)
{
    int r = std::min(255, (static_cast<int>(((p >> 16) & 255) * lr) >> 8) + ar);
    int g = std::min(255, (static_cast<int>(((p >> 8) & 255) * lg) >> 8) + ag);
    int b = std::min(255, (static_cast<int>((p & 255) * lb) >> 8) + ab);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

// A world pixel (its palette index) in the light: darkened through the game's own colour table, as the original
// does it (its night keeps the dark reds and browns); the palette's animated colours (fire, screens, glowing
// slime) never darkened, they shine; brighter than drawn by plain scaling; then the light's colour and glow.
static inline uint32_t gfx_shade(const uint32_t* palette, int index, int level, int lr, int lg, int lb, int ar, int ag, int ab)
{
    uint32_t p;
    if (index >= 229) {
        p = palette[index];
    } else if (level < 256) {
        p = palette[intensityColorTable[index][level >> 1]];
    } else {
        p = palette[index];
        lr = (lr * level) >> 8;
        lg = (lg * level) >> 8;
        lb = (lb * level) >> 8;
    }
    if (lr == 256 && lg == 256 && lb == 256 && (ar | ag | ab) == 0) {
        return 0xFF000000u | p;
    }
    return gfx_lit(p, lr, lg, lb, ar, ag, ab);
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
    bool lightChanged = false;
    static uint64_t lightTicks = 0;
    static uint64_t sunTicks = 0;
    static int lightBuilds = 0;
    static int sunBuilds = 0;
    if (world_ready && gfx_lighting() && obj_dude != NULL && map_data.name[0] != '\0') {
        uint64_t t0 = SDL_GetPerformanceCounter();
        bool l = gfx_build_light(width, height);
        uint64_t t1 = SDL_GetPerformanceCounter();
        bool sh = gfx_build_sun(width, height);
        uint64_t t2 = SDL_GetPerformanceCounter();
        lightTicks += t1 - t0;
        sunTicks += t2 - t1;
        lightBuilds += l ? 1 : 0;
        sunBuilds += sh ? 1 : 0;
        lightChanged = l || sh;
    }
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
                double freq = static_cast<double>(SDL_GetPerformanceFrequency()) / 1000.0;
                debug_printf("\nCoop-gfx-light-cost: light %.0f ms (%d rebuilt), shadows %.0f ms (%d rebuilt) in 10 s\n", lightTicks / freq, lightBuilds,
                    sunTicks / freq, sunBuilds);
                lightTicks = 0;
                sunTicks = 0;
                lightBuilds = 0;
                sunBuilds = 0;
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
    bool worldOk = world_ready && obj_dude != NULL && map_data.name[0] != '\0' && win_is_shown(display_win) && gfx_build_mask(width, height)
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
    // The sun's shadows: on floor pixels only (gfx_hd_floor).
    const uint8_t* floorPx = shadowPx != NULL ? gfx_hd_floor() : NULL;
    const uint8_t* sunPx = lighting && floorPx != NULL && sun_scale > 0 && sun_shade.size() == static_cast<size_t>(width) * height ? sun_shade.data() : NULL;
    if (gfx_upscaled()) {
        Rect pointer;
        mouse_get_rect(&pointer);
        uint32_t palette[256];
        svga_current_palette(palette);
        // The world's palette under the sun's colour (the interface keeps the plain one).
        uint32_t worldPalette[256];
        for (int i = 0; i < 256; i++) {
            worldPalette[i] = lighting ? (gfx_lit(palette[i], sun_tint[0], sun_tint[1], sun_tint[2]) & 0xFFFFFF) : palette[i];
        }
        int W = width * 2;
        int H = height * 2;
        big.resize(static_cast<size_t>(W) * H);
        gfx_parallel_rows(height, [&](int yFrom, int yTo) {
            std::vector<uint16_t> lightRow(static_cast<size_t>(grid_w) * 4);
            std::vector<uint16_t> addRow(static_cast<size_t>(grid_w) * 3);
            for (int y = yFrom; y < yTo; y++) {
                const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pixels) + static_cast<size_t>(y) * pitch);
                const uint32_t* up = y > 0 ? reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(src) - pitch) : src;
                const uint32_t* down = y + 1 < height ? reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(src) + pitch) : src;
                const uint8_t* m = shadowPx != NULL ? &mask[static_cast<size_t>(y) * width] : NULL;
                if (lighting) {
                    gfx_light_row(y, lightRow.data());
                    gfx_add_row(y, addRow.data());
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
                    const uint8_t* s0 = &shadowPx[static_cast<size_t>(y * 2) * shadowW + x * 2];
                    const uint8_t* s1 = s0 + shadowW;
                    if (!lighting) {
                        out0[0] = 0xFF000000u | palette[s0[0]];
                        out0[1] = 0xFF000000u | palette[s0[1]];
                        out1[0] = 0xFF000000u | palette[s1[0]];
                        out1[1] = 0xFF000000u | palette[s1[1]];
                        continue;
                    }
                    int lr, lg, lb, level, ar, ag, ab;
                    gfx_light_at4(lightRow.data(), x, &lr, &lg, &lb, &level);
                    gfx_light_at(addRow.data(), x, &ar, &ag, &ab);
                    int shade = sunPx != NULL ? sunPx[static_cast<size_t>(y) * width + x] : 0;
                    const uint8_t* f0 = floorPx != NULL ? &floorPx[static_cast<size_t>(y * 2) * shadowW + x * 2] : NULL;
                    if (shade != 0 || (f0 != NULL && (f0[0] | f0[1] | f0[shadowW] | f0[shadowW + 1]) > 1)) {
                        // A shadow on the ground: less light there (darkened the game's way too). Text over the
                        // world (2): as drawn.
                        int sl = (level * (256 - ((shade * sun_scale) >> 8))) >> 8;
                        const uint8_t* f1 = f0 + shadowW;
                        const uint8_t* fs[4] = { &f0[0], &f0[1], &f1[0], &f1[1] };
                        const uint8_t* ss[4] = { &s0[0], &s0[1], &s1[0], &s1[1] };
                        uint32_t* os[4] = { &out0[0], &out0[1], &out1[0], &out1[1] };
                        for (int i = 0; i < 4; i++) {
                            *os[i] = *fs[i] == 2 ? (0xFF000000u | palette[*ss[i]])
                                                 : gfx_shade(worldPalette, *ss[i], *fs[i] ? sl : level, lr, lg, lb, ar, ag, ab);
                        }
                        continue;
                    }
                    out0[0] = gfx_shade(worldPalette, s0[0], level, lr, lg, lb, ar, ag, ab);
                    out0[1] = gfx_shade(worldPalette, s0[1], level, lr, lg, lb, ar, ag, ab);
                    out1[0] = gfx_shade(worldPalette, s1[0], level, lr, lg, lb, ar, ag, ab);
                    out1[1] = gfx_shade(worldPalette, s1[1], level, lr, lg, lb, ar, ag, ab);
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
        std::vector<uint16_t> lightRow(static_cast<size_t>(grid_w) * 4);
        std::vector<uint16_t> addRow(static_cast<size_t>(grid_w) * 3);
        for (int y = yFrom; y < yTo; y++) {
            const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pixels) + static_cast<size_t>(y) * pitch);
            const uint8_t* world = worldBuf != NULL ? &worldBuf[static_cast<size_t>(y) * worldPitch] : NULL;
            uint32_t* dst = &lit[static_cast<size_t>(y) * width];
            const uint8_t* m = &mask[static_cast<size_t>(y) * width];
            gfx_light_row(y, lightRow.data());
            gfx_add_row(y, addRow.data());
            for (int x = 0; x < width; x++) {
                bool underPointer = y >= pointerRect.uly && y <= pointerRect.lry && x >= pointerRect.ulx && x <= pointerRect.lrx;
                if (!m[x] || (underPointer && !gfx_world_pixel(src[x], worldBuf, worldPitch, x, y, screenPalette))) {
                    dst[x] = src[x];
                    continue;
                }
                int lr, lg, lb, level, ar, ag, ab;
                gfx_light_at4(lightRow.data(), x, &lr, &lg, &lb, &level);
                gfx_light_at(addRow.data(), x, &ar, &ag, &ab);
                if (world != NULL && x < worldPitch && (src[x] & 0xFFFFFF) == (screenPalette[world[x]] & 0xFFFFFF)) {
                    dst[x] = gfx_shade(screenPalette, world[x], level, lr, lg, lb, ar, ag, ab);
                } else {
                    dst[x] = gfx_lit(src[x], (lr * level) >> 8, (lg * level) >> 8, (lb * level) >> 8, ar, ag, ab);
                }
            }
        }
    });
    *outPitch = width * 4;
    return lit.data();
}

int gfx_center_on_source(const char* kind)
{
    int count = 0;
    int firstTile = -1;
    for (Object* object = obj_find_first_at(map_elevation); object != NULL; object = obj_find_next_at()) {
        if (object->tile < 0 || object == obj_dude) {
            continue;
        }
        Emitter e = gfx_emitter_of(object);
        if (e.gives && strcmp(e.kind, kind) == 0) {
            count++;
            if (firstTile == -1) {
                firstTile = object->tile;
            }
        }
    }
    if (firstTile != -1) {
        tile_set_center(firstTile, TILE_SET_CENTER_REFRESH_WINDOW);
    }
    return count;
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
static const bool kGfxLightingOffered = true;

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
