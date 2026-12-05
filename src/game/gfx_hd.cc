#include "game/gfx_hd.h"
#include "platform_compat.h"
#include "plib/db/db.h"
#include "game/game.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <SDL.h>

#include "game/art.h"
#include "game/coopnet.h"
#include "game/gconfig.h"
#include "game/gfx.h"
#include "game/map.h"
#include "game/mapedit.h"
#include "game/object_types.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/mouse.h"

namespace fallout {

// --- The 2x art (DATA_HD\art\...\NAME.FRM, made by gfx_hdtool.cc) ---------------------------------------------

struct HdFrame {
    int width;
    int height;
    const uint8_t* data;
};

struct HdArt {
    std::vector<uint8_t> file;
    int frameCount = 0;
    std::vector<HdFrame> frames[6];
};

// The 2x art loaded so far (NULL: there is none). Read from disk in the background (hd_art_try) or at once
// (hd_art); kept for good (a few MB per map). Never freed: the loading thread may still run when the game quits.
static std::unordered_map<int, std::unique_ptr<HdArt>>& hd_cache = *new std::unordered_map<int, std::unique_ptr<HdArt>>();
static std::mutex& hd_mutex = *new std::mutex();
static std::condition_variable& hd_wake = *new std::condition_variable();
static std::deque<std::pair<int, std::string>>& hd_queue = *new std::deque<std::pair<int, std::string>>();
static std::unordered_set<int>& hd_queued = *new std::unordered_set<int>();
static bool hd_worker_started = false;
static int hd_ready_since_tick = 0; // loaded in the background since the last gfx_hd_tick
static int hd_ready_for_ui = 0; // loaded in the background since the interface last looked (ui_replay_pending)

static int be16(const uint8_t* p)
{
    return static_cast<int16_t>((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

static unsigned int hd_load_ms = 0;
static int hd_load_count = 0;
static size_t hd_cache_bytes = 0;

// Time spent drawing the world at 2x (for the log).
static uint64_t hd_blit_ticks = 0;
static int hd_blit_count = 0;
struct HdBlitTimer {
    uint64_t start = SDL_GetPerformanceCounter();
    ~HdBlitTimer()
    {
        hd_blit_ticks += SDL_GetPerformanceCounter() - start;
        hd_blit_count++;
    }
};

void gfx_hd_blit_stats(unsigned int* ms, int* count)
{
    *ms = static_cast<unsigned int>(hd_blit_ticks * 1000 / SDL_GetPerformanceFrequency());
    *count = hd_blit_count;
    hd_blit_ticks = 0;
    hd_blit_count = 0;
}

void gfx_hd_load_stats(unsigned int* ms, int* count, size_t* bytes)
{
    std::lock_guard<std::mutex> lock(hd_mutex);
    *ms = hd_load_ms;
    *count = hd_load_count;
    *bytes = hd_cache_bytes;
    hd_load_ms = 0;
    hd_load_count = 0;
}

// One 2x art file read and unpacked (any thread), or NULL.
static std::unique_ptr<HdArt> hd_read(const std::string& path)
{
    std::unique_ptr<HdArt> art;
    // compat_fopen: "DATA_HD\art\..." becomes DATA_HD/art/... with the letters matched on macOS/Android.
    FILE* stream = compat_fopen(path.c_str(), "rb");
    if (stream == NULL) {
        return art;
    }
    art.reset(new HdArt());
    fseek(stream, 0, SEEK_END);
    long size = ftell(stream);
    fseek(stream, 0, SEEK_SET);
    art->file.resize(size > 0 ? size : 0);
    bool readOk = size > 62 && fread(art->file.data(), 1, size, stream) == static_cast<size_t>(size);
    fclose(stream);
    // Packed ("HDLZ", unpacked size, coopnet's LZ).
    if (readOk && memcmp(art->file.data(), "HDLZ", 4) == 0) {
        uint32_t raw = 0;
        memcpy(&raw, art->file.data() + 4, 4);
        std::vector<uint8_t> unpacked(raw);
        readOk = raw > 62 && raw < (64u << 20)
            && coopnet_lz_unpack(art->file.data() + 8, static_cast<int>(art->file.size()) - 8, unpacked.data(), static_cast<int>(raw));
        if (readOk) {
            art->file.swap(unpacked);
        }
    }
    if (!readOk) {
        art.reset();
        return art;
    }
    const uint8_t* f = art->file.data();
    art->frameCount = be16(f + 8);
    for (int dir = 0; dir < 6; dir++) {
        uint32_t offset = be32(f + 34 + dir * 4);
        size_t pos = 62 + offset;
        for (int frame = 0; frame < art->frameCount && pos + 12 <= art->file.size(); frame++) {
            int w = be16(f + pos);
            int h = be16(f + pos + 2);
            if (w <= 0 || h <= 0 || pos + 12 + static_cast<size_t>(w) * h > art->file.size()) {
                break;
            }
            art->frames[dir].push_back({ w, h, f + pos + 12 });
            pos += 12 + static_cast<size_t>(w) * h;
        }
    }
    return art;
}

// Keeps a loaded file (hd_mutex held). Returns what the cache holds for the fid.
static HdArt* hd_store(int fid, std::unique_ptr<HdArt> art, unsigned int took)
{
    auto it = hd_cache.find(fid);
    if (it != hd_cache.end()) {
        return it->second.get();
    }
    hd_load_ms += took;
    hd_load_count++;
    if (art != nullptr) {
        hd_cache_bytes += art->file.size();
    }
    HdArt* result = art.get();
    hd_cache[fid] = std::move(art);
    return result;
}

static void hd_worker()
{
    for (;;) {
        std::pair<int, std::string> job;
        {
            std::unique_lock<std::mutex> lock(hd_mutex);
            hd_wake.wait(lock, [] { return !hd_queue.empty(); });
            job = std::move(hd_queue.front());
            hd_queue.pop_front();
        }
        unsigned int started = SDL_GetTicks();
        std::unique_ptr<HdArt> art = hd_read(job.second);
        unsigned int took = SDL_GetTicks() - started;
        std::lock_guard<std::mutex> lock(hd_mutex);
        bool had = art != nullptr;
        hd_store(job.first, std::move(art), took);
        hd_queued.erase(job.first);
        if (had) {
            hd_ready_since_tick++;
            hd_ready_for_ui++;
        }
    }
}

// Where a file's 2x art is. A hero look's file ("critters\LK<n>\...") has its own 2x when its pack has the file;
// an animation the pack lacks is the standard hero's (db.cc reads the game's own for it), so is its 2x.
// The game's language, upper case ("ENGLISH", "RUSSIAN").
static std::string hd_language()
{
    char* language = NULL;
    std::string folder = "ENGLISH";
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language) && language != NULL) {
        folder = language;
    }
    std::transform(folder.begin(), folder.end(), folder.begin(), [](unsigned char c) { return static_cast<char>(toupper(c)); });
    return folder;
}

static std::string hd_path_of(const char* name)
{
    // Pictures with words in them, in a language other than English: their own 2x (DATA_HD_LANG\<LANGUAGE>\,
    // made from that language's pictures -- DATA_HD's are the English ones).
    std::string language = hd_language();
    if (language != "ENGLISH") {
        std::string own = "DATA_HD_LANG\\" + language + "\\" + name;
        std::error_code error;
        if (std::filesystem::exists(compat_native_path(own), error)) {
            return own;
        }
    }
    std::string path = std::string("DATA_HD\\") + name;
    static const char key[] = "critters\\lk";
    for (size_t at = 0; at + sizeof(key) < path.size(); at++) {
        if (compat_strnicmp(path.c_str() + at, key, sizeof(key) - 1) == 0) {
            if (!db_look_pack_has(name)) {
                path.erase(at + 9, 4); // "lk<n>\"
            }
            break;
        }
    }
    return path;
}

// The 2x art of a fid, read at once if it is not loaded yet (the interface, talking heads: small files).
static HdArt* hd_art(int fid)
{
    {
        std::lock_guard<std::mutex> lock(hd_mutex);
        auto it = hd_cache.find(fid);
        if (it != hd_cache.end()) {
            return it->second.get();
        }
    }
    char* name = art_get_name(fid);
    std::string path = name != NULL ? hd_path_of(name) : std::string();
    unsigned int started = SDL_GetTicks();
    std::unique_ptr<HdArt> art = name != NULL ? hd_read(path) : nullptr;
    std::lock_guard<std::mutex> lock(hd_mutex);
    return hd_store(fid, std::move(art), SDL_GetTicks() - started);
}

// Not known yet whether this fid has 2x art (asked for, still being read).
static bool hd_art_waiting(int fid)
{
    std::lock_guard<std::mutex> lock(hd_mutex);
    return hd_cache.find(fid) == hd_cache.end();
}

// The 2x art of a fid if it is loaded; else it is read in the background and NULL for now (the world: the
// original art doubled for a moment instead of the game stopping while the disk reads).
static HdArt* hd_art_try(int fid)
{
    std::lock_guard<std::mutex> lock(hd_mutex);
    auto it = hd_cache.find(fid);
    if (it != hd_cache.end()) {
        return it->second.get();
    }
    if (hd_queued.count(fid) == 0) {
        char* name = art_get_name(fid);
        if (name == NULL) {
            hd_cache[fid] = nullptr;
            return NULL;
        }
        hd_queued.insert(fid);
        hd_queue.emplace_back(fid, hd_path_of(name));
        if (!hd_worker_started) {
            hd_worker_started = true;
            std::thread(hd_worker).detach();
        }
        hd_wake.notify_one();
    }
    return NULL;
}

void gfx_hd_forget_critters()
{
    std::lock_guard<std::mutex> lock(hd_mutex);
    for (auto it = hd_cache.begin(); it != hd_cache.end();) {
        if (FID_TYPE(it->first) == OBJ_TYPE_CRITTER) {
            if (it->second != nullptr) {
                hd_cache_bytes -= it->second->file.size();
            }
            it = hd_cache.erase(it);
        } else {
            ++it;
        }
    }
}

// The language changed: the 2x art of everything but the world (the interface, pictures, heads) is looked at again,
// for the pictures with words in them.
void gfx_hd_forget_language()
{
    std::lock_guard<std::mutex> lock(hd_mutex);
    for (auto it = hd_cache.begin(); it != hd_cache.end();) {
        int type = FID_TYPE(it->first);
        if (type == OBJ_TYPE_INTERFACE || type == OBJ_TYPE_SKILLDEX || type == OBJ_TYPE_BACKGROUND || type == OBJ_TYPE_INVENTORY) {
            if (it->second != nullptr) {
                hd_cache_bytes -= it->second->file.size();
            }
            it = hd_cache.erase(it);
        } else {
            ++it;
        }
    }
}

void gfx_hd_prefetch(int fid)
{
    if (fid != -1 && gfx_upscaled()) {
        hd_art_try(fid);
    }
}

bool gfx_hd_tick()
{
    int ready = 0;
    {
        std::lock_guard<std::mutex> lock(hd_mutex);
        ready = hd_ready_since_tick;
        hd_ready_since_tick = 0;
    }
    return ready > 0;
}


// --- The shadow -----------------------------------------------------------------------------------------------

static std::vector<uint8_t> shadow;
static std::vector<uint8_t> floor_px; // 1 = this shadow pixel shows the floor (gfx_hd_floor)
bool gfx_hd_floor_pass = false;
static int shadow_w = 0; // 2x the world window
static int shadow_h = 0;

bool gfx_hd_active()
{
    if (!gfx_upscaled() || mapedit_in_session() || display_win == -1) {
        return false;
    }
    Rect world;
    if (win_get_rect(display_win, &world) != 0) {
        return false;
    }
    int w = (world.lrx - world.ulx + 1) * 2;
    int h = (world.lry - world.uly + 1) * 2;
    if (w != shadow_w || h != shadow_h) {
        shadow_w = w;
        shadow_h = h;
        shadow.assign(static_cast<size_t>(w) * h, 0);
        floor_px.assign(static_cast<size_t>(w) * h, 0);
        debug_printf("\nCoop-gfx: the 2x world picture is %d x %d\n", w, h);
    }
    return true;
}

void gfx_hd_reset()
{
    shadow_w = 0;
    shadow_h = 0;
    shadow.clear();
    floor_px.clear();
}

const uint8_t* gfx_hd_floor()
{
    return floor_px.size() == shadow.size() && !floor_px.empty() ? floor_px.data() : NULL;
}

const uint8_t* gfx_hd_shadow(int* width, int* height)
{
    if (shadow.empty()) {
        return NULL;
    }
    *width = shadow_w;
    *height = shadow_h;
    return shadow.data();
}

// 1x rectangle -> 2x pixel bounds, clipped to the shadow.
static bool hd_bounds(const Rect* rect, int* x0, int* y0, int* x1, int* y1)
{
    *x0 = std::max(0, rect->ulx * 2);
    *y0 = std::max(0, rect->uly * 2);
    *x1 = std::min(shadow_w - 1, rect->lrx * 2 + 1);
    *y1 = std::min(shadow_h - 1, rect->lry * 2 + 1);
    return *x0 <= *x1 && *y0 <= *y1;
}

void gfx_hd_fill(const Rect* rect)
{
    int x0, y0, x1, y1;
    if (!gfx_hd_active() || !hd_bounds(rect, &x0, &y0, &x1, &y1)) {
        return;
    }
    for (int y = y0; y <= y1; y++) {
        memset(&shadow[static_cast<size_t>(y) * shadow_w + x0], 0, x1 - x0 + 1);
        memset(&floor_px[static_cast<size_t>(y) * shadow_w + x0], 0, x1 - x0 + 1);
    }
}

// (below, with the art registry) Is this inside an art file the game draws into itself?
static bool ui_is_canvas(const uint8_t* p);
struct UiCanvasLayer {
    const uint8_t* frame = NULL;
    int width = 0;
    int height = 0;
    std::vector<uint8_t> copied;
    std::vector<uint8_t> valid;
    std::vector<uint8_t> px2;
};
static UiCanvasLayer* ui_canvas_layer(const uint8_t* p);

void gfx_hd_blit(int fid, int frame, int rotation, const unsigned char* original, int frameWidth, int frameHeight, int originX, int originY,
    const Rect* clip, int mode, int light, const unsigned char* blendTable, const unsigned char* grayTable, const int* lightMap,
    const Rect* eggRect, const unsigned char* eggMask, int eggWidth)
{
    int x0, y0, x1, y1;
    if (original == NULL || !gfx_hd_active() || !hd_bounds(clip, &x0, &y0, &x1, &y1)) {
        return;
    }
    HdBlitTimer timer;
    // The 2x frame when there is one of exactly twice the size (else the original, each pixel doubled). Not for art
    // the game draws into itself (the action menu over a character: its 2x file showed a menu that never changed).
    const uint8_t* hd = NULL;
    static std::vector<uint8_t> canvas2x;
    if (ui_is_canvas(original)) {
        UiCanvasLayer* layer = ui_canvas_layer(original);
        if (layer != NULL && layer->frame == original && layer->width == frameWidth && layer->height == frameHeight) {
            int W2 = frameWidth * 2;
            canvas2x.resize(static_cast<size_t>(W2) * frameHeight * 2);
            for (int y = 0; y < frameHeight; y++) {
                for (int x = 0; x < frameWidth; x++) {
                    size_t at = static_cast<size_t>(y) * frameWidth + x;
                    uint8_t c = original[at];
                    uint8_t* o0 = &canvas2x[static_cast<size_t>(y * 2) * W2 + x * 2];
                    uint8_t* o1 = o0 + W2;
                    if (layer->valid[at] && layer->copied[at] == c) {
                        const uint8_t* p0 = &layer->px2[static_cast<size_t>(y * 2) * W2 + x * 2];
                        o0[0] = p0[0];
                        o0[1] = p0[1];
                        o1[0] = p0[W2];
                        o1[1] = p0[W2 + 1];
                    } else {
                        o0[0] = o0[1] = o1[0] = o1[1] = c;
                    }
                }
            }
            hd = canvas2x.data();
        }
    } else if (fid != -1) {
        HdArt* art = hd_art_try(fid);
        if (art != NULL && rotation >= 0 && rotation < 6 && frame >= 0 && frame < static_cast<int>(art->frames[rotation].size())) {
            const HdFrame& f = art->frames[rotation][frame];
            if (f.width == frameWidth * 2 && f.height == frameHeight * 2) {
                hd = f.data;
            }
        }
    }
    int lightLevel = light >> 9;
    int ox = originX * 2;
    int oy = originY * 2;
    int hdWidth = frameWidth * 2;
    for (int y = y0; y <= y1; y++) {
        int fy = y - oy; // in the 2x frame
        if (fy < 0 || fy >= frameHeight * 2) {
            continue;
        }
        uint8_t* dest = &shadow[static_cast<size_t>(y) * shadow_w];
        uint8_t* floorRow = &floor_px[static_cast<size_t>(y) * shadow_w];
        const uint8_t floorValue = gfx_hd_floor_pass ? 1 : 0;
        for (int x = x0; x <= x1; x++) {
            int fx = x - ox;
            if (fx < 0 || fx >= hdWidth) {
                continue;
            }
            unsigned char b = hd != NULL ? hd[fy * hdWidth + fx] : original[(fy >> 1) * frameWidth + (fx >> 1)];
            if (b == 0) {
                continue;
            }
            floorRow[x] = floorValue;
            switch (mode) {
            case GFX_HD_PLAIN:
                dest[x] = b;
                break;
            case GFX_HD_DARK:
                if (eggRect != NULL) {
                    int ex = (x >> 1) - eggRect->ulx;
                    int ey = (y >> 1) - eggRect->uly;
                    if (ex >= 0 && ey >= 0 && (x >> 1) <= eggRect->lrx && (y >> 1) <= eggRect->lry) {
                        // The see-through hole (intensity_mask_buf_to_buf).
                        unsigned char lit = intensityColorTable[b][lightLevel];
                        unsigned char m = eggMask[ey * eggWidth + ex];
                        if (m != 0) {
                            unsigned char q = intensityColorTable[dest[x]][128 - m];
                            m = intensityColorTable[lit][m];
                            lit = colorMixAddTable[m][q];
                        }
                        dest[x] = lit;
                        break;
                    }
                }
                dest[x] = b < 0xE5 ? intensityColorTable[b][lightLevel] : b;
                break;
            case GFX_HD_TRANSLUCENT: {
                unsigned int index = grayTable[b] << 8;
                index = blendTable[index + dest[x]];
                dest[x] = intensityColorTable[index][lightLevel];
                break;
            }
            case GFX_HD_FLOOR:
                dest[x] = intensityColorTable[b][lightMap[(fy >> 1) * 80 + (fx >> 1)] >> 9];
                break;
            }
        }
    }
}

// --- Talking heads ------------------------------------------------------------------------------------------

static bool head_on = false;
static int head_win = -1;
static int head_area_x = 0;
static int head_area_y = 0;
static int head_w = 0;
static int head_h = 0;
static std::vector<uint8_t> head_1x;
static std::vector<uint8_t> head_2x;

// A frame at 2x: the 2x art if there is a frame of exactly twice the size, else NULL.
static const uint8_t* hd_frame_2x(int fid, int frame, int dir, int width, int height)
{
    HdArt* art = hd_art(fid);
    if (art == NULL || dir < 0 || dir >= 6 || frame < 0 || frame >= static_cast<int>(art->frames[dir].size())) {
        return NULL;
    }
    const HdFrame& f = art->frames[dir][frame];
    return f.width == width * 2 && f.height == height * 2 ? f.data : NULL;
}

void gfx_hd_head(int win, int areaX, int areaY, const unsigned char* area, int areaWidth, int areaHeight, int areaPitch, int backgroundFid,
    int headFid, int frame, int headX, int headY)
{
    if (!gfx_upscaled() || area == NULL) {
        head_on = false;
        return;
    }
    head_win = win;
    head_area_x = areaX;
    head_area_y = areaY;
    head_w = areaWidth;
    head_h = areaHeight;
    head_1x.resize(static_cast<size_t>(areaWidth) * areaHeight);
    for (int y = 0; y < areaHeight; y++) {
        memcpy(&head_1x[static_cast<size_t>(y) * areaWidth], area + static_cast<size_t>(y) * areaPitch, areaWidth);
    }
    int W = areaWidth * 2;
    int H = areaHeight * 2;
    head_2x.assign(static_cast<size_t>(W) * H, 0);

    // The background: its 2x art, else the 1x one doubled.
    CacheEntry* bgHandle = NULL;
    Art* bg = art_ptr_lock(backgroundFid, &bgHandle);
    const uint8_t* bg1 = bg != NULL ? art_frame_data(bg, 0, 0) : NULL;
    int bgW = bg != NULL ? art_frame_width(bg, 0, 0) : 0;
    int bgH = bg != NULL ? art_frame_length(bg, 0, 0) : 0;
    const uint8_t* bg2 = bg1 != NULL ? hd_frame_2x(backgroundFid, 0, 0, bgW, bgH) : NULL;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t c = 0;
            if (bg2 != NULL && x < bgW * 2 && y < bgH * 2) {
                c = bg2[y * bgW * 2 + x];
            } else if (bg1 != NULL && x / 2 < bgW && y / 2 < bgH) {
                c = bg1[(y / 2) * bgW + x / 2];
            } else {
                c = head_1x[(y / 2) * areaWidth + x / 2];
            }
            head_2x[static_cast<size_t>(y) * W + x] = c;
        }
    }
    if (bg != NULL) {
        art_ptr_unlock(bgHandle);
    }

    // The head on it.
    CacheEntry* headHandle = NULL;
    Art* head = art_ptr_lock(headFid, &headHandle);
    if (head != NULL) {
        int hw = art_frame_width(head, frame, 0);
        int hh = art_frame_length(head, frame, 0);
        const uint8_t* h1 = art_frame_data(head, frame, 0);
        const uint8_t* h2 = h1 != NULL ? hd_frame_2x(headFid, frame, 0, hw, hh) : NULL;
        for (int y = 0; y < hh * 2 && h1 != NULL; y++) {
            int ty = headY * 2 + y;
            if (ty < 0 || ty >= H) {
                continue;
            }
            for (int x = 0; x < hw * 2; x++) {
                int tx = headX * 2 + x;
                if (tx < 0 || tx >= W) {
                    continue;
                }
                uint8_t c = h2 != NULL ? h2[y * hw * 2 + x] : h1[(y / 2) * hw + x / 2];
                if (c != 0) {
                    head_2x[static_cast<size_t>(ty) * W + tx] = c;
                }
            }
        }
        art_ptr_unlock(headHandle);
    }
    head_on = true;
}

void gfx_hd_head_clear()
{
    head_on = false;
}

bool gfx_hd_head_area(Rect* screen, const uint8_t** pixels1x, const uint8_t** pixels2x)
{
    if (!head_on || !gfx_upscaled() || !win_is_shown(head_win)) {
        return false;
    }
    Rect rect;
    if (win_get_rect(head_win, &rect) != 0) {
        return false;
    }
    screen->ulx = rect.ulx + head_area_x;
    screen->uly = rect.uly + head_area_y;
    screen->lrx = screen->ulx + head_w - 1;
    screen->lry = screen->uly + head_h - 1;
    *pixels1x = head_1x.data();
    *pixels2x = head_2x.data();
    return true;
}

// --- Overlays drawn straight into the 1x picture --------------------------------------------------------------

static std::vector<uint8_t> overlay_before;
static Rect overlay_rect;
static const unsigned char* overlay_buf = NULL;
static int overlay_pitch = 0;

void gfx_hd_overlay_begin(const Rect* rect, const unsigned char* buf, int pitch)
{
    overlay_buf = NULL;
    if (!gfx_hd_active() || buf == NULL) {
        return;
    }
    overlay_rect = *rect;
    overlay_buf = buf;
    overlay_pitch = pitch;
    int w = rect->lrx - rect->ulx + 1;
    int h = rect->lry - rect->uly + 1;
    if (w <= 0 || h <= 0) {
        overlay_buf = NULL;
        return;
    }
    overlay_before.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; y++) {
        memcpy(&overlay_before[static_cast<size_t>(y) * w], buf + static_cast<size_t>(rect->uly + y) * pitch + rect->ulx, w);
    }
}

void gfx_hd_overlay_end()
{
    if (overlay_buf == NULL || !gfx_hd_active()) {
        overlay_buf = NULL;
        return;
    }
    int w = overlay_rect.lrx - overlay_rect.ulx + 1;
    int h = overlay_rect.lry - overlay_rect.uly + 1;
    for (int y = 0; y < h; y++) {
        const unsigned char* now = overlay_buf + static_cast<size_t>(overlay_rect.uly + y) * overlay_pitch + overlay_rect.ulx;
        const uint8_t* before = &overlay_before[static_cast<size_t>(y) * w];
        int sy = (overlay_rect.uly + y) * 2;
        if (sy + 1 >= shadow_h) {
            break;
        }
        for (int x = 0; x < w; x++) {
            if (now[x] != before[x]) {
                int sx = (overlay_rect.ulx + x) * 2;
                if (sx + 1 < shadow_w) {
                    shadow[static_cast<size_t>(sy) * shadow_w + sx] = now[x];
                    shadow[static_cast<size_t>(sy) * shadow_w + sx + 1] = now[x];
                    shadow[static_cast<size_t>(sy + 1) * shadow_w + sx] = now[x];
                    shadow[static_cast<size_t>(sy + 1) * shadow_w + sx + 1] = now[x];
                    // (text and the like drawn over the world: 2 = not the world -- neither lit nor shaded)
                    if (floor_px.size() == shadow.size()) {
                        floor_px[static_cast<size_t>(sy) * shadow_w + sx] = 2;
                        floor_px[static_cast<size_t>(sy) * shadow_w + sx + 1] = 2;
                        floor_px[static_cast<size_t>(sy + 1) * shadow_w + sx] = 2;
                        floor_px[static_cast<size_t>(sy + 1) * shadow_w + sx + 1] = 2;
                    }
                }
            }
        }
    }
    overlay_buf = NULL;
}

// --- The interface at 2x ----------------------------------------------------------------------------------------
// The interface's art (bar, Pip-Boy, inventory, menus...) is copied into windows by the same two copy routines
// everywhere (grbuf.cc). When a copy reads from an interface art file that has 2x art, the window gets a 2x layer
// there: the 2x pixels, and the 1x pixels as copied. The screen shows the layer wherever the window's pixel is
// still the one copied (text, numbers, item pictures drawn over it stay 1x and get smoothed instead).

struct UiArtBlob {
    const uint8_t* end;
    int fid;
    bool canvas = false; // the game draws into it: its 2x art is not what it shows
};

struct UiLayer {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> copied; // 1x, as copied
    std::vector<uint8_t> valid;  // 1 where copied holds an art pixel
    std::vector<uint8_t> px2;    // 2x
};

static std::map<const uint8_t*, UiArtBlob> ui_blobs; // loaded art files (start -> end, fid)
static std::unordered_map<const uint8_t*, UiLayer> ui_layers; // window picture -> its layer

// Interface art (drawn into windows, the action menu into the world too); characters and items are known as well
// for the windows that show them (the inventory's character, item pictures) -- never for the world, which draws
// them itself at 2x, lit.
static bool ui_interface_type(int type)
{
    return type == OBJ_TYPE_INTERFACE || type == OBJ_TYPE_INVENTORY || type == OBJ_TYPE_SKILLDEX || type == OBJ_TYPE_BACKGROUND;
}

void gfx_hd_art_loaded(int fid, const unsigned char* data, int size)
{
    gfx_hd_art_freed(data);
    int type = FID_TYPE(fid);
    if (!ui_interface_type(type) && type != OBJ_TYPE_CRITTER && type != OBJ_TYPE_ITEM) {
        return;
    }
    if (data != NULL && size > 0) {
        UiArtBlob blob;
        blob.end = data + size;
        blob.fid = fid;
        ui_blobs[data] = blob;
    }
    // Interface art: its 2x is read in the background from now on, so it is mostly there when first shown.
    if (ui_interface_type(type)) {
        gfx_hd_prefetch(fid);
    }
}

void gfx_hd_art_freed(const void* data)
{
    ui_blobs.erase(static_cast<const uint8_t*>(data));
}

// A canvas's first frame at 2x, as far as it holds art pixels (copied: the 1x pixel as copied; valid: 1 where).
static std::map<const uint8_t*, UiCanvasLayer> ui_canvas_layers; // canvas file start -> its layer

// The canvas file holding p (its start), or NULL.
static const uint8_t* ui_canvas_of(const uint8_t* p)
{
    if (p == NULL || ui_blobs.empty()) {
        return NULL;
    }
    auto it = ui_blobs.upper_bound(p);
    if (it == ui_blobs.begin()) {
        return NULL;
    }
    --it;
    return p < it->second.end && it->second.canvas ? it->first : NULL;
}

// The layer of the canvas holding p, when p is in its first frame (made the first time).
static UiCanvasLayer* ui_canvas_layer(const uint8_t* p)
{
    const uint8_t* start = ui_canvas_of(p);
    if (start == NULL) {
        return NULL;
    }
    const uint8_t* end = ui_blobs[start].end;
    const Art* art = reinterpret_cast<const Art*>(start);
    long long first = static_cast<long long>(sizeof(Art)) + art->dataOffsets[0] + art->padding[0];
    if (first < 0 || first + static_cast<long long>(sizeof(ArtFrame)) > end - start) {
        return NULL;
    }
    const ArtFrame* frame = reinterpret_cast<const ArtFrame*>(start + first);
    const uint8_t* data = start + first + sizeof(ArtFrame);
    if (frame->width <= 0 || frame->height <= 0 || data + static_cast<size_t>(frame->width) * frame->height > end) {
        return NULL;
    }
    UiCanvasLayer& layer = ui_canvas_layers[start];
    if (layer.frame != data || layer.width != frame->width || layer.height != frame->height) {
        layer.frame = data;
        layer.width = frame->width;
        layer.height = frame->height;
        size_t n = static_cast<size_t>(layer.width) * layer.height;
        layer.copied.assign(n, 0);
        layer.valid.assign(n, 0);
        layer.px2.assign(n * 4, 0);
    }
    return &layer;
}

static bool ui_is_canvas(const uint8_t* p)
{
    if (p == NULL || ui_blobs.empty()) {
        return false;
    }
    auto it = ui_blobs.upper_bound(p);
    if (it == ui_blobs.begin()) {
        return false;
    }
    --it;
    return p < it->second.end && it->second.canvas;
}

void gfx_hd_art_canvas(const void* frameData)
{
    const uint8_t* p = static_cast<const uint8_t*>(frameData);
    auto it = ui_blobs.upper_bound(p);
    if (it == ui_blobs.begin()) {
        return;
    }
    --it;
    if (p < it->second.end) {
        it->second.canvas = true;
    }
}

struct UiSource {
    int fid;
    bool interface;
    int frameW;
    int frameH;
    int sx;
    int sy;
    const uint8_t* f2;
    int frame = 0;
    int dir = 0;
};

// The interface's 2x art is read in the background too (reading it at once stopped the game, a stutter when a
// screen opened). A picture copied before its 2x art arrived is kept here and copied again, at 2x, once it has.
static bool ui_last_pending = false;       // the last ui_locate found the frame, its 2x art still on its way
static const UiSource* ui_override = NULL; // a pending copy being done again: where it came from
static const uint8_t* ui_override_scaled = NULL; // ... and, for a scaled one, its 1x result as it was then
struct UiPending {
    const unsigned char* buffer; // the window's picture
    int dx;
    int dy;
    int width;
    int height;
    bool scaled;
    int destWidth;
    int destHeight;
    bool transparent;
    UiSource s;
    std::vector<uint8_t> src; // the 1x pixels copied (width x height)
    std::vector<uint8_t> scaledResult; // scaled: the 1x picture it made (destWidth x destHeight; text drawn over it later is not it)
};
static std::vector<UiPending> ui_pending;

static void ui_window_freed(const unsigned char* buffer)
{
    ui_layers.erase(buffer);
    for (size_t i = 0; i < ui_pending.size();) {
        if (ui_pending[i].buffer == buffer) {
            ui_pending.erase(ui_pending.begin() + i);
        } else {
            i++;
        }
    }
}

// A copy into a window whose 2x art is still on its way: kept, to be done again when it has arrived.
static void ui_pend(const unsigned char* src, int srcPitch, int width, int height, unsigned char* dest, int destPitch, bool transparent,
    const UiSource& s, bool scaled, int destWidth, int destHeight)
{
    if (s.sx + width > s.frameW || s.sy + height > s.frameH || ui_pending.size() >= 4096) {
        return;
    }
    int dx = 0;
    int dy = 0;
    Window* w = win_find_by_buffer(dest, &dx, &dy);
    if (w == NULL || w->id == display_win || destPitch != w->width) {
        return;
    }
    UiPending p;
    p.buffer = w->buffer;
    p.dx = dx;
    p.dy = dy;
    p.width = width;
    p.height = height;
    p.scaled = scaled;
    p.destWidth = destWidth;
    p.destHeight = destHeight;
    p.transparent = transparent;
    p.s = s;
    p.src.resize(static_cast<size_t>(width) * height);
    for (int y = 0; y < height; y++) {
        memcpy(&p.src[static_cast<size_t>(y) * width], src + static_cast<size_t>(y) * srcPitch, width);
    }
    if (scaled) {
        if (dx + destWidth > w->width || dy + destHeight > w->height) {
            return;
        }
        p.scaledResult.resize(static_cast<size_t>(destWidth) * destHeight);
        for (int y = 0; y < destHeight; y++) {
            memcpy(&p.scaledResult[static_cast<size_t>(y) * destWidth], dest + static_cast<size_t>(y) * destPitch, destWidth);
        }
    }
    ui_pending.push_back(std::move(p));
}

static int ui_stat[6]; // copies from art, frame found, 2x found, window found, pixels composed, layers

void gfx_hd_ui_stats(int* out)
{
    for (int i = 0; i < 6; i++) {
        out[i] = ui_stat[i];
        ui_stat[i] = 0;
    }
    out[5] = static_cast<int>(ui_layers.size());
    out[6] = static_cast<int>(ui_blobs.size());
}

// A frame at 2x without waiting for the disk (characters: their files are big; the next drawing has it).
static const uint8_t* hd_frame_2x_try(int fid, int frame, int dir, int width, int height)
{
    HdArt* art = hd_art_try(fid);
    if (art == NULL || dir < 0 || dir >= 6 || frame < 0 || frame >= static_cast<int>(art->frames[dir].size())) {
        return NULL;
    }
    const HdFrame& f = art->frames[dir][frame];
    return f.width == width * 2 && f.height == height * 2 ? f.data : NULL;
}

// Where a copy reads from: the art file, its frame, the spot in it, and the frame at 2x (or false).

static bool ui_locate(const unsigned char* src, int srcPitch, UiSource* out)
{
    ui_last_pending = false;
    if (ui_override != NULL) {
        *out = *ui_override;
        return out->f2 != NULL;
    }
    if (ui_blobs.empty()) {
        return false;
    }
    auto it = ui_blobs.upper_bound(src);
    if (it == ui_blobs.begin()) {
        return false;
    }
    --it;
    if (src >= it->second.end || it->second.canvas) {
        return false;
    }
    int fid = it->second.fid;
    // The frames walked by hand, every read checked against the file's end: a file of the registry that is not
    // what it seems (gone, or another kind) is skipped instead of read past its end (a crash on the world map).
    const uint8_t* start = it->first;
    const uint8_t* end = it->second.end;
    if (end - start < static_cast<ptrdiff_t>(sizeof(Art))) {
        return false;
    }
    const Art* art = reinterpret_cast<const Art*>(start);
    if (art->frameCount <= 0 || art->frameCount > 1000) {
        return false;
    }
    for (int d = 0; d < 6; d++) {
        if (d > 0 && art->dataOffsets[d] == art->dataOffsets[d - 1]) {
            break;
        }
        long long first = static_cast<long long>(sizeof(Art)) + art->dataOffsets[d] + art->padding[d];
        if (art->dataOffsets[d] < 0 || first < 0 || first >= end - start) {
            break;
        }
        const uint8_t* at = start + first;
        for (int f = 0; f < art->frameCount; f++) {
            if (end - at < static_cast<ptrdiff_t>(sizeof(ArtFrame))) {
                break;
            }
            const ArtFrame* frame = reinterpret_cast<const ArtFrame*>(at);
            int fw = frame->width;
            int fh = frame->height;
            const uint8_t* fd = at + sizeof(ArtFrame);
            if (fw <= 0 || fh <= 0 || frame->size < 0 || frame->size > end - fd || static_cast<long long>(fw) * fh > frame->size) {
                break;
            }
            at = fd + frame->size + (sizeof(int) - frame->size % sizeof(int)) % sizeof(int);
            if (src < fd || src >= fd + static_cast<size_t>(fw) * fh) {
                continue;
            }
            ui_stat[0]++;
            if (srcPitch != fw) {
                return false;
            }
            out->fid = fid;
            out->interface = ui_interface_type(FID_TYPE(fid));
            out->frameW = fw;
            out->frameH = fh;
            out->sx = static_cast<int>((src - fd) % fw);
            out->sy = static_cast<int>((src - fd) / fw);
            out->frame = f;
            out->dir = d;
            out->f2 = hd_frame_2x_try(fid, f, d, fw, fh);
            ui_last_pending = out->f2 == NULL && hd_art_waiting(fid);
            ui_stat[1]++;
            return out->f2 != NULL;
        }
    }
    return false;
}

static UiLayer& ui_layer_of(Window* w)
{
    UiLayer& layer = ui_layers[w->buffer];
    if (layer.width != w->width || layer.height != w->height) {
        layer.width = w->width;
        layer.height = w->height;
        layer.copied.assign(static_cast<size_t>(w->width) * w->height, 0);
        layer.valid.assign(static_cast<size_t>(w->width) * w->height, 0);
        layer.px2.assign(static_cast<size_t>(w->width) * w->height * 4, 0);
    }
    return layer;
}

// The four 2x pixels of one 1x pixel c: a see-through 2x pixel of a solid 1x one (the edge of a cut-out picture)
// takes the 1x colour.
static inline void ui_put4(uint8_t* o0, uint8_t* o1, uint8_t a, uint8_t b, uint8_t c2, uint8_t d, uint8_t c)
{
    o0[0] = a != 0 || c == 0 ? a : c;
    o0[1] = b != 0 || c == 0 ? b : c;
    o1[0] = c2 != 0 || c == 0 ? c2 : c;
    o1[1] = d != 0 || c == 0 ? d : c;
}

static void ui_copy(const unsigned char* src, int width, int height, int srcPitch, unsigned char* dest, int destPitch, bool transparent)
{
    // Kept in every mode: switching to UPSCALED later finds the interface already drawn.
    UiSource s;
    if (width <= 0 || height <= 0) {
        return;
    }
    if (!ui_locate(src, srcPitch, &s)) {
        if (ui_last_pending) {
            ui_pend(src, srcPitch, width, height, dest, destPitch, transparent, s, false, 0, 0);
        }
        return;
    }
    if (s.sx + width > s.frameW || s.sy + height > s.frameH) {
        return;
    }
    int dx = 0;
    int dy = 0;
    Window* w = win_find_by_buffer(dest, &dx, &dy);
    ui_stat[2]++;
    if (w == NULL) {
        // Into a canvas (the action menu's icons, the arrow put together by the game): its 2x copy gets them.
        UiCanvasLayer* layer = ui_canvas_layer(dest);
        if (layer == NULL || destPitch != layer->width || dest < layer->frame) {
            return;
        }
        size_t at0 = static_cast<size_t>(dest - layer->frame);
        int cx = static_cast<int>(at0 % layer->width);
        int cy = static_cast<int>(at0 / layer->width);
        if (cx + width > layer->width || cy + height > layer->height) {
            return;
        }
        int CF2 = s.frameW * 2;
        int CW2 = layer->width * 2;
        for (int y = 0; y < height; y++) {
            const uint8_t* row = src + static_cast<size_t>(y) * srcPitch;
            size_t at = static_cast<size_t>(cy + y) * layer->width + cx;
            const uint8_t* a0 = s.f2 + static_cast<size_t>((s.sy + y) * 2) * CF2 + s.sx * 2;
            const uint8_t* a1 = a0 + CF2;
            uint8_t* o0 = &layer->px2[static_cast<size_t>((cy + y) * 2) * CW2 + cx * 2];
            uint8_t* o1 = o0 + CW2;
            for (int x = 0; x < width; x++) {
                uint8_t c = row[x];
                if (transparent && c == 0) {
                    continue;
                }
                layer->copied[at + x] = c;
                layer->valid[at + x] = 1;
                ui_put4(o0 + x * 2, o1 + x * 2, a0[x * 2], a0[x * 2 + 1], a1[x * 2], a1[x * 2 + 1], c);
            }
        }
        return;
    }
    if (destPitch != w->width || dx + width > w->width || dy + height > w->height) {
        return;
    }
    int F2 = s.frameW * 2;
    // Interface pictures drawn on the world (the action menu...): straight into the 2x world picture, which is
    // drawn again with the world anyway. (Characters and items on the world are drawn at 2x by the world.)
    if (w->id == display_win) {
        if (!s.interface || !gfx_hd_active() || (dx + width) * 2 > shadow_w || (dy + height) * 2 > shadow_h) {
            return;
        }
        for (int y = 0; y < height; y++) {
            const uint8_t* row = src + static_cast<size_t>(y) * srcPitch;
            const uint8_t* a0 = s.f2 + static_cast<size_t>((s.sy + y) * 2) * F2 + s.sx * 2;
            const uint8_t* a1 = a0 + F2;
            uint8_t* o0 = &shadow[static_cast<size_t>((dy + y) * 2) * shadow_w + dx * 2];
            uint8_t* o1 = o0 + shadow_w;
            for (int x = 0; x < width; x++) {
                uint8_t c = row[x];
                if (transparent && c == 0) {
                    continue;
                }
                ui_put4(o0 + x * 2, o1 + x * 2, a0[x * 2], a0[x * 2 + 1], a1[x * 2], a1[x * 2 + 1], c);
            }
        }
        return;
    }
    ui_stat[3]++;
    UiLayer& layer = ui_layer_of(w);
    int W2 = layer.width * 2;
    for (int y = 0; y < height; y++) {
        const uint8_t* row = src + static_cast<size_t>(y) * srcPitch;
        size_t at = static_cast<size_t>(dy + y) * layer.width + dx;
        const uint8_t* a0 = s.f2 + static_cast<size_t>((s.sy + y) * 2) * F2 + s.sx * 2;
        const uint8_t* a1 = a0 + F2;
        uint8_t* o0 = &layer.px2[static_cast<size_t>((dy + y) * 2) * W2 + dx * 2];
        uint8_t* o1 = o0 + W2;
        for (int x = 0; x < width; x++) {
            uint8_t c = row[x];
            if (transparent && c == 0) {
                continue;
            }
            layer.copied[at + x] = c;
            layer.valid[at + x] = 1;
            ui_put4(o0 + x * 2, o1 + x * 2, a0[x * 2], a0[x * 2 + 1], a1[x * 2], a1[x * 2 + 1], c);
        }
    }
}

// A scaled copy (an item picture fitted into its slot), told after it was made: the 2x art scaled the same way.
static void ui_scale(const unsigned char* src, int srcWidth, int srcHeight, int srcPitch, unsigned char* dest, int destWidth, int destHeight, int destPitch,
    bool transparent)
{
    UiSource s;
    if (srcWidth <= 0 || srcHeight <= 0 || destWidth <= 0 || destHeight <= 0) {
        return;
    }
    if (!ui_locate(src, srcPitch, &s)) {
        if (ui_last_pending) {
            ui_pend(src, srcPitch, srcWidth, srcHeight, dest, destPitch, transparent, s, true, destWidth, destHeight);
        }
        return;
    }
    if (s.sx + srcWidth > s.frameW || s.sy + srcHeight > s.frameH) {
        return;
    }
    int dx = 0;
    int dy = 0;
    Window* w = win_find_by_buffer(dest, &dx, &dy);
    if (w == NULL || w->id == display_win || destPitch != w->width || dx + destWidth > w->width || dy + destHeight > w->height) {
        return;
    }
    // The 1x picture's source pixel for each destination column and row, as cscale filled them.
    int stepX = (destWidth << 16) / srcWidth;
    int stepY = (destHeight << 16) / srcHeight;
    std::vector<int> colSrc(destWidth, -1);
    std::vector<int> rowSrc(destHeight, -1);
    for (int x = 0; x < srcWidth; x++) {
        for (int d = (x * stepX) >> 16; d < (((x + 1) * stepX) >> 16) && d < destWidth; d++) {
            colSrc[d] = x;
        }
    }
    for (int y = 0; y < srcHeight; y++) {
        for (int d = (y * stepY) >> 16; d < (((y + 1) * stepY) >> 16) && d < destHeight; d++) {
            rowSrc[d] = y;
        }
    }
    UiLayer& layer = ui_layer_of(w);
    int W2 = layer.width * 2;
    int F2 = s.frameW * 2;
    for (int y = 0; y < destHeight; y++) {
        if (rowSrc[y] < 0) {
            continue;
        }
        for (int x = 0; x < destWidth; x++) {
            if (colSrc[x] < 0) {
                continue;
            }
            uint8_t c = src[static_cast<size_t>(rowSrc[y]) * srcPitch + colSrc[x]];
            if (transparent && c == 0) {
                continue;
            }
            size_t at = static_cast<size_t>(dy + y) * layer.width + dx + x;
            layer.copied[at] = ui_override_scaled != NULL ? ui_override_scaled[static_cast<size_t>(y) * destWidth + x] : dest[static_cast<size_t>(y) * destPitch + x];
            layer.valid[at] = 1;
            uint8_t p[4];
            for (int j = 0; j < 2; j++) {
                for (int i = 0; i < 2; i++) {
                    int ax = s.sx * 2 + ((x * 2 + i) * srcWidth) / destWidth;
                    int ay = s.sy * 2 + ((y * 2 + j) * srcHeight) / destHeight;
                    p[j * 2 + i] = s.f2[static_cast<size_t>(ay) * F2 + ax];
                }
            }
            uint8_t* o0 = &layer.px2[static_cast<size_t>((dy + y) * 2) * W2 + (dx + x) * 2];
            ui_put4(o0, o0 + W2, p[0], p[1], p[2], p[3], c);
        }
    }
}

void gfx_hd_ui_init()
{
    grbuf_copy_hook = ui_copy;
    grbuf_scale_hook = ui_scale;
    win_free_hook = ui_window_freed;
}

// The pending copies whose 2x art has arrived, done again (at 2x now).
static void ui_replay_pending()
{
    if (ui_pending.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(hd_mutex);
        if (hd_ready_for_ui == 0) {
            return;
        }
        hd_ready_for_ui = 0;
    }
    std::vector<UiPending> waiting;
    std::vector<UiPending> list;
    list.swap(ui_pending);
    for (UiPending& p : list) {
        const uint8_t* f2 = hd_frame_2x_try(p.s.fid, p.s.frame, p.s.dir, p.s.frameW, p.s.frameH);
        if (f2 == NULL) {
            if (hd_art_waiting(p.s.fid)) {
                waiting.push_back(std::move(p));
            }
            continue;
        }
        int dx = 0;
        int dy = 0;
        Window* w = win_find_by_buffer(p.buffer, &dx, &dy);
        if (w == NULL || w->buffer != p.buffer) {
            continue;
        }
        UiSource s = p.s;
        s.f2 = f2;
        ui_override = &s;
        unsigned char* dest = w->buffer + static_cast<size_t>(p.dy) * w->width + p.dx;
        if (p.scaled) {
            ui_override_scaled = p.scaledResult.data();
            ui_scale(p.src.data(), p.width, p.height, p.width, dest, p.destWidth, p.destHeight, w->width, p.transparent);
            ui_override_scaled = NULL;
        } else {
            ui_copy(p.src.data(), p.width, p.height, p.width, dest, w->width, p.transparent);
        }
        ui_override = NULL;
    }
    for (UiPending& p : waiting) {
        ui_pending.push_back(std::move(p));
    }
}

bool gfx_hd_ui_has_ready()
{
    if (ui_pending.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(hd_mutex);
    return hd_ready_for_ui > 0;
}

void gfx_hd_ui_compose(const void* pixels, int pitch, int width, int height, uint32_t* big, const uint32_t* palette)
{
    ui_replay_pending();
    if (ui_layers.empty()) {
        return;
    }
    static std::vector<uint8_t> claimed;
    claimed.assign(static_cast<size_t>(width) * height, 0);
    int W = width * 2;
    // Top window first: a pixel belongs to the topmost shown window over it.
    for (int index = win_stack_count() - 1; index >= 0; index--) {
        Window* w = win_stack_at(index);
        if (w == NULL || w->buffer == NULL || (w->flags & WINDOW_HIDDEN) != 0) {
            continue;
        }
        bool seeThrough = (w->flags & WINDOW_TRANSPARENT) != 0;
        auto found = ui_layers.find(w->buffer);
        UiLayer* layer = found != ui_layers.end() && found->second.width == w->width && found->second.height == w->height ? &found->second : NULL;
        int x0 = std::max(0, w->rect.ulx);
        int y0 = std::max(0, w->rect.uly);
        int x1 = std::min(width - 1, w->rect.lrx);
        int y1 = std::min(height - 1, w->rect.lry);
        for (int y = y0; y <= y1; y++) {
            const uint32_t* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pixels) + static_cast<size_t>(y) * pitch);
            uint8_t* cl = &claimed[static_cast<size_t>(y) * width];
            int wy = y - w->rect.uly;
            const uint8_t* wrow = w->buffer + static_cast<size_t>(wy) * w->width;
            for (int x = x0; x <= x1; x++) {
                if (cl[x]) {
                    continue;
                }
                int wx = x - w->rect.ulx;
                uint8_t c = wrow[wx];
                if (seeThrough && c == 0) {
                    continue;
                }
                cl[x] = 1;
                if (layer == NULL) {
                    continue;
                }
                size_t i = static_cast<size_t>(wy) * layer->width + wx;
                if (!layer->valid[i] || layer->copied[i] != c || (src[x] & 0xFFFFFF) != palette[c]) {
                    continue;
                }
                const uint8_t* p0 = &layer->px2[static_cast<size_t>(wy * 2) * layer->width * 2 + wx * 2];
                const uint8_t* p1 = p0 + layer->width * 2;
                uint32_t* out0 = &big[static_cast<size_t>(y * 2) * W + x * 2];
                uint32_t* out1 = out0 + W;
                out0[0] = 0xFF000000u | palette[p0[0]];
                out0[1] = 0xFF000000u | palette[p0[1]];
                out1[0] = 0xFF000000u | palette[p1[0]];
                out1[1] = 0xFF000000u | palette[p1[1]];
                ui_stat[4]++;
            }
        }
    }
}

void gfx_hd_mouse_compose(int width, int height, uint32_t* big, const uint32_t* palette)
{
    if (mouse_hidden()) {
        return;
    }
    unsigned char* shape = NULL;
    int shapeW = 0;
    int shapeH = 0;
    int full = 0;
    int hotx = 0;
    int hoty = 0;
    char trans = 0;
    mouse_get_shape(&shape, &shapeW, &shapeH, &full, &hotx, &hoty, &trans);
    UiSource s;
    // Only a pointer that is one whole frame of interface art (the cursors): the inventory's action menu, an item
    // being carried and the like are pictures the game puts together itself -- shown as they are.
    if (shape == NULL || shapeW <= 0 || shapeH <= 0 || !ui_locate(shape, full, &s) || !s.interface
        || s.sx != 0 || s.sy != 0 || shapeW != s.frameW || shapeH != s.frameH || full != s.frameW) {
        return;
    }
    Rect rect;
    mouse_get_rect(&rect);
    int W = width * 2;
    int F2 = s.frameW * 2;
    for (int y = 0; y < shapeH; y++) {
        int sy = rect.uly + y;
        if (sy < 0 || sy >= height) {
            continue;
        }
        for (int x = 0; x < shapeW; x++) {
            int sx = rect.ulx + x;
            uint8_t c = shape[static_cast<size_t>(y) * full + x];
            if (sx < 0 || sx >= width || c == static_cast<uint8_t>(trans)) {
                continue;
            }
            // The pointer at 2x: its 2x pixels (the see-through ones keep what is under the pointer's 1x pixel).
            const uint8_t* a0 = s.f2 + static_cast<size_t>((s.sy + y) * 2) * F2 + (s.sx + x) * 2;
            const uint8_t* a1 = a0 + F2;
            uint32_t* out0 = &big[static_cast<size_t>(sy * 2) * W + sx * 2];
            uint32_t* out1 = out0 + W;
            uint8_t p[4] = { a0[0], a0[1], a1[0], a1[1] };
            uint32_t* o[4] = { out0, out0 + 1, out1, out1 + 1 };
            for (int k = 0; k < 4; k++) {
                if (p[k] != static_cast<uint8_t>(trans) && p[k] != 0) {
                    *o[k] = 0xFF000000u | palette[p[k]];
                }
            }
        }
    }
}

} // namespace fallout
