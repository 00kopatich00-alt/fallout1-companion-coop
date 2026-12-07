#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#include "game/mainmenu.h"
#include "game/gfx.h"
#include "game/achieve.h"

#include <algorithm>
#include <vector>
#include <ctype.h>
#include <limits.h>
#include <string.h>

#include "game/art.h"
#include "game/config.h"
#include "game/coop_autotest.h"
#include "game/game.h"
#include "game/gconfig.h"
#include "game/gmovie.h"
#include "game/gsound.h"
#include "game/tile.h"
#include "game/options.h"
#include "game/palette.h"
#include "game/version.h"
#include "game/updater.h"
#include "game/gamemode.h"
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
    MAIN_MENU_BUTTON_PLAY,
    MAIN_MENU_BUTTON_COOP,
    MAIN_MENU_BUTTON_EDITOR,
    MAIN_MENU_BUTTON_EXTRAS,
    MAIN_MENU_BUTTON_SETTINGS,
    MAIN_MENU_BUTTON_EXIT,
    MAIN_MENU_BUTTON_COUNT,
} MainMenuButton;

static int main_menu_fatal_error();
void main_menu_help_open(int topic);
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
// Coop: the mod's own six buttons: PLAY GAME (which Fallout, then a new game or a save; the demo), CO-OP,
// MAP EDITOR, EXTRAS (achievements, help, update, intro, credits), SETTINGS, EXIT. (N and L still start a new
// game and the save list straight away.)
static int button_values[MAIN_MENU_BUTTON_COUNT] = {
    KEY_LOWERCASE_P,
    KEY_LOWERCASE_C,
    KEY_LOWERCASE_M,
    KEY_LOWERCASE_X,
    KEY_LOWERCASE_S,
    KEY_LOWERCASE_E,
};

// 0x505AB8
static int return_values[MAIN_MENU_BUTTON_COUNT] = {
    MAIN_MENU_PLAY,
    MAIN_MENU_COOP,
    MAIN_MENU_EDITOR,
    MAIN_MENU_EXTRAS,
    MAIN_MENU_OPTIONS,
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
    // Coop: six buttons on a panel drawn for five: the last slot (rows 198-238) once more below it, then the
    // panel's bottom edge (rows 239-254) -- copied from the art itself, so UPSCALED has them at 2x too.
    buf_to_buf(background_data + MAIN_MENU_WINDOW_WIDTH * 198 + 402, 223, 41, MAIN_MENU_WINDOW_WIDTH,
        main_window_buf + MAIN_MENU_WINDOW_WIDTH * 239 + 402, MAIN_MENU_WINDOW_WIDTH);
    buf_to_buf(background_data + MAIN_MENU_WINDOW_WIDTH * 239 + 402, 223, 16, MAIN_MENU_WINDOW_WIDTH,
        main_window_buf + MAIN_MENU_WINDOW_WIDTH * 280 + 402, MAIN_MENU_WINDOW_WIDTH);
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

    const bool russian = main_menu_russian();
    const char* const buttonLabels[MAIN_MENU_BUTTON_COUNT] = {
        russian ? "\xC8\xC3\xD0\xC0\xD2\xDC" : "PLAY GAME",
        russian ? "\xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2" : "CO-OP",
        russian ? "\xD0\xC5\xC4\xC0\xCA\xD2\xCE\xD0" : "MAP EDITOR",
        russian ? "\xC4\xCE\xCF\xCE\xCB\xCD\xC5\xCD\xC8\xDF" : "EXTRAS",
        russian ? "\xCD\xC0\xD1\xD2\xD0\xCE\xC9\xCA\xC8" : "SETTINGS",
        russian ? "\xC2\xDB\xD5\xCE\xC4" : "EXIT",
    };
    // Coop: a label wider than the button (the Russian KOOPERATIV, REDAKTOR KART, DOPOLNITELNO) is squeezed to
    // fit, in the same font: drawn apart first, then copied narrower.
    const int maxLabelWidth = 112;
    for (int index = 0; index < MAIN_MENU_BUTTON_COUNT; index++) {
        len = text_width(buttonLabels[index]);
        unsigned char* dest = main_window_buf + MAIN_MENU_WINDOW_WIDTH * (42 * index - index + 46);
        if (len <= maxLabelWidth) {
            text_to_buf(dest + 520 - (len / 2),
                buttonLabels[index],
                MAIN_MENU_WINDOW_WIDTH - (520 - (len / 2)) - 1,
                MAIN_MENU_WINDOW_WIDTH,
                colorTable[21091]);
            continue;
        }
        int height = text_height();
        std::vector<unsigned char> label(static_cast<size_t>(len) * height, 0);
        text_to_buf(label.data(), buttonLabels[index], len, len, colorTable[21091]);
        int left = 520 - maxLabelWidth / 2;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < maxLabelWidth; x++) {
                // The darkest of the source pixels this one covers that are drawn (keeps thin strokes).
                int from = x * len / maxLabelWidth;
                int to = std::max(from + 1, (x + 1) * len / maxLabelWidth);
                for (int sx = from; sx < to; sx++) {
                    unsigned char c = label[static_cast<size_t>(y) * len + sx];
                    if (c != 0) {
                        dest[MAIN_MENU_WINDOW_WIDTH * y + left + x] = c;
                        break;
                    }
                }
            }
        }
    }

    // Coop: under the panel, which Fallout is running now (PLAY GAME or CO-OP switch it).
    text_font(103);
    {
        const char* version = game_fixt_version ? "FALLOUT FIXT +" : (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB" : "ORIGINAL");
        int versionLen = text_width(version);
        text_to_buf(main_window_buf + MAIN_MENU_WINDOW_WIDTH * 304 + 520 - (versionLen / 2),
            version,
            MAIN_MENU_WINDOW_WIDTH - (520 - (versionLen / 2)) - 1,
            MAIN_MENU_WINDOW_WIDTH,
            colorTable[21091]);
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

// Coop: draws `text` wrapped by words into the lines that fit `maxWidth`, from y down to `bottom`.
// "\n" starts a new line. Returns the y after the last line.
static int main_menu_wrap(unsigned char* buf, int pitch, int x, int y, int maxWidth, int bottom, const char* text, int color)
{
    char line[256];
    const char* p = text;
    while (p != NULL && *p != '\0' && y + text_height() <= bottom) {
        if (*p == '\n') {
            y += text_height() / 2 + 2;
            p++;
            continue;
        }
        int length = 0;
        int lastSpace = -1;
        while (p[length] != '\0' && p[length] != '\n' && length < 255) {
            memcpy(line, p, length + 1);
            line[length + 1] = '\0';
            if (text_width(line) > maxWidth) {
                break;
            }
            if (p[length] == ' ') {
                lastSpace = length;
            }
            length++;
        }
        if (p[length] != '\0' && p[length] != '\n' && lastSpace > 0) {
            length = lastSpace;
        }
        memcpy(line, p, length);
        line[length] = '\0';
        text_to_buf(buf + pitch * y + x, line, maxWidth, pitch, color);
        y += text_height() + 2;
        p += length;
        while (*p == ' ') {
            p++;
        }
        if (*p == '\n') {
            p++;
        }
    }
    return y;
}

// Coop: the mod's list screen (the Improvements look): a title, the rows (keys 1, 2..., the arrows and Enter,
// or the mouse), and under them what the row the mouse or the arrows are on is about (`abouts`, may be NULL).
// Returns the chosen row, or -1 for Escape. `selected`: the row first chosen.
// Coop: the help page the next list offers with its "? HELP" button and F1 (-1: none); set by main_menu_list_help.
static int main_menu_next_help = -1;

static int main_menu_list(const char* title, const char* const* labels, const char* const* abouts, int count, int selected)
{
    const bool russian = main_menu_russian();
    const int helpTopic = main_menu_next_help;
    main_menu_next_help = -1;
    const int width = 600;
    const int height = 460;
    const bool big = count <= 10;
    const int rowHeight = count <= 7 ? 30 : (big ? 24 : 17);
    const int listTop = 46;
    const int x0 = (screenGetWidth() - width) / 2;
    const int y0 = (screenGetHeight() - height) / 2;
    int win = win_add(x0, y0, width, height, colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return -1;
    }
    unsigned char* buf = win_get_buf(win);
    const int yellow = colorTable[21091];
    const int grey = colorTable[10570];
    const int white = colorTable[32767];
    const int dark = colorTable[4228];
    selected = selected >= 0 && selected < count ? selected : 0;
    const int helpWidth = 90;
    const int helpHeight = 22;

    int oldFont = text_curr();
    int lastMouseX = -1;
    int lastMouseY = -1;
    mouse_get_position(&lastMouseX, &lastMouseY);
    bool redraw = true;
    int rc = -2;
    while (rc == -2) {
        if (redraw) {
            redraw = false;
            buf_fill(buf, width, height, width, colorTable[0]);
            draw_box(buf, width, 0, 0, width - 1, height - 1, yellow);
            draw_box(buf, width, 2, 2, width - 3, height - 3, yellow);
            text_font(103);
            text_to_buf(buf + width * 12 + (width - text_width(title)) / 2, title, width - 20, width, yellow);
            if (helpTopic >= 0) {
                const char* helpLabel = russian ? "? \xCF\xCE\xCC\xCE\xD9\xDC" : "? HELP";
                draw_box(buf, width, width - helpWidth - 12, 8, width - 12, 8 + helpHeight, yellow);
                text_font(101);
                text_to_buf(buf + width * (8 + (helpHeight - text_height()) / 2 + 1) + width - helpWidth - 12 + (helpWidth - text_width(helpLabel)) / 2, helpLabel, helpWidth, width, white);
            }
            text_font(big ? 103 : 101);
            for (int index = 0; index < count; index++) {
                int y = listTop + index * rowHeight;
                if (index == selected) {
                    buf_fill(buf + width * y + 30, width - 60, rowHeight - 2, width, dark);
                }
                char numbered[200];
                if (index < 9) {
                    snprintf(numbered, sizeof(numbered), "%d.  %s", index + 1, labels[index]);
                } else {
                    snprintf(numbered, sizeof(numbered), "     %s", labels[index]);
                }
                int textY = y + (rowHeight - 2 - text_height()) / 2;
                text_to_buf(buf + width * textY + 40, numbered, width - 80, width, index == selected ? white : yellow);
            }
            int aboutTop = listTop + count * rowHeight + 10;
            draw_line(buf, width, 20, aboutTop - 5, width - 20, aboutTop - 5, yellow);
            text_font(101);
            if (abouts != NULL && abouts[selected] != NULL) {
                main_menu_wrap(buf, width, 25, aboutTop, width - 50, height - 22, abouts[selected], white);
            }
            const char* help = helpTopic >= 0 ? (russian ? "\xD9\xE5\xEB\xF7\xEE\xEA, Enter \xE8\xEB\xE8 \xF6\xE8\xF4\xF0\xE0 - \xE2\xFB\xE1\xF0\xE0\xF2\xFC.   F1 - \xEF\xEE\xEC\xEE\xF9\xFC.   Esc - \xED\xE0\xE7\xE0\xE4." : "Click, Enter or the number: choose.   F1: help.   Esc: back.") : russian ? "\xD9\xE5\xEB\xF7\xEE\xEA, Enter \xE8\xEB\xE8 \xF6\xE8\xF4\xF0\xE0 - \xE2\xFB\xE1\xF0\xE0\xF2\xFC.   Esc - \xED\xE0\xE7\xE0\xE4." : "Click, Enter or the number: choose.   Esc: back.";
            text_to_buf(buf + width * (height - 16) + (width - text_width(help)) / 2, help, width - 20, width, grey);
            win_draw(win);
        }

        sharedFpsLimiter.mark();
        int keyCode = get_input();
        bool openHelp = helpTopic >= 0 && keyCode == KEY_F1;
        if (keyCode >= '1' && keyCode <= '9' && keyCode < '1' + count) {
            rc = keyCode - '1';
        } else if (keyCode == KEY_ESCAPE || keyCode == KEY_F9) {
            rc = -1;
        } else if (keyCode == KEY_RETURN || keyCode == ' ') {
            rc = selected;
        } else if (keyCode == KEY_ARROW_UP || keyCode == KEY_ARROW_DOWN) {
            selected = (selected + (keyCode == KEY_ARROW_UP ? -1 : 1) + count) % count;
            redraw = true;
        } else if (game_user_wants_to_quit != 0) {
            rc = -1;
        }

        int mouseX;
        int mouseY;
        mouse_get_position(&mouseX, &mouseY);
        int rowUnder = (mouseY - y0 - listTop) / rowHeight;
        bool overRow = mouseX >= x0 + 30 && mouseX < x0 + width - 30 && mouseY >= y0 + listTop && rowUnder >= 0 && rowUnder < count;
        bool mouseMoved = mouseX != lastMouseX || mouseY != lastMouseY;
        lastMouseX = mouseX;
        lastMouseY = mouseY;
        if (overRow && rowUnder != selected && mouseMoved) {
            selected = rowUnder;
            redraw = true;
        }
        if (rc == -2 && overRow && (mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_DOWN) != 0) {
            rc = rowUnder;
        }
        if (rc == -2 && helpTopic >= 0 && (mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_DOWN) != 0
            && mouseX >= x0 + width - helpWidth - 12 && mouseX < x0 + width - 12 && mouseY >= y0 + 8 && mouseY < y0 + 8 + helpHeight) {
            openHelp = true;
        }
        if (rc == -2 && openHelp) {
            main_menu_play_sound("nmselec0");
            main_menu_help_open(helpTopic);
            redraw = true;
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }
    main_menu_play_sound(rc == -1 ? "nmselec1" : "nmselec0");
    text_font(oldFont);
    win_delete(win);
    return rc;
}

// Coop: the four ways friends reach the host's game -- the same words on the HELP screen and in the
// "how will friends connect?" choice.
static const char* main_menu_connection_about(int type, bool russian)
{
    switch (type) {
    case 1:
        return russian
            ? "\xC2\xFB \xEE\xE1\xE0 \xE2 \xEE\xE4\xED\xEE\xE9 \xE4\xEE\xEC\xE0\xF8\xED\xE5\xE9 \xF1\xE5\xF2\xE8 (\xEE\xE4\xE8\xED \xF0\xEE\xF3\xF2\xE5\xF0, Wi-Fi \xE8\xEB\xE8 \xEA\xE0\xE1\xE5\xEB\xFC). \xCD\xE8\xF7\xE5\xE3\xEE \xED\xE0\xF1\xF2\xF0\xE0\xE8\xE2\xE0\xF2\xFC \xED\xE5 \xED\xF3\xE6\xED\xEE: \xE4\xF0\xF3\xE3 \xEE\xF2\xEA\xF0\xFB\xE2\xE0\xE5\xF2 \xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2 > \xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF, \xE2\xE0\xF8\xE0 \xE8\xE3\xF0\xE0 \xF1\xE0\xEC\xE0 \xEF\xEE\xFF\xE2\xEB\xFF\xE5\xF2\xF1\xFF \xE2 \xF1\xEF\xE8\xF1\xEA\xE5, \xEE\xED \xE6\xEC\xE5\xF2 F1."
            : "You are both on the same home network (one router, Wi-Fi or cable). Nothing to set up: your friend opens CO-OP > JOIN, your game shows up in the list by itself, and they press F1.";
    case 2:
        return russian
            ? "\xC4\xEB\xFF \xE8\xE3\xF0\xFB \xF7\xE5\xF0\xE5\xE7 \xE8\xED\xF2\xE5\xF0\xED\xE5\xF2 \xE1\xE5\xE7 \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE8 \xF0\xEE\xF3\xF2\xE5\xF0\xE0. \xC2\xFB \xEE\xE1\xE0 \xF1\xF2\xE0\xE2\xE8\xF2\xE5 Radmin VPN (\xE1\xE5\xF1\xEF\xEB\xE0\xF2\xED\xEE) \xE8\xEB\xE8 Hamachi \xE8 \xE7\xE0\xF5\xEE\xE4\xE8\xF2\xE5 \xE2 \xEE\xE4\xED\xF3 \xF1\xE5\xF2\xFC \xF2\xE0\xEC. \xC4\xF0\xF3\xE3 \xE2\xE2\xEE\xE4\xE8\xF2 \xE2\xE0\xF8 \xE0\xE4\xF0\xE5\xF1 \xE8\xE7 Radmin (26.x.x.x) - \xFD\xEA\xF0\xE0\xED \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE0 \xE5\xE3\xEE \xEF\xEE\xEA\xE0\xE7\xFB\xE2\xE0\xE5\xF2."
            : "For playing over the internet without touching the router. You both install Radmin VPN (free) or Hamachi and join the same network in it. Your friend types your Radmin address (26.x.x.x) - the co-op screen shows it.";
    case 3:
        return russian
            ? "\xC8\xE3\xF0\xE0 \xEF\xF0\xEE\xF1\xE8\xF2 \xF0\xEE\xF3\xF2\xE5\xF0 \xEE\xF2\xEA\xF0\xFB\xF2\xFC \xEF\xEE\xF0\xF2 29999 (UPnP). \xC5\xF1\xEB\xE8 \xEF\xEE\xEB\xF3\xF7\xE8\xEB\xEE\xF1\xFC, \xFD\xEA\xF0\xE0\xED \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE0 \xEF\xEE\xEA\xE0\xE7\xFB\xE2\xE0\xE5\xF2 \xE2\xE0\xF8 \xE8\xED\xF2\xE5\xF0\xED\xE5\xF2-\xE0\xE4\xF0\xE5\xF1 - \xE4\xF0\xF3\xE3 \xE2\xE2\xEE\xE4\xE8\xF2 \xE5\xE3\xEE. \xC5\xF1\xEB\xE8 \xED\xE5\xF2 - \xE2\xEA\xEB\xFE\xF7\xE8\xF2\xE5 UPnP \xE2 \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE0\xF5 \xF0\xEE\xF3\xF2\xE5\xF0\xE0 \xE8\xEB\xE8 \xE2\xFB\xE1\xE5\xF0\xE8\xF2\xE5 \xF2\xF3\xED\xED\xE5\xEB\xFC."
            : "The game asks your router to open port 29999 (UPnP). If it works, the co-op screen shows your internet address - your friend types that. If not, switch UPnP on in the router's settings, or use a tunnel.";
    case 4:
        return russian
            ? "\xD0\xE0\xE1\xEE\xF2\xE0\xE5\xF2 \xEF\xEE\xF7\xF2\xE8 \xE2\xF1\xE5\xE3\xE4\xE0, \xE4\xE0\xE6\xE5 \xEA\xEE\xE3\xE4\xE0 \xF0\xEE\xF3\xF2\xE5\xF0 \xED\xE5 \xEE\xF2\xEA\xF0\xFB\xE2\xE0\xE5\xF2 \xEF\xEE\xF0\xF2. \xCF\xEE\xF1\xF2\xE0\xE2\xFC\xF2\xE5 playit.gg (\xE1\xE5\xF1\xEF\xEB\xE0\xF2\xED\xEE), \xE4\xEE\xE1\xE0\xE2\xFC\xF2\xE5 \xF2\xF3\xED\xED\xE5\xEB\xFC TCP \xED\xE0 \xEF\xEE\xF0\xF2 29999. \xCE\xED \xE4\xE0\xE5\xF2 \xE0\xE4\xF0\xE5\xF1 \xE2\xE8\xE4\xE0 name.ply.gg:12345 - \xE4\xF0\xF3\xE3 \xE2\xE2\xEE\xE4\xE8\xF2 \xE5\xE3\xEE \xF6\xE5\xEB\xE8\xEA\xEE\xEC."
            : "Works almost always, even when the router won't open a port. Get playit.gg (free) and add a TCP tunnel to port 29999. It gives an address like name.ply.gg:12345 - your friend types exactly that.";
    }
    return "";
}

// Coop: HELP (the mod menu, F1 in the map editor, F5 on the co-op screen, and once on the very first start):
// what the mod is, how co-op works, the ways to connect, the keys, the editor, the options.
void main_menu_help_open(int topic)
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xD7\xD2\xCE \xDD\xD2\xCE \xC7\xC0 \xCC\xCE\xC4" : "WHAT THIS MOD IS",
        russian ? "\xCA\xC0\xCA \xC8\xC3\xD0\xC0\xD2\xDC \xC2\xCC\xC5\xD1\xD2\xC5" : "HOW TO PLAY TOGETHER",
        russian ? "\xCE\xC4\xCD\xC0 \xC4\xCE\xCC\xC0\xD8\xCD\xDF\xDF \xD1\xC5\xD2\xDC (LAN)" : "SAME HOME NETWORK (LAN)",
        russian ? "RADMIN VPN \xC8\xCB\xC8 HAMACHI" : "RADMIN VPN OR HAMACHI",
        russian ? "\xD7\xC5\xD0\xC5\xC7 \xD0\xCE\xD3\xD2\xC5\xD0 (UPNP)" : "THROUGH THE ROUTER (UPNP)",
        russian ? "\xD2\xD3\xCD\xCD\xC5\xCB\xDC (PLAYIT.GG)" : "TUNNEL (PLAYIT.GG)",
        russian ? "\xCA\xCB\xC0\xC2\xC8\xD8\xC8 \xC2 \xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2\xC5" : "CO-OP KEYS",
        russian ? "\xD0\xC5\xC4\xC0\xCA\xD2\xCE\xD0" : "MAP EDITOR",
        russian ? "\xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF \xC8 \xD0\xC5\xC6\xC8\xCC\xDB" : "IMPROVEMENTS AND MODES",
        russian ? "\xD1\xC5\xD0\xC2\xC5\xD0\xDB \xC8 \xD1\xCC\xC5\xCD\xC0 \xD5\xCE\xD1\xD2\xC0" : "SERVERS AND A NEW HOST",
        russian ? "\xCA\xC0\xCA\xC0\xDF \xC2\xC5\xD0\xD1\xC8\xDF: \xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB, FIXT, \xC4\xC5\xCC\xCE" : "WHICH VERSION: ORIGINAL, FIXT, DEMO",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian
            ? "Fallout 1 \xE2\xE4\xE2\xEE\xE5\xEC \xE8 \xE1\xEE\xEB\xFC\xF8\xE5: \xE4\xEE 8 \xE8\xE3\xF0\xEE\xEA\xEE\xE2 \xEF\xF0\xEE\xF5\xEE\xE4\xFF\xF2 \xE8\xE3\xF0\xF3 \xE2\xEC\xE5\xF1\xF2\xE5, \xEA\xE0\xE6\xE4\xFB\xE9 \xF1\xE2\xEE\xE8\xEC \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE5\xEC, \xE2 \xEC\xE8\xF0\xE5 \xF5\xEE\xF1\xF2\xE0.\n\xC4\xE2\xE5 \xE2\xE5\xF0\xF1\xE8\xE8 \xED\xE0 \xE2\xFB\xE1\xEE\xF0: \xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB (\xEA\xE0\xEA \xE2 1997) \xE8 Fallout Fixt (\xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xFF \xE8 \xE4\xEE\xEF\xEE\xEB\xED\xE5\xED\xE8\xFF). \xC2\xF1\xE5 \xED\xEE\xE2\xF8\xE5\xF1\xF2\xE2\xE0 \xEC\xEE\xE4\xE0 - \xE2 Fixt, \xE8 \xEA\xE0\xE6\xE4\xEE\xE5 \xEC\xEE\xE6\xED\xEE \xE2\xFB\xEA\xEB\xFE\xF7\xE8\xF2\xFC \xE2 \xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF\xD5.\n\xC5\xF9\xE5: \xF0\xE5\xE4\xE0\xEA\xF2\xEE\xF0 \xEA\xE0\xF0\xF2 (\xF1\xE2\xEE\xE8 \xEB\xEE\xEA\xE0\xF6\xE8\xE8 \xE8 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE8), \xE4\xE5\xEC\xEE 1997 \xE3\xEE\xE4\xE0, \xE4\xEE\xF1\xF2\xE8\xE6\xE5\xED\xE8\xFF.\n\xC3\xEB\xE0\xE2\xED\xEE\xE5 \xEC\xE5\xED\xFE: \xC8\xC3\xD0\xC0\xD2\xDC - \xE2\xFB\xE1\xEE\xF0 \xE2\xE5\xF0\xF1\xE8\xE8 (\xE8 \xE4\xE5\xEC\xEE); \xC4\xCE\xCF\xCE\xCB\xCD\xC8\xD2\xC5\xCB\xDC\xCD\xCE > \xCF\xCE\xCC\xCE\xD9\xDC - \xFD\xF2\xE0 \xEF\xEE\xEC\xEE\xF9\xFC \xE2\xF1\xE5\xE3\xE4\xE0 \xF2\xE0\xEC."
            : "Fallout 1 for two and more: up to 8 players go through the game together, each with their own character, in the host's world.\nTwo versions to choose from: the Original (as in 1997) and Fallout Fixt (fixes and additions). All of the mod's extras are in Fixt, and each can be switched off in IMPROVEMENTS.\nAlso: a map editor (your own places and characters), the 1997 demo, achievements.\nMain menu: PLAY GAME picks the version (and the demo); EXTRAS > HELP always has this help.",
        russian
            ? "\xD5\xEE\xF1\xF2: \xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2 > \xD1\xCE\xC7\xC4\xC0\xD2\xDC (\xED\xEE\xE2\xE0\xFF \xE8\xE3\xF0\xE0 \xE8\xEB\xE8 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xE5), \xE7\xE0\xF2\xE5\xEC \xE2\xFB\xE1\xE5\xF0\xE8\xF2\xE5, \xEA\xE0\xEA \xE4\xF0\xF3\xE7\xFC\xFF \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE0\xF2\xF1\xFF. \xC4\xF0\xF3\xE3: \xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2 > \xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF, \xF1\xEE\xE7\xE4\xE0\xE9\xF2\xE5 \xE8\xEB\xE8 \xE2\xFB\xE1\xE5\xF0\xE8\xF2\xE5 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE0 \xE8 \xE2\xE2\xE5\xE4\xE8\xF2\xE5 \xE0\xE4\xF0\xE5\xF1 \xF5\xEE\xF1\xF2\xE0 (\xE8\xEB\xE8 F1 \xE2 \xF1\xEF\xE8\xF1\xEA\xE5 \xE4\xEE\xEC\xE0\xF8\xED\xE5\xE9 \xF1\xE5\xF2\xE8).\n\xCC\xE8\xF0, \xF1\xFE\xE6\xE5\xF2 \xE8 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xFF - \xF3 \xF5\xEE\xF1\xF2\xE0. \xD5\xEE\xF1\xF2 \xEC\xEE\xE6\xE5\xF2 \xF3\xE6\xE5 \xE8\xE3\xF0\xE0\xF2\xFC: F9 \xE2 \xE8\xE3\xF0\xE5 \xEE\xF2\xEA\xF0\xFB\xE2\xE0\xE5\xF2 \xFD\xEA\xF0\xE0\xED \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE0 \xE2 \xEB\xFE\xE1\xEE\xE9 \xEC\xEE\xEC\xE5\xED\xF2."
            : "Host: CO-OP > HOST (a new game or a save), then pick how friends will connect. Friend: CO-OP > JOIN, make or pick a character and type the host's address (or press F1 on a game in the home network list).\nThe world, story and saves are the host's. The host can already be playing: F9 in the game opens the co-op screen at any time.",
        main_menu_connection_about(1, russian),
        main_menu_connection_about(2, russian),
        main_menu_connection_about(3, russian),
        main_menu_connection_about(4, russian),
        russian
            ? "F9 - \xFD\xEA\xF0\xE0\xED \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE0: \xF1\xEE\xF1\xF2\xEE\xFF\xED\xE8\xE5, \xE0\xE4\xF0\xE5\xF1\xE0, \xE4\xF0\xF3\xE3\xEE\xE9 \xF1\xEF\xEE\xF1\xEE\xE1 \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE5\xED\xE8\xFF (C), \xF0\xE5\xE6\xE8\xEC \xF1\xEC\xE5\xF0\xF2\xE8 (D), \xEF\xEE\xEC\xEE\xF9\xFC (F5).\nT - \xF7\xE0\xF2 \xF1 \xE4\xF0\xF3\xE7\xFC\xFF\xEC\xE8 (Enter - \xEE\xF2\xEF\xF0\xE0\xE2\xE8\xF2\xFC).\n\xD1\xEF\xE8\xF1\xEE\xEA \xE8\xE3\xF0\xEE\xEA\xEE\xE2 - \xE2 \xEB\xE5\xE2\xEE\xEC \xE2\xE5\xF0\xF5\xED\xE5\xEC \xF3\xE3\xEB\xF3.\n\xD1\xEC\xE5\xF0\xF2\xFC: \xEF\xEE \xF3\xEC\xEE\xEB\xF7\xE0\xED\xE8\xFE \xEF\xEE\xE3\xE8\xE1 \xEE\xE4\xE8\xED - \xEA\xEE\xED\xE5\xF6 \xE4\xEB\xFF \xE2\xF1\xE5\xF5; \xEC\xEE\xE6\xED\xEE \xE2\xEA\xEB\xFE\xF7\xE8\xF2\xFC \xEE\xEA\xEE\xED\xF7\xE0\xF2\xE5\xEB\xFC\xED\xF3\xFE \xF1\xEC\xE5\xF0\xF2\xFC \xE4\xF0\xF3\xE7\xE5\xE9 (D) \xE8 \xEF\xEE\xE4\xFA\xE5\xEC \xEF\xE0\xE2\xF8\xE8\xF5 (\xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF)."
            : "F9: the co-op screen - status, addresses, another way to connect (C), death mode (D), help (F5).\nT: chat with your friends (Enter sends).\nThe player list: top left.\nDeath: by default one dies, it is over for all; permadeath for friends (D) and reviving the fallen (IMPROVEMENTS) can be switched on.",
        russian
            ? "\xCA\xC0\xCA \xD1\xC4\xC5\xCB\xC0\xD2\xDC \xD1\xC2\xCE\xC5 \xCC\xC5\xD1\xD2\xCE, \xCF\xCE \xD8\xC0\xC3\xC0\xCC\n1. \xC3\xEB\xE0\xE2\xED\xEE\xE5 \xEC\xE5\xED\xFE > \xD0\xC5\xC4\xC0\xCA\xD2\xCE\xD0 > \xCD\xCE\xC2\xC0\xDF: \xEF\xF3\xF1\xF2\xE0\xFF \xEA\xE0\xF0\xF2\xE0.\n2. \xCF\xCE\xCB: \xE2\xEA\xEB\xE0\xE4\xEA\xE0 \xC7\xC5\xCC\xCB\xDF, \xF9\xE5\xEB\xEA\xED\xE8\xF2\xE5 \xEA\xE0\xF0\xF2\xE8\xED\xEA\xF3 (\xEA\xEE\xEB\xE5\xF1\xE8\xEA\xEE \xEC\xFB\xF8\xE8 \xED\xE0\xE4 \xEA\xE0\xF0\xF2\xE8\xED\xEA\xE0\xEC\xE8 \xEB\xE8\xF1\xF2\xE0\xE5\xF2 \xF1\xF2\xF0\xE0\xED\xE8\xF6\xFB; \xED\xE0\xE1\xE5\xF0\xE8\xF2\xE5 \xF1\xEB\xEE\xE2\xEE \xE4\xEB\xFF \xCF\xCE\xC8\xD1\xCA\xC0, \xED\xE0\xEF\xF0\xE8\xEC\xE5\xF0 dirt). \xCF\xEE\xF2\xEE\xEC \xED\xE0 \xEA\xE0\xF0\xF2\xE5: \xF9\xE5\xEB\xF7\xEE\xEA \xE8\xEB\xE8 \xEF\xF0\xEE\xF2\xFF\xE6\xEA\xE0 \xEA\xEB\xE0\xE4\xF3\xF2 \xEF\xEE\xEB. \xCA\xC8\xD1\xD2\xDC: 1, 3, 5 \xE8\xEB\xE8 9 \xEA\xE2\xE0\xE4\xF0\xE0\xF2\xEE\xE2 \xE7\xE0 \xF0\xE0\xE7. SHIFT + \xCF\xD0\xCE\xD2\xDF\xC6\xCA\xC0: \xF1\xF0\xE0\xE7\xF3 \xF6\xE5\xEB\xFB\xE9 \xEF\xF0\xFF\xEC\xEE\xF3\xE3\xEE\xEB\xFC\xED\xE8\xEA. Shift+\xF9\xE5\xEB\xF7\xEE\xEA \xEF\xEE \xCA\xC8\xD1\xD2\xC8 = \xD1\xCC\xC5\xD1\xDC: \xF1\xEB\xF3\xF7\xE0\xE9\xED\xFB\xE5 \xEA\xE0\xF0\xF2\xE8\xED\xEA\xE8 \xF2\xEE\xE3\xEE \xE6\xE5 \xEF\xEE\xEB\xE0, \xE2\xFB\xE3\xEB\xFF\xE4\xE8\xF2 \xE5\xF1\xF2\xE5\xF1\xF2\xE2\xE5\xED\xED\xEE. \xC7\xC0\xCB\xC8\xC2\xCA\xC0: \xE2\xF1\xFF \xEA\xE0\xF0\xF2\xE0.\n3. \xD1\xD2\xC5\xCD\xDB \xE8 \xC2\xC5\xD9\xC8: \xE2\xFB\xE1\xE5\xF0\xE8\xF2\xE5, \xF9\xE5\xEB\xEA\xED\xE8\xF2\xE5 \xEF\xEE \xEA\xE0\xF0\xF2\xE5; \xEF\xF0\xEE\xF2\xFF\xE6\xEA\xE0 \xF1\xF2\xE0\xE2\xE8\xF2 \xF0\xFF\xE4. \xCF\xCE\xC2\xCE\xD0\xCE\xD2 \xEF\xEE\xE2\xEE\xF0\xE0\xF7\xE8\xE2\xE0\xE5\xF2. \xCD\xC0\xC1\xCE\xD0\xDB: \xE3\xEE\xF2\xEE\xE2\xFB\xE5 \xEF\xE0\xEB\xE0\xF2\xEA\xE8, \xEA\xEE\xF1\xF2\xF0\xFB, \xEA\xE0\xEC\xED\xE8. \xC2\xDB\xC1\xCE\xD0: \xEE\xE1\xE2\xE5\xE4\xE8\xF2\xE5 \xF0\xE0\xEC\xEA\xEE\xE9, Ctrl+C / Ctrl+V \xEA\xEE\xEF\xE8\xF0\xF3\xE5\xF2, DEL \xF3\xE4\xE0\xEB\xFF\xE5\xF2.\n4. \xCB\xDE\xC4\xC8: \xEF\xEE\xF1\xF2\xE0\xE2\xFC\xF2\xE5 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE0, \xE7\xE0\xF2\xE5\xEC NPC: \xE5\xE3\xEE \xF0\xE5\xEF\xEB\xE8\xEA\xE8 \xE8 \xEF\xEE\xE2\xE5\xE4\xE5\xED\xE8\xE5.\n5. \xC5\xD9\xC5...: \xD1\xD2\xC0\xD0\xD2 (\xE3\xE4\xE5 \xEF\xEE\xFF\xE2\xEB\xFF\xE5\xF2\xF1\xFF \xE8\xE3\xF0\xEE\xEA), \xC2\xDB\xD5\xCE\xC4 (\xEF\xE5\xF0\xE5\xF5\xEE\xE4\xFB \xED\xE0 \xE4\xF0\xF3\xE3\xE8\xE5 \xEA\xE0\xF0\xF2\xFB \xE8\xEB\xE8 \xED\xE0 \xEA\xE0\xF0\xF2\xF3 \xEC\xE8\xF0\xE0), \xCC\xC8\xD0 (\xE2\xE0\xF8\xE5 \xEC\xE5\xF1\xF2\xEE \xED\xE0 \xEA\xE0\xF0\xF2\xE5 \xEC\xE8\xF0\xE0), \xD1\xC2\xC5\xD2, \xCC\xD3\xC7\xDB\xCA\xC0.\n6. \xD1\xCE\xD5\xD0\xC0\xCD\xC8\xD2\xDC, \xE7\xE0\xF2\xE5\xEC \xC8\xC3\xD0\xC0\xD2\xDC, \xF7\xF2\xEE\xE1\xFB \xEF\xF0\xEE\xE9\xF2\xE8\xF1\xFC. Ctrl+E: \xEE\xE1\xF0\xE0\xF2\xED\xEE \xE2 \xF0\xE5\xE4\xE0\xEA\xF2\xEE\xF0.\n\xCF\xF0\xE0\xE2\xFB\xE9 \xF9\xE5\xEB\xF7\xEE\xEA \xF1\xF2\xE8\xF0\xE0\xE5\xF2. Ctrl+Z \xEE\xF2\xEC\xE5\xED\xE0, Ctrl+Y \xEF\xEE\xE2\xF2\xEE\xF0. Tab: \xE2\xF1\xFF \xEA\xE0\xF0\xF2\xE0. \xCD\xE0\xE2\xE5\xE4\xE8\xF2\xE5 \xED\xE0 \xEA\xED\xEE\xEF\xEA\xF3: \xF7\xF2\xEE \xEE\xED\xE0 \xE4\xE5\xEB\xE0\xE5\xF2."
            : "MAKING A PLACE, STEP BY STEP\n1. Main menu > MAP EDITOR > NEW: an empty map.\n2. FLOOR: GROUND tab, click a picture (mouse wheel over the pictures turns the pages; type a word to FIND, e.g. dirt). Then on the map: click or drag to paint. BRUSH: 1, 3, 5 or 9 squares at once. SHIFT + DRAG: a whole box at once. Shift+click BRUSH = MIX: random pictures of the same floor, it looks natural. FILL: the whole map.\n3. WALLS and THINGS: pick one, click the map; dragging puts a row. TURN turns it. KITS: ready tents, fires, rocks. SELECT: drag a box, then Ctrl+C / Ctrl+V copies it, DEL removes it.\n4. PEOPLE: put a character down, then NPC: their lines and what they do.\n5. MORE...: START (where the player appears), EXIT (doors out to other maps or the world map), WORLD (your place on the world map), LIGHT, MUSIC.\n6. SAVE, then PLAY to walk around in it. Ctrl+E: back to editing.\nRight click erases. Ctrl+Z undo, Ctrl+Y redo. Tab: see the whole map. Hover a button: what it does.",
        russian
            ? "\xCD\xC0\xD1\xD2\xD0\xCE\xC9\xCA\xC8 > \xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF (\xF0\xE0\xE1\xEE\xF2\xE0\xFE\xF2 \xE2 Fallout Fixt): \xE4\xE2\xE5\xF0\xE8, \xEE\xF2\xF2\xE0\xEB\xEA\xE8\xE2\xE0\xED\xE8\xE5, \xEF\xEE\xEF\xEE\xEB\xED\xE5\xED\xE8\xE5 \xF2\xEE\xF0\xE3\xEE\xE2\xF6\xE5\xE2, \xF0\xEE\xF1\xF2 \xF1\xEF\xF3\xF2\xED\xE8\xEA\xEE\xE2, \xE8\xE3\xF0\xE0 \xEF\xEE\xF1\xEB\xE5 \xEA\xEE\xED\xF6\xEE\xE2\xEA\xE8, \xC2\xC7\xDF\xD2\xDC \xC2\xD1\xC5, \xEF\xEE\xE4\xF1\xE2\xE5\xF2\xEA\xE0 \xEF\xF0\xE5\xE4\xEC\xE5\xF2\xEE\xE2.\n\xD0\xE5\xE6\xE8\xEC\xFB: \xEA\xF0\xE5\xEF\xEA\xE8\xE5 \xE2\xF0\xE0\xE3\xE8 (2x \xE7\xE4\xEE\xF0\xEE\xE2\xFC\xFF), \xE2\xFB\xE6\xE8\xE2\xE0\xED\xE8\xE5 (\xE3\xEE\xEB\xEE\xE4 \xE8 \xE6\xE0\xE6\xE4\xE0, \xEC\xFF\xE3\xEA\xEE), \xEF\xEE\xE4\xFA\xE5\xEC \xEF\xE0\xE2\xF8\xE8\xF5 \xE8 \xEE\xEA\xEE\xED\xF7\xE0\xF2\xE5\xEB\xFC\xED\xE0\xFF \xF1\xEC\xE5\xF0\xF2\xFC \xE2 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE5.\n\xCD\xE0\xE2\xE5\xE4\xE8\xF2\xE5 \xED\xE0 \xF1\xF2\xF0\xEE\xEA\xF3 - \xE2\xED\xE8\xE7\xF3 \xED\xE0\xEF\xE8\xF1\xE0\xED\xEE, \xF7\xF2\xEE \xEE\xED\xE0 \xE4\xE5\xEB\xE0\xE5\xF2."
            : "SETTINGS > IMPROVEMENTS (they work in Fallout Fixt): doors, push, merchants restocking, companions levelling, playing on after the ending, Take All, item highlight.\nModes: tough enemies (2x hit points), survival (hunger and thirst, mild), reviving the fallen and permadeath in co-op.\nPoint at a row: the bottom of the screen says what it does.",
        russian
            ? "\xCA\xEE\xE3\xE4\xE0 \xF5\xEE\xF1\xF2 \xF3\xF5\xEE\xE4\xE8\xF2, \xE8\xE3\xF0\xE0 \xEF\xF0\xEE\xE4\xEE\xEB\xE6\xE0\xE5\xF2\xF1\xFF: \xEC\xE8\xF0 \xF5\xEE\xF1\xF2\xE0 \xE2\xF1\xE5 \xE2\xF0\xE5\xEC\xFF \xEA\xEE\xEF\xE8\xF0\xF3\xE5\xF2\xF1\xFF \xE2\xF1\xE5\xEC \xE4\xF0\xF3\xE7\xFC\xFF\xEC, \xE8 \xEF\xE5\xF0\xE2\xFB\xE9 \xE4\xF0\xF3\xE3 \xEF\xF0\xEE\xE4\xEE\xEB\xE6\xE0\xE5\xF2 \xE5\xE3\xEE \xF5\xEE\xF1\xF2\xE8\xF2\xFC \xF1\xE2\xEE\xE8\xEC \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE5\xEC, \xEE\xF1\xF2\xE0\xEB\xFC\xED\xFB\xE5 \xEF\xE5\xF0\xE5\xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE0\xFE\xF2\xF1\xFF \xF1\xE0\xEC\xE8. \xC5\xF1\xEB\xE8 \xE8\xE3\xF0\xE0 \xF5\xEE\xF1\xF2\xE0 \xE2\xFB\xEB\xE5\xF2\xE0\xE5\xF2, \xEF\xF0\xEE\xE8\xF1\xF5\xEE\xE4\xE8\xF2 \xF2\xEE \xE6\xE5 \xF1 \xEF\xEE\xF1\xEB\xE5\xE4\xED\xE5\xE9 \xEA\xEE\xEF\xE8\xE5\xE9 (\xE5\xE9 \xED\xE5 \xE1\xEE\xEB\xFC\xF8\xE5 \xED\xE5\xF1\xEA\xEE\xEB\xFC\xEA\xE8\xF5 \xEC\xE8\xED\xF3\xF2).\n\xD1\xC5\xD0\xC2\xC5\xD0 \xE4\xE5\xF0\xE6\xE8\xF2 \xEC\xE8\xF0 \xE1\xE5\xE7 \xF5\xEE\xF1\xF2\xE0 - \xE4\xEB\xFF \xEB\xFE\xE1\xEE\xE9 \xE2\xE5\xF0\xF1\xE8\xE8. \xC2 \xE8\xE3\xF0\xE5 \xED\xE0\xE6\xEC\xE8\xF2\xE5 F9, \xE7\xE0\xF2\xE5\xEC V; \xE8\xEB\xE8 \xE7\xE0\xEF\xF3\xF1\xF2\xE8\xF2\xE5 Server_Start_From_Save.bat (\xEE\xED \xF1\xEF\xF0\xEE\xF1\xE8\xF2 \xE2\xE5\xF0\xF1\xE8\xFE \xE8 \xED\xEE\xEC\xE5\xF0 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xFF) \xE8\xEB\xE8 Server_Continue.bat. \xC5\xE3\xEE \xEC\xE0\xEB\xE5\xED\xFC\xEA\xEE\xE5 \xEE\xEA\xED\xEE \xEF\xEE\xEA\xE0\xE7\xFB\xE2\xE0\xE5\xF2, \xEA\xF2\xEE \xE8\xE3\xF0\xE0\xE5\xF2; Q \xE2 \xED\xE5\xEC \xF1\xEE\xF5\xF0\xE0\xED\xFF\xE5\xF2 \xE8 \xEE\xF1\xF2\xE0\xED\xE0\xE2\xEB\xE8\xE2\xE0\xE5\xF2 \xF1\xE5\xF0\xE2\xE5\xF0. \xC2\xF1\xE5, \xE2\xFB \xF2\xEE\xE6\xE5, \xE2\xF5\xEE\xE4\xFF\xF2 \xE2 \xED\xE5\xE3\xEE \xEA\xE0\xEA \xE4\xF0\xF3\xE7\xFC\xFF (\xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2 > \xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF, \xE0\xE4\xF0\xE5\xF1 \xFD\xF2\xEE\xE3\xEE \xEA\xEE\xEC\xEF\xFC\xFE\xF2\xE5\xF0\xE0).\n\xD1\xE5\xF0\xE2\xE5\xF0 \xF1\xEE\xF5\xF0\xE0\xED\xFF\xE5\xF2 \xEC\xE8\xF0 \xEA\xE0\xE6\xE4\xFB\xE5 5 \xEC\xE8\xED\xF3\xF2, \xEF\xEE\xEA\xE0 \xEB\xFE\xE4\xE8 \xE8\xE3\xF0\xE0\xFE\xF2, \xEF\xF0\xE8 \xEA\xE0\xE6\xE4\xEE\xE9 \xF1\xEC\xE5\xED\xE5 \xEA\xE0\xF0\xF2\xFB \xE8 \xEF\xF0\xE8 \xEE\xF1\xF2\xE0\xED\xEE\xE2\xEA\xE5 (\xEF\xF0\xEE\xF8\xEB\xE0\xFF \xEA\xEE\xEF\xE8\xFF \xEE\xF1\xF2\xE0\xE5\xF2\xF1\xFF \xEA\xE0\xEA WRLD01_PREV). \xCE\xED \xF1\xE0\xEC \xE7\xE0\xEA\xF0\xFB\xE2\xE0\xE5\xF2\xF1\xFF \xF7\xE5\xF0\xE5\xE7 10 \xEC\xE8\xED\xF3\xF2 \xEF\xEE\xF1\xEB\xE5 \xF3\xF5\xEE\xE4\xE0 \xEF\xEE\xF1\xEB\xE5\xE4\xED\xE5\xE3\xEE \xE8\xE3\xF0\xEE\xEA\xE0: \xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2 > \xD1\xC5\xD0\xC2\xC5\xD0: \xCF\xD0\xCE\xC4\xCE\xCB\xC6\xC8\xD2\xDC \xC5\xC3\xCE \xCC\xC8\xD0 \xE7\xE0\xEF\xF3\xF1\xEA\xE0\xE5\xF2 \xE5\xE3\xEE \xF1\xED\xEE\xE2\xE0."
            : "When the host leaves, the game goes on: the host's world is copied to every friend all the time, and the first friend carries on hosting it with their own character; the others reconnect by themselves. If the host's game crashes, the same happens with the last copy (at most a few minutes old).\nA SERVER hosts the world with nobody being the host - for any version. In a game press F9, then V; or start Server_Start_From_Save.bat (it asks for the version and the save number) or Server_Continue.bat. Its small window says who plays; Q there saves and stops it. Everyone, you too, joins it as a friend (CO-OP > JOIN, this PC's address).\nThe server saves its world every 5 minutes while people play, on every map change and when it stops (the copy before is kept as WRLD01_PREV). It closes by itself 10 minutes after the last player leaves: CO-OP > SERVER: CONTINUE ITS WORLD starts it again.",
        russian
            ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB: Fallout 1 \xF2\xE0\xEA\xE8\xEC, \xEA\xE0\xEA\xE8\xEC \xEE\xED \xE2\xFB\xF8\xE5\xEB \xE2 1997 - \xE5\xE3\xEE \xF1\xFE\xE6\xE5\xF2 \xE8 \xEF\xF0\xE0\xE2\xE8\xEB\xE0 (\xF1 \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xED\xFB\xEC\xE8 \xEE\xF8\xE8\xE1\xEA\xE0\xEC\xE8 \xE4\xE2\xE8\xE6\xEA\xE0), \xEF\xEB\xFE\xF1 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2. \xC4\xEB\xFF \xF6\xE5\xED\xE8\xF2\xE5\xEB\xE5\xE9.\nFALLOUT FIXT +: \xE1\xEE\xEB\xFC\xF8\xEE\xE9 \xF4\xE0\xED\xE0\xF2\xF1\xEA\xE8\xE9 \xF1\xE1\xEE\xF0\xED\xE8\xEA \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xE9 (\xF1\xEE\xF2\xED\xE8 \xEE\xF8\xE8\xE1\xEE\xEA \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xFB, \xE2\xFB\xF0\xE5\xE7\xE0\xED\xED\xEE\xE5 \xE2\xEE\xE7\xE2\xF0\xE0\xF9\xE5\xED\xEE) \xE8 \xE2\xF1\xE5 \xED\xEE\xE2\xF8\xE5\xF1\xF2\xE2\xE0 \xFD\xF2\xEE\xE3\xEE \xEC\xEE\xE4\xE0 (\xE4\xE2\xE5\xF0\xE8, \xEE\xF2\xF2\xE0\xEB\xEA\xE8\xE2\xE0\xED\xE8\xE5, \xC2\xC7\xDF\xD2\xDC \xC2\xD1\xC5, \xE2\xFB\xE6\xE8\xE2\xE0\xED\xE8\xE5, \xEA\xF0\xE5\xEF\xEA\xE8\xE5 \xE2\xF0\xE0\xE3\xE8...). \xCA\xE0\xE6\xE4\xEE\xE5 \xEC\xEE\xE6\xED\xEE \xE2\xFB\xEA\xEB\xFE\xF7\xE8\xF2\xFC \xE2 \xCD\xC0\xD1\xD2\xD0\xCE\xC9\xCA\xC8 > \xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF. \xCB\xF3\xF7\xF8\xE8\xE9 \xE2\xFB\xE1\xEE\xF0 \xE4\xEB\xFF \xEF\xE5\xF0\xE2\xEE\xE3\xEE \xEF\xF0\xEE\xF5\xEE\xE6\xE4\xE5\xED\xE8\xFF \xE2\xEC\xE5\xF1\xF2\xE5.\n\xC4\xC5\xCC\xCE 1997 \xC3\xCE\xC4\xC0: \xE1\xE5\xF1\xEF\xEB\xE0\xF2\xED\xE0\xFF \xE4\xE5\xEC\xEE-\xE2\xE5\xF0\xF1\xE8\xFF (\xD1\xEA\xF0\xE0\xEF\xF5\xE8\xEF, \xE2\xFB \xE8\xE3\xF0\xE0\xE5\xF2\xE5 \xE7\xE0 \xCC\xE0\xEA\xF1\xE0 \xD1\xF2\xEE\xF3\xED\xE0). \xCA\xEE\xF0\xEE\xF2\xEA\xE0\xFF; \xE4\xF0\xF3\xE7\xFC\xFF \xF2\xEE\xE6\xE5 \xEC\xEE\xE3\xF3\xF2 \xEF\xF0\xE8\xF1\xEE\xE5\xE4\xE8\xED\xE8\xF2\xFC\xF1\xFF (\xC4\xC5\xCC\xCE 1997 \xC3\xCE\xC4\xC0 > \xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF \xCA \xC4\xD0\xD3\xC3\xD3).\n\xC2 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE5 \xE2\xF1\xE5 \xE2\xFB\xE1\xE8\xF0\xE0\xFE\xF2 \xF2\xF3 \xE6\xE5 \xE2\xE5\xF0\xF1\xE8\xFE, \xF7\xF2\xEE \xE8 \xF5\xEE\xF1\xF2: \xE4\xF0\xF3\xE3 \xE2 \xE4\xF0\xF3\xE3\xEE\xE9 \xE2\xE5\xF0\xF1\xE8\xE8 \xEF\xEE\xEB\xF3\xF7\xE8\xF2 \xEF\xF0\xE5\xE4\xF3\xEF\xF0\xE5\xE6\xE4\xE5\xED\xE8\xE5 (\xE4\xE5\xEC\xEE \xE8\xE3\xF0\xE0\xE5\xF2 \xF2\xEE\xEB\xFC\xEA\xEE \xF1 \xE4\xE5\xEC\xEE)."
            : "ORIGINAL: Fallout 1 as it came out in 1997 - its story and rules (with the engine's bugs fixed), plus co-op. For purists.\nFALLOUT FIXT +: the big fan fix pack (hundreds of bugs fixed, cut content put back) plus all of this mod's extras (doors, push, Take All, survival, tough enemies...). Every extra can be switched off in SETTINGS > IMPROVEMENTS. The best pick for a first co-op run.\nTHE 1997 DEMO: the free demo (Scrapheap, you play Max Stone). Short; friends can join it too (THE 1997 DEMO > JOIN A FRIEND).\nIn co-op everybody should pick the same version as the host: a friend in another version gets a warning (the demo only plays with the demo).",
        NULL,
    };
    const int count = 12;
    int selected = topic >= 0 && topic < count - 1 ? topic : 0;
    for (;;) {
        int choice = main_menu_list(russian ? "\xCF\xCE\xCC\xCE\xD9\xDC" : "HELP", labels, abouts, count, selected);
        if (choice < 0 || choice == count - 1) {
            return;
        }
        selected = choice;
    }
}

static void main_menu_help()
{
    main_menu_help_open(0);
}

// Coop: the very first start shows what the mod is (HELP's first page; F9 > HELP has it later).
void main_menu_first_start_welcome()
{
    int seen = 0;
    config_get_value(&game_config, "improvements", "welcome_seen", &seen);
    if (seen != 0 || autotest_active()) {
        return;
    }
    config_set_value(&game_config, "improvements", "welcome_seen", 1);
    gconfig_save();
    main_menu_help_open(0);
}

// Coop: a choice of a few entries (the mod menu, the version picker...), in the list look.
// Returns the chosen entry's index (keys 1, 2...), or -1 for Escape.
static int main_menu_choice(const char* title, const char* const* labels, int count)
{
    return main_menu_list(title, labels, NULL, count, 0);
}

// Coop: a one-line notice box while something slow runs (asking GitHub, downloading).
static int main_menu_notice(const char* text)
{
    const int width = 420;
    const int height = 50;
    int win = win_add((screenGetWidth() - width) / 2, (screenGetHeight() - height) / 2, width, height, colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win != -1) {
        unsigned char* buf = win_get_buf(win);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, colorTable[21091]);
        int oldFont = text_curr();
        text_font(101);
        text_to_buf(buf + width * 20 + (width - text_width(text)) / 2, text, width - 20, width, colorTable[32767]);
        text_font(oldFont);
        win_draw(win);
        renderPresent();
    }
    return win;
}

// Coop: UPDATE in the mod menu: the newest release of the mod from GitHub, put in place once the game closes
// (saves, settings, achievements, co-op characters and your own maps are kept). Returns true when the game must
// close for the update.
static bool main_menu_update()
{
    const bool russian = main_menu_russian();
    int notice = main_menu_notice(russian ? "\xCF\xF0\xEE\xE2\xE5\xF0\xEA\xE0 \xEE\xE1\xED\xEE\xE2\xEB\xE5\xED\xE8\xE9..." : "Checking for updates...");
    UpdaterRelease release;
    std::string error;
    bool fetched = updater_fetch_latest(&release, &error);
    if (notice != -1) {
        win_delete(notice);
    }
    char line[160];
    char about[1200];
    const char* title = russian ? "\xCE\xC1\xCD\xCE\xC2\xCB\xC5\xCD\xC8\xC5" : "UPDATE";
    if (!fetched) {
        snprintf(about, sizeof(about), russian ? "\xCD\xE5 \xF3\xE4\xE0\xEB\xEE\xF1\xFC \xEF\xF0\xEE\xE2\xE5\xF0\xE8\xF2\xFC \xEE\xE1\xED\xEE\xE2\xEB\xE5\xED\xE8\xFF: %s." : "Couldn't check for updates: %s.", error.c_str());
        const char* labels[] = { russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK" };
        const char* abouts[] = { about };
        main_menu_list(title, labels, abouts, 1, 0);
        return false;
    }
    if (updater_compare(release.tag.c_str(), updater_current_version()) <= 0) {
        snprintf(about, sizeof(about), russian ? "\xD3 \xE2\xE0\xF1 \xF1\xE0\xEC\xE0\xFF \xED\xEE\xE2\xE0\xFF \xE2\xE5\xF0\xF1\xE8\xFF \xEC\xEE\xE4\xE0 (%s)." : "You have the newest version of the mod (%s).", updater_current_version());
        const char* labels[] = { russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK" };
        const char* abouts[] = { about };
        main_menu_list(title, labels, abouts, 1, 0);
        return false;
    }
    snprintf(line, sizeof(line), russian ? "\xD1\xCA\xC0\xD7\xC0\xD2\xDC \xC8 \xD3\xD1\xD2\xC0\xCD\xCE\xC2\xC8\xD2\xDC %s" : "DOWNLOAD AND INSTALL %s", release.tag.c_str());
    snprintf(about, sizeof(about), russian
            ? "\xC5\xF1\xF2\xFC \xED\xEE\xE2\xE0\xFF \xE2\xE5\xF0\xF1\xE8\xFF: %s (\xF3 \xE2\xE0\xF1 %s). \xC8\xE3\xF0\xE0 \xE7\xE0\xEA\xF0\xEE\xE5\xF2\xF1\xFF, \xEE\xE1\xED\xEE\xE2\xE8\xF2\xF1\xFF \xE8 \xE7\xE0\xEF\xF3\xF1\xF2\xE8\xF2\xF1\xFF \xF1\xED\xEE\xE2\xE0. \xD1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xFF, \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE8, \xE4\xEE\xF1\xF2\xE8\xE6\xE5\xED\xE8\xFF, \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE8 \xE8 \xE2\xE0\xF8\xE8 \xEA\xE0\xF0\xF2\xFB \xEE\xF1\xF2\xE0\xED\xF3\xF2\xF1\xFF.\n%s"
            : "A new version is out: %s (you have %s). The game closes, updates and starts again. Saves, settings, achievements, characters and your own maps stay.\n%s",
        release.tag.c_str(), updater_current_version(), release.notes.substr(0, 700).c_str());
    const char* labels[] = { line, russian ? "\xCD\xC5 \xD1\xC5\xC9\xD7\xC0\xD1" : "NOT NOW" };
    const char* abouts[] = { about, about };
    if (main_menu_list(title, labels, abouts, 2, 0) != 0) {
        return false;
    }
    compat_mkdir("UPDATE");
    notice = main_menu_notice(russian ? "\xC7\xE0\xE3\xF0\xF3\xE7\xEA\xE0 \xEE\xE1\xED\xEE\xE2\xEB\xE5\xED\xE8\xFF..." : "Downloading the update...");
    std::string zip = "UPDATE\\FalloutCoopMod.zip";
    bool done = updater_download(release.zipUrl, zip, &error) && updater_start_install(zip, &error);
    if (notice != -1) {
        win_delete(notice);
    }
    if (!done) {
        snprintf(about, sizeof(about), russian ? "\xCE\xE1\xED\xEE\xE2\xEB\xE5\xED\xE8\xE5 \xED\xE5 \xF3\xE4\xE0\xEB\xEE\xF1\xFC: %s." : "The update failed: %s.", error.c_str());
        const char* backLabels[] = { russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK" };
        const char* backAbouts[] = { about };
        main_menu_list(title, backLabels, backAbouts, 1, 0);
        return false;
    }
    return true;
}

// Coop: EXTRAS > ARENA (TEST): which combat mode to try against the bot. The main menu result, or -1 for Back.
static int main_menu_arena_mode()
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xCF\xCE\xD8\xC0\xC3\xCE\xC2\xDB\xC9, \xD1\xCA\xCE\xD0\xCE\xD1\xD2\xDC \xD2\xD3\xD0\xC1\xCE" : "TURN-BASED, TURBO SPEED",
        russian ? "\xCD\xC5\xCF\xD0\xC5\xD0\xDB\xC2\xCD\xDB\xC5 \xD5\xCE\xC4\xDB" : "CONTINUOUS TURN-BASED",
        russian ? "\xCA\xCE\xCC\xC0\xCD\xC4\xCD\xDB\xC9 \xC1\xCE\xC9: \xD2\xD3\xD0\xC1\xCE" : "TEAM FIGHT: TURBO",
        russian ? "\xCA\xCE\xCC\xC0\xCD\xC4\xCD\xDB\xC9 \xC1\xCE\xC9: \xCD\xC5\xCF\xD0\xC5\xD0\xDB\xC2\xCD\xDB\xC5 \xD5\xCE\xC4\xDB" : "TEAM FIGHT: CONTINUOUS TURNS",
        russian ? "\xD6\xC0\xD0\xDC \xC3\xCE\xD0\xDB: \xD2\xD3\xD0\xC1\xCE" : "KING OF THE HILL: TURBO",
        russian ? "\xD6\xC0\xD0\xDC \xC3\xCE\xD0\xDB: \xCD\xC5\xCF\xD0\xC5\xD0\xDB\xC2\xCD\xDB\xC5 \xD5\xCE\xC4\xDB" : "KING OF THE HILL: CONTINUOUS TURNS",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "\xCF\xF0\xEE\xF2\xE8\xE2 \xE1\xEE\xF2\xE0. \xCE\xE1\xFB\xF7\xED\xFB\xE9 \xE1\xEE\xE9 Fallout \xEF\xEE \xEE\xF7\xE5\xF0\xE5\xE4\xE8, \xED\xEE \xE2\xF1\xE5 \xE0\xED\xE8\xEC\xE0\xF6\xE8\xE8 \xE8 \xEF\xE0\xF3\xE7\xFB \xE2 \xE1\xEE\xFE - \xEA\xE0\xEA \xED\xE0 \xEF\xF0\xE0\xE2\xEE\xEC \xEA\xF0\xE0\xFE \xEF\xEE\xEB\xE7\xF3\xED\xEA\xE0 \xD1\xCA\xCE\xD0\xCE\xD1\xD2\xDC \xC1\xCE\xDF (\xD2\xD3\xD0\xC1\xCE)."
                : "Against a bot. Ordinary Fallout turns, but every combat animation and pause as at the far right of the COMBAT SPEED slider (TURBO).",
        russian ? "\xCF\xF0\xEE\xF2\xE8\xE2 \xE1\xEE\xF2\xE0. \xCD\xE8\xEA\xF2\xEE \xED\xE5 \xE6\xE4\xE5\xF2 \xF1\xE2\xEE\xE5\xE3\xEE \xF5\xEE\xE4\xE0: \xEE\xF7\xEA\xE8 \xE4\xE5\xE9\xF1\xF2\xE2\xE8\xFF \xF3 \xE2\xF1\xE5\xF5 \xEA\xEE\xEF\xFF\xF2\xF1\xFF \xF1\xEE \xE2\xF0\xE5\xEC\xE5\xED\xE5\xEC \xE8 \xF2\xF0\xE0\xF2\xFF\xF2\xF1\xFF, \xEA\xEE\xE3\xE4\xE0 \xF5\xE2\xE0\xF2\xE0\xE5\xF2. \xCB\xEE\xE2\xEA\xEE\xF1\xF2\xFC - \xF1\xEA\xEE\xEB\xFC\xEA\xEE \xEE\xF7\xEA\xEE\xE2 (\xEA\xE0\xEA \xE2 \xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB\xE5), \xD0\xE5\xE0\xEA\xF6\xE8\xFF - \xEA\xF2\xEE \xF5\xEE\xE4\xE8\xF2 \xEF\xE5\xF0\xE2\xFB\xEC."
                : "Against a bot. Nobody waits for a turn: everyone's action points fill up over time and are spent whenever there are enough. Agility is how many (as in the original), Sequence who goes first.",
        russian ? "\xC8\xE3\xF0\xEE\xEA\xE8 \xEF\xF0\xEE\xF2\xE8\xE2 \xE8\xE3\xF0\xEE\xEA\xEE\xE2, \xEA\xEE\xEC\xE0\xED\xE4\xE0 A \xEF\xF0\xEE\xF2\xE8\xE2 \xEA\xEE\xEC\xE0\xED\xE4\xFB B, \xEF\xEE \xF0\xE0\xF3\xED\xE4\xE0\xEC \xF1\xEE \xF1\xF7\xE5\xF2\xEE\xEC. \xC2\xFB \xF1\xEE\xE7\xE4\xE0\xE5\xF2\xE5 \xE8\xE3\xF0\xF3, \xE4\xF0\xF3\xE7\xFC\xFF \xE7\xE0\xF5\xEE\xE4\xFF\xF2 \xF7\xE5\xF0\xE5\xE7 \xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2 > \xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF \xCA \xC4\xD0\xD3\xC3\xD3. \xCA\xEE\xEC\xE0\xED\xE4\xFB \xE4\xE5\xEB\xFF\xF2\xF1\xFF \xEF\xEE \xEE\xF7\xE5\xF0\xE5\xE4\xE8 \xE2\xF5\xEE\xE4\xE0. \xCF\xF0\xEE\xE8\xE3\xF0\xE0\xE2\xF8\xE8\xE9 \xF0\xE0\xF3\xED\xE4 \xEF\xE0\xE4\xE0\xE5\xF2 \xE1\xE5\xE7 \xF1\xEE\xE7\xED\xE0\xED\xE8\xFF \xE8 \xE2\xF1\xF2\xE0\xE5\xF2 \xEA \xF1\xEB\xE5\xE4\xF3\xFE\xF9\xE5\xEC\xF3. \xC1\xEE\xE9 \xEF\xEE\xF8\xE0\xE3\xEE\xE2\xFB\xE9 \xED\xE0 \xF1\xEA\xEE\xF0\xEE\xF1\xF2\xE8 \xD2\xD3\xD0\xC1\xCE."
                : "Players against players, team A against team B, in rounds with a score. You host, friends join with CO-OP > JOIN A FRIEND; teams are split by the order of joining. A beaten player goes down and gets up for the next round. Turn-based at TURBO speed.",
        russian ? "\xD2\xEE \xE6\xE5 \xF1\xE0\xEC\xEE\xE5, \xED\xEE \xF1 \xED\xE5\xEF\xF0\xE5\xF0\xFB\xE2\xED\xFB\xEC\xE8 \xF5\xEE\xE4\xE0\xEC\xE8: \xE2\xF1\xE5 \xE4\xE5\xE9\xF1\xF2\xE2\xF3\xFE\xF2, \xEA\xE0\xEA \xF2\xEE\xEB\xFC\xEA\xEE \xED\xE0\xEA\xEE\xEF\xE8\xEB\xE8 \xEE\xF7\xEA\xE8, \xED\xE8\xEA\xF2\xEE \xED\xE8\xEA\xEE\xE3\xEE \xED\xE5 \xE6\xE4\xE5\xF2."
                : "The same, with continuous turns: everyone acts as soon as they have the points, nobody waits for anybody.",
        russian ? "\xD2\xE5 \xE6\xE5 \xE4\xE2\xE5 \xEA\xEE\xEC\xE0\xED\xE4\xFB, \xED\xEE \xE1\xEE\xE9 \xEE\xE4\xE8\xED \xE8 \xE4\xEE\xEB\xE3\xE8\xE9: \xE2 \xF6\xE5\xED\xF2\xF0\xE5 \xE0\xF0\xE5\xED\xFB \xF5\xEE\xEB\xEC, \xEE\xE1\xEB\xEE\xE6\xE5\xED\xED\xFB\xE9 \xEA\xE0\xEC\xED\xFF\xEC\xE8. \xCA\xE0\xE6\xE4\xFB\xE9 \xF0\xE0\xF3\xED\xE4 \xE1\xEE\xFF \xEA\xEE\xEC\xE0\xED\xE4\xE0, \xEA\xEE\xF2\xEE\xF0\xE0\xFF \xEE\xE4\xED\xE0 \xF1\xF2\xEE\xE8\xF2 \xED\xE0 \xF5\xEE\xEB\xEC\xE5, \xEF\xEE\xEB\xF3\xF7\xE0\xE5\xF2 \xEE\xF7\xEA\xEE; \xEA\xF2\xEE \xEF\xE5\xF0\xE2\xFB\xEC \xED\xE0\xE1\xE5\xF0\xB8\xF2 15 -- \xE2\xFB\xE8\xE3\xF0\xE0\xEB \xEC\xE0\xF2\xF7. \xD3\xEF\xE0\xE2\xF8\xE8\xE9 \xE2\xF1\xF2\xE0\xB8\xF2 \xF7\xE5\xF0\xE5\xE7 \xE4\xE2\xE0 \xF0\xE0\xF3\xED\xE4\xE0 \xF3 \xF1\xE2\xEE\xE5\xE3\xEE \xEA\xF0\xE0\xFF \xE0\xF0\xE5\xED\xFB. \xCF\xEE\xF8\xE0\xE3\xEE\xE2\xFB\xE9 \xE1\xEE\xE9 \xED\xE0 \xF1\xEA\xEE\xF0\xEE\xF1\xF2\xE8 \xD2\xD3\xD0\xC1\xCE."
                : "The same two teams, but one long fight: a hill ringed with rocks in the middle of the arena. Every combat round, the team that alone stands on it scores a point; first to 15 wins the match. A beaten player gets up two rounds later at the team's edge of the arena. Turn-based at TURBO speed.",
        russian ? "\xD2\xEE \xE6\xE5 \xF1\xE0\xEC\xEE\xE5, \xF1 \xED\xE5\xEF\xF0\xE5\xF0\xFB\xE2\xED\xFB\xEC\xE8 \xF5\xEE\xE4\xE0\xEC\xE8: \xF0\xE0\xF3\xED\xE4 -- \xEA\xE0\xE6\xE4\xFB\xE5 5 \xF1\xE5\xEA\xF3\xED\xE4."
                : "The same, with continuous turns: a round every 5 seconds.",
        NULL,
    };
    int choice = main_menu_list(russian ? "\xC0\xD0\xC5\xCD\xC0" : "ARENA", labels, abouts, 7, 0);
    switch (choice) {
    case 0:
        return MAIN_MENU_ARENA_TURBO;
    case 1:
        return MAIN_MENU_ARENA_CTB;
    case 2:
        return MAIN_MENU_ARENA_PVP_TURBO;
    case 3:
        return MAIN_MENU_ARENA_PVP_CTB;
    case 4:
        return MAIN_MENU_ARENA_KOTH_TURBO;
    case 5:
        return MAIN_MENU_ARENA_KOTH_CTB;
    }
    return -1;
}

// Coop: EXTRAS on the main menu: achievements, help and the update stay in here; the intro, the credits (and the
// update, which closes the game) return the main menu result to act on, -1 for Back.
int main_menu_extras()
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xC4\xCE\xD1\xD2\xC8\xC6\xC5\xCD\xC8\xDF" : "ACHIEVEMENTS",
        russian ? "\xCF\xCE\xCC\xCE\xD9\xDC" : "HELP",
        russian ? "\xCE\xC1\xCD\xCE\xC2\xCB\xC5\xCD\xC8\xC5" : "CHECK FOR AN UPDATE",
        russian ? "\xC2\xD1\xD2\xD3\xCF\xC8\xD2\xC5\xCB\xDC\xCD\xDB\xC9 \xD0\xCE\xCB\xC8\xCA" : "WATCH THE INTRO",
        russian ? "\xD2\xC8\xD2\xD0\xDB" : "CREDITS",
        russian ? "\xC0\xD0\xC5\xCD\xC0 (\xD2\xC5\xD1\xD2)" : "ARENA (TEST)",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "\xD7\xF2\xEE \xE2\xFB \xF3\xE6\xE5 \xF1\xE4\xE5\xEB\xE0\xEB\xE8 \xE2 \xEC\xEE\xE4\xE5 \xE8 \xF7\xF2\xEE \xE5\xF9\xE5 \xEC\xEE\xE6\xED\xEE." : "What you have done in the mod so far, and what is still to do.",
        russian ? "\xD7\xF2\xEE \xFD\xF2\xEE \xE7\xE0 \xEC\xEE\xE4, \xEA\xE0\xEA \xE8\xE3\xF0\xE0\xF2\xFC \xE2\xEC\xE5\xF1\xF2\xE5, \xF1\xEF\xEE\xF1\xEE\xE1\xFB \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE5\xED\xE8\xFF, \xEA\xEB\xE0\xE2\xE8\xF8\xE8, \xF0\xE5\xE4\xE0\xEA\xF2\xEE\xF0." : "What this mod is, how to play together, the ways to connect, keys, the editor.",
        russian ? "\xCF\xF0\xEE\xE2\xE5\xF0\xE8\xF2\xFC, \xE2\xFB\xF8\xEB\xE0 \xEB\xE8 \xED\xEE\xE2\xE0\xFF \xE2\xE5\xF0\xF1\xE8\xFF \xEC\xEE\xE4\xE0, \xE8 \xF3\xF1\xF2\xE0\xED\xEE\xE2\xE8\xF2\xFC \xE5\xE5. \xD1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xFF \xE8 \xE2\xE0\xF8\xE8 \xEA\xE0\xF0\xF2\xFB \xEE\xF1\xF2\xE0\xED\xF3\xF2\xF1\xFF." : "See whether a new version of the mod is out, and install it. Saves and your own maps stay.",
        russian ? "\xC2\xF1\xF2\xF3\xEF\xE8\xF2\xE5\xEB\xFC\xED\xFB\xE9 \xF0\xEE\xEB\xE8\xEA Fallout 1997 \xE3\xEE\xE4\xE0." : "The intro movie of Fallout (1997).",
        russian ? "\xCA\xF2\xEE \xF1\xE4\xE5\xEB\xE0\xEB Fallout. Shift + \xEA\xEB\xE8\xEA - \xF6\xE8\xF2\xE0\xF2\xFB." : "Who made Fallout.",
        russian ? "\xC1\xEE\xE9 \xF1 \xE1\xEE\xF2\xEE\xEC \xE2 \xEF\xF3\xF1\xF2\xFB\xED\xE5, \xF7\xF2\xEE\xE1\xFB \xEF\xEE\xEF\xF0\xEE\xE1\xEE\xE2\xE0\xF2\xFC \xF0\xE5\xE6\xE8\xEC\xFB \xE1\xEE\xFF: \xEF\xEE\xF8\xE0\xE3\xEE\xE2\xFB\xE9 \xED\xE0 \xF1\xEA\xEE\xF0\xEE\xF1\xF2\xE8 \xD2\xD3\xD0\xC1\xCE \xE8\xEB\xE8 \xED\xE5\xEF\xF0\xE5\xF0\xFB\xE2\xED\xFB\xE5 \xF5\xEE\xE4\xFB." : "A fight against a bot in the desert, to try the combat modes: turn-based at TURBO speed, or continuous turns.",
        NULL,
    };
    int last = 0;
    for (;;) {
        int choice = main_menu_list(russian ? "\xC4\xCE\xCF\xCE\xCB\xCD\xC5\xCD\xC8\xDF" : "EXTRAS", labels, abouts, 7, last);
        last = choice >= 0 ? choice : last;
        switch (choice) {
        case 0:
            achieve_show_list();
            continue;
        case 1:
            main_menu_help();
            continue;
        case 2:
            if (main_menu_update()) {
                return MAIN_MENU_EXIT;
            }
            continue;
        case 3:
            return MAIN_MENU_INTRO;
        case 4:
            return MAIN_MENU_CREDITS;
        case 5: {
            int mode = main_menu_arena_mode();
            if (mode >= 0) {
                return mode;
            }
            continue;
        }
        default:
            return -1;
        }
    }
}

// Coop: F9 on the main menu (not shown anywhere): the old mod menu's entries in their old order. Returns the main
// menu result, or -1.
static int main_menu_quick_list()
{
    const char* const labels[] = { "CO-OP", "MAP EDITOR", "THE 1997 DEMO", "ACHIEVEMENTS", "HELP", "UPDATE", "BACK" };
    const int results[] = { MAIN_MENU_COOP, MAIN_MENU_EDITOR, MAIN_MENU_DEMO, -2, -3, -4, -1 };
    for (;;) {
        int choice = main_menu_list("F9", labels, NULL, 7, 0);
        int result = choice >= 0 ? results[choice] : -1;
        if (result == -2) {
            achieve_show_list();
        } else if (result == -3) {
            main_menu_help();
        } else if (result == -4) {
            if (main_menu_update()) {
                return MAIN_MENU_EXIT;
            }
        } else {
            return result;
        }
    }
}

// Coop: PLAY GAME: which Fallout (the original, Fallout Fixt, the 1997 demo), then a new game or a save. *version
// comes in as the one running now (0 original, 1 Fixt) and goes out as the one picked. Returns 0 new game, 1 load
// a game, 2 the demo, -1 Back.
int main_menu_play(int* version)
{
    const bool russian = main_menu_russian();
    int picked = *version;
    for (;;) {
        const char* const versionLabels[] = {
            *version == 0 ? (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB (\xD1\xC5\xC9\xD7\xC0\xD1)" : "ORIGINAL (NOW)") : (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB" : "ORIGINAL"),
            *version == 1 ? (russian ? "FALLOUT FIXT + (\xD1\xC5\xC9\xD7\xC0\xD1)" : "FALLOUT FIXT + (NOW)") : "FALLOUT FIXT +",
            russian ? "\xC4\xC5\xCC\xCE 1997 \xC3\xCE\xC4\xC0" : "THE 1997 DEMO",
            russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
        };
        const char* const versionAbouts[] = {
            russian ? "Fallout \xEA\xE0\xEA \xE2 1997 \xE3\xEE\xE4\xF3 (\xF1 \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xFF\xEC\xE8 \xEE\xF8\xE8\xE1\xEE\xEA). \xCD\xEE\xE2\xF8\xE5\xF1\xF2\xE2\xE0 \xEC\xEE\xE4\xE0 \xE2\xFB\xEA\xEB\xFE\xF7\xE5\xED\xFB." : "Fallout as in 1997 (with bug fixes). The mod's extras are off.",
            russian ? "Fallout Fixt: \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xFF, \xE2\xFB\xF0\xE5\xE7\xE0\xED\xED\xFB\xE9 \xEA\xEE\xED\xF2\xE5\xED\xF2 \xE8 \xE2\xF1\xE5 \xED\xEE\xE2\xF8\xE5\xF1\xF2\xE2\xE0 \xEC\xEE\xE4\xE0 (\xE8\xF5 \xEC\xEE\xE6\xED\xEE \xE2\xFB\xEA\xEB\xFE\xF7\xE8\xF2\xFC \xE2 \xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF\xD5)." : "Fallout Fixt: fixes, restored content and all of the mod's extras (each can be switched off in IMPROVEMENTS).",
            russian ? "\xC4\xE5\xEC\xEE\xE2\xE5\xF0\xF1\xE8\xFF Fallout 1997 \xE3\xEE\xE4\xE0: \xD1\xE2\xE0\xEB\xEA\xE0, \xEE\xF2\xE4\xE5\xEB\xFC\xED\xFB\xE9 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6. \xCD\xE0\xF7\xE8\xED\xE0\xE5\xF2\xF1\xFF \xF1\xF0\xE0\xE7\xF3." : "The 1997 Fallout demo: Junktown (Scrapheap), its own character. It starts right away.",
            NULL,
        };
        main_menu_next_help = 10;
        int choice = main_menu_list(russian ? "\xCA\xC0\xCA\xCE\xC9 FALLOUT?" : "WHICH FALLOUT?", versionLabels, versionAbouts, 4, picked);
        if (choice < 0 || choice == 3) {
            return -1;
        }
        if (choice == 2) {
            return 2;
        }
        picked = choice;
        const char* const startLabels[] = {
            russian ? "\xCD\xCE\xC2\xC0\xDF \xC8\xC3\xD0\xC0" : "NEW GAME",
            russian ? "\xC7\xC0\xC3\xD0\xD3\xC7\xC8\xD2\xDC \xC8\xC3\xD0\xD3" : "LOAD A GAME",
            russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
        };
        const char* const startAbouts[] = {
            russian ? "\xCD\xEE\xE2\xFB\xE9 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6, \xF1 \xF1\xE0\xEC\xEE\xE3\xEE \xED\xE0\xF7\xE0\xEB\xE0. \xC5\xF1\xEB\xE8 \xE2\xFB\xE1\xF0\xE0\xED\xE0 \xE4\xF0\xF3\xE3\xE0\xFF \xE2\xE5\xF0\xF1\xE8\xFF, \xE8\xE3\xF0\xE0 \xF1\xED\xE0\xF7\xE0\xEB\xE0 \xEF\xE5\xF0\xE5\xF1\xF2\xF0\xEE\xE8\xF2\xF1\xFF \xED\xE0 \xED\xE5\xE5 (\xED\xE5\xF1\xEA\xEE\xEB\xFC\xEA\xEE \xF1\xE5\xEA\xF3\xED\xE4)." : "A new character, from the very start. When another version is picked, the game first rebuilds itself on it (a few seconds).",
            russian ? "\xCE\xE4\xED\xEE \xE8\xE7 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xE9 \xFD\xF2\xEE\xE9 \xE2\xE5\xF0\xF1\xE8\xE8." : "One of this version's saves.",
            NULL,
        };
        main_menu_next_help = 1;
        int start = main_menu_list(choice == 1 ? "FALLOUT FIXT +" : (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB" : "ORIGINAL"), startLabels, startAbouts, 3, 0);
        if (start == 0 || start == 1) {
            *version = choice;
            return start;
        }
    }
}

// Coop: the 1997 demo -- alone, hosting it for friends, or joining a friend's. 0 alone, 1 host, 2 join, -1 Back.
int main_menu_demo_mode()
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xC8\xC3\xD0\xC0\xD2\xDC \xCE\xC4\xCD\xCE\xCC\xD3" : "PLAY ALONE",
        russian ? "\xD1\xCE\xC7\xC4\xC0\xD2\xDC \xD1\xCE\xC2\xCC\xC5\xD1\xD2\xCD\xD3\xDE \xC8\xC3\xD0\xD3" : "HOST A CO-OP GAME",
        russian ? "\xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF \xCA \xC4\xD0\xD3\xC3\xD3" : "JOIN A FRIEND",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "\xC4\xE5\xEC\xEE \xEE\xE4\xED\xEE\xEC\xF3, \xEA\xE0\xEA \xE2 1997 \xE3\xEE\xE4\xF3." : "The demo on your own, as in 1997.",
        russian ? "\xC4\xE5\xEC\xEE \xE4\xEB\xFF \xE4\xF0\xF3\xE7\xE5\xE9: \xEE\xED\xE8 \xE2\xFB\xE1\xE8\xF0\xE0\xFE\xF2 \xC4\xC5\xCC\xCE 1997 \xC3\xCE\xC4\xC0 > \xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF \xCA \xC4\xD0\xD3\xC3\xD3." : "The demo, open to friends: they pick THE 1997 DEMO > JOIN A FRIEND.",
        russian ? "\xC2 \xE4\xE5\xEC\xEE \xE4\xF0\xF3\xE3\xE0 (\xEE\xED \xE4\xEE\xEB\xE6\xE5\xED \xE2\xFB\xE1\xF0\xE0\xF2\xFC \xD1\xCE\xC7\xC4\xC0\xD2\xDC \xD1\xCE\xC2\xCC\xC5\xD1\xD2\xCD\xD3\xDE \xC8\xC3\xD0\xD3)." : "Into a friend's demo (they pick HOST A CO-OP GAME).",
        NULL,
    };
    main_menu_next_help = 10;
    int choice = main_menu_list(russian ? "\xC4\xC5\xCC\xCE 1997 \xC3\xCE\xC4\xC0" : "THE 1997 DEMO", labels, abouts, 4, 0);
    return choice >= 0 && choice <= 2 ? choice : -1;
}

// Coop: GAME MODES, after New Game and before the character is made: the two difficulties (every version), and
// in Fallout Fixt the mod's modes. Returns false for Back.
bool main_menu_game_modes()
{
    const bool russian = main_menu_russian();
    const bool fixt = game_fixt_version;
    static bool hardcore = false;
    static bool survival = false;
    static bool pickWater = false;
    static bool myMaps = false;
    static bool ctb = false;
    int gameDifficulty = options_get_game_difficulty();
    int combatDifficulty = options_get_combat_difficulty();
    const char* const gameNames[3][2] = { { "EASY", "\xCB\xC5\xC3\xCA\xC0\xDF" }, { "NORMAL", "\xCD\xCE\xD0\xCC\xC0\xCB\xDC\xCD\xC0\xDF" }, { "HARD", "\xD2\xD0\xD3\xC4\xCD\xC0\xDF" } };
    const char* const combatNames[3][2] = { { "WIMPY", "\xD1\xCB\xC0\xC1\xC0\xDF" }, { "NORMAL", "\xCD\xCE\xD0\xCC\xC0\xCB\xDC\xCD\xC0\xDF" }, { "ROUGH", "\xC6\xC5\xD1\xD2\xCA\xC0\xDF" } };
    const char* on = russian ? "\xC2\xCA\xCB" : "ON";
    const char* off = russian ? "\xC2\xDB\xCA\xCB" : "OFF";
    // Rows: 0 game difficulty, 1 combat difficulty, then (Fixt) 2 hardcore, 3 survival, 4 water, 7 my maps; START; BACK.
    int selected = 0;
    for (;;) {
        char rows[7][96];
        const char* labels[10];
        const char* abouts[10];
        int kinds[10];
        int count = 0;
        snprintf(rows[0], sizeof(rows[0]), "%s: %s", russian ? "\xD1\xCB\xCE\xC6\xCD\xCE\xD1\xD2\xDC \xC8\xC3\xD0\xDB" : "GAME DIFFICULTY", gameNames[gameDifficulty][russian ? 1 : 0]);
        snprintf(rows[1], sizeof(rows[1]), "%s: %s", russian ? "\xD1\xCB\xCE\xC6\xCD\xCE\xD1\xD2\xDC \xC1\xCE\xDF" : "COMBAT DIFFICULTY", combatNames[combatDifficulty][russian ? 1 : 0]);
        snprintf(rows[2], sizeof(rows[2]), "%s: %s", russian ? "\xD5\xC0\xD0\xC4\xCA\xCE\xD0" : "HARDCORE", hardcore ? on : off);
        snprintf(rows[3], sizeof(rows[3]), "%s: %s", russian ? "\xC2\xDB\xC6\xC8\xC2\xC0\xCD\xC8\xC5" : "SURVIVAL", survival ? on : off);
        snprintf(rows[5], sizeof(rows[5]), "%s: %s", russian ? "\xCC\xCE\xC8 \xCA\xC0\xD0\xD2\xDB" : "MY MAPS", myMaps ? on : off);
        snprintf(rows[4], sizeof(rows[4]), "%s: %s", russian ? "\xD1\xC2\xCE\xC9 \xD1\xD0\xCE\xCA \xC4\xCB\xDF \xC2\xCE\xC4\xDB" : "PICK THE WATER DEADLINE", pickWater ? on : off);
        snprintf(rows[6], sizeof(rows[6]), "%s: %s", russian ? "\xCD\xC5\xCF\xD0\xC5\xD0\xDB\xC2\xCD\xDB\xC5 \xD5\xCE\xC4\xDB" : "CONTINUOUS TURNS", ctb ? on : off);
        const char* rowAbouts[7] = {
            russian ? "\xD1\xEB\xEE\xE6\xED\xEE\xF1\xF2\xFC \xE8\xE3\xF0\xFB: \xED\xE0\xE2\xFB\xEA\xE8, \xEF\xF0\xEE\xE2\xE5\xF0\xEA\xE8 \xE8 \xF2\xEE\xF0\xE3\xEE\xE2\xEB\xFF. \xCB\xE5\xE3\xEA\xE0\xFF - \xED\xE0\xE2\xFB\xEA\xE8 \xF1\xE8\xEB\xFC\xED\xE5\xE5 \xE8 \xF6\xE5\xED\xFB \xED\xE8\xE6\xE5, \xF2\xF0\xF3\xE4\xED\xE0\xFF - \xED\xE0\xEE\xE1\xEE\xF0\xEE\xF2. \xC5\xE5 \xEC\xEE\xE6\xED\xEE \xEF\xEE\xEC\xE5\xED\xFF\xF2\xFC \xEF\xEE\xF2\xEE\xEC \xE2 \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE0\xF5."
                    : "Game difficulty: skills, checks and trading. Easy makes skills stronger and prices lower, Hard the other way round. It can be changed later in the Preferences.",
            russian ? "\xD1\xEB\xEE\xE6\xED\xEE\xF1\xF2\xFC \xE1\xEE\xFF: \xED\xE0\xF1\xEA\xEE\xEB\xFC\xEA\xEE \xEC\xE5\xF2\xEA\xEE \xE8 \xE1\xEE\xEB\xFC\xED\xEE \xE1\xFC\xFE\xF2 \xE2\xF0\xE0\xE3\xE8. \xD1\xEB\xE0\xE1\xE0\xFF - \xEE\xED\xE8 \xEF\xF0\xEE\xEC\xE0\xF5\xE8\xE2\xE0\xFE\xF2\xF1\xFF \xF7\xE0\xF9\xE5 \xE8 \xE1\xFC\xFE\xF2 \xF1\xEB\xE0\xE1\xE5\xE5, \xE6\xE5\xF1\xF2\xEA\xE0\xFF - \xF2\xEE\xF7\xED\xE5\xE5 \xE8 \xF1\xE8\xEB\xFC\xED\xE5\xE5. \xC5\xE5 \xEC\xEE\xE6\xED\xEE \xEF\xEE\xEC\xE5\xED\xFF\xF2\xFC \xEF\xEE\xF2\xEE\xEC \xE2 \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE0\xF5."
                    : "Combat difficulty: how well and how hard enemies hit. Wimpy - they miss more and hit softer, Rough - they hit more often and harder. It can be changed later in the Preferences.",
            russian ? "\xC4\xEB\xFF \xF2\xE5\xF5, \xEA\xEE\xEC\xF3 \xE8\xE3\xF0\xE0 \xF1\xEB\xE8\xF8\xEA\xEE\xEC \xEB\xE5\xE3\xEA\xE0.\n- \xC2\xF0\xE0\xE3\xE8 \xED\xE8\xEA\xEE\xE3\xE4\xE0 \xED\xE5 \xF3\xE1\xE5\xE3\xE0\xFE\xF2: \xF0\xE0\xED\xE5\xED\xFB\xE5 \xE1\xFC\xFE\xF2\xF1\xFF \xE4\xEE \xEA\xEE\xED\xF6\xE0 \xE8 \xED\xE0\xEF\xE0\xE4\xE0\xFE\xF2 \xF1\xEE \xE2\xF1\xE5\xE9 \xFF\xF0\xEE\xF1\xF2\xFC\xFE (\xEA\xE0\xEA \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE0 Fixt \"\xE1\xE5\xF1\xF1\xF2\xF0\xE0\xF8\xED\xFB\xE9 \xC8\xC8\").\n- \xD3 \xE2\xF1\xE5\xF5 \xEE\xF1\xF2\xE0\xEB\xFC\xED\xFB\xF5 \xE2\xE4\xE2\xEE\xE5 \xE1\xEE\xEB\xFC\xF8\xE5 \xE7\xE4\xEE\xF0\xEE\xE2\xFC\xFF, \xF3 \xE2\xE0\xF8\xE8\xF5 \xF1\xEF\xF3\xF2\xED\xE8\xEA\xEE\xE2 (\xDF\xED, \xCF\xF1\xE8\xED\xE0...) \xE2 \xEF\xEE\xEB\xF2\xEE\xF0\xE0 \xF0\xE0\xE7\xE0. \xD3 \xE8\xE3\xF0\xEE\xEA\xEE\xE2 - \xEA\xE0\xEA \xEE\xE1\xFB\xF7\xED\xEE.\n\xD5\xEE\xF0\xEE\xF8\xEE \xE4\xEB\xFF \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE0, \xE3\xE4\xE5 \xEF\xEE \xEE\xE4\xED\xEE\xEC\xF3 \xE2\xF0\xE0\xE3\xF3 \xF1\xF2\xF0\xE5\xEB\xFF\xFE\xF2 \xED\xE5\xF1\xEA\xEE\xEB\xFC\xEA\xEE \xE8\xE3\xF0\xEE\xEA\xEE\xE2."
                    : "For when the game is too easy.\n- Enemies never flee: the wounded fight to the end and attack at full aggression (Fixt's \"Fearless AI\").\n- Everyone else has twice the hit points; your companions (Ian, Dogmeat...) half again as many. The players stay as they are.\nGood for co-op, where several players shoot at one enemy.",
            russian ? "\xC3\xEE\xEB\xEE\xE4 \xE8 \xE6\xE0\xE6\xE4\xE0, \xEC\xFF\xE3\xEA\xE8\xE5, \xEA\xE0\xEA \xE2 Fallout: New Vegas.\n- \xC6\xE0\xE6\xE4\xE0 \xF0\xE0\xF1\xF2\xE5\xF2 \xE2 \xEF\xF3\xF1\xF2\xEE\xF8\xE8 \xE8 \xE2 \xEF\xF3\xF2\xE8; \xE2 \xEA\xE0\xE6\xE4\xEE\xEC \xEE\xE1\xE8\xF2\xE0\xE5\xEC\xEE\xEC \xE3\xEE\xF0\xEE\xE4\xE5 \xE5\xF1\xF2\xFC \xE2\xEE\xE4\xE0, \xF4\xEB\xFF\xE3\xE8 \xF2\xE0\xEC \xED\xE0\xEF\xEE\xEB\xED\xFF\xFE\xF2\xF1\xFF.\n- \xC3\xEE\xEB\xEE\xE4 \xF0\xE0\xF1\xF2\xE5\xF2 \xEC\xE5\xE4\xEB\xE5\xED\xED\xEE \xE2\xE5\xE7\xE4\xE5; \xEF\xEE\xEC\xEE\xE3\xE0\xE5\xF2 \xEB\xFE\xE1\xE0\xFF \xE5\xE4\xE0 \xE8 \xEF\xE8\xF2\xFC\xE5.\n- \xD1 \xF1\xE5\xF0\xE5\xE4\xE8\xED\xFB \xF8\xEA\xE0\xEB\xFB - \xF8\xF2\xF0\xE0\xF4\xFB \xEA S.P.E.C.I.A.L. (\xED\xE5 \xE1\xEE\xEB\xFC\xF8\xE5 -3), \xEE\xF2 \xFD\xF2\xEE\xE3\xEE \xED\xE5 \xF3\xEC\xE8\xF0\xE0\xFE\xF2. \xCE\xF1\xEC\xEE\xF2\xF0\xE8\xF2\xE5 \xF1\xE5\xE1\xFF, \xF7\xF2\xEE\xE1\xFB \xF3\xE2\xE8\xE4\xE5\xF2\xFC, \xEA\xE0\xEA \xE2\xFB."
                    : "Hunger and thirst, mild, as in Fallout: New Vegas.\n- Thirst grows in the wasteland and on the road; every inhabited town has water and fills your flasks.\n- Hunger grows slowly everywhere; any food or drink helps.\n- From halfway on it costs S.P.E.C.I.A.L. (no more than -3), and it never kills. Look at yourself to see how you are doing.",
            russian ? "\xCE\xE1\xFB\xF7\xED\xEE \xE2\xEE\xE4\xFB \xE2 \xD3\xE1\xE5\xE6\xE8\xF9\xE5 13 \xF5\xE2\xE0\xF2\xE0\xE5\xF2 \xED\xE0 150 \xE4\xED\xE5\xE9 - \xEF\xEE\xF2\xEE\xEC \xED\xE0\xE9\xF2\xE8 \xE2\xEE\xE4\xFF\xED\xEE\xE9 \xF7\xE8\xEF \xF3\xE6\xE5 \xEF\xEE\xE7\xE4\xED\xEE.\n\xC5\xF1\xEB\xE8 \xE2\xEA\xEB\xFE\xF7\xE5\xED\xEE, \xF1\xF0\xE0\xE7\xF3 \xEF\xEE\xF1\xEB\xE5 \xED\xE0\xF7\xE0\xEB\xE0 \xE8\xE3\xF0\xFB \xEF\xEE\xFF\xE2\xE8\xF2\xF1\xFF \xEC\xE5\xED\xFE: \xE2\xFB\xE1\xE5\xF0\xE8\xF2\xE5 60, 90, 150, 240 \xE8\xEB\xE8 365 \xE4\xED\xE5\xE9, \xE8\xEB\xE8 \xE1\xE5\xE7 \xF1\xF0\xEE\xEA\xE0."
                    : "Vault 13's water normally lasts 150 days - after that it is too late to bring back a water chip.\nWhen this is on, a menu comes up right after the game starts: pick 60, 90, 150, 240 or 365 days, or no deadline.",
            russian ? "\xC2\xE0\xF8\xE5 \xE2 \xFD\xF2\xEE\xEC \xEF\xF0\xEE\xF5\xEE\xE6\xE4\xE5\xED\xE8\xE8: \xE2\xE0\xF8\xE8 \xEC\xE5\xF1\xF2\xE0 \xED\xE0 \xEA\xE0\xF0\xF2\xE5 \xEC\xE8\xF0\xE0, \xE2\xE0\xF8\xE8 \xE8\xE7\xEC\xE5\xED\xE5\xED\xED\xFB\xE5 \xEA\xEE\xEF\xE8\xE8 \xEA\xE0\xF0\xF2 \xE8\xE3\xF0\xFB (\xF0\xE5\xE4\xE0\xEA\xF2\xEE\xF0 \xEA\xE0\xF0\xF2) \xE8 \xF0\xE5\xEF\xEB\xE8\xEA\xE8 \xE2\xE0\xF8\xE8\xF5 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE5\xE9 \xED\xE0 \xEA\xE0\xF0\xF2\xE0\xF5 \xE8\xE3\xF0\xFB.\n\xC2\xFB\xEA\xEB\xFE\xF7\xE5\xED\xEE - \xE8\xE3\xF0\xE0 \xEA\xE0\xEA \xE5\xF1\xF2\xFC (\xEC\xE5\xF1\xF2\xE0 \xF1\xE0\xEC\xEE\xE3\xEE \xEC\xEE\xE4\xE0 \xEE\xF1\xF2\xE0\xFE\xF2\xF1\xFF). \xC2\xFB\xE1\xEE\xF0 \xF5\xF0\xE0\xED\xE8\xF2\xF1\xFF \xF1 \xEF\xF0\xEE\xF5\xEE\xE6\xE4\xE5\xED\xE8\xE5\xEC; \xE2 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE5 \xF1\xF7\xE8\xF2\xE0\xE5\xF2\xF1\xFF \xE2\xFB\xE1\xEE\xF0 \xF5\xEE\xF1\xF2\xE0."
                    : "Your own things in this playthrough: your places on the world map, your edited copies of the game's maps (map editor) and your characters' lines on the game's maps.\nOff - the game as it is (the mod's own places stay). The choice stays with the playthrough; in co-op the host's counts.",
            russian ? "\xC1\xEE\xE9 \xE1\xE5\xE7 \xEE\xF7\xE5\xF0\xE5\xE4\xE8 \xF5\xEE\xE4\xEE\xE2: \xEE\xF7\xEA\xE8 \xE4\xE5\xE9\xF1\xF2\xE2\xE8\xFF \xF3 \xE2\xF1\xE5\xF5 \xEA\xEE\xEF\xFF\xF2\xF1\xFF \xF1\xEE \xE2\xF0\xE5\xEC\xE5\xED\xE5\xEC, \xE8 \xEA\xE0\xE6\xE4\xFB\xE9 \xF5\xEE\xE4\xE8\xF2, \xEA\xE0\xEA \xF2\xEE\xEB\xFC\xEA\xEE \xED\xE0\xEA\xEE\xEF\xE8\xEB \xED\xE0 \xE4\xE5\xE9\xF1\xF2\xE2\xE8\xE5. \xC6\xE4\xE0\xF2\xFC \xF1\xE2\xEE\xE9 \xF5\xEE\xE4 \xED\xE5 \xED\xF3\xE6\xED\xEE.\n- \xCF\xEE\xEB\xED\xE0\xFF \xF8\xEA\xE0\xEB\xE0 - \xFD\xF2\xEE \xEE\xE1\xFB\xF7\xED\xFB\xE9 \xF5\xEE\xE4: \xEC\xE0\xEA\xF1\xE8\xEC\xF3\xEC \xEE\xF7\xEA\xEE\xE2 \xE4\xE5\xE9\xF1\xF2\xE2\xE8\xFF (\xCB\xEE\xE2\xEA\xEE\xF1\xF2\xFC, Action Boy) \xEA\xE0\xEA \xE2 \xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB\xE5, \xEA\xEE\xEF\xFF\xF2\xF1\xFF \xF3 \xE2\xF1\xE5\xF5 \xEE\xE4\xE8\xED\xE0\xEA\xEE\xE2\xEE \xE1\xFB\xF1\xF2\xF0\xEE; \xD0\xE5\xE0\xEA\xF6\xE8\xFF \xF0\xE5\xF8\xE0\xE5\xF2, \xF3 \xEA\xEE\xE3\xEE \xF8\xEA\xE0\xEB\xE0 \xE2 \xED\xE0\xF7\xE0\xEB\xE5 \xE1\xEE\xFF \xEF\xEE\xEB\xED\xE5\xE5.\n- \xCF\xE5\xF0\xEA\xE8 \xE8 \xEE\xF0\xF3\xE6\xE8\xE5 \xF0\xE0\xE1\xEE\xF2\xE0\xFE\xF2 \xEA\xE0\xEA \xF0\xE0\xED\xFC\xF8\xE5. \xC2\xF0\xE5\xEC\xFF \xE8\xE4\xE5\xF2 \xE8 \xE2 \xE8\xED\xE2\xE5\xED\xF2\xE0\xF0\xE5.\n\xD0\xE0\xE1\xEE\xF2\xE0\xE5\xF2 \xE8 \xE2 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE5: \xF0\xE5\xF8\xE0\xE5\xF2 \xF5\xEE\xF1\xF2, \xE4\xF0\xF3\xE7\xFC\xFF \xF5\xEE\xE4\xFF\xF2, \xEA\xEE\xE3\xE4\xE0 \xED\xE0\xEA\xEE\xEF\xFF\xF2 \xEE\xF7\xEA\xE8."
                    : "Combat without waiting for turns: everyone's action points fill up over time, and everyone acts as soon as they have enough.\n- A full bar is one ordinary turn: Maximum Action Points (Agility, Action Boy) as in the original, filling at the same pace for everyone; Sequence decides who starts with the fullest bar.\n- Perks and weapons work as before. Time runs on in the inventory too.\nWorks in co-op too: the host's choice counts, friends act whenever they have the points.",
        };
        for (int row = 0; row < 7; row++) {
            if (row >= 2 && !fixt) {
                break;
            }
            labels[count] = rows[row];
            abouts[count] = rowAbouts[row];
            kinds[count] = row == 5 ? 7 : (row == 6 ? 8 : row);
            count++;
        }
        labels[count] = russian ? "\xCD\xC0\xD7\xC0\xD2\xDC" : "START";
        abouts[count] = fixt
            ? (russian ? "\xC4\xE0\xEB\xFC\xF8\xE5 - \xF1\xEE\xE7\xE4\xE0\xED\xE8\xE5 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE0. \xD0\xE5\xE6\xE8\xEC\xFB \xEE\xF1\xF2\xE0\xED\xF3\xF2\xF1\xFF \xF1 \xFD\xF2\xE8\xEC \xEF\xF0\xEE\xF5\xEE\xE6\xE4\xE5\xED\xE8\xE5\xEC (\xE2 \xE5\xE3\xEE \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xFF\xF5); \xE2 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE5 \xE4\xE5\xE9\xF1\xF2\xE2\xF3\xFE\xF2 \xF0\xE5\xE6\xE8\xEC\xFB \xF5\xEE\xF1\xF2\xE0."
                       : "On to making the character. The modes stay with this playthrough (in its saves); in co-op the host's modes count.")
            : (russian ? "\xC4\xE0\xEB\xFC\xF8\xE5 - \xF1\xEE\xE7\xE4\xE0\xED\xE8\xE5 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE0." : "On to making the character.");
        kinds[count++] = 5;
        labels[count] = russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK";
        abouts[count] = NULL;
        kinds[count++] = 6;

        main_menu_next_help = 8;
        int choice = main_menu_list(russian ? (fixt ? "\xD0\xC5\xC6\xC8\xCC\xDB \xC8\xC3\xD0\xDB" : "\xCD\xCE\xC2\xC0\xDF \xC8\xC3\xD0\xC0") : (fixt ? "GAME MODES" : "NEW GAME"), labels, abouts, count, selected);
        if (choice < 0 || kinds[choice] == 6) {
            return false;
        }
        selected = choice;
        switch (kinds[choice]) {
        case 0:
            gameDifficulty = (gameDifficulty + 1) % 3;
            options_set_difficulties(gameDifficulty, combatDifficulty);
            break;
        case 1:
            combatDifficulty = (combatDifficulty + 1) % 3;
            options_set_difficulties(gameDifficulty, combatDifficulty);
            break;
        case 2:
            hardcore = !hardcore;
            break;
        case 3:
            survival = !survival;
            break;
        case 4:
            pickWater = !pickWater;
            break;
        case 7:
            myMaps = !myMaps;
            break;
        case 8:
            ctb = !ctb;
            break;
        case 5:
            if (fixt) {
                game_mode_set_pending(hardcore, survival, pickWater ? -1 : 150, myMaps);
                game_mode_set_pending_ctb(ctb);
            }
            return true;
        }
    }
}

// Coop: game mode PICK THE WATER DEADLINE: right after a new game starts, how long Vault 13's water lasts.
void main_menu_water_deadline()
{
    const bool russian = main_menu_russian();
    static const int days[] = { 60, 90, 150, 240, 365, 0 };
    char rows[6][64];
    const char* labels[6];
    const char* abouts[6];
    for (int index = 0; index < 6; index++) {
        if (days[index] == 0) {
            snprintf(rows[index], sizeof(rows[index]), "%s", russian ? "\xC1\xC5\xC7 \xD1\xD0\xCE\xCA\xC0" : "NO DEADLINE");
        } else {
            snprintf(rows[index], sizeof(rows[index]), russian ? "%d \xC4\xCD\xC5\xC9%s" : "%d DAYS%s", days[index],
                days[index] == 150 ? (russian ? " (\xCE\xC1\xDB\xD7\xCD\xCE)" : " (USUAL)") : "");
        }
        labels[index] = rows[index];
        abouts[index] = russian
            ? "\xD1\xEC\xEE\xF2\xF0\xE8\xF2\xE5\xEB\xFC \xE6\xE4\xE5\xF2 \xE2\xEE\xE4\xFF\xED\xEE\xE9 \xF7\xE8\xEF. \xD1\xEA\xEE\xEB\xFC\xEA\xEE \xE4\xED\xE5\xE9 \xF5\xE2\xE0\xF2\xE8\xF2 \xE2\xEE\xE4\xFB \xE2 \xD3\xE1\xE5\xE6\xE8\xF9\xE5 13? \xCA\xEE\xE3\xE4\xE0 \xEE\xED\xE0 \xEA\xEE\xED\xF7\xE8\xF2\xF1\xFF, \xE8\xE3\xF0\xE0 \xEE\xEA\xEE\xED\xF7\xE5\xED\xE0. \xC4\xED\xE8 \xE2\xE8\xE4\xED\xFB \xE2 \xCF\xE8\xEF-\xE1\xEE\xE5."
            : "The Overseer is waiting for a water chip. How many days will Vault 13's water last? When it runs out, the game is over. The Pip-Boy shows the days left.";
    }
    int choice = -1;
    while (choice < 0) {
        choice = main_menu_list(russian ? "\xC2\xCE\xC4\xC0 \xD3\xC1\xC5\xC6\xC8\xD9\xC0 13" : "VAULT 13'S WATER", labels, abouts, 6, 2);
    }
    game_mode_set_water_now(days[choice]);
}

int main_menu_pick_version(bool fixtNow)
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        fixtNow ? (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB" : "ORIGINAL") : (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB (\xD1\xC5\xC9\xD7\xC0\xD1)" : "ORIGINAL (NOW)"),
        fixtNow ? (russian ? "FALLOUT FIXT + (\xD1\xC5\xC9\xD7\xC0\xD1)" : "FALLOUT FIXT + (NOW)") : "FALLOUT FIXT +",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "Fallout \xEA\xE0\xEA \xE2 1997 \xE3\xEE\xE4\xF3 (\xF1 \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xFF\xEC\xE8 \xEE\xF8\xE8\xE1\xEE\xEA). \xCD\xEE\xE2\xF8\xE5\xF1\xF2\xE2\xE0 \xEC\xEE\xE4\xE0 \xE2\xFB\xEA\xEB\xFE\xF7\xE5\xED\xFB." : "Fallout as in 1997 (with bug fixes). The mod's extras are off.",
        russian ? "Fallout Fixt: \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xFF, \xE2\xFB\xF0\xE5\xE7\xE0\xED\xED\xFB\xE9 \xEA\xEE\xED\xF2\xE5\xED\xF2 \xE8 \xE2\xF1\xE5 \xED\xEE\xE2\xF8\xE5\xF1\xF2\xE2\xE0 \xEC\xEE\xE4\xE0 (\xE8\xF5 \xEC\xEE\xE6\xED\xEE \xE2\xFB\xEA\xEB\xFE\xF7\xE8\xF2\xFC \xE2 \xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF\xD5)." : "Fallout Fixt: fixes, restored content and all of the mod's extras (each can be switched off in IMPROVEMENTS).",
        NULL,
    };
    main_menu_next_help = 10;
    int choice = main_menu_list(russian ? "\xCA\xC0\xCA\xCE\xC9 FALLOUT?" : "WHICH FALLOUT?", labels, abouts, 3, fixtNow ? 1 : 0);
    return choice == 0 || choice == 1 ? choice : -1;
}

int main_menu_pick_save_list()
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xCE\xC1\xDB\xD7\xCD\xDB\xC5 \xD1\xCE\xD5\xD0\xC0\xCD\xC5\xCD\xC8\xDF" : "REGULAR SAVES",
        russian ? "\xD1\xCE\xD5\xD0\xC0\xCD\xC5\xCD\xC8\xDF \xD1 \xD7\xC8\xD2\xC0\xCC\xC8" : "CHEAT SAVES",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    int choice = main_menu_choice(russian ? "\xCA\xC0\xCA\xC8\xC5 \xD1\xCE\xD5\xD0\xC0\xCD\xC5\xCD\xC8\xDF?" : "LOAD WHICH SAVES?", labels, 3);
    return choice == 0 || choice == 1 ? choice : -1;
}

int main_menu_editor_start()
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xCD\xCE\xC2\xC0\xDF \xCF\xD3\xD1\xD2\xC0\xDF \xCA\xC0\xD0\xD2\xC0" : "NEW EMPTY MAP",
        russian ? "\xCC\xCE\xC8 \xCA\xC0\xD0\xD2\xDB" : "MY MAPS",
        russian ? "\xCA\xC0\xD0\xD2\xDB \xC8\xC3\xD0\xDB" : "GAME MAPS",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "\xCD\xE0\xF7\xE0\xF2\xFC \xF1 \xF7\xE8\xF1\xF2\xEE\xE9 \xEA\xE0\xF0\xF2\xFB." : "Start from an empty map.",
        russian ? "\xCE\xF2\xEA\xF0\xFB\xF2\xFC \xEA\xE0\xF0\xF2\xF3, \xEA\xEE\xF2\xEE\xF0\xF3\xFE \xE2\xFB \xF3\xE6\xE5 \xF1\xE4\xE5\xEB\xE0\xEB\xE8." : "Open a map you made before.",
        russian ? "\xCE\xF2\xEA\xF0\xFB\xF2\xFC \xEA\xE0\xF0\xF2\xF3 \xE8\xE7 \xE8\xE3\xF0\xFB \xE8 \xE8\xE7\xEC\xE5\xED\xE8\xF2\xFC \xE5\xE5 (\xF1\xEE\xF5\xF0\xE0\xED\xFF\xE5\xF2\xF1\xFF \xEA\xE0\xEA \xE2\xE0\xF8\xE0)." : "Open one of the game's maps and change it (saved as yours).",
        NULL,
    };
    main_menu_next_help = 7;
    int choice = main_menu_list(russian ? "\xD0\xC5\xC4\xC0\xCA\xD2\xCE\xD0" : "MAP EDITOR", labels, abouts, 4, 0);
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

// One row of the Improvements screen: an option (ON/OFF), a hero look (cycled) or a section's title.
struct ImprovementRow {
    const char* key; // NULL: a section title; "hero_male"/"hero_female": a look
    const char* english;
    const char* russian;
    bool fallback;
    const char* aboutEnglish;
    const char* aboutRussian;
};

static const ImprovementRow improvement_rows[] = {
    { NULL, "GAMEPLAY", "\xC8\xC3\xD0\xC0", false, NULL, NULL },
    { "auto_doors", "Doors open by themselves", "\xC4\xE2\xE5\xF0\xE8 \xEE\xF2\xEA\xF0\xFB\xE2\xE0\xFE\xF2\xF1\xFF \xF1\xE0\xEC\xE8", true,
        "Walking into a closed door opens it (and it closes behind you). Locked doors still need a key or a lockpick.",
        "\xC7\xE0\xEA\xF0\xFB\xF2\xE0\xFF \xE4\xE2\xE5\xF0\xFC \xEE\xF2\xEA\xF0\xFB\xE2\xE0\xE5\xF2\xF1\xFF, \xEA\xEE\xE3\xE4\xE0 \xE2\xFB \xE2 \xED\xE5\xE5 \xE8\xE4\xE5\xF2\xE5, \xE8 \xE7\xE0\xEA\xF0\xFB\xE2\xE0\xE5\xF2\xF1\xFF \xE7\xE0 \xE2\xE0\xEC\xE8. \xC7\xE0\xEF\xE5\xF0\xF2\xFB\xEC \xED\xF3\xE6\xE5\xED \xEA\xEB\xFE\xF7 \xE8\xEB\xE8 \xEE\xF2\xEC\xFB\xF7\xEA\xE0." },
    { "push", "Push people out of the way", "\xCE\xF2\xF2\xE0\xEB\xEA\xE8\xE2\xE0\xF2\xFC \xEB\xFE\xE4\xE5\xE9 \xF1 \xEF\xF3\xF2\xE8", true,
        "As in Fallout 2: someone blocking a corridor can be pushed aside (out of combat).",
        "\xCA\xE0\xEA \xE2 Fallout 2: \xF2\xEE\xE3\xEE, \xEA\xF2\xEE \xE7\xE0\xE3\xEE\xF0\xEE\xE4\xE8\xEB \xEF\xF0\xEE\xF5\xEE\xE4, \xEC\xEE\xE6\xED\xEE \xEE\xF2\xF2\xEE\xEB\xEA\xED\xF3\xF2\xFC (\xE2\xED\xE5 \xE1\xEE\xFF)." },
    { "restock", "Merchants restock", "\xD2\xEE\xF0\xE3\xEE\xE2\xF6\xFB \xEF\xEE\xEF\xEE\xEB\xED\xFF\xFE\xF2 \xF2\xEE\xE2\xE0\xF0", true,
        "A week after you bought something, the merchant has it on the shelf again.",
        "\xD7\xE5\xF0\xE5\xE7 \xED\xE5\xE4\xE5\xEB\xFE \xEF\xEE\xF1\xEB\xE5 \xEF\xEE\xEA\xF3\xEF\xEA\xE8 \xF3 \xF2\xEE\xF0\xE3\xEE\xE2\xF6\xE0 \xF1\xED\xEE\xE2\xE0 \xE5\xF1\xF2\xFC \xFD\xF2\xEE\xF2 \xF2\xEE\xE2\xE0\xF0." },
    { "companion_levels", "Companions level up", "\xD1\xEF\xF3\xF2\xED\xE8\xEA\xE8 \xF0\xE0\xF1\xF2\xF3\xF2 \xE2 \xF3\xF0\xEE\xE2\xED\xFF\xF5", true,
        "Your companions get one level for every three of yours: more hit points and armour, harder blows.",
        "\xD1\xEF\xF3\xF2\xED\xE8\xEA\xE8 \xEF\xEE\xEB\xF3\xF7\xE0\xFE\xF2 \xF3\xF0\xEE\xE2\xE5\xED\xFC \xE7\xE0 \xEA\xE0\xE6\xE4\xFB\xE5 \xF2\xF0\xE8 \xE2\xE0\xF8\xE8\xF5: \xE1\xEE\xEB\xFC\xF8\xE5 \xE7\xE4\xEE\xF0\xEE\xE2\xFC\xFF \xE8 \xE1\xF0\xEE\xED\xE8, \xF1\xE8\xEB\xFC\xED\xE5\xE5 \xF3\xE4\xE0\xF0\xFB." },
    { "after_ending", "Play on after the ending", "\xC8\xE3\xF0\xE0 \xEF\xEE\xF1\xEB\xE5 \xEA\xEE\xED\xF6\xEE\xE2\xEA\xE8", true,
        "After the ending slides you are back in the world and can keep exploring.",
        "\xCF\xEE\xF1\xEB\xE5 \xF4\xE8\xED\xE0\xEB\xFC\xED\xFB\xF5 \xF1\xEB\xE0\xE9\xE4\xEE\xE2 \xE2\xFB \xE2\xEE\xE7\xE2\xF0\xE0\xF9\xE0\xE5\xF2\xE5\xF1\xFC \xE2 \xEC\xE8\xF0 \xE8 \xEC\xEE\xE6\xE5\xF2\xE5 \xE8\xE3\xF0\xE0\xF2\xFC \xE4\xE0\xEB\xFC\xF8\xE5." },
    { "take_all", "Take All key and loot weight", "\xCA\xEB\xE0\xE2\xE8\xF8\xE0 \xC2\xC7\xDF\xD2\xDC \xC2\xD1\xC5 \xE8 \xE2\xE5\xF1 \xE4\xEE\xE1\xFB\xF7\xE8", true,
        "A takes everything from a container; the loot screen shows what it weighs and what you carry.",
        "A \xE1\xE5\xF0\xE5\xF2 \xE2\xF1\xE5 \xE8\xE7 \xEA\xEE\xED\xF2\xE5\xE9\xED\xE5\xF0\xE0; \xED\xE0 \xFD\xEA\xF0\xE0\xED\xE5 \xE4\xEE\xE1\xFB\xF7\xE8 \xE2\xE8\xE4\xED\xEE, \xF1\xEA\xEE\xEB\xFC\xEA\xEE \xEE\xED\xE0 \xE2\xE5\xF1\xE8\xF2 \xE8 \xF1\xEA\xEE\xEB\xFC\xEA\xEE \xE2\xFB \xED\xE5\xF1\xE5\xF2\xE5." },
    { "item_highlight", "Highlight items", "\xCF\xEE\xE4\xF1\xE2\xE5\xF2\xEA\xE0 \xEF\xF0\xE5\xE4\xEC\xE5\xF2\xEE\xE2", true,
        "Items you can pick up are outlined on the map.",
        "\xCF\xF0\xE5\xE4\xEC\xE5\xF2\xFB, \xEA\xEE\xF2\xEE\xF0\xFB\xE5 \xEC\xEE\xE6\xED\xEE \xEF\xEE\xE4\xED\xFF\xF2\xFC, \xEE\xE1\xE2\xE5\xE4\xE5\xED\xFB \xED\xE0 \xEA\xE0\xF0\xF2\xE5." },
    { "party_control", "Control companions in combat", "\xD3\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xE5 \xF1\xEF\xF3\xF2\xED\xE8\xEA\xE0\xEC\xE8 \xE2 \xE1\xEE\xFE", false,
        "You play your companions' turns in combat yourself. Unfinished: to be redone the Fallout 2 way.",
        "\xC2\xFB \xF1\xE0\xEC\xE8 \xF5\xEE\xE4\xE8\xF2\xE5 \xE7\xE0 \xF1\xEF\xF3\xF2\xED\xE8\xEA\xEE\xE2 \xE2 \xE1\xEE\xFE. \xCD\xE5 \xE4\xEE\xE4\xE5\xEB\xE0\xED\xEE: \xE1\xF3\xE4\xE5\xF2 \xEF\xE5\xF0\xE5\xE4\xE5\xEB\xE0\xED\xEE \xEA\xE0\xEA \xE2 Fallout 2." },
    { "modest_start", "Starting gear by difficulty", "\xD1\xED\xE0\xF0\xFF\xE6\xE5\xED\xE8\xE5 \xEF\xEE \xF1\xEB\xEE\xE6\xED\xEE\xF1\xF2\xE8", true,
        "Fixt's starting gear follows the game difficulty: Easy gives about all of Fixt's, Normal less (no Flamethrower, Laser Pistol or Stealth Boy), Hard the least. What the original game gave always stays.",
        "\xD1\xF2\xE0\xF0\xF2\xEE\xE2\xEE\xE5 \xF1\xED\xE0\xF0\xFF\xE6\xE5\xED\xE8\xE5 Fixt \xE7\xE0\xE2\xE8\xF1\xE8\xF2 \xEE\xF2 \xF1\xEB\xEE\xE6\xED\xEE\xF1\xF2\xE8 \xE8\xE3\xF0\xFB: \xED\xE0 \xEB\xE5\xE3\xEA\xEE\xE9 \xEF\xEE\xF7\xF2\xE8 \xE2\xF1\xE5, \xF7\xF2\xEE \xE4\xE0\xE5\xF2 Fixt, \xED\xE0 \xED\xEE\xF0\xEC\xE0\xEB\xFC\xED\xEE\xE9 \xEC\xE5\xED\xFC\xF8\xE5 (\xE1\xE5\xE7 \xEE\xE3\xED\xE5\xEC\xE5\xF2\xE0, \xEB\xE0\xE7\xE5\xF0\xED\xEE\xE3\xEE \xEF\xE8\xF1\xF2\xEE\xEB\xE5\xF2\xE0 \xE8 \xF1\xF2\xE5\xEB\xF1-\xE1\xEE\xFF), \xED\xE0 \xF2\xF0\xF3\xE4\xED\xEE\xE9 \xEC\xE5\xED\xFC\xF8\xE5 \xE2\xF1\xE5\xE3\xEE. \xD2\xEE, \xF7\xF2\xEE \xE4\xE0\xE2\xE0\xEB\xE0 \xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB\xFC\xED\xE0\xFF \xE8\xE3\xF0\xE0, \xEE\xF1\xF2\xE0\xE5\xF2\xF1\xFF \xE2\xF1\xE5\xE3\xE4\xE0." },
    { NULL, "CO-OP", "\xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2", false, NULL, NULL },
    { "coop_revive", "Revive fallen players", "\xCF\xEE\xE4\xED\xE8\xEC\xE0\xF2\xFC \xEF\xE0\xE2\xF8\xE8\xF5 \xE8\xE3\xF0\xEE\xEA\xEE\xE2", false,
        "In a fight a player who falls is knocked out while a teammate still stands, and bleeds out in 4 combat rounds. Only First Aid or Doctor gets them up -- the original's skill roll, so it can fail (a First Aid Kit or Doctor's Bag helps); a stimpak heals but doesn't wake them. The host's setting counts.",
        "\xC2 \xE1\xEE\xFE \xF3\xEF\xE0\xE2\xF8\xE8\xE9 \xE8\xE3\xF0\xEE\xEA \xF2\xE5\xF0\xFF\xE5\xF2 \xF1\xEE\xE7\xED\xE0\xED\xE8\xE5, \xEF\xEE\xEA\xE0 \xF2\xEE\xE2\xE0\xF0\xE8\xF9 \xED\xE0 \xED\xEE\xE3\xE0\xF5, \xE8 \xE8\xF1\xF2\xE5\xEA\xE0\xE5\xF2 \xEA\xF0\xEE\xE2\xFC\xFE \xE7\xE0 4 \xF0\xE0\xF3\xED\xE4\xE0 \xE1\xEE\xFF. \xCF\xEE\xE4\xED\xFF\xF2\xFC \xE5\xE3\xEE \xEC\xEE\xE6\xED\xEE \xF2\xEE\xEB\xFC\xEA\xEE \xCF\xE5\xF0\xE2\xEE\xE9 \xEF\xEE\xEC\xEE\xF9\xFC\xFE \xE8\xEB\xE8 \xC4\xEE\xEA\xF2\xEE\xF0\xEE\xEC - \xE1\xF0\xEE\xF1\xEE\xEA \xED\xE0\xE2\xFB\xEA\xE0 \xEA\xE0\xEA \xE2 \xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB\xE5, \xF2\xE0\xEA \xF7\xF2\xEE \xEC\xEE\xE6\xE5\xF2 \xED\xE5 \xE2\xFB\xE9\xF2\xE8 (\xE0\xEF\xF2\xE5\xF7\xEA\xE0 \xE8\xEB\xE8 \xF1\xF3\xEC\xEA\xE0 \xE2\xF0\xE0\xF7\xE0 \xEF\xEE\xEC\xEE\xE3\xE0\xFE\xF2); \xF1\xF2\xE8\xEC\xEF\xE0\xEA \xEB\xE5\xF7\xE8\xF2, \xED\xEE \xE2 \xF7\xF3\xE2\xF1\xF2\xE2\xEE \xED\xE5 \xEF\xF0\xE8\xE2\xEE\xE4\xE8\xF2. \xC4\xE5\xE9\xF1\xF2\xE2\xF3\xE5\xF2 \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE0 \xF5\xEE\xF1\xF2\xE0." },
    { "coop_permadeath", "Permadeath for friends", "\xCE\xEA\xEE\xED\xF7\xE0\xF2\xE5\xEB\xFC\xED\xE0\xFF \xF1\xEC\xE5\xF0\xF2\xFC \xE4\xF0\xF3\xE7\xE5\xE9", false,
        "Off: anyone dies, the game is over for all. On: a friend who dies is gone for good and the rest play on (the host dying still ends it). Also key D on the co-op screen.",
        "\xC2\xFB\xEA\xEB: \xEA\xF2\xEE-\xF2\xEE \xEF\xEE\xE3\xE8\xE1 - \xE8\xE3\xF0\xE0 \xEE\xEA\xEE\xED\xF7\xE5\xED\xE0 \xE4\xEB\xFF \xE2\xF1\xE5\xF5. \xC2\xEA\xEB: \xEF\xEE\xE3\xE8\xE1\xF8\xE8\xE9 \xE4\xF0\xF3\xE3 \xE2\xFB\xE1\xFB\xE2\xE0\xE5\xF2 \xED\xE0\xE2\xF1\xE5\xE3\xE4\xE0, \xEE\xF1\xF2\xE0\xEB\xFC\xED\xFB\xE5 \xE8\xE3\xF0\xE0\xFE\xF2 \xE4\xE0\xEB\xFC\xF8\xE5 (\xF1\xEC\xE5\xF0\xF2\xFC \xF5\xEE\xF1\xF2\xE0 \xE2\xF1\xE5 \xF0\xE0\xE2\xED\xEE \xEA\xEE\xED\xE5\xF6). \xD2\xE0\xEA\xE6\xE5 \xEA\xEB\xE0\xE2\xE8\xF8\xE0 D \xED\xE0 \xFD\xEA\xF0\xE0\xED\xE5 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE0." },
    { NULL, "LOOK AND SOUND", "\xC2\xC8\xC4 \xC8 \xC7\xC2\xD3\xCA", false, NULL, NULL },
    { "fixt_ui", "Fixt's interface", "\xC8\xED\xF2\xE5\xF0\xF4\xE5\xE9\xF1 Fixt", false,
        "Fallout Fixt's interface pictures. The game reloads itself when you leave this screen.",
        "\xCA\xE0\xF0\xF2\xE8\xED\xEA\xE8 \xE8\xED\xF2\xE5\xF0\xF4\xE5\xE9\xF1\xE0 Fallout Fixt. \xC8\xE3\xF0\xE0 \xEF\xE5\xF0\xE5\xE7\xE0\xE3\xF0\xF3\xE7\xE8\xF2\xF1\xFF \xEF\xF0\xE8 \xE2\xFB\xF5\xEE\xE4\xE5 \xF1 \xFD\xF2\xEE\xE3\xEE \xFD\xEA\xF0\xE0\xED\xE0." },
    { "fixt_sfx", "Fixt's sounds", "\xC7\xE2\xF3\xEA\xE8 Fixt", true,
        "Fallout Fixt's sound effects. The game reloads itself when you leave this screen.",
        "\xC7\xE2\xF3\xEA\xEE\xE2\xFB\xE5 \xFD\xF4\xF4\xE5\xEA\xF2\xFB Fallout Fixt. \xC8\xE3\xF0\xE0 \xEF\xE5\xF0\xE5\xE7\xE0\xE3\xF0\xF3\xE7\xE8\xF2\xF1\xFF \xEF\xF0\xE8 \xE2\xFB\xF5\xEE\xE4\xE5 \xF1 \xFD\xF2\xEE\xE3\xEE \xFD\xEA\xF0\xE0\xED\xE0." },
    { "music_continues", "Music goes on", "\xCC\xF3\xE7\xFB\xEA\xE0 \xED\xE5 \xEF\xF0\xE5\xF0\xFB\xE2\xE0\xE5\xF2\xF1\xFF", true,
        "The music carries on through conversations and into the next map of the same place instead of starting over.",
        "\xCC\xF3\xE7\xFB\xEA\xE0 \xE8\xE3\xF0\xE0\xE5\xF2 \xE4\xE0\xEB\xFC\xF8\xE5 \xE2\xEE \xE2\xF0\xE5\xEC\xFF \xF0\xE0\xE7\xE3\xEE\xE2\xEE\xF0\xEE\xE2 \xE8 \xED\xE0 \xF1\xEB\xE5\xE4\xF3\xFE\xF9\xE5\xE9 \xEA\xE0\xF0\xF2\xE5 \xF2\xEE\xE3\xEE \xE6\xE5 \xEC\xE5\xF1\xF2\xE0, \xE0 \xED\xE5 \xED\xE0\xF7\xE8\xED\xE0\xE5\xF2\xF1\xFF \xE7\xE0\xED\xEE\xE2\xEE." },
    { "fixt_smoking", "Smoking idle animation", "\xCA\xF3\xF0\xE5\xED\xE8\xE5 \xE2 \xEF\xEE\xEA\xEE\xE5", false,
        "Fixt's idle animation: the male hero and Ian light a cigarette when standing around.",
        "\xC0\xED\xE8\xEC\xE0\xF6\xE8\xFF Fixt: \xE3\xE5\xF0\xEE\xE9-\xEC\xF3\xE6\xF7\xE8\xED\xE0 \xE8 \xDF\xED \xE7\xE0\xEA\xF3\xF0\xE8\xE2\xE0\xFE\xF2, \xEA\xEE\xE3\xE4\xE0 \xF1\xF2\xEE\xFF\xF2 \xE1\xE5\xE7 \xE4\xE5\xEB\xE0." },
    // (the hero's look is picked when making the character: editor.cc, MALE / FEMALE)
};

static const char* const improvement_male_looks[][2] = { { "DEFAULT", "\xCE\xC1\xDB\xD7\xCD\xC0\xDF" }, { "BALD", "\xCB\xDB\xD1\xDB\xC9" }, { "LONG HAIR", "\xC4\xCB\xC8\xCD\xCD\xDB\xC5 \xC2\xCE\xCB\xCE\xD1\xDB" }, { "DARK SKIN", "\xD2\xC5\xCC\xCD\xC0\xDF \xCA\xCE\xC6\xC0" } };
static const char* const improvement_female_looks[][2] = { { "DEFAULT", "\xCE\xC1\xDB\xD7\xCD\xC0\xDF" }, { "PUNK", "\xCF\xC0\xCD\xCA" } };

static int improvement_look(const char* key, int count)
{
    int value = 0;
    config_get_value(&game_config, "improvements", key, &value);
    return value >= 0 && value < count ? value : 0;
}

// The Improvements screen (main menu): the mod's optional changes, in sections, with what each does.
// Returns true when the game has to rebuild (Fixt's pictures or sounds, a hero look changed).
static bool main_menu_improvements()
{
    const int rowCount = static_cast<int>(sizeof(improvement_rows) / sizeof(improvement_rows[0]));
    const bool russian = main_menu_russian();
    const int width = 600;
    const int height = 460;
    const int rowHeight = 17;
    const int listTop = 44;
    const int nameX = 40;
    const int valueX = 440;
    const int x0 = (screenGetWidth() - width) / 2;
    const int y0 = (screenGetHeight() - height) / 2;
    int win = win_add(x0, y0, width, height, colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return false;
    }
    unsigned char* buf = win_get_buf(win);
    const int yellow = colorTable[21091];
    const int green = colorTable[992];
    const int grey = colorTable[10570];
    const int white = colorTable[32767];
    const int dark = colorTable[4228];

    bool rebuild = false;
    int selected = 1;
    int lastMouseX = -1;
    int lastMouseY = -1;
    mouse_get_position(&lastMouseX, &lastMouseY);
    bool redraw = true;
    int oldFont = text_curr();
    for (;;) {
        if (redraw) {
            redraw = false;
            buf_fill(buf, width, height, width, colorTable[0]);
            draw_box(buf, width, 0, 0, width - 1, height - 1, yellow);
            draw_box(buf, width, 2, 2, width - 3, height - 3, yellow);
            text_font(103);
            const char* title = russian ? "\xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF" : "IMPROVEMENTS";
            text_to_buf(buf + width * 12 + (width - text_width(title)) / 2, title, width - 20, width, yellow);
            text_font(101);
            if (!game_fixt_version) {
                const char* note = russian ? "\xD0\xE0\xE1\xEE\xF2\xE0\xFE\xF2 \xE2 Fallout Fixt (\xE2 \xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB\xE5 \xE8\xE3\xF0\xE0 \xEE\xF1\xF2\xE0\xE5\xF2\xF1\xFF \xEA\xE0\xEA \xE5\xF1\xF2\xFC)." : "They work in Fallout Fixt (the Original stays as it was).";
                text_to_buf(buf + width * 30 + (width - text_width(note)) / 2, note, width - 20, width, grey);
            }
            for (int index = 0; index < rowCount; index++) {
                const ImprovementRow& row = improvement_rows[index];
                int y = listTop + index * rowHeight;
                const char* name = russian ? row.russian : row.english;
                if (row.key == NULL) {
                    text_to_buf(buf + width * (y + 3) + 20, name, width - 40, width, yellow);
                    draw_line(buf, width, 20 + text_width(name) + 8, y + 8, width - 20, y + 8, dark);
                    continue;
                }
                if (index == selected) {
                    buf_fill(buf + width * y + 30, width - 60, rowHeight - 1, width, dark);
                }
                text_to_buf(buf + width * (y + 3) + nameX, name, valueX - nameX - 10, width, index == selected ? white : yellow);
                char value[64];
                int color;
                if (strcmp(row.key, "hero_male") == 0) {
                    snprintf(value, sizeof(value), "%s", improvement_male_looks[improvement_look(row.key, 4)][russian ? 1 : 0]);
                    color = green;
                } else if (strcmp(row.key, "hero_female") == 0) {
                    snprintf(value, sizeof(value), "%s", improvement_female_looks[improvement_look(row.key, 2)][russian ? 1 : 0]);
                    color = green;
                } else {
                    bool on = improvement_setting(row.key, row.fallback);
                    snprintf(value, sizeof(value), "%s", on ? (russian ? "\xC2\xCA\xCB" : "ON") : (russian ? "\xC2\xDB\xCA\xCB" : "OFF"));
                    color = on ? green : grey;
                }
                text_to_buf(buf + width * (y + 3) + valueX, value, width - valueX - 30, width, color);
            }
            // What the chosen row does, at the bottom.
            int aboutY = listTop + rowCount * rowHeight + 8;
            draw_line(buf, width, 20, aboutY - 4, width - 20, aboutY - 4, yellow);
            const ImprovementRow& chosen = improvement_rows[selected];
            const char* about = russian ? chosen.aboutRussian : chosen.aboutEnglish;
            // Wrapped by words into the lines that fit.
            char line[256];
            int lineY = aboutY;
            const char* p = about;
            while (p != NULL && *p != '\0' && lineY < height - 24) {
                int length = 0;
                int lastSpace = -1;
                while (p[length] != '\0' && length < 255) {
                    memcpy(line, p, length + 1);
                    line[length + 1] = '\0';
                    if (text_width(line) > width - 50) {
                        break;
                    }
                    if (p[length] == ' ') {
                        lastSpace = length;
                    }
                    length++;
                }
                if (p[length] != '\0' && lastSpace > 0) {
                    length = lastSpace;
                }
                memcpy(line, p, length);
                line[length] = '\0';
                text_to_buf(buf + width * lineY + 25, line, width - 50, width, white);
                lineY += text_height() + 2;
                p += length;
                while (*p == ' ') {
                    p++;
                }
            }
            const char* help = russian ? "\xD9\xE5\xEB\xF7\xEE\xEA \xE8\xEB\xE8 Enter - \xEF\xE5\xF0\xE5\xEA\xEB\xFE\xF7\xE8\xF2\xFC.   \xD1\xF2\xF0\xE5\xEB\xEA\xE8 - \xE2\xFB\xE1\xEE\xF0.   Esc - \xED\xE0\xE7\xE0\xE4." : "Click or Enter: switch.   Arrows: choose.   Esc: back.";
            text_to_buf(buf + width * (height - 16) + (width - text_width(help)) / 2, help, width - 20, width, grey);
            win_draw(win);
        }

        sharedFpsLimiter.mark();
        int keyCode = get_input();
        int toggle = -1;
        if (keyCode == KEY_ESCAPE || keyCode == KEY_F9) {
            main_menu_play_sound("nmselec1");
            break;
        } else if (keyCode == KEY_ARROW_UP || keyCode == KEY_ARROW_DOWN) {
            int step = keyCode == KEY_ARROW_UP ? -1 : 1;
            int next = selected;
            do {
                next = (next + step + rowCount) % rowCount;
            } while (improvement_rows[next].key == NULL);
            selected = next;
            redraw = true;
        } else if (keyCode == KEY_RETURN || keyCode == ' ') {
            toggle = selected;
        }

        int mouseX;
        int mouseY;
        mouse_get_position(&mouseX, &mouseY);
        int rowUnder = (mouseY - y0 - listTop) / rowHeight;
        bool overRow = mouseX >= x0 + 30 && mouseX < x0 + width - 30 && mouseY >= y0 + listTop && rowUnder >= 0 && rowUnder < rowCount
            && improvement_rows[rowUnder].key != NULL;
        // The mouse picks a row only when it moves (the arrows work with it resting over the list).
        bool mouseMoved = mouseX != lastMouseX || mouseY != lastMouseY;
        lastMouseX = mouseX;
        lastMouseY = mouseY;
        if (overRow && rowUnder != selected && mouseMoved) {
            selected = rowUnder;
            redraw = true;
        }
        if (overRow && (mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_DOWN) != 0) {
            toggle = rowUnder;
        }

        if (toggle >= 0) {
            main_menu_play_sound("nmselec0");
            const ImprovementRow& row = improvement_rows[toggle];
            if (strcmp(row.key, "hero_male") == 0) {
                config_set_value(&game_config, "improvements", row.key, (improvement_look(row.key, 4) + 1) % 4);
                rebuild = true;
            } else if (strcmp(row.key, "hero_female") == 0) {
                config_set_value(&game_config, "improvements", row.key, (improvement_look(row.key, 2) + 1) % 2);
                rebuild = true;
            } else {
                config_set_value(&game_config, "improvements", row.key, improvement_setting(row.key, row.fallback) ? 0 : 1);
                if (strncmp(row.key, "fixt_", 5) == 0 && game_fixt_version) {
                    rebuild = true;
                }
            }
            gconfig_save();
            redraw = true;
        }
        if (game_user_wants_to_quit != 0) {
            break;
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }
    text_font(oldFont);
    win_delete(win);
    return rebuild;
}


// Coop: CO-OP on the main menu: host (a new game or a save) or join. Returns 0 host a new game, 1 host a
// saved game, 2 join, 3 the server's world, -1 back. (Which Fallout is asked after a host row: main_menu_coop_pick_version.)
int main_menu_coop()
{
    bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xD1\xCE\xC7\xC4\xC0\xD2\xDC: \xCD\xCE\xC2\xC0\xDF \xC8\xC3\xD0\xC0" : "HOST: NEW GAME",
        russian ? "\xD1\xCE\xC7\xC4\xC0\xD2\xDC: \xC7\xC0\xC3\xD0\xD3\xC7\xC8\xD2\xDC \xC8\xC3\xD0\xD3" : "HOST: LOAD A SAVE",
        russian ? "\xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF" : "JOIN A FRIEND",
        russian ? "\xD1\xC5\xD0\xC2\xC5\xD0: \xCF\xD0\xCE\xC4\xCE\xCB\xC6\xC8\xD2\xDC \xC5\xC3\xCE \xCC\xC8\xD0" : "SERVER: CONTINUE ITS WORLD",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "\xCD\xEE\xE2\xE0\xFF \xE8\xE3\xF0\xE0 \xE4\xEB\xFF \xE4\xF0\xF3\xE7\xE5\xE9. \xC4\xE0\xEB\xFC\xF8\xE5: \xEA\xE0\xEA\xEE\xE9 Fallout (\xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB \xE8\xEB\xE8 Fixt) \xE8 \xEA\xE0\xEA \xE4\xF0\xF3\xE7\xFC\xFF \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE0\xF2\xF1\xFF." : "A new game for your friends. Next: which Fallout (the original or Fixt) and how your friends connect.",
        russian ? "\xC2\xE0\xF8\xE5 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xE5 \xE4\xEB\xFF \xE4\xF0\xF3\xE7\xE5\xE9. \xC4\xE0\xEB\xFC\xF8\xE5: \xEA\xE0\xEA\xEE\xE9 Fallout (\xF3 \xEA\xE0\xE6\xE4\xEE\xE3\xEE \xF1\xE2\xEE\xE8 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xFF) \xE8 \xEA\xE0\xEA \xE4\xF0\xF3\xE7\xFC\xFF \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE0\xF2\xF1\xFF." : "One of your saves, for your friends. Next: which Fallout (each has its own saves) and how your friends connect.",
        russian ? "\xC2 \xE8\xE3\xF0\xF3 \xE4\xF0\xF3\xE3\xE0. \xC2\xE5\xF0\xF1\xE8\xFE \xE2\xFB\xE1\xE8\xF0\xE0\xF2\xFC \xED\xE5 \xED\xF3\xE6\xED\xEE: \xE2\xE0\xF8\xE0 \xE8\xE3\xF0\xE0 \xF1\xE0\xEC\xE0 \xEF\xE5\xF0\xE5\xE9\xE4\xE5\xF2 \xED\xE0 \xE2\xE5\xF0\xF1\xE8\xFE \xF5\xEE\xF1\xF2\xE0 (\xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB \xE8\xEB\xE8 Fixt)." : "Into a friend's game. No version to pick: your game switches to the host's (the original or Fixt) by itself.",
        russian ? "\xCC\xE8\xF0 \xF1\xE5\xF0\xE2\xE5\xF0\xE0 \xFD\xF2\xEE\xE3\xEE \xEA\xEE\xEC\xEF\xFC\xFE\xF2\xE5\xF0\xE0 (\xF1\xE5\xF0\xE2\xE5\xF0 \xE7\xE0\xEF\xF3\xF1\xEA\xE0\xFE\xF2 \xE2 \xE8\xE3\xF0\xE5: F9, \xE7\xE0\xF2\xE5\xEC V). \xD1\xED\xEE\xE2\xE0 \xE7\xE0\xEF\xF3\xF1\xEA\xE0\xE5\xF2\xF1\xFF \xF1\xE5\xF0\xE2\xE5\xF0 \xF1 \xFD\xF2\xE8\xEC \xEC\xE8\xF0\xEE\xEC (\xE2 \xF1\xE2\xEE\xE5\xEC \xEC\xE0\xEB\xE5\xED\xFC\xEA\xEE\xEC \xEE\xEA\xED\xE5), \xE8 \xE2\xFB \xE2\xF5\xEE\xE4\xE8\xF2\xE5 \xE2 \xED\xE5\xE3\xEE, \xEA\xE0\xEA \xE4\xF0\xF3\xE7\xFC\xFF, \xF1\xEE \xF1\xE2\xEE\xE8\xEC \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE5\xEC. \xD1\xE5\xF0\xE2\xE5\xF0 \xF1\xE0\xEC \xE7\xE0\xEA\xF0\xEE\xE5\xF2\xF1\xFF \xF7\xE5\xF0\xE5\xE7 10 \xEC\xE8\xED\xF3\xF2 \xEF\xEE\xF1\xEB\xE5 \xF3\xF5\xEE\xE4\xE0 \xEF\xEE\xF1\xEB\xE5\xE4\xED\xE5\xE3\xEE \xE8\xE3\xF0\xEE\xEA\xE0."
                : "The world a server on this PC kept (a server is started in a game: F9, then V). The server starts again with that world (in its own small window) and you join it like your friends do, with your character. It closes itself 10 minutes after the last player leaves.",
        NULL,
    };
    main_menu_next_help = 1;
    int choice = main_menu_list(russian ? "\xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2" : "CO-OP", labels, abouts, 5, 0);
    return choice >= 0 && choice <= 3 ? choice : -1;
}

// Coop: hosting -- which Fallout the friends will play (they are switched to it by themselves). Fixt is the one
// with the mod's extras (hero looks, modes, improvements): picked first. 0 original, 1 Fixt, -1 back.
int main_menu_coop_pick_version(bool fixtNow)
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        fixtNow ? (russian ? "FALLOUT FIXT + (\xD0\xC5\xCA\xCE\xCC\xC5\xCD\xC4\xD3\xC5\xCC)" : "FALLOUT FIXT + (RECOMMENDED)") : (russian ? "FALLOUT FIXT + (\xD0\xC5\xCA\xCE\xCC\xC5\xCD\xC4\xD3\xC5\xCC)" : "FALLOUT FIXT + (RECOMMENDED)"),
        fixtNow ? (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB" : "ORIGINAL") : (russian ? "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB (\xD1\xC5\xC9\xD7\xC0\xD1)" : "ORIGINAL (NOW)"),
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "Fallout Fixt: \xE8\xF1\xEF\xF0\xE0\xE2\xEB\xE5\xED\xE8\xFF, \xE2\xFB\xF0\xE5\xE7\xE0\xED\xED\xFB\xE9 \xEA\xEE\xED\xF2\xE5\xED\xF2 \xE8 \xE2\xF1\xE5 \xED\xEE\xE2\xF8\xE5\xF1\xF2\xE2\xE0 \xEC\xEE\xE4\xE0: \xE2\xFB\xE1\xEE\xF0 \xE2\xED\xE5\xF8\xED\xEE\xF1\xF2\xE8 \xE3\xE5\xF0\xEE\xFF, \xF0\xE5\xE6\xE8\xEC\xFB \xE8\xE3\xF0\xFB, \xF3\xEB\xF3\xF7\xF8\xE5\xED\xE8\xFF, \xEE\xE6\xE8\xE2\xEB\xE5\xED\xE8\xE5 \xE8 \xEE\xE1\xF9\xE0\xFF \xF1\xEC\xE5\xF0\xF2\xFC \xE2 \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2\xE5. \xC4\xF0\xF3\xE7\xFC\xFF \xF1\xE0\xEC\xE8 \xEF\xE5\xF0\xE5\xE9\xE4\xF3\xF2 \xED\xE0 Fixt \xEF\xF0\xE8 \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE5\xED\xE8\xE8."
                : "Fallout Fixt: fixes, restored content and all of the mod's extras: the hero's look, game modes, improvements, reviving and shared death in co-op. Friends are switched to Fixt by themselves when they join.",
        russian ? "Fallout \xEA\xE0\xEA \xE2 1997 \xE3\xEE\xE4\xF3: \xE1\xE5\xE7 \xED\xEE\xE2\xF8\xE5\xF1\xF2\xE2 \xEC\xEE\xE4\xE0 (\xF3 \xE2\xF1\xE5\xF5 \xF1\xF2\xE0\xED\xE4\xE0\xF0\xF2\xED\xFB\xE9 \xE3\xE5\xF0\xEE\xE9, \xE1\xE5\xE7 \xF0\xE5\xE6\xE8\xEC\xEE\xE2 \xE8 \xF3\xEB\xF3\xF7\xF8\xE5\xED\xE8\xE9). \xC4\xF0\xF3\xE7\xFC\xFF \xF1\xE0\xEC\xE8 \xEF\xE5\xF0\xE5\xE9\xE4\xF3\xF2 \xED\xE0 \xEE\xF0\xE8\xE3\xE8\xED\xE0\xEB \xEF\xF0\xE8 \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE5\xED\xE8\xE8."
                : "Fallout as in 1997: without the mod's extras (everybody is the standard hero, no modes or improvements). Friends are switched to the original by themselves when they join.",
        NULL,
    };
    main_menu_next_help = 10;
    int choice = main_menu_list(russian ? "\xCA\xC0\xCA\xCE\xC9 FALLOUT \xC4\xCB\xDF \xC4\xD0\xD3\xC7\xC5\xC9?" : "WHICH FALLOUT FOR YOUR FRIENDS?", labels, abouts, 3, 0);
    if (choice == 0) {
        return 1;
    }
    if (choice == 1) {
        return 0;
    }
    return -1;
}

// Coop: after a shared game over (the death scene): the host loads its newest save and hosts again, a friend joins
// the same host again with the same character. Returns 1 for that, 0 for the main menu.
int main_menu_coop_continue(bool host, long ageSeconds)
{
    bool russian = main_menu_russian();
    long minutes = ageSeconds < 0 ? 0 : (ageSeconds + 59) / 60;
    char about[300];
    if (host) {
        snprintf(about, sizeof(about), russian ? "\xC7\xE0\xE3\xF0\xF3\xE7\xE8\xF2\xFC \xEF\xEE\xF1\xEB\xE5\xE4\xED\xE5\xE5 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xE5 (%ld \xEC\xE8\xED. \xED\xE0\xE7\xE0\xE4) \xE8 \xF1\xED\xEE\xE2\xE0 \xEE\xF2\xEA\xF0\xFB\xF2\xFC \xE8\xE3\xF0\xF3 \xE4\xF0\xF3\xE7\xFC\xFF\xEC. \xCE\xED\xE8 \xE7\xE0\xF5\xEE\xE4\xFF\xF2 \xF2\xE5\xEC\xE8 \xE6\xE5 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE0\xEC\xE8." : "Loads the newest save (%ld min ago) and opens the game to your friends again; they come back with the same characters.", minutes);
    } else {
        snprintf(about, sizeof(about), "%s", russian ? "\xCF\xEE\xE4\xEE\xE6\xE4\xE0\xF2\xFC, \xEF\xEE\xEA\xE0 \xF5\xEE\xF1\xF2 \xE7\xE0\xE3\xF0\xF3\xE7\xE8\xF2 \xF1\xEE\xF5\xF0\xE0\xED\xE5\xED\xE8\xE5, \xE8 \xE7\xE0\xE9\xF2\xE8 \xEA \xED\xE5\xEC\xF3 \xF2\xE5\xEC \xE6\xE5 \xEF\xE5\xF0\xF1\xEE\xED\xE0\xE6\xE5\xEC (\xE8\xE3\xF0\xE0 \xEF\xF0\xEE\xE1\xF3\xE5\xF2 2 \xEC\xE8\xED\xF3\xF2\xFB)." : "Waits for the host to load the save and joins with the same character (it keeps trying for 2 minutes).");
    }
    const char* const labels[] = {
        host ? (russian ? "\xCF\xD0\xCE\xC4\xCE\xCB\xC6\xC8\xD2\xDC \xD1 \xC4\xD0\xD3\xC7\xDC\xDF\xCC\xC8" : "CONTINUE WITH FRIENDS") : (russian ? "\xC7\xC0\xC9\xD2\xC8 \xD1\xCD\xCE\xC2\xC0" : "JOIN AGAIN"),
        russian ? "\xC2 \xC3\xCB\xC0\xC2\xCD\xCE\xC5 \xCC\xC5\xCD\xDE" : "MAIN MENU",
    };
    const char* const abouts[] = { about, NULL };
    int choice = main_menu_list(russian ? "\xC8\xC3\xD0\xC0 \xCE\xCA\xCE\xCD\xD7\xC5\xCD\xC0" : "GAME OVER", labels, abouts, 2, 0);
    return choice == 0 ? 1 : 0;
}

// Coop: a message with an OK (main menu).
void main_menu_message(const char* title, const char* text)
{
    const char* const labels[] = { "OK" };
    const char* const abouts[] = { text };
    main_menu_list(title, labels, abouts, 1, 0);
}

// Coop: the host plays Fallout Fixt, but this game folder has no Fixt (DATA_FIXT): say so instead of switching.
void main_menu_no_fixt_data()
{
    bool russian = main_menu_russian();
    main_menu_message(russian ? "\xCD\xC5\xD2 FALLOUT FIXT" : "FALLOUT FIXT IS MISSING",
        russian ? "\xD5\xEE\xF1\xF2 \xE8\xE3\xF0\xE0\xE5\xF2 \xE2 Fallout Fixt, \xE0 \xE2 \xFD\xF2\xEE\xE9 \xEF\xE0\xEF\xEA\xE5 \xE8\xE3\xF0\xFB \xED\xE5\xF2 Fixt (\xED\xE5\xF2 \xEF\xE0\xEF\xEA\xE8 DATA_FIXT). \xC2\xEE\xE7\xFC\xEC\xE8 \xEF\xEE\xEB\xED\xF3\xFE \xEF\xE0\xEF\xEA\xF3 \xE8\xE3\xF0\xFB (\xEA\xE0\xEA \xF3 \xF5\xEE\xF1\xF2\xE0) \xE8 \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE8\xF1\xFC \xF1\xED\xEE\xE2\xE0."
                : "The host plays Fallout Fixt, but this game folder has no Fixt (no DATA_FIXT folder). Take the full game folder (the one the host has) and join again.");
}


void main_menu_no_server_world()
{
    bool russian = main_menu_russian();
    main_menu_message(russian ? "\xD1\xC5\xD0\xC2\xC5\xD0" : "SERVER",
        russian ? "\xCD\xE0 \xFD\xF2\xEE\xEC \xEA\xEE\xEC\xEF\xFC\xFE\xF2\xE5\xF0\xE5 \xE5\xF9\xE5 \xED\xE5\xF2 \xEC\xE8\xF0\xE0 \xF1\xE5\xF0\xE2\xE5\xF0\xE0. \xC7\xE0\xEF\xF3\xF1\xF2\xE8\xF2\xE5 \xF1\xE5\xF0\xE2\xE5\xF0 \xE2 \xE8\xE3\xF0\xE5: F9, \xE7\xE0\xF2\xE5\xEC V."
                : "There is no server world on this PC yet. Start a server in a game: F9, then V.");
}

// Coop: how the friends reach the host's game. Returns 1 home network, 2 Radmin/Hamachi, 3 router (UPnP),
// 4 tunnel (playit.gg), -1 back. The co-op screen then shows that way's steps (C there picks another).
int main_menu_coop_connection()
{
    bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xCE\xC4\xCD\xC0 \xC4\xCE\xCC\xC0\xD8\xCD\xDF\xDF \xD1\xC5\xD2\xDC (LAN)" : "SAME HOME NETWORK (LAN)",
        russian ? "RADMIN VPN \xC8\xCB\xC8 HAMACHI" : "RADMIN VPN OR HAMACHI",
        russian ? "\xD7\xC5\xD0\xC5\xC7 \xD0\xCE\xD3\xD2\xC5\xD0 (UPNP)" : "THROUGH THE ROUTER (UPNP)",
        russian ? "\xD2\xD3\xCD\xCD\xC5\xCB\xDC (PLAYIT.GG)" : "TUNNEL (PLAYIT.GG)",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        main_menu_connection_about(1, russian),
        main_menu_connection_about(2, russian),
        main_menu_connection_about(3, russian),
        main_menu_connection_about(4, russian),
        NULL,
    };
    main_menu_next_help = 2;
    int choice = main_menu_list(russian ? "\xCA\xC0\xCA \xC4\xD0\xD3\xC7\xDC\xDF \xCF\xCE\xC4\xCA\xCB\xDE\xD7\xC0\xD2\xD1\xDF?" : "HOW WILL FRIENDS CONNECT?", labels, abouts, 5, 0);
    return choice >= 0 && choice <= 3 ? choice + 1 : -1;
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

    // The rows as shown: IMPROVEMENTS and GRAPHICS first (the one place for them, from the main menu and in a
    // game), then the screen and language; the intro is in EXTRAS. Each shown row stands for one built below.
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    // Phones and tablets: the game always fills the screen at 640x480, so no window size, interface size
    // or fullscreen rows (a big size there only made everything tiny).
    static const int shown[] = { 6, 7, 9, 0, 5, 8 };
    const int count = 6;
#else
    static const int shown[] = { 6, 7, 9, 0, 1, 2, 3, 5, 8 };
    const int count = 9;
#endif
    int last = 0;
    int rc = -1;
    while (rc == -1) {
        // The rows, in the language picked so far (it shows right away).
        bool changed = russian != startRussian || width != startWidth || height != startHeight
            || scale2x != startScale || windowed != startWindowed;
        bool sizeChanged = width != startWidth || height != startHeight || scale2x != startScale;
        static const char* const gfxNames[4] = { "ORIGINAL", "ORIGINAL + LIGHTING", "UPSCALED", "UPSCALED + LIGHTING" };
        static const char* const gfxNamesRu[4] = { "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB", "\xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB + \xD1\xC2\xC5\xD2", "\xD3\xCB\xD3\xD7\xD8\xC5\xCD\xCD\xC0\xDF", "\xD3\xCB\xD3\xD7\xD8\xC5\xCD\xCD\xC0\xDF + \xD1\xC2\xC5\xD2" };
        char rows[10][96];
        // The game's own preferences screen (volume, brightness, difficulty...): from the main menu too.
        snprintf(rows[9], sizeof(rows[9]), "%s", russian ? "\xC7\xC2\xD3\xCA, \xDF\xD0\xCA\xCE\xD1\xD2\xDC, \xC8\xC3\xD0\xC0" : "SOUND, BRIGHTNESS, GAME");
        if (russian) {
            snprintf(rows[0], sizeof(rows[0]), "\xDF\xC7\xDB\xCA: \xD0\xD3\xD1\xD1\xCA\xC8\xC9");
            if (windowed) {
                snprintf(rows[1], sizeof(rows[1]), "\xD0\xC0\xC7\xCC\xC5\xD0 \xCE\xCA\xCD\xC0: %d x %d", width, height);
            } else {
                snprintf(rows[1], sizeof(rows[1]), "\xD0\xC0\xC7\xCC\xC5\xD0 \xCE\xCA\xCD\xC0: \xCF\xCE \xDD\xCA\xD0\xC0\xCD\xD3");
            }
            snprintf(rows[2], sizeof(rows[2]), "\xC8\xCD\xD2\xC5\xD0\xD4\xC5\xC9\xD1: %s", scale2x != 0 ? "\xCA\xD0\xD3\xCF\xCD\xDB\xC9 (2X)" : (width >= 1280 && height >= 960 ? "\xCE\xC1\xDB\xD7\xCD\xDB\xC9" : "\xCE\xC1\xDB\xD7\xCD\xDB\xC9 (2X: \xCE\xD2 1280x960)"));
            snprintf(rows[3], sizeof(rows[3]), "\xDD\xCA\xD0\xC0\xCD: %s", windowed ? "\xCE\xCA\xCD\xCE" : "\xC2\xCE \xC2\xC5\xD1\xDC \xDD\xCA\xD0\xC0\xCD");
            snprintf(rows[4], sizeof(rows[4]), "\xCF\xCE\xCA\xC0\xC7\xC0\xD2\xDC \xC2\xD1\xD2\xD3\xCF\xCB\xC5\xCD\xC8\xC5");
            snprintf(rows[5], sizeof(rows[5]), "%s", changed ? "\xD1\xCE\xD5\xD0\xC0\xCD\xC8\xD2\xDC" : "\xD1\xCE\xD5\xD0\xC0\xCD\xC8\xD2\xDC (\xCD\xC8\xD7\xC5\xC3\xCE \xCD\xC5 \xC8\xC7\xCC\xC5\xCD\xC5\xCD\xCE)");
            snprintf(rows[6], sizeof(rows[6]), "\xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF");
            snprintf(rows[7], sizeof(rows[7]), "%s: %s", "\xC3\xD0\xC0\xD4\xC8\xCA\xC0", gfxNamesRu[gfx_mode()]);
            snprintf(rows[8], sizeof(rows[8]), "\xCD\xC0\xC7\xC0\xC4");
        } else {
            snprintf(rows[0], sizeof(rows[0]), "LANGUAGE: ENGLISH");
            if (windowed) {
                snprintf(rows[1], sizeof(rows[1]), "WINDOW SIZE: %d x %d", width, height);
            } else {
                snprintf(rows[1], sizeof(rows[1]), "WINDOW SIZE: FITS THE SCREEN");
            }
            snprintf(rows[2], sizeof(rows[2]), "INTERFACE: %s", scale2x != 0 ? "LARGE (2X)" : (width >= 1280 && height >= 960 ? "NORMAL" : "NORMAL (2X: 1280x960+)"));
            snprintf(rows[3], sizeof(rows[3]), "SCREEN: %s", windowed ? "WINDOW" : "FULLSCREEN");
            snprintf(rows[4], sizeof(rows[4]), "PLAY THE INTRO");
            snprintf(rows[5], sizeof(rows[5]), "%s", changed ? "SAVE" : "SAVE (NOTHING CHANGED)");
            snprintf(rows[6], sizeof(rows[6]), "IMPROVEMENTS");
            snprintf(rows[7], sizeof(rows[7]), "GRAPHICS: %s", gfxNames[gfx_mode()]);
            snprintf(rows[8], sizeof(rows[8]), "BACK");
        }
        const char* labels[10];
        for (int index = 0; index < count; index++) {
            labels[index] = rows[shown[index]];
        }
        const char* const abouts[10] = {
            russian ? "\xDF\xE7\xFB\xEA \xF2\xE5\xEA\xF1\xF2\xE0 \xE8\xE3\xF0\xFB \xE8 \xEC\xEE\xE4\xE0. \xCC\xE5\xED\xFF\xE5\xF2\xF1\xFF \xF1\xF0\xE0\xE7\xF3 \xEF\xEE\xF1\xEB\xE5 \xD1\xCE\xD5\xD0\xC0\xCD\xC8\xD2\xDC." : "The language of the game's and the mod's text. Changes right after SAVE.",
            russian ? "\xD0\xE0\xE7\xEC\xE5\xF0 \xEE\xEA\xED\xE0 \xE8\xE3\xF0\xFB. \xD9\xE5\xEB\xF7\xEE\xEA - \xF1\xEB\xE5\xE4\xF3\xFE\xF9\xE8\xE9 \xF0\xE0\xE7\xEC\xE5\xF0. \xC8\xE3\xF0\xE0 \xEF\xE5\xF0\xE5\xE7\xE0\xEF\xF3\xF1\xF2\xE8\xF2\xF1\xFF \xE2 \xED\xE5\xEC \xEF\xEE\xF1\xEB\xE5 \xD1\xCE\xD5\xD0\xC0\xCD\xC8\xD2\xDC." : "The game window's size. Click for the next one. The game restarts in it after SAVE.",
            russian ? "\xCA\xF0\xF3\xEF\xED\xFB\xE9 \xE8\xED\xF2\xE5\xF0\xF4\xE5\xE9\xF1 (\xE2\xF1\xE5 \xE2\xE4\xE2\xEE\xE5 \xE1\xEE\xEB\xFC\xF8\xE5) - \xE4\xEB\xFF \xEE\xEA\xED\xE0 \xEE\xF2 1280x960." : "A large interface (everything twice the size) - for a window of 1280x960 or more.",
            russian ? "\xC2 \xEE\xEA\xED\xE5 \xE8\xEB\xE8 \xE2\xEE \xE2\xE5\xF1\xFC \xFD\xEA\xF0\xE0\xED." : "In a window or fullscreen.",
            russian ? "\xCF\xEE\xEA\xE0\xE7\xE0\xF2\xFC \xE2\xF1\xF2\xF3\xEF\xE8\xF2\xE5\xEB\xFC\xED\xFB\xE9 \xF0\xEE\xEB\xE8\xEA." : "Play the intro movie.",
            russian ? "\xCF\xF0\xE8\xEC\xE5\xED\xE8\xF2\xFC \xE8\xE7\xEC\xE5\xED\xE5\xED\xE8\xFF." : "Apply the changes.",
            russian ? "\xCD\xE5\xEE\xE1\xFF\xE7\xE0\xF2\xE5\xEB\xFC\xED\xFB\xE5 \xE8\xE7\xEC\xE5\xED\xE5\xED\xE8\xFF \xEC\xEE\xE4\xE0: \xE4\xE2\xE5\xF0\xE8, \xF2\xEE\xF0\xE3\xEE\xE2\xF6\xFB, \xF0\xE5\xE6\xE8\xEC\xFB (\xE2\xFB\xE6\xE8\xE2\xE0\xED\xE8\xE5, \xEA\xF0\xE5\xEF\xEA\xE8\xE5 \xE2\xF0\xE0\xE3\xE8), \xEA\xEE\xEE\xEF\xE5\xF0\xE0\xF2\xE8\xE2." : "The mod's optional changes: doors, merchants, modes (survival, tough enemies), co-op.",
            russian ? "\xD2\xE8\xEF \xE3\xF0\xE0\xF4\xE8\xEA\xE8 (\xE2 \xE8\xE3\xF0\xE5 Shift+F8). \xCE\xD0\xC8\xC3\xC8\xCD\xC0\xCB: \xEA\xE0\xEA \xE1\xFB\xEB\xEE, \xF1\xE2\xE5\xF2 \xF7\xE5\xF0\xE5\xE7 256 \xF6\xE2\xE5\xF2\xEE\xE2. \xD6\xC2\xC5\xD2\xC0: \xEC\xE8\xF0 \xEE\xF1\xE2\xE5\xF9\xE5\xED \xE2 \xEF\xEE\xEB\xED\xEE\xEC \xF6\xE2\xE5\xF2\xE5 - \xEF\xEB\xE0\xE2\xED\xFB\xE9 \xF1\xE2\xE5\xF2 \xE8 \xF2\xE5\xED\xFC, \xF6\xE2\xE5\xF2\xED\xEE\xE9 \xF1\xE2\xE5\xF2 \xEE\xF2 \xEE\xE3\xED\xFF \xE8 \xEB\xE0\xEC\xEF, \xF5\xEE\xEB\xEE\xE4\xED\xFB\xE9 \xEE\xF2\xF2\xE5\xED\xEE\xEA \xED\xEE\xF7\xFC\xFE. \xD3\xCB\xD3\xD7\xD8\xC5\xCD\xCD\xC0\xDF: \xD6\xC2\xC5\xD2\xC0 \xF1 \xF7\xE5\xF2\xEA\xE8\xEC\xE8 \xF0\xE8\xF1\xF3\xED\xEA\xE0\xEC\xE8 2x (HD-\xEF\xE0\xEA\xE5\xF2). \xCC\xE5\xED\xFF\xE5\xF2\xF1\xFF \xF1\xF0\xE0\xE7\xF3." : "Graphics type (Shift+F8 in the game). ORIGINAL: as it was, light through the 256 colours. COLOURS: the world is lit in full colour - smooth light and shadow, coloured light from fires and lamps, a cool tint at night. UPSCALED: COLOURS with the sharper 2x art (the HD pack). Changes at once.",
            NULL,
            russian ? "\xC3\xF0\xEE\xEC\xEA\xEE\xF1\xF2\xFC, \xFF\xF0\xEA\xEE\xF1\xF2\xFC, \xF1\xEB\xEE\xE6\xED\xEE\xF1\xF2\xFC \xE8 \xE4\xF0\xF3\xE3\xE8\xE5 \xED\xE0\xF1\xF2\xF0\xEE\xE9\xEA\xE8 \xE8\xE3\xF0\xFB." : "Volume, brightness, difficulty and the game's other preferences.",
        };

        const char* shownAbouts[10];
        for (int index = 0; index < count; index++) {
            shownAbouts[index] = abouts[shown[index]];
        }
        main_menu_next_help = 8;
        int choice = main_menu_list(russian ? "\xCD\xC0\xD1\xD2\xD0\xCE\xC9\xCA\xC8" : "SETTINGS", labels, shownAbouts, count, last);
        int keyCode = choice < 0 || choice >= count ? KEY_ESCAPE : '1' + shown[choice];
        last = choice < 0 ? last : choice;
        // BACK (or Escape) with something changed keeps it, as SAVE does -- the changes were lost before.
        if ((keyCode == '9' || keyCode == KEY_ESCAPE) && changed) {
            keyCode = '6';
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
            gfx_cycle_mode();
            break;
        case '1' + 9:
            // Its own screen (as in a game's menu). The main menu stays on top of every other window, so it is
            // put away meanwhile -- the preferences opened unseen beneath it.
            {
                bool menuWasShown = main_window != -1 && !main_menu_is_hidden;
                if (menuWasShown) {
                    win_hide(main_window);
                }
                options_preferences();
                if (menuWasShown) {
                    win_show(main_window);
                }
            }
            break;
        case '9':
        case KEY_ESCAPE:
            rc = 0;
            break;
        }
    }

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
                // Coop: the old mod menu's order, unlisted (F9 then 1 co-op, 2 map editor, 3 the demo, 4
                // achievements, 5 help, 6 update) -- the automated tests and old habits use it.
                main_menu_play_sound("nmselec1");
                rc = main_menu_quick_list();
                tick = get_time();
                continue;
            } else if (keyCode == KEY_LOWERCASE_N || keyCode == KEY_UPPERCASE_N) {
                // Coop: the old keys still work: N a new game (which Fallout first), L the saves, O settings.
                main_menu_play_sound("nmselec1");
                rc = MAIN_MENU_NEW_GAME;
                continue;
            } else if (keyCode == KEY_LOWERCASE_L || keyCode == KEY_UPPERCASE_L) {
                main_menu_play_sound("nmselec1");
                rc = MAIN_MENU_LOAD_GAME;
                continue;
            } else if (keyCode == KEY_LOWERCASE_O || keyCode == KEY_UPPERCASE_O) {
                main_menu_play_sound("nmselec1");
                rc = MAIN_MENU_OPTIONS;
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


// Coop: MORE in the game's options (Esc during play): the settings, the improvements, achievements and help
// without going back to the main menu. What only works after a restart says so.
void main_menu_in_game_more()
{
    const bool russian = main_menu_russian();
    const char* const labels[] = {
        russian ? "\xCD\xC0\xD1\xD2\xD0\xCE\xC9\xCA\xC8" : "SETTINGS",
        russian ? "\xC4\xCE\xD1\xD2\xC8\xC6\xC5\xCD\xC8\xDF" : "ACHIEVEMENTS",
        russian ? "\xCF\xCE\xCC\xCE\xD9\xDC" : "HELP",
        russian ? "\xCD\xC0\xC7\xC0\xC4" : "BACK",
    };
    const char* const abouts[] = {
        russian ? "\xD3\xCB\xD3\xD7\xD8\xC5\xCD\xC8\xDF \xEC\xEE\xE4\xE0, \xE7\xE0\xF2\xE5\xEC \xFF\xE7\xFB\xEA, \xF0\xE0\xE7\xEC\xE5\xF0 \xEE\xEA\xED\xE0 \xE8 \xE8\xED\xF2\xE5\xF0\xF4\xE5\xE9\xF1\xE0, \xEF\xEE\xEB\xED\xFB\xE9 \xFD\xEA\xF0\xE0\xED. \xDF\xE7\xFB\xEA \xE8 \xF0\xE0\xE7\xEC\xE5\xF0 \xEC\xE5\xED\xFF\xFE\xF2\xF1\xFF \xEF\xEE\xF1\xEB\xE5 \xEF\xE5\xF0\xE5\xE7\xE0\xEF\xF3\xF1\xEA\xE0 \xE8\xE3\xF0\xFB." : "The mod's IMPROVEMENTS, then language, window and interface size, fullscreen. The language and the size change after the game is restarted.",
        russian ? "\xD7\xF2\xEE \xE2\xFB \xF3\xE6\xE5 \xF1\xE4\xE5\xEB\xE0\xEB\xE8 \xE2 \xEC\xEE\xE4\xE5 \xE8 \xF7\xF2\xEE \xE5\xF9\xE5 \xEC\xEE\xE6\xED\xEE." : "What you have done in the mod so far, and what is still to do.",
        russian ? "\xD7\xF2\xEE \xFD\xF2\xEE \xE7\xE0 \xEC\xEE\xE4, \xEA\xE0\xEA \xE8\xE3\xF0\xE0\xF2\xFC \xE2\xEC\xE5\xF1\xF2\xE5, \xF1\xEF\xEE\xF1\xEE\xE1\xFB \xEF\xEE\xE4\xEA\xEB\xFE\xF7\xE5\xED\xE8\xFF, \xEA\xEB\xE0\xE2\xE8\xF8\xE8, \xF0\xE5\xE4\xE0\xEA\xF2\xEE\xF0." : "What this mod is, how to play together, the ways to connect, keys, the editor.",
        NULL,
    };
    const char* restartTitle = russian ? "\xCD\xD3\xC6\xC5\xCD \xCF\xC5\xD0\xC5\xC7\xC0\xCF\xD3\xD1\xCA" : "RESTART NEEDED";
    const char* restartText = russian ? "\xD7\xE0\xF1\xF2\xFC \xE8\xE7\xEC\xE5\xED\xE5\xED\xE8\xE9 \xED\xE0\xF7\xED\xE5\xF2 \xE4\xE5\xE9\xF1\xF2\xE2\xEE\xE2\xE0\xF2\xFC \xF2\xEE\xEB\xFC\xEA\xEE \xEF\xEE\xF1\xEB\xE5 \xEF\xE5\xF0\xE5\xE7\xE0\xEF\xF3\xF1\xEA\xE0 \xE8\xE3\xF0\xFB. \xD1\xEE\xF5\xF0\xE0\xED\xE8\xF2\xE5\xF1\xFC, \xE2\xFB\xE9\xE4\xE8\xF2\xE5 \xE2 \xE3\xEB\xE0\xE2\xED\xEE\xE5 \xEC\xE5\xED\xFE (\xE8\xEB\xE8 \xE7\xE0\xEA\xF0\xEE\xE9\xF2\xE5 \xE8\xE3\xF0\xF3) \xE8 \xE7\xE0\xE3\xF0\xF3\xE7\xE8\xF2\xE5\xF1\xFC \xF1\xED\xEE\xE2\xE0." : "Some of the changes only take effect after the game is restarted. Save, quit to the main menu (or close the game) and load again.";
    int last = 0;
    for (;;) {
        int choice = main_menu_list(russian ? "\xC5\xD9\xC5" : "MORE", labels, abouts, 4, last);
        last = choice >= 0 ? choice : last;
        switch (choice) {
        case 0: {
            int changed = main_menu_settings();
            if (changed == 1 || changed == 3) {
                main_menu_message(restartTitle, restartText);
            } else if (changed == 2) {
                // PLAY THE INTRO: over the game, which is drawn again after it.
                gmovie_play(MOVIE_INTRO, GAME_MOVIE_FADE_IN | GAME_MOVIE_FADE_OUT | GAME_MOVIE_PAUSE_MUSIC);
                tile_refresh_display();
            }
            continue;
        }
        case 1:
            achieve_show_list();
            continue;
        case 2:
            main_menu_help();
            continue;
        default:
            return;
        }
    }
}

} // namespace fallout
