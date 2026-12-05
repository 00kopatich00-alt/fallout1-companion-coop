// Coop (graphics): making the 2x art pack (DATA_HD). Two command-line steps around an AI upscaler:
//   fallout-ce.exe --hd-export=<types> --hd-dir=<dir>    every frame of those art types as PNG (1x)
//   (realesrgan-ncnn-vulkan -i <dir>\in -o <dir>\out4 -n realesrgan-x4plus -s 4)
//   fallout-ce.exe --hd-import --hd-dir=<dir>            the 4x results -> 2x frames in the game's palette ->
//                                                         DATA_HD\art\...\NAME.FRM
// Types: tiles walls scenery items misc inven intrface heads skilldex backgrnd (comma separated).
#include "plib/db/db.h"
#include "game/gfx_hdtool.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#endif

#include "game/art.h"
#include "game/coopnet.h"
#include "game/gconfig.h"
#include "game/object_types.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "platform_compat.h"

namespace fallout {

static std::string hd_types;
static std::string hd_dir;
static bool hd_export = false;
static bool hd_count = false;
static bool hd_sheet_export = false;
static bool hd_sheet_import = false;
static int hd_chunk = 0;
static bool hd_pack = false;
static bool hd_import = false;
static bool hd_missing_only = false;
// --hd-lang: only the pictures with words in them (the ones DATA_LANG\ENGLISH has its own copy of), in the language
// the game is set to; their 2x goes to DATA_HD_LANG\<LANGUAGE>\ (the game takes it from there in that language).
static bool hd_lang = false;
// --hd-sharpen=<percent> --hd-sharpen-out=<folder> [--hd-sharpen-only=<path part>]: the 2x art of DATA_HD made
// sharper (an unsharp mask, back to the palette) and written to <folder> (DATA_HD itself is left as it is).
static int hd_sharpen = 0;
// --hd-fix-ui=<threshold> --hd-sharpen-out=<folder>: the interface's 2x art where the AI got small details wrong
// (letters: "SKILLDEX" came out as "BK:LLOEX") -- those parts are made from the original instead (Scale2x, crisp),
// written to <folder>; a before/after picture of each changed one goes to <folder>\_preview.
static int hd_fix_ui = 0;
static std::string hd_sharpen_out;
static std::string hd_sharpen_only;

void gfx_hdtool_parse(int argc, char** argv)
{
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "--hd-export=", 12) == 0) {
            hd_export = true;
            hd_types = argv[i] + 12;
        } else if (strncmp(argv[i], "--hd-count=", 11) == 0) {
            // Like --hd-export, but only counts the frames and their pixels (nothing written).
            hd_export = true;
            hd_count = true;
            hd_types = argv[i] + 11;
        } else if (strncmp(argv[i], "--hd-sheet-export=", 18) == 0) {
            hd_sheet_export = true;
            hd_types = argv[i] + 18;
        } else if (strncmp(argv[i], "--hd-sheet-import=", 18) == 0) {
            hd_sheet_import = true;
            hd_types = argv[i] + 18;
        } else if (strncmp(argv[i], "--hd-chunk=", 11) == 0) {
            hd_chunk = atoi(argv[i] + 11);
        } else if (strcmp(argv[i], "--hd-pack") == 0) {
            // Every unpacked FRM of DATA_HD packed ("HDLZ"): the same pictures in less space.
            hd_pack = true;
        } else if (strcmp(argv[i], "--hd-lang") == 0) {
            hd_lang = true;
        } else if (strcmp(argv[i], "--hd-missing") == 0) {
            hd_missing_only = true;
        } else if (strcmp(argv[i], "--hd-import") == 0) {
            hd_import = true;
        } else if (strncmp(argv[i], "--hd-sharpen=", 13) == 0) {
            hd_sharpen = atoi(argv[i] + 13);
        } else if (strncmp(argv[i], "--hd-fix-ui=", 12) == 0) {
            hd_fix_ui = atoi(argv[i] + 12);
        } else if (strncmp(argv[i], "--hd-sharpen-out=", 17) == 0) {
            hd_sharpen_out = argv[i] + 17;
        } else if (strncmp(argv[i], "--hd-sharpen-only=", 18) == 0) {
            hd_sharpen_only = argv[i] + 18;
        } else if (strncmp(argv[i], "--hd-dir=", 9) == 0) {
            hd_dir = argv[i] + 9;
        }
    }
}

bool gfx_hdtool_active()
{
    return hd_export || hd_import || hd_sheet_export || hd_sheet_import || hd_pack || hd_sharpen > 0 || hd_fix_ui > 0;
}

#ifdef _WIN32

static IWICImagingFactory* wic = NULL;

static bool wic_init()
{
    if (wic != NULL) {
        return true;
    }
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
}

static std::wstring widen(const std::string& s)
{
    return std::wstring(s.begin(), s.end());
}

// BGRA, top-down.
static bool png_write(const std::string& path, int w, int h, const std::vector<uint32_t>& bgra)
{
    IWICStream* stream = NULL;
    IWICBitmapEncoder* encoder = NULL;
    IWICBitmapFrameEncode* frame = NULL;
    bool ok = false;
    if (SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(widen(path).c_str(), GENERIC_WRITE))
        && SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, NULL, &encoder)) && SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache))
        && SUCCEEDED(encoder->CreateNewFrame(&frame, NULL)) && SUCCEEDED(frame->Initialize(NULL)) && SUCCEEDED(frame->SetSize(w, h))) {
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&format))
            && SUCCEEDED(frame->WritePixels(h, w * 4, w * h * 4, reinterpret_cast<BYTE*>(const_cast<uint32_t*>(bgra.data()))))
            && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit())) {
            ok = true;
        }
    }
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    return ok;
}

static bool png_read(const std::string& path, int* w, int* h, std::vector<uint32_t>& bgra)
{
    IWICBitmapDecoder* decoder = NULL;
    IWICBitmapFrameDecode* frame = NULL;
    IWICFormatConverter* converter = NULL;
    bool ok = false;
    if (SUCCEEDED(wic->CreateDecoderFromFilename(widen(path).c_str(), NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))
        && SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&converter))
        && SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) {
        UINT uw = 0, uh = 0;
        converter->GetSize(&uw, &uh);
        bgra.resize(static_cast<size_t>(uw) * uh);
        if (SUCCEEDED(converter->CopyPixels(NULL, uw * 4, uw * uh * 4, reinterpret_cast<BYTE*>(bgra.data())))) {
            *w = static_cast<int>(uw);
            *h = static_cast<int>(uh);
            ok = true;
        }
    }
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    return ok;
}

#endif

struct HdType {
    const char* name;
    int objectType;
};
static const HdType kHdTypes[] = {
    { "critters", OBJ_TYPE_CRITTER }, { "looks", OBJ_TYPE_CRITTER }, { "items", OBJ_TYPE_ITEM }, { "scenery", OBJ_TYPE_SCENERY }, { "walls", OBJ_TYPE_WALL }, { "tiles", OBJ_TYPE_TILE },
    { "misc", OBJ_TYPE_MISC }, { "intrface", OBJ_TYPE_INTERFACE }, { "inven", OBJ_TYPE_INVENTORY }, { "heads", OBJ_TYPE_HEAD },
    { "backgrnd", OBJ_TYPE_BACKGROUND }, { "skilldex", OBJ_TYPE_SKILLDEX },
};

// Animated colours of the palette (fire, water, screens): kept exactly, never chosen for new pixels.
static bool hd_cycling(int index)
{
    return index >= 229 && index <= 254;
}

static int hd_directions(Art* art)
{
    int count = 1;
    for (int d = 1; d < 6; d++) {
        if (art->dataOffsets[d] != art->dataOffsets[d - 1]) {
            count = d + 1;
        }
    }
    return count;
}

static std::string hd_frame_name(int fid, int dir, int frame)
{
    char name[64];
    if ((fid & 0x00FFF000) == 0 && FID_TYPE(fid) != OBJ_TYPE_HEAD) {
        snprintf(name, sizeof(name), "%d_%d_%d_%d.png", FID_TYPE(fid), fid & 0xFFF, dir, frame);
    } else {
        snprintf(name, sizeof(name), "f%08x_%d_%d.png", static_cast<unsigned int>(fid), dir, frame);
    }
    return name;
}

// "looks": the hero looks' own files only (critters\\LK<n>\\..., the ones their packs really have -- an animation a
// pack lacks is the standard hero's, which has its 2x already).
static bool hd_looks_only()
{
    return ("," + hd_types + ",").find(",looks,") != std::string::npos;
}

// --hd-lang: whether this art has no words in it (not one of DATA_LANG\ENGLISH's pictures).
static bool hd_lang_skip(int fid)
{
    if (!hd_lang) {
        return false;
    }
    char* name = art_get_name(fid);
    // ...and only those the English pack has a 2x of (not the endings' slides, with palettes of their own).
    return name == NULL || !std::filesystem::exists(std::string("DATA_LANG\\ENGLISH\\") + name)
        || !std::filesystem::exists(std::string("DATA_HD\\") + name);
}

// Where the 2x art goes: DATA_HD\, or DATA_HD_LANG\<LANGUAGE>\ for --hd-lang.
static std::string hd_out_root()
{
    if (!hd_lang) {
        return "DATA_HD\\";
    }
    char* language = NULL;
    std::string folder = "RUSSIAN";
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language) && language != NULL) {
        folder = language;
    }
    std::transform(folder.begin(), folder.end(), folder.begin(), [](unsigned char c) { return static_cast<char>(toupper(c)); });
    return "DATA_HD_LANG\\" + folder + "\\";
}

// Every art file of a type, as FIDs: one per list entry; heads have one per mood and fidget/talk picture.
static std::vector<int> hd_fids(int objectType)
{
    static const char* const head2 = "vfngfbnfvppp";
    std::vector<int> fids;
    int total = art_total(objectType);
    for (int index = 0; index < total; index++) {
        if (objectType == OBJ_TYPE_CRITTER && hd_looks_only()) {
            char* first = art_get_name(art_id(objectType, index, 0, 0, 0));
            if (first == NULL || strstr(first, "\\lk") == NULL) {
                continue;
            }
        }
        if (objectType == OBJ_TYPE_CRITTER) {
            std::map<std::string, int> seen;
            for (int anim = 0; anim < 64; anim++) {
                for (int weapon = 0; weapon < 16; weapon++) {
                    for (int rotation = 0; rotation < 6; rotation++) {
                        int fid = art_id(objectType, index, anim, weapon, rotation);
                        char* name = art_get_name(fid);
                        if (name == NULL || seen.count(name) != 0) {
                            continue;
                        }
                        seen[name] = fid;
                        if (hd_looks_only() && !db_look_pack_has(name)) {
                            continue;
                        }
                        if (art_exists(fid)) {
                            fids.push_back(fid);
                        }
                    }
                }
            }
            continue;
        }
        if (objectType != OBJ_TYPE_HEAD) {
            fids.push_back(art_id(objectType, index, 0, 0, 0));
            continue;
        }
        for (int anim = 0; anim < 12; anim++) {
            if (head2[anim] == 'f') {
                for (int fidget = 1; fidget <= 3; fidget++) {
                    fids.push_back(art_id(objectType, index, anim, fidget, 0));
                }
            } else {
                fids.push_back(art_id(objectType, index, anim, 0, 0));
            }
        }
    }
    return fids;
}

#ifdef _WIN32
static int hd_run_export()
{
    std::string in = hd_dir + "\\in";
    CreateDirectoryA(hd_dir.c_str(), NULL);
    CreateDirectoryA(in.c_str(), NULL);
    int frames = 0;
    long long countedPixels = 0;
    for (const HdType& type : kHdTypes) {
        if (("," + hd_types + ",").find(std::string(",") + type.name + ",") == std::string::npos) {
            continue;
        }
        std::vector<int> fids = hd_fids(type.objectType);
        int total = static_cast<int>(fids.size());
        for (int fid : fids) {
            if (!art_exists(fid) || hd_lang_skip(fid)) {
                continue;
            }
            // --hd-missing: only art that has no 2x file yet (a picture that failed before skipped its whole file).
            if (hd_missing_only) {
                char* artName = art_get_name(fid);
                if (artName != NULL && std::filesystem::exists(std::string("DATA_HD\\") + artName)) {
                    continue;
                }
            }
            CacheEntry* handle = NULL;
            Art* art = art_ptr_lock(fid, &handle);
            if (art == NULL) {
                continue;
            }
            int dirs = hd_directions(art);
            for (int dir = 0; dir < dirs; dir++) {
                for (int frame = 0; frame < art->frameCount; frame++) {
                    int w = art_frame_width(art, frame, dir);
                    int h = art_frame_length(art, frame, dir);
                    unsigned char* data = art_frame_data(art, frame, dir);
                    if (data == NULL || w <= 0 || h <= 0) {
                        continue;
                    }
                    // Colours spread into the transparent border (no dark halos from the upscaler). Tiny pictures go
                    // on a canvas of at least 32x32 (the upscaler crashes the graphics driver on them).
                    int frameW = w;
                    int frameH = h;
                    w = std::max(w, 32);
                    h = std::max(h, 32);
                    std::vector<int> colour(static_cast<size_t>(w) * h, -1);
                    std::vector<int> queue;
                    for (int y = 0; y < frameH; y++) {
                        for (int x = 0; x < frameW; x++) {
                            int index = data[y * frameW + x];
                            if (index != 0) {
                                colour[y * w + x] = index;
                                queue.push_back(y * w + x);
                            }
                        }
                    }
                    if (queue.empty()) {
                        colour[0] = 1;
                        queue.push_back(0);
                    }
                    for (size_t q = 0; q < queue.size(); q++) {
                        int i = queue[q];
                        int x = i % w, y = i / w;
                        const int nx[4] = { x - 1, x + 1, x, x };
                        const int ny[4] = { y, y, y - 1, y + 1 };
                        for (int k = 0; k < 4; k++) {
                            if (nx[k] >= 0 && nx[k] < w && ny[k] >= 0 && ny[k] < h) {
                                int j = ny[k] * w + nx[k];
                                if (colour[j] == -1) {
                                    colour[j] = colour[i];
                                    queue.push_back(j);
                                }
                            }
                        }
                    }
                    std::vector<uint32_t> bgra(static_cast<size_t>(w) * h);
                    for (int i = 0; i < w * h; i++) {
                        int c = colour[i] < 0 ? 0 : colour[i];
                        uint32_t r = std::min(255, cmap[c * 3] * 4);
                        uint32_t g = std::min(255, cmap[c * 3 + 1] * 4);
                        uint32_t b = std::min(255, cmap[c * 3 + 2] * 4);
                        bgra[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
                    }
                    if (hd_count) {
                        frames++;
                        countedPixels += static_cast<long long>(frameW) * frameH;
                        continue;
                    }
                    if (png_write(in + "\\" + hd_frame_name(fid, dir, frame), w, h, bgra)) {
                        frames++;
                    }
                }
            }
            art_ptr_unlock(handle);
        }
        debug_printf("\nCoop-hd: exported %s (%d art files)\n", type.name, total);
    }
    debug_printf("\nCoop-hd: export done, %d frames in %s\n", frames, in.c_str());
    if (hd_count) {
        printf("counted %d frames, %lld pixels\n", frames, countedPixels);
    } else {
        printf("exported %d frames\n", frames);
    }
    return 0;
}

static void put16(std::vector<uint8_t>& out, int v)
{
    out.push_back(static_cast<uint8_t>((v >> 8) & 255));
    out.push_back(static_cast<uint8_t>(v & 255));
}

static void put32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int i = 3; i >= 0; i--) {
        out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 255));
    }
}

static void hd_mkdirs(const std::string& path)
{
    for (size_t i = 0; i < path.size(); i++) {
        if (path[i] == '\\' || path[i] == '/') {
            CreateDirectoryA(path.substr(0, i).c_str(), NULL);
        }
    }
}

// A blue-ish colour of the palette.
static bool hd_bluish(int index)
{
    if (index <= 0 || index > 255) {
        return false;
    }
    int r = cmap[index * 3] * 4, g = cmap[index * 3 + 1] * 4, b = cmap[index * 3 + 2] * 4;
    return b > r + 40 && b > g + 25;
}

// Fallout's own art (the walls above all) has a fringe of blue pixels along some outer edges, left from how it was
// rendered; at 2x it shows as a dotted blue line. A blue colour chosen for a 2x pixel on the outer edge of a thing
// that is not blue itself: the most common colour just inside instead (-1: keep the colour).
static int hd_fringe_fix(const unsigned char* data, int w, int h, int x, int y, int chosen)
{
    if (!hd_bluish(chosen)) {
        return -1;
    }
    int ox = x / 2, oy = y / 2;
    auto at = [&](int xx, int yy) {
        return xx >= 0 && xx < w && yy >= 0 && yy < h ? static_cast<int>(data[yy * w + xx]) : 0;
    };
    bool edge = at(ox, oy) == 0;
    int opaqueNear = 0, blueNear = 0;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) {
                continue;
            }
            int v = at(ox + dx, oy + dy);
            if (v == 0) {
                edge = true;
            } else {
                opaqueNear++;
                if (hd_bluish(v)) {
                    blueNear++;
                }
            }
        }
    }
    if (!edge || blueNear * 2 > opaqueNear) {
        return -1;
    }
    int counts[256] = { 0 };
    int best = -1;
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int v = at(ox + dx, oy + dy);
            if (v == 0 || hd_bluish(v) || hd_cycling(v)) {
                continue;
            }
            counts[v]++;
            if (best == -1 || counts[v] > counts[best]) {
                best = v;
            }
        }
    }
    return best;
}

// The 2x outline of a frame: the original shape smoothed (a Gaussian over the 1x see-through mask, cut at half), so
// curves and slopes get finer steps instead of doubled staircases; 1-pixel-thin parts (antennas, barrels) are kept.
static bool hd_smooth_solid(const unsigned char* data, int w, int h, int x, int y)
{
    auto op = [&](int xx, int yy) {
        return xx >= 0 && xx < w && yy >= 0 && yy < h && data[yy * w + xx] != 0 ? 1.0f : 0.0f;
    };
    const float sigma = 0.6f;
    float u = (x + 0.5f) / 2.0f - 0.5f;
    float v = (y + 0.5f) / 2.0f - 0.5f;
    int fu = static_cast<int>(std::floor(u));
    int fv = static_cast<int>(std::floor(v));
    float sum = 0.0f, total = 0.0f;
    for (int yy = fv - 1; yy <= fv + 2; yy++) {
        for (int xx = fu - 1; xx <= fu + 2; xx++) {
            float weight = std::exp(-((xx - u) * (xx - u) + (yy - v) * (yy - v)) / (2.0f * sigma * sigma));
            sum += weight * op(xx, yy);
            total += weight;
        }
    }
    if (sum >= total * 0.5f) {
        return true;
    }
    int ox = x / 2, oy = y / 2;
    if (op(ox, oy) == 0.0f) {
        return false;
    }
    return op(ox - 1, oy) + op(ox + 1, oy) < 2.0f && op(ox, oy - 1) + op(ox, oy + 1) < 2.0f;
}

static int hd_run_import()
{
    std::string out4 = hd_dir + "\\out4";
    // Nearest palette colour for every 5-bit-per-channel colour (no index 0, no animated colours).
    std::vector<uint8_t> nearest(32 * 32 * 32);
    for (int r = 0; r < 32; r++) {
        for (int g = 0; g < 32; g++) {
            for (int b = 0; b < 32; b++) {
                int best = 1, bestDistance = 1 << 30;
                for (int i = 1; i < 256; i++) {
                    if (hd_cycling(i)) {
                        continue;
                    }
                    int dr = cmap[i * 3] * 4 - (r * 8 + 4);
                    int dg = cmap[i * 3 + 1] * 4 - (g * 8 + 4);
                    int db = cmap[i * 3 + 2] * 4 - (b * 8 + 4);
                    int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
                    if (d < bestDistance) {
                        bestDistance = d;
                        best = i;
                    }
                }
                nearest[(r << 10) | (g << 5) | b] = static_cast<uint8_t>(best);
            }
        }
    }

    int written = 0;
    int missing = 0;
    for (const HdType& type : kHdTypes) {
        for (int fid : hd_fids(type.objectType)) {
            // Only art that was exported (and upscaled).
            std::string probe = out4 + "\\" + hd_frame_name(fid, 0, 0);
            if (GetFileAttributesA(probe.c_str()) == INVALID_FILE_ATTRIBUTES) {
                continue;
            }
            CacheEntry* handle = NULL;
            Art* art = art_ptr_lock(fid, &handle);
            if (art == NULL) {
                continue;
            }
            int dirs = hd_directions(art);
            std::vector<uint8_t> body;
            int dataOffsets[6] = { 0 };
            bool complete = true;
            for (int dir = 0; dir < dirs && complete; dir++) {
                dataOffsets[dir] = static_cast<int>(body.size());
                for (int frame = 0; frame < art->frameCount; frame++) {
                    int w = art_frame_width(art, frame, dir);
                    int h = art_frame_length(art, frame, dir);
                    unsigned char* data = art_frame_data(art, frame, dir);
                    int hx = 0, hy = 0;
                    art_frame_hot(art, frame, dir, &hx, &hy);
                    int aw = 0, ah = 0;
                    std::vector<uint32_t> ai;
                    if (!png_read(out4 + "\\" + hd_frame_name(fid, dir, frame), &aw, &ah, ai) || aw < w * 4 || ah < h * 4) {
                        complete = false;
                        missing++;
                        break;
                    }
                    int W = w * 2, H = h * 2;
                    std::vector<uint8_t> px(static_cast<size_t>(W) * H, 0);
                    for (int y = 0; y < H; y++) {
                        for (int x = 0; x < W; x++) {
                            int ox = x / 2, oy = y / 2;
                            int original = data[oy * w + ox];
                            // The shape: Scale2x on the transparency, so edges are smoothed but not blurred.
                            auto opaque = [&](int xx, int yy) {
                                xx = std::clamp(xx, 0, w - 1);
                                yy = std::clamp(yy, 0, h - 1);
                                return data[yy * w + xx] != 0;
                            };
                            (void)opaque;
                            bool solid = hd_smooth_solid(data, w, h, x, y);
                            if (!solid) {
                                continue;
                            }
                            if (hd_cycling(original)) {
                                px[y * W + x] = static_cast<uint8_t>(original);
                                continue;
                            }
                            // The AI's 4x picture, averaged down to 2x.
                            int sr = 0, sg = 0, sb = 0;
                            for (int dy = 0; dy < 2; dy++) {
                                for (int dx = 0; dx < 2; dx++) {
                                    uint32_t p = ai[(y * 2 + dy) * aw + x * 2 + dx];
                                    sr += (p >> 16) & 255;
                                    sg += (p >> 8) & 255;
                                    sb += p & 255;
                                }
                            }
                            px[y * W + x] = nearest[((sr / 4) >> 3 << 10) | ((sg / 4) >> 3 << 5) | ((sb / 4) >> 3)];
                            int fringe = hd_fringe_fix(data, w, h, x, y, px[y * W + x]);
                            if (fringe > 0) {
                                px[y * W + x] = static_cast<uint8_t>(fringe);
                            }
                        }
                    }
                    put16(body, W);
                    put16(body, H);
                    put32(body, W * H);
                    put16(body, hx * 2);
                    put16(body, hy * 2);
                    body.insert(body.end(), px.begin(), px.end());
                }
            }
            if (complete) {
                for (int dir = dirs; dir < 6; dir++) {
                    dataOffsets[dir] = dataOffsets[dirs - 1];
                }
                std::vector<uint8_t> file;
                put32(file, 4);
                put16(file, art->framesPerSecond);
                put16(file, art->actionFrame);
                put16(file, art->frameCount);
                for (int d = 0; d < 6; d++) put16(file, art->xOffsets[d] * 2);
                for (int d = 0; d < 6; d++) put16(file, art->yOffsets[d] * 2);
                for (int d = 0; d < 6; d++) put32(file, dataOffsets[d]);
                put32(file, static_cast<uint32_t>(body.size()));
                file.insert(file.end(), body.begin(), body.end());
                std::string name = art_get_name(fid);
                std::string path = hd_out_root() + name;
                hd_mkdirs(path);
                FILE* stream = fopen(path.c_str(), "wb");
                if (stream != NULL) {
                    fwrite(file.data(), 1, file.size(), stream);
                    fclose(stream);
                    written++;
                }
            }
            art_ptr_unlock(handle);
        }
    }
    debug_printf("\nCoop-hd: import done, %d HD art files written to DATA_HD (%d frames missing)\n", written, missing);
    printf("imported %d art files (%d frames missing)\n", written, missing);
    return 0;
}

// --- Sheets: many small frames on one big picture --------------------------------------------------------------
// The upscaler spends most of its time on each picture's start, not its pixels: the characters' ~290,000 small
// frames go on 1024x1024 sheets instead, in chunks (export a chunk, upscale it, import it, delete its pictures).
//   --hd-sheet-export=<types> --hd-chunk=<n>    the chunk's sheets in <dir>\in, its layout in <dir>\layout.txt
//   --hd-sheet-import=<types> --hd-chunk=<n>    <dir>\out4 (4x sheets) -> DATA_HD frames (packed)
// Exit code 3: there is no such chunk (all done).

static const int kSheetSize = 1024;
static const int kSheetPad = 4;
static const int kChunkFrames = 5000;

struct SheetFrame {
    int sheet;
    int x;
    int y;
    int w;
    int h;
    int fid;
    int dir;
    int frame;
};

// The FIDs of chunk n (whole art files, about kChunkFrames frames each).
static bool hd_chunk_fids(int chunk, std::vector<int>& out)
{
    out.clear();
    int current = 0;
    int frames = 0;
    for (const HdType& type : kHdTypes) {
        if (("," + hd_types + ",").find(std::string(",") + type.name + ",") == std::string::npos) {
            continue;
        }
        for (int fid : hd_fids(type.objectType)) {
            CacheEntry* handle = NULL;
            Art* art = art_ptr_lock(fid, &handle);
            if (art == NULL) {
                continue;
            }
            int count = art->frameCount * hd_directions(art);
            art_ptr_unlock(handle);
            if (frames > 0 && frames + count > kChunkFrames) {
                current++;
                frames = 0;
            }
            if (current == chunk) {
                out.push_back(fid);
            } else if (current > chunk) {
                return true;
            }
            frames += count;
        }
    }
    return !out.empty();
}

static int hd_run_sheet_export(int chunk)
{
    std::vector<int> fids;
    if (!hd_chunk_fids(chunk, fids)) {
        printf("no chunk %d\n", chunk);
        return 3;
    }
    std::string in = hd_dir + "\\in";
    CreateDirectoryA(hd_dir.c_str(), NULL);
    CreateDirectoryA(in.c_str(), NULL);
    std::vector<SheetFrame> layout;
    std::vector<int> canvas; // palette index, -1 = empty
    int sheet = -1;
    int sheetW = 0, sheetH = 0;
    int shelfX = 0, shelfY = 0, shelfH = 0;

    auto flush = [&]() {
        if (sheet < 0) {
            return;
        }
        // Colours spread over every empty pixel (no dark seams from the upscaler).
        std::vector<int> queue;
        for (int i = 0; i < sheetW * sheetH; i++) {
            if (canvas[i] >= 0) {
                queue.push_back(i);
            }
        }
        if (queue.empty()) {
            canvas[0] = 1;
            queue.push_back(0);
        }
        for (size_t q = 0; q < queue.size(); q++) {
            int i = queue[q];
            int x = i % sheetW, y = i / sheetW;
            const int nx[4] = { x - 1, x + 1, x, x };
            const int ny[4] = { y, y, y - 1, y + 1 };
            for (int k = 0; k < 4; k++) {
                if (nx[k] >= 0 && nx[k] < sheetW && ny[k] >= 0 && ny[k] < sheetH) {
                    int j = ny[k] * sheetW + nx[k];
                    if (canvas[j] < 0) {
                        canvas[j] = canvas[i];
                        queue.push_back(j);
                    }
                }
            }
        }
        std::vector<uint32_t> bgra(static_cast<size_t>(sheetW) * sheetH);
        for (int i = 0; i < sheetW * sheetH; i++) {
            int c = canvas[i];
            bgra[i] = 0xFF000000u | (std::min(255, cmap[c * 3] * 4) << 16) | (std::min(255, cmap[c * 3 + 1] * 4) << 8) | std::min(255, cmap[c * 3 + 2] * 4);
        }
        char name[64];
        snprintf(name, sizeof(name), "\\s%d.png", sheet);
        png_write(in + name, sheetW, sheetH, bgra);
    };
    auto newSheet = [&](int w, int h) {
        flush();
        sheet++;
        sheetW = std::max(kSheetSize, w);
        sheetH = std::max(kSheetSize, h);
        canvas.assign(static_cast<size_t>(sheetW) * sheetH, -1);
        shelfX = shelfY = shelfH = 0;
    };

    for (int fid : fids) {
        CacheEntry* handle = NULL;
        Art* art = art_ptr_lock(fid, &handle);
        if (art == NULL) {
            continue;
        }
        int dirs = hd_directions(art);
        for (int dir = 0; dir < dirs; dir++) {
            for (int frame = 0; frame < art->frameCount; frame++) {
                int w = art_frame_width(art, frame, dir);
                int h = art_frame_length(art, frame, dir);
                unsigned char* data = art_frame_data(art, frame, dir);
                if (data == NULL || w <= 0 || h <= 0) {
                    continue;
                }
                int cw = w + kSheetPad * 2;
                int ch = h + kSheetPad * 2;
                if (sheet < 0 || cw > sheetW) {
                    newSheet(cw, ch);
                }
                if (shelfX + cw > sheetW) {
                    shelfX = 0;
                    shelfY += shelfH;
                    shelfH = 0;
                }
                if (shelfY + ch > sheetH) {
                    newSheet(cw, ch);
                }
                int px = shelfX + kSheetPad;
                int py = shelfY + kSheetPad;
                for (int y = 0; y < h; y++) {
                    for (int x = 0; x < w; x++) {
                        int c = data[y * w + x];
                        if (c != 0) {
                            canvas[static_cast<size_t>(py + y) * sheetW + px + x] = c;
                        }
                    }
                }
                layout.push_back({ sheet, px, py, w, h, fid, dir, frame });
                shelfX += cw;
                shelfH = std::max(shelfH, ch);
            }
        }
        art_ptr_unlock(handle);
    }
    flush();
    FILE* stream = fopen((hd_dir + "\\layout.txt").c_str(), "wt");
    if (stream != NULL) {
        for (const SheetFrame& f : layout) {
            fprintf(stream, "%d %d %d %d %d %d %d %d\n", f.sheet, f.x, f.y, f.w, f.h, f.fid, f.dir, f.frame);
        }
        fclose(stream);
    }
    printf("chunk %d: %d art files, %d frames, %d sheets\n", chunk, static_cast<int>(fids.size()), static_cast<int>(layout.size()), sheet + 1);
    return 0;
}

static void hd_build_nearest(std::vector<uint8_t>& nearest)
{
    nearest.resize(32 * 32 * 32);
    for (int r = 0; r < 32; r++) {
        for (int g = 0; g < 32; g++) {
            for (int b = 0; b < 32; b++) {
                int best = 1, bestDistance = 1 << 30;
                for (int i = 1; i < 256; i++) {
                    if (hd_cycling(i)) {
                        continue;
                    }
                    int dr = cmap[i * 3] * 4 - (r * 8 + 4);
                    int dg = cmap[i * 3 + 1] * 4 - (g * 8 + 4);
                    int db = cmap[i * 3 + 2] * 4 - (b * 8 + 4);
                    int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
                    if (d < bestDistance) {
                        bestDistance = d;
                        best = i;
                    }
                }
                nearest[(r << 10) | (g << 5) | b] = static_cast<uint8_t>(best);
            }
        }
    }
}

// One frame at 2x from its place in a 4x picture (ai, stride aw, frame at ax, ay in 4x pixels).
static void hd_frame_from_4x(const unsigned char* data, int w, int h, const std::vector<uint32_t>& ai, int aw, int ax, int ay,
    const std::vector<uint8_t>& nearest, std::vector<uint8_t>& px)
{
    int W = w * 2, H = h * 2;
    px.assign(static_cast<size_t>(W) * H, 0);
    auto opaque = [&](int xx, int yy) {
        xx = std::clamp(xx, 0, w - 1);
        yy = std::clamp(yy, 0, h - 1);
        return data[yy * w + xx] != 0;
    };
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int ox = x / 2, oy = y / 2;
            int original = data[oy * w + ox];
            (void)opaque;
            bool solid = hd_smooth_solid(data, w, h, x, y);
            if (!solid) {
                continue;
            }
            if (hd_cycling(original)) {
                px[y * W + x] = static_cast<uint8_t>(original);
                continue;
            }
            int sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < 2; dy++) {
                for (int dx = 0; dx < 2; dx++) {
                    uint32_t p = ai[static_cast<size_t>(ay + y * 2 + dy) * aw + ax + x * 2 + dx];
                    sr += (p >> 16) & 255;
                    sg += (p >> 8) & 255;
                    sb += p & 255;
                }
            }
            uint8_t c = nearest[((sr / 4) >> 3 << 10) | ((sg / 4) >> 3 << 5) | ((sb / 4) >> 3)];
            px[y * W + x] = c != 0 ? c : 1;
            int fringe = hd_fringe_fix(data, w, h, x, y, px[y * W + x]);
            if (fringe > 0) {
                px[y * W + x] = static_cast<uint8_t>(fringe);
            }
        }
    }
}

// An HD FRM (2x frames), packed: "HDLZ", unpacked size, the packed FRM (coopnet's LZ).
static bool hd_write_packed_frm(int fid, Art* art, int dirs, const std::vector<std::vector<uint8_t>>& frames2x,
    const std::vector<int>& frameW, const std::vector<int>& frameH, const std::vector<int>& hotX, const std::vector<int>& hotY)
{
    std::vector<uint8_t> body;
    int dataOffsets[6] = { 0 };
    size_t index = 0;
    for (int dir = 0; dir < dirs; dir++) {
        dataOffsets[dir] = static_cast<int>(body.size());
        for (int frame = 0; frame < art->frameCount; frame++, index++) {
            put16(body, frameW[index] * 2);
            put16(body, frameH[index] * 2);
            put32(body, static_cast<uint32_t>(frames2x[index].size()));
            put16(body, hotX[index] * 2);
            put16(body, hotY[index] * 2);
            body.insert(body.end(), frames2x[index].begin(), frames2x[index].end());
        }
    }
    for (int dir = dirs; dir < 6; dir++) {
        dataOffsets[dir] = dataOffsets[dirs - 1];
    }
    std::vector<uint8_t> file;
    put32(file, 4);
    put16(file, art->framesPerSecond);
    put16(file, art->actionFrame);
    put16(file, art->frameCount);
    for (int d = 0; d < 6; d++) put16(file, art->xOffsets[d] * 2);
    for (int d = 0; d < 6; d++) put16(file, art->yOffsets[d] * 2);
    for (int d = 0; d < 6; d++) put32(file, dataOffsets[d]);
    put32(file, static_cast<uint32_t>(body.size()));
    file.insert(file.end(), body.begin(), body.end());

    std::vector<uint8_t> packed(file.size() + file.size() / 200 + 64);
    int packedSize = coopnet_lz_pack(file.data(), static_cast<int>(file.size()), packed.data(), static_cast<int>(packed.size()));
    std::string path = std::string("DATA_HD\\") + art_get_name(fid);
    hd_mkdirs(path);
    FILE* stream = fopen(path.c_str(), "wb");
    if (stream == NULL) {
        return false;
    }
    if (packedSize > 0) {
        fwrite("HDLZ", 1, 4, stream);
        uint32_t raw = static_cast<uint32_t>(file.size());
        fwrite(&raw, 4, 1, stream);
        fwrite(packed.data(), 1, packedSize, stream);
    } else {
        fwrite(file.data(), 1, file.size(), stream);
    }
    fclose(stream);
    return true;
}

static int hd_run_sheet_import(int chunk)
{
    std::vector<int> fids;
    if (!hd_chunk_fids(chunk, fids)) {
        return 3;
    }
    std::vector<SheetFrame> layout;
    FILE* stream = fopen((hd_dir + "\\layout.txt").c_str(), "rt");
    if (stream == NULL) {
        return 1;
    }
    SheetFrame f;
    while (fscanf(stream, "%d %d %d %d %d %d %d %d", &f.sheet, &f.x, &f.y, &f.w, &f.h, &f.fid, &f.dir, &f.frame) == 8) {
        layout.push_back(f);
    }
    fclose(stream);
    std::vector<uint8_t> nearest;
    hd_build_nearest(nearest);

    int loadedSheet = -1;
    bool sheetOk = false;
    std::vector<uint32_t> ai;
    int aw = 0, ah = 0;
    int written = 0, skipped = 0;
    size_t pos = 0;
    while (pos < layout.size()) {
        int fid = layout[pos].fid;
        size_t end = pos;
        while (end < layout.size() && layout[end].fid == fid) {
            end++;
        }
        CacheEntry* handle = NULL;
        Art* art = art_ptr_lock(fid, &handle);
        bool complete = art != NULL;
        std::vector<std::vector<uint8_t>> frames2x;
        std::vector<int> fw, fh, hx, hy;
        for (size_t i = pos; i < end && complete; i++) {
            const SheetFrame& s = layout[i];
            if (s.sheet != loadedSheet) {
                char name[64];
                snprintf(name, sizeof(name), "\\out4\\s%d.png", s.sheet);
                sheetOk = png_read(hd_dir + name, &aw, &ah, ai);
                loadedSheet = s.sheet;
            }
            unsigned char* data = art_frame_data(art, s.frame, s.dir);
            if (!sheetOk || data == NULL || (s.x + s.w) * 4 > aw || (s.y + s.h) * 4 > ah) {
                complete = false;
                break;
            }
            std::vector<uint8_t> px;
            hd_frame_from_4x(data, s.w, s.h, ai, aw, s.x * 4, s.y * 4, nearest, px);
            int x = 0, y = 0;
            art_frame_hot(art, s.frame, s.dir, &x, &y);
            frames2x.push_back(std::move(px));
            fw.push_back(s.w);
            fh.push_back(s.h);
            hx.push_back(x);
            hy.push_back(y);
        }
        if (complete && static_cast<int>(frames2x.size()) == art->frameCount * hd_directions(art)
            && hd_write_packed_frm(fid, art, hd_directions(art), frames2x, fw, fh, hx, hy)) {
            written++;
        } else {
            skipped++;
        }
        if (art != NULL) {
            art_ptr_unlock(handle);
        }
        pos = end;
    }
    printf("chunk %d imported: %d art files written, %d skipped\n", chunk, written, skipped);
    return 0;
}

static int get16be(const uint8_t* p)
{
    return (p[0] << 8) | p[1];
}

static uint32_t get32be(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

// One 2x frame made sharper: each pixel moves away from the average of its (non-transparent) neighbours.
static void hd_sharpen_frame(uint8_t* px, int w, int h, int amount, const std::vector<uint8_t>& nearest)
{
    std::vector<uint8_t> src(px, px + static_cast<size_t>(w) * h);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int c = src[static_cast<size_t>(y) * w + x];
            if (c == 0 || hd_cycling(c)) {
                continue;
            }
            int cr = cmap[c * 3] * 4, cg = cmap[c * 3 + 1] * 4, cb = cmap[c * 3 + 2] * 4;
            int sr = 0, sg = 0, sb = 0, n = 0;
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = x + dx, ny = y + dy;
                    int o = (nx >= 0 && ny >= 0 && nx < w && ny < h) ? src[static_cast<size_t>(ny) * w + nx] : 0;
                    if (o == 0) {
                        o = c; // (the outline against the ground is left as it is: no halo)
                    }
                    sr += cmap[o * 3] * 4;
                    sg += cmap[o * 3 + 1] * 4;
                    sb += cmap[o * 3 + 2] * 4;
                    n++;
                }
            }
            int r = std::clamp(cr + (cr - sr / n) * amount / 100, 0, 255);
            int g = std::clamp(cg + (cg - sg / n) * amount / 100, 0, 255);
            int b = std::clamp(cb + (cb - sb / n) * amount / 100, 0, 255);
            uint8_t q = nearest[((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)];
            px[static_cast<size_t>(y) * w + x] = q != 0 ? q : 1;
        }
    }
}

static int hd_run_sharpen()
{
    std::vector<uint8_t> nearest;
    hd_build_nearest(nearest);
    int done = 0, failed = 0;
    std::error_code error;
    for (const auto& entry : std::filesystem::recursive_directory_iterator("DATA_HD", error)) {
        if (!entry.is_regular_file(error)) {
            continue;
        }
        std::string path = entry.path().string();
        std::string lower = path;
        for (char& ch : lower) {
            ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
        }
        if (!hd_sharpen_only.empty() && lower.find(hd_sharpen_only) == std::string::npos) {
            continue;
        }
        FILE* stream = fopen(path.c_str(), "rb");
        if (stream == NULL) {
            continue;
        }
        fseek(stream, 0, SEEK_END);
        long size = ftell(stream);
        fseek(stream, 0, SEEK_SET);
        std::vector<uint8_t> raw(size > 0 ? size : 0);
        bool ok = size > 8 && fread(raw.data(), 1, size, stream) == static_cast<size_t>(size);
        fclose(stream);
        std::vector<uint8_t> file;
        if (ok && memcmp(raw.data(), "HDLZ", 4) == 0) {
            uint32_t unpacked;
            memcpy(&unpacked, raw.data() + 4, 4);
            file.resize(unpacked);
            ok = coopnet_lz_unpack(raw.data() + 8, static_cast<int>(raw.size() - 8), file.data(), static_cast<int>(file.size()));
        } else {
            file = raw;
        }
        const size_t kHeader = 62;
        if (!ok || file.size() < kHeader || get32be(file.data()) != 4) {
            failed++;
            continue;
        }
        size_t body = kHeader;
        size_t end = std::min(file.size(), body + get32be(file.data() + 58));
        size_t pos = body;
        while (pos + 12 <= end) {
            int w = get16be(file.data() + pos);
            int h = get16be(file.data() + pos + 2);
            uint32_t bytes = get32be(file.data() + pos + 4);
            pos += 12;
            if (bytes != static_cast<uint32_t>(w) * h || pos + bytes > end) {
                break;
            }
            hd_sharpen_frame(file.data() + pos, w, h, hd_sharpen, nearest);
            pos += bytes;
        }
        std::vector<uint8_t> packed(file.size() + file.size() / 200 + 64);
        int packedSize = coopnet_lz_pack(file.data(), static_cast<int>(file.size()), packed.data(), static_cast<int>(packed.size()));
        std::string out = hd_sharpen_out + "\\" + path.substr(strlen("DATA_HD\\"));
        hd_mkdirs(out);
        stream = fopen(out.c_str(), "wb");
        if (stream == NULL) {
            failed++;
            continue;
        }
        if (packedSize > 0) {
            fwrite("HDLZ", 1, 4, stream);
            uint32_t rawSize = static_cast<uint32_t>(file.size());
            fwrite(&rawSize, 4, 1, stream);
            fwrite(packed.data(), 1, packedSize, stream);
        } else {
            fwrite(file.data(), 1, file.size(), stream);
        }
        fclose(stream);
        done++;
    }
    printf("sharpened %d files (%d%%) into %s, %d failed\n", done, hd_sharpen, hd_sharpen_out.c_str(), failed);
    return 0;
}

// A 2x art file of DATA_HD (packed or not), unpacked.
static bool hd_load_file(const std::string& path, std::vector<uint8_t>& file)
{
    FILE* stream = fopen(path.c_str(), "rb");
    if (stream == NULL) {
        return false;
    }
    fseek(stream, 0, SEEK_END);
    long size = ftell(stream);
    fseek(stream, 0, SEEK_SET);
    std::vector<uint8_t> raw(size > 0 ? size : 0);
    bool ok = size > 8 && fread(raw.data(), 1, size, stream) == static_cast<size_t>(size);
    fclose(stream);
    if (!ok) {
        return false;
    }
    if (memcmp(raw.data(), "HDLZ", 4) == 0) {
        uint32_t unpacked;
        memcpy(&unpacked, raw.data() + 4, 4);
        file.resize(unpacked);
        return coopnet_lz_unpack(raw.data() + 8, static_cast<int>(raw.size() - 8), file.data(), static_cast<int>(file.size()));
    }
    file = raw;
    return true;
}

static bool hd_save_file(const std::string& out, const std::vector<uint8_t>& file)
{
    std::vector<uint8_t> packed(file.size() + file.size() / 200 + 64);
    int packedSize = coopnet_lz_pack(file.data(), static_cast<int>(file.size()), packed.data(), static_cast<int>(packed.size()));
    hd_mkdirs(out);
    FILE* stream = fopen(out.c_str(), "wb");
    if (stream == NULL) {
        return false;
    }
    if (packedSize > 0) {
        fwrite("HDLZ", 1, 4, stream);
        uint32_t rawSize = static_cast<uint32_t>(file.size());
        fwrite(&rawSize, 4, 1, stream);
        fwrite(packed.data(), 1, packedSize, stream);
    } else {
        fwrite(file.data(), 1, file.size(), stream);
    }
    fclose(stream);
    return true;
}

// One interface frame: blocks of 6x6 (1x) where the 2x art, averaged back to 1x, is far from the original in
// many pixels get the original's Scale2x instead (and their neighbours, so a word is replaced whole). The count
// of blocks replaced.
static int hd_fix_ui_frame(const unsigned char* orig, int w, int h, uint8_t* px2, int threshold)
{
    const int kBlock = 6;
    int bw = (w + kBlock - 1) / kBlock;
    int bh = (h + kBlock - 1) / kBlock;
    std::vector<uint8_t> bad(static_cast<size_t>(bw) * bh, 0);
    int W2 = w * 2;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            int wrong = 0;
            for (int y = by * kBlock; y < std::min(h, (by + 1) * kBlock); y++) {
                for (int x = bx * kBlock; x < std::min(w, (bx + 1) * kBlock); x++) {
                    int c = orig[y * w + x];
                    const uint8_t* q = &px2[static_cast<size_t>(y * 2) * W2 + x * 2];
                    int quad[4] = { q[0], q[1], q[W2], q[W2 + 1] };
                    int r = 0, g = 0, b = 0, n = 0;
                    for (int k = 0; k < 4; k++) {
                        if (quad[k] != 0) {
                            r += cmap[quad[k] * 3];
                            g += cmap[quad[k] * 3 + 1];
                            b += cmap[quad[k] * 3 + 2];
                            n++;
                        }
                    }
                    if (c == 0 || n == 0) {
                        wrong += (c == 0) != (n == 0) ? 1 : 0;
                        continue;
                    }
                    int d = abs(r / n - cmap[c * 3]) + abs(g / n - cmap[c * 3 + 1]) + abs(b / n - cmap[c * 3 + 2]);
                    wrong += d * 4 > threshold ? 1 : 0; // (cmap is 0..63: x4 for 0..255)
                }
            }
            bad[by * bw + bx] = wrong >= 5 ? 1 : 0;
        }
    }
    std::vector<uint8_t> grown = bad;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            if (!bad[by * bw + bx]) {
                continue;
            }
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = bx + dx, ny = by + dy;
                    if (nx >= 0 && ny >= 0 && nx < bw && ny < bh) {
                        grown[ny * bw + nx] = 1;
                    }
                }
            }
        }
    }
    int replaced = 0;
    auto at = [&](int x, int y) -> int {
        return orig[std::clamp(y, 0, h - 1) * w + std::clamp(x, 0, w - 1)];
    };
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            if (!grown[by * bw + bx]) {
                continue;
            }
            replaced++;
            for (int y = by * kBlock; y < std::min(h, (by + 1) * kBlock); y++) {
                for (int x = bx * kBlock; x < std::min(w, (bx + 1) * kBlock); x++) {
                    int p = at(x, y), a = at(x, y - 1), d = at(x, y + 1), c = at(x - 1, y), b = at(x + 1, y);
                    uint8_t* o0 = &px2[static_cast<size_t>(y * 2) * W2 + x * 2];
                    uint8_t* o1 = o0 + W2;
                    o0[0] = static_cast<uint8_t>(c == a && c != d && a != b ? a : p);
                    o0[1] = static_cast<uint8_t>(a == b && a != c && b != d ? b : p);
                    o1[0] = static_cast<uint8_t>(d == c && d != b && c != a ? c : p);
                    o1[1] = static_cast<uint8_t>(b == d && b != a && d != c ? d : p);
                }
            }
        }
    }
    return replaced;
}

static void hd_preview_png(const std::string& path, const uint8_t* px, int w, int h)
{
    std::vector<uint32_t> bgra(static_cast<size_t>(w) * h);
    for (int i = 0; i < w * h; i++) {
        int c = px[i];
        bgra[i] = c == 0 ? 0xFF000000u : 0xFF000000u | (std::min(255, cmap[c * 3] * 4) << 16) | (std::min(255, cmap[c * 3 + 1] * 4) << 8) | std::min(255, cmap[c * 3 + 2] * 4);
    }
    png_write(path, w, h, bgra);
}

static int hd_run_fix_ui()
{
    int files = 0, changed = 0, blocks = 0;
    std::string preview = hd_sharpen_out + "\\_preview";
    CreateDirectoryA(hd_sharpen_out.c_str(), NULL);
    CreateDirectoryA(preview.c_str(), NULL);
    for (int fid : hd_fids(OBJ_TYPE_INTERFACE)) {
        char* name = art_get_name(fid);
        if (name == NULL) {
            continue;
        }
        std::string path = std::string("DATA_HD\\") + name;
        std::vector<uint8_t> file;
        if (!hd_load_file(path, file) || file.size() < 62) {
            continue;
        }
        CacheEntry* handle = NULL;
        Art* art = art_ptr_lock(fid, &handle);
        if (art == NULL) {
            continue;
        }
        files++;
        int dirs = hd_directions(art);
        size_t pos = 62;
        size_t end = std::min(file.size(), pos + get32be(file.data() + 58));
        int fileBlocks = 0;
        bool shape = true;
        for (int dir = 0; dir < dirs && shape; dir++) {
            for (int frame = 0; frame < art->frameCount && shape; frame++) {
                int w = art_frame_width(art, frame, dir);
                int h = art_frame_length(art, frame, dir);
                unsigned char* data = art_frame_data(art, frame, dir);
                if (pos + 12 > end || get16be(file.data() + pos) != w * 2 || get16be(file.data() + pos + 2) != h * 2) {
                    shape = false;
                    break;
                }
                pos += 12;
                std::vector<uint8_t> before(file.begin() + pos, file.begin() + pos + static_cast<size_t>(w) * h * 4);
                int n = hd_fix_ui_frame(data, w, h, file.data() + pos, hd_fix_ui);
                if (n > 0 && frame == 0 && dir == 0) {
                    std::string base = preview + "\\" + std::to_string(fid & 0xFFF);
                    hd_preview_png(base + "_a_before.png", before.data(), w * 2, h * 2);
                    hd_preview_png(base + "_b_after.png", file.data() + pos, w * 2, h * 2);
                }
                fileBlocks += n;
                pos += static_cast<size_t>(w) * h * 4;
            }
        }
        art_ptr_unlock(handle);
        if (shape && fileBlocks > 0) {
            hd_save_file(hd_sharpen_out + "\\" + name, file);
            changed++;
            blocks += fileBlocks;
            debug_printf("\nCoop-hd: fix-ui %s: %d blocks\n", name, fileBlocks);
        }
    }
    printf("fix-ui: %d files looked at, %d changed (%d blocks)\n", files, changed, blocks);
    debug_printf("\nCoop-hd: fix-ui: %d files looked at, %d changed (%d blocks)\n", files, changed, blocks);
    return 0;
}

static int hd_run_pack()
{
    long long before = 0, after = 0;
    int packedFiles = 0;
    std::error_code error;
    for (const auto& entry : std::filesystem::recursive_directory_iterator("DATA_HD", error)) {
        if (!entry.is_regular_file(error)) {
            continue;
        }
        std::string path = entry.path().string();
        FILE* stream = fopen(path.c_str(), "rb");
        if (stream == NULL) {
            continue;
        }
        std::vector<uint8_t> file;
        fseek(stream, 0, SEEK_END);
        long size = ftell(stream);
        fseek(stream, 0, SEEK_SET);
        file.resize(size > 0 ? size : 0);
        bool ok = size > 8 && fread(file.data(), 1, size, stream) == static_cast<size_t>(size);
        fclose(stream);
        before += size;
        if (!ok || memcmp(file.data(), "HDLZ", 4) == 0) {
            after += size;
            continue;
        }
        std::vector<uint8_t> packed(file.size() + file.size() / 200 + 64);
        int packedSize = coopnet_lz_pack(file.data(), static_cast<int>(file.size()), packed.data(), static_cast<int>(packed.size()));
        if (packedSize <= 0 || packedSize + 8 >= size) {
            after += size;
            continue;
        }
        stream = fopen(path.c_str(), "wb");
        if (stream == NULL) {
            after += size;
            continue;
        }
        fwrite("HDLZ", 1, 4, stream);
        uint32_t raw = static_cast<uint32_t>(file.size());
        fwrite(&raw, 4, 1, stream);
        fwrite(packed.data(), 1, packedSize, stream);
        fclose(stream);
        after += packedSize + 8;
        packedFiles++;
    }
    printf("packed %d files: %lld MB -> %lld MB\n", packedFiles, before >> 20, after >> 20);
    return 0;
}

#endif // _WIN32 (the art pack is made on Windows only)

int gfx_hdtool_run()
{
#ifdef _WIN32
    if (!wic_init() || hd_dir.empty()) {
        debug_printf("\nCoop-hd: no PNG support or no --hd-dir\n");
        return 1;
    }
    if (hd_pack) {
        return hd_run_pack();
    }
    if (hd_sharpen > 0) {
        return hd_run_sharpen();
    }
    if (hd_fix_ui > 0) {
        return hd_run_fix_ui();
    }
    if (hd_sheet_export) {
        return hd_run_sheet_export(hd_chunk);
    }
    if (hd_sheet_import) {
        return hd_run_sheet_import(hd_chunk);
    }
    return hd_export ? hd_run_export() : hd_run_import();
#else
    return 1;
#endif
}

} // namespace fallout
