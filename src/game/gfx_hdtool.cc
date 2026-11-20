// Coop (graphics): making the 2x art pack (DATA_HD). Two command-line steps around an AI upscaler:
//   fallout-ce.exe --hd-export=<types> --hd-dir=<dir>    every frame of those art types as PNG (1x)
//   (realesrgan-ncnn-vulkan -i <dir>\in -o <dir>\out4 -n realesrgan-x4plus -s 4)
//   fallout-ce.exe --hd-import --hd-dir=<dir>            the 4x results -> 2x frames in the game's palette ->
//                                                         DATA_HD\art\...\NAME.FRM
// Types: tiles walls scenery items misc inven intrface heads skilldex backgrnd (comma separated).
#include "game/gfx_hdtool.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#endif

#include "game/art.h"
#include "game/object_types.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "platform_compat.h"

namespace fallout {

static std::string hd_types;
static std::string hd_dir;
static bool hd_export = false;
static bool hd_import = false;

void gfx_hdtool_parse(int argc, char** argv)
{
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "--hd-export=", 12) == 0) {
            hd_export = true;
            hd_types = argv[i] + 12;
        } else if (strcmp(argv[i], "--hd-import") == 0) {
            hd_import = true;
        } else if (strncmp(argv[i], "--hd-dir=", 9) == 0) {
            hd_dir = argv[i] + 9;
        }
    }
}

bool gfx_hdtool_active()
{
    return hd_export || hd_import;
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
    { "items", OBJ_TYPE_ITEM }, { "scenery", OBJ_TYPE_SCENERY }, { "walls", OBJ_TYPE_WALL }, { "tiles", OBJ_TYPE_TILE },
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

static std::string hd_frame_name(int objectType, int index, int dir, int frame)
{
    char name[64];
    snprintf(name, sizeof(name), "%d_%d_%d_%d.png", objectType, index, dir, frame);
    return name;
}

#ifdef _WIN32
static int hd_run_export()
{
    std::string in = hd_dir + "\\in";
    CreateDirectoryA(hd_dir.c_str(), NULL);
    CreateDirectoryA(in.c_str(), NULL);
    int frames = 0;
    for (const HdType& type : kHdTypes) {
        if (("," + hd_types + ",").find(std::string(",") + type.name + ",") == std::string::npos) {
            continue;
        }
        int total = art_total(type.objectType);
        for (int index = 0; index < total; index++) {
            int fid = art_id(type.objectType, index, 0, 0, 0);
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
                    if (png_write(in + "\\" + hd_frame_name(type.objectType, index, dir, frame), w, h, bgra)) {
                        frames++;
                    }
                }
            }
            art_ptr_unlock(handle);
        }
        debug_printf("\nCoop-hd: exported %s (%d art files)\n", type.name, total);
    }
    debug_printf("\nCoop-hd: export done, %d frames in %s\n", frames, in.c_str());
    printf("exported %d frames\n", frames);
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
        int total = art_total(type.objectType);
        for (int index = 0; index < total; index++) {
            int fid = art_id(type.objectType, index, 0, 0, 0);
            // Only art that was exported (and upscaled).
            std::string probe = out4 + "\\" + hd_frame_name(type.objectType, index, 0, 0);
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
                    if (!png_read(out4 + "\\" + hd_frame_name(type.objectType, index, dir, frame), &aw, &ah, ai) || aw < w * 4 || ah < h * 4) {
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
                            bool e = original != 0;
                            bool b = opaque(ox, oy - 1), d = opaque(ox - 1, oy), f = opaque(ox + 1, oy), hh = opaque(ox, oy + 1);
                            bool solid = e;
                            if (b != hh && d != f) {
                                int sx = x & 1, sy = y & 1;
                                if (sx == 0 && sy == 0) solid = d == b ? d : e;
                                if (sx == 1 && sy == 0) solid = b == f ? f : e;
                                if (sx == 0 && sy == 1) solid = d == hh ? d : e;
                                if (sx == 1 && sy == 1) solid = hh == f ? f : e;
                            }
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
                std::string path = "DATA_HD\\" + name;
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
#endif

int gfx_hdtool_run()
{
#ifdef _WIN32
    if (!wic_init() || hd_dir.empty()) {
        debug_printf("\nCoop-hd: no PNG support or no --hd-dir\n");
        return 1;
    }
    return hd_export ? hd_run_export() : hd_run_import();
#else
    return 1;
#endif
}

} // namespace fallout
