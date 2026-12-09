#include "main.h"

// NOTE: Actual file name is unknown. Functions in this module do not present
// in debug symbols from `mapper2.exe`. In OS X binary these functions appear
// very far from the ones found in `mainmenu.c`, implying they are in separate
// compilation unit. In Windows binary these functions appear between
// `loadsave.c` and `mainmenu.c`. Based on the order it's file name should be
// between these two, so `main.c` is a perfect candidate, but again, it's just a
// guess.
//
// Function names and visibility scope are from in OS X binary.

#include <limits.h>
#include <stddef.h>
#include <stdio.h>

#include "game/gdialog.h"
#include "game/achieve.h"
#include "game/amutex.h"
#include "game/coop_autotest.h"
#include "platform_compat.h"
#include "plib/gnw/crash_handler.h"
#include "game/art.h"
#include "game/arena.h"
#include "game/coopfun.h"
#include "game/coopnet.h"
#include "game/coopworld.h"
#include "game/coopserver.h"
#include "game/gfx_hdtool.h"
#include "game/credits.h"
#include "game/cycle.h"
#include "game/endgame.h"
#include "game/game.h"
#include "game/gconfig.h"
#include "game/gmouse.h"
#include "game/gmovie.h"
#include "game/gsound.h"
#include "game/loadsave.h"
#include "game/mainmenu.h"
#include "game/gamemode.h"
#include "game/map.h"
#include "game/cheats.h"
#include "game/improve.h"
#include "game/mapedit.h"
#include "game/object.h"
#include "game/options.h"
#include "game/palette.h"
#include "game/proto.h"
#include "game/roll.h"
#include "game/scripts.h"
#include "game/select.h"
#include "game/selfrun.h"
#include "game/skill.h"
#include "game/stat.h"
#include "game/wordwrap.h"
#include "game/tile.h"
#include "game/worldmap.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/intrface.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"

namespace fallout {

#define DEATH_WINDOW_WIDTH 640
#define DEATH_WINDOW_HEIGHT 480

static bool main_init_system(int argc, char** argv);
static int main_reset_system();
static void main_exit_system();
static int main_load_new(char* fname);
static int main_loadgame_new();
static void main_unload_new();
static void main_game_loop();
static bool main_selfrun_init();
static void main_selfrun_exit();
static void main_selfrun_record();
static void main_selfrun_play();
static void main_death_scene();
static void main_death_voiceover_callback();

// 0x4F9F70
static char mainMap[] = "V13Ent.map";

// 0x505A6C
int main_game_paused = 0;

// 0x505A70
static char** main_selfrun_list = NULL;

// 0x505A74
static int main_selfrun_count = 0;

// 0x505A78
static int main_selfrun_index = 0;

// 0x505A7C
static bool main_show_death_scene = false;

void main_request_death_scene()
{
    main_show_death_scene = true;
}

// 0x614838
static bool main_death_voiceover_done;

// Coop: whether any CHEAT SAVES slot holds a save (then Load asks which list).
static bool main_cheat_saves_exist()
{
    char* patches;
    if (!config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patches)) {
        return false;
    }
    for (int slot = 1; slot <= 10; slot++) {
        char path[COMPAT_MAX_PATH];
        // A test run keeps its saves apart (loadsave.cc).
        snprintf(path, sizeof(path), "%s\\%s\\SLOT%.2d\\SAVE.DAT", patches, autotest_active() ? "SAVETESTC" : "SAVECHEAT", slot);
        FILE* file = compat_fopen(path, "rb");
        if (file != NULL) {
            fclose(file);
            return true;
        }
    }
    return false;
}

// Coop: the command line, for main_rebuild.
static int main_argc = 0;
static char** main_argv = NULL;

// Coop: the game shuts itself down and starts again inside the same window -- in the other version
// (Original / Fallout Fixt, New Game) or at a new window size (settings) -- the same shut-down and
// start-up as quitting and launching, minus closing the window. Only at the main menu (destroyed first).
// False when the start-up failed: the game cannot go on.
static bool main_rebuild(bool fixt, bool demo = false)
{
    debug_printf("\nCoop-rebuild: %s -> %s\n", game_demo_version ? "demo" : (game_fixt_version ? "fixt" : "original"),
        demo ? "demo" : (fixt ? "fixt" : "original"));
    gsound_background_stop();
    main_selfrun_exit();
    // Co-op keeps pointers to characters; every object is about to go, so the co-op ones go first (a new
    // object at an old address must never pass for a friend's character).
    coopnet_on_game_reset();
    if (coopnet_get_role() != CoopRole::None) {
        coopnet_end_session();
    }
    svga_keep_window(true);
    game_exit();
    game_fixt_version = fixt;
    game_demo_version = demo;
    bool started = game_init("FALLOUT", false, 0, 0, main_argc, main_argv) != -1;
    svga_keep_window(false);
    if (started) {
        main_selfrun_init();
    }
    debug_printf("\nCoop-rebuild: %s\n", started ? "done" : "FAILED");
    return started;
}

// 0x4725E8
int gnw_main(int argc, char** argv)
{
    main_argc = argc;
    main_argv = argv;
    bool autoNewGame = false;
    gfx_hdtool_parse(argc, argv);
    if (gfx_hdtool_active()) {
        autoNewGame = true; // no intro movies
    }
    // Coop: the main menu result to act on next without showing the menu (after a rebuild into the other version).
    int pendingRc = -1;
    // Coop: after a shared game over -- the host loads its newest save and hosts again the same way
    // (coopQuickContinue), a friend joins the same host again with the same character (coopQuickJoin).
    bool coopQuickContinue = false;
    bool coopQuickJoin = false;
    int coopContinueHostType = 0;
    // Coop: hosting in the other Fallout: the game rebuilds first, then goes on with this host choice (0 new
    // game, 1 a save) and way of connecting -- no second trip through the menus.
    int coopResumeChoice = -1;
    int coopResumeConnection = 0;
    // Asked once the death scene is over and the menu is back: only for a co-op game that ended in a death.
    auto offerCoopContinue = [&](CoopRole role, bool died) {
        if (!died || (autotest_active() && !autotest_continue_menu())) {
            return;
        }
        if (role == CoopRole::Host) {
            char which[16];
            long age = 0;
            if (!ls_find_newest(which, sizeof(which), &age)) {
                return;
            }
            debug_printf("\nCoop-continue: offer shown (host, newest save %s, %ld s old)\n", which, age);
            mouse_show();
            int yes = main_menu_coop_continue(true, age);
            mouse_hide();
            if (yes == 1) {
                coopQuickContinue = true;
                coopContinueHostType = coopnet_last_host_type();
                pendingRc = MAIN_MENU_LOAD_GAME;
            }
        } else if (role == CoopRole::Client && coopnet_can_rejoin()) {
            debug_printf("\nCoop-continue: offer shown (friend)\n");
            mouse_show();
            int yes = main_menu_coop_continue(false, 0);
            mouse_hide();
            if (yes == 1) {
                coopQuickJoin = true;
                pendingRc = MAIN_MENU_COOP;
            }
        }
    };
    for (int arg = 1; arg < argc; arg++) {
        if (compat_stricmp(argv[arg], "-fixt") == 0) {
            game_fixt_version = true;
        } else if (compat_stricmp(argv[arg], "-rebuildtest") == 0 || compat_stricmp(argv[arg], "-aliencheck") == 0) {
            // No intro movies before the check (it quits before the main menu's New Game).
            autoNewGame = true;
        }
    }

    if (!autorun_mutex_create()) {
        startup_fail("Fallout seems to be running already (or its launcher is open).\n\n"
                     "Close it first: press Ctrl+Shift+Esc, find fallout-ce.exe (or falloutw.exe) in the list, "
                     "choose End task, then start the game again.");
        return 1;
    }

    startup_log("stage: initialising the game");
    if (!main_init_system(argc, argv)) {
        startup_fail("The game could not start. The most common reason is that fallout-ce.exe is not in your "
                     "Fallout 1 folder: it must sit next to MASTER.DAT and CRITTER.DAT.");
        return 1;
    }
    startup_log("stage: game initialised, playing the intro movies");

    // Coop: not again when the game restarts itself into the other version.
    if (!autoNewGame && !coopserver_active()) {
        gmovie_play(MOVIE_IPLOGO, GAME_MOVIE_FADE_IN);
        gmovie_play(MOVIE_INTRO, 0);
    }
    startup_log("stage: reached the main menu");
    debug_printf("\nCoop-stage: main menu reached\n");

    // Coop (graphics): making the 2x art pack (--hd-export / --hd-import): runs and quits.
    if (gfx_hdtool_active()) {
        int rc = gfx_hdtool_run();
        main_exit_system();
        autorun_mutex_destroy();
        return rc;
    }

    // Coop: a server (--coop-server) skips the menus: it loads its world, hosts it until it is not wanted any
    // more, and closes.
    if (coopserver_active()) {
        main_loadgame_new();
        loadColorTable("color.pal");
        palette_fade_to(cmap);
        if (coopserver_load_world()) {
            coopserver_start_hosting();
            main_game_loop();
            coopnet_end_session();
        } else {
            debug_printf("\nCoop-server: no world to host (make one: play it in co-op, or give --server-load=<slot>)\n");
        }
        main_unload_new();
        main_exit_system();
        autorun_mutex_destroy();
        return 0;
    }

    // Developer check (only when a file named wrap_test.txt sits next to the exe): wraps every
    // skill and stat description the way the character screen does and logs failures.
    {
        FILE* probe = compat_fopen("wrap_test.txt", "rb");
        if (probe != NULL) {
            fclose(probe);
            text_font(101);
            for (int round = 0; round < 2; round++) {
                for (int i = 0; i < 40; i++) {
                    const char* source = round == 0 ? skill_description(i) : stat_description(i);
                    if (source == NULL || i >= (round == 0 ? SKILL_COUNT : 7)) {
                        continue;
                    }
                    char copy[512];
                    snprintf(copy, sizeof(copy), "%s", source);
                    short breaks[64];
                    short count = 0;
                    int rc = word_wrap(copy, 150, breaks, &count);
                    debug_printf("\nCoop-text: %s %d: %d chars, word_wrap=%d, lines=%d\n", round == 0 ? "skill" : "stat", i, static_cast<int>(strlen(copy)), rc, static_cast<int>(count));
                    if (rc != 0) {
                        debug_printf("  glyph widths (text_char_width):");
                        for (int k = 0; copy[k] != '\0' && k < 160; k++) {
                            debug_printf(" %d:%d", copy[k] & 0xFF, text_char_width(copy[k] & 0xFF));
                        }
                        debug_printf("\n");
                    }
                }
            }
        }
    }

    // Coop developer check (-rebuildtest): rebuilds into the other version and back, loading the first map
    // in each, logs "Coop-rebuildtest:" lines, then quits.
    bool rebuildTest = false;
    for (int arg = 1; arg < argc; arg++) {
        if (compat_stricmp(argv[arg], "-rebuildtest") == 0) {
            rebuildTest = true;
        }
    }
    // Coop developer check (-aliencheck): the aliens imported from Fallout 2 (Fixt protos 397-399) load with
    // their names and art; logs "Coop-aliencheck:" lines, then quits.
    for (int arg = 1; arg < argc; arg++) {
        if (compat_stricmp(argv[arg], "-aliencheck") == 0) {
            for (int number = 397; number <= 399; number++) {
                int pid = 0x01000000 | number;
                Proto* proto;
                bool loaded = proto_ptr(pid, &proto) != -1 && proto != NULL;
                const char* name = loaded ? proto_name(pid) : "?";
                bool art = loaded && art_exists(proto->fid);
                debug_printf("\nCoop-aliencheck: proto %d %s, name \"%s\", art %s\n", number, loaded ? "ok" : "MISSING",
                    name != NULL ? name : "?", art ? "ok" : "MISSING");
            }
            main_exit_system();
            autorun_mutex_destroy();
            return 0;
        }
    }

    if (rebuildTest) {
        bool startFixt = game_fixt_version;
        for (int step = 0; step < 2; step++) {
            bool fixt = step == 0 ? !startFixt : startFixt;
            bool rebuilt = main_rebuild(fixt);
            int mapLoaded = rebuilt ? main_load_new(mainMap) : -1;
            debug_printf("\nCoop-rebuildtest: step %d -> %s: rebuild %s, map load %d\n", step + 1, fixt ? "fixt" : "original",
                rebuilt ? "ok" : "FAILED", mapLoaded);
            if (!rebuilt) {
                break;
            }
            // The player on the new map: placed, visible, in the map's object list; and no co-op friend
            // characters left over from before the rebuild.
            bool listed = false;
            for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
                if (o == obj_dude) {
                    listed = true;
                }
            }
            Object* friends[8];
            int friendCount = coopnet_friend_characters(friends, 8);
            debug_printf("\nCoop-rebuildtest: dude %p tile %d elevation %d hidden %d listed %d, friends %d\n", (void*)obj_dude,
                obj_dude->tile, obj_dude->elevation, (obj_dude->flags & OBJECT_HIDDEN) != 0 ? 1 : 0, listed ? 1 : 0, friendCount);

            // Then a map editor session (a new empty map) and a new game after it, as a player would.
            if (step == 0) {
                mapedit_begin_session(0);
                mapedit_end_session();
                main_unload_new();
                main_reset_system();
                mapLoaded = main_load_new(mainMap);
                listed = false;
                for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
                    if (o == obj_dude) {
                        listed = true;
                    }
                }
                friendCount = coopnet_friend_characters(friends, 8);
                debug_printf("\nCoop-rebuildtest: after the editor: map load %d, dude tile %d hidden %d listed %d, friends %d, scripts %d\n",
                    mapLoaded, obj_dude->tile, (obj_dude->flags & OBJECT_HIDDEN) != 0 ? 1 : 0, listed ? 1 : 0, friendCount,
                    mapedit_is_on() ? 0 : 1);
            }
            main_unload_new();
            main_reset_system();
        }
        debug_printf("\nCoop-rebuildtest: finished\n");
        main_exit_system();
        autorun_mutex_destroy();
        return 0;
    }

    if (main_menu_create() == 0) {
        int language_filter = 1;
        bool done = false;

        config_get_value(&game_config, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_LANGUAGE_FILTER_KEY, &language_filter);

        while (!done) {
            kb_clear();
            gsound_background_play_level_music("07desert", 11);
            main_menu_show(1);

            // Coop: the very first start explains what the mod is (once; F9 > HELP has it later).
            mouse_show();
            main_menu_first_start_welcome();
            mouse_hide();

            mouse_show();
            // Coop: rebuilt into the other version from PLAY GAME, New Game or CO-OP -- go on with what was
            // picked (a new game, the saves, the co-op menu).
            if (autoNewGame && pendingRc == -1) {
                pendingRc = MAIN_MENU_NEW_GAME;
            }
            const bool afterRebuild = pendingRc != -1;
            int mainMenuRc = afterRebuild ? pendingRc : main_menu_loop();
            pendingRc = -1;
            autoNewGame = false;
            mouse_hide();

            // The other version: the game rebuilds itself on its data in this window, then goes on with `next`.
            auto switchVersion = [&](bool fixt, int next) {
                main_menu_hide(true);
                main_menu_destroy();
                if (!main_rebuild(fixt) || main_menu_create() != 0) {
                    done = true;
                    return;
                }
                pendingRc = next;
            };

            // Coop: the host plays the other Fallout (Fixt / original): rebuild into it, carry the character over and
            // join the same host again by itself. Otherwise the offer to go on after a game over.
            auto afterCoopGame = [&](CoopRole role, bool died) {
                bool fixt = false;
                if (coopnet_take_version_switch(&fixt)) {
                    // Fixt needs its own data (DATA_FIXT): without it the game would run the original under Fixt's
                    // name and every map would differ from the host's.
                    FILE* fixtProbe = fixt ? compat_fopen("DATA_FIXT\\TEXT\\ENGLISH\\GAME\\MISC.MSG", "rb") : NULL;
                    if (fixt && fixtProbe == NULL) {
                        mouse_show();
                        main_menu_no_fixt_data();
                        mouse_hide();
                        return;
                    }
                    if (fixtProbe != NULL) {
                        fclose(fixtProbe);
                    }
                    switchVersion(fixt, MAIN_MENU_COOP);
                    coopnet_finish_version_switch();
                    coopQuickJoin = !done && coopnet_can_rejoin();
                    if (!coopQuickJoin) {
                        pendingRc = -1;
                    }
                    return;
                }
                offerCoopContinue(role, died);
            };

            // Coop: PLAY GAME -- which Fallout (or the 1997 demo), then a new game or a save.
            if (mainMenuRc == MAIN_MENU_PLAY) {
                mouse_show();
                int version = game_fixt_version ? 1 : 0;
                int action = main_menu_play(&version);
                mouse_hide();
                if (action == -1) {
                    continue;
                }
                if (action == 2) {
                    mainMenuRc = MAIN_MENU_DEMO;
                } else {
                    int next = action == 0 ? MAIN_MENU_NEW_GAME : MAIN_MENU_LOAD_GAME;
                    if ((version == 1) != game_fixt_version) {
                        switchVersion(version == 1, next);
                        continue;
                    }
                    mainMenuRc = next;
                }
            } else if (mainMenuRc == MAIN_MENU_NEW_GAME && !afterRebuild) {
                // The N key: New Game asks which Fallout first (as before PLAY GAME).
                mouse_show();
                int version = main_menu_pick_version(game_fixt_version);
                mouse_hide();
                if (version == -1) {
                    continue;
                }
                if ((version == 1) != game_fixt_version) {
                    switchVersion(version == 1, MAIN_MENU_NEW_GAME);
                    continue;
                }
            }

            // Coop: EXTRAS -- achievements, help and the update stay in there; the intro and the credits play.
            if (mainMenuRc == MAIN_MENU_EXTRAS) {
                mouse_show();
                int extra = main_menu_extras();
                mouse_hide();
                if (extra == -1) {
                    continue;
                }
                mainMenuRc = extra;
            }

            // Coop: the settings window, no restart: after a language change the menu is drawn again with its
            // labels in the new language; after a new window or interface size the game rebuilds at it.
            if (mainMenuRc == MAIN_MENU_OPTIONS) {
                mouse_show();
                int settings = main_menu_settings();
                mouse_hide();
                // A language with its own pictures (DATA_LANG) rebuilds in place too, so they change with the text.
                if (settings == 1 && game_language_art_installed()) {
                    settings = 3;
                }
                if (settings == 1 || settings == 3) {
                    main_menu_hide(false);
                    main_menu_destroy();
                    if ((settings == 3 && !main_rebuild(game_fixt_version)) || main_menu_create() != 0) {
                        done = true;
                    }
                    continue;
                }
                if (settings != 2) {
                    continue;
                }
                mainMenuRc = MAIN_MENU_INTRO;
            }

            // Coop: CO-OP on the main menu -- host (a new game or a save, after picking how friends connect) or
            // join. Hosting starts once the game is up and the co-op screen shows that way's steps.
            coopnet_set_pending_host(0);
            if (coopQuickContinue) {
                coopnet_set_pending_host(coopContinueHostType);
            }
            if (mainMenuRc == MAIN_MENU_COOP && !coopQuickJoin) {
                mouse_show();
                int coopChoice;
                int connection = 0;
                if (coopResumeChoice != -1) {
                    // Back from the switch to the Fallout picked for hosting.
                    coopChoice = coopResumeChoice;
                    connection = coopResumeConnection;
                    coopResumeChoice = -1;
                } else {
                    coopChoice = main_menu_coop();
                    if (coopChoice == 0 || coopChoice == 1) {
                        // Which Fallout the friends will play: asked every time, so nobody hosts the other one by accident.
                        int version = main_menu_coop_pick_version(game_fixt_version);
                        if (version == -1) {
                            mouse_hide();
                            continue;
                        }
                        connection = main_menu_coop_connection();
                        if (connection == -1) {
                            mouse_hide();
                            continue;
                        }
                        if ((version == 1) != game_fixt_version) {
                            FILE* fixtProbe = version == 1 ? compat_fopen("DATA_FIXT\\TEXT\\ENGLISH\\GAME\\MISC.MSG", "rb") : NULL;
                            if (version == 1 && fixtProbe == NULL) {
                                main_menu_no_fixt_data();
                                mouse_hide();
                                continue;
                            }
                            if (fixtProbe != NULL) {
                                fclose(fixtProbe);
                            }
                            mouse_hide();
                            coopResumeChoice = coopChoice;
                            coopResumeConnection = connection;
                            switchVersion(version == 1, MAIN_MENU_COOP);
                            continue;
                        }
                    }
                }
                mouse_hide();
                if (coopChoice == -1 || connection == -1) {
                    continue;
                }
                if (coopChoice == 3) {
                    // A server for the world it saved last time, and this PC joins it (the join screen, its address set).
                    if (!coopserver_world_exists()) {
                        mouse_show();
                        main_menu_no_server_world();
                        mouse_hide();
                        continue;
                    }
                    if (!coopserver_spawn_saved_world(29999)) {
                        continue;
                    }
                    coopnet_set_join_address("127.0.0.1");
                    coopChoice = 2;
                }
                if (coopChoice != 2) {
                    coopnet_set_pending_host(connection);
                    mainMenuRc = coopChoice == 0 ? MAIN_MENU_NEW_GAME : MAIN_MENU_LOAD_GAME;
                }
            }

            switch (mainMenuRc) {
            case MAIN_MENU_INTRO:
                main_menu_hide(true);
                gmovie_play(MOVIE_INTRO, GAME_MOVIE_PAUSE_MUSIC);
                break;
            case MAIN_MENU_NEW_GAME:
                // Coop: the start screen comes first: the difficulties, and Fixt's modes. Autotests skip the
                // screen (their keys would land in it); they set modes with "game_mode".
                if (!autotest_active() || game_mode_test_start_screen) {
                    mouse_show();
                    bool modesPicked = main_menu_game_modes();
                    mouse_hide();
                    if (!modesPicked) {
                        break;
                    }
                }
                main_menu_hide(true);
                main_menu_destroy();
                // Coop: a new co-op game starts like the game itself -- its opening movie first (any key, Space
                // too, skips it), then the character. Friends see it when they make their character to join.
                if (coopnet_host_pending() && !autotest_active()) {
                    gmovie_play(MOVIE_INTRO, GAME_MOVIE_PAUSE_MUSIC);
                }
                if (select_character() == 2) {
                    // Coop: a new game is a regular one (cheats ask again).
                    game_cheated = false;
                    cheats_reset();
                    improve_reset();
                    game_mode_apply_pending();
                    // Coop: the map first, so friends can join the new game (the co-op screen opens),
                    // then the Overseer's intro -- which every friend who joined sees too.
                    roll_set_seed(-1);
                    main_load_new(mainMap);
                    game_mode_new_game_started();
                    game_mode_track_start();
                    coopnet_new_game_lobby();
                    // Played over the loaded map: fade out of it, and back to the game's palette afterwards
                    // (without FADE_OUT the screen stays black once the movie ends or is skipped).
                    gmovie_play(MOVIE_OVRINTRO, GAME_MOVIE_FADE_IN | GAME_MOVIE_FADE_OUT | GAME_MOVIE_STOP_MUSIC);
                    // The map was loaded (and its music started) before the movie: redraw it all and start
                    // the music the movie stopped.
                    tile_refresh_display();
                    PlayCityMapMusic();
                    // Coop: game mode PICK THE WATER DEADLINE -- the player chooses now, right after the start.
                    if (game_mode_water_pick_pending()) {
                        mouse_show();
                        main_menu_water_deadline();
                        tile_refresh_display();
                    }
                    main_game_loop();
                    palette_fade_to(white_palette);
                    CoopRole endedRole = coopnet_get_role();
                    coopnet_end_session();

                    // NOTE: Uninline.
                    main_unload_new();

                    // NOTE: Uninline.
                    main_reset_system();

                    bool died = main_show_death_scene != 0;
                    if (main_show_death_scene != 0) {
                        main_death_scene();
                        main_show_death_scene = 0;
                    }
                    main_menu_create();
                    afterCoopGame(endedRole, died);
                    break;
                }

                main_menu_create();

                break;
            case MAIN_MENU_ARENA_TURBO:
            case MAIN_MENU_ARENA_CTB:
            case MAIN_MENU_ARENA_PVP_TURBO:
            case MAIN_MENU_ARENA_PVP_CTB:
            case MAIN_MENU_ARENA_KOTH_TURBO:
            case MAIN_MENU_ARENA_KOTH_CTB: {
                // Coop: EXTRAS > ARENA (arena.h): pick or make a character, then straight into the desert with a
                // pistol, a bot coming -- no start screen, no movies. The TEAM FIGHT hosts a co-op game there
                // (first how friends connect, as for CO-OP > HOST); friends join it as usual.
                const bool koth = mainMenuRc == MAIN_MENU_ARENA_KOTH_TURBO || mainMenuRc == MAIN_MENU_ARENA_KOTH_CTB;
                const bool pvp = koth || mainMenuRc == MAIN_MENU_ARENA_PVP_TURBO || mainMenuRc == MAIN_MENU_ARENA_PVP_CTB;
                const bool ctb = mainMenuRc == MAIN_MENU_ARENA_CTB || mainMenuRc == MAIN_MENU_ARENA_PVP_CTB || mainMenuRc == MAIN_MENU_ARENA_KOTH_CTB;
                if (pvp) {
                    mouse_show();
                    int connection = main_menu_coop_connection();
                    mouse_hide();
                    if (connection == -1) {
                        break;
                    }
                    coopnet_set_pending_host(connection);
                }
                main_menu_hide(true);
                main_menu_destroy();
                if (select_character() == 2) {
                    game_cheated = false;
                    cheats_reset();
                    improve_reset();
                    arena_begin(ctb ? ARENA_CTB : ARENA_TURBO, pvp, koth);
                    roll_set_seed(-1);
                    main_load_new(arena_map_name);
                    tile_refresh_display();
                    arena_map_ready();
                    if (pvp) {
                        coopnet_host_after_load();
                    }
                    main_game_loop();
                    arena_end();
                    palette_fade_to(white_palette);
                    coopnet_end_session();
                    main_unload_new();
                    main_reset_system();
                    if (main_show_death_scene != 0) {
                        main_death_scene();
                        main_show_death_scene = 0;
                    }
                }
                coopnet_set_pending_host(0);
                main_menu_create();
                break;
            }
            case MAIN_MENU_EDITOR: {
                // The map editor: first what to edit (a new empty map, one of yours, a game map), then a
                // stand-in player on it with editing on; its maps live in DATA\EDITOR, apart from the game's
                // maps and saves.
                mouse_show();
                int editorStart = main_menu_editor_start();
                mouse_hide();
                if (editorStart == -1) {
                    break;
                }
                main_menu_hide(true);
                main_menu_destroy();
                // The editor builds for the Fallout Fixt version (the world's new places, the aliens): it
                // runs on Fixt's data, the game rebuilding itself into it when needed.
                if (!game_fixt_version && !main_rebuild(true)) {
                    done = true;
                    break;
                }
                roll_set_seed(-1);
                main_load_new(mainMap);
                mapedit_begin_session(editorStart);
                main_game_loop();
                mapedit_end_session();
                palette_fade_to(white_palette);

                // NOTE: Uninline.
                main_unload_new();

                // NOTE: Uninline.
                main_reset_system();

                main_menu_create();

                break;
            }
            case MAIN_MENU_DEMO: {
                // The 1997 demo: the game rebuilds onto the demo's data (DEMO\), starts its own character on its
                // own map (Junktown, "Scrapheap"), and rebuilds back to the version the player came from.
                // Coop: alone, hosting it for friends, or joining a friend's demo.
                mouse_show();
                int demoMode = main_menu_demo_mode();
                mouse_hide();
                if (demoMode == -1) {
                    break;
                }
                bool cameFromFixt = game_fixt_version;
                main_menu_hide(true);
                main_menu_destroy();
                if (!main_rebuild(false, true)) {
                    done = true;
                    break;
                }
                char demoMap[] = "JUNKDEMO.MAP";
                bool playDemo = true;
                if (demoMode == 2) {
                    // A friend's demo: the join window (address, character); the demo's map is the stand-in until
                    // the host's arrives.
                    playDemo = coopnet_main_menu_join();
                }
                if (playDemo) {
                    roll_set_seed(-1);
                    proto_dude_init("premade\\demo.gcd");
                    main_load_new(demoMap);
                    if (demoMode == 1) {
                        coopnet_start_host(29999);
                    } else if (demoMode == 2) {
                        coopnet_main_menu_join_begin();
                    }
                    main_game_loop();
                    palette_fade_to(white_palette);
                    if (demoMode != 0) {
                        coopnet_end_session();
                    }
                }

                // NOTE: Uninline.
                main_unload_new();

                // NOTE: Uninline.
                main_reset_system();

                // Coop: the demo's hero died -- its death screen too, like the full game (the request was
                // left standing and showed up at the end of the next game instead).
                if (main_show_death_scene != 0) {
                    main_death_scene();
                    main_show_death_scene = 0;
                }

                if (!main_rebuild(cameFromFixt) || main_menu_create() != 0) {
                    debug_printf("\nCoop-rebuild: back from the demo FAILED\n");
                    done = true;
                }
                break;
            }
            case MAIN_MENU_COOP:
                // Coop: join a friend's game with a saved/new character,
                // straight from the main menu. The world that gets loaded is
                // only a stand-in until the host's own map arrives.
                main_menu_hide(true);
                main_menu_destroy();
                {
                    // After a game over, JOIN AGAIN: the same host and character, no join screen.
                    bool rejoin = coopQuickJoin;
                    coopQuickJoin = false;
                    if (rejoin ? coopnet_main_menu_rejoin() : coopnet_main_menu_join()) {
                        roll_set_seed(-1);
                        main_load_new(mainMap);
                        coopnet_main_menu_join_begin();
                        main_game_loop();
                        palette_fade_to(white_palette);
                        CoopRole endedRole = coopnet_get_role();
                        coopnet_end_session();

                        // NOTE: Uninline.
                        main_unload_new();

                        // NOTE: Uninline.
                        main_reset_system();

                        bool died = main_show_death_scene != 0;
                        if (main_show_death_scene != 0) {
                            main_death_scene();
                            main_show_death_scene = 0;
                        }
                        main_menu_create();
                        afterCoopGame(endedRole, died);
                        break;
                    }
                }

                main_menu_create();

                break;
            case MAIN_MENU_LOAD_GAME: {
                // Coop: with cheat saves around, which list first (regular or CHEAT SAVES).
                game_cheated = false;
                cheats_reset();
                bool quickContinue = coopQuickContinue;
                coopQuickContinue = false;
                if (!quickContinue && main_cheat_saves_exist()) {
                    mouse_show();
                    int list = main_menu_pick_save_list();
                    mouse_hide();
                    if (list == -1) {
                        break;
                    }
                    game_cheated = list == 1;
                }
                if (1) {
                    int win = win_add(0, 0, screenGetWidth(), screenGetHeight(), colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
                    main_menu_hide(true);
                    main_menu_destroy();
                    gsound_background_stop();

                    // NOTE: Uninline.
                    main_loadgame_new();

                    loadColorTable("color.pal");
                    palette_fade_to(cmap);
                    // After a game over, CONTINUE WITH FRIENDS: the newest save, no save list.
                    int loadGameRc = quickContinue ? ls_load_newest() : LoadGame(LOAD_SAVE_MODE_FROM_MAIN_MENU);
                    if (loadGameRc == -1) {
                        debug_printf("\n ** Error running LoadGame()! **\n");
                    } else if (loadGameRc != 0) {
                        win_delete(win);
                        win = -1;
                        // Coop: hosting picked on the main menu's CO-OP: it starts now, its steps on screen.
                        coopnet_host_after_load();
                        main_game_loop();
                    }
                    palette_fade_to(white_palette);
                    CoopRole endedRole = coopnet_get_role();
                    // The game ended (death, quit): leave the co-op session now. A client
                    // sitting in the death scene / main menu does not read the network,
                    // and the host used to freeze waiting for it.
                    coopnet_end_session();
                    if (win != -1) {
                        win_delete(win);
                    }

                    // NOTE: Uninline.
                    main_unload_new();

                    // NOTE: Uninline.
                    main_reset_system();

                    bool died = main_show_death_scene != 0;
                    if (main_show_death_scene != 0) {
                        main_death_scene();
                        main_show_death_scene = 0;
                    }
                    main_menu_create();
                    afterCoopGame(endedRole, died);
                }
                break;
            }
            case MAIN_MENU_TIMEOUT:
                debug_printf("Main menu timed-out\n");
                // FALLTHROUGH
            case MAIN_MENU_SCREENSAVER:
                main_selfrun_play();
                break;
            case MAIN_MENU_CREDITS:
                main_menu_hide(true);
                credits("credits.txt", -1, false);
                break;
            case MAIN_MENU_QUOTES:
                if (language_filter == 0) {
                    main_menu_hide(true);
                    credits("quotes.txt", -1, true);
                }
                break;
            case MAIN_MENU_EXIT:
            case -1:
                done = true;
                main_menu_hide(true);
                main_menu_destroy();
                gsound_background_stop();
                break;
            case MAIN_MENU_SELFRUN:
                main_selfrun_record();
                break;
            }
        }
    }

    // NOTE: Uninline.
    main_exit_system();

    autorun_mutex_destroy();

    return 0;
}

// 0x4728CC
static bool main_init_system(int argc, char** argv)
{
    if (game_init("FALLOUT", false, 0, 0, argc, argv) == -1) {
        return false;
    }

    // NOTE: Uninline.
    main_selfrun_init();

    return true;
}

// 0x472918
static int main_reset_system()
{
    game_reset();

    return 1;
}

// 0x472924
static void main_exit_system()
{
    gsound_background_stop();

    // NOTE: Uninline.
    main_selfrun_exit();

    game_exit();

    // TODO: Find a better place for this call.
    SDL_Quit();
}

// 0x472958
static int main_load_new(char* mapFileName)
{
    game_user_wants_to_quit = 0;
    main_show_death_scene = 0;
    obj_dude->flags &= ~OBJECT_FLAT;
    obj_turn_on(obj_dude, NULL);
    mouse_hide();

    int win = win_add(0, 0, screenGetWidth(), screenGetHeight(), colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    win_draw(win);

    loadColorTable("color.pal");
    palette_fade_to(cmap);
    map_init();
    gmouse_set_cursor(MOUSE_CURSOR_NONE);
    mouse_show();
    map_load(mapFileName);
    PlayCityMapMusic();
    palette_fade_to(white_palette);
    win_delete(win);
    loadColorTable("color.pal");
    palette_fade_to(cmap);
    return 0;
}

// 0x472A04
static int main_loadgame_new()
{
    game_user_wants_to_quit = 0;
    main_show_death_scene = 0;

    obj_dude->flags &= ~OBJECT_FLAT;

    obj_turn_on(obj_dude, NULL);
    mouse_hide();

    map_init();

    gmouse_set_cursor(MOUSE_CURSOR_NONE);
    mouse_show();

    return 0;
}

// 0x472A40
static void main_unload_new()
{
    obj_turn_off(obj_dude, NULL);
    map_exit();
}

// 0x472A54
static void main_game_loop()
{
    bool cursorWasHidden = mouse_hidden();
    if (cursorWasHidden) {
        mouse_show();
    }

    main_game_paused = 0;

    // The map editor starts with the world frozen (scripts off); Ctrl+E there turns them on.
    if (!mapedit_is_on()) {
        scr_enable();
    }

    while (game_user_wants_to_quit == 0) {
        sharedFpsLimiter.mark();

        int keyCode = get_input();
        game_handle_input(keyCode, false);
        arena_tick();
        coopfun_tick();

        coopnet_poll();
        ls_autosave_tick();
        // Coop: the shared world's copy for the friends, made at a quiet moment of the main loop.
        coopworld_main_tick();
        coopnet_main_tick();
        // Coop: a friend's conversation, in the background.
        gdialog_background_tick();
        gdialog_main_tick();
        coopserver_tick();

        // Coop (Improvements: highlight): Shift held outlines the items lying about.
        improve_item_highlight();

        scripts_check_state();

        map_check_state();

        if (main_game_paused != 0) {
            main_game_paused = 0;
        }

        bool coopClientMirror = coopnet_get_role() == CoopRole::Client && coopnet_is_connected();
        if (!coopClientMirror && (obj_dude->data.critter.combat.results & (DAM_DEAD | DAM_KNOCKED_OUT)) != 0) {
            // Coop: only ever meaningfully true on the host -- the client's
            // own obj_dude is a pure position mirror (see
            // coopnet_client_apply_position()'s comment) that nothing ever
            // damages locally, since combat() is gated to no-op for the
            // Client role. Tell the client before quitting, or its
            // connection would just go silent with no explanation.
            coopnet_notify_game_over(COOP_GAME_OVER_HOST_DIED);
            main_show_death_scene = 1;
            game_user_wants_to_quit = 2;
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    scr_disable();

    if (cursorWasHidden) {
        mouse_hide();
    }
}

// 0x472AE8
static bool main_selfrun_init()
{
    if (main_selfrun_list != NULL) {
        // NOTE: Uninline.
        main_selfrun_exit();
    }

    if (selfrun_get_list(&main_selfrun_list, &main_selfrun_count) != 0) {
        return false;
    }

    main_selfrun_index = 0;

    return true;
}

// 0x472B3C
static void main_selfrun_exit()
{
    if (main_selfrun_list != NULL) {
        selfrun_free_list(&main_selfrun_list);
    }

    main_selfrun_count = 0;
    main_selfrun_index = 0;
    main_selfrun_list = NULL;
}

// 0x472B68
static void main_selfrun_record()
{
    SelfrunData selfrunData;
    bool ready = false;

    char** fileList;
    int fileListLength = db_get_file_list("maps\\*.map", &fileList, NULL, 0);
    if (fileListLength != 0) {
        int selectedFileIndex = win_list_select("Select Map", fileList, fileListLength, 0, 80, 80, 0x10000 | 0x100 | 4);
        if (selectedFileIndex != -1) {
            // NOTE: It's size is likely 13 chars (on par with SelfrunData
            // fields), but due to the padding it takes 16 chars on stack.
            char recordingName[SELFRUN_RECORDING_FILE_NAME_LENGTH];
            recordingName[0] = '\0';
            if (win_get_str(recordingName, sizeof(recordingName) - 2, "Enter name for recording (8 characters max, no extension):", 100, 100) == 0) {
                memset(&selfrunData, 0, sizeof(selfrunData));
                if (selfrun_prep_recording(recordingName, fileList[selectedFileIndex], &selfrunData) == 0) {
                    ready = true;
                }
            }
        }
        db_free_file_list(&fileList, NULL);
    }

    if (ready) {
        main_menu_hide(true);
        main_menu_destroy();
        gsound_background_stop();
        roll_set_seed(0xBEEFFEED);

        // NOTE: Uninline.
        main_reset_system();

        proto_dude_init("premade\\combat.gcd");
        main_load_new(selfrunData.mapFileName);
        selfrun_recording_loop(&selfrunData);
        palette_fade_to(white_palette);

        // NOTE: Uninline.
        main_unload_new();

        // NOTE: Uninline.
        main_reset_system();

        main_menu_create();

        // NOTE: Uninline.
        main_selfrun_init();
    }
}

// 0x472CA0
static void main_selfrun_play()
{
    // A switch to pick selfrun vs. intro video for screensaver:
    // - `false` - will play next selfrun recording
    // - `true` - will play intro video
    //
    // This value will alternate on every attempt, even if there are no selfrun
    // recordings.
    //
    // 0x505A80
    static bool toggle = false;

    if (!toggle && main_selfrun_count > 0) {
        SelfrunData selfrunData;
        if (selfrun_prep_playback(main_selfrun_list[main_selfrun_index], &selfrunData) == 0) {
            main_menu_hide(true);
            main_menu_destroy();
            gsound_background_stop();
            roll_set_seed(0xBEEFFEED);

            // NOTE: Uninline.
            main_reset_system();

            proto_dude_init("premade\\combat.gcd");
            main_load_new(selfrunData.mapFileName);
            selfrun_playback_loop(&selfrunData);
            palette_fade_to(white_palette);

            // NOTE: Uninline.
            main_unload_new();

            // NOTE: Uninline.
            main_reset_system();

            main_menu_create();
        }

        main_selfrun_index++;
        if (main_selfrun_index >= main_selfrun_count) {
            main_selfrun_index = 0;
        }
    } else {
        main_menu_hide(true);
        gmovie_play(MOVIE_INTRO, GAME_MOVIE_PAUSE_MUSIC);
    }

    toggle = 1 - toggle;
}

// 0x472D90
static void main_death_scene()
{
    // 0x4725B0
    static const char* deathFileNameList[] = {
        "narrator\\nar_3",
        "narrator\\nar_4",
        "narrator\\nar_5",
        "narrator\\nar_6",
    };

    art_flush();
    cycle_disable();
    gmouse_set_cursor(MOUSE_CURSOR_NONE);

    bool oldCursorIsHidden = mouse_hidden();
    if (oldCursorIsHidden) {
        mouse_show();
    }

    int deathWindowX = (screenGetWidth() - DEATH_WINDOW_WIDTH) / 2;
    int deathWindowY = (screenGetHeight() - DEATH_WINDOW_HEIGHT) / 2;
    int win = win_add(deathWindowX,
        deathWindowY,
        DEATH_WINDOW_WIDTH,
        DEATH_WINDOW_HEIGHT,
        0,
        WINDOW_MOVE_ON_TOP);
    if (win != -1) {
        unsigned char* windowBuffer = win_get_buf(win);
        if (windowBuffer != NULL) {
            // DEATH.FRM
            CacheEntry* backgroundHandle;
            int fid = art_id(OBJ_TYPE_INTERFACE, 309, 0, 0, 0);
            unsigned char* background = art_ptr_lock_data(fid, 0, 0, &backgroundHandle);
            if (background != NULL) {
                while (mouse_get_buttons() != 0) {
                    sharedFpsLimiter.mark();

                    get_input();

                    renderPresent();
                    sharedFpsLimiter.throttle();
                }

                kb_clear();
                flush_input_buffer();

                buf_to_buf(background,
                    DEATH_WINDOW_WIDTH,
                    DEATH_WINDOW_HEIGHT,
                    DEATH_WINDOW_WIDTH,
                    windowBuffer,
                    DEATH_WINDOW_WIDTH);
                art_ptr_unlock(backgroundHandle);

                win_draw(win);

                loadColorTable("art\\intrface\\death.pal");
                palette_fade_to(cmap);

                int deathFileNameIndex = roll_random(1, sizeof(deathFileNameList) / sizeof(*deathFileNameList)) - 1;

                main_death_voiceover_done = false;
                gsound_speech_callback_set(main_death_voiceover_callback);

                unsigned int delay;
                if (gsound_speech_play(deathFileNameList[deathFileNameIndex], 10, 14, 15) == -1) {
                    delay = 3000;
                } else {
                    delay = UINT_MAX;
                }

                gsound_speech_play_preloaded();

                unsigned int time = get_time();
                int keyCode;
                do {
                    sharedFpsLimiter.mark();

                    keyCode = get_input();
                    if (keyCode != -1) {
                        break;
                    }

                    if (main_death_voiceover_done) {
                        break;
                    }

                    renderPresent();
                    sharedFpsLimiter.throttle();
                } while (elapsed_time(time) < delay);

                gsound_speech_callback_set(NULL);

                gsound_speech_stop();

                while (mouse_get_buttons() != 0) {
                    sharedFpsLimiter.mark();

                    get_input();

                    renderPresent();
                    sharedFpsLimiter.throttle();
                }

                if (keyCode == -1) {
                    pause_for_tocks(500);
                }

                palette_fade_to(black_palette);
                loadColorTable("color.pal");
            }
        }

        win_delete(win);
    }

    if (oldCursorIsHidden) {
        mouse_hide();
    }

    gmouse_set_cursor(MOUSE_CURSOR_ARROW);

    cycle_enable();
}

// 0x472F68
static void main_death_voiceover_callback()
{
    main_death_voiceover_done = true;
}

} // namespace fallout
