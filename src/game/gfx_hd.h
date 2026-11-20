#ifndef FALLOUT_GAME_GFX_HD_H_
#define FALLOUT_GAME_GFX_HD_H_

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
// A new mode or a new map: start the shadow afresh.
void gfx_hd_reset();

} // namespace fallout

#endif /* FALLOUT_GAME_GFX_HD_H_ */
