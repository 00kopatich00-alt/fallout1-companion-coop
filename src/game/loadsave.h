#ifndef FALLOUT_GAME_LOADSAVE_H_
#define FALLOUT_GAME_LOADSAVE_H_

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
int ls_test_quick(int slot, bool load);
// Coop: the shared world's copy, WRLD01 in the save folder (never on the load/save screen): the host saves it
// quietly and sends it to the friends; the friend who takes over as host loads it.
int ls_world_save();
int ls_world_load();
// The folder of that copy (patches\<save folder>\WRLD01), and the save folder alone.
void ls_world_folder(char* out, size_t size);
int LoadGame(int mode);
int isLoadingGame();
void KillOldMaps();
int MapDirErase(const char* path, const char* a2);
int MapDirEraseFile(const char* a1, const char* a2);

} // namespace fallout

#endif /* FALLOUT_GAME_LOADSAVE_H_ */
