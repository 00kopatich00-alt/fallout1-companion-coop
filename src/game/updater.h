#ifndef FALLOUT_GAME_UPDATER_H_
#define FALLOUT_GAME_UPDATER_H_

#include <string>

namespace fallout {

// Coop: the mod's own updates (mod menu > UPDATE): the newest GitHub release of the mod, downloaded and put over
// the game folder by a small script once the game has closed -- saves, settings, achievements, co-op characters
// and the player's own maps are never touched.

// The mod's version (a release is tagged v<this>; a higher tag is an update).
#define COOP_MOD_VERSION "1.2"

typedef struct UpdaterRelease {
    std::string tag; // e.g. "v1.1"
    std::string name;
    std::string notes;
    std::string zipUrl;
} UpdaterRelease;

const char* updater_current_version();
// > 0 when version a is newer than b ("v1.10" > "v1.9"; a leading v is ignored).
int updater_compare(const char* a, const char* b);
bool updater_fetch_latest(UpdaterRelease* release, std::string* error);
bool updater_download(const std::string& url, const std::string& path, std::string* error);
// Starts the script that waits for the game to close, puts the update in place and starts the game again.
bool updater_start_install(const std::string& zipPath, std::string* error);

} // namespace fallout

#endif /* FALLOUT_GAME_UPDATER_H_ */
