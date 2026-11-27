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

namespace fallout {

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
