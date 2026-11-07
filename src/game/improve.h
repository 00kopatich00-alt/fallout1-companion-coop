#ifndef FALLOUT_GAME_IMPROVE_H_
#define FALLOUT_GAME_IMPROVE_H_

namespace fallout {

// Fallout Et Tu style improvements (settings > IMPROVEMENTS, game_improvement): merchants restocking,
// companions levelling up with the player, playing on after the ending. Their state lives in MOD.DAT beside
// each save.

// A new game: nothing remembered.
void improve_reset();
void improve_save(const char* path);
void improve_load(const char* path);

// A map was entered (merchants restock; companions get their levels).
void improve_map_entered();

// Every frame of the game: Shift held outlines every item lying on the map (Improvements: highlight).
void improve_item_highlight();

// The player went up a level (companions may too).
void improve_level_up();

// The scripts' "end the game" signal: true when the game goes on instead (the story is over, the wasteland
// stays open; the Vault itself stays shut).
bool improve_end_game_signal();

// After the ending: the map that may not be entered (the inside of Vault 13).
bool improve_blocks_map(int map);

// After the ending: the Vault 13 cave's script must not see "Master dead, Vats destroyed" again, or it
// plays the exile once more.
bool improve_hides_global(int var);

} // namespace fallout

#endif /* FALLOUT_GAME_IMPROVE_H_ */
