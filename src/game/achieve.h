#ifndef FALLOUT_GAME_ACHIEVE_H_
#define FALLOUT_GAME_ACHIEVE_H_

namespace fallout {

// Coop: achievements of the mod (an in-game list and popups; not Steam's). Unlocked ones are kept for the
// whole install in ACHIEVEMENTS.TXT next to the game. Most are noticed from the game's state every few
// seconds (achieve_tick, a background process); a few are unlocked straight away where they happen.
void achieve_init();
void achieve_tick();
// Unlocks one by its id ("editor_map", "npc_made", "ending"...); a popup shows the first time.
void achieve_unlock(const char* id);
// The story reached its end (the game's end signal): THE END? and the "finish the game ..." ones; on the host
// every friend's game gets the same.
void achieve_game_completed();
// A skill used with success by the player (First Aid, Doctor, Lockpick, Science, Repair, Steal): counted for
// the skill achievements (the counts are kept in ACHIEVEMENTS.TXT too).
void achieve_skill_used(int skill);
// The same for whoever used it: the player (counted here) or, on the host, a co-op friend's character (that
// friend's game is told). Anyone else is ignored.
struct Object;
void achieve_skill_success(Object* critter, int skill);
// The list (main menu: MOD MENU > ACHIEVEMENTS).
void achieve_show_list();

} // namespace fallout

#endif /* FALLOUT_GAME_ACHIEVE_H_ */
