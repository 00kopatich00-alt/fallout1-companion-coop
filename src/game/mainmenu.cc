#include "game/mainmenu.h"
#include "game/achieve.h"

#include <ctype.h>
#include <limits.h>
#include <string.h>

#include "game/art.h"
#include "game/config.h"
#include "game/game.h"
#include "game/gconfig.h"
#include "game/gsound.h"
#include "game/options.h"
#include "game/palette.h"
#include "game/version.h"
#include "platform_compat.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/button.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"

namespace fallout {

#define MAIN_MENU_WINDOW_WIDTH 640
#define MAIN_MENU_WINDOW_HEIGHT 480

typedef enum MainMenuButton {
    MAIN_MENU_BUTTON_INTRO,
    MAIN_MENU_BUTTON_NEW_GAME,
    MAIN_MENU_BUTTON_LOAD_GAME,
    MAIN_MENU_BUTTON_CREDITS,
    MAIN_MENU_BUTTON_EXIT,
    MAIN_MENU_BUTTON_COUNT,
} MainMenuButton;

static int main_menu_fatal_error();
static void main_menu_play_sound(const char* fileName);

// Coop: the game language is Russian (fallout.cfg language=russian).
static bool main_menu_russian()
{
    char* language;
    return config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language)
        && compat_stricmp(language, "russian") == 0;
}

// 0x505A84
static int main_window = -1;

// 0x505A88
static unsigned char* main_window_buf = NULL;

// 0x505A8C
static unsigned char* background_data = NULL;

// 0x505A90
static unsigned char* button_up_data = NULL;

// 0x505A94
static unsigned char* button_down_data = NULL;

// 0x505A98
bool in_main_menu = false;

// 0x505A9C
static bool main_menu_created = false;

// 0x505AA0
static unsigned int main_menu_timeout = 120000;

// 0x505AA4
// Coop: the first button is SETTINGS (O) in place of Intro, which the settings window plays now.
static int button_values[MAIN_MENU_BUTTON_COUNT] = {
    KEY_LOWERCASE_O,
    KEY_LOWERCASE_N,
    KEY_LOWERCASE_L,
    KEY_LOWERCASE_C,
    KEY_LOWERCASE_E,
};

// 0x505AB8
static int return_values[MAIN_MENU_BUTTON_COUNT] = {
    MAIN_MENU_OPTIONS,
    MAIN_MENU_NEW_GAME,
    MAIN_MENU_LOAD_GAME,
    MAIN_MENU_CREDITS,
    MAIN_MENU_EXIT,
};

// 0x612DC8
static int buttons[MAIN_MENU_BUTTON_COUNT];

// 0x612DC0
static bool main_menu_is_hidden;

// 0x612DC4
static CacheEntry* button_up_key;

// 0x612DDC
static CacheEntry* button_down_key;

// 0x612DE0
static CacheEntry* background_key;

// 0x472F80
int main_menu_create()
{
    int fid;
    MessageListItem msg;
    int len;

    if (main_menu_created) {
        return 0;
    }

    loadColorTable("color.pal");

    int mainMenuWindowX = (screenGetWidth() - MAIN_MENU_WINDOW_WIDTH) / 2;
    int mainMenuWindowY = (screenGetHeight() - MAIN_MENU_WINDOW_HEIGHT) / 2;
    main_window = win_add(mainMenuWindowX,
        mainMenuWindowY,
        MAIN_MENU_WINDOW_WIDTH,
        MAIN_MENU_WINDOW_HEIGHT,
        0,
        WINDOW_HIDDEN | WINDOW_MOVE_ON_TOP);
    if (main_window == -1) {
        // NOTE: Uninline.
        debug_printf("\nCoop-menu: main_menu_create failed at step %d\n", 1);
        return main_menu_fatal_error();
    }

    main_window_buf = win_get_buf(main_window);

    // mainmenu.frm
    int backgroundFid = art_id(OBJ_TYPE_INTERFACE, 140, 0, 0, 0);
    background_data = art_ptr_lock_data(backgroundFid, 0, 0, &background_key);
    if (background_data == NULL) {
        // NOTE: Uninline.
        debug_printf("\nCoop-menu: main_menu_create failed at step %d\n", 2);
        return main_menu_fatal_error();
    }

    buf_to_buf(background_data, MAIN_MENU_WINDOW_WIDTH,
        MAIN_MENU_WINDOW_HEIGHT,
        MAIN_MENU_WINDOW_WIDTH,
        main_window_buf,
        MAIN_MENU_WINDOW_WIDTH);
    art_ptr_unlock(background_key);

    int oldFont = text_curr();
    text_font(100);

    // Copyright.
    msg.num = 14;
    if (message_search(&misc_message_file, &msg)) {
        win_print(main_window, msg.text, 0, 15, 460, colorTable[21204] | 0x4000000 | 0x2000000);
    }

    // Version.
    char version[VERSION_MAX];
    getverstr(version, sizeof(version));
    len = text_width(version);
    win_print(main_window, version, 0, 615 - len, 460, colorTable[21204] | 0x4000000 | 0x2000000);

    // menuup.frm
    fid = art_id(OBJ_TYPE_INTERFACE, 299, 0, 0, 0);
    button_up_data = art_ptr_lock_data(fid, 0, 0, &button_up_key);
    if (button_up_data == NULL) {
        // NOTE: Uninline.
        debug_printf("\nCoop-menu: main_menu_create failed at step %d\n", 3);
        return main_menu_fatal_error();
    }

    // menudown.frm
    fid = art_id(OBJ_TYPE_INTERFACE, 300, 0, 0, 0);
    button_down_data = art_ptr_lock_data(fid, 0, 0, &button_down_key);
    if (button_down_data == NULL) {
        // NOTE: Uninline.
        debug_printf("\nCoop-menu: main_menu_create failed at step %d\n", 4);
        return main_menu_fatal_error();
    }

    for (int index = 0; index < MAIN_MENU_BUTTON_COUNT; index++) {
        buttons[index] = -1;
    }

    for (int index = 0; index < MAIN_MENU_BUTTON_COUNT; index++) {
        buttons[index] = win_register_button(main_window,
            425,
            index * 42 - index + 45,
            26,
            26,
            -1,
            -1,
            1111,
            button_values[index],
            button_up_data,
            button_down_data,
            NULL,
            BUTTON_FLAG_TRANSPARENT);
        if (buttons[index] == -1) {
            // NOTE: Uninline.
            debug_printf("\nCoop-menu: main_menu_create failed at step %d\n", 5);
        return main_menu_fatal_error();
        }

        win_register_button_mask(buttons[index], button_up_data);
    }

    text_font(104);

    for (int index = 0; index < MAIN_MENU_BUTTON_COUNT; index++) {
        msg.num = 9 + index;
        // Coop: the settings button has no text in misc.msg ("НАСТРОЙКИ" in cp1251 for Russian).
        char settingsLabel[16];
        if (index == 0) {
            snprintf(settingsLabel, sizeof(settingsLabel), "%s", main_menu_russian() ? "\xCD\xC0\xD1\xD2\xD0\xCE\xC9\xCA\xC8" : "SETTINGS");
            msg.text = settingsLabel;
        }
        if (index == 0 || message_search(&misc_message_file, &msg)) {
            len = text_width(msg.text);
            text_to_buf(main_window_buf + MAIN_MENU_WINDOW_WIDTH * (42 * index - index + 46) + 520 - (len / 2),
                msg.text,
                MAIN_MENU_WINDOW_WIDTH - (520 - (len / 2)) - 1,
                MAIN_MENU_WINDOW_WIDTH,
                colorTable[21091]);
        }
    }

    // Coop: a small hint under the button panel for the mod menu (co-op, map editor).
    text_font(103);
    {
        // And which Fallout this is (New Game picks it).
        const char* hints[] = { "F9 - MOD MENU", game_fixt_version ? "FALLOUT FIXT" : "ORIGINAL" };
        for (int hint = 0; hint < 2; hint++) {
            int hintLen = text_width(hints[hint]);
            text_to_buf(main_window_buf + MAIN_MENU_WINDOW_WIDTH * (278 + hint * 18) + 520 - (hintLen / 2),
                hints[hint],
                MAIN_MENU_WINDOW_WIDTH - (520 - (hintLen / 2)) - 1,
                MAIN_MENU_WINDOW_WIDTH,
                colorTable[21091]);
        }
    }

    text_font(oldFont);

    main_menu_created = true;
    main_menu_is_hidden = true;

    return 0;
}

// 0x473298
void main_menu_destroy()
{
    if (!main_menu_created) {
        return;
    }

    for (int index = 0; index < MAIN_MENU_BUTTON_COUNT; index++) {
        // FIXME: Why it tries to free only invalid buttons?
        if (buttons[index] == -1) {
            win_delete_button(buttons[index]);
        }
    }

    if (button_down_data) {
        art_ptr_unlock(button_down_key);
        button_down_key = NULL;
        button_down_data = NULL;
    }

    if (button_up_data) {
        art_ptr_unlock(button_up_key);
        button_up_key = NULL;
        button_up_data = NULL;
    }

    if (main_window != -1) {
        win_delete(main_window);
    }

    main_menu_created = false;
}

// 0x473330
void main_menu_hide(bool animate)
{
    if (!main_menu_created) {
        return;
    }

    if (main_menu_is_hidden) {
        return;
    }

    soundUpdate();

    if (animate) {
        palette_fade_to(black_palette);
        soundUpdate();
    }

    win_hide(main_window);

    main_menu_is_hidden = true;
}

// 0x473378
void main_menu_show(bool animate)
{
    if (!main_menu_created) {
        return;
    }

    if (!main_menu_is_hidden) {
        return;
    }

    win_show(main_window);

    if (animate) {
        loadColorTable("color.pal");
        palette_fade_to(cmap);
    }

    main_menu_is_hidden = false;
}

// 0x4733BC
int main_menu_is_shown()
{
    return main_menu_created ? main_menu_is_hidden == 0 : 0;
}

// 0x4733D8
int main_menu_is_enabled()
{
    return 1;
}

// 0x4733E0
void main_menu_set_timeout(unsigned int timeout)
{
    main_menu_timeout = 60000 * timeout;
}

// 0x473400
unsigned int main_menu_get_timeout()
{
    return main_menu_timeout / 1000 / 60;
}

// Coop: a small window of choices drawn with the main menu's buttons (the mod menu, the version picker).
// Returns the chosen entry's index (keys 1, 2...), or -1 for Escape.
static int main_menu_choice(const char* title, const char* const* labels, int count)
{
    const int width = 320;
    // (14 and more rows: 28 apart, so the window still fits a 640x480 screen.)
    const int rowHeight = count > 13 ? 28 : (count > 7 ? 30 : 41);
    const int top = 40;
    const int height = top + count * rowHeight + 8;
    int win = win_add((screenGetWidth() - width) / 2, (screenGetHeight() - height) / 2, width, height,
        colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return -1;
    }
    unsigned char* buf = win_get_buf(win);
    int yellow = colorTable[21091];
    draw_box(buf, width, 0, 0, width - 1, height - 1, yellow);
    draw_box(buf, width, 2, 2, width - 3, height - 3, yellow);

    int oldFont = text_curr();
    text_font(103);
    text_to_buf(buf + width * 12 + (width - text_width(title)) / 2, title, width - 20, width, yellow);
    text_font(104);
    for (int index = 0; index < count; index++) {
        int rowY = top + index * rowHeight;
        int button = win_register_button(win, 24, rowY, 26, 26, -1, -1, 1111, '1' + index,
            button_up_data, button_down_data, NULL, BUTTON_FLAG_TRANSPARENT);
        if (button != -1) {
            win_register_button_mask(button, button_up_data);
        }
        text_to_buf(buf + width * (rowY + 1) + 64, labels[index], width - 72, width, yellow);
    }
    text_font(oldFont);
    win_draw(win);

    int rc = -2;
    while (rc == -2) {
        sharedFpsLimiter.mark();

        int keyCode = get_input();
        if (keyCode >= '1' && keyCode < '1' + count) {
            main_menu_play_sound("nmselec1");
            rc = keyCode - '1';
        } else if (keyCode == KEY_ESCAPE || keyCode == KEY_F9) {
            main_menu_play_sound("nmselec1");
            rc = -1;
        } else if (keyCode == 1111) {
            if (!(mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_REPEAT)) {
                main_menu_play_sound("nmselec0");
            }
        } else if (game_user_wants_to_quit != 0) {
            rc = -1;
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    win_delete(win);
    return rc;
}

// Coop: the mod menu (F9): co-op and the map editor now, more later. Returns the main menu result of the
// chosen entry, or -1 for Back (or Escape).
static int main_menu_mod_menu()
{
    const char* const labels[] = { "CO-OP", "MAP EDITOR", "PLAY THE DEMO", "ACHIEVEMENTS", "BACK" };
    const int results[] = { MAIN_MENU_COOP, MAIN_MENU_EDITOR, MAIN_MENU_DEMO, -2, -1 };
    for (;;) {
        int choice = main_menu_choice("MOD MENU", labels, 5);
        if (choice >= 0 && results[choice] == -2) {
            achieve_show_list();
            continue;
        }
        return choice >= 0 ? results[choice] : -1;
    }
}

int main_menu_pick_version(bool fixtNow)
{
    const char* const labels[] = {
        fixtNow ? "ORIGINAL" : "ORIGINAL *",
        fixtNow ? "FALLOUT FIXT *" : "FALLOUT FIXT",
        "BACK",
    };
    int choice = main_menu_choice("WHICH FALLOUT?  (* = NOW)", labels, 3);
    return choice == 0 || choice == 1 ? choice : -1;
}

int main_menu_pick_save_list()
{
    const char* const labels[] = { "REGULAR SAVES", "CHEAT SAVES", "BACK" };
    int choice = main_menu_choice("LOAD WHICH SAVES?", labels, 3);
    return choice == 0 || choice == 1 ? choice : -1;
}

int main_menu_editor_start()
{
    const char* const labels[] = { "NEW EMPTY MAP", "MY MAPS", "GAME MAPS", "BACK" };
    int choice = main_menu_choice("MAP EDITOR", labels, 4);
    return choice >= 0 && choice <= 2 ? choice : -1;
}

// Coop: the settings window (main menu, SETTINGS): language, window or fullscreen, window and interface size
// -- saved in fallout.cfg and f1_res.ini, all used at once -- and the intro. Returns 1 when the language
// changed (the main menu redraws its labels), 3 when the size changed (the game rebuilds at it), 2 to play
// the intro, 0 otherwise.
// Coop: the Improvements (settings): Fallout Et Tu style changes and Fallout Fixt's own look and sound
// effects, each on or off -- fallout.cfg [improvements]. True when Fixt's look or sounds changed while
// playing Fixt: the game rebuilds to load them (pictures and sounds are cached at the start).
// A setting as saved, whichever version is running (game_improvement() is always off in the Original).
static bool improvement_setting(const char* key, bool fallback)
{
    int value = fallback ? 1 : 0;
    config_get_value(&game_config, "improvements", key, &value);
    return value != 0;
}

static bool main_menu_improvements()
{
    static const char* const keys[] = { "auto_doors", "push", "restock", "companion_levels", "after_ending", "take_all",
        "item_highlight", "party_control", "coop_revive", "tough_npcs", "survival", "fixt_ui", "fixt_sfx", "fixt_smoking" };
    static const char* const names[] = { "DOORS", "PUSH", "RESTOCK", "PARTY LEVELS", "AFTER ENDING", "TAKE ALL",
        "HIGHLIGHT", "PARTY CONTROL", "CO-OP REVIVE", "TOUGH NPCS (2X HP)", "SURVIVAL (HUNGER/THIRST)", "FIXT LOOK", "FIXT SOUNDS", "FIXT SMOKING" };
    // PARTY CONTROL is off unless switched on: it is to be redone the Fallout 2 way.
    // CO-OP REVIVE (off unless switched on; the host's setting counts): in a co-op fight a fallen player is
    // knocked out instead of dying while a teammate stands, and gets up when healed.
    // TOUGH NPCS (off unless switched on; for co-op with more guns on the enemy): everyone but the players
    // and their party has twice the hit points.
    // SURVIVAL (off unless switched on): a mild New Vegas-style hunger and thirst (survival.cc).
    static const bool defaults[] = { true, true, true, true, true, true, true, false, false, false, false, true, true, false };
    const int count = 14;
    bool rebuild = false;
    // The hero's looks (Fallout Et Tu's Hero Appearance packs, DATA_LOOKS): cycled, the game rebuilt with them.
    static const char* const maleLooks[] = { "DEFAULT", "BALD", "LONG HAIR", "DARK SKIN" };
    static const char* const femaleLooks[] = { "DEFAULT", "PUNK" };
    for (;;) {
        int maleLook = 0;
        int femaleLook = 0;
        config_get_value(&game_config, "improvements", "hero_male", &maleLook);
        config_get_value(&game_config, "improvements", "hero_female", &femaleLook);
        maleLook = maleLook >= 0 && maleLook < 4 ? maleLook : 0;
        femaleLook = femaleLook >= 0 && femaleLook < 2 ? femaleLook : 0;

        char rows[count + 2][48];
        const char* labels[count + 3];
        for (int index = 0; index < count; index++) {
            snprintf(rows[index], sizeof(rows[index]), "%s: %s", names[index], improvement_setting(keys[index], defaults[index]) ? "ON" : "OFF");
            labels[index] = rows[index];
        }
        snprintf(rows[count], sizeof(rows[count]), "HERO (MALE): %s", maleLooks[maleLook]);
        snprintf(rows[count + 1], sizeof(rows[count + 1]), "HERO (FEMALE): %s", femaleLooks[femaleLook]);
        labels[count] = rows[count];
        labels[count + 1] = rows[count + 1];
        labels[count + 2] = "BACK";
        int choice = main_menu_choice(game_fixt_version ? "IMPROVEMENTS" : "IMPROVEMENTS (IN FALLOUT FIXT)", labels, count + 3);
        if (choice == count || choice == count + 1) {
            if (choice == count) {
                config_set_value(&game_config, "improvements", "hero_male", (maleLook + 1) % 4);
            } else {
                config_set_value(&game_config, "improvements", "hero_female", (femaleLook + 1) % 2);
            }
            gconfig_save();
            rebuild = true;
            continue;
        }
        if (choice < 0 || choice >= count) {
            return rebuild;
        }
        config_set_value(&game_config, "improvements", keys[choice], improvement_setting(keys[choice], defaults[choice]) ? 0 : 1);
        gconfig_save();
        if (strncmp(keys[choice], "fixt_", 5) == 0 && game_fixt_version) {
            rebuild = true;
        }
    }
}

int main_menu_settings()
{
    static const int sizes[][2] = {
        { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 960 }, { 1366, 768 }, { 1600, 900 }, { 1920, 1080 },
    };
    const int sizeCount = sizeof(sizes) / sizeof(sizes[0]);

    bool russian = main_menu_russian();
    int width = 640;
    int height = 480;
    int scale2x = 0;
    bool windowed = true;
    Config resolution;
    // Without an f1_res.ini, saving makes one.
    bool resolutionLoaded = config_init(&resolution);
    if (resolutionLoaded && config_load(&resolution, "f1_res.ini", false)) {
        config_get_value(&resolution, "MAIN", "SCR_WIDTH", &width);
        config_get_value(&resolution, "MAIN", "SCR_HEIGHT", &height);
        config_get_value(&resolution, "MAIN", "SCALE_2X", &scale2x);
        configGetBool(&resolution, "MAIN", "WINDOWED", &windowed);
    }
    const bool startRussian = russian;
    const int startWidth = width;
    const int startHeight = height;
    const int startScale = scale2x;
    const bool startWindowed = windowed;

    const int count = 8;
    const int boxWidth = 400;
    const int rowHeight = 34;
    const int top = 40;
    const int boxHeight = top + count * rowHeight + 8;
    int win = win_add((screenGetWidth() - boxWidth) / 2, (screenGetHeight() - boxHeight) / 2, boxWidth, boxHeight,
        colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        if (resolutionLoaded) {
            config_exit(&resolution);
        }
        return 0;
    }
    unsigned char* buf = win_get_buf(win);
    int yellow = colorTable[21091];
    draw_box(buf, boxWidth, 0, 0, boxWidth - 1, boxHeight - 1, yellow);
    draw_box(buf, boxWidth, 2, 2, boxWidth - 3, boxHeight - 3, yellow);
    for (int index = 0; index < count; index++) {
        int button = win_register_button(win, 24, top + index * rowHeight, 26, 26, -1, -1, 1111, '1' + index,
            button_up_data, button_down_data, NULL, BUTTON_FLAG_TRANSPARENT);
        if (button != -1) {
            win_register_button_mask(button, button_up_data);
        }
    }

    int rc = -1;
    while (rc == -1) {
        // The rows, redrawn after every change.
        bool changed = russian != startRussian || width != startWidth || height != startHeight
            || scale2x != startScale || windowed != startWindowed;
        char rows[8][64];
        snprintf(rows[0], sizeof(rows[0]), "LANGUAGE: %s", russian ? "RUSSIAN" : "ENGLISH");
        bool sizeChanged = width != startWidth || height != startHeight || scale2x != startScale;
        if (windowed) {
            snprintf(rows[1], sizeof(rows[1]), "WINDOW SIZE: %d x %d", width, height);
        } else {
            snprintf(rows[1], sizeof(rows[1]), "WINDOW SIZE: FITS THE SCREEN");
        }
        snprintf(rows[2], sizeof(rows[2]), "INTERFACE: %s", scale2x != 0 ? "LARGE (2X)" : (width >= 1280 && height >= 960 ? "NORMAL" : "NORMAL (2X: 1280x960+)"));
        snprintf(rows[3], sizeof(rows[3]), "SCREEN: %s", windowed ? "WINDOW" : "FULLSCREEN");
        snprintf(rows[4], sizeof(rows[4]), "PLAY THE INTRO");
        snprintf(rows[5], sizeof(rows[5]), changed ? "SAVE" : "SAVE (NOTHING CHANGED)");
        snprintf(rows[6], sizeof(rows[6]), "IMPROVEMENTS");
        snprintf(rows[7], sizeof(rows[7]), "BACK");

        int oldFont = text_curr();
        buf_fill(buf + boxWidth * 4 + 4, boxWidth - 8, boxHeight - 8, boxWidth, colorTable[0]);
        draw_box(buf, boxWidth, 2, 2, boxWidth - 3, boxHeight - 3, yellow);
        text_font(103);
        const char* title = "SETTINGS";
        text_to_buf(buf + boxWidth * 12 + (boxWidth - text_width(title)) / 2, title, boxWidth - 20, boxWidth, yellow);
        for (int index = 0; index < count; index++) {
            text_to_buf(buf + boxWidth * (top + index * rowHeight + 6) + 64, rows[index], boxWidth - 72, boxWidth, yellow);
        }
        text_font(oldFont);
        win_draw(win);

        int keyCode = -1;
        while (keyCode == -1 || keyCode == 1111) {
            sharedFpsLimiter.mark();
            keyCode = get_input();
            if (keyCode == 1111 && !(mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_REPEAT)) {
                main_menu_play_sound("nmselec0");
            }
            if (game_user_wants_to_quit != 0) {
                keyCode = KEY_ESCAPE;
            }
            renderPresent();
            sharedFpsLimiter.throttle();
        }
        if (keyCode >= '1' && keyCode < '1' + count) {
            main_menu_play_sound("nmselec1");
        }

        switch (keyCode) {
        case '1':
            russian = !russian;
            break;
        case '2': {
            int next = 0;
            for (int index = 0; index < sizeCount; index++) {
                if (sizes[index][0] == width && sizes[index][1] == height) {
                    next = (index + 1) % sizeCount;
                    break;
                }
            }
            width = sizes[next][0];
            height = sizes[next][1];
            if (width < 1280 || height < 960) {
                scale2x = 0;
            }
            break;
        }
        case '3':
            // 2x needs a window of at least 1280x960 (the game itself is 640x480 or more).
            scale2x = scale2x == 0 && width >= 1280 && height >= 960 ? 1 : 0;
            break;
        case '4':
            windowed = !windowed;
            break;
        case '5':
            rc = 2;
            break;
        case '6':
            rc = 0;
            if (changed) {
                // Language and fullscreen change right away; a new window or interface size rebuilds the game
                // in this window (rc 3: the game's screens are laid out for the size they start with).
                if (russian != startRussian) {
                    config_set_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, russian ? "russian" : "english");
                    gconfig_save();
                    game_apply_language();
                    rc = 1;
                }
                if (resolutionLoaded) {
                    config_set_value(&resolution, "MAIN", "SCR_WIDTH", width);
                    config_set_value(&resolution, "MAIN", "SCR_HEIGHT", height);
                    config_set_value(&resolution, "MAIN", "SCALE_2X", scale2x);
                    config_set_value(&resolution, "MAIN", "WINDOWED", windowed ? 1 : 0);
                    // Fullscreen fills the monitor at its real pixels / 3 (native fullscreen); a plain
                    // fullscreen window showed the game small in the middle of the screen.
                    config_set_value(&resolution, "MAIN", "NATIVE_SCALE", windowed ? 0 : 3);
                    config_save(&resolution, "f1_res.ini", false);
                }
                if (sizeChanged || windowed != startWindowed) {
                    rc = 3;
                }
            }
            break;
        case '7':
            // Its own window over this one; this one is drawn again after it.
            if (main_menu_improvements()) {
                // Fixt's look or sounds switched: the game rebuilds with them (as for a new size).
                rc = 3;
            }
            break;
        case '8':
        case KEY_ESCAPE:
            rc = 0;
            break;
        }
    }

    win_delete(win);
    if (resolutionLoaded) {
        config_exit(&resolution);
    }
    return rc;
}

// 0x47341C
int main_menu_loop()
{
    in_main_menu = true;

    bool oldCursorIsHidden = mouse_hidden();
    if (oldCursorIsHidden) {
        mouse_show();
    }

    unsigned int tick = get_time();

    int rc = -1;
    while (rc == -1) {
        sharedFpsLimiter.mark();

        int keyCode = get_input();

        for (int buttonIndex = 0; buttonIndex < MAIN_MENU_BUTTON_COUNT; buttonIndex++) {
            if (keyCode == button_values[buttonIndex] || keyCode == toupper(button_values[buttonIndex])) {
                // NOTE: Uninline.
                main_menu_play_sound("nmselec1");

                rc = return_values[buttonIndex];

                if (buttonIndex == MAIN_MENU_BUTTON_CREDITS && (keys[SDL_SCANCODE_RSHIFT] != KEY_STATE_UP || keys[SDL_SCANCODE_LSHIFT] != KEY_STATE_UP)) {
                    rc = MAIN_MENU_QUOTES;
                }

                break;
            }
        }

        if (rc == -1) {
            if (keyCode == KEY_CTRL_R) {
                rc = MAIN_MENU_SELFRUN;
                continue;
            } else if (keyCode == KEY_PLUS || keyCode == KEY_EQUAL) {
                IncGamma();
            } else if (keyCode == KEY_MINUS || keyCode == KEY_UNDERSCORE) {
                DecGamma();
            } else if (keyCode == KEY_F9) {
                // Coop: the mod menu (co-op, map editor); Back returns here.
                main_menu_play_sound("nmselec1");
                rc = main_menu_mod_menu();
                tick = get_time();
                continue;
            } else if (keyCode == KEY_UPPERCASE_D || keyCode == KEY_LOWERCASE_D) {
                rc = MAIN_MENU_SCREENSAVER;
                continue;
            } else if (keyCode == 1111) {
                if (!(mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_REPEAT)) {
                    // NOTE: Uninline.
                    main_menu_play_sound("nmselec0");
                }
                continue;
            }
        }

        if (keyCode == KEY_ESCAPE || game_user_wants_to_quit == 3) {
            rc = MAIN_MENU_EXIT;

            // NOTE: Uninline.
            main_menu_play_sound("nmselec1");
            break;
        } else if (game_user_wants_to_quit == 2) {
            game_user_wants_to_quit = 0;
        } else {
            if (elapsed_time(tick) >= main_menu_timeout) {
                rc = MAIN_MENU_TIMEOUT;
            }
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    if (oldCursorIsHidden) {
        mouse_hide();
    }

    in_main_menu = false;

    return rc;
}

// 0x4735B8
static int main_menu_fatal_error()
{
    main_menu_destroy();

    return -1;
}

// 0x4735C4
static void main_menu_play_sound(const char* fileName)
{
    gsound_play_sfx_file(fileName);
}

} // namespace fallout
