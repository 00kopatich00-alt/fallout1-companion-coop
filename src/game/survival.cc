#include "game/survival.h"

#include <stdio.h>
#include <string.h>

#include "game/coopnet.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/game.h"
#include "game/gamemode.h"
#include "game/gconfig.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/map.h"
#include "game/mapedit.h"
#include "game/object.h"
#include "game/protinst.h"
#include "game/scripts.h"
#include "game/stat.h"
#include "game/worldmap.h"
#include "platform_compat.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"

namespace fallout {

// Improvements > SURVIVAL (Fallout Fixt, off unless switched on): hunger and thirst, a mild take on
// Fallout: New Vegas' Hardcore needs. Each goes 0..1000 with game time; from 500 it costs S.P.E.C.I.A.L.
// points (thirst: Perception and Endurance, hunger: Strength and Agility), never more than -3, and it
// never kills. Any town has water: entering one quenches thirst and fills the water flasks carried;
// thirst rises only in the wasteland and on the road. Hunger rises everywhere, slowly; any food or
// drink in the game lowers it. Every player has their own: the host (or the single player) and, in
// co-op, every friend's character (kept on the host, which tells that friend its messages).

#define SURVIVAL_MAX 1000
// Per game hour: thirst about 5 days from nothing to the first penalty on the road, hunger about 10.
#define SURVIVAL_THIRST_PER_HOUR 4
#define SURVIVAL_HUNGER_PER_HOUR 2

#define PID_WATER_FLASK 126
#define PID_WATER_FLASK_EMPTY 253
#define PID_BOX_OF_NOODLES 226

// Slot 0: the player here (obj_dude); 1 + seat: that friend's character (host only).
#define SURVIVAL_SLOTS (1 + COOP_MAX_FRIENDS)

struct SurvivalNeeds {
    int hunger;
    int thirst;
};

static SurvivalNeeds survival_needs[SURVIVAL_SLOTS];
// The game time the needs were last brought up to date (0: not yet in this game).
static unsigned int survival_last_time = 0;
static unsigned int survival_last_reminder = 0;
static unsigned int survival_last_check = 0;
static bool survival_tick_added = false;

struct SurvivalFood {
    int pid;
    int hunger; // how much it lowers hunger
    int thirst; // and thirst
};

static const SurvivalFood survival_foods[] = {
    { 71, 150, 50 }, // irradiated fruit
    { 81, 250, 0 }, // iguana-on-a-stick
    { 103, 250, 0 }, // meat-on-a-stick
    { 106, 50, 250 }, // Nuka-Cola
    { 124, 50, 200 }, // beer
    { 125, 0, 100 }, // booze
    { PID_BOX_OF_NOODLES, 300, 0 },
    { 247, 150, 0 }, // rat meat
    { 248, 350, 0 }, // brahmin meat
    { 249, 250, 0 }, // dog meat
    { 250, 200, 0 }, // ghoul meat
    { 251, 500, 0 }, // deathclaw meat
    { 252, 150, 0 }, // mantis chunks
    { 255, 200, 0 }, // mutated meat
};

static bool survival_russian()
{
    char* language;
    return config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language)
        && compat_stricmp(language, "russian") == 0;
}

static Object* survival_who(int slot)
{
    return slot == 0 ? obj_dude : coopnet_host_seat_character(slot - 1);
}

static int survival_slot_of(Object* critter)
{
    if (critter == NULL) {
        return -1;
    }
    for (int slot = 0; slot < SURVIVAL_SLOTS; slot++) {
        if (survival_who(slot) == critter) {
            return slot;
        }
    }
    return -1;
}

// The message goes to that player: the box here, or that friend's screen.
static void survival_say(int slot, const char* english, const char* russian)
{
    char text[200];
    snprintf(text, sizeof(text), "%s", survival_russian() ? russian : english);
    if (slot == 0) {
        display_print(text);
    } else {
        coopnet_host_tell_client(survival_who(slot), text);
    }
}

bool survival_enabled()
{
    return game_mode_survival() && coopnet_get_role() != CoopRole::Client && !mapedit_in_session();
}

// 0 fine, 1 a warning, 2..4 the penalty stages (-1..-3).
static int survival_stage(int value)
{
    if (value >= 1000) {
        return 4;
    }
    if (value >= 750) {
        return 3;
    }
    if (value >= 500) {
        return 2;
    }
    if (value >= 250) {
        return 1;
    }
    return 0;
}

static void survival_say_thirst(int slot, int stage)
{
    switch (stage) {
    case 1:
        survival_say(slot, "You are getting thirsty. Find water - any town has some.", "\xC2\xE0\xEC \xF5\xEE\xF7\xE5\xF2\xF1\xFF \xEF\xE8\xF2\xFC. \xCD\xE0\xE9\xE4\xE8\xF2\xE5 \xE2\xEE\xE4\xF3 - \xEE\xED\xE0 \xE5\xF1\xF2\xFC \xE2 \xEB\xFE\xE1\xEE\xEC \xE3\xEE\xF0\xEE\xE4\xE5.");
        break;
    case 2:
        survival_say(slot, "You are thirsty (-1 Perception, -1 Endurance).", "\xC2\xE0\xF1 \xEC\xF3\xF7\xE0\xE5\xF2 \xE6\xE0\xE6\xE4\xE0 (-1 \xC2\xEE\xF1\xEF\xF0\xE8\xFF\xF2\xE8\xE5, -1 \xC2\xFB\xED\xEE\xF1\xEB\xE8\xE2\xEE\xF1\xF2\xFC).");
        break;
    case 3:
        survival_say(slot, "You are very thirsty (-2 Perception, -2 Endurance).", "\xC2\xE0\xF1 \xF1\xE8\xEB\xFC\xED\xEE \xEC\xF3\xF7\xE0\xE5\xF2 \xE6\xE0\xE6\xE4\xE0 (-2 \xC2\xEE\xF1\xEF\xF0\xE8\xFF\xF2\xE8\xE5, -2 \xC2\xFB\xED\xEE\xF1\xEB\xE8\xE2\xEE\xF1\xF2\xFC).");
        break;
    case 4:
        survival_say(slot, "You are badly dehydrated (-3 Perception, -3 Endurance).", "\xD3 \xE2\xE0\xF1 \xF1\xE8\xEB\xFC\xED\xEE\xE5 \xEE\xE1\xE5\xE7\xE2\xEE\xE6\xE8\xE2\xE0\xED\xE8\xE5 (-3 \xC2\xEE\xF1\xEF\xF0\xE8\xFF\xF2\xE8\xE5, -3 \xC2\xFB\xED\xEE\xF1\xEB\xE8\xE2\xEE\xF1\xF2\xFC).");
        break;
    }
}

static void survival_say_hunger(int slot, int stage)
{
    switch (stage) {
    case 1:
        survival_say(slot, "You are getting hungry.", "\xC2\xFB \xEF\xF0\xEE\xE3\xEE\xEB\xEE\xE4\xE0\xEB\xE8\xF1\xFC.");
        break;
    case 2:
        survival_say(slot, "You are hungry (-1 Strength, -1 Agility).", "\xC2\xFB \xE3\xEE\xEB\xEE\xE4\xED\xFB (-1 \xD1\xE8\xEB\xE0, -1 \xCB\xEE\xE2\xEA\xEE\xF1\xF2\xFC).");
        break;
    case 3:
        survival_say(slot, "You are very hungry (-2 Strength, -2 Agility).", "\xC2\xFB \xEE\xF7\xE5\xED\xFC \xE3\xEE\xEB\xEE\xE4\xED\xFB (-2 \xD1\xE8\xEB\xE0, -2 \xCB\xEE\xE2\xEA\xEE\xF1\xF2\xFC).");
        break;
    case 4:
        survival_say(slot, "You are starving (-3 Strength, -3 Agility).", "\xC2\xFB \xE8\xF1\xF2\xEE\xF9\xE5\xED\xFB \xEE\xF2 \xE3\xEE\xEB\xEE\xE4\xE0 (-3 \xD1\xE8\xEB\xE0, -3 \xCB\xEE\xE2\xEA\xEE\xF1\xF2\xFC).");
        break;
    }
}

static void survival_set(int slot, int hunger, int thirst)
{
    hunger = hunger < 0 ? 0 : (hunger > SURVIVAL_MAX ? SURVIVAL_MAX : hunger);
    thirst = thirst < 0 ? 0 : (thirst > SURVIVAL_MAX ? SURVIVAL_MAX : thirst);
    SurvivalNeeds& needs = survival_needs[slot];
    int oldHunger = survival_stage(needs.hunger);
    int oldThirst = survival_stage(needs.thirst);
    needs.hunger = hunger;
    needs.thirst = thirst;
    int newHunger = survival_stage(hunger);
    int newThirst = survival_stage(thirst);
    if (newThirst > oldThirst) {
        survival_say_thirst(slot, newThirst);
    } else if (newThirst < oldThirst && newThirst == 0) {
        survival_say(slot, "You have quenched your thirst.", "\xC2\xFB \xF3\xF2\xEE\xEB\xE8\xEB\xE8 \xE6\xE0\xE6\xE4\xF3.");
    }
    if (newHunger > oldHunger) {
        survival_say_hunger(slot, newHunger);
    } else if (newHunger < oldHunger && newHunger == 0) {
        survival_say(slot, "You are no longer hungry.", "\xC2\xFB \xE1\xEE\xEB\xFC\xF8\xE5 \xED\xE5 \xE3\xEE\xEB\xEE\xE4\xED\xFB.");
    }
    if (newThirst != oldThirst || newHunger != oldHunger) {
        // The penalties change the character's derived numbers too.
        Object* who = survival_who(slot);
        if (who != NULL) {
            stat_recalc_derived(who);
        }
    }
}

// A town: there is water (the wells, pumps and bars of every inhabited place).
static bool survival_in_town()
{
    if (world_map_screen_open() || map_is_own()) {
        return false;
    }
    switch (xlate_mapidx_to_town(map_get_index_number())) {
    case TOWN_VAULT_13:
    case TOWN_SHADY_SANDS:
    case TOWN_JUNKTOWN:
    case TOWN_RAIDERS:
    case TOWN_NECROPOLIS:
    case TOWN_THE_HUB:
    case TOWN_BROTHERHOOD:
    case TOWN_BONEYARD:
    case TOWN_CATHEDRAL:
        return true;
    }
    return false;
}

// One of something carried by the player is used up: the stack gets smaller, the last one is destroyed.
static void survival_use_up(Object* owner, Object* item)
{
    int quantity = item_count(owner, item);
    if (item_remove_mult(owner, item, 1) != 0) {
        return;
    }
    if (quantity <= 1) {
        obj_connect(item, owner->tile, owner->elevation, NULL);
        obj_destroy(item);
    }
}

static void survival_give(Object* owner, int pid, int quantity)
{
    Object* item;
    if (quantity <= 0 || obj_pid_new(&item, pid) == -1) {
        return;
    }
    if (item_add_force(owner, item, quantity) == 0) {
        obj_disconnect(item, NULL);
    } else {
        obj_erase_object(item, NULL);
    }
}

// Needs that get serious are met from the bag by themselves: a full water flask, a box of noodles
// (things the game itself has no "use" for).
static void survival_use_carried(int slot)
{
    Object* who = survival_who(slot);
    SurvivalNeeds& needs = survival_needs[slot];
    if (needs.thirst >= 500) {
        Object* flask = inven_pid_is_carried_ptr(who, PID_WATER_FLASK);
        if (flask != NULL) {
            survival_use_up(who, flask);
            survival_give(who, PID_WATER_FLASK_EMPTY, 1);
            survival_say(slot, "You drink from your water flask.", "\xC2\xFB \xEF\xFC\xE5\xF2\xE5 \xE8\xE7 \xF4\xEB\xFF\xE3\xE8.");
            survival_set(slot, needs.hunger, needs.thirst - 500);
        }
    }
    if (needs.hunger >= 500) {
        Object* noodles = inven_pid_is_carried_ptr(who, PID_BOX_OF_NOODLES);
        if (noodles != NULL) {
            survival_use_up(who, noodles);
            survival_say(slot, "You eat a box of noodles.", "\xC2\xFB \xF1\xFA\xE5\xE4\xE0\xE5\xF2\xE5 \xEA\xEE\xF0\xEE\xE1\xEA\xF3 \xEB\xE0\xEF\xF8\xE8.");
            survival_set(slot, needs.hunger - 300, needs.thirst);
        }
    }
}

// Brings the needs up to now. `inTown`: where the time since the last update was spent.
static void survival_update(bool inTown)
{
    unsigned int now = game_time();
    if (survival_last_time == 0 || now < survival_last_time) {
        survival_last_time = now;
        return;
    }
    unsigned int elapsed = now - survival_last_time;
    // Whole minutes of game time only: nothing is lost between frequent updates.
    unsigned int hours100 = elapsed * 100 / GAME_TIME_TICKS_PER_HOUR;
    if (hours100 < 25) {
        return;
    }
    survival_last_time += hours100 * GAME_TIME_TICKS_PER_HOUR / 100;
    bool remind = now - survival_last_reminder > 8 * GAME_TIME_TICKS_PER_HOUR;
    if (remind) {
        survival_last_reminder = now;
    }
    for (int slot = 0; slot < SURVIVAL_SLOTS; slot++) {
        Object* who = survival_who(slot);
        if (who == NULL || critter_is_dead(who)) {
            continue;
        }
        SurvivalNeeds& needs = survival_needs[slot];
        int hunger = needs.hunger + static_cast<int>(hours100 * SURVIVAL_HUNGER_PER_HOUR / 100);
        int thirst = inTown ? 0 : needs.thirst + static_cast<int>(hours100 * SURVIVAL_THIRST_PER_HOUR / 100);
        survival_set(slot, hunger, thirst);
        survival_use_carried(slot);

        // Every 8 game hours spent with a penalty: a reminder.
        if (remind) {
            if (survival_stage(needs.thirst) >= 2) {
                survival_say_thirst(slot, survival_stage(needs.thirst));
            }
            if (survival_stage(needs.hunger) >= 2) {
                survival_say_hunger(slot, survival_stage(needs.hunger));
            }
        }
    }
}

static void survival_tick()
{
    unsigned int now = get_time();
    if (now - survival_last_check < 1000) {
        return;
    }
    survival_last_check = now;
    if (obj_dude == NULL || map_data.name[0] == '\0' || obj_dude->tile == -1 || !survival_enabled()) {
        survival_last_time = 0;
        return;
    }
    survival_update(survival_in_town());
}

void survival_init()
{
    if (!survival_tick_added) {
        add_bk_process(survival_tick);
        survival_tick_added = true;
    }
}

void survival_reset()
{
    memset(survival_needs, 0, sizeof(survival_needs));
    survival_last_time = 0;
    survival_last_reminder = 0;
}

void survival_map_leaving()
{
    if (survival_enabled() && obj_dude != NULL && survival_last_time != 0) {
        // The time since the last update was spent on the road (or a step between two maps of one town).
        survival_update(false);
    }
}

void survival_map_entered()
{
    if (!survival_enabled() || obj_dude == NULL) {
        return;
    }
    survival_last_time = game_time();
    if (!survival_in_town()) {
        return;
    }
    for (int slot = 0; slot < SURVIVAL_SLOTS; slot++) {
        Object* who = survival_who(slot);
        if (who == NULL || critter_is_dead(who)) {
            continue;
        }
        survival_set(slot, survival_needs[slot].hunger, 0);
        int empty = inven_pid_quantity_carried(who, PID_WATER_FLASK_EMPTY);
        if (empty > 0) {
            Object* flask = inven_pid_is_carried_ptr(who, PID_WATER_FLASK_EMPTY);
            if (flask != NULL && item_remove_mult(who, flask, empty) == 0) {
                obj_connect(flask, who->tile, who->elevation, NULL);
                obj_destroy(flask);
                survival_give(who, PID_WATER_FLASK, empty);
                survival_say(slot, "You fill your water flasks.", "\xC2\xFB \xED\xE0\xEF\xEE\xEB\xED\xFF\xE5\xF2\xE5 \xF4\xEB\xFF\xE3\xE8 \xE2\xEE\xE4\xEE\xE9.");
            }
        }
    }
}

void survival_consumed(Object* critter, int pid)
{
    int slot = survival_slot_of(critter);
    if (slot < 0 || !survival_enabled()) {
        return;
    }
    for (const SurvivalFood& food : survival_foods) {
        if (food.pid == pid) {
            survival_set(slot, survival_needs[slot].hunger - food.hunger, survival_needs[slot].thirst - food.thirst);
            return;
        }
    }
}

int survival_penalty(Object* critter, int stat)
{
    if (stat != STAT_PERCEPTION && stat != STAT_ENDURANCE && stat != STAT_STRENGTH && stat != STAT_AGILITY) {
        return 0;
    }
    if (critter == NULL || !survival_enabled()) {
        return 0;
    }
    int slot = survival_slot_of(critter);
    if (slot < 0) {
        return 0;
    }
    int value = stat == STAT_PERCEPTION || stat == STAT_ENDURANCE
        ? survival_stage(survival_needs[slot].thirst)
        : survival_stage(survival_needs[slot].hunger);
    return value >= 2 ? value - 1 : 0;
}

int survival_hunger_value(int slot)
{
    return slot >= 0 && slot < SURVIVAL_SLOTS ? survival_needs[slot].hunger : 0;
}

int survival_thirst_value(int slot)
{
    return slot >= 0 && slot < SURVIVAL_SLOTS ? survival_needs[slot].thirst : 0;
}

void survival_debug_set(int slot, int hunger, int thirst)
{
    if (slot >= 0 && slot < SURVIVAL_SLOTS) {
        survival_set(slot, hunger, thirst);
    }
}

// Looking at yourself: how you are doing.
void survival_describe(Object* critter, void (*fn)(char* string))
{
    int slot = survival_slot_of(critter);
    if (slot < 0 || !survival_enabled()) {
        return;
    }
    static const char* const hungerEn[] = { "fine", "peckish", "hungry", "very hungry", "starving" };
    static const char* const thirstEn[] = { "fine", "a bit thirsty", "thirsty", "very thirsty", "dehydrated" };
    static const char* const hungerRu[] = { "\xE2 \xED\xEE\xF0\xEC\xE5", "\xEF\xF0\xEE\xE3\xEE\xEB\xEE\xE4\xE0\xEB\xE8\xF1\xFC", "\xE3\xEE\xEB\xEE\xE4\xED\xFB", "\xEE\xF7\xE5\xED\xFC \xE3\xEE\xEB\xEE\xE4\xED\xFB", "\xE8\xF1\xF2\xEE\xF9\xE5\xED\xFB" };
    static const char* const thirstRu[] = { "\xE2 \xED\xEE\xF0\xEC\xE5", "\xF5\xEE\xF7\xE5\xF2\xF1\xFF \xEF\xE8\xF2\xFC", "\xE6\xE0\xE6\xE4\xE0", "\xF1\xE8\xEB\xFC\xED\xE0\xFF \xE6\xE0\xE6\xE4\xE0", "\xEE\xE1\xE5\xE7\xE2\xEE\xE6\xE8\xE2\xE0\xED\xE8\xE5" };
    const SurvivalNeeds& needs = survival_needs[slot];
    int hunger = survival_stage(needs.hunger);
    int thirst = survival_stage(needs.thirst);
    char text[200];
    if (survival_russian()) {
        snprintf(text, sizeof(text), "\xC3\xEE\xEB\xEE\xE4: %d%% (%s). \xC6\xE0\xE6\xE4\xE0: %d%% (%s).", needs.hunger / 10, hungerRu[hunger], needs.thirst / 10, thirstRu[thirst]);
    } else {
        snprintf(text, sizeof(text), "Hunger: %d%% (%s). Thirst: %d%% (%s).", needs.hunger / 10, hungerEn[hunger], needs.thirst / 10, thirstEn[thirst]);
    }
    fn(text);
}

void survival_save(FILE* file)
{
    fprintf(file, "survival %d %d\n", survival_needs[0].hunger, survival_needs[0].thirst);
    for (int slot = 1; slot < SURVIVAL_SLOTS; slot++) {
        if (survival_needs[slot].hunger != 0 || survival_needs[slot].thirst != 0) {
            fprintf(file, "survival_seat %d %d %d\n", slot - 1, survival_needs[slot].hunger, survival_needs[slot].thirst);
        }
    }
}

bool survival_load_word(const char* word, FILE* file)
{
    int slot = 0;
    if (strcmp(word, "survival_seat") == 0) {
        int seat = -1;
        if (fscanf(file, "%d", &seat) != 1) {
            return false;
        }
        slot = seat >= 0 && seat < COOP_MAX_FRIENDS ? 1 + seat : -1;
    } else if (strcmp(word, "survival") != 0) {
        return false;
    }
    int hunger = 0;
    int thirst = 0;
    if (fscanf(file, "%d %d", &hunger, &thirst) == 2 && slot >= 0) {
        survival_needs[slot].hunger = hunger;
        survival_needs[slot].thirst = thirst;
    }
    survival_last_time = 0;
    return true;
}

} // namespace fallout
