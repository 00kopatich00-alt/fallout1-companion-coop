#ifndef FALLOUT_GAME_GFX_HDTOOL_H_
#define FALLOUT_GAME_GFX_HDTOOL_H_

namespace fallout {

// Coop (graphics): the 2x art pack's maker (--hd-export / --hd-import, see gfx_hdtool.cc).
void gfx_hdtool_parse(int argc, char** argv);
bool gfx_hdtool_active();
// Runs the step asked for (the game is initialised, at the main menu); returns the process exit code.
int gfx_hdtool_run();

} // namespace fallout

#endif /* FALLOUT_GAME_GFX_HDTOOL_H_ */
