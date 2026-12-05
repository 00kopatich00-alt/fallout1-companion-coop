#ifndef FALLOUT_GAME_GFX_H_
#define FALLOUT_GAME_GFX_H_

namespace fallout {

// Coop: the graphics TYPE (fallout.cfg [graphics] mode; Shift+F8 in the game, the settings screen):
//   ORIGINAL  the game as it was: lighting through the 256-colour palette (dark areas in steps)
//   COLOURS   the world is drawn at full brightness and lit afterwards in full colour: smooth light, coloured
//             light from fires, lamps and glowing things, a cool moonlit tint at night
//   UPSCALED  COLOURS plus the 2x art pack (when installed)
// The interface, dialogs and menus are never relit -- only the part of the screen showing the world.
// Two separate switches, kept as one number (fallout.cfg [graphics] mode): bit 1 = the 2x sprites (Shift+F8),
// bit 0 = the full-colour lighting (Ctrl+F8). 0 ORIGINAL, 1 ORIGINAL + LIGHTING, 2 UPSCALED, 3 UPSCALED + LIGHTING.
enum {
    GFX_ORIGINAL = 0,
    GFX_COLOURS = 1, // the lighting bit
    GFX_UPSCALED = 2, // the sprites bit
    GFX_MODE_COUNT = 4,
};

bool gfx_upscaled();
bool gfx_lighting();
// Shift+F8 / Ctrl+F8: one switch flipped; returns the name of the result for the message line.
const char* gfx_toggle_upscaled();
const char* gfx_toggle_lighting();
const char* gfx_mode_name(int mode);

void gfx_init();
int gfx_mode();
void gfx_set_mode(int mode);
// Shift+F8: the next type; returns its name for the message line.
const char* gfx_cycle_mode();
// The world's drawing asks this for the light of a tile/object: in COLOURS the picture is drawn unlit (the light
// comes later, in full colour).
int gfx_world_light(int light);
// Tests: the last picture as it went to the screen (lit), as a 24-bit BMP. False when there is none yet.
bool gfx_save_last_frame(const char* path);
// Tests: logs the light sources of this elevation (pid, tile, colour); returns how many are coloured. With
// lookAt, the view is centred on the first coloured one.
int gfx_debug_lights(bool lookAt);
// Tests: the view centred on the first light source of a kind (lamp, fire, screen, glow, sign, slime); how many.
int gfx_center_on_source(const char* kind);
// A map is loaded and the game running (false while it shuts down, starts again or loads a map): the light is
// only made then (its art, objects and tiles are not there otherwise).
void gfx_set_world_ready(bool ready);

} // namespace fallout

#endif /* FALLOUT_GAME_GFX_H_ */
