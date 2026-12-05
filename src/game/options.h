#ifndef FALLOUT_GAME_OPTIONS_H_
#define FALLOUT_GAME_OPTIONS_H_

#include "plib/db/db.h"

namespace fallout {

int do_options();
int PauseWindow(bool is_world_map);
int init_options_menu();
int save_options(DB_FILE* stream);
// Coop: the difficulties from the start screen (GAME MODES).
int options_get_game_difficulty();
int options_get_combat_difficulty();
void options_set_difficulties(int gameDifficulty, int combatDifficulty);
int load_options(DB_FILE* stream);
void IncGamma();
void DecGamma();
// Coop: the game's preferences screen (volume, brightness, difficulty...) on its own -- from the main menu.
int options_preferences();

} // namespace fallout

#endif /* FALLOUT_GAME_OPTIONS_H_ */
