#ifndef FALLOUT_GAME_LOADSAVE_H_
#define FALLOUT_GAME_LOADSAVE_H_

#include <stddef.h>
#include "game/art.h"
#include "game/message.h"
#include "plib/db/db.h"
#include "plib/gnw/rect.h"

namespace fallout {

typedef enum LoadSaveMode {
    // Special case - loading game from main menu.
    LOAD_SAVE_MODE_FROM_MAIN_MENU,

    // Normal (full-screen) save/load screen.
    LOAD_SAVE_MODE_NORMAL,

    // Quick load/save.
    LOAD_SAVE_MODE_QUICK,
} LoadSaveMode;

void InitLoadSave();
void ResetLoadSave();
int SaveGame(int mode);

// Coop: an autosave after a change of map, on the AUTOSAVES page (AUTO01-AUTO10, the oldest replaced).
void ls_autosave();
// Coop: an autosave a few seconds from now, at a quiet moment (after a trip on the world map), and its check.
void ls_autosave_later();
void ls_autosave_tick();
int ls_test_quick(int slot, bool load);
// Coop: loads a save by its number as the load screen counts them ("3" = SLOT03, "15" = page 2's 5th,
// "A2" = AUTO02). 1 when it loaded.
int ls_load_numbered(const char* which);
// Coop: the newest save of all -- the slots, the autosaves and this PC's co-op world copy (WRLD01). `which` gets
// its number as ls_load_numbered takes it ("12", "A3") or "W" for the world copy; false when there is none.
bool ls_find_newest(char* which, size_t size, long* ageSeconds);
// Loads what ls_find_newest found (1 when it loaded).
int ls_load_newest();
// Coop: the shared world's copy, WRLD01 in the save folder (never on the load/save screen): the host saves it
// quietly and sends it to the friends; the friend who takes over as host loads it.
// WRLD01 is the copy this PC made (as the host or a server), WRLD02 the one it received as a friend -- apart, so
// a server and a player's game in the same folder never write over each other's.
int ls_world_save();
int ls_world_load(bool received);
void ls_world_folder(char* out, size_t size, bool received);
int LoadGame(int mode);
int isLoadingGame();
void KillOldMaps();
int MapDirErase(const char* path, const char* a2);
int MapDirEraseFile(const char* a1, const char* a2);

} // namespace fallout

#endif /* FALLOUT_GAME_LOADSAVE_H_ */
