#ifndef FALLOUT_GAME_PIPBOY_H_
#define FALLOUT_GAME_PIPBOY_H_

#include <string>

#include "game/art.h"
#include "game/message.h"
#include "plib/db/db.h"
#include "plib/gnw/rect.h"

namespace fallout {

typedef enum PipboyOpenIntent {
    PIPBOY_OPEN_INTENT_UNSPECIFIED = 0,
    PIPBOY_OPEN_INTENT_REST = 1,
} PipboyOpenIntent;

typedef void(PipboyRenderProc)(int a1);

int pipboy(int intent);
void pip_init();
int save_pipboy(DB_FILE* stream);
int load_pipboy(DB_FILE* stream);
// Coop (clues.cc): the global variable of quest line `quest` of location `location` in STATUS (0 if none), and
// whether holodisk number `index` (ARCHIVES) is known.
int pipboy_quest_gvar(int location, int quest);
bool pipboy_holodisk_known(int index);
// Coop tape: its lines as the Pip-boy shows them now (names filled in, wrapped), "|" between lines.
std::string pipboy_coop_tape_text();

} // namespace fallout

#endif /* FALLOUT_GAME_PIPBOY_H_ */
