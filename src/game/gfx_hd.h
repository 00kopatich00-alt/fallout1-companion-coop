#ifndef FALLOUT_GAME_GFX_HD_H_
#define FALLOUT_GAME_GFX_HD_H_

#include <stddef.h>
#include <stdint.h>

#include "plib/gnw/rect.h"

namespace fallout {

// Coop (graphics, UPSCALED): the world drawn a second time at twice the size, into its own 256-colour picture
// (the "shadow"), with the 2x art of DATA_HD wherever there is some (the original art doubled elsewhere). Every
// drawing of the world into the game's own picture is repeated here at the same moment, so the two always show
// the same thing; the screen then takes the world from the shadow (gfx.cc).

enum {
    GFX_HD_PLAIN = 0,       // copied as it is (interface pictures on the map: the cursor)
    GFX_HD_DARK = 1,        // with the light (animated colours untouched)
    GFX_HD_TRANSLUCENT = 2, // glass, steam, energy... (blend tables)
    GFX_HD_FLOOR = 3,       // a floor tile lit per pixel (the light map)
};

bool gfx_hd_active();
// The game's picture of the world was cleared there (1x rectangle).
void gfx_hd_fill(const Rect* rect);
// One picture: the frame (fid, frame, rotation; original pixels and size), where its top-left corner goes (1x),
// the part drawn (1x), how; egg = the see-through hole around the player (whole egg rectangle and its mask).
void gfx_hd_blit(int fid, int frame, int rotation, const unsigned char* original, int frameWidth, int frameHeight, int originX, int originY,
    const Rect* clip, int mode, int light, const unsigned char* blendTable, const unsigned char* grayTable, const int* lightMap,
    const Rect* eggRect, const unsigned char* eggMask, int eggWidth);
// Things drawn straight into the game's picture (outlines, floating text, names): what changed between these two
// calls is copied over, doubled.
void gfx_hd_overlay_begin(const Rect* rect, const unsigned char* buf, int pitch);
void gfx_hd_overlay_end();
// The shadow (2x the world window), or NULL.
const uint8_t* gfx_hd_shadow(int* width, int* height);
// Talking heads (gdialog.cc): the head picture just drawn over its background into a conversation window --
// window, the area's place in the window, its 1x pixels as drawn (width x height, pitch), the background's FID,
// the head's FID, frame and where it went in the area. The screen shows the area at 2x wherever its pixels are
// still the ones drawn (the glare and frame drawn over it stay as they are).
void gfx_hd_head(int win, int areaX, int areaY, const unsigned char* area, int areaWidth, int areaHeight, int areaPitch, int backgroundFid,
    int headFid, int frame, int headX, int headY);
void gfx_hd_head_clear();
// For the screen: the head area (window, its screen rectangle, 1x and 2x pixels), false when there is none.
bool gfx_hd_head_area(Rect* screen, const uint8_t** pixels1x, const uint8_t** pixels2x);
// The interface at 2x: an art file entered / left the art cache (art.cc); hooks into the copy routines and
// windows (once); the screen's 2x picture (big, width*2 x height*2) gets the interface's 2x art wherever a window
// still shows the art pixels copied there (pixels: the 1x screen, palette: its colours).
void gfx_hd_art_loaded(int fid, const unsigned char* data, int size);
void gfx_hd_art_freed(const void* data);
// An art file the game draws into itself (the action menu, the to-hit text...): never shown with its 2x art.
void gfx_hd_art_canvas(const void* frameData);
void gfx_hd_ui_init();
// For the log: interface copies from art / frame found / 2x found / window found, pixels shown at 2x, layers, art files.
void gfx_hd_ui_stats(int* out);
// For the log: milliseconds and files spent loading 2x art since the last call, and the bytes of 2x art in memory.
void gfx_hd_load_stats(unsigned int* ms, int* count, size_t* bytes);
// For the log: milliseconds and pictures spent drawing the world at 2x since the last call.
void gfx_hd_blit_stats(unsigned int* ms, int* count);
// The world's 2x art is read from disk in the background: start reading this fid's now (a map just loaded);
// once per game loop: true when some arrived since the last call (the world is then drawn again with it).
void gfx_hd_prefetch(int fid);
bool gfx_hd_tick();
// Interface 2x art arrived for pictures drawn before it (the screen is made again to show them at 2x).
bool gfx_hd_ui_has_ready();
void gfx_hd_ui_compose(const void* pixels, int pitch, int width, int height, uint32_t* big, const uint32_t* palette);
// The mouse pointer at 2x on the screen's 2x picture, when its picture is interface art.
void gfx_hd_mouse_compose(int width, int height, uint32_t* big, const uint32_t* palette);
// Lighting: which 2x pixels of the shadow show the floor (1) -- the sun's shadows fall only there. The floor is
// being drawn while gfx_hd_floor_pass is set (tile.cc square_render_floor).
extern bool gfx_hd_floor_pass;
const uint8_t* gfx_hd_floor();
// A new mode or a new map: start the shadow afresh.
void gfx_hd_reset();
// The hero's look changed (or a save with another was loaded): the characters' 2x art is looked at again.
void gfx_hd_forget_critters();
void gfx_hd_forget_language();

} // namespace fallout

#endif /* FALLOUT_GAME_GFX_HD_H_ */
