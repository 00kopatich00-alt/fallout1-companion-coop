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
int survival_hunger_value();
int survival_thirst_value();
void survival_debug_set(int hunger, int thirst);
void survival_save(FILE* file);
bool survival_load_word(const char* word, FILE* file);

} // namespace fallout

#endif /* FALLOUT_GAME_SURVIVAL_H_ */
