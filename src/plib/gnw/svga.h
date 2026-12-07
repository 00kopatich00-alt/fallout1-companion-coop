#ifndef FALLOUT_PLIB_GNW_SVGA_H_
#define FALLOUT_PLIB_GNW_SVGA_H_

#include <SDL.h>

#include "fps_limiter.h"
#include "plib/gnw/rect.h"
#include "plib/gnw/svga_types.h"

#include <stdint.h>

namespace fallout {

extern Rect scr_size;
extern ScreenBlitFunc* scr_blit;

extern SDL_Window* gSdlWindow;
extern SDL_Surface* gSdlSurface;
extern SDL_Renderer* gSdlRenderer;
extern SDL_Texture* gSdlTexture;
extern SDL_Surface* gSdlTextureSurface;
extern FpsLimiter sharedFpsLimiter;

void GNW95_SetPaletteEntries(unsigned char* a1, int a2, int a3);
void GNW95_SetPalette(unsigned char* palette);
void GNW95_ShowRect(unsigned char* src, unsigned int src_pitch, unsigned int a3, unsigned int src_x, unsigned int src_y, unsigned int src_width, unsigned int src_height, unsigned int dest_x, unsigned int dest_y);

bool svga_init(VideoOptions* video_options);
void svga_exit();
void svga_allow_any_renderer();

// Coop: while on, svga_exit leaves the window open and the next svga_init reuses it (resized) -- the game
// rebuilding itself for another version or resolution without closing.
void svga_keep_window(bool keep);
int screenGetWidth();
int screenGetHeight();
void handleWindowSizeChanged();
void renderPresent();
void svga_toggle_smooth_scaling();
int svga_scaling_mode();
void svga_toggle_fps_overlay();
// Coop (graphics types, game/gfx.cc): changes the finished picture (32-bit) before it goes to the screen. Returns
// the pixels to show (the same, or its own copy with *outPitch set).
// It may hand back a bigger picture (*outWidth x *outHeight, e.g. the 2x world): it is shown in the same place.
typedef const void* SvgaPresentFilter(const void* pixels, int pitch, int width, int height, int* outPitch, int* outWidth, int* outHeight);
// The colours on screen right now (0x00RRGGBB), palette fades and colour cycling included.
void svga_current_palette(uint32_t* rgb);
// Goes up whenever the picture on screen changes (a part redrawn, the palette): nothing to redo while it stays.
unsigned int svga_frame_serial();
// The screen's picture was changed straight on the surface (a movie frame): the graphics filter makes it again.
void svga_mark_changed();
void svga_set_present_filter(SvgaPresentFilter* filter);

// Coop: smooth enlarging (bicubic, Catmull-Rom) of an 8-bit picture with its colours, into 0x00RRGGBB pixels.
void svga_bicubic_8to32(const unsigned char* src, int srcPitch, int srcWidth, int srcHeight, const SDL_Color* colors,
    uint32_t* dst, int dstPitchPixels, int dstWidth, int dstHeight);
// Coop: a cutscene frame shown over the screen at the monitor's own resolution (game rect in screen pixels).
// Each new frame comes here; clear when the movie ends.
void svga_set_movie_overlay(const unsigned char* pixels, int pitch, int width, int height, const SDL_Color* colors, const SDL_Rect& rect);
void svga_clear_movie_overlay();
// Autotest: the cutscene frame as the monitor gets it (false: no cutscene on screen).
bool svga_save_movie_overlay(const char* path);
bool svga_fps_overlay_enabled();

// Frames shown since the last call, as a rate over `elapsedMs` (for the debug log).
int svga_frames_presented_and_reset(unsigned int elapsedMs);

} // namespace fallout

#endif /* FALLOUT_PLIB_GNW_SVGA_H_ */
