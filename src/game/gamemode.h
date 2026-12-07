#ifndef FALLOUT_GAME_GAMEMODE_H_
#define FALLOUT_GAME_GAMEMODE_H_

#include <stdio.h>

namespace fallout {

// Coop: game modes (Fallout Fixt), picked on the GAME MODES screen after New Game, before the character is made,
// and kept with the playthrough (its saves' MOD.DAT):
//   HARDCORE  enemies never flee and fight at full aggression (Fixt's "Fearless" AI), everyone but the players
//             and their party has twice the hit points;
//   SURVIVAL  hunger and thirst (survival.cc);
//   WATER     the days Vault 13's water lasts (Fixt's default 150; 0 = no deadline).
bool game_mode_hardcore();
// Autotest: show the start screen even in a test.
extern bool game_mode_test_start_screen;
bool game_mode_survival();
// CONTINUOUS TURNS: in combat AP refill over time instead of taking turns (combat.cc ctb_*).
bool game_mode_ctb();
void game_mode_set_pending_ctb(bool ctb);
int game_mode_water_days();
// The player picks the deadline right after the start (the mode is on and has not been answered yet).
bool game_mode_water_pick_pending();
void game_mode_set_water_now(int days);

//   MY MAPS   your own content in this playthrough: your places on the world map, your edited copies of game
//             maps (DATA\EDITOR\<MAP>.MAP), your characters' lines on game maps. Off: the game as it ships
//             (the mod's own places stay). Saves from before it count as off.
bool game_mode_my_maps();
void game_mode_set_my_maps(bool on);
// Your content counts now: MY MAPS is on, or the map editor is open.
bool game_user_content();

// The screen's choice, waiting for the new game (improve_reset() clears the modes before it starts).
void game_mode_set_pending(bool hardcore, bool survival, int waterDays, bool myMaps);
void game_mode_apply_pending();
// The new game's map is loaded: the water deadline goes into the game.
void game_mode_new_game_started();
// Autotest / direct set.
void game_mode_set(const char* name, int value);

void game_mode_reset();
// The hero's look (Fixt; Fallout Et Tu's packs): per gender, kept in the save; a new game starts with the last
// one picked. Setting it shows it at once (the art is read again).
int game_mode_hero_look_count(int gender);
int game_mode_hero_look(int gender);
void game_mode_set_hero_look(int gender, int look);
const char* game_mode_hero_look_name(int gender, int look);
// A body (critter art index) in a look: Fixt only; look -1 = this game's own player's.
int game_mode_hero_art(int index, int gender, int look = -1);
// Autotest: looks outside Fixt too (the co-op test folders have the Original only).
extern bool game_mode_looks_anywhere;
// The player's body drawn again in its look (after a change, a load).
void game_mode_hero_refresh();
// Kept from the new game to the end (saved with the game): Hard game and combat difficulty, co-op permadeath. A
// setting lowered even once -- or a save from before this was kept -- loses it for this playthrough for good.
enum {
    GAME_MODE_KEPT_HARD = 1,
    GAME_MODE_KEPT_PERMADEATH = 2,
};
void game_mode_track_start();
void game_mode_track_check();
int game_mode_kept();
void game_mode_save(FILE* file);
bool game_mode_load_word(const char* word, FILE* file);

} // namespace fallout

#endif /* FALLOUT_GAME_GAMEMODE_H_ */
