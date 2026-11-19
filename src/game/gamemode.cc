#include "game/gamemode.h"

#include <string.h>

#include "game/game.h"
#include "game/game_vars.h"
#include "plib/gnw/debug.h"

namespace fallout {

// Fixt's "no deadline" (VAULT_WATER_DISABLED: the variable's 64000).
static const int kNoDeadline = 64000;
static const int kDefaultWater = 150;

bool game_mode_test_start_screen = false;
static bool mode_hardcore = false;
static bool mode_survival = false;
static int mode_water = kDefaultWater;

static bool pending_set = false;
static bool pending_hardcore = false;
static bool pending_survival = false;
static int pending_water = kDefaultWater;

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

void game_mode_set_pending(bool hardcore, bool survival, int waterDays)
{
    pending_set = true;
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
    mode_water = pending_water;
    debug_printf("\nCoop-modes: hardcore %d, survival %d, water %d days\n", mode_hardcore ? 1 : 0, mode_survival ? 1 : 0, mode_water);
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
    } else if (strcmp(name, "water") == 0) {
        mode_water = value;
    } else if (strcmp(name, "start_screen") == 0) {
        // Autotest: show the start screen anyway (tests skip it).
        game_mode_test_start_screen = value != 0;
    } else if (strcmp(name, "pick_water") == 0) {
        // As the GAME MODES screen with PICK THE WATER DEADLINE on: the next new game asks.
        game_mode_set_pending(false, false, value != 0 ? -1 : kDefaultWater);
    }
}

void game_mode_reset()
{
    mode_hardcore = false;
    mode_survival = false;
    mode_water = kDefaultWater;
}

void game_mode_save(FILE* file)
{
    fprintf(file, "mode_hardcore %d\nmode_survival %d\nmode_water %d\n", mode_hardcore ? 1 : 0, mode_survival ? 1 : 0, mode_water);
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
    if (strcmp(word, "mode_water") == 0) {
        if (fscanf(file, "%d", &value) == 1) mode_water = value;
        return true;
    }
    return false;
}

} // namespace fallout
