#ifndef FALLOUT_GAME_MAINMENU_H_
#define FALLOUT_GAME_MAINMENU_H_

namespace fallout {

typedef enum MainMenuOption {
    MAIN_MENU_INTRO,
    MAIN_MENU_NEW_GAME,
    MAIN_MENU_LOAD_GAME,
    MAIN_MENU_SCREENSAVER,
    MAIN_MENU_TIMEOUT,
    MAIN_MENU_CREDITS,
    MAIN_MENU_QUOTES,
    MAIN_MENU_EXIT,
    MAIN_MENU_SELFRUN,
    MAIN_MENU_OPTIONS,
    // Coop: join a friend's game straight from the main menu with a saved or
    // freshly created character -- no single-player world involved.
    MAIN_MENU_COOP,
    // The map editor: its own session with its own map folder (DATA\EDITOR).
    MAIN_MENU_EDITOR,
    // The 1997 demo (mod menu): the game rebuilds onto its data, and back after.
    MAIN_MENU_DEMO,
    // PLAY GAME (which Fallout, then new game / load / the demo) and EXTRAS (achievements, help, update, intro,
    // credits) on the main menu.
    MAIN_MENU_PLAY,
    MAIN_MENU_EXTRAS,
    // EXTRAS > ARENA (arena.h): the player against a bot, in one of the test combat modes.
    MAIN_MENU_ARENA_TURBO,
    MAIN_MENU_ARENA_CTB,
    MAIN_MENU_ARENA_PVP_TURBO,
    MAIN_MENU_ARENA_PVP_CTB,
    MAIN_MENU_ARENA_KOTH_TURBO,
    MAIN_MENU_ARENA_KOTH_CTB,
} MainMenuOption;

extern bool in_main_menu;

int main_menu_create();
void main_menu_destroy();
void main_menu_hide(bool animate);
void main_menu_show(bool animate);
int main_menu_is_shown();
int main_menu_is_enabled();
void main_menu_set_timeout(unsigned int timeout);
unsigned int main_menu_get_timeout();
int main_menu_loop();

// Coop: New Game asks which Fallout to play: 0 the original, 1 Fallout Fixt (DATA_FIXT), -1 Back.
// `fixtNow` marks the one running now.
int main_menu_pick_version(bool fixtNow);

// Coop: the settings window (language, window size, interface size, fullscreen, the intro).
// Returns 1 after a language change, 3 after a window or interface size change (rebuild), 2 to play the
// intro, 0 for Back.
int main_menu_settings();
// Coop: CO-OP on the main menu: 0 host a new game, 1 host a save, 2 join, 3 a server's world, 4 switch the
// version (original / Fixt), -1 Back; then how friends connect (mainmenu.cc).
int main_menu_coop();
int main_menu_coop_pick_version(bool fixtNow);
// Coop: after a shared game over -- 1 continue with friends (host: newest save; friend: join again), 0 menu.
int main_menu_coop_continue(bool host, long ageSeconds);
// Coop: PLAY GAME: *version in (running now) and out (0 original, 1 Fixt); returns 0 new game, 1 load, 2 the
// demo, -1 Back.
int main_menu_play(int* version);
int main_menu_demo_mode();
// Coop: EXTRAS: MAIN_MENU_INTRO / MAIN_MENU_CREDITS / MAIN_MENU_EXIT (after the update) or -1 for Back.
int main_menu_extras();
// Coop: MORE in the game's options (Esc): settings, improvements, achievements, help; warns when a change needs
// a restart.
void main_menu_in_game_more();
// Coop: a message with an OK button (main menu).
void main_menu_message(const char* title, const char* text);
// Coop: the host plays Fallout Fixt and this folder has none.
void main_menu_no_fixt_data();
void main_menu_no_server_world();
int main_menu_coop_connection();
// Coop: the GAME MODES screen before a new character (Fixt); false = back.
bool main_menu_game_modes();
// Coop: game mode PICK THE WATER DEADLINE -- the menu right after the new game starts.
void main_menu_water_deadline();
// Coop: HELP at a topic (0 what the mod is, 1 co-op, 2..5 the ways to connect, 6 co-op keys, 7 the map
// editor, 8 improvements); the first start's welcome (once).
void main_menu_help_open(int topic);
void main_menu_first_start_welcome();

// Coop: the map editor's start: 0 a new empty map, 1 your own maps, 2 the game's maps, -1 Back.
int main_menu_editor_start();

// Coop: Load with cheat saves around: 0 the regular saves, 1 CHEAT SAVES, -1 Back.
int main_menu_pick_save_list();

} // namespace fallout

#endif /* FALLOUT_GAME_MAINMENU_H_ */
