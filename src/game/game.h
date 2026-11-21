#ifndef FALLOUT_GAME_GAME_H_
#define FALLOUT_GAME_GAME_H_

#include "game/game_vars.h"
#include "game/message.h"
#include "game/object_types.h"
#include "plib/db/db.h"

namespace fallout {

typedef enum GameState {
    GAME_STATE_0,
    GAME_STATE_1,
    GAME_STATE_2,
    GAME_STATE_3,
    GAME_STATE_4,
    GAME_STATE_5,
} GameState;

extern int* game_global_vars;
extern int num_game_global_vars;
extern const char* msg_path;
extern int game_user_wants_to_quit;

extern MessageList misc_message_file;
extern DB_DATABASE* master_db_handle;
extern DB_DATABASE* critter_db_handle;

// Coop: started with -fixt -- the game reads DATA_FIXT (the original's data with Fallout Fixt on top)
// instead of the configured patches folder. Never written to fallout.cfg.
extern bool game_fixt_version;
// Autotest only: the Fixt extras' options work on the Original data too (the test rigs have no DATA_FIXT).
extern bool game_test_extras;
bool game_tough_npc(Object* critter);
bool game_tough_party(Object* critter);

// Coop: the game runs the 1997 Fallout demo (mod menu: PLAY THE DEMO) instead of the full game.
extern bool game_demo_version;

// Coop: this game used cheats (cheats.cc) -- saved and loaded in SAVECHEAT (the CHEAT SAVES list) instead of
// SAVEGAME. Set by the first cheat, by loading from that list, cleared by a new game.
extern bool game_cheated;

// Coop: an Improvement (Fallout Et Tu style change, settings > IMPROVEMENTS) is on -- fallout.cfg
// [improvements] <key>=1, or not set at all (then `fallback`: on unless said otherwise).
bool game_improvement(const char* key, bool fallback = true);

// Coop: reloads all the game's text in the language fallout.cfg now names (no restart).
void game_apply_language();
bool game_language_art_folder(char* path, size_t size);
// The folders read before the game's own data (language pictures, the hero's look, Fixt's look/sounds/smoking),
// from the settings and the hero look now; flush: the art already loaded is dropped (a look changed in play).
void game_apply_overlays(bool flush);
// An art file (its name as art_get_name gives it) that the hero's chosen look replaces (UPSCALED has no 2x of it).
bool game_hero_look_file(const char* artName);
bool game_language_art_installed();

int game_init(const char* windowTitle, bool isMapper, int font, int flags, int argc, char** argv);
void game_reset();
void game_exit();
int game_handle_input(int eventCode, bool isInCombatMode);
void game_ui_disable(int a1);
void game_ui_enable();
bool game_ui_is_disabled();
int game_get_global_var(int var);
int game_set_global_var(int var, int value);
int game_load_info();
int game_load_info_vars(const char* path, const char* section, int* variablesListLengthPtr, int** variablesListPtr);
int game_state();
int game_state_request(int a1);
void game_state_update();
int game_quit_with_confirm();

} // namespace fallout

#endif /* FALLOUT_GAME_GAME_H_ */
