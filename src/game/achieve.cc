#include "game/achieve.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <set>
#include <string>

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
#include "game/proto_types.h"
#include "game/scripts.h"
#include "game/stat.h"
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
};
static const int achievement_count = sizeof(achievements) / sizeof(achievements[0]);

static std::set<std::string> achieve_unlocked;
static std::set<int> achieve_maps_seen;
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
    FILE* stream = fopen(ACHIEVE_FILE, "rt");
    if (stream == NULL) {
        return;
    }
    char line[128];
    while (fgets(line, sizeof(line), stream) != NULL) {
        char word[64];
        int number;
        if (sscanf(line, "map %d", &number) == 1) {
            achieve_maps_seen.insert(number);
        } else if (sscanf(line, "%63s", word) == 1 && word[0] != '#') {
            achieve_unlocked.insert(word);
        }
    }
    fclose(stream);
}

static void achieve_save()
{
    FILE* stream = fopen(ACHIEVE_FILE, "wt");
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
    snprintf(title, sizeof(title), "ACHIEVEMENT: %s", achievement.name);
    int width = std::max(text_width(title), text_width(achievement.text)) + 24;
    int height = 36;
    achieve_popup_window = win_add((screenGetWidth() - width) / 2, 6, width, height, colorTable[0], WINDOW_MOVE_ON_TOP);
    if (achieve_popup_window != -1) {
        unsigned char* buf = win_get_buf(achieve_popup_window);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, colorTable[32747]);
        text_to_buf(buf + width * 6 + 12, title, width - 24, width, colorTable[32747]);
        text_to_buf(buf + width * 20 + 12, achievement.text, width - 24, width, colorTable[992]);
        win_draw(achieve_popup_window);
    }
    text_font(oldFont);
    achieve_popup_until = get_time() + 4500;
    char line[140];
    snprintf(line, sizeof(line), "Achievement unlocked: %s - %s", achievement.name, achievement.text);
    display_print(line);
    debug_printf("\nCoop-achievement: %s\n", achievement.id);
}

void achieve_unlock(const char* id)
{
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
    // A game in progress, not the editor, and no cheats (the editor and the demo count anyway).
    if (obj_dude == NULL || map_data.name[0] == '\0' || obj_dude->tile == -1) {
        return;
    }
    if (game_demo_version) {
        achieve_unlock("demo");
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
}

void achieve_show_list()
{
    achieve_load();
    const int width = 460;
    const int rowHeight = 22;
    const int height = 44 + achievement_count * rowHeight + 24;
    int win = win_add((screenGetWidth() - width) / 2, std::max(0, (screenGetHeight() - height) / 2), width, height, colorTable[0],
        WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return;
    }
    int oldFont = text_curr();
    text_font(101);
    unsigned char* buf = win_get_buf(win);
    buf_fill(buf, width, height, width, colorTable[0]);
    draw_box(buf, width, 0, 0, width - 1, height - 1, colorTable[32747]);
    int unlocked = 0;
    for (int index = 0; index < achievement_count; index++) {
        unlocked += achieve_unlocked.count(achievements[index].id) != 0 ? 1 : 0;
    }
    char title[64];
    snprintf(title, sizeof(title), "ACHIEVEMENTS  -  %d of %d", unlocked, achievement_count);
    text_to_buf(buf + width * 10 + 12, title, width - 24, width, colorTable[32747]);
    for (int index = 0; index < achievement_count; index++) {
        bool done = achieve_unlocked.count(achievements[index].id) != 0;
        int y = 34 + index * rowHeight;
        int color = done ? colorTable[992] : colorTable[10570];
        char name[80];
        snprintf(name, sizeof(name), "%s %s", done ? "[X]" : "[ ]", achievements[index].name);
        text_to_buf(buf + width * y + 12, name, width - 24, width, color);
        text_to_buf(buf + width * (y + 10) + 40, achievements[index].text, width - 52, width, done ? colorTable[32767] : colorTable[10570]);
    }
    text_to_buf(buf + width * (height - 16) + 12, "Any key or click: close.", width - 24, width, colorTable[10570]);
    win_draw(win);
    text_font(oldFont);
    // The click that chose ACHIEVEMENTS is still being released: only a new press, after a moment, closes it
    // (before, that same release closed the list at once and the button seemed to do nothing).
    unsigned int openedAt = get_time();
    bool pressedHere = false;
    for (;;) {
        int key = get_input();
        renderPresent(); // (the screen shows the window only when presented)
        if (key == -1 || elapsed_time(openedAt) < 400) {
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
