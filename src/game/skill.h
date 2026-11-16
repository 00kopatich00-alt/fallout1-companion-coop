#ifndef FALLOUT_GAME_SKILL_H_
#define FALLOUT_GAME_SKILL_H_

#include "game/object_types.h"
#include "game/proto_types.h"
#include "game/skill_defs.h"
#include "plib/db/db.h"

namespace fallout {

extern int gIsSteal;
extern int gStealCount;
extern int gStealSize;

int skill_init();
void skill_refresh_names();
void skill_reset();
void skill_exit();
int skill_load(DB_FILE* stream);
int skill_load_demo(DB_FILE* stream);
int skill_save(DB_FILE* stream);
void skill_set_defaults(CritterProtoData* data);
void skill_set_tags(int* skills, int count);
void skill_get_tags(int* skills, int count);
int skill_level(Object* critter, int skill);
int skill_base(int skill);
int skill_points(Object* critter, int skill);
// Coop: the number of raw skill points that makes skill_level() of a NON-player
// critter come out at `level` -- the inverse of skill_level()'s formula, used
// to give the client's companion the skill levels its own player has.
int skill_points_for_level(Object* critter, int skill, int level);
int skill_inc_point(Object* critter, int skill);
int skill_dec_point(Object* critter, int skill);
int skill_result(Object* critter, int skill, int a3, int* a4);
int skill_contest(Object* attacker, Object* defender, int skill, int attackerModifier, int defenderModifier, int* howMuch);
char* skill_name(int skill);
char* skill_description(int skill);
char* skill_attribute(int skill);
int skill_pic(int skill);
int skill_use(Object* obj, Object* a2, int skill, int a4);
int skill_check_stealing(Object* a1, Object* a2, Object* item, bool isPlanting);
int skill_use_slot_save(DB_FILE* stream);
int skill_use_slot_load(DB_FILE* stream);

} // namespace fallout

#endif /* FALLOUT_GAME_SKILL_H_ */
