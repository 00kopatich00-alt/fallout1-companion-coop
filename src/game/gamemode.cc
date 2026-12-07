#include "game/gamemode.h"
#include "game/anim.h"
#include "game/art.h"
#include "game/object.h"
#include "game/proto.h"
#include "game/coopcontent.h"
#include "game/coopnet.h"

#include <string.h>

#include "game/game.h"
#include "game/gconfig.h"
#include "game/game_vars.h"
#include "game/mapedit.h"
#include "plib/gnw/debug.h"

namespace fallout {

// Fixt's "no deadline" (VAULT_WATER_DISABLED: the variable's 64000).
static const int kNoDeadline = 64000;
static const int kDefaultWater = 150;

bool game_mode_test_start_screen = false;
static bool mode_hardcore = false;
static bool mode_survival = false;
static bool mode_ctb = false;
static int mode_water = kDefaultWater;
static bool mode_my_maps = false;
static int mode_kept = 0;
static int mode_hero[2] = { 0, 0 };
static bool mode_hero_known = false;

int game_mode_hero_look_count(int gender)
{
    return gender == 0 ? 4 : 2;
}

static void game_mode_hero_from_config()
{
    config_get_value(&game_config, "improvements", "hero_male", &mode_hero[0]);
    config_get_value(&game_config, "improvements", "hero_female", &mode_hero[1]);
    for (int gender = 0; gender < 2; gender++) {
        if (mode_hero[gender] < 0 || mode_hero[gender] >= game_mode_hero_look_count(gender)) {
            mode_hero[gender] = 0;
        }
    }
    mode_hero_known = true;
}

int game_mode_hero_look(int gender)
{
    if (!mode_hero_known) {
        game_mode_hero_from_config();
    }
    return gender == 0 || gender == 1 ? mode_hero[gender] : 0;
}

void game_mode_set_hero_look(int gender, int look)
{
    if (gender != 0 && gender != 1) {
        return;
    }
    game_mode_hero_look(gender);
    int count = game_mode_hero_look_count(gender);
    mode_hero[gender] = ((look % count) + count) % count;
    // The next new game starts with it too.
    config_set_value(&game_config, "improvements", gender == 0 ? "hero_male" : "hero_female", mode_hero[gender]);
    gconfig_save();
    game_mode_hero_refresh();
    debug_printf("\nCoop-modes: hero look %s %d\n", gender == 0 ? "male" : "female", mode_hero[gender]);
}

bool game_mode_looks_anywhere = false;

int game_mode_hero_art(int index, int gender, int look)
{
    if (!game_fixt_version && !game_mode_looks_anywhere) {
        return index;
    }
    if (look < 0) {
        look = game_mode_hero_look(gender);
    }
    return art_hero_look_index(index, gender, look);
}

void game_mode_hero_refresh()
{
    if (obj_dude == NULL) {
        return;
    }
    // An animation already under way keeps the body it began with and puts it back when it ends: ended first.
    register_clear_forced(obj_dude);
    proto_dude_update_gender();
    coopnet_refresh_look(obj_dude);
}

const char* game_mode_hero_look_name(int gender, int look)
{
    static const char* const male[][2] = { { "STANDARD", "\xCE\xC1\xDB\xD7\xCD\xC0\xDF" }, { "LONG HAIR", "\xC4\xCB\xC8\xCD\xCD\xDB\xC5 \xC2\xCE\xCB\xCE\xD1\xDB" },
        { "BALD", "\xCB\xDB\xD1\xDB\xC9" }, { "DARK SKIN", "\xD2\xC5\xCC\xCD\xC0\xDF \xCA\xCE\xC6\xC0" } };
    static const char* const female[][2] = { { "STANDARD", "\xCE\xC1\xDB\xD7\xCD\xC0\xDF" }, { "PUNK", "\xCF\xC0\xCD\xCA" } };
    char* language = NULL;
    bool russian = config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language) && language != NULL
        && (language[0] == 'r' || language[0] == 'R');
    if (gender == 0 && look >= 0 && look < 4) {
        return male[look][russian ? 1 : 0];
    }
    if (gender == 1 && look >= 0 && look < 2) {
        return female[look][russian ? 1 : 0];
    }
    return "?";
}

static bool pending_set = false;
static bool pending_hardcore = false;
static bool pending_survival = false;
static bool pending_ctb = false;
static int pending_water = kDefaultWater;
static bool pending_my_maps = false;

static bool game_mode_allowed()
{
    // The mod's extras are Fallout Fixt's (the Original plays as it was); the autotest switches them on too.
    return game_fixt_version || game_test_extras;
}

bool game_mode_hardcore()
{
    return mode_hardcore && game_mode_allowed();
}

bool game_mode_survival()
{
    return mode_survival && game_mode_allowed();
}

bool game_mode_ctb()
{
    return mode_ctb && game_mode_allowed();
}

void game_mode_set_pending_ctb(bool ctb)
{
    pending_ctb = ctb;
}

bool game_mode_my_maps()
{
    return mode_my_maps && game_mode_allowed();
}

bool game_user_content()
{
    // A friend in someone's game plays with the host's content (if the host shares it), never its own.
    if (coopnet_get_role() == CoopRole::Client) {
        return coopcontent_active();
    }
    return mapedit_in_session() || game_mode_my_maps() || coopcontent_active();
}

void game_mode_set_my_maps(bool on)
{
    mode_my_maps = on;
}

int game_mode_water_days()
{
    return mode_water;
}

bool game_mode_water_pick_pending()
{
    return mode_water < 0 && game_mode_allowed();
}

void game_mode_set_water_now(int days)
{
    mode_water = days;
    game_set_global_var(GVAR_VAULT_WATER, days <= 0 ? kNoDeadline : days);
    debug_printf("\nCoop-modes: the player picked %d days of water for Vault 13\n", days);
}

void game_mode_set_pending(bool hardcore, bool survival, int waterDays, bool myMaps)
{
    pending_set = true;
    pending_my_maps = myMaps;
    pending_hardcore = hardcore;
    pending_survival = survival;
    pending_water = waterDays;
}

void game_mode_apply_pending()
{
    if (!pending_set) {
        return;
    }
    pending_set = false;
    mode_hardcore = pending_hardcore;
    mode_survival = pending_survival;
    mode_ctb = pending_ctb;
    mode_water = pending_water;
    mode_my_maps = pending_my_maps;
    debug_printf("\nCoop-modes: hardcore %d, survival %d, water %d days, my maps %d, continuous turns %d\n", mode_hardcore ? 1 : 0, mode_survival ? 1 : 0, mode_water, mode_my_maps ? 1 : 0, mode_ctb ? 1 : 0);
}

void game_mode_new_game_started()
{
    if (!game_mode_allowed() || mode_water == kDefaultWater || mode_water < 0) {
        return;
    }
    game_set_global_var(GVAR_VAULT_WATER, mode_water <= 0 ? kNoDeadline : mode_water);
    debug_printf("\nCoop-modes: Vault 13's water lasts %d days\n", mode_water);
}

void game_mode_set(const char* name, int value)
{
    if (strcmp(name, "hardcore") == 0) {
        mode_hardcore = value != 0;
    } else if (strcmp(name, "survival") == 0) {
        mode_survival = value != 0;
    } else if (strcmp(name, "ctb") == 0) {
        mode_ctb = value != 0;
    } else if (strcmp(name, "water") == 0) {
        mode_water = value;
    } else if (strcmp(name, "my_maps") == 0) {
        mode_my_maps = value != 0;
    } else if (strcmp(name, "start_screen") == 0) {
        // Autotest: show the start screen anyway (tests skip it).
        game_mode_test_start_screen = value != 0;
    } else if (strcmp(name, "pick_water") == 0) {
        // As the GAME MODES screen with PICK THE WATER DEADLINE on: the next new game asks.
        game_mode_set_pending(false, false, value != 0 ? -1 : kDefaultWater, false);
    }
}

static bool game_mode_hard_now()
{
    int gameDifficulty = GAME_DIFFICULTY_NORMAL;
    int combatDifficulty = COMBAT_DIFFICULTY_NORMAL;
    config_get_value(&game_config, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_GAME_DIFFICULTY_KEY, &gameDifficulty);
    config_get_value(&game_config, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_DIFFICULTY_KEY, &combatDifficulty);
    return gameDifficulty == GAME_DIFFICULTY_HARD && combatDifficulty == COMBAT_DIFFICULTY_HARD;
}

static bool game_mode_permadeath_now()
{
    return game_improvement("coop_permadeath", false);
}

void game_mode_track_start()
{
    mode_kept = 0;
    if (game_mode_hard_now()) {
        mode_kept |= GAME_MODE_KEPT_HARD;
    }
    if (game_mode_permadeath_now()) {
        mode_kept |= GAME_MODE_KEPT_PERMADEATH;
    }
    debug_printf("\nCoop-modes: kept from the start: hard %d, permadeath %d\n", (mode_kept & GAME_MODE_KEPT_HARD) != 0 ? 1 : 0,
        (mode_kept & GAME_MODE_KEPT_PERMADEATH) != 0 ? 1 : 0);
}

void game_mode_track_check()
{
    // A friend's game plays under the host's settings; only the game that runs the world keeps count.
    if (mode_kept == 0 || coopnet_get_role() == CoopRole::Client) {
        return;
    }
    if ((mode_kept & GAME_MODE_KEPT_HARD) != 0 && !game_mode_hard_now()) {
        mode_kept &= ~GAME_MODE_KEPT_HARD;
        debug_printf("\nCoop-modes: the difficulty went below Hard -- no Hard ending for this playthrough\n");
    }
    if ((mode_kept & GAME_MODE_KEPT_PERMADEATH) != 0 && !game_mode_permadeath_now()) {
        mode_kept &= ~GAME_MODE_KEPT_PERMADEATH;
        debug_printf("\nCoop-modes: permadeath was turned off -- no permadeath ending for this playthrough\n");
    }
}

int game_mode_kept()
{
    return mode_kept;
}

void game_mode_reset()
{
    mode_kept = 0;
    // A new game, or a save from before looks were kept: the last look picked.
    game_mode_hero_from_config();
    mode_hardcore = false;
    mode_survival = false;
    mode_ctb = false;
    mode_water = kDefaultWater;
    mode_my_maps = false;
}

void game_mode_save(FILE* file)
{
    fprintf(file, "mode_hardcore %d\nmode_survival %d\nmode_water %d\nmode_my_maps %d\n", mode_hardcore ? 1 : 0, mode_survival ? 1 : 0, mode_water, mode_my_maps ? 1 : 0);
    fprintf(file, "mode_ctb %d\n", mode_ctb ? 1 : 0);
    fprintf(file, "mode_kept %d\n", mode_kept);
    fprintf(file, "hero_looks %d %d\n", game_mode_hero_look(0), game_mode_hero_look(1));
}

bool game_mode_load_word(const char* word, FILE* file)
{
    int value = 0;
    if (strcmp(word, "mode_hardcore") == 0) {
        if (fscanf(file, "%d", &value) == 1) mode_hardcore = value != 0;
        return true;
    }
    if (strcmp(word, "mode_survival") == 0) {
        if (fscanf(file, "%d", &value) == 1) mode_survival = value != 0;
        return true;
    }
    if (strcmp(word, "mode_my_maps") == 0) {
        if (fscanf(file, "%d", &value) == 1) mode_my_maps = value != 0;
        return true;
    }
    if (strcmp(word, "hero_looks") == 0) {
        int male = 0;
        int female = 0;
        if (fscanf(file, "%d %d", &male, &female) == 2) {
            mode_hero[0] = male >= 0 && male < game_mode_hero_look_count(0) ? male : 0;
            mode_hero[1] = female >= 0 && female < game_mode_hero_look_count(1) ? female : 0;
            mode_hero_known = true;
        }
        return true;
    }
    if (strcmp(word, "mode_ctb") == 0) {
        if (fscanf(file, "%d", &value) == 1) mode_ctb = value != 0;
        return true;
    }
    if (strcmp(word, "mode_kept") == 0) {
        if (fscanf(file, "%d", &value) == 1) mode_kept = value;
        return true;
    }
    if (strcmp(word, "mode_water") == 0) {
        if (fscanf(file, "%d", &value) == 1) mode_water = value;
        return true;
    }
    return false;
}

} // namespace fallout
