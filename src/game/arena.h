#ifndef FALLOUT_GAME_ARENA_H_
#define FALLOUT_GAME_ARENA_H_

#include "game/object_types.h"

namespace fallout {

// Coop: the TEST ARENA (EXTRAS > ARENA): the player against a bot in the open desert, to try the combat modes
//   ARENA_TURBO  ordinary turn-based combat at the combat speed slider's far right (TURBO);
//   ARENA_CTB    continuous turn-based: nobody waits for a turn -- everyone's action points fill up over time
//                (a full bar in 4 s, so Agility and AP still decide how often one acts) and are spent whenever
//                there are enough. Single player only for now.
// A beaten bot is followed by a new one; the player is healed between fights.
enum {
    ARENA_NONE = 0,
    ARENA_TURBO = 1,
    ARENA_CTB = 2,
};

int arena_mode();
void arena_begin(int mode, bool pvp = false, bool koth = false);
void arena_end();
// The arena's map, loaded by the new game.
extern char arena_map_name[];
// The map is loaded: the player's kit, then the first bot.
void arena_map_ready();
// Every frame of the game loop: the next bot once a fight is over.
void arena_tick();
// The combat speed in force (0..100): the slider's, or TURBO in the turbo arena.
int combat_speed_setting();
// Continuous turn-based combat is on (the CTB arena, single player).
bool arena_ctb_active();
// TEAM FIGHT (EXTRAS > ARENA > TEAM FIGHT): the host plays the arena with friends, two teams, rounds.
bool arena_pvp();
// A player's team in the team fight: 0 (A, the host's), 1 (B); -1 for anybody else or outside it.
int arena_pvp_team(Object* critter);
// The round's fight is over: one team has nobody standing (combat_should_end asks this in the team fight).
bool arena_pvp_combat_over();
// A round is on (or about to start): fights may start only then.
bool arena_pvp_round_open();
// KING OF THE HILL (the team fight played for a hill): on.
bool arena_koth();
// Every combat round (combat_sequence): the hill's point, the beaten getting up.
void arena_pvp_combat_round();
// Autotests: puts `who` on the hill.
bool arena_koth_test_to_hill(Object* who);
// The team fight: a player picked a team (0 A, 1 B) on the panel coopnet_team_offer showed.
void arena_pvp_choose_team(Object* who, int team);

} // namespace fallout

#endif /* FALLOUT_GAME_ARENA_H_ */
