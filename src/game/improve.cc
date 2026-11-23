#include "game/achieve.h"
#include "game/improve.h"
#include "game/clues.h"
#include "game/npcs.h"
#include "game/gamemode.h"
#include "game/survival.h"

#include <stdio.h>

#include <vector>

#include "game/coopnet.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/game.h"
#include "game/gconfig.h"
#include "game/item.h"
#include "game/intface.h"
#include "game/protinst.h"
#include "game/inventry.h"
#include "game/map.h"
#include "game/mapedit.h"
#include "game/object.h"
#include "game/proto.h"
#include "game/scripts.h"
#include "game/skill.h"
#include "game/skill_defs.h"
#include <string.h>
#include "game/stat.h"
#include "game/worldmap.h"
#include "game/tile.h"
#include "platform_compat.h"
#include "plib/gnw/kb.h"
#include "plib/gnw/debug.h"

namespace fallout {

// The Master dead / the Vats destroyed: the two global variables the Vault 13 cave's ending looks at.
#define IMPROVE_GVAR_MASTER_DEAD 17
#define IMPROVE_GVAR_VATS_DESTROYED 18

// Merchants restock after this many days away.
#define IMPROVE_RESTOCK_DAYS 7

// Companions gain a level every this many player levels.
#define IMPROVE_COMPANION_LEVEL_STEP 3

#define IMPROVE_CAPS_PID 41

struct RestockItem {
    int pid;
    int quantity;
};

// A merchant's stock as first seen, and the day it was last made whole again.
struct RestockMerchant {
    int map;
    int id;
    int day;
    std::vector<RestockItem> items;
};

static bool improve_story_over = false;
static std::vector<RestockMerchant> improve_merchants;

static void improve_say(const char* text)
{
    // display_print edits the text it is given (word wrap): a writable copy.
    char copy[200];
    snprintf(copy, sizeof(copy), "%s", text);
    display_print(copy);
}

static int improve_today()
{
    return game_time() / GAME_TIME_TICKS_PER_DAY;
}

void improve_reset()
{
    improve_story_over = false;
    improve_merchants.clear();
    npcs_reset();
    clues_reset();
    survival_reset();
    game_mode_reset();
}

// MOD.DAT: plain text in the save slot -- "story_over 1", "merchant <map> <id> <day> <count> <pid> <qty>...".
static bool improve_full_path(const char* path, char* full, size_t size)
{
    char* patches;
    if (!config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patches)) {
        return false;
    }
    snprintf(full, size, "%s\\%s", patches, path);
    return true;
}

void improve_save(const char* path)
{
    char full[COMPAT_MAX_PATH];
    if (!improve_full_path(path, full, sizeof(full))) {
        return;
    }
    FILE* file = compat_fopen(full, "wt");
    if (file == NULL) {
        return;
    }
    fprintf(file, "story_over %d\n", improve_story_over ? 1 : 0);
    for (const RestockMerchant& merchant : improve_merchants) {
        fprintf(file, "merchant %d %d %d %d", merchant.map, merchant.id, merchant.day, static_cast<int>(merchant.items.size()));
        for (const RestockItem& item : merchant.items) {
            fprintf(file, " %d %d", item.pid, item.quantity);
        }
        fprintf(file, "\n");
    }
    // Flags and quests of your own characters (npcs.cc).
    npcs_save(file);
    // The Pip-Boy's CLUES (clues.cc).
    clues_save(file);
    // The game modes (gamemode.cc), then hunger and thirst (survival.cc).
    game_mode_save(file);
    survival_save(file);
    // The 1997 demo scripts' memory (scripts.cc).
    scr_demo_save_vars(file);
    fclose(file);
}

void improve_load(const char* path)
{
    improve_reset();
    char full[COMPAT_MAX_PATH];
    if (!improve_full_path(path, full, sizeof(full))) {
        return;
    }
    FILE* file = compat_fopen(full, "rt");
    if (file == NULL) {
        return; // a save from before: nothing to remember
    }
    char word[32];
    while (fscanf(file, "%31s", word) == 1) {
        if (strcmp(word, "story_over") == 0) {
            int value = 0;
            if (fscanf(file, "%d", &value) == 1) {
                improve_story_over = value != 0;
            }
        } else if (strcmp(word, "merchant") == 0) {
            RestockMerchant merchant;
            int count = 0;
            if (fscanf(file, "%d %d %d %d", &merchant.map, &merchant.id, &merchant.day, &count) != 4) {
                break;
            }
            for (int index = 0; index < count; index++) {
                RestockItem item;
                if (fscanf(file, "%d %d", &item.pid, &item.quantity) != 2) {
                    break;
                }
                merchant.items.push_back(item);
            }
            improve_merchants.push_back(merchant);
        } else if (!npcs_load_word(word, file) && !clues_load_word(word, file) && !survival_load_word(word, file) && !game_mode_load_word(word, file) && !scr_demo_load_word(word, file)) {
            break;
        }
    }
    fclose(file);
}

static int improve_count_pid(Object* owner, int pid)
{
    int count = 0;
    Inventory* inventory = &(owner->data.inventory);
    for (int index = 0; index < inventory->length; index++) {
        if (inventory->items[index].item->pid == pid) {
            count += inventory->items[index].quantity;
        }
    }
    return count;
}

static bool improve_is_merchant(Object* critter)
{
    Proto* proto;
    return proto_ptr(critter->pid, &proto) != -1 && proto != NULL && (proto->critter.data.flags & CRITTER_BARTER) != 0;
}

// Merchants: their stock as first seen is remembered; a week later what was sold is back on the shelf.
static void improve_restock()
{
    int map = map_get_index_number();
    int today = improve_today();
    for (Object* critter = obj_find_first(); critter != NULL; critter = obj_find_next()) {
        if (PID_TYPE(critter->pid) != OBJ_TYPE_CRITTER || critter == obj_dude || critter_is_dead(critter)
            || coopnet_is_friend_character(critter) || !improve_is_merchant(critter)) {
            continue;
        }

        RestockMerchant* record = NULL;
        for (RestockMerchant& merchant : improve_merchants) {
            if (merchant.map == map && merchant.id == critter->id) {
                record = &merchant;
                break;
            }
        }

        if (record == NULL) {
            RestockMerchant merchant;
            merchant.map = map;
            merchant.id = critter->id;
            merchant.day = today;
            Inventory* inventory = &(critter->data.inventory);
            for (int index = 0; index < inventory->length; index++) {
                int pid = inventory->items[index].item->pid;
                bool known = false;
                for (RestockItem& item : merchant.items) {
                    if (item.pid == pid) {
                        item.quantity += inventory->items[index].quantity;
                        known = true;
                    }
                }
                if (!known) {
                    merchant.items.push_back({ pid, inventory->items[index].quantity });
                }
            }
            improve_merchants.push_back(merchant);
            continue;
        }

        if (today - record->day < IMPROVE_RESTOCK_DAYS) {
            continue;
        }
        record->day = today;
        for (const RestockItem& item : record->items) {
            int missing = item.quantity - improve_count_pid(critter, item.pid);
            if (missing <= 0) {
                continue;
            }
            if (item.pid == IMPROVE_CAPS_PID) {
                item_caps_adjust(critter, missing);
                continue;
            }
            Object* stock;
            if (obj_pid_new(&stock, item.pid) == -1) {
                continue;
            }
            // A new object starts on the map: off it once it is carried.
            if (item_add_force(critter, stock, missing) == 0) {
                obj_disconnect(stock, NULL);
            } else {
                obj_erase_object(stock, NULL);
            }
        }
        debug_printf("\nCoop-improve: merchant %d restocked\n", critter->id);
    }
}

// Companions (the player's team): one level for every three of the player's -- more hit points and armour,
// harder blows. Set as bonuses from the player's level, so it is the same after any load.
static void improve_companion_levels(bool levelUp)
{
    int steps = stat_pc_get(PC_STAT_LEVEL) / IMPROVE_COMPANION_LEVEL_STEP;
    for (Object* critter = obj_find_first(); critter != NULL; critter = obj_find_next()) {
        if (PID_TYPE(critter->pid) != OBJ_TYPE_CRITTER || critter == obj_dude || critter_is_dead(critter)
            || coopnet_is_friend_character(critter)
            || critter->data.critter.combat.team != obj_dude->data.critter.combat.team) {
            continue;
        }
        // Coop: a friend's character left on the map after the session ended has no prototype here.
        Proto* proto = NULL;
        if (proto_ptr(critter->pid, &proto) == -1 || proto == NULL) {
            continue;
        }
        int oldMaxHp = stat_level(critter, STAT_MAXIMUM_HIT_POINTS);
        stat_set_bonus(critter, STAT_MAXIMUM_HIT_POINTS, steps * 8);
        stat_set_bonus(critter, STAT_ARMOR_CLASS, steps * 2);
        stat_set_bonus(critter, STAT_MELEE_DAMAGE, steps);
        int gained = stat_level(critter, STAT_MAXIMUM_HIT_POINTS) - oldMaxHp;
        if (levelUp && gained > 0) {
            critter_adjust_hits(critter, gained);
            char text[120];
            snprintf(text, sizeof(text), "%s is more experienced now.", critter_name(critter));
            improve_say(text);
        }
    }
}

void improve_item_highlight()
{
    static bool shown = false;
    bool held = (keys[SDL_SCANCODE_LSHIFT] != KEY_STATE_UP || keys[SDL_SCANCODE_RSHIFT] != KEY_STATE_UP)
        && game_improvement("item_highlight") && !mapedit_is_on();
    if (held == shown) {
        return;
    }
    shown = held;
    for (Object* item = obj_find_first_at(map_elevation); item != NULL; item = obj_find_next_at()) {
        if (PID_TYPE(item->pid) != OBJ_TYPE_ITEM || item->owner != NULL || (item->flags & OBJECT_HIDDEN) != 0) {
            continue;
        }
        Rect rect;
        if (held) {
            obj_outline_object(item, OUTLINE_TYPE_ITEM, &rect);
        } else {
            obj_remove_outline(item, &rect);
        }
        tile_refresh_rect(&rect, map_elevation);
    }
}

// Improvements > STARTING GEAR BY DIFFICULTY (Fixt, on unless switched off). Fixt's start script (V13CAVE.SSL)
// hands out a kit plus gear for every tagged skill, a Flamethrower or Laser Pistol even on Hard. Right after it
// ran (the first visit of the Vault 13 cave, day 0) that kit is swapped for this one, set by the game difficulty
// (the host's in co-op): Easy is about Fixt's, Normal less, Hard least. What the original game gave
// (its V13CAVE.INT: a pistol, 2 JHP, 4 Stimpaks, 2 Flares, and an item for some tagged skills) is never taken
// away on any difficulty. Fixt's own start choices are kept: the fixes-only install, cheat mode, and
// "start with" (everything, base items only, tag items only, nothing).
static bool kit_has(int pid);

// Kept to one: a weapon (thrown ones stack: throwing knives, grenades) or a tool -- a second one is no use at
// the start (Max Stone's own Brass Knuckles and the Unarmed tag's made two).
static bool kit_one_only(Object* item)
{
    // pids: throwing knife 45, frag grenade 25, plasma grenade 26; first aid kit 47, doctor's bag 91,
    // lock picks 84, multi tool 75, crowbar 20, rope 127
    int pid = item->pid;
    if (pid == 45 || pid == 25 || pid == 26 || pid == 79 || pid == 51) { // and flares 79, dynamite 51
        return false;
    }
    if (item_get_type(item) == ITEM_TYPE_WEAPON) {
        return true;
    }
    return pid == 47 || pid == 91 || pid == 84 || pid == 75 || pid == 20 || pid == 127;
}

static void kit_give(int pid, int quantity)
{
    Object* item;
    if (quantity <= 0 || obj_pid_new(&item, pid) == -1) {
        return;
    }
    if (kit_one_only(item)) {
        if (kit_has(pid)) {
            obj_erase_object(item, NULL);
            return;
        }
        quantity = 1;
    }
    if (item_add_force(obj_dude, item, quantity) == 0) {
        obj_disconnect(item, NULL);
    } else {
        obj_erase_object(item, NULL);
    }
}

static bool kit_has(int pid)
{
    return inven_pid_is_carried_ptr(obj_dude, pid) != NULL;
}

static void improve_difficulty_start_kit()
{
    if (!game_fixt_version || !game_improvement("modest_start", true) || map_get_index_number() != MAP_V13ENT
        || improve_today() > 0 || obj_dude == NULL || (map_data.flags & MAP_SAVED) != 0) {
        return;
    }
    enum { GVAR_FIXES_ONLY = 0, GVAR_CHEAT_MODE = 302, GVAR_START_WITH = 444 };
    int startWith = game_get_global_var(GVAR_START_WITH); // 0 everything, 1 base items, 2 tag items, 3 nothing
    if (game_get_global_var(GVAR_FIXES_ONLY) != 0 || game_get_global_var(GVAR_CHEAT_MODE) == 1 || startWith == 3) {
        return;
    }
    int difficulty = GAME_DIFFICULTY_NORMAL;
    config_get_value(&game_config, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_GAME_DIFFICULTY_KEY, &difficulty);
    auto by = [difficulty](int easy, int normal, int hard) {
        return difficulty <= GAME_DIFFICULTY_EASY ? easy : (difficulty == GAME_DIFFICULTY_NORMAL ? normal : hard);
    };

    // Fixt's kit goes: every kind of item its start script can give (V13CAVE.SSL), nothing else.
    static const int fixtKit[] = { 4, 5, 8, 11, 16, 20, 21, 25, 26, 29, 30, 32, 38, 40, 41, 45, 47, 48, 51, 53,
        54, 75, 79, 84, 87, 91, 101, 126, 127 };
    int removed = 0;
    for (int pid : fixtKit) {
        Object* item;
        while ((item = inven_pid_is_carried_ptr(obj_dude, pid)) != NULL) {
            int quantity = item_count(obj_dude, item);
            if (item_remove_mult(obj_dude, item, quantity) != 0) {
                break;
            }
            obj_connect(item, obj_dude->tile, obj_dude->elevation, NULL);
            obj_destroy(item);
            removed += quantity;
        }
    }

    enum {
        KNIFE = 4, CLUB = 5, PISTOL_10MM = 8, FLAMER = 11, LASER_PISTOL = 16, CROWBAR = 20, BRASS_KNUCKLES = 21,
        FRAG_GRENADE = 25, PLASMA_GRENADE = 26, JHP_10MM = 29, AP_10MM = 30, FLAMER_FUEL = 32,
        SMALL_ENERGY_CELL = 38, STIMPAK = 40, CAPS = 41, THROWING_KNIFE = 45, FIRST_AID_KIT = 47, RADAWAY = 48,
        DYNAMITE = 51, MENTATS = 53, STEALTH_BOY = 54, MULTI_TOOL = 75, FLARE = 79, LOCK_PICKS = 84, BUFFOUT = 87,
        DOCTORS_BAG = 91, WATER_FLASK = 126, ROPE = 127,
    };

    // Everyone (the knife is on Ed's body by the cave). No Lighter.
    if (startWith == 0 || startWith == 1) {
        kit_give(PISTOL_10MM, 1);
        kit_give(JHP_10MM, 2);
        kit_give(STIMPAK, 4);
        kit_give(FLARE, by(3, 2, 2));
        kit_give(WATER_FLASK, by(2, 1, 0));
    }

    // The tagged skills.
    if (startWith == 0 || startWith == 2) {
        int tags[NUM_TAGGED_SKILLS];
        skill_get_tags(tags, NUM_TAGGED_SKILLS);
        bool tagged[SKILL_COUNT] = {};
        for (int tag : tags) {
            if (tag >= 0 && tag < SKILL_COUNT) {
                tagged[tag] = true;
            }
        }
        if (tagged[SKILL_SMALL_GUNS]) {
            kit_give(JHP_10MM, by(3, 2, 1));
        }
        if (tagged[SKILL_BIG_GUNS]) {
            kit_give(FLAMER, by(1, 0, 0));
            kit_give(FLAMER_FUEL, by(2, 0, 0));
        }
        if (tagged[SKILL_ENERGY_WEAPONS]) {
            // The Laser Pistol is the weakest energy weapon in the game and still twice the 10mm pistol.
            kit_give(LASER_PISTOL, by(1, 0, 0));
            kit_give(SMALL_ENERGY_CELL, by(3, 2, 1));
        }
        if (tagged[SKILL_UNARMED]) {
            kit_give(BRASS_KNUCKLES, 1); // the original game's
            kit_give(BUFFOUT, by(1, 0, 0));
        }
        if (tagged[SKILL_MELEE_WEAPONS]) {
            kit_give(CLUB, 1);
            kit_give(BUFFOUT, by(1, 0, 0));
        }
        if (tagged[SKILL_THROWING]) {
            kit_give(THROWING_KNIFE, 2); // the original game's
            kit_give(FRAG_GRENADE, by(2, 1, 0));
            kit_give(PLASMA_GRENADE, by(1, 0, 0));
        }
        if (tagged[SKILL_FIRST_AID]) {
            kit_give(FIRST_AID_KIT, by(1, 1, 0));
            kit_give(STIMPAK, by(3, 2, 2)); // the original game gave 2
        }
        if (tagged[SKILL_DOCTOR]) {
            if (difficulty >= GAME_DIFFICULTY_HARD) {
                if (!kit_has(FIRST_AID_KIT)) {
                    kit_give(FIRST_AID_KIT, 1); // the original game's
                }
            } else {
                kit_give(DOCTORS_BAG, 1);
            }
            kit_give(STIMPAK, by(3, 2, 1));
        }
        if (tagged[SKILL_SNEAK]) {
            kit_give(STEALTH_BOY, by(1, 0, 0));
        }
        if (tagged[SKILL_LOCKPICK]) {
            kit_give(LOCK_PICKS, 1); // the original game's
        }
        if (tagged[SKILL_STEAL]) {
            if (difficulty <= GAME_DIFFICULTY_EASY && !kit_has(STEALTH_BOY)) {
                kit_give(STEALTH_BOY, 1);
            } else if (!kit_has(LOCK_PICKS)) {
                kit_give(LOCK_PICKS, 1); // the original game's
            } else {
                kit_give(CAPS, 25);
            }
        }
        if (tagged[SKILL_TRAPS]) {
            kit_give(DYNAMITE, by(2, 1, 0));
        }
        if (tagged[SKILL_SCIENCE]) {
            kit_give(MENTATS, 2); // the original game's, on every difficulty
            kit_give(BUFFOUT, 2);
        }
        if (tagged[SKILL_REPAIR]) {
            kit_give(MULTI_TOOL, 1);
        }
        if (tagged[SKILL_SPEECH]) {
            kit_give(MENTATS, by(1, 0, 0));
        }
        if (tagged[SKILL_BARTER]) {
            kit_give(MENTATS, by(1, 0, 0));
        }
        if (tagged[SKILL_GAMBLING]) {
            kit_give(CAPS, by(75, 50, 25));
        }
        if (tagged[SKILL_OUTDOORSMAN]) {
            kit_give(WATER_FLASK, 3); // the original game's
            kit_give(FLARE, by(2, 1, 0));
            kit_give(RADAWAY, by(1, 0, 0));
        }
    }

    // The ready-made characters' own things (Fixt's and the original game's).
    const char* name = critter_name(obj_dude);
    if (name != NULL) {
        if (strcmp(name, "Max Stone") == 0) {
            kit_give(AP_10MM, 1);
            kit_give(BRASS_KNUCKLES, 1);
        } else if (strcmp(name, "Natalia") == 0) {
            kit_give(THROWING_KNIFE, 2);
            if (!kit_has(LOCK_PICKS)) {
                kit_give(LOCK_PICKS, 1);
            }
        } else if (strcmp(name, "Albert") == 0) {
            kit_give(STIMPAK, 1);
            kit_give(MENTATS, 1);
        } else if (strcmp(name, "Hell Razor") == 0 || strcmp(name, "Angela Deth") == 0 || strcmp(name, "Thrasher") == 0
            || strncmp(name, "Snake", 5) == 0 || strcmp(name, "Vargas") == 0) {
            kit_give(ROPE, 1);
            kit_give(WATER_FLASK, 1);
            kit_give(CROWBAR, 1);
            kit_give(KNIFE, 1);
        }
    }

    debug_printf("\nCoop-improve: starting gear for difficulty %d: Fixt's %d item(s) swapped for %d kind(s)\n",
        difficulty, removed, obj_dude->data.inventory.length);
    intface_update_items(false);
}

void improve_map_entered()
{
    if (mapedit_in_session() || coopnet_get_role() == CoopRole::Client) {
        return;
    }
    improve_difficulty_start_kit();
    if (game_improvement("restock")) {
        improve_restock();
    }
    if (game_improvement("companion_levels")) {
        improve_companion_levels(false);
    }
}

void improve_level_up()
{
    if (coopnet_get_role() == CoopRole::Client || !game_improvement("companion_levels")) {
        return;
    }
    if (stat_pc_get(PC_STAT_LEVEL) % IMPROVE_COMPANION_LEVEL_STEP == 0) {
        improve_companion_levels(true);
    }
}

bool improve_end_game_signal()
{
    // The achievements for finishing, whether the game goes on afterwards or not.
    achieve_game_completed();
    if (!game_improvement("after_ending")) {
        return false;
    }
    improve_story_over = true;
    game_ui_enable();
    improve_say("The story is over, but the wasteland is still yours. The Vault stays shut.");
    debug_printf("\nCoop-improve: the ending played, the game goes on\n");
    return true;
}

bool improve_blocks_map(int map)
{
    if (improve_story_over && map == MAP_VAULT13) {
        improve_say("The vault door stays shut. There is no way back in.");
        return true;
    }
    return false;
}

bool improve_hides_global(int var)
{
    return improve_story_over && map_get_index_number() == MAP_V13ENT
        && (var == IMPROVE_GVAR_MASTER_DEAD || var == IMPROVE_GVAR_VATS_DESTROYED);
}

} // namespace fallout
