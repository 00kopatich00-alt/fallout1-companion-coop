#include "game/gfx_hd.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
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
#include "game/gfx.h"
#include "game/map.h"
#include "game/mapedit.h"
#include "game/object_types.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"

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
    FILE* stream = fopen(path.c_str(), "rb");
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
        }
    }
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
    std::string path = name != NULL ? std::string("DATA_HD\\") + name : std::string();
    unsigned int started = SDL_GetTicks();
    std::unique_ptr<HdArt> art = name != NULL ? hd_read(path) : nullptr;
    std::lock_guard<std::mutex> lock(hd_mutex);
    return hd_store(fid, std::move(art), SDL_GetTicks() - started);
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
        hd_queue.emplace_back(fid, std::string("DATA_HD\\") + name);
        if (!hd_worker_started) {
            hd_worker_started = true;
            std::thread(hd_worker).detach();
        }
        hd_wake.notify_one();
    }
    return NULL;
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
        debug_printf("\nCoop-gfx: the 2x world picture is %d x %d\n", w, h);
    }
    return true;
}

void gfx_hd_reset()
{
    shadow_w = 0;
    shadow_h = 0;
    shadow.clear();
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
    }
}

void gfx_hd_blit(int fid, int frame, int rotation, const unsigned char* original, int frameWidth, int frameHeight, int originX, int originY,
    const Rect* clip, int mode, int light, const unsigned char* blendTable, const unsigned char* grayTable, const int* lightMap,
    const Rect* eggRect, const unsigned char* eggMask, int eggWidth)
{
    int x0, y0, x1, y1;
    if (original == NULL || !gfx_hd_active() || !hd_bounds(clip, &x0, &y0, &x1, &y1)) {
        return;
    }
    HdBlitTimer timer;
    // The 2x frame when there is one of exactly twice the size (else the original, each pixel doubled).
    const uint8_t* hd = NULL;
    if (fid != -1) {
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
        for (int x = x0; x <= x1; x++) {
            int fx = x - ox;
            if (fx < 0 || fx >= hdWidth) {
                continue;
            }
            unsigned char b = hd != NULL ? hd[fy * hdWidth + fx] : original[(fy >> 1) * frameWidth + (fx >> 1)];
            if (b == 0) {
                continue;
            }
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
};

struct UiLayer {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> copied; // 1x, as copied
    std::vector<uint8_t> valid;  // 1 where copied holds an art pixel
    std::vector<uint8_t> px2;    // 2x
};

static std::map<const uint8_t*, UiArtBlob> ui_blobs; // loaded interface art files (start -> end, fid)
static std::unordered_map<const uint8_t*, UiLayer> ui_layers; // window picture -> its layer

void gfx_hd_art_loaded(int fid, const unsigned char* data, int size)
{
    gfx_hd_art_freed(data);
    int type = FID_TYPE(fid);
    if (type != OBJ_TYPE_INTERFACE && type != OBJ_TYPE_INVENTORY && type != OBJ_TYPE_SKILLDEX && type != OBJ_TYPE_BACKGROUND) {
        return;
    }
    if (data != NULL && size > 0) {
        ui_blobs[data] = { data + size, fid };
    }
}

void gfx_hd_art_freed(const void* data)
{
    ui_blobs.erase(static_cast<const uint8_t*>(data));
}

static void ui_window_freed(const unsigned char* buffer)
{
    ui_layers.erase(buffer);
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

static void ui_copy(const unsigned char* src, int width, int height, int srcPitch, unsigned char* dest, int destPitch, bool transparent)
{
    // Kept in every mode: switching to UPSCALED later finds the interface already drawn.
    if (ui_blobs.empty() || width <= 0 || height <= 0) {
        return;
    }
    auto it = ui_blobs.upper_bound(src);
    if (it == ui_blobs.begin()) {
        return;
    }
    --it;
    if (src >= it->second.end) {
        return;
    }
    int fid = it->second.fid;
    Art* art = reinterpret_cast<Art*>(const_cast<uint8_t*>(it->first));
    // Which frame, and where in it.
    int frame = -1;
    int dir = -1;
    int frameW = 0;
    int frameH = 0;
    const uint8_t* data = NULL;
    for (int d = 0; d < 6 && frame < 0; d++) {
        if (d > 0 && art->dataOffsets[d] == art->dataOffsets[d - 1]) {
            break;
        }
        for (int f = 0; f < art->frameCount; f++) {
            const uint8_t* fd = art_frame_data(art, f, d);
            int fw = art_frame_width(art, f, d);
            int fh = art_frame_length(art, f, d);
            if (fd != NULL && src >= fd && src < fd + static_cast<size_t>(fw) * fh) {
                frame = f;
                dir = d;
                frameW = fw;
                frameH = fh;
                data = fd;
                break;
            }
        }
    }
    ui_stat[0]++;
    if (frame < 0 || srcPitch != frameW) {
        return;
    }
    int sx = static_cast<int>((src - data) % frameW);
    int sy = static_cast<int>((src - data) / frameW);
    if (sx + width > frameW || sy + height > frameH) {
        return;
    }
    const uint8_t* f2 = hd_frame_2x(fid, frame, dir, frameW, frameH);
    ui_stat[1]++;
    if (f2 == NULL) {
        return;
    }
    int dx = 0;
    int dy = 0;
    Window* w = win_find_by_buffer(dest, &dx, &dy);
    ui_stat[2]++;
    if (w == NULL || destPitch != w->width || dx + width > w->width || dy + height > w->height) {
        return;
    }
    // Interface pictures drawn on the world (the action menu...): straight into the 2x world picture, which is
    // drawn again with the world anyway.
    if (w->id == display_win) {
        if (!gfx_hd_active() || static_cast<int>(dx + width) * 2 > shadow_w || static_cast<int>(dy + height) * 2 > shadow_h) {
            return;
        }
        int F2w = frameW * 2;
        for (int y = 0; y < height; y++) {
            const uint8_t* s = src + static_cast<size_t>(y) * srcPitch;
            const uint8_t* a0 = f2 + static_cast<size_t>((sy + y) * 2) * F2w + sx * 2;
            const uint8_t* a1 = a0 + F2w;
            uint8_t* o0 = &shadow[static_cast<size_t>((dy + y) * 2) * shadow_w + dx * 2];
            uint8_t* o1 = o0 + shadow_w;
            for (int x = 0; x < width; x++) {
                uint8_t c = s[x];
                if (transparent && c == 0) {
                    continue;
                }
                uint8_t p[4] = { a0[x * 2], a0[x * 2 + 1], a1[x * 2], a1[x * 2 + 1] };
                for (uint8_t& v : p) {
                    if (v == 0 && c != 0) {
                        v = c;
                    }
                }
                o0[x * 2] = p[0];
                o0[x * 2 + 1] = p[1];
                o1[x * 2] = p[2];
                o1[x * 2 + 1] = p[3];
            }
        }
        return;
    }
    ui_stat[3]++;
    UiLayer& layer = ui_layers[w->buffer];
    if (layer.width != w->width || layer.height != w->height) {
        layer.width = w->width;
        layer.height = w->height;
        layer.copied.assign(static_cast<size_t>(w->width) * w->height, 0);
        layer.valid.assign(static_cast<size_t>(w->width) * w->height, 0);
        layer.px2.assign(static_cast<size_t>(w->width) * w->height * 4, 0);
    }
    int W2 = layer.width * 2;
    int F2 = frameW * 2;
    for (int y = 0; y < height; y++) {
        const uint8_t* s = src + static_cast<size_t>(y) * srcPitch;
        size_t row = static_cast<size_t>(dy + y) * layer.width + dx;
        const uint8_t* a0 = f2 + static_cast<size_t>((sy + y) * 2) * F2 + sx * 2;
        const uint8_t* a1 = a0 + F2;
        uint8_t* o0 = &layer.px2[static_cast<size_t>((dy + y) * 2) * W2 + dx * 2];
        uint8_t* o1 = o0 + W2;
        for (int x = 0; x < width; x++) {
            uint8_t c = s[x];
            if (transparent && c == 0) {
                continue;
            }
            layer.copied[row + x] = c;
            layer.valid[row + x] = 1;
            // A see-through 2x pixel of a solid 1x one (the edge of a cut-out picture): the 1x colour.
            uint8_t p[4] = { a0[x * 2], a0[x * 2 + 1], a1[x * 2], a1[x * 2 + 1] };
            for (uint8_t& v : p) {
                if (v == 0 && c != 0) {
                    v = c;
                }
            }
            o0[x * 2] = p[0];
            o0[x * 2 + 1] = p[1];
            o1[x * 2] = p[2];
            o1[x * 2 + 1] = p[3];
        }
    }
}

void gfx_hd_ui_init()
{
    grbuf_copy_hook = ui_copy;
    win_free_hook = ui_window_freed;
}

void gfx_hd_ui_compose(const void* pixels, int pitch, int width, int height, uint32_t* big, const uint32_t* palette)
{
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

} // namespace fallout
