#ifndef FALLOUT_GAME_SURVIVAL_H_
#define FALLOUT_GAME_SURVIVAL_H_

#include <stdio.h>

#include "game/object_types.h"

namespace fallout {

// Improvements > SURVIVAL: hunger and thirst (see survival.cc).
bool survival_enabled();
void survival_init();
void survival_reset();
void survival_map_leaving();
void survival_map_entered();
void survival_consumed(Object* critter, int pid);
int survival_penalty(Object* critter, int stat);
// Slot 0: the player here; 1 + seat: that friend (host only).
int survival_hunger_value(int slot);
int survival_thirst_value(int slot);
void survival_debug_set(int slot, int hunger, int thirst);
void survival_describe(Object* critter, void (*fn)(char* string));
void survival_save(FILE* file);
bool survival_load_word(const char* word, FILE* file);

} // namespace fallout

#endif /* FALLOUT_GAME_SURVIVAL_H_ */
