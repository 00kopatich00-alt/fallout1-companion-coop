#ifndef FALLOUT_GAME_CHEATS_H_
#define FALLOUT_GAME_CHEATS_H_

namespace fallout {

// Cheats (~ in a game). The first use asks first and makes the game a cheat game for good: it saves to
// its own list (SAVECHEAT, see game_cheated) apart from the regular saves.
void cheats_open();

// God mode: the player takes no damage.
bool cheats_god_mode();

// A new game, or one loaded from the regular list: no god mode left switched on.
void cheats_reset();

} // namespace fallout

#endif /* FALLOUT_GAME_CHEATS_H_ */
