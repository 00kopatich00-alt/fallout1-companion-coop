#include "game/coopserver.h"

#include <stdlib.h>
#include <string.h>

#include <string>
#include <filesystem>

#include <SDL.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "game/coop_autotest.h"

#include "game/coopnet.h"
#include "game/combat.h"
#include "game/coopworld.h"
#include "game/gdialog.h"
#include "game/critter.h"
#include "game/game.h"
#include "game/gconfig.h"
#include "game/loadsave.h"
#include "game/map.h"
#include "game/object.h"
#include "game/stat.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"
#include "platform_compat.h"

namespace fallout {

static bool server_active = false;
static char server_load[32] = "world";
static int server_port = 29999;
static unsigned int server_idle_ms = 600000;
static unsigned int server_empty_since = 0;
static bool server_had_friends = false;
static unsigned int server_last_report = 0;
static bool server_adopt = false;
static char server_saves[32] = "";
// The world saved every so often while somebody plays (--server-autosave=<minutes>, 0: only when it stops).
static unsigned int server_autosave_ms = 5 * 60000;
static unsigned int server_last_autosave = 0;
static bool server_autosave_due = false;
// No window for the server (one a test started).
static bool server_no_window = false;

// The server's window: a small text window (never in a test run) that says the server is on, who plays and on
// which map; Q in it or closing it saves the world and stops the server.
#ifdef _WIN32
static bool server_console = false;
static volatile LONG server_stop_requested = 0;
static volatile LONG server_stopped = 0;
static bool server_russian = false;
static char server_last_players[512] = "?";
static char server_last_map[16] = "";
#endif

#ifdef _WIN32
static void coopserver_say(const char* english, const char* russian)
{
    if (!server_console) {
        return;
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    char line[1024];
    snprintf(line, sizeof(line), "[%02d:%02d] %s\r\n", now.wHour, now.wMinute, server_russian ? russian : english);
    DWORD written;
    WriteConsoleA(GetStdHandle(STD_OUTPUT_HANDLE), line, static_cast<DWORD>(strlen(line)), &written, NULL);
}

// The window's close button: the world is saved by the game's own loop (not this thread), which gets a few
// seconds for it before Windows ends the process.
static BOOL WINAPI coopserver_console_closing(DWORD event)
{
    if (event == CTRL_CLOSE_EVENT || event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        InterlockedExchange(&server_stop_requested, 1);
        for (int waited = 0; waited < 4500 && server_stopped == 0; waited += 50) {
            Sleep(50);
        }
        return TRUE;
    }
    return FALSE;
}

static void coopserver_open_console()
{
    if (autotest_active() || server_no_window || !AllocConsole()) {
        return;
    }
    server_console = true;
    char* language = NULL;
    server_russian = config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language)
        && language != NULL && compat_stricmp(language, "russian") == 0;
    SetConsoleOutputCP(1251);
    SetConsoleCtrlHandler(coopserver_console_closing, TRUE);
    char title[128];
    snprintf(title, sizeof(title), server_russian ? "Fallout co-op: \xF1\xE5\xF0\xE2\xE5\xF0 (\xEF\xEE\xF0\xF2 %d)" : "Fallout co-op: server (port %d)", server_port);
    SetConsoleTitleA(title);
    char english[256];
    char russian[256];
    snprintf(english, sizeof(english), "The server is running on port %d. Friends join this PC's address as usual.", server_port);
    snprintf(russian, sizeof(russian), "\xD1\xE5\xF0\xE2\xE5\xF0 \xF0\xE0\xE1\xEE\xF2\xE0\xE5\xF2, \xEF\xEE\xF0\xF2 %d. \xC4\xF0\xF3\xE7\xFC\xFF \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE0\xFE\xF2\xF1\xFF \xEA \xE0\xE4\xF0\xE5\xF1\xF3 \xFD\xF2\xEE\xE3\xEE \xCF\xCA, \xEA\xE0\xEA \xEE\xE1\xFB\xF7\xED\xEE.", server_port);
    coopserver_say(english, russian);
    coopserver_say("Q here (or closing this window) saves the world and stops the server.",
        "Q \xE7\xE4\xE5\xF1\xFC (\xE8\xEB\xE8 \xE7\xE0\xEA\xF0\xFB\xF2\xE8\xE5 \xFD\xF2\xEE\xE3\xEE \xEE\xEA\xED\xE0) \xF1\xEE\xF5\xF0\xE0\xED\xFF\xE5\xF2 \xEC\xE8\xF0 \xE8 \xEE\xF1\xF2\xE0\xED\xE0\xE2\xEB\xE8\xE2\xE0\xE5\xF2 \xF1\xE5\xF0\xE2\xE5\xF0.");
}

// Q pressed in the server's window (read without waiting).
static bool coopserver_console_q()
{
    if (!server_console) {
        return false;
    }
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD count = 0;
    while (GetNumberOfConsoleInputEvents(input, &count) && count > 0) {
        INPUT_RECORD record;
        DWORD read = 0;
        if (!ReadConsoleInputA(input, &record, 1, &read) || read == 0) {
            break;
        }
        if (record.EventType == KEY_EVENT && record.Event.KeyEvent.bKeyDown
            && (record.Event.KeyEvent.uChar.AsciiChar == 'q' || record.Event.KeyEvent.uChar.AsciiChar == 'Q')) {
            return true;
        }
    }
    return false;
}

// Who plays and where, said again whenever it changes.
static void coopserver_console_status(bool anybody)
{
    if (!server_console) {
        return;
    }
    char players[512] = "";
    int count = 0;
    for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
        Object* body = coopnet_get_companion_slot(slot);
        if (body != NULL && coopnet_world_slot_ready(slot) && body->tile != -1) {
            size_t used = strlen(players);
            snprintf(players + used, sizeof(players) - used, "%s%s", count > 0 ? ", " : "", critter_name(body));
            count++;
        }
    }
    if (strcmp(players, server_last_players) != 0) {
        snprintf(server_last_players, sizeof(server_last_players), "%s", players);
        char english[640];
        char russian[640];
        if (count > 0) {
            snprintf(english, sizeof(english), "Playing (%d): %s", count, players);
            snprintf(russian, sizeof(russian), "\xC8\xE3\xF0\xE0\xFE\xF2 (%d): %s", count, players);
        } else {
            snprintf(english, sizeof(english), "Nobody is playing. The server closes by itself in %u min unless somebody joins.", server_idle_ms / 60000);
            snprintf(russian, sizeof(russian), "\xCD\xE8\xEA\xF2\xEE \xED\xE5 \xE8\xE3\xF0\xE0\xE5\xF2. \xD1\xE5\xF0\xE2\xE5\xF0 \xE7\xE0\xEA\xF0\xEE\xE5\xF2\xF1\xFF \xF1\xE0\xEC \xF7\xE5\xF0\xE5\xE7 %u \xEC\xE8\xED, \xE5\xF1\xEB\xE8 \xED\xE8\xEA\xF2\xEE \xED\xE5 \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE8\xF2\xF1\xFF.", server_idle_ms / 60000);
        }
        coopserver_say(english, russian);
    }
    if (anybody && strcmp(map_data.name, server_last_map) != 0) {
        snprintf(server_last_map, sizeof(server_last_map), "%s", map_data.name);
        char english[64];
        char russian[64];
        snprintf(english, sizeof(english), "Map: %s", map_data.name);
        snprintf(russian, sizeof(russian), "\xCA\xE0\xF0\xF2\xE0: %s", map_data.name);
        coopserver_say(english, russian);
    }
}
#endif

void coopserver_parse_command_line(int argc, char** argv)
{
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--coop-server") == 0) {
            server_active = true;
        } else if (strncmp(argv[i], "--server-load=", 14) == 0) {
            snprintf(server_load, sizeof(server_load), "%s", argv[i] + 14);
        } else if (strncmp(argv[i], "--server-port=", 14) == 0) {
            server_port = atoi(argv[i] + 14);
        } else if (strcmp(argv[i], "--server-no-window") == 0) {
            server_no_window = true;
        } else if (strcmp(argv[i], "--server-adopt") == 0) {
            server_adopt = true;
        } else if (strncmp(argv[i], "--server-saves=", 15) == 0) {
            snprintf(server_saves, sizeof(server_saves), "%s", argv[i] + 15);
        } else if (strncmp(argv[i], "--server-autosave=", 18) == 0) {
            server_autosave_ms = static_cast<unsigned int>(atoi(argv[i] + 18)) * 60000u;
        } else if (strncmp(argv[i], "--server-idle=", 14) == 0) {
            server_idle_ms = static_cast<unsigned int>(atoi(argv[i] + 14)) * 1000u;
        }
    }
    if (server_active) {
        // No sound card needed (and nothing to hear).
        SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    }
}

bool coopserver_active()
{
    return server_active;
}

bool coopserver_load_world()
{
    int rc;
    if (strcmp(server_load, "world") == 0) {
        rc = ls_world_load(false);
    } else {
        rc = ls_load_numbered(server_load);
    }
    debug_printf("\nCoop-server: loading %s: %s\n", server_load, rc == 1 ? "ok" : "failed");
    return rc == 1;
}

const char* coopserver_save_folder()
{
    return server_active && server_saves[0] != '\0' ? server_saves : NULL;
}

void coopserver_start_hosting()
{
    if (server_adopt) {
        coopnet_server_adopt_player();
    }
    coopnet_start_host(server_port);
    server_empty_since = get_time();
#ifdef _WIN32
    coopserver_open_console();
#endif
    debug_printf("\nCoop-server: ready, hosting on port %d (map %s)\n", server_port, map_data.name);
}

static Object* coopserver_first_friend()
{
    for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
        Object* body = coopnet_get_companion_slot(slot);
        if (body != NULL && coopnet_world_slot_ready(slot) && body->tile != -1) {
            return body;
        }
    }
    return NULL;
}

static bool coopserver_exit_grid_at(int tile, int elevation)
{
    for (Object* o = obj_find_first_at(elevation); o != NULL; o = obj_find_next_at()) {
        if (o->tile == tile && o->pid >= 0x5000010 && o->pid <= 0x5000017) {
            return true;
        }
    }
    return false;
}

bool coopserver_save_world(const char* why)
{
    if (isInCombat() || gdialog_background_active()) {
        server_autosave_due = true;
        return false;
    }
    char folder[260];
    ls_world_folder(folder, sizeof(folder), false);
    char native[260];
    snprintf(native, sizeof(native), "%s", folder);
    compat_windows_path_to_native(native);
    compat_resolve_path(native);
    std::error_code error;
    if (std::filesystem::exists(std::filesystem::path(native) / "SAVE.DAT", error)) {
        std::filesystem::path previous = std::string(native) + "_PREV";
        std::filesystem::remove_all(previous, error);
        std::filesystem::copy(native, previous, std::filesystem::copy_options::recursive, error);
    }
    int rc = ls_world_save();
    server_autosave_due = false;
    server_last_autosave = get_time();
    debug_printf("\nCoop-server: world saved (%s): %s\n", why, rc == 1 ? "ok" : "failed");
    return rc == 1;
}

void coopserver_tick()
{
    if (!server_active || obj_dude == NULL || coopnet_get_role() != CoopRole::Host) {
        return;
    }

    // The observer: invisible, in nobody's way, never hurt.
    if ((obj_dude->flags & OBJECT_HIDDEN) == 0) {
        Rect rect;
        obj_turn_off(obj_dude, &rect);
    }
    obj_dude->flags |= OBJECT_NO_BLOCK;
    int maxHp = stat_level(obj_dude, STAT_MAXIMUM_HIT_POINTS);
    if (obj_dude->data.critter.hp < maxHp) {
        obj_dude->data.critter.hp = maxHp;
    }

    // Beside the first friend: NPC scripts measure "the player's" distance all the time, so the observer stands
    // where the friends are (never on an exit grid: that would take everybody away).
    Object* leader = coopserver_first_friend();
    if (leader != NULL && (leader->tile != obj_dude->tile || leader->elevation != obj_dude->elevation)
        && !coopserver_exit_grid_at(leader->tile, leader->elevation)) {
        Rect rect;
        obj_move_to_tile(obj_dude, leader->tile, leader->elevation, &rect);
    }

#ifdef _WIN32
    // Stopped from its window (Q, or the window closed): the world is kept as when it closes by itself.
    if (server_stop_requested != 0 || coopserver_console_q()) {
        coopserver_say("Saving the world and stopping...", "\xD1\xEE\xF5\xF0\xE0\xED\xFF\xFE \xEC\xE8\xF0 \xE8 \xEE\xF1\xF2\xE0\xED\xE0\xE2\xEB\xE8\xE2\xE0\xFE\xF1\xFC...");
        debug_printf("\nCoop-server: stopped from its window: saving the world and closing\n");
        ls_world_save();
        game_user_wants_to_quit = 2;
        InterlockedExchange(&server_stopped, 1);
        return;
    }
    coopserver_console_status(leader != NULL);
#endif

    // Wanted only while somebody plays: empty for the idle time -> save the world and stop.
    unsigned int now = get_time();
    if (leader != NULL) {
        server_empty_since = 0;
        server_had_friends = true;
    } else if (server_empty_since == 0) {
        server_empty_since = now;
        debug_printf("\nCoop-server: nobody is connected; closing in %u s unless somebody joins\n", server_idle_ms / 1000);
    } else if (now - server_empty_since >= server_idle_ms) {
        debug_printf("\nCoop-server: empty for %u s: saving the world and closing\n", server_idle_ms / 1000);
#ifdef _WIN32
        coopserver_say("Nobody came back: the world is saved, the server stops.", "\xCD\xE8\xEA\xF2\xEE \xED\xE5 \xE2\xE5\xF0\xED\xF3\xEB\xF1\xFF: \xEC\xE8\xF0 \xF1\xEE\xF5\xF0\xE0\xED\xB8\xED, \xF1\xE5\xF0\xE2\xE5\xF0 \xEE\xF1\xF2\xE0\xED\xE0\xE2\xEB\xE8\xE2\xE0\xE5\xF2\xF1\xFF.");
#endif
        ls_world_save();
        game_user_wants_to_quit = 2;
    }
    if (leader != NULL && server_autosave_ms != 0 && server_last_autosave == 0) {
        server_last_autosave = now;
    }
    if (leader != NULL && ((server_autosave_ms != 0 && now - server_last_autosave >= server_autosave_ms) || server_autosave_due)
        && now - server_last_autosave >= 5000) {
        if (coopserver_save_world("autosave")) {
#ifdef _WIN32
            coopserver_say("World autosaved.", "\xCC\xE8\xF0 \xF1\xEE\xF5\xF0\xE0\xED\xB8\xED.");
#endif
        }
    }
    if (now - server_last_report > 60000) {
        server_last_report = now;
        debug_printf("\nCoop-server: map %s, %s\n", map_data.name, leader != NULL ? "friends playing" : "empty");
    }
}

static bool coopserver_spawn(int port, bool adopt);

bool coopserver_spawn_for_this_world(int port)
{
    if (ls_world_save() != 1) {
        debug_printf("\nCoop-server: the world could not be saved for the server\n");
        return false;
    }
    // The player's character as a co-op character too: next time the world is continued from the main menu,
    // the join screen has it.
    coopnet_save_player_character();
    return coopserver_spawn(port, true);
}

bool coopserver_world_exists()
{
    char folder[260];
    ls_world_folder(folder, sizeof(folder), false);
    std::string path = std::string(folder) + "\\SAVE.DAT";
    FILE* stream = compat_fopen(path.c_str(), "rb");
    if (stream == NULL) {
        return false;
    }
    fclose(stream);
    return true;
}

bool coopserver_spawn_saved_world(int port)
{
    return coopserver_world_exists() && coopserver_spawn(port, false);
}

static bool coopserver_spawn(int port, bool adopt)
{
#ifdef _WIN32
    // Wide (UTF-16) path: a game folder named in another alphabet ("D:\Игры\...") comes out as "D:\????\..." in
    // the ANSI version, and the server could not be started from it.
    wchar_t exe[MAX_PATH];
    if (GetModuleFileNameW(NULL, exe, MAX_PATH) == 0) {
        return false;
    }
    char options[256];
    snprintf(options, sizeof(options), " --coop-server --server-load=world%s --server-port=%d --coop-debug --coop-name=SERVER%s%s",
        adopt ? " --server-adopt" : "", port, game_fixt_version ? " -fixt" : "", autotest_active() ? " --server-saves=SAVETEST --server-idle=25 --server-no-window" : "");
    wchar_t command[MAX_PATH + 300];
    swprintf(command, MAX_PATH + 300, L"\"%ls\"%hs", exe, options);
    STARTUPINFOW startup;
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process;
    memset(&process, 0, sizeof(process));
    if (!CreateProcessW(NULL, command, NULL, NULL, FALSE, autotest_active() ? CREATE_NO_WINDOW : 0, NULL, NULL, &startup, &process)) {
        debug_printf("\nCoop-server: could not start the server (error %lu)\n", GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    debug_printf("\nCoop-server: started a server for this world (port %d)\n", port);
    return true;
#else
    (void)port;
    return false;
#endif
}

bool coopserver_protects(Object* critter)
{
    return server_active && critter != NULL && critter == obj_dude && (obj_dude->flags & OBJECT_HIDDEN) != 0;
}

} // namespace fallout
