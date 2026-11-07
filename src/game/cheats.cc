#include "game/cheats.h"

#include "game/coop_autotest.h"
#include "game/modtext.h"

#include <stdio.h>

#include "game/coopnet.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/game.h"
#include "game/intface.h"
#include "game/item.h"
#include "game/object.h"
#include "game/stat.h"
#include "plib/color/color.h"
#include "plib/gnw/button.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/kb.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"

namespace fallout {

static bool cheats_god = false;

// The S.P.E.C.I.A.L. stat the +/- rows change.
static int cheats_stat = STAT_STRENGTH;

bool cheats_god_mode()
{
    // A test run's "godmode on" is the same protection (no damage at all).
    return (cheats_god && game_cheated) || autotest_god_mode();
}

void cheats_reset()
{
    cheats_god = false;
}

static void cheats_say(const char* text)
{
    // display_print edits the text it is given (word wrap): a writable copy.
    char copy[200];
    snprintf(copy, sizeof(copy), "%s", text);
    display_print(copy);
}

// A window of numbered rows (keys 1.., or a click on a row): the chosen row's index, or -1 for Escape.
static int cheats_window(const char* title, const char* const* rows, int count, int width)
{
    const int rowHeight = 22;
    const int top = 34;
    const int height = top + count * rowHeight + 10;
    int win = win_add((screenGetWidth() - width) / 2, (screenGetHeight() - height) / 2, width, height,
        colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return -1;
    }
    unsigned char* buf = win_get_buf(win);
    int green = colorTable[992];
    draw_box(buf, width, 0, 0, width - 1, height - 1, green);
    draw_box(buf, width, 2, 2, width - 3, height - 3, green);

    int oldFont = text_curr();
    text_font(103);
    text_to_buf(buf + width * 10 + (width - text_width(title)) / 2, title, width - 20, width, green);
    for (int index = 0; index < count; index++) {
        int rowY = top + index * rowHeight;
        char line[120];
        if (rows[index][0] == '\0') {
            continue;
        }
        if (rows[index][0] == '#') {
            // A line of text, not a choice.
            snprintf(line, sizeof(line), "%s", rows[index] + 1);
        } else {
            // The choice in the game's language before its number goes in front (MODTEXT_RU.TXT).
            snprintf(line, sizeof(line), "%d  %s", index + 1, mod_text(rows[index]));
            win_register_button(win, 8, rowY - 2, width - 16, rowHeight - 2, -1, -1, -1, '1' + index, NULL, NULL, NULL, 0);
        }
        text_to_buf(buf + width * rowY + 16, line, width - 32, width, green);
    }
    text_font(oldFont);
    win_draw(win);

    int choice = -2;
    while (choice == -2) {
        sharedFpsLimiter.mark();
        int keyCode = get_input();
        if (keyCode >= '1' && keyCode < '1' + count && rows[keyCode - '1'][0] != '#') {
            choice = keyCode - '1';
        } else if (keyCode == KEY_ESCAPE || keyCode == KEY_GRAVE || keyCode == KEY_TILDE || game_user_wants_to_quit != 0) {
            choice = -1;
        }
        renderPresent();
        sharedFpsLimiter.throttle();
    }
    win_delete(win);
    return choice;
}

// The first cheat in a game: are you sure? Yes makes it a cheat game for good.
static bool cheats_confirm()
{
    const char* const rows[] = {
        "#Using cheats makes this a CHEAT GAME for good.",
        "#Its saves go to a separate list, CHEAT SAVES,",
        "#apart from your regular saves.",
        "",
        "YES, USE CHEATS",
        "NO",
    };
    return cheats_window("CHEATS - ARE YOU SURE?", rows, 6, 420) == 4;
}

void cheats_open()
{
    // Co-op runs one shared game for everyone: no cheats there.
    if (coopnet_get_role() != CoopRole::None) {
        cheats_say("Cheats are off in co-op.");
        return;
    }
    if (!game_cheated) {
        if (!cheats_confirm()) {
            return;
        }
        game_cheated = true;
        cheats_say("This is a cheat game now: it saves to CHEAT SAVES.");
    }

    for (;;) {
        char god[64];
        char stat[64];
        snprintf(god, sizeof(god), "GOD MODE: %s", cheats_god ? "ON" : "OFF");
        snprintf(stat, sizeof(stat), "STAT: %s  %d  (next stat)", stat_name(cheats_stat), stat_get_base(obj_dude, cheats_stat));
        const char* const rows[] = {
            god,
            "FULL HEAL",
            "+1000 CAPS",
            "+1 LEVEL",
            "+10 SKILL POINTS",
            stat,
            "STAT +1",
            "STAT -1",
            "CLOSE",
        };
        int choice = cheats_window("CHEATS", rows, 9, 400);
        switch (choice) {
        case 0:
            cheats_god = !cheats_god;
            break;
        case 1:
            critter_adjust_hits(obj_dude, stat_level(obj_dude, STAT_MAXIMUM_HIT_POINTS));
            intface_update_hit_points(false);
            break;
        case 2:
            item_caps_adjust(obj_dude, 1000);
            break;
        case 3: {
            int needed = stat_pc_min_exp() - stat_pc_get(PC_STAT_EXPERIENCE);
            stat_pc_add_experience(needed > 0 ? needed : 1);
            break;
        }
        case 4:
            stat_pc_set(PC_STAT_UNSPENT_SKILL_POINTS, stat_pc_get(PC_STAT_UNSPENT_SKILL_POINTS) + 10);
            break;
        case 5:
            cheats_stat = cheats_stat >= STAT_LUCK ? STAT_STRENGTH : cheats_stat + 1;
            break;
        case 6:
        case 7: {
            int value = stat_get_base(obj_dude, cheats_stat) + (choice == 6 ? 1 : -1);
            if (value >= 1 && value <= 10) {
                stat_set_base(obj_dude, cheats_stat, value);
                stat_recalc_derived(obj_dude);
                intface_update_hit_points(false);
            }
            break;
        }
        default:
            return;
        }
    }
}

} // namespace fallout
