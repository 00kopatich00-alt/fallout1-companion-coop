#include "game/gfx_hd.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "game/art.h"
#include "game/coopnet.h"
#include "game/gfx.h"
#include "game/map.h"
#include "game/mapedit.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"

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

static std::unordered_map<int, std::unique_ptr<HdArt>> hd_cache;
static int hd_loaded = 0;

static int be16(const uint8_t* p)
{
    return static_cast<int16_t>((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

static HdArt* hd_art(int fid)
{
    auto it = hd_cache.find(fid);
    if (it != hd_cache.end()) {
        return it->second.get();
    }
    std::unique_ptr<HdArt> art;
    char* name = art_get_name(fid);
    if (name != NULL) {
        std::string path = std::string("DATA_HD\\") + name;
        FILE* stream = fopen(path.c_str(), "rb");
        if (stream != NULL) {
            art.reset(new HdArt());
            fseek(stream, 0, SEEK_END);
            long size = ftell(stream);
            fseek(stream, 0, SEEK_SET);
            art->file.resize(size > 0 ? size : 0);
            bool readOk = size > 62 && fread(art->file.data(), 1, size, stream) == static_cast<size_t>(size);
            // Packed ("HDLZ", unpacked size, coopnet's LZ): the characters' frames.
            if (readOk && memcmp(art->file.data(), "HDLZ", 4) == 0) {
                uint32_t raw = 0;
                memcpy(&raw, art->file.data() + 4, 4);
                std::vector<uint8_t> unpacked(raw);
                readOk = raw > 62 && raw < (64u << 20)
                    && coopnet_lz_unpack(art->file.data() + 8, static_cast<int>(art->file.size()) - 8, unpacked.data(), static_cast<int>(raw));
                if (readOk) {
                    art->file.swap(unpacked);
                    size = static_cast<long>(raw);
                }
            }
            if (readOk) {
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
                hd_loaded++;
            } else {
                art.reset();
            }
            fclose(stream);
        }
    }
    HdArt* result = art.get();
    hd_cache[fid] = std::move(art);
    return result;
}

// --- The shadow -----------------------------------------------------------------------------------------------

static std::vector<uint8_t> shadow;
static int shadow_w = 0; // 2x the world window
static int shadow_h = 0;

bool gfx_hd_active()
{
    if (gfx_mode() != GFX_UPSCALED || mapedit_in_session() || display_win == -1) {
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
    // The 2x frame when there is one of exactly twice the size (else the original, each pixel doubled).
    const uint8_t* hd = NULL;
    if (fid != -1) {
        HdArt* art = hd_art(fid);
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
    if (gfx_mode() != GFX_UPSCALED || area == NULL) {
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
    if (!head_on || gfx_mode() != GFX_UPSCALED || !win_is_shown(head_win)) {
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

} // namespace fallout
