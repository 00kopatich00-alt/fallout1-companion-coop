#include "game/achieve.h"
#include "game/arena.h"
#include "platform_compat.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include "game/coopnet.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/game.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/map.h"
#include "game/mapedit.h"
#include "game/object.h"
#include "game/party.h"
#include "game/game_vars.h"
#include "game/pipboy.h"
#include "game/skill.h"
#include "game/proto_types.h"
#include "game/scripts.h"
#include "game/stat.h"
#include "game/gamemode.h"
#include "game/modtext.h"
#include "int/export.h"
#include "game/survival.h"
#include "game/worldmap.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"

namespace fallout {

typedef struct Achievement {
    const char* id;
    const char* name;
    const char* text;
} Achievement;

static const Achievement achievements[] = {
    { "first_kill", "FIRST BLOOD", "Kill your first enemy." },
    { "kills_50", "WASTELAND WARRIOR", "Kill 50 enemies." },
    { "kills_200", "ONE-MAN ARMY", "Kill 200 enemies." },
    { "level_5", "SEASONED", "Reach level 5." },
    { "level_12", "VETERAN", "Reach level 12." },
    { "level_20", "LEGEND", "Reach level 20." },
    { "caps_1000", "MONEY TALKS", "Carry 1,000 caps." },
    { "caps_10000", "WASTELAND TYCOON", "Carry 10,000 caps." },
    { "explorer", "EXPLORER", "Set foot on 15 different maps." },
    { "companion", "NOT ALONE", "Have a companion join you." },
    { "party_3", "THE GANG", "Travel with three companions at once." },
    { "day_100", "SURVIVOR", "See day 100 of your journey." },
    { "water_chip", "THIRST QUENCHED", "Get your hands on a water chip." },
    { "ending", "THE END?", "See the story to its end." },
    { "coop", "BETTER TOGETHER", "Play with a friend in co-op." },
    { "fixt", "FIXED", "Play a game of Fallout Fixt." },
    { "demo", "BACK TO 1997", "Play the 1997 demo." },
    { "editor_map", "ARCHITECT", "Save a map of your own in the map editor." },
    { "npc_made", "STORYTELLER", "Make a character of your own (NPC tool)." },
    // Co-op.
    { "coop_host", "OPEN HOUSE", "Host a co-op game." },
    { "coop_join", "GUEST", "Join a friend's co-op game." },
    { "coop_4", "FULL HOUSE", "Play co-op with three friends at once." },
    { "coop_8", "PARTY OF EIGHT", "Play co-op with seven friends at once." },
    { "coop_revive", "SECOND WIND", "A fallen teammate gets back on their feet." },
    { "coop_chat", "SAY SOMETHING", "Send a chat message to your friends." },
    { "coop_ending", "TOGETHER TO THE END", "See the story's end in co-op." },
    { "coop_permadeath", "NO SECOND CHANCES", "Host a co-op game with permadeath on." },
    { "coop_permadeath_ending", "ALL OR NOTHING", "Finish the game in co-op with permadeath on from start to end." },
    // The game.
    { "deathclaw", "CLAWS AND EFFECT", "Kill a deathclaw." },
    { "mutants_10", "MUTANT HUNTER", "Kill 10 super mutants." },
    { "towns_all", "GLOBETROTTER", "Visit every town of the wasteland." },
    { "tough_5", "THE HARD WAY", "Reach level 5 in Hardcore mode." },
    { "survival_30", "LIVING OFF THE LAND", "Last 30 days with Survival on." },
    { "hard_ending", "NO EASY WAY OUT", "Finish the game on Hard, never lowering the difficulty." },
    { "hardcore_ending", "HARDCORE TO THE CORE", "Finish the game in Hardcore mode." },
    { "survival_ending", "FED, WATERED, VICTORIOUS", "Finish the game with Survival on." },
    { "ironman_ending", "IRON VAULT DWELLER", "Finish the game on Hard with Hardcore and Survival on." },
    { "fixt_ending", "FIXED FOR GOOD", "Finish Fallout Fixt." },
    { "fast_ending", "NO TIME TO WASTE", "Finish the game within 100 days." },
    { "caps_lost", "HAPPY WITH LITTLE", "Reach level 10 with fewer than 100 caps." },
    // Major enemies.
    { "master_dead", "THE MASTER IS NO MORE", "Put an end to the Master." },
    { "vats_blown", "NO MORE DIPPING", "Blow up the Military Base vats." },
    { "lieutenant", "CHAIN OF COMMAND", "Kill the Lieutenant." },
    { "gizmo_dead", "JUNKTOWN CLEANED UP", "Gizmo is dead." },
    { "garl_dead", "THE KHANS' LAST STAND", "Garl, leader of the Khans, is dead." },
    { "both_threats", "SAVIOR OF THE WASTELAND", "Destroy both the vats and the Master." },
    // Quests.
    { "radscorpions", "PEST CONTROL", "Deal with the radscorpions of Shady Sands." },
    { "tandi", "DAMSEL NO MORE", "Bring Tandi back home to Shady Sands." },
    { "initiate", "STEEL INITIATE", "Become an initiate of the Brotherhood of Steel." },
    { "blades", "ONE OF THE BLADES", "Become one of the Blades." },
    { "quests_10", "PROBLEM SOLVER", "Complete 10 quests." },
    { "quests_25", "HERO OF THE WASTES", "Complete 25 quests." },
    // Easter eggs (special random encounters).
    { "egg_1", "SOMETHING ODD", "Find a special random encounter." },
    { "egg_3", "WEIRD WASTELAND", "Find 3 different special encounters." },
    { "egg_all", "SEEN IT ALL", "Find every special encounter." },
    // Skills.
    { "skill_heal", "FIELD MEDIC", "Heal with First Aid or Doctor 10 times." },
    { "skill_lockpick", "NO DOOR TOO STRONG", "Pick 10 locks." },
    { "skill_science", "EGGHEAD", "Use Science with success 10 times." },
    { "skill_repair", "MR. FIX-IT", "Repair something 10 times." },
    { "skill_steal", "STICKY FINGERS", "Steal 10 times without being caught." },
    { "skill_100", "MASTER OF ONE", "Raise a skill to 100%." },
    // The demo.
    { "demo_fool", "JOINED THE FOOLS", "In the demo, become one of Baka's Fools." },
    { "demo_crypt", "JOINED THE CRYPTS", "In the demo, become one of Rayze's Crypts." },
    { "demo_gangs", "SCRAPHEAP CLEANED UP", "In the demo, defeat both gangs." },
    { "demo_level", "DEMO VETERAN", "In the demo, reach level 3." },
};
static const int achievement_count = sizeof(achievements) / sizeof(achievements[0]);

static std::set<std::string> achieve_unlocked;
static std::set<int> achieve_maps_seen;
// Successful skill uses (by skill), for the skill achievements.
static int achieve_skill_counts[SKILL_COUNT];
static bool achieve_loaded = false;

// The popup: shown for a few seconds at the top of the screen.
static int achieve_popup_window = -1;
static unsigned int achieve_popup_until = 0;
static unsigned int achieve_last_check = 0;

static const char* const ACHIEVE_FILE = "ACHIEVEMENTS.TXT";

static void achieve_load()
{
    if (achieve_loaded) {
        return;
    }
    achieve_loaded = true;
    FILE* stream = compat_fopen(ACHIEVE_FILE, "rt");
    if (stream == NULL) {
        return;
    }
    char line[128];
    while (fgets(line, sizeof(line), stream) != NULL) {
        char word[64];
        int number;
        int count;
        if (sscanf(line, "map %d", &number) == 1) {
            achieve_maps_seen.insert(number);
        } else if (sscanf(line, "skill %d %d", &number, &count) == 2) {
            if (number >= 0 && number < SKILL_COUNT) {
                achieve_skill_counts[number] = count;
            }
        } else if (sscanf(line, "%63s", word) == 1 && word[0] != '#') {
            achieve_unlocked.insert(word);
        }
    }
    fclose(stream);
}

static void achieve_save()
{
    FILE* stream = compat_fopen(ACHIEVE_FILE, "wt");
    if (stream == NULL) {
        return;
    }
    fputs("# The mod's achievements unlocked on this computer (delete this file to start again).\n", stream);
    for (const std::string& id : achieve_unlocked) {
        fprintf(stream, "%s\n", id.c_str());
    }
    for (int map : achieve_maps_seen) {
        fprintf(stream, "map %d\n", map);
    }
    for (int skill = 0; skill < SKILL_COUNT; skill++) {
        if (achieve_skill_counts[skill] != 0) {
            fprintf(stream, "skill %d %d\n", skill, achieve_skill_counts[skill]);
        }
    }
    fclose(stream);
}

static void achieve_popup(const Achievement& achievement)
{
    if (achieve_popup_window != -1) {
        win_delete(achieve_popup_window);
        achieve_popup_window = -1;
    }
    int oldFont = text_curr();
    text_font(101);
    char title[96];
    snprintf(title, sizeof(title), mod_text("ACHIEVEMENT: %s"), mod_text(achievement.name));
    const char* about = mod_text(achievement.text);
    int width = std::max(text_width(title), text_width(about)) + 24;
    int height = 36;
    achieve_popup_window = win_add((screenGetWidth() - width) / 2, 6, width, height, colorTable[0], WINDOW_MOVE_ON_TOP);
    if (achieve_popup_window != -1) {
        unsigned char* buf = win_get_buf(achieve_popup_window);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, colorTable[32747]);
        text_to_buf(buf + width * 6 + 12, title, width - 24, width, colorTable[32747]);
        text_to_buf(buf + width * 20 + 12, about, width - 24, width, colorTable[992]);
        win_draw(achieve_popup_window);
    }
    text_font(oldFont);
    achieve_popup_until = get_time() + 4500;
    char line[140];
    snprintf(line, sizeof(line), "Achievement unlocked: %s - %s", mod_text(achievement.name), about);
    display_print(line);
    debug_printf("\nCoop-achievement: %s\n", achievement.id);
}

void achieve_unlock(const char* id)
{
    // Coop: the test arena (arena.h) earns nothing -- its kills and fights are not the game's.
    if (arena_mode() != ARENA_NONE) {
        return;
    }
    achieve_load();
    if (achieve_unlocked.count(id) != 0) {
        return;
    }
    for (int index = 0; index < achievement_count; index++) {
        if (strcmp(achievements[index].id, id) == 0) {
            achieve_unlocked.insert(id);
            achieve_save();
            achieve_popup(achievements[index]);
            return;
        }
    }
}

void achieve_game_completed()
{
    std::vector<const char*> ids;
    ids.push_back("ending");
    if (coopnet_is_connected()) {
        ids.push_back("coop_ending");
    }
    if (!game_cheated && !game_demo_version && !mapedit_in_session()) {
        game_mode_track_check();
        int kept = game_mode_kept();
        bool hard = (kept & GAME_MODE_KEPT_HARD) != 0;
        if (hard) ids.push_back("hard_ending");
        if (game_mode_hardcore()) ids.push_back("hardcore_ending");
        if (game_mode_survival()) ids.push_back("survival_ending");
        if (hard && game_mode_hardcore() && game_mode_survival()) ids.push_back("ironman_ending");
        if (game_fixt_version) ids.push_back("fixt_ending");
        if (game_time() / GAME_TIME_TICKS_PER_DAY < 100) ids.push_back("fast_ending");
        if (coopnet_is_connected() && (kept & GAME_MODE_KEPT_PERMADEATH) != 0) ids.push_back("coop_permadeath_ending");
    }
    debug_printf("\nCoop-achieve: the story is over -- %d achievement(s) for finishing it\n", static_cast<int>(ids.size()));
    for (const char* id : ids) {
        achieve_unlock(id);
        // Friends finished it too (their games never run the ending's script).
        coopnet_host_share_achievement(id);
    }
}

void achieve_skill_used(int skill)
{
    if (skill < 0 || skill >= SKILL_COUNT || game_demo_version || game_cheated || mapedit_in_session()) {
        return;
    }
    achieve_load();
    achieve_skill_counts[skill]++;
    achieve_save();
    int heals = achieve_skill_counts[SKILL_FIRST_AID] + achieve_skill_counts[SKILL_DOCTOR];
    if (heals >= 10) achieve_unlock("skill_heal");
    if (achieve_skill_counts[SKILL_LOCKPICK] >= 10) achieve_unlock("skill_lockpick");
    if (achieve_skill_counts[SKILL_SCIENCE] >= 10) achieve_unlock("skill_science");
    if (achieve_skill_counts[SKILL_REPAIR] >= 10) achieve_unlock("skill_repair");
    if (achieve_skill_counts[SKILL_STEAL] >= 10) achieve_unlock("skill_steal");
}

void achieve_skill_success(Object* critter, int skill)
{
    if (critter == NULL) {
        return;
    }
    if (critter == obj_dude) {
        achieve_skill_used(skill);
    } else {
        coopnet_host_skill_success(critter, skill);
    }
}

// A quest of the Pip-Boy's list is done when its variable is 2 or more (1: still open).
static int achieve_quests_done()
{
    int done = 0;
    for (int location = 0; location < 12; location++) {
        for (int quest = 0; quest < 9; quest++) {
            int gvar = pipboy_quest_gvar(location, quest);
            if (gvar <= 0) {
                break;
            }
            int value = game_get_global_var(gvar);
            if (value >= 2 && value < 1000) {
                done++;
            }
        }
    }
    return done;
}

void achieve_init()
{
    achieve_load();
    add_bk_process(achieve_tick);
}

void achieve_tick()
{
    unsigned int now = get_time();
    if (achieve_popup_window != -1 && now > achieve_popup_until) {
        win_delete(achieve_popup_window);
        achieve_popup_window = -1;
    }
    if (now - achieve_last_check < 2000) {
        return;
    }
    achieve_last_check = now;
    // The settings kept from the start (Hard...): lowered since the last look?
    game_mode_track_check();
    // A game in progress, not the editor, and no cheats (the editor and the demo count anyway).
    if (obj_dude == NULL || map_data.name[0] == '\0' || obj_dude->tile == -1) {
        return;
    }
    if (game_demo_version) {
        achieve_unlock("demo");
        // The demo's scripts keep their story in shared variables (see scr_demo_save_vars()).
        int value = 0;
        if (exportGetNumber("Is_Fool", &value) && value != 0) achieve_unlock("demo_fool");
        if (exportGetNumber("Is_Crypt", &value) && value != 0) achieve_unlock("demo_crypt");
        int crypts = 1;
        int fools = 1;
        if (exportGetNumber("Crypt_counter", &crypts) && exportGetNumber("Fool_counter", &fools) && crypts <= 0 && fools <= 0) {
            achieve_unlock("demo_gangs");
        }
        if (stat_pc_get(PC_STAT_LEVEL) >= 3) achieve_unlock("demo_level");
        return;
    }
    if (mapedit_in_session() || game_cheated) {
        return;
    }
    if (game_fixt_version) {
        achieve_unlock("fixt");
    }
    if (coopnet_is_connected()) {
        achieve_unlock("coop");
        if (coopnet_get_role() == CoopRole::Host) {
            achieve_unlock("coop_host");
            if (game_improvement("coop_permadeath", false)) achieve_unlock("coop_permadeath");
        } else {
            achieve_unlock("coop_join");
        }
        int friends = 0;
        for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
            friends += coopnet_get_companion_slot(slot) != NULL ? 1 : 0;
        }
        if (coopnet_get_role() == CoopRole::Host && friends >= 3) achieve_unlock("coop_4");
        if (coopnet_get_role() == CoopRole::Host && friends >= 7) achieve_unlock("coop_8");
    }
    int kills = 0;
    for (int type = 0; type < KILL_TYPE_COUNT; type++) {
        kills += critter_kill_count(type);
    }
    if (kills >= 1) achieve_unlock("first_kill");
    if (kills >= 50) achieve_unlock("kills_50");
    if (kills >= 200) achieve_unlock("kills_200");
    int level = stat_pc_get(PC_STAT_LEVEL);
    if (level >= 5) achieve_unlock("level_5");
    if (level >= 12) achieve_unlock("level_12");
    if (level >= 20) achieve_unlock("level_20");
    int caps = item_caps_total(obj_dude);
    if (caps >= 1000) achieve_unlock("caps_1000");
    if (caps >= 10000) achieve_unlock("caps_10000");
    int companions = getPartyMemberCount() - 1;
    if (companions >= 1) achieve_unlock("companion");
    if (companions >= 3) achieve_unlock("party_3");
    if (game_time() / GAME_TIME_TICKS_PER_DAY >= 99) achieve_unlock("day_100");
    // The water chip (item 55).
    if (inven_pid_is_carried(obj_dude, 55)) achieve_unlock("water_chip");
    int map = map_get_index_number();
    if (map >= 0 && achieve_maps_seen.insert(map).second) {
        achieve_save();
    }
    if (achieve_maps_seen.size() >= 15) achieve_unlock("explorer");
    if (critter_kill_count(KILL_TYPE_DEATH_CLAW) >= 1) achieve_unlock("deathclaw");
    if (critter_kill_count(KILL_TYPE_SUPER_MUTANT) >= 10) achieve_unlock("mutants_10");
    // Every town (the 12 of the world map), from the maps set foot on.
    std::set<int> towns;
    for (int seen : achieve_maps_seen) {
        int town = xlate_mapidx_to_town(seen);
        if (town >= 0 && town < TOWN_COUNT) {
            towns.insert(town);
        }
    }
    if (towns.size() >= TOWN_COUNT) achieve_unlock("towns_all");
    if (level >= 5 && game_mode_hardcore()) achieve_unlock("tough_5");
    if (game_time() / GAME_TIME_TICKS_PER_DAY >= 30 && survival_enabled()) achieve_unlock("survival_30");
    if (level >= 10 && caps < 100) achieve_unlock("caps_lost");
    // Major enemies and quests (the game's own story variables).
    bool master = game_get_global_var(GVAR_MASTER_DEAD) != 0;
    bool vats = game_get_global_var(GVAR_VATS_BLOWN) != 0;
    if (master) achieve_unlock("master_dead");
    if (vats) achieve_unlock("vats_blown");
    if (master && vats) achieve_unlock("both_threats");
    if (game_get_global_var(GVAR_LIEUTENANTS_DEAD) != 0) achieve_unlock("lieutenant");
    if (game_get_global_var(GVAR_GIZMO_DEAD) != 0) achieve_unlock("gizmo_dead");
    if (game_get_global_var(GVAR_GARL_DEAD) != 0) achieve_unlock("garl_dead");
    if (game_get_global_var(GVAR_KILL_RADSCORPIONS) >= 2) achieve_unlock("radscorpions");
    if (game_get_global_var(GVAR_RESCUE_TANDI) >= 2) achieve_unlock("tandi");
    if (game_get_global_var(GVAR_BECOME_AN_INITIATE) >= 2) achieve_unlock("initiate");
    if (game_get_global_var(GVAR_BECOME_BLADE) >= 2) achieve_unlock("blades");
    int quests = achieve_quests_done();
    if (quests >= 10) achieve_unlock("quests_10");
    if (quests >= 25) achieve_unlock("quests_25");
    // Easter eggs: the special encounters' maps, from the maps set foot on.
    static const int eggs[] = { MAP_TARDIS, MAP_FOOT, MAP_FSAUSER, MAP_TALKCOW, MAP_COLATRUK, MAP_USEDCAR };
    const int eggCount = sizeof(eggs) / sizeof(eggs[0]);
    int eggsFound = 0;
    for (int egg : eggs) {
        eggsFound += achieve_maps_seen.count(egg) != 0 ? 1 : 0;
    }
    if (eggsFound >= 1) achieve_unlock("egg_1");
    if (eggsFound >= 3) achieve_unlock("egg_3");
    if (eggsFound >= eggCount) achieve_unlock("egg_all");
    for (int skill = 0; skill < SKILL_COUNT; skill++) {
        if (skill_level(obj_dude, skill) >= 100) {
            achieve_unlock("skill_100");
            break;
        }
    }
}

void achieve_show_list()
{
    achieve_load();
    const int width = 460;
    const int rowHeight = 24;
    const int perPage = std::max(4, std::min(achievement_count, (screenGetHeight() - 90) / rowHeight));
    const int pages = (achievement_count + perPage - 1) / perPage;
    const int height = 44 + perPage * rowHeight + 24;
    int win = win_add((screenGetWidth() - width) / 2, std::max(0, (screenGetHeight() - height) / 2), width, height, colorTable[0],
        WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return;
    }
    int unlocked = 0;
    for (int index = 0; index < achievement_count; index++) {
        unlocked += achieve_unlocked.count(achievements[index].id) != 0 ? 1 : 0;
    }
    int page = 0;
    bool redraw = true;
    // The click that chose ACHIEVEMENTS is still being released: only a new press, after a moment, closes it
    // (before, that same release closed the list at once and the button seemed to do nothing).
    unsigned int openedAt = get_time();
    bool pressedHere = false;
    for (;;) {
        if (redraw) {
            redraw = false;
            int oldFont = text_curr();
            text_font(101);
            unsigned char* buf = win_get_buf(win);
            buf_fill(buf, width, height, width, colorTable[0]);
            draw_box(buf, width, 0, 0, width - 1, height - 1, colorTable[32747]);
            char title[96];
            snprintf(title, sizeof(title), mod_text("ACHIEVEMENTS  -  %d of %d   (page %d of %d)"), unlocked, achievement_count, page + 1, pages);
            text_to_buf(buf + width * 10 + 12, title, width - 24, width, colorTable[32747]);
            for (int row = 0; row < perPage; row++) {
                int index = page * perPage + row;
                if (index >= achievement_count) {
                    break;
                }
                bool done = achieve_unlocked.count(achievements[index].id) != 0;
                int y = 34 + row * rowHeight;
                int color = done ? colorTable[992] : colorTable[10570];
                char name[96];
                snprintf(name, sizeof(name), "%s %s", done ? "[X]" : "[ ]", mod_text(achievements[index].name));
                text_to_buf(buf + width * y + 12, name, width - 24, width, color);
                text_to_buf(buf + width * (y + 10) + 40, mod_text(achievements[index].text), width - 52, width, done ? colorTable[32767] : colorTable[10570]);
            }
            text_to_buf(buf + width * (height - 16) + 12, mod_text("Arrows / PgUp PgDn: pages.   Any other key or click: close."), width - 24, width, colorTable[10570]);
            win_draw(win);
            text_font(oldFont);
        }
        int key = get_input();
        renderPresent(); // (the screen shows the window only when presented)
        if (key == -1 || elapsed_time(openedAt) < 400) {
            continue;
        }
        if (key == KEY_PAGE_DOWN || key == KEY_ARROW_DOWN || key == KEY_ARROW_RIGHT) {
            page = (page + 1) % pages;
            redraw = true;
            continue;
        }
        if (key == KEY_PAGE_UP || key == KEY_ARROW_UP || key == KEY_ARROW_LEFT) {
            page = (page + pages - 1) % pages;
            redraw = true;
            continue;
        }
        if (key == -2) {
            int buttons = mouse_get_buttons();
            if ((buttons & MOUSE_EVENT_LEFT_BUTTON_DOWN) != 0) {
                pressedHere = true;
            }
            if (!pressedHere || (buttons & MOUSE_EVENT_LEFT_BUTTON_UP) == 0) {
                continue;
            }
        }
        break;
    }
    win_delete(win);
}

} // namespace fallout
