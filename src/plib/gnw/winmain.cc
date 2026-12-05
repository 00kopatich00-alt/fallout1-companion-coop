#include "plib/gnw/winmain.h"

#include <stdlib.h>

#include <SDL.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "game/coopnet.h"
#include "game/main.h"
#include "plib/gnw/crash_handler.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/svga.h"

#if __APPLE__ && TARGET_OS_IOS
#include "platform/ios/paths.h"
#endif

#if __APPLE__ && TARGET_OS_OSX
#include <dirent.h>
#include <strings.h>

#include <string>
#include <vector>
#endif

namespace fallout {

#if __APPLE__ && TARGET_OS_OSX
// MASTER.DAT and CRITTER.DAT (any case) are in this folder.
static bool mac_has_game_files(const char* dir)
{
    DIR* d = opendir(dir);
    if (d == NULL) {
        return false;
    }
    bool master = false;
    bool critter = false;
    struct dirent* entry;
    while ((entry = readdir(d)) != NULL) {
        if (strcasecmp(entry->d_name, "master.dat") == 0) {
            master = true;
        } else if (strcasecmp(entry->d_name, "critter.dat") == 0) {
            critter = true;
        }
    }
    closedir(d);
    return master && critter;
}
#endif

// 0x53A290
bool GNW95_isActive = false;

#if _WIN32
// 0x53A294
HANDLE GNW95_mutex = NULL;
#endif

// 0x6B0760
char GNW95_title[256];

int main(int argc, char* argv[])
{
    int rc;

    // Coop: catches a native crash (access violation, etc.) that would
    // otherwise leave coopnet_debug.log just silently stopping mid-line with
    // no indication of why -- see crash_handler.h.
    crash_handler_install();

    coopnet_parse_command_line(argc, argv);

#if _WIN32
    if (!coopnet_allow_multiple_instances()) {
        GNW95_mutex = CreateMutexA(0, TRUE, "GNW95MUTEX");
        if (GetLastError() != ERROR_SUCCESS) {
            // Used to quit here without a word -- "I click Join.bat and nothing
            // happens". Another copy of Fallout (this mod or the original game, even
            // one hidden in the background or still closing) holds the same name.
            startup_fail("Fallout seems to be running already (or is still closing).\n\n"
                         "Close it first: press Ctrl+Shift+Esc, find fallout-ce.exe (or falloutw.exe) "
                         "in the list, choose End task, then start the game again.");
            return 0;
        }
    }
#endif

#if __APPLE__ && TARGET_OS_IOS
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    chdir(iOSGetDocumentsPath());
#endif

#if __APPLE__ && TARGET_OS_OSX
    char* basePath = SDL_GetBasePath();
    chdir(basePath);
    // Coop: the game's files may also sit next to the app (the "Fallout" folder it was shipped in) or in a
    // "Fallout" folder in Documents / Downloads / Desktop -- putting them inside the app (Contents/Resources)
    // is hard, and an app opened straight from Downloads runs from a hidden copy elsewhere (macOS's App
    // Translocation), which has nothing next to it.
    if (!mac_has_game_files(".")) {
        std::vector<std::string> candidates;
        std::string bundle = basePath != NULL ? basePath : "";
        size_t app = bundle.find(".app/");
        if (app != std::string::npos) {
            size_t slash = bundle.rfind('/', app);
            if (slash != std::string::npos) {
                std::string parent = bundle.substr(0, slash);
                candidates.push_back(parent);
                candidates.push_back(parent + "/Fallout");
            }
        }
        const char* home = getenv("HOME");
        if (home != NULL) {
            for (const char* place : { "/Documents/Fallout", "/Downloads/Fallout", "/Desktop/Fallout", "/Fallout" }) {
                candidates.push_back(std::string(home) + place);
            }
        }
        bool found = false;
        for (const std::string& dir : candidates) {
            if (mac_has_game_files(dir.c_str())) {
                chdir(dir.c_str());
                found = true;
                break;
            }
        }
        if (!found) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Fallout",
                "The game files (MASTER.DAT, CRITTER.DAT, DATA...) were not found.\n\n"
                "Put the \"Fallout\" folder with them in Documents (Documents/Fallout), then start the game again.\n\n"
                "\xD0\xA4\xD0\xB0\xD0\xB9\xD0\xBB\xD1\x8B \xD0\xB8\xD0\xB3\xD1\x80\xD1\x8B \xD0\xBD\xD0\xB5 \xD0\xBD\xD0\xB0\xD0\xB9\xD0\xB4\xD0\xB5\xD0\xBD\xD1\x8B. "
                "\xD0\x9F\xD0\xBE\xD0\xBB\xD0\xBE\xD0\xB6\xD0\xB8\xD1\x82\xD0\xB5 \xD0\xBF\xD0\xB0\xD0\xBF\xD0\xBA\xD1\x83 \"Fallout\" \xD0\xB2 \xD0\x94\xD0\xBE\xD0\xBA\xD1\x83\xD0\xBC\xD0\xB5\xD0\xBD\xD1\x82\xD1\x8B (Documents/Fallout) "
                "\xD0\xB8 \xD0\xB7\xD0\xB0\xD0\xBF\xD1\x83\xD1\x81\xD1\x82\xD0\xB8\xD1\x82\xD0\xB5 \xD0\xB8\xD0\xB3\xD1\x80\xD1\x83 \xD1\x81\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB0.",
                NULL);
            SDL_free(basePath);
            return 1;
        }
    }
    SDL_free(basePath);
#endif

#if __ANDROID__
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    // Coop: Back is the game's Escape (input.cc), not "leave the app".
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    chdir(SDL_AndroidGetExternalStoragePath());
#endif

    SDL_ShowCursor(SDL_DISABLE);

    GNW95_isActive = true;
    rc = gnw_main(argc, argv);

#if _WIN32
    if (GNW95_mutex != NULL) {
        CloseHandle(GNW95_mutex);
    }
#endif

    return rc;
}

} // namespace fallout

int main(int argc, char* argv[])
{
    return fallout::main(argc, argv);
}
