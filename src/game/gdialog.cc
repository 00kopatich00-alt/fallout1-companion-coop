#include "game/gdialog.h"
#include "game/gfx_hd.h"
#include "game/clues.h"
#include "game/npcs.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "game/actions.h"
#include "game/combat.h"
#include "game/combatai.h"
#include "game/critter.h"
#include "game/coopnet.h"
#include "game/cycle.h"
#include "game/display.h"
#include "game/game.h"
#include "game/gmouse.h"
#include "game/gsound.h"
#include "game/intface.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/lip_sync.h"
#include "game/message.h"
#include "game/map.h"
#include "game/object.h"
#include "game/perk.h"
#include "game/proto.h"
#include "game/reaction.h"
#include "game/roll.h"
#include "game/scripts.h"
#include "game/skill.h"
#include "game/stat.h"
#include "game/textobj.h"
#include "game/tile.h"
#include "int/dialog.h"
#include "int/intrpret.h"
#include "game/scripts.h"
#include "int/window.h"
#include "platform_compat.h"
#include "plib/color/color.h"
#include "plib/gnw/button.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/memory.h"
#include "plib/gnw/rect.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace fallout {

// ---- A friend's conversation in the background (Windows) ------------------------------------------------------
// A friend's conversation runs on the host (the NPC's script is here), but in a fiber of its own: each pass of its
// answer loop it gives the host's game a turn (the host walks, fights, loots meanwhile) and goes on the next frame.
// Its windows are made hidden (the friend sees the conversation in its own game) and the screen-wide things a
// conversation does -- pausing the world, taking the mouse, scrolling to the NPC, the music -- are skipped. Barter,
// "tell me about" and the review screen come to the front for their time (the friend watches the host's screen
// for those).
bool gdialog_in_background();
// The conversation's background process (head_bk: the switch to the trade screen and back, the talking head) runs
// in the host's main loop, not in the fiber: it belongs to the background conversation all the same.
static bool gdHeadBkBackground = false;
// The friend's own "tell me about" box is open (see gdialog_client_about()).
static bool gdClientAboutActive = false;
static bool gdialog_bg_ui()
{
    return gdialog_in_background() || gdHeadBkBackground;
}
#define map_disable_bk_processes_for_screen() (gdialog_bg_ui() ? false : map_disable_bk_processes_for_screen())
#define map_enable_bk_processes() (gdialog_bg_ui() ? (void)0 : map_enable_bk_processes())
#define gmouse_disable(flags) (gdialog_bg_ui() ? (void)0 : gmouse_disable(flags))
#define gmouse_enable() (gdialog_bg_ui() ? (void)0 : gmouse_enable())
#define gmouse_disable_scrolling() (gdialog_bg_ui() ? (void)0 : gmouse_disable_scrolling())
#define gmouse_enable_scrolling() (gdialog_bg_ui() ? (void)0 : gmouse_enable_scrolling())
#define tile_scroll_to(tile, flags) (gdialog_bg_ui() ? 0 : tile_scroll_to(tile, flags))
#define tile_set_center(tile, flags) (gdialog_bg_ui() ? 0 : tile_set_center(tile, flags))
#define gsound_background_pause() (gdialog_bg_ui() ? (void)0 : gsound_background_pause())
#define gsound_background_unpause() (gdialog_bg_ui() ? (void)0 : gsound_background_unpause())
#define gsound_background_stop() (gdialog_bg_ui() ? (void)0 : gsound_background_stop())
#define gsound_background_volume_get_set(volume) (gdialog_bg_ui() ? (volume) : gsound_background_volume_get_set(volume))
#define gsound_background_volume_set(volume) (gdialog_bg_ui() ? (void)0 : gsound_background_volume_set(volume))
#define win_add(x, y, width, height, color, flags) win_add(x, y, width, height, color, (flags) | (gdialog_bg_ui() ? WINDOW_HIDDEN : 0))
#define win_show(win) (gdialog_bg_ui() ? (void)0 : win_show(win))


#define GAME_DIALOG_WINDOW_WIDTH 640
#define GAME_DIALOG_WINDOW_HEIGHT 480

#define GAME_DIALOG_REPLY_WINDOW_X 135
#define GAME_DIALOG_REPLY_WINDOW_Y 225
#define GAME_DIALOG_REPLY_WINDOW_WIDTH 379
#define GAME_DIALOG_REPLY_WINDOW_HEIGHT 58

#define GAME_DIALOG_OPTIONS_WINDOW_X 127
#define GAME_DIALOG_OPTIONS_WINDOW_Y 335
#define GAME_DIALOG_OPTIONS_WINDOW_WIDTH 393
#define GAME_DIALOG_OPTIONS_WINDOW_HEIGHT 117

#define GAME_DIALOG_REVIEW_WINDOW_WIDTH 640
#define GAME_DIALOG_REVIEW_WINDOW_HEIGHT 480

#define DIALOG_REVIEW_ENTRIES_CAPACITY 80

#define DIALOG_OPTION_ENTRIES_CAPACITY 30

typedef enum GameDialogReviewWindowButton {
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_SCROLL_UP,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_SCROLL_DOWN,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_DONE,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_COUNT,
} GameDialogReviewWindowButton;

typedef enum GameDialogReviewWindowButtonFrm {
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_UP_NORMAL,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_UP_PRESSED,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_DOWN_NORMAL,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_DOWN_PRESSED,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_DONE_NORMAL,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_DONE_PRESSED,
    GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_COUNT,
} GameDialogReviewWindowButtonFrm;

typedef enum GameDialogReaction {
    GAME_DIALOG_REACTION_GOOD = 49,
    GAME_DIALOG_REACTION_NEUTRAL = 50,
    GAME_DIALOG_REACTION_BAD = 51,
} GameDialogReaction;

typedef struct GameDialogReviewEntry {
    int replyMessageListId;
    int replyMessageId;
    // Can be NULL.
    char* replyText;
    int optionMessageListId;
    int optionMessageId;
    char* optionText;
} GameDialogReviewEntry;

typedef struct GameDialogOptionEntry {
    int messageListId;
    int messageId;
    int reaction;
    int proc;
    int btn;
    int field_14;
    char text[900];
} GameDialogOptionEntry;

typedef struct GameDialogBlock {
    Program* program;
    int replyMessageListId;
    int replyMessageId;
    int offset;

    // NOTE: The is something odd about next two members. There are 2700 bytes,
    // which is 3 x 900, but anywhere in the app only 900 characters is used.
    // The length of text in [DialogOptionEntry] is definitely 900 bytes. There
    // are two possible explanations:
    // - it's an array of 3 elements.
    // - there are three separate elements, two of which are not used, therefore
    // they are not referenced anywhere, but they take up their space.
    //
    // See `gDialogProcessChoice` for more info how this unreferenced range plays
    // important role.
    char replyText[900];
    char field_394[1800];
    GameDialogOptionEntry options[DIALOG_OPTION_ENTRIES_CAPACITY];
} GameDialogBlock;

static int gdialog_hide();
static int gdialog_unhide();
static int gdialog_unhide_reply();
static int gdAddOption(int messageListId, int messageId, int reaction);
static int gdAddOptionStr(int messageListId, const char* text, int reaction);
static void gdReviewFree();
static int gdAddReviewReply(int messageListId, int messageId);
static int gdAddReviewReplyStr(const char* string);
static int gdAddReviewOptionChosen(int messageListId, int messageId);
static int gdAddReviewOptionChosenStr(const char* string);
static int gDialogProcess();
static void gDialogProcessCleanup();
static int gDialogProcessChoice(int a1);
static int gDialogProcessInit();
static void reply_arrow_up(int btn, int keyCode);
static void reply_arrow_down(int btn, int keyCode);
static void reply_arrow_restore(int btn, int keyCode);
static void gDialogProcessHighlight(int index);
static void gDialogProcessUnHighlight(int index);
static void coopnet_dialogue_sync_reset();
static void gDialogProcessReply();
static void gDialogProcessUpdate();
static int gDialogProcessExit();
static void demo_copy_title(int win);
static void demo_copy_options(int win);
static void gDialogRefreshOptionsRect(int win, Rect* drawRect);
static void head_bk();
static void talk_to_scroll_subwin(int win, int a2, unsigned char* a3, unsigned char* a4, unsigned char* a5, int a6, int a7);
static int gdialog_review();
static int gdialog_review_init(int* win);
static int gdialog_review_exit(int* win);
static void gdialog_review_display(int win, int origin);
static int text_to_rect_wrapped(unsigned char* buffer, Rect* rect, char* string, int* a4, int height, int pitch, int color);
static int text_to_rect_func(unsigned char* buffer, Rect* rect, char* string, int* a4, int height, int pitch, int color, int a7);
static int talk_to_create_barter_win();
static void talk_to_destroy_barter_win();
static void dialogue_barter_cleanup_tables();
static void talk_to_pressed_barter(int btn, int keyCode);
static void talk_to_pressed_about(int btn, int keyCode);
static void talk_to_pressed_review(int btn, int keyCode);
static int talk_to_create_dialogue_win();
static void talk_to_destroy_dialogue_win();
static int talk_to_create_background_window();
static int talk_to_refresh_background_window();
static int talk_to_create_head_window();
static void talk_to_destroy_head_window();
static void talk_to_set_up_fidget(int headFrmId, int reaction);
static void talk_to_wait_for_fidget();
static void talk_to_play_transition(int anim);
static void talk_to_translucent_trans_buf_to_buf(unsigned char* src, int srcWidth, int srcHeight, int srcPitch, unsigned char* dest, int destX, int destY, int destPitch, unsigned char* a9, unsigned char* a10);
static void talk_to_display_frame(Art* headFrm, int frame);
static void talk_to_blend_table_init();
static void talk_to_blend_table_exit();
static int about_init();
static void about_exit();
static void about_loop();
static void about_loop_remote(Object* asker);
static int about_process_input(int input);
static void about_update_display(unsigned char should_redraw);
static void about_clear_display(unsigned char should_redraw);
static void about_reset_string();
static void about_process_string();
static int about_lookup_word(const char* search);
static int about_lookup_name(const char* search);

// 0x504FDC
static int fidgetFID = 0;

// 0x504FE0
static CacheEntry* fidgetKey = NULL;

// 0x504FE4
static Art* fidgetFp = NULL;

// 0x504FE8
static int backgroundIndex = 2;

// 0x504FEC
static int lipsFID = 0;

// 0x504FF0
static CacheEntry* lipsKey = NULL;

// 0x504FF4
static Art* lipsFp = NULL;

// Coop: the head art of the reaction transition being played (its Art* is not
// fidgetFp or lipsFp), so the host can tell the client which art a frame is from.
static int headTransitionFid = -1;

// 0x504FF8
static bool gdialog_speech_playing = false;

// 0x504FFC
static unsigned char* headWindowBuffer = NULL;

// 0x505000
static int dialogue_state = 0;

// 0x505004
static int dialogue_switch_mode = 0;

// 0x505008
static int gdialog_state = -1;

// 0x50500C
static bool gdDialogWentOff = false;

// 0x505010
static bool gdDialogTurnMouseOff = false;

// 0x505014
Object* dialog_target = NULL;
// Coop: the hit points of the one talked to when the conversation began (-1: not a critter) -- someone hurting
// or killing them meanwhile (the other players keep moving now) cuts the conversation short.
static int gdTargetStartHp = -1;

// 0x505018
int dialogue_scr_id = -1;

// 0x50501C
static Object* peon_table_obj = NULL;

// 0x505020
static Object* barterer_table_obj = NULL;

// 0x505024
static Object* barterer_temp_obj = NULL;

// 0x505028
static int gdBarterMod = 0;

// 0x50502C
static int dialogueBackWindow = -1;

// 0x505030
static int dialogueWindow = -1;

// 0x505034
static Rect backgrndRects[8] = {
    { 126, 14, 152, 40 },
    { 488, 14, 514, 40 },
    { 126, 188, 152, 214 },
    { 488, 188, 514, 214 },
    { 152, 14, 488, 24 },
    { 152, 204, 488, 214 },
    { 126, 40, 136, 188 },
    { 504, 40, 514, 188 },
};

// 0x5050B4
static int talk_need_to_center = 1;

// 0x5050B8
static bool can_start_new_fidget = false;

// 0x5050BC
static int gd_replyWin = -1;

// 0x5050C0
static int gd_optionsWin = -1;

// 0x5050C4
static int gDialogMusicVol = -1;

// 0x5050C8
static int gdCenterTile = -1;

// 0x5050CC
static int gdPlayerTile = -1;

// 0x5050D0
int dialogue_head = 0;

// 0x5050D4
unsigned char* light_BlendTable = NULL;

// 0x5050D8
unsigned char* dark_BlendTable = NULL;

// 0x5050DC
static int dialogue_just_started = 0;

// 0x5050E0
static int dialogue_seconds_since_last_input = 0;

// Maps phoneme to talking head frame.
//
// 0x5050E4
static int head_phoneme_lookup[PHONEME_COUNT] = {
    0,
    3,
    1,
    1,
    3,
    1,
    1,
    1,
    7,
    8,
    7,
    3,
    1,
    8,
    1,
    7,
    7,
    6,
    6,
    2,
    2,
    2,
    2,
    4,
    4,
    5,
    5,
    2,
    2,
    2,
    2,
    2,
    6,
    2,
    2,
    5,
    8,
    2,
    2,
    2,
    2,
    8,
};

// 0x50518C
static int dialog_state_fix = 0;

// 0x505190
static int boxesWereDisabled = 0;

// 0x505194
static int curReviewSlot = 0;

// 0x505198
static int gdNumOptions = 0;

// 0x50519C
static int gReplyWin = -1;

// 0x5051A0
static int gOptionWin = -1;

// 0x5051A4
static int gdReenterLevel = 0;

// 0x5051A8
static bool gdReplyTooBig = false;

// 0x5051B4
static const char* react_strs[3] = {
    "Said Good",
    "Said Neutral",
    "Said Bad",
};

// 0x5051C0
static int dialogue_subwin_len = 0;

// 0x5051C4
static CacheEntry* reviewKeys[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_COUNT] = {
    INVALID_CACHE_ENTRY,
    INVALID_CACHE_ENTRY,
    INVALID_CACHE_ENTRY,
    INVALID_CACHE_ENTRY,
    INVALID_CACHE_ENTRY,
    INVALID_CACHE_ENTRY,
};

// 0x5051DC
static CacheEntry* reviewBackKey = INVALID_CACHE_ENTRY;

// 0x5051E0
static CacheEntry* reviewDispBackKey = INVALID_CACHE_ENTRY;

// 0x5051E4
static unsigned char* reviewDispBuf = NULL;

// 0x5051E8
static int reviewFidWids[GAME_DIALOG_REVIEW_WINDOW_BUTTON_COUNT] = {
    35,
    35,
    82,
};

// 0x5051F4
static int reviewFidLens[GAME_DIALOG_REVIEW_WINDOW_BUTTON_COUNT] = {
    35,
    37,
    46,
};

// 0x505200
static int reviewFids[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_COUNT] = {
    89, // di_bgdn1.frm - dialog big down arrow
    90, // di_bgdn2.frm - dialog big down arrow
    87, // di_bgup1.frm - dialog big up arrow
    88, // di_bgup2.frm - dialog big up arrow
    91, // di_done1.frm - dialog big done button up
    92, // di_done2.frm - dialog big done button down
};

// 0x505218
static int dgAboutWinKey = -1;

// 0x50521C
static int gdAboutRebuildButtons = 1;

// 0x505220
static unsigned char* gdAboutWinBuf = NULL;

// 0x505224
static bool dial_win_created = false;

// 0x505230
static int about_win = -1;

// 0x505234
static unsigned char* about_win_buf = NULL;

// 0x505238
static CacheEntry* about_button_up_key = NULL;

// 0x50523C
static CacheEntry* about_button_down_key = NULL;

// 0x505240
static char* about_input_string = NULL;

// 0x505244
static char about_input_cursor = '_';

// 0x505248
static Rect about_input_rect = { 22, 32, 265, 45 };

// 0x58CD50
static Rect optionRect;

// 0x58CD60
static Rect replyRect;

// 0x58CD70
static GameDialogReviewEntry reviewList[DIALOG_REVIEW_ENTRIES_CAPACITY];

// 0x58D4F0
unsigned char light_GrayTable[256];

// 0x58D5F0
unsigned char dark_GrayTable[256];

// 0x58D6F0
static unsigned char* backgrndBufs[8];

// 0x58D710
static unsigned int about_last_time;

// 0x58D714
static char about_restore_string[900];

// 0x58DA98
static int about_win_width;

// 0x58DA9C
static int about_input_index;

// 0x58DAA0
static int about_old_font;

// 0x58DAA4
static int reviewOldFont;

// 0x58DAA8
static CacheEntry* dialogue_rest_Key1;

// 0x58DAAC
static CacheEntry* dialogue_rest_Key2;

// 0x58DAB0
static CacheEntry* dialogue_redbut_Key2;

// 0x58DAB4
static CacheEntry* dialogue_redbut_Key1;

// 0x58DAB8
static int dialogue_bids[3];

// 0x58DAC4
static int talkOldFont;

// 0x58DAC8
static GameDialogBlock dialogBlock;

// 0x5951AC
static CacheEntry* upper_hi_key;

// 0x5951B0
static int lower_hi_len;

// 0x5951B4
static int lower_hi_wid;

// 0x5951B8
static int upper_hi_wid;

// Yellow highlight blick effect.
//
// 0x5951BC
static Art* lower_hi_fp;

// 0x5951C0
static int upper_hi_len;

// 0x5951C4
static CacheEntry* lower_hi_key;

// White highlight blick effect.
//
// This effect appears at the top-right corner on dialog display. Together with
// [gDialogLowerHighlight] it gives an effect of depth of the monitor.
//
// 0x5951C8
static Art* upper_hi_fp;

// 0x5951CC
static int oldFont;

// 0x5951D0
static int fidgetAnim;

// 0x5951D4
static unsigned int fidgetTocksPerFrame;

// 0x5951D8
static unsigned int fidgetLastTime;

// 0x5951DC
static int fidgetFrameCounter;

// 0x43DE08
int gdialog_init()
{
    return 0;
}

// 0x43DE0C
int gdialog_reset()
{
    gdialog_free_speech();
    return 0;
}

// 0x43DE0C.
int gdialog_exit()
{
    gdialog_free_speech();
    return 0;
}

// 0x43DE18
// ---- The fiber (see the top of the file) ----
static bool gdFiberActive = false;
static bool gdFiberDone = false;
static bool gdFiberForeground = false;
static Object* gdFiberTarget = NULL;
static Object* gdFiberHostDude = NULL;
static Object* gdFiberDialogDude = NULL;
#ifdef _WIN32
static LPVOID gdFiberMain = NULL;
static LPVOID gdFiberDialog = NULL;

static void CALLBACK gdialog_fiber_proc(LPVOID)
{
    gdialog_enter(gdFiberTarget, 0);
    gdFiberDone = true;
    for (;;) {
        SwitchToFiber(gdFiberMain);
    }
}
#endif

bool gdialog_in_background()
{
#ifdef _WIN32
    return gdFiberActive && !gdFiberForeground && gdFiberDialog != NULL && GetCurrentFiber() == gdFiberDialog;
#else
    return false;
#endif
}

bool gdialog_background_active()
{
    return gdFiberActive;
}

// The main loop: a friend's conversation, in the background. False: it could not (it runs the old way).
bool gdialog_background_start(Object* target)
{
#ifdef _WIN32
    if (gdFiberActive || target == NULL) {
        return false;
    }
    if (gdFiberMain == NULL) {
        gdFiberMain = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(NULL);
        if (gdFiberMain == NULL) {
            return false;
        }
    }
    gdFiberDialog = CreateFiber(8 * 1024 * 1024, gdialog_fiber_proc, NULL);
    if (gdFiberDialog == NULL) {
        return false;
    }
    gdFiberTarget = target;
    gdFiberHostDude = obj_dude;
    gdFiberDialogDude = NULL;
    gdFiberActive = true;
    gdFiberDone = false;
    gdFiberForeground = false;
    debug_printf("\nCoop-talk: a friend's conversation runs in the background (the host plays on)\n");
    gdialog_background_tick();
    return true;
#else
    (void)target;
    return false;
#endif
}

// The main loop, every pass: the friend's conversation goes on until it waits for the friend again.
void gdialog_background_tick()
{
#ifdef _WIN32
    if (!gdFiberActive) {
        return;
    }
    if (!gdFiberDone) {
        if (gdFiberDialogDude != NULL) {
            obj_dude = gdFiberDialogDude;
            inven_set_dude(obj_dude, obj_dude->pid);
        }
        SwitchToFiber(gdFiberDialog);
    }
    if (gdFiberDone) {
        DeleteFiber(gdFiberDialog);
        gdFiberDialog = NULL;
        gdFiberActive = false;
        gdFiberDone = false;
        obj_dude = gdFiberHostDude;
        inven_set_dude(obj_dude, obj_dude->pid);
        debug_printf("\nCoop-talk: the friend's background conversation is over\n");
    }
#endif
}

// The friend's conversation (in its fiber) waits for the next frame; the host's game has its turn meanwhile.
static void gdialog_background_yield()
{
#ifdef _WIN32
    gdFiberDialogDude = obj_dude;
    obj_dude = gdFiberHostDude;
    inven_set_dude(obj_dude, obj_dude->pid);
    SwitchToFiber(gdFiberMain);
    // (gdialog_background_tick() made the friend's character the player again before switching back)
#endif
}

// Barter, "tell me about", the review screen: in front, the old way, for their time.
struct GdialogForeground {
    bool saved;
    GdialogForeground()
        : saved(gdFiberForeground)
    {
        gdFiberForeground = true;
    }
    ~GdialogForeground()
    {
        gdFiberForeground = saved;
    }
};

bool dialog_active()
{
    return dialog_state_fix != 0;
}

// 0x43DE28
int gdialog_talk_opened = 0;
int gdialog_talk_floated = 0;
bool gdialog_probe_only = false;
static bool gdialog_talk_by_friend = false;
bool gdialog_autotest_leave = false;

int gdialog_option_count()
{
    return gdNumOptions;
}

// Autotest: the reply and the answers on screen, each with the message file and line it came from.
void gdialog_log_lines()
{
    if (dialogBlock.replyMessageListId == -4) {
        debug_printf("\nCoop-dialoglines: reply (text): %s\n", dialogBlock.replyText);
    } else {
        char* reply = scr_get_msg_str(dialogBlock.replyMessageListId, dialogBlock.replyMessageId);
        debug_printf("\nCoop-dialoglines: reply %d/%d: %s\n", dialogBlock.replyMessageListId, dialogBlock.replyMessageId, reply != NULL ? reply : "(none)");
    }
    for (int index = 0; index < gdNumOptions; index++) {
        GameDialogOptionEntry* option = &(dialogBlock.options[index]);
        if (option->messageListId == -4) {
            debug_printf("Coop-dialoglines: option (text): %s\n", option->text);
        } else {
            char* text = scr_get_msg_str(option->messageListId, option->messageId);
            debug_printf("Coop-dialoglines: option %d/%d: %s\n", option->messageListId, option->messageId, text != NULL ? text : "(none)");
        }
    }
}

// Coop: one line per Talk in the log -- who talked (the host's character or a friend's), to whom, and what came
// of it: "dialogue" (a conversation opened), "float" (a floating line only), "nothing", or why it was refused.
static void gdialog_talk_result(Object* target, const char* result)
{
    debug_printf("\nCoop-talkresult: id %d pid %d by %s: %s\n", target != NULL ? target->id : -1, target != NULL ? target->pid : -1,
        gdialog_talk_by_friend ? "friend" : "host", result);
    gdialog_probe_only = false;
}

void gdialog_enter(Object* target, int a2)
{
    gdDialogWentOff = false;

    // Coop: see gDialogGo()'s comment -- the client must never enter a real
    // dialogue itself.
    if (coopnet_get_role() == CoopRole::Client) {
        return;
    }
    // Who talks, known now (the friend's turn is over by the time the conversation ends).
    gdialog_talk_by_friend = coopnet_dialogue_driven_by_client();

    if (isInCombat()) {
        debug_printf("\nCoop-debug: gdialog_enter() refused -- isInCombat() true\n");
        gdialog_talk_result(target, "refused (combat)");
        return;
    }

    // Coop: a character of your own (map editor, npcs.h) talks from its file, without a script.
    if (target->sid == -1 && npcs_file_of(target) == NULL) {
        debug_printf("\nCoop-debug: gdialog_enter() refused -- target sid == -1 (pid=%d)\n", target->pid);
        gdialog_talk_result(target, "refused (no script)");
        return;
    }

    // Coop: these visibility/distance checks are measured from obj_dude, the
    // host's character. When the client asked to talk, the speaker is the
    // companion and the range was already checked against it when the request
    // was accepted (coopnet_host_apply_dialogue_start()).
    if (PID_TYPE(target->pid) != OBJ_TYPE_ITEM && SID_TYPE(target->sid) != SCRIPT_TYPE_SPATIAL && !coopnet_dialogue_driven_by_client()) {
        MessageListItem messageListItem;

        if (make_path_func(obj_dude, obj_dude->tile, target->tile, NULL, 0, obj_sight_blocking_at) == 0) {
            // You can't see there.
            messageListItem.num = 660;
            if (message_search(&proto_main_msg_file, &messageListItem)) {
                if (a2) {
                    display_print(messageListItem.text);
                } else {
                    debug_printf(messageListItem.text);
                }
            } else {
                debug_printf("\nError: gdialog: Can't find message!");
            }
            gdialog_talk_result(target, "refused (can't see)");
            return;
        }

        if (tile_dist(obj_dude->tile, target->tile) > 12) {
            // Too far away.
            messageListItem.num = 661;
            if (message_search(&proto_main_msg_file, &messageListItem)) {
                if (a2) {
                    display_print(messageListItem.text);
                } else {
                    debug_printf(messageListItem.text);
                }
            } else {
                debug_printf("\nError: gdialog: Can't find message!");
            }
            gdialog_talk_result(target, "refused (too far)");
            return;
        }
    }

    // Coop: gDialogProcess()'s modal dialogue loop calls coopnet_poll() every
    // tick (see its comment below) so the network stays alive while a
    // conversation is open -- something vanilla single-player never had to
    // do, since its dialogue windows are otherwise fully modal with nothing
    // else running concurrently. If a network-triggered path ever forced a
    // past conversation to end abnormally (skipping scr_dialogue_exit()'s
    // normal cleanup), dialogue_state/gdialog_state/dialogue_switch_mode can
    // be left stuck away from their idle values. Every call to
    // gdialog_enter() is a brand-new top-level conversation -- vanilla's own
    // modal UI guarantees dialogue_state is always 0 by the time a new Talk
    // click can land -- so a nonzero dialogue_state here is unambiguously
    // stale, not a legitimate in-progress conversation, and left alone it
    // makes scr_dialogue_init()'s own `dialogue_state == 1` guard
    // permanently refuse every future conversation with every NPC.
    // Self-heal by clearing it before this attempt.
    if (dialogue_state != 0 || gdialog_state == 1 || dialogue_switch_mode != 0) {
        coopnet_report_glitch("Recovered stale dialogue state before a conversation (dialogue_state=%d gdialog_state=%d switch_mode=%d)",
            dialogue_state, gdialog_state, dialogue_switch_mode);
        dialogue_state = 0;
        gdialog_state = 0;
        dialogue_switch_mode = 0;
    }

    gdCenterTile = tile_center_tile;
    gdBarterMod = 0;
    gdPlayerTile = obj_dude->tile;
    map_disable_bk_processes_for_screen();

    dialog_state_fix = 1;
    dialog_target = target;
    gdTargetStartHp = target != NULL && FID_TYPE(target->fid) == OBJ_TYPE_CRITTER ? target->data.critter.hp : -1;
    dialogue_just_started = 1;

    // Coop: the whole visible conversation (every NPC line and options
    // screen) plays out synchronously inside exec_script_proc() below, via
    // gDialogGo()/gDialogProcess() -- see coopnet_notify_dialogue_state()'s
    // hook in gDialogProcess() for the running commentary sent to the
    // client. This call only ever runs on the host: the client is blocked
    // from reaching gdialog_enter() at all (see gmouse.cc's Client-role
    // guard on the talk click), by design -- only the host can affect
    // dialogue.
    coopnet_dialogue_sync_reset();
    coopnet_notify_dialogue_begin();

    // Coop: a character of the game with extra lines of the map editor's (npcs.h) has them first; they may go on
    // to its own conversation, or replace it.
    gdialog_talk_opened = 0;
    gdialog_talk_floated = 0;
    int extraTalk = npcs_talk_extra(target);

    if (extraTalk == 1) {
        // Done: its own conversation does not follow.
    } else if (target->sid != -1) {
        // Coop: exec_script_proc() silently does nothing when the script's program is
        // flagged exited/stopped/waiting (flags 0x124). An NPC whose script ended up
        // in such a state answers every later Talk with nothing ("npcs don't want to
        // talk again"). Log the state, and drop a wait flag that has no child script
        // behind it (nothing could ever clear it).
        Script* talkScript;
        if (coopnet_get_role() != CoopRole::None && scr_ptr(target->sid, &talkScript) != -1 && talkScript->program != NULL) {
            Program* talkProgram = talkScript->program;
            if ((talkProgram->flags & 0x0124) != 0) {
                debug_printf("\nCoop: talk script of pid=%d (idx %d) is blocked: program flags=0x%x exited=%d child=%p scr_flags=0x%x\n",
                    target->pid, talkScript->scr_script_idx, talkProgram->flags, talkProgram->exited ? 1 : 0, (void*)talkProgram->child, talkScript->scr_flags);
                if (talkProgram->child == NULL && (talkProgram->flags & 0x0120) != 0 && !talkProgram->exited && (talkProgram->flags & 0x01) == 0) {
                    talkProgram->flags &= ~0x0120;
                    debug_printf("\nCoop: cleared the stuck wait flags, now 0x%x\n", talkProgram->flags);
                }
            }
        }
        // Coop: in a conversation the client drives, its character is the one talking. NPC scripts
        // ask about "the player" (dude_obj) all the time -- how far away it stands, its speech
        // skill, gender -- and with the host's character (often far off) in that role many NPCs
        // just did not talk to the friend at all ("people deciding not to talk", found by the
        // barter autotest). Barter already swaps the player the same way.
        Object* coopTalkSavedDude = NULL;
        if (coopnet_get_role() == CoopRole::Host && coopnet_dialogue_driver_companion() != NULL) {
            coopTalkSavedDude = obj_dude;
            obj_dude = coopnet_dialogue_driver_companion();
            debug_printf("\nCoop: the friend's character is the one talking (scripts see it as the player)\n");
        }
        // Only read here: reaction_get() is not a plain getter -- the first time it writes 50 / 2 / 1 into the
        // script's local variables 0-2 (the original reaction layout), and many scripts keep other things there
        // (a Junktown peasant's line to say, its "attacked by the player" flag: "Error" over its head and it ran
        // away from then on).
        int coopReaction = -1;
        ProgramValue coopReactionValue;
        if (scr_get_local_var(target->sid, 2, coopReactionValue) == 0 && coopReactionValue.integerValue != 0
            && scr_get_local_var(target->sid, 0, coopReactionValue) == 0) {
            coopReaction = coopReactionValue.integerValue;
        }
        debug_printf("\nCoop-talk: talker pid %d, charisma %d, speech %d, NPC reaction %d\n", obj_dude->pid,
            stat_level(obj_dude, STAT_CHARISMA), skill_level(obj_dude, SKILL_SPEECH), coopReaction);
        Script* traceScript = NULL;
        if ((coopnet_get_role() == CoopRole::Host || game_demo_version) && scr_ptr(target->sid, &traceScript) != -1 && traceScript->program != NULL) {
            interpretTraceProgram(traceScript->program);
            debug_printf("\nCoop-op trace: talk of pid %d (script idx %d)\n", target->pid, traceScript->scr_script_idx);
            // The script answering belongs to someone else: two objects share one script id (the Aradesh bug: the
            // wrong script answers and the person says nothing). Who else holds it.
            if (traceScript->owner != target) {
                coopnet_report_glitch("talk script of pid=%d (sid 0x%x) belongs to another object", target->pid, target->sid);
            }
            for (int e = 0; e < 3 && traceScript->owner != target; e++) {
                for (Object* o = obj_find_first_at(e); o != NULL; o = obj_find_next_at()) {
                    if (o->sid == target->sid && o != target) {
                        debug_printf("\nCoop-sid: also on pid %d id %d %p (companion %d, dude %d)\n", o->pid, o->id, (void*)o,
                            coopnet_is_companion(o) ? 1 : 0, o == obj_dude ? 1 : 0);
                    }
                }
            }
        }
        exec_script_proc(target->sid, SCRIPT_PROC_TALK);
        interpretTraceProgram(NULL);
        gdialog_talk_result(target, gdialog_talk_opened > 0 ? "dialogue" : (gdialog_talk_floated > 0 ? "float" : "nothing"));
        if (coopTalkSavedDude != NULL) {
            obj_dude = coopTalkSavedDude;
            inven_set_dude(obj_dude, obj_dude->pid);
        }
    } else {
        npcs_talk(target);
    }

    Script* script;
    if (scr_ptr(target->sid, &script) == -1) {
        gmouse_3d_on();
        map_enable_bk_processes();
        scr_exec_map_update_scripts();
        dialog_state_fix = 0;
        coopnet_notify_dialogue_end();
        return;
    }

    if (script->scriptOverrides || dialogue_state != 4) {
        // Not a glitch: plenty of NPCs and signs answer a Talk click with just a
        // floating line (or nothing) instead of opening a dialogue. Debug log only.
        debug_printf("\nCoop: conversation with NPC pid=%d never opened (scriptOverrides=%d dialogue_state=%d clientDriven=%d scriptIdx=%d) distToDude=%d npcTile=%d dudeTile=%d uiDisabled=%d\n",
            target->pid, script->scriptOverrides ? 1 : 0, dialogue_state, coopnet_dialogue_driven_by_client() ? 1 : 0, script->scr_script_idx,
            tile_dist(obj_dude->tile, target->tile), target->tile, obj_dude->tile, game_ui_is_disabled() ? 1 : 0);
        if (script->program != NULL) {
            debug_printf("Coop: ... its program flags=0x%x exited=%d scr_flags=0x%x\n", script->program->flags, script->program->exited ? 1 : 0, script->scr_flags);
        }
        dialogue_just_started = 0;
        map_enable_bk_processes();
        scr_exec_map_update_scripts();
        dialog_state_fix = 0;
        coopnet_notify_dialogue_end();
        return;
    }

    gdialog_free_speech();

    if (gdialog_state == 1) {
        switch (dialogue_switch_mode) {
        case 2:
            talk_to_destroy_dialogue_win();
            break;
        case 1:
            talk_to_destroy_barter_win();
            break;
        default:
            switch (dialogue_state) {
            case 1:
                talk_to_destroy_dialogue_win();
                break;
            case 4:
                talk_to_destroy_barter_win();
                break;
            }
            break;
        }
        scr_dialogue_exit();
    }

    gdialog_state = 0;
    dialogue_state = 0;

    int tile = obj_dude->tile;
    if (gdPlayerTile != tile) {
        gdCenterTile = tile;
    }

    if (gdDialogWentOff) {
        tile_scroll_to(gdCenterTile, 2);
    }

    map_enable_bk_processes();
    scr_exec_map_update_scripts();

    dialog_state_fix = 0;

    // Coop: put the roof back to what the host's own character sees (see
    // the matching obj_coop_focus_roof() call when the conversation began).
    if (coopnet_get_role() == CoopRole::Host) {
        obj_coop_focus_roof(obj_dude->tile, obj_dude->elevation);
    }

    coopnet_notify_dialogue_end();
}

// 0x43E0A0
void dialogue_system_enter()
{
    game_state_update();

    gdDialogTurnMouseOff = true;

    soundUpdate();
    gdialog_enter(dialog_target, 0);
    soundUpdate();

    if (gdPlayerTile != obj_dude->tile) {
        gdCenterTile = obj_dude->tile;
    }

    if (gdDialogWentOff) {
        tile_scroll_to(gdCenterTile, 2);
    }

    game_state_request(GAME_STATE_2);

    game_state_update();
}

// 0x43E10C
void gdialog_setup_speech(const char* audioFileName)
{
    char name[16];
    if (art_get_base_name(OBJ_TYPE_HEAD, dialogue_head & 0xFFF, name) == -1) {
        return;
    }

    if (lips_load_file(audioFileName, name) == -1) {
        return;
    }

    gdialog_speech_playing = true;

    lips_play_speech();

    debug_printf("Starting lipsynch speech");
}

// 0x43E164
void gdialog_free_speech()
{
    if (gdialog_speech_playing) {
        debug_printf("Ending lipsynch system");
        gdialog_speech_playing = false;

        lips_free_speech();
    }
}

// 0x43E18C
int gDialogEnableBK()
{
    add_bk_process(head_bk);
    return 0;
}

// 0x43E19C
int gDialogDisableBK()
{
    remove_bk_process(head_bk);
    return 0;
}

// 0x43E1AC
static int g_coopClientDialogueFocusTile = -1;

int scr_dialogue_init(int headFid, int reaction)
{
    if (dialogue_state == 1) {
        return -1;
    }

    if (gdialog_state == 1) {
        return 0;
    }

    anim_stop();

    boxesWereDisabled = disable_box_bar_win();
    oldFont = text_curr();
    text_font(101);
    dialogSetReplyWindow(135, 225, 379, 58, NULL);
    dialogSetReplyColor(0.3f, 0.3f, 0.3f);
    dialogSetOptionWindow(127, 335, 393, 117, NULL);
    dialogSetOptionColor(0.2f, 0.2f, 0.2f);
    dialogTitle(NULL);
    dialogRegisterWinDrawCallbacks(demo_copy_title, demo_copy_options);
    talk_to_blend_table_init();
    cycle_disable();
    if (gdDialogTurnMouseOff) {
        gmouse_disable(0);
    }
    gmouse_3d_off();
    gmouse_set_cursor(MOUSE_CURSOR_ARROW);
    text_object_reset();

    if (PID_TYPE(dialog_target->pid) != OBJ_TYPE_ITEM) {
        // Coop client puppet: scroll to where the host's speaker really is, not
        // to the placeholder dialog_target (the mirrored host character).
        int scrollTile = g_coopClientDialogueFocusTile != -1 ? g_coopClientDialogueFocusTile : dialog_target->tile;
        tile_scroll_to(scrollTile, 2);
        // Coop host: a conversation the client started is somewhere the host's
        // character may not be near; the scroll stops at its limits and the picture
        // behind the dialogue then shows unrelated ground (parked tyres). Centre on
        // the speaker outright.
        if (g_coopClientDialogueFocusTile == -1 && coopnet_dialogue_driven_by_client()) {
            tile_set_center(dialog_target->tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
        }
    }

    talk_need_to_center = 1;

    talk_to_create_head_window();
    add_bk_process(head_bk);
    talk_to_set_up_fidget(headFid, reaction);
    gdialog_state = 1;
    gmouse_disable_scrolling();

    if (headFid == -1) {
        gDialogMusicVol = gsound_background_volume_get_set(gDialogMusicVol / 2);
    } else {
        gDialogMusicVol = -1;
        // Coop (Improvements: music goes on): paused, and on afterwards from where it was.
        if (game_improvement("music_continues")) {
            gsound_background_pause();
        } else {
            gsound_background_stop();
        }
    }

    gdDialogWentOff = true;

    // Coop: tells the client to bring up its own real visual dialogue
    // puppet (background/frame/portrait, see
    // coopnet_client_begin_dialogue_visual() below) -- no-ops on the
    // client itself (not Host) when this same function runs there as
    // part of that puppet, and no-ops entirely if not connected. See
    // coopnet_notify_dialogue_visual_begin()'s comment in coopnet.h for
    // why this fires here rather than alongside coopnet_notify_dialogue_begin()
    // in gdialog_enter().
    // Coop: a conversation the client started is where the client's companion
    // is, possibly inside a building the host's own character isn't in -- take
    // the roof off the speaker so the head-less "who am I talking to" view
    // actually shows them (see obj_coop_focus_roof()'s comment).
    if (dialog_target != NULL && coopnet_get_role() == CoopRole::Host) {
        obj_coop_focus_roof(dialog_target->tile, dialog_target->elevation);
    }

    coopnet_notify_dialogue_visual_begin(headFid, reaction);

    return 0;
}

// 0x43E32C
int scr_dialogue_exit()
{
    if (dialogue_switch_mode == 2) {
        return -1;
    }

    if (gdialog_state == 0) {
        return 0;
    }

    gdialog_free_speech();
    gdReviewFree();
    remove_bk_process(head_bk);

    if (PID_TYPE(dialog_target->pid) != OBJ_TYPE_ITEM) {
        if (gdPlayerTile != obj_dude->tile) {
            gdCenterTile = obj_dude->tile;
        }
        tile_scroll_to(gdCenterTile, 2);
        // Coop: a conversation a friend held centred this screen on the speaker past the scroll
        // blockers; scrolling back stops at the first blocker, which left the host's screen stuck there
        // (no scrolling until the next map). Go straight back instead.
        if (tile_center_tile != gdCenterTile && coopnet_get_role() != CoopRole::None) {
            tile_set_center(gdCenterTile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
        }
    }

    talk_to_destroy_head_window();

    text_font(oldFont);

    if (fidgetFp != NULL) {
        art_ptr_unlock(fidgetKey);
        fidgetFp = NULL;
    }

    if (lipsKey != NULL) {
        if (art_ptr_unlock(lipsKey) == -1) {
            debug_printf("Failure unlocking lips frame!\n");
        }
        lipsKey = NULL;
        lipsFp = NULL;
        lipsFID = 0;
    }

    // NOTE: Uninline.
    talk_to_blend_table_exit();

    gdialog_state = 0;
    dialogue_state = 0;

    cycle_enable();

    gmouse_enable_scrolling();

    if (gDialogMusicVol == -1) {
        if (game_improvement("music_continues")) {
            gsound_background_unpause();
        } else {
            gsound_background_restart_last(11);
        }
    } else {
        gsound_background_volume_set(gDialogMusicVol);
    }

    if (boxesWereDisabled) {
        enable_box_bar_win();
    }

    boxesWereDisabled = 0;

    if (gdDialogTurnMouseOff) {
        gmouse_enable();

        gdDialogTurnMouseOff = 0;
    }

    gmouse_3d_on();

    gdDialogWentOff = true;

    // Coop: tells the client to tear down its own real visual dialogue
    // puppet, mirroring coopnet_notify_dialogue_visual_begin() above.
    // Same no-op-on-client/no-op-if-disconnected behavior.
    coopnet_notify_dialogue_visual_end();

    return 0;
}

// 0x43E4A4
void gdialog_set_background(int a1)
{
    if (a1 != -1) {
        backgroundIndex = a1;
    }
}

// Coop: the background the running conversation's script chose, sent to the
// client so its talking-head screen shows the same one.
int gdialog_get_background()
{
    return backgroundIndex;
}

// 0x43E4B4
static int gdialog_hide()
{
    if (gd_replyWin != -1) {
        win_hide(gd_replyWin);
    }

    if (gd_optionsWin != -1) {
        win_hide(gd_optionsWin);
    }

    return 0;
}

// 0x43E4E0
static int gdialog_unhide()
{
    if (gd_replyWin != -1) {
        win_show(gd_replyWin);
    }

    if (gd_optionsWin != -1) {
        win_show(gd_optionsWin);
    }

    return 0;
}

// 0x43E50C
static int gdialog_unhide_reply()
{
    if (gd_replyWin != -1) {
        win_show(gd_replyWin);
    }

    return 0;
}

// Renders supplementary message in reply area of the dialog.
//
// 0x43E524
void gdialog_display_msg(char* msg)
{
    if (gd_replyWin == -1) {
        debug_printf("\nError: Reply window doesn't exist!");
    }

    replyRect.ulx = 5;
    replyRect.uly = 10;
    replyRect.lrx = 374;
    replyRect.lry = 58;

    // NOTE: Result is unused. Looks like the intention was to change color.
    perk_level_any(PERK_EMPATHY);

    demo_copy_title(gReplyWin);

    int a4 = 0;

    // NOTE: Uninline.
    text_to_rect_wrapped(win_get_buf(gReplyWin),
        &replyRect,
        msg,
        &a4,
        text_height(),
        379,
        colorTable[992] | 0x2000000);

    win_show(gd_replyWin);
    win_draw(gReplyWin);
}

// 0x43E5E4
int gDialogStart()
{
    curReviewSlot = 0;
    gdNumOptions = 0;
    return 0;
}

// 0x43E5F8
static int gdAddOption(int messageListId, int messageId, int reaction)
{
    if (gdNumOptions >= DIALOG_OPTION_ENTRIES_CAPACITY) {
        debug_printf("\nError: dialog: Ran out of options!");
        return -1;
    }

    GameDialogOptionEntry* optionEntry = &(dialogBlock.options[gdNumOptions]);
    optionEntry->messageListId = messageListId;
    optionEntry->messageId = messageId;
    optionEntry->reaction = reaction;
    optionEntry->btn = -1;
    optionEntry->text[0] = '\0';

    gdNumOptions++;

    return 0;
}

// 0x43E65C
static int gdAddOptionStr(int messageListId, const char* text, int reaction)
{
    if (gdNumOptions >= DIALOG_OPTION_ENTRIES_CAPACITY) {
        debug_printf("\nError: dialog: Ran out of options!");
        return -1;
    }

    GameDialogOptionEntry* optionEntry = &(dialogBlock.options[gdNumOptions]);
    optionEntry->messageListId = -4;
    optionEntry->messageId = -4;
    optionEntry->reaction = reaction;
    optionEntry->btn = -1;
    snprintf(optionEntry->text, sizeof(optionEntry->text), "%c %s", '\x95', text);

    gdNumOptions++;

    return 0;
}

// NOTE: If you look at the scripts handlers, my best guess that their intention
// was to allow scripters to specify proc names instead of proc addresses. They
// dropped this idea, probably because they've updated their own compiler, or
// maybe there was not enough time to complete it. Any way, [procedure] is the
// identifier of the procedure in the script, but it is silently ignored.
//
// 0x43E6D8
int gDialogOption(int messageListId, int messageId, const char* proc, int reaction)
{
    dialogBlock.options[gdNumOptions].proc = 0;

    return gdAddOption(messageListId, messageId, reaction);
}

// NOTE: If you look at the script handlers, my best guess that their intention
// was to allow scripters to specify proc names instead of proc addresses. They
// dropped this idea, probably because they've updated their own compiler, or
// maybe there was not enough time to complete it. Any way, [procedure] is the
// identifier of the procedure in the script, but it is silently ignored.
//
// 0x43E718
int gDialogOptionStr(int messageListId, const char* text, const char* proc, int reaction)
{
    dialogBlock.options[gdNumOptions].proc = 0;

    return gdAddOptionStr(messageListId, text, reaction);
}

// 0x43E758
int gDialogOptionProc(int messageListId, int messageId, int proc, int reaction)
{
    dialogBlock.options[gdNumOptions].proc = proc;

    return gdAddOption(messageListId, messageId, reaction);
}

// 0x43E79C
int gDialogOptionProcStr(int messageListId, const char* text, int proc, int reaction)
{
    dialogBlock.options[gdNumOptions].proc = proc;

    return gdAddOptionStr(messageListId, text, reaction);
}

// 0x43E7E0
int gDialogReply(Program* program, int messageListId, int messageId)
{
    gdAddReviewReply(messageListId, messageId);

    dialogBlock.program = program;
    dialogBlock.replyMessageListId = messageListId;
    dialogBlock.replyMessageId = messageId;
    dialogBlock.offset = 0;
    dialogBlock.replyText[0] = '\0';
    gdNumOptions = 0;

    return 0;
}

// 0x43E81C
int gDialogReplyStr(Program* program, int messageListId, const char* text)
{
    gdAddReviewReplyStr(text);

    dialogBlock.program = program;
    dialogBlock.offset = 0;
    dialogBlock.replyMessageListId = -4;
    dialogBlock.replyMessageId = -4;

    strcpy(dialogBlock.replyText, text);

    gdNumOptions = 0;

    return 0;
}

// Coop: the demo's dialogue tree (see gdialog_demo_say_start()). An answer that goes to another reply of the
// tree has the proc (kDemoGotoBase - reply index).
struct DemoSayOption {
    std::string text;
    std::string target;
    int proc;
};

struct DemoSayReply {
    std::string name;
    std::string text;
    std::vector<DemoSayOption> options;
};

static const int kDemoGotoBase = -1000;
static std::vector<DemoSayReply> demo_say_replies;
static Program* demo_say_program = NULL;

static int demo_say_find(const char* name)
{
    if (name == NULL) {
        return -1;
    }
    for (size_t index = 0; index < demo_say_replies.size(); index++) {
        if (compat_stricmp(demo_say_replies[index].name.c_str(), name) == 0) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

// The reply on the screen, with its answers (an answer to nowhere ends the conversation).
static void demo_say_load(int index)
{
    if (index < 0 || index >= static_cast<int>(demo_say_replies.size())) {
        gdNumOptions = 0;
        return;
    }
    const DemoSayReply& reply = demo_say_replies[index];
    gDialogReplyStr(demo_say_program, -1, reply.text.c_str());
    for (const DemoSayOption& option : reply.options) {
        // An answer the script left without words (a condition not met) is not offered.
        if (option.text.empty()) {
            continue;
        }
        int proc = option.proc;
        if (proc == 0 && !option.target.empty()) {
            int target = demo_say_find(option.target.c_str());
            proc = target != -1 ? kDemoGotoBase - target : 0;
        }
        gDialogOptionProcStr(-1, option.text.c_str(), proc, 50);
    }
    if (gdNumOptions == 0) {
        gDialogOptionProcStr(-1, "...", 0, 50);
    }
}

void gdialog_demo_say_start()
{
    demo_say_replies.clear();
}

void gdialog_demo_say_reply(Program* program, const char* name, const char* text)
{
    demo_say_program = program;
    DemoSayReply reply;
    reply.name = name != NULL ? name : "";
    reply.text = text != NULL ? text : "";
    demo_say_replies.push_back(reply);
}

void gdialog_demo_say_option(const char* text, const char* target, int proc)
{
    if (demo_say_replies.empty()) {
        demo_say_replies.push_back(DemoSayReply());
    }
    DemoSayOption option;
    option.text = text != NULL ? text : "";
    option.target = target != NULL ? target : "";
    option.proc = proc;
    demo_say_replies.back().options.push_back(option);
}

void gdialog_demo_say_goto(const char* name)
{
    demo_say_load(demo_say_find(name));
}

void gdialog_demo_say_message(Program* program, const char* text)
{
    demo_say_program = program;
    gDialogReplyStr(program, -1, text != NULL ? text : "");
    gDialogOption(-2, -2, NULL, 50);
    gDialogSayMessage();
}

void gdialog_demo_say_end(Program* program, int start)
{
    demo_say_program = program;
    debug_printf("\nCoop-demo: a conversation of %d replies\n", static_cast<int>(demo_say_replies.size()));
    if (gdReenterLevel > 0) {
        // Inside a conversation (an answer's procedure built the next part): shown as its next reply.
        demo_say_load(start >= 0 && start < static_cast<int>(demo_say_replies.size()) ? start : 0);
        return;
    }
    gDialogStart();
    demo_say_load(start >= 0 && start < static_cast<int>(demo_say_replies.size()) ? start : 0);
    gDialogGo();
}

void gdialog_demo_say_quit()
{
    gdNumOptions = 0;
}

// 0x43E878
int gDialogGo()
{
    // Coop: the client never runs a real dialogue of its own -- it only
    // watches the host's through the puppet view. A script running in the
    // client's independent copy of the world (e.g. the rent-a-room bed
    // script) used to start one anyway and collide with that puppet window,
    // crashing on a null text buffer (confirmed via a crash dump).
    if (coopnet_get_role() == CoopRole::Client) {
        return 0;
    }

    if (dialogBlock.replyMessageListId == -1) {
        return 0;
    }

    int rc = 0;

    if (gdNumOptions < 1) {
        dialogBlock.options[gdNumOptions].proc = 0;

        if (gDialogOption(-1, -1, NULL, 50) == -1) {
            interpretError("Error setting option.");
            rc = -1;
        }
    }

    if (rc != -1) {
        rc = gDialogProcess();
    }

    gdNumOptions = 0;

    return rc;
}

// 0x43E904
static void gdReviewFree()
{
    for (int index = 0; index < curReviewSlot; index++) {
        GameDialogReviewEntry* entry = &(reviewList[index]);
        entry->replyMessageListId = 0;
        entry->replyMessageId = 0;

        if (entry->replyText != NULL) {
            mem_free(entry->replyText);
            entry->replyText = NULL;
        }

        entry->optionMessageListId = 0;
        entry->optionMessageId = 0;
    }
}

// 0x43E968
static int gdAddReviewReply(int messageListId, int messageId)
{
    if (curReviewSlot >= DIALOG_REVIEW_ENTRIES_CAPACITY) {
        debug_printf("\nError: Ran out of review slots!");
        return -1;
    }

    GameDialogReviewEntry* entry = &(reviewList[curReviewSlot]);
    entry->replyMessageListId = messageListId;
    entry->replyMessageId = messageId;

    // NOTE: I'm not sure why there are two consequtive assignments.
    entry->optionMessageListId = -1;
    entry->optionMessageId = -1;

    entry->optionMessageListId = -3;
    entry->optionMessageId = -3;

    curReviewSlot++;

    return 0;
}

// 0x43E9DC
static int gdAddReviewReplyStr(const char* string)
{
    if (curReviewSlot >= DIALOG_REVIEW_ENTRIES_CAPACITY) {
        debug_printf("\nError: Ran out of review slots!");
        return -1;
    }

    GameDialogReviewEntry* entry = &(reviewList[curReviewSlot]);
    entry->replyMessageListId = -4;
    entry->replyMessageId = -4;

    if (entry->replyText != NULL) {
        mem_free(entry->replyText);
        entry->replyText = NULL;
    }

    entry->replyText = (char*)mem_malloc(strlen(string) + 1);
    strcpy(entry->replyText, string);

    entry->optionMessageListId = -3;
    entry->optionMessageId = -3;
    entry->optionText = NULL;

    curReviewSlot++;

    return 0;
}

// 0x43EACC
static int gdAddReviewOptionChosen(int messageListId, int messageId)
{
    if (curReviewSlot >= DIALOG_REVIEW_ENTRIES_CAPACITY) {
        debug_printf("\nError: Ran out of review slots!");
        return -1;
    }

    GameDialogReviewEntry* entry = &(reviewList[curReviewSlot - 1]);
    entry->optionMessageListId = messageListId;
    entry->optionMessageId = messageId;
    entry->optionText = NULL;

    return 0;
}

// 0x43EB18
static int gdAddReviewOptionChosenStr(const char* string)
{
    if (curReviewSlot >= DIALOG_REVIEW_ENTRIES_CAPACITY) {
        debug_printf("\nError: Ran out of review slots!");
        return -1;
    }

    GameDialogReviewEntry* entry = &(reviewList[curReviewSlot - 1]);
    entry->optionMessageListId = -4;
    entry->optionMessageId = -4;

    entry->optionText = (char*)mem_malloc(strlen(string) + 1);
    strcpy(entry->optionText, string);

    return 0;
}

// 0x43EBB0
int gDialogSayMessage()
{
    mouse_show();
    gDialogGo();

    gdNumOptions = 0;
    dialogBlock.replyMessageListId = -1;

    return 0;
}

// 0x43EBD8
// Coop: gDialogProcess()'s loop below is its own separate blocking loop --
// main_game_loop() (main.cc) never reaches its own coopnet_poll() call
// while a conversation is open, exactly the same problem the companion's
// combat turn had (see coopnet_combat_input()'s comment in coopnet.cc).
// Called once per iteration: keeps the network alive, and relays the
// currently-displayed reply/option text to the client whenever it visibly
// changes (edge-triggered, not every frame, so the client's message log
// doesn't get spammed with the same lines repeated ~10x/second).
// Coop: diff snapshot for coopnet_dialogue_sync_tick() below -- hoisted to
// file scope (was function-local static) so coopnet_dialogue_sync_reset()
// can clear it between separate conversations. As function-locals these
// lived for the whole process lifetime: after the first conversation ended,
// they kept holding its last reply/options, so a second conversation whose
// very first line matched anything left over (most commonly just still
// showing lastOptionCount == 0 with an empty lastReplyText, which a lot of
// short/one-line greetings also start as) was wrongly seen as "no change"
// and never sent -- confirmed via testing as the cause of a second
// conversation showing no dialogue mirror window on the client at all.
static char lastDialogueReplyText[900] = "";
static char lastDialogueOptionText[DIALOG_OPTION_ENTRIES_CAPACITY][900];
static int lastDialogueOptionCount = -1;

// Coop: called from gdialog_enter() right alongside coopnet_notify_dialogue_begin()
// so every new conversation's first synced state is compared against "nothing
// sent yet" rather than whatever the previous, already-ended conversation
// happened to leave behind.
static void coopnet_dialogue_sync_reset()
{
    lastDialogueReplyText[0] = '\0';
    lastDialogueOptionCount = -1;
}

static void coopnet_dialogue_sync_tick()
{
    coopnet_poll();

    if (coopnet_get_role() != CoopRole::Host || !coopnet_is_connected()) {
        return;
    }

    bool changed = lastDialogueOptionCount != gdNumOptions || strcmp(lastDialogueReplyText, dialogBlock.replyText) != 0;
    if (!changed) {
        for (int i = 0; i < gdNumOptions; i++) {
            if (strcmp(lastDialogueOptionText[i], dialogBlock.options[i].text) != 0) {
                changed = true;
                break;
            }
        }
    }

    if (!changed) {
        return;
    }

    strncpy(lastDialogueReplyText, dialogBlock.replyText, sizeof(lastDialogueReplyText) - 1);
    lastDialogueReplyText[sizeof(lastDialogueReplyText) - 1] = '\0';
    lastDialogueOptionCount = gdNumOptions;

    const char* optionTexts[DIALOG_OPTION_ENTRIES_CAPACITY];
    int optionListIds[DIALOG_OPTION_ENTRIES_CAPACITY];
    int optionMsgIds[DIALOG_OPTION_ENTRIES_CAPACITY];
    int optionReactions[DIALOG_OPTION_ENTRIES_CAPACITY];
    for (int i = 0; i < gdNumOptions; i++) {
        strncpy(lastDialogueOptionText[i], dialogBlock.options[i].text, sizeof(lastDialogueOptionText[i]) - 1);
        lastDialogueOptionText[i][sizeof(lastDialogueOptionText[i]) - 1] = '\0';
        optionTexts[i] = dialogBlock.options[i].text;
        optionListIds[i] = dialogBlock.options[i].messageListId;
        optionMsgIds[i] = dialogBlock.options[i].messageId;
        optionReactions[i] = dialogBlock.options[i].reaction;
    }

    coopnet_notify_dialogue_state(dialogBlock.replyMessageListId, dialogBlock.replyMessageId, dialogBlock.replyText,
        optionListIds, optionMsgIds, optionReactions, optionTexts, gdNumOptions);
}

// Client-side only: puppet functions for the REAL visual dialogue system
// (background/frame art, animated head portrait, voice audio), driven by
// network-synced data instead of a locally-running script + the modal
// gDialogProcess() loop. Reuses the actual host-side functions/globals
// wholesale (scr_dialogue_init()/scr_dialogue_exit(), gDialogProcessInit()/
// gDialogProcessUpdate()/gDialogProcessExit(), dialogBlock) rather than
// re-deriving a parallel rendering path -- same visual result as the
// host's own screen, including side effects like disabling the client's
// own mouse/camera/music for the duration (an explicit design choice: the
// client's screen focuses on the conversation the same way the host's
// does, rather than staying free-roam behind a small overlay -- see
// coopnet_notify_dialogue_visual_begin()'s comment in coopnet.h).
static bool g_coopClientDialogueVisualActive = false;

// Coop, friend: its own review screen -- the conversation as it saw it (the replies the host sent, the answers it
// picked), named after the one it talks to and its own character. The network keeps going meanwhile.
static int gdClientTalkTile = -1;
static Object* gdReviewNpc = NULL;
static Object* gdReviewMe = NULL;
static char gdClientLastReviewReply[1024];

static void gdialog_client_review()
{
    gdReviewNpc = NULL;
    if (gdClientTalkTile != -1) {
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile == gdClientTalkTile && FID_TYPE(o->fid) == OBJ_TYPE_CRITTER) {
                gdReviewNpc = o;
                break;
            }
        }
    }
    gdReviewMe = coopnet_get_view_companion();
    debug_printf("\nCoop-review: the friend opens its review (%d entries)\n", curReviewSlot);
    gdialog_review();
    gdReviewNpc = NULL;
    gdReviewMe = NULL;
}

// Coop, friend: it picked answer `index` -- its review gets it.
void gdialog_client_note_pick(int index)
{
    if (!g_coopClientDialogueVisualActive || index < 0 || index >= gdNumOptions || curReviewSlot <= 0) {
        return;
    }
    gdAddReviewOptionChosenStr(dialogBlock.options[index].text);
}

// Coop: players talking to each other -- the conversation screen's reply and answers, as given (no script behind
// them). `review`: the reply goes into the review too.
void gdialog_ptalk_show(const char* reply, const char* const* options, int count, bool review)
{
    if (!g_coopClientDialogueVisualActive) {
        return;
    }
    if (review && reply != NULL && reply[0] != '\0') {
        gdAddReviewReplyStr(reply);
    }
    dialogBlock.replyMessageListId = -4;
    dialogBlock.replyMessageId = -4;
    snprintf(dialogBlock.replyText, sizeof(dialogBlock.replyText), "%s", reply != NULL ? reply : "");
    dialogBlock.offset = 0;
    if (count > DIALOG_OPTION_ENTRIES_CAPACITY) {
        count = DIALOG_OPTION_ENTRIES_CAPACITY;
    }
    gdNumOptions = count;
    for (int i = 0; i < count; i++) {
        GameDialogOptionEntry* entry = &(dialogBlock.options[i]);
        entry->messageListId = -4;
        entry->messageId = -4;
        entry->reaction = GAME_DIALOG_REACTION_NEUTRAL;
        entry->btn = -1;
        snprintf(entry->text, sizeof(entry->text), "%s", options[i]);
    }
    gDialogProcessUpdate();
}

bool coopnet_client_dialogue_visual_active()
{
    return g_coopClientDialogueVisualActive;
}

// Client: draws the head frame the host just drew.
void coopnet_client_apply_head_frame(int fid, int frame)
{
    if (!g_coopClientDialogueVisualActive || dialogueWindow == -1) {
        return;
    }

    CacheEntry* key;
    Art* art = art_ptr_lock(fid, &key);
    if (art == NULL) {
        return;
    }

    if (frame >= 0 && frame < art_frame_max_frame(art)) {
        talk_to_display_frame(art, frame);
    }

    art_ptr_unlock(key);
}

void coopnet_client_begin_dialogue_visual(int headFid, int reaction, int targetTile, int targetElevation)
{
    if (g_coopClientDialogueVisualActive) {
        coopnet_client_end_dialogue_visual();
    }

    // scr_dialogue_init() dereferences dialog_target directly (a
    // camera-scroll convenience, see its own body) -- the client never
    // has the host's actual NPC object, so its own obj_dude (always
    // valid, always OBJ_TYPE_CRITTER) stands in as a harmless
    // placeholder; worst case this just centers the client's camera on
    // its own character, not a crash risk.
    dialog_target = obj_dude;

    // gdialog_setup_speech() (triggered indirectly via
    // coopnet_client_apply_dialogue_visual_state() below, through
    // scr_get_msg_str_speech()) reads this GLOBAL, not a parameter --
    // scr_dialogue_init()'s own headFid argument only feeds the fidget
    // animation, not the voice-audio head-art-name lookup.
    dialogue_head = headFid;

    dialog_state_fix = 1;

    // Coop: the friend's review starts empty; whom it talks to stands there.
    gdReviewFree();
    curReviewSlot = 0;
    gdClientLastReviewReply[0] = '\0';
    gdClientTalkTile = hexGridTileIsValid(targetTile) ? targetTile : -1;

    // scr_dialogue_init() only calls gmouse_disable(0) itself when
    // gdDialogTurnMouseOff is set, which only ever happens via
    // dialogue_system_enter()'s own GAME_STATE_5 continuation path -- not
    // reached from this puppet flow. Disabling explicitly instead,
    // matching the "suspend the client's input too" design choice;
    // paired with an explicit gmouse_enable() in
    // coopnet_client_end_dialogue_visual() below rather than relying on
    // scr_dialogue_exit()'s own (equally gated) re-enable.
    gmouse_disable(0);

    // Show who is being talked to: take the roof off the speaker and scroll to
    // them BEFORE the dialogue window copies the map view into its picture.
    g_coopClientDialogueFocusTile = -1;
    if (hexGridTileIsValid(targetTile) && elevationIsValid(targetElevation) && targetElevation == map_elevation) {
        obj_coop_focus_roof(targetTile, targetElevation);
        g_coopClientDialogueFocusTile = targetTile;
    }

    scr_dialogue_init(headFid, reaction);
    if (g_coopClientDialogueFocusTile != -1) {
        tile_set_center(g_coopClientDialogueFocusTile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
    }
    g_coopClientDialogueFocusTile = -1;
    gDialogProcessInit();

    g_coopClientDialogueVisualActive = true;
}

void coopnet_client_apply_dialogue_visual_state(int replyListId, int replyMsgId, const char* replyText,
    int optionCount, const int* optionListIds, const int* optionMsgIds, const int* optionReactions,
    const char* const* optionTexts)
{
    if (!g_coopClientDialogueVisualActive) {
        return;
    }

    // Coop: the friend's review gets each new reply.
    if (replyText != NULL && replyText[0] != '\0' && strcmp(replyText, gdClientLastReviewReply) != 0) {
        snprintf(gdClientLastReviewReply, sizeof(gdClientLastReviewReply), "%s", replyText);
        gdAddReviewReplyStr(replyText);
    }

    dialogBlock.replyMessageListId = replyListId;
    dialogBlock.replyMessageId = replyMsgId;
    strncpy(dialogBlock.replyText, replyText != NULL ? replyText : "", sizeof(dialogBlock.replyText) - 1);
    dialogBlock.replyText[sizeof(dialogBlock.replyText) - 1] = '\0';
    dialogBlock.offset = 0;

    int count = optionCount;
    if (count > DIALOG_OPTION_ENTRIES_CAPACITY) {
        count = DIALOG_OPTION_ENTRIES_CAPACITY;
    }
    gdNumOptions = count;
    for (int i = 0; i < count; i++) {
        GameDialogOptionEntry* entry = &(dialogBlock.options[i]);
        entry->messageListId = optionListIds[i];
        entry->messageId = optionMsgIds[i];
        entry->reaction = optionReactions[i];
        entry->btn = -1;
        strncpy(entry->text, optionTexts[i] != NULL ? optionTexts[i] : "", sizeof(entry->text) - 1);
        entry->text[sizeof(entry->text) - 1] = '\0';
    }

    // Reuses the exact same drawing/lookup path the host's own
    // gDialogProcess() loop calls on every state change -- re-resolves
    // reply/option text locally when the id is a real message-list entry
    // (>0 for the reply, >=0 for options -- same convention vanilla's own
    // GameDialogBlock already uses), which is also what triggers voice
    // audio as a side effect (scr_get_msg_str_speech() internally calls
    // gdialog_setup_speech()). Falls back to the text already placed
    // above when the id is one of the literal-text sentinels (-1/-2/-4).
    gDialogProcessUpdate();
    // (the friend's "tell me about" box is open: the answer shows above it, as on the host)
    if (gdClientAboutActive) {
        gdialog_unhide_reply();
    }
}

// Client puppet dialogue: the option buttons report hover (1200+i) / unhover
// (1300+i) events exactly like on the host, whose gDialogProcess() loop turns
// them into the highlight. The client has no such loop, so nothing lit up under
// the mouse and the wrong option got clicked. True if the key was a hover event.
bool coopnet_client_dialogue_hover(int keyCode)
{
    if (!g_coopClientDialogueVisualActive) {
        return false;
    }
    if ((mouse_get_buttons() & (MOUSE_EVENT_LEFT_BUTTON_DOWN | MOUSE_EVENT_LEFT_BUTTON_UP)) != 0) {
        // Traced: which window a click on the conversation lands in (the Barter button did not react).
        int mx, my;
        mouse_get_position(&mx, &my);
        debug_printf("\nCoop-dlg: click %s at %d,%d, top window %d, conversation window %d (back %d), event %d\n",
            (mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_DOWN) != 0 ? "down" : "up", mx, my,
            win_get_top_win(mx, my), dialogueWindow, dialogueBackWindow, keyCode);
    }
    if (keyCode >= 1200 && keyCode <= 1250) {
        gDialogProcessHighlight(keyCode - 1200);
        return true;
    }
    if (keyCode >= 1300 && keyCode <= 1330) {
        gDialogProcessUnHighlight(keyCode - 1300);
        return true;
    }
    return false;
}

void coopnet_client_end_dialogue_visual()
{
    if (!g_coopClientDialogueVisualActive) {
        return;
    }

    gDialogProcessExit();
    scr_dialogue_exit();

    dialog_state_fix = 0;
    dialog_target = NULL;
    gmouse_enable();

    g_coopClientDialogueVisualActive = false;
}

static int gDialogProcess()
{
    if (gdReenterLevel == 0) {
        if (gDialogProcessInit() == -1) {
            return -1;
        }
    }

    gdReenterLevel += 1;

    gDialogProcessUpdate();

    int v18 = 0;
    if (dialogBlock.offset != 0) {
        v18 = 1;
        gdReplyTooBig = 1;
    }

    unsigned int tick = get_time();
    int pageCount = 0;
    int pageIndex = 0;
    int pageOffsets[10];
    pageOffsets[0] = 0;
    for (;;) {
        sharedFpsLimiter.mark();

        coopnet_dialogue_sync_tick();

        int keyCode;
        if (gdialog_in_background()) {
            gdialog_background_yield();
            keyCode = -1;
        } else {
            keyCode = get_input();
        }

        // Coop: while the client drives this conversation the host only
        // watches -- its own input is dropped and the client's pick is fed in
        // as the "choose option N" key. See coopnet_dialogue_filter_input().
        keyCode = coopnet_dialogue_filter_input(keyCode);
        if (gdialog_autotest_leave) {
            gdialog_autotest_leave = false;
            keyCode = COOP_DIALOGUE_LEAVE_KEY;
        }

        // Coop: the one talked to was hurt or killed meanwhile (another player attacked them): the conversation
        // is over. The attack itself starts the fight, and the one hit turns on whoever hit them.
        if (gdTargetStartHp >= 0 && dialog_target != NULL && coopnet_get_role() != CoopRole::None
            && (critter_is_dead(dialog_target) || dialog_target->data.critter.hp < gdTargetStartHp)) {
            char text[160];
            snprintf(text, sizeof(text), "%s", critter_is_dead(dialog_target) ? coopnet_tr("The conversation ends: they are dead.") : coopnet_tr("The conversation is cut short: they were attacked!"));
            display_print(text);
            debug_printf("\nCoop: conversation cut short (target hp %d of %d at the start, dead %d)\n", dialog_target->data.critter.hp,
                gdTargetStartHp, critter_is_dead(dialog_target) ? 1 : 0);
            gdTargetStartHp = -1;
            keyCode = COOP_DIALOGUE_LEAVE_KEY;
        }

        // Coop: the friend driving the conversation pressed Escape -- it ends here, like an answer
        // that leads nowhere. Fallout has no such key, but with several players an abandoned
        // conversation would keep everyone else from talking to anybody.
        if (keyCode == COOP_DIALOGUE_LEAVE_KEY) {
            debug_printf("\nCoop: the friend left the conversation (Escape)\n");
            break;
        }

        convertMouseWheelToArrowKey(&keyCode);

        if (keyCode == KEY_CTRL_Q || keyCode == KEY_CTRL_X || keyCode == KEY_F10) {
            game_quit_with_confirm();
        }

        if (game_user_wants_to_quit != 0) {
            break;
        }

        if (keyCode == KEY_CTRL_B && !mouse_click_in(135, 225, 514, 283)) {
            if (gmouse_get_cursor() != MOUSE_CURSOR_ARROW) {
                gmouse_set_cursor(MOUSE_CURSOR_ARROW);
            }
        } else {
            if (dialogue_switch_mode == 3) {
                dialogue_state = 4;

                // Coop: a friend's conversation in the background: the friend trades in its own game (the host
                // plays on); this conversation waits for the result.
                Object* coopBgTrader = coopnet_dialogue_driver_companion();
                if (gdialog_in_background() && coopBgTrader != NULL
                    && coopnet_host_background_barter(coopBgTrader, dialog_target, gdBarterMod, reaction_get(dialog_target))) {
                    while (coopnet_host_barter_waiting(coopBgTrader)) {
                        gdialog_background_yield();
                    }
                    int v5 = dialogue_state;
                    talk_to_destroy_barter_win();
                    dialogue_state = v5;
                    if (v5 == 4) {
                        dialogue_switch_mode = 1;
                        dialogue_state = 1;
                    }
                    continue;
                }

                // Coop: a client-driven barter is the COMPANION's trade -- its
                // inventory, not the host character's -- and the client sees
                // and operates the host's real trade screen (remote screen).
                Object* coopSavedDude = NULL;
                if (coopnet_dialogue_driver_companion() != NULL) {
                    coopSavedDude = obj_dude;
                    obj_dude = coopnet_dialogue_driver_companion();
                    // The trade window reads its player from inven_dude, a
                    // separate variable set earlier -- swapping obj_dude alone
                    // left it on the HOST's character (confirmed via testing:
                    // barter opened the host's inventory).
                    inven_set_dude(obj_dude, obj_dude->pid);
                }
                {
                    GdialogForeground foreground;
                    coopnet_remote_begin();
                    barter_inventory(dialogueWindow, dialog_target, peon_table_obj, barterer_table_obj, gdBarterMod);
                    coopnet_remote_end();
                }
                if (coopSavedDude != NULL) {
                    obj_dude = coopSavedDude;
                    inven_set_dude(obj_dude, obj_dude->pid);
                    coopnet_after_client_barter();
                }
                dialogue_barter_cleanup_tables();

                int v5 = dialogue_state;
                talk_to_destroy_barter_win();
                dialogue_state = v5;

                if (v5 == 4) {
                    dialogue_switch_mode = 1;
                    dialogue_state = 1;
                }
                continue;
            }

            if (dialogue_switch_mode == 6) {
                // Coop: a friend's background conversation: the box is in the friend's game, the host plays on.
                Object* coopBgAsker = coopnet_dialogue_driver_companion();
                if (gdialog_in_background() && coopBgAsker != NULL && coopnet_host_background_about(coopBgAsker)) {
                    about_loop_remote(coopBgAsker);
                } else {
                    coopnet_remote_begin();
                    about_loop();
                    coopnet_remote_end();
                }
            } else if (keyCode == KEY_LOWERCASE_B) {
                talk_to_pressed_barter(-1, -1);
            } else if (keyCode == KEY_LOWERCASE_A) {
                talk_to_pressed_about(-1, -1);
            }
        }

        if (gdReplyTooBig) {
            unsigned int v6 = get_bk_time();
            if (v18) {
                if (elapsed_tocks(v6, tick) >= 10000 || keyCode == KEY_SPACE) {
                    pageCount++;
                    pageIndex++;
                    pageOffsets[pageCount] = dialogBlock.offset;
                    gDialogProcessReply();
                    tick = v6;
                    if (!dialogBlock.offset) {
                        v18 = 0;
                    }
                }
            }

            if (keyCode == KEY_ARROW_UP) {
                if (pageIndex > 0) {
                    pageIndex--;
                    dialogBlock.offset = pageOffsets[pageIndex];
                    v18 = 0;
                    gDialogProcessReply();
                }
            } else if (keyCode == KEY_ARROW_DOWN) {
                if (pageIndex < pageCount) {
                    pageIndex++;
                    dialogBlock.offset = pageOffsets[pageIndex];
                    v18 = 0;
                    gDialogProcessReply();
                } else {
                    if (dialogBlock.offset != 0) {
                        tick = v6;
                        pageIndex++;
                        pageCount++;
                        pageOffsets[pageCount] = dialogBlock.offset;
                        v18 = 0;
                        gDialogProcessReply();
                    }
                }
            }
        }

        if (keyCode != -1) {
            if (keyCode >= 1200 && keyCode <= 1250) {
                gDialogProcessHighlight(keyCode - 1200);
            } else if (keyCode >= 1300 && keyCode <= 1330) {
                gDialogProcessUnHighlight(keyCode - 1300);
            } else if (keyCode >= 48 && keyCode <= 57) {
                int option = keyCode - 49;
                if (option < gdNumOptions) {
                    pageCount = 0;
                    pageIndex = 0;
                    pageOffsets[0] = 0;
                    gdReplyTooBig = 0;

                    if (gDialogProcessChoice(option) == -1) {
                        break;
                    }

                    tick = get_time();

                    if (dialogBlock.offset) {
                        v18 = 1;
                        gdReplyTooBig = 1;
                    } else {
                        v18 = 0;
                    }
                }
            }
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    gdReenterLevel -= 1;

    if (gdReenterLevel == 0) {
        if (gDialogProcessExit() == -1) {
            return -1;
        }
    }

    return 0;
}

// 0x43EEEC
static void gDialogProcessCleanup()
{
    for (int index = 0; index < gdNumOptions; index++) {
        GameDialogOptionEntry* optionEntry = &(dialogBlock.options[index]);

        if (optionEntry->btn != -1) {
            win_delete_button(optionEntry->btn);
            optionEntry->btn = -1;
        }
    }
}

// 0x43EF30
static int gDialogProcessChoice(int a1)
{
    // FIXME: There is a buffer underread bug when `a1` is -1 (pressing 0 on the
    // keyboard, see `gDialogProcess`). When it happens the game looks into unused
    // continuation of `dialogBlock.replyText` (within 0x58F868-0x58FF70 range) which
    // is initialized to 0 according to C spec. I was not able to replicate the
    // same behaviour by extending dialogBlock.replyText to 2700 bytes or introduce
    // new 1800 bytes buffer in between, at least not in debug builds. In order
    // to preserve original behaviour this dummy dialog option entry is used.
    //
    // TODO: Recheck behaviour after introducing |GameDialogBlock|.
    GameDialogOptionEntry dummy;
    memset(&dummy, 0, sizeof(dummy));

    mouse_hide();
    gDialogProcessCleanup();

    GameDialogOptionEntry* dialogOptionEntry = a1 != -1 ? &(dialogBlock.options[a1]) : &dummy;
    if (dialogOptionEntry->messageListId == -4) {
        gdAddReviewOptionChosenStr(dialogOptionEntry->text);
    } else {
        gdAddReviewOptionChosen(dialogOptionEntry->messageListId, dialogOptionEntry->messageId);
    }

    can_start_new_fidget = false;

    gdialog_free_speech();

    int v1 = GAME_DIALOG_REACTION_NEUTRAL;
    switch (dialogOptionEntry->reaction) {
    case GAME_DIALOG_REACTION_GOOD:
        v1 = -1;
        break;
    case GAME_DIALOG_REACTION_NEUTRAL:
        v1 = 0;
        break;
    case GAME_DIALOG_REACTION_BAD:
        v1 = 1;
        break;
    default:
        // See 0x446907 in ecx but this branch should be unreachable. Due to the
        // bug described above, this code is reachable.
        v1 = GAME_DIALOG_REACTION_NEUTRAL;
        debug_printf("\nError: dialog: Empathy Perk: invalid reaction!");
        break;
    }

    demo_copy_title(gReplyWin);
    demo_copy_options(gOptionWin);
    win_draw(gReplyWin);
    win_draw(gOptionWin);

    gDialogProcessHighlight(a1);
    talk_to_critter_reacts(v1);

    gdNumOptions = 0;

    if (gdReenterLevel < 2) {
        if (dialogOptionEntry->proc <= kDemoGotoBase) {
            // Coop: the demo's answer that goes to another reply of its tree.
            demo_say_load(kDemoGotoBase - dialogOptionEntry->proc);
        } else if (dialogOptionEntry->proc != 0) {
            // Coop: a conversation of a character of your own has no script: its answers go to npcs.cc.
            if (dialogBlock.program == NULL) {
                npcs_answer(dialogOptionEntry->proc);
            } else {
                size_t demoRepliesBefore = demo_say_replies.size();
                executeProcedure(dialogBlock.program, dialogOptionEntry->proc);
                // Coop: a demo answer's procedure that added a reply (sayReply/sayOption with no sayEnd):
                // the old dialogue system went on with it.
                if (game_demo_version && gdNumOptions == 0 && demo_say_replies.size() > demoRepliesBefore) {
                    demo_say_load(static_cast<int>(demoRepliesBefore));
                }
            }
        }
    }

    mouse_show();

    if (gdNumOptions == 0) {
        return -1;
    }

    gDialogProcessUpdate();

    return 0;
}

// Creates dialog interface.
//
// 0x43F070
static int gDialogProcessInit()
{
    int upBtn;
    int downBtn;
    int replyWindowX;
    int replyWindowY;
    int optionsWindowX;
    int optionsWindowY;

    talkOldFont = text_curr();
    text_font(101);

    replyWindowX = (screenGetWidth() - GAME_DIALOG_WINDOW_WIDTH) / 2 + GAME_DIALOG_REPLY_WINDOW_X;
    replyWindowY = (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2 + GAME_DIALOG_REPLY_WINDOW_Y;
    gReplyWin = win_add(replyWindowX,
        replyWindowY,
        GAME_DIALOG_REPLY_WINDOW_WIDTH,
        GAME_DIALOG_REPLY_WINDOW_HEIGHT,
        256,
        WINDOW_MOVE_ON_TOP);
    if (gReplyWin == -1) {
        return -1;
    }

    // Top part of the reply window - scroll up.
    upBtn = win_register_button(gReplyWin,
        1,
        1,
        377,
        28,
        -1,
        -1,
        KEY_ARROW_UP,
        -1,
        NULL,
        NULL,
        NULL,
        BUTTON_FLAG_TRANSPARENT);
    if (upBtn != -1) {
        win_register_button_sound_func(upBtn, gsound_red_butt_press, gsound_red_butt_release);
        win_register_button_func(upBtn, reply_arrow_up, reply_arrow_restore, 0, 0);
    }

    // Bottom part of the reply window - scroll down.
    downBtn = win_register_button(gReplyWin,
        1,
        29,
        377,
        28,
        -1,
        -1,
        KEY_ARROW_DOWN,
        -1,
        NULL,
        NULL,
        NULL,
        BUTTON_FLAG_TRANSPARENT);
    if (downBtn != -1) {
        win_register_button_sound_func(downBtn, gsound_red_butt_press, gsound_red_butt_release);
        win_register_button_func(downBtn, reply_arrow_down, reply_arrow_restore, 0, 0);
    }

    optionsWindowX = (screenGetWidth() - GAME_DIALOG_WINDOW_WIDTH) / 2 + GAME_DIALOG_OPTIONS_WINDOW_X;
    optionsWindowY = (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2 + GAME_DIALOG_OPTIONS_WINDOW_Y;
    gOptionWin = win_add(optionsWindowX,
        optionsWindowY,
        GAME_DIALOG_OPTIONS_WINDOW_WIDTH,
        GAME_DIALOG_OPTIONS_WINDOW_HEIGHT,
        256,
        WINDOW_MOVE_ON_TOP);
    if (gOptionWin == -1) {
        return -1;
    }

    return 0;
}

// 0x43F194
static void reply_arrow_up(int btn, int keyCode)
{
    if (gdReplyTooBig) {
        gmouse_set_cursor(MOUSE_CURSOR_SMALL_ARROW_UP);
    }
}

// 0x43F1A8
static void reply_arrow_down(int btn, int keyCode)
{
    if (gdReplyTooBig) {
        gmouse_set_cursor(MOUSE_CURSOR_SMALL_ARROW_DOWN);
    }
}

// 0x43F1BC
static void reply_arrow_restore(int btn, int keyCode)
{
    gmouse_set_cursor(MOUSE_CURSOR_ARROW);
}

// 0x43F1C8
static void gDialogProcessHighlight(int index)
{
    // FIXME: See explanation in `gDialogProcessChoice`.
    GameDialogOptionEntry dummy;
    memset(&dummy, 0, sizeof(dummy));

    GameDialogOptionEntry* dialogOptionEntry = index != -1 ? &(dialogBlock.options[index]) : &dummy;
    if (dialogOptionEntry->btn == 0) {
        return;
    }

    optionRect.ulx = 0;
    optionRect.uly = dialogOptionEntry->field_14;
    optionRect.lrx = 391;
    if (index < gdNumOptions - 1) {
        optionRect.lry = dialogBlock.options[index + 1].field_14 - 1;
    } else {
        optionRect.lry = 111;
    }
    gDialogRefreshOptionsRect(gOptionWin, &optionRect);

    optionRect.ulx = 5;
    optionRect.lrx = 388;

    int color = colorTable[32747] | 0x2000000;
    if (perk_level_any(PERK_EMPATHY)) {
        color = colorTable[32747] | 0x2000000;
        switch (dialogOptionEntry->reaction) {
        case GAME_DIALOG_REACTION_GOOD:
            color = colorTable[31775] | 0x2000000;
            break;
        case GAME_DIALOG_REACTION_NEUTRAL:
            break;
        case GAME_DIALOG_REACTION_BAD:
            color = colorTable[32074] | 0x2000000;
            break;
        default:
            debug_printf("\nError: dialog: Empathy Perk: invalid reaction!");
            break;
        }
    }

    // NOTE: Uninline.
    text_to_rect_wrapped(win_get_buf(gOptionWin),
        &optionRect,
        dialogOptionEntry->text,
        NULL,
        text_height(),
        393,
        color);

    optionRect.ulx = 0;
    optionRect.lrx = 391;
    optionRect.uly = dialogOptionEntry->field_14;
    win_draw_rect(gOptionWin, &optionRect);
}

// 0x43F328
static void gDialogProcessUnHighlight(int index)
{
    GameDialogOptionEntry* dialogOptionEntry = &(dialogBlock.options[index]);

    optionRect.ulx = 0;
    optionRect.uly = dialogOptionEntry->field_14;
    optionRect.lrx = 391;
    if (index < gdNumOptions - 1) {
        optionRect.lry = dialogBlock.options[index + 1].field_14 - 1;
    } else {
        optionRect.lry = 111;
    }
    gDialogRefreshOptionsRect(gOptionWin, &optionRect);

    int color = colorTable[992] | 0x2000000;
    if (perk_level_any(PERK_EMPATHY) != 0) {
        color = colorTable[32747] | 0x2000000;
        switch (dialogOptionEntry->reaction) {
        case GAME_DIALOG_REACTION_GOOD:
            color = colorTable[31] | 0x2000000;
            break;
        case GAME_DIALOG_REACTION_NEUTRAL:
            color = colorTable[992] | 0x2000000;
            break;
        case GAME_DIALOG_REACTION_BAD:
            color = colorTable[31744] | 0x2000000;
            break;
        default:
            debug_printf("\nError: dialog: Empathy Perk: invalid reaction!");
            break;
        }
    }

    optionRect.ulx = 5;
    optionRect.lrx = 388;

    // NOTE: Uninline.
    text_to_rect_wrapped(win_get_buf(gOptionWin),
        &optionRect,
        dialogOptionEntry->text,
        NULL,
        text_height(),
        393,
        color);

    optionRect.lrx = 391;
    optionRect.uly = dialogOptionEntry->field_14;
    optionRect.ulx = 0;
    win_draw_rect(gOptionWin, &optionRect);
}

// 0x43F488
static void gDialogProcessReply()
{
    replyRect.ulx = 5;
    replyRect.uly = 10;
    replyRect.lrx = 374;
    replyRect.lry = 58;

    // NOTE: There is an unused if condition.
    perk_level_any(PERK_EMPATHY);

    demo_copy_title(gReplyWin);

    // NOTE: Uninline.
    text_to_rect_wrapped(win_get_buf(gReplyWin),
        &replyRect,
        dialogBlock.replyText,
        &(dialogBlock.offset),
        text_height(),
        379,
        colorTable[992] | 0x2000000);
    win_draw(gReplyWin);
}

// 0x43F51C
static void gDialogProcessUpdate()
{
    replyRect.ulx = 5;
    replyRect.uly = 10;
    replyRect.lrx = 374;
    replyRect.lry = 58;

    optionRect.ulx = 5;
    optionRect.uly = 5;
    optionRect.lrx = 388;
    optionRect.lry = 112;

    demo_copy_title(gReplyWin);
    demo_copy_options(gOptionWin);

    if (dialogBlock.replyMessageListId > 0) {
        char* s = scr_get_msg_str_speech(dialogBlock.replyMessageListId, dialogBlock.replyMessageId, 1);
        strncpy(dialogBlock.replyText, s, sizeof(dialogBlock.replyText) - 1);
        *(dialogBlock.replyText + sizeof(dialogBlock.replyText) - 1) = '\0';
    }

    gDialogProcessReply();

    int color = colorTable[992] | 0x2000000;

    bool hasEmpathy = perk_level_any(PERK_EMPATHY) != 0;

    int width = optionRect.lrx - optionRect.ulx - 4;

    MessageListItem messageListItem;

    int v21 = 0;

    for (int index = 0; index < gdNumOptions; index++) {
        GameDialogOptionEntry* dialogOptionEntry = &(dialogBlock.options[index]);

        if (hasEmpathy) {
            switch (dialogOptionEntry->reaction) {
            case GAME_DIALOG_REACTION_GOOD:
                color = colorTable[31] | 0x2000000;
                break;
            case GAME_DIALOG_REACTION_NEUTRAL:
                color = colorTable[992] | 0x2000000;
                break;
            case GAME_DIALOG_REACTION_BAD:
                color = colorTable[31744] | 0x2000000;
                break;
            default:
                debug_printf("\nError: dialog: Empathy Perk: invalid reaction!");
                break;
            }
        }

        if (dialogOptionEntry->messageListId >= 0) {
            char* text = scr_get_msg_str_speech(dialogOptionEntry->messageListId, dialogOptionEntry->messageId, 0);
            snprintf(dialogOptionEntry->text, sizeof(dialogOptionEntry->text), "%c %s", '\x95', text);
        } else if (dialogOptionEntry->messageListId == -1) {
            if (index == 0) {
                // Go on
                messageListItem.num = 655;
                if (stat_level(obj_dude, STAT_INTELLIGENCE) < 4) {
                    if (message_search(&proto_main_msg_file, &messageListItem)) {
                        strcpy(dialogOptionEntry->text, messageListItem.text);
                    } else {
                        debug_printf("\nError...can't find message!");
                        return;
                    }
                }
            } else {
                // TODO: Why only space?
                strcpy(dialogOptionEntry->text, " ");
            }
        } else if (dialogOptionEntry->messageListId == -2) {
            // [Done]
            messageListItem.num = 650;
            if (message_search(&proto_main_msg_file, &messageListItem)) {
                snprintf(dialogOptionEntry->text, sizeof(dialogOptionEntry->text), "%c %s", '\x95', messageListItem.text);
            } else {
                debug_printf("\nError...can't find message!");
                return;
            }
        }

        if (optionRect.uly < optionRect.lry) {
            int y = optionRect.uly;

            dialogOptionEntry->field_14 = y;

            if (index == 0) {
                y = 0;
            }

            // NOTE: Uninline.
            text_to_rect_wrapped(win_get_buf(gOptionWin),
                &optionRect,
                dialogOptionEntry->text,
                NULL,
                text_height(),
                393,
                color);

            optionRect.uly += 2;

            int max_y;
            if (index < gdNumOptions - 1) {
                max_y = optionRect.uly;
            } else {
                max_y = optionRect.lry - 1;
            }

            dialogOptionEntry->btn = win_register_button(gOptionWin,
                2,
                y,
                width,
                max_y - y - 4,
                1200 + index,
                1300 + index,
                -1,
                49 + index,
                NULL,
                NULL,
                NULL,
                0);
            if (dialogOptionEntry->btn != -1) {
                win_register_button_sound_func(dialogOptionEntry->btn, gsound_red_butt_press, gsound_red_butt_release);
            } else {
                debug_printf("\nError: Can't create button!");
            }
        }
    }

    win_draw(gReplyWin);
    win_draw(gOptionWin);
}

// 0x43F8D4
static int gDialogProcessExit()
{
    gDialogProcessCleanup();

    win_delete(gReplyWin);
    gReplyWin = -1;

    win_delete(gOptionWin);
    gOptionWin = -1;

    text_font(talkOldFont);

    return 0;
}

// 0x43F910
static void demo_copy_title(int win)
{
    gd_replyWin = win;

    if (win == -1) {
        debug_printf("\nError: demo_copy_title: win invalid!");
        return;
    }

    int width = win_width(win);
    if (width < 1) {
        debug_printf("\nError: demo_copy_title: width invalid!");
        return;
    }

    int height = win_height(win);
    if (height < 1) {
        debug_printf("\nError: demo_copy_title: length invalid!");
        return;
    }

    if (dialogueBackWindow == -1) {
        debug_printf("\nError: demo_copy_title: dialogueBackWindow wasn't created!");
        return;
    }

    unsigned char* src = win_get_buf(dialogueBackWindow);
    if (src == NULL) {
        debug_printf("\nError: demo_copy_title: couldn't get buffer!");
        return;
    }

    unsigned char* dest = win_get_buf(win);

    buf_to_buf(src + 640 * 225 + 135, width, height, 640, dest, width);
}

// 0x43F9D0
static void demo_copy_options(int win)
{
    gd_optionsWin = win;

    if (win == -1) {
        debug_printf("\nError: demo_copy_options: win invalid!");
        return;
    }

    int width = win_width(win);
    if (width < 1) {
        debug_printf("\nError: demo_copy_options: width invalid!");
        return;
    }

    int height = win_height(win);
    if (height < 1) {
        debug_printf("\nError: demo_copy_options: length invalid!");
        return;
    }

    if (dialogueBackWindow == -1) {
        debug_printf("\nError: demo_copy_options: dialogueBackWindow wasn't created!");
        return;
    }

    Rect windowRect;
    win_get_rect(dialogueWindow, &windowRect);
    windowRect.ulx -= (screenGetWidth() - GAME_DIALOG_WINDOW_WIDTH) / 2;
    windowRect.uly -= (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2;

    unsigned char* src = win_get_buf(dialogueWindow);
    if (src == NULL) {
        debug_printf("\nError: demo_copy_options: couldn't get buffer!");
        return;
    }

    unsigned char* dest = win_get_buf(win);
    buf_to_buf(src + 640 * (335 - windowRect.uly) + 127, width, height, 640, dest, width);
}

// 0x43FACC
static void gDialogRefreshOptionsRect(int win, Rect* drawRect)
{
    if (drawRect == NULL) {
        debug_printf("\nError: gDialogRefreshOptionsRect: drawRect NULL!");
        return;
    }

    if (win == -1) {
        debug_printf("\nError: gDialogRefreshOptionsRect: win invalid!");
        return;
    }

    if (dialogueBackWindow == -1) {
        debug_printf("\nError: gDialogRefreshOptionsRect: dialogueBackWindow wasn't created!");
        return;
    }

    Rect windowRect;
    win_get_rect(dialogueWindow, &windowRect);
    windowRect.ulx -= (screenGetWidth() - GAME_DIALOG_WINDOW_WIDTH) / 2;
    windowRect.uly -= (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2;

    unsigned char* src = win_get_buf(dialogueWindow);
    if (src == NULL) {
        debug_printf("\nError: gDialogRefreshOptionsRect: couldn't get buffer!");
        return;
    }

    if (drawRect->uly >= drawRect->lry) {
        debug_printf("\nError: gDialogRefreshOptionsRect: Invalid Rect (too many options)!");
        return;
    }

    if (drawRect->ulx >= drawRect->lrx) {
        debug_printf("\nError: gDialogRefreshOptionsRect: Invalid Rect (too many options)!");
        return;
    }

    int destWidth = win_width(win);
    unsigned char* dest = win_get_buf(win);

    buf_to_buf(
        src + (640 * (335 - windowRect.uly) + 127) + (640 * drawRect->uly + drawRect->ulx),
        drawRect->lrx - drawRect->ulx,
        drawRect->lry - drawRect->uly,
        640,
        dest + destWidth * drawRect->uly,
        destWidth);
}

// Coop, friend: a trade the host sent (the friend's conversation runs on the host): its trade screen, here, in place
// of the conversation window, on the friend's own character; the conversation window comes back afterwards.
void gdialog_client_barter(Object* merchant, Object* me, int mod)
{
    if (!g_coopClientDialogueVisualActive || merchant == NULL || me == NULL) {
        return;
    }
    Object* savedTarget = dialog_target;
    Object* savedDude = obj_dude;
    dialog_target = merchant;
    gdialog_hide();
    talk_to_destroy_dialogue_win();
    if (talk_to_create_barter_win() == 0) {
        obj_dude = me;
        inven_set_dude(obj_dude, obj_dude->pid);
        barter_inventory(dialogueWindow, merchant, peon_table_obj, barterer_table_obj, mod);
        dialogue_barter_cleanup_tables();
        obj_dude = savedDude;
        inven_set_dude(obj_dude, obj_dude->pid);
    }
    talk_to_destroy_barter_win();
    talk_to_create_dialogue_win();
    gdialog_unhide();
    dialogue_switch_mode = 0;
    dialogue_state = 1;
    dialog_target = savedTarget;
    gDialogProcessUpdate();
}

// 0x43FC14
static void head_bk()
{
    struct HeadBkBackground {
        bool saved;
        HeadBkBackground()
            : saved(gdHeadBkBackground)
        {
            gdHeadBkBackground = gdFiberActive && !gdFiberForeground;
        }
        ~HeadBkBackground()
        {
            gdHeadBkBackground = saved;
        }
    } headBkBackground;

    // 0x5051AC
    static int loop_cnt = -1;

    // 0x5051B0
    static unsigned int tocksWaiting = 10000;

    switch (dialogue_switch_mode) {
    case 2:
        loop_cnt = -1;
        dialogue_switch_mode = 3;
        talk_to_destroy_dialogue_win();
        talk_to_create_barter_win();
        break;
    case 5:
        loop_cnt = -1;
        dialogue_switch_mode = 6;
        break;
    case 1:
        loop_cnt = -1;
        dialogue_switch_mode = 0;
        talk_to_destroy_barter_win();
        talk_to_create_dialogue_win();

        // NOTE: Uninline.
        gdialog_unhide();

        break;
    }

    if (fidgetFp == NULL) {
        return;
    }

    // Coop: the client's head is drawn from the host's frames
    // (coopnet_client_apply_head_frame()); only the voice's own housekeeping runs.
    if (coopnet_get_role() == CoopRole::Client) {
        if (gdialog_speech_playing) {
            lips_bkg_proc();
            lips_draw_head = false;

            if (!soundPlaying(lip_info.sound)) {
                gdialog_free_speech();
                can_start_new_fidget = true;
                dialogue_seconds_since_last_input = 3;
                fidgetFrameCounter = 0;
            }
        }
        return;
    }

    if (gdialog_speech_playing) {
        lips_bkg_proc();

        if (lips_draw_head) {
            talk_to_display_frame(lipsFp, head_phoneme_lookup[head_phoneme_current]);
            lips_draw_head = false;
        }

        if (!soundPlaying(lip_info.sound)) {
            gdialog_free_speech();
            talk_to_display_frame(lipsFp, 0);
            can_start_new_fidget = true;
            dialogue_seconds_since_last_input = 3;
            fidgetFrameCounter = 0;
        }
        return;
    }

    if (can_start_new_fidget) {
        if (elapsed_time(fidgetLastTime) >= tocksWaiting) {
            can_start_new_fidget = false;
            dialogue_seconds_since_last_input += tocksWaiting / 1000;
            tocksWaiting = 1000 * (roll_random(0, 3) + 4);
            talk_to_set_up_fidget(fidgetFID & 0xFFF, (fidgetFID & 0xFF0000) >> 16);
        }
        return;
    }

    if (elapsed_time(fidgetLastTime) >= fidgetTocksPerFrame) {
        if (art_frame_max_frame(fidgetFp) <= fidgetFrameCounter) {
            talk_to_display_frame(fidgetFp, 0);
            can_start_new_fidget = true;
        } else {
            talk_to_display_frame(fidgetFp, fidgetFrameCounter);
            fidgetLastTime = get_time();
            fidgetFrameCounter += 1;
        }
    }
}

// FIXME: Due to the bug in `gDialogProcessChoice` this function can receive invalid
// reaction value (50 instead of expected -1, 0, 1). It's handled gracefully by
// the game.
//
// 0x43FE3C
void talk_to_critter_reacts(int a1)
{
    // Coop: the host's reaction animation reaches the client as drawn frames.
    if (coopnet_get_role() == CoopRole::Client) {
        return;
    }

    int v1 = a1 + 1;

    debug_printf("Dialogue Reaction: ");
    if (v1 < 3) {
        debug_printf("%s\n", react_strs[v1]);
    }

    int v3 = a1 + 50;
    dialogue_seconds_since_last_input = 0;

    switch (v3) {
    case GAME_DIALOG_REACTION_GOOD:
        switch (fidgetAnim) {
        case FIDGET_GOOD:
            talk_to_play_transition(HEAD_ANIMATION_VERY_GOOD_REACTION);
            talk_to_set_up_fidget(dialogue_head, FIDGET_GOOD);
            break;
        case FIDGET_NEUTRAL:
            talk_to_play_transition(HEAD_ANIMATION_NEUTRAL_TO_GOOD);
            talk_to_set_up_fidget(dialogue_head, FIDGET_GOOD);
            break;
        case FIDGET_BAD:
            talk_to_play_transition(HEAD_ANIMATION_BAD_TO_NEUTRAL);
            talk_to_set_up_fidget(dialogue_head, FIDGET_NEUTRAL);
            break;
        }
        break;
    case GAME_DIALOG_REACTION_NEUTRAL:
        break;
    case GAME_DIALOG_REACTION_BAD:
        switch (fidgetAnim) {
        case FIDGET_GOOD:
            talk_to_play_transition(HEAD_ANIMATION_GOOD_TO_NEUTRAL);
            talk_to_set_up_fidget(dialogue_head, FIDGET_NEUTRAL);
            break;
        case FIDGET_NEUTRAL:
            talk_to_play_transition(HEAD_ANIMATION_NEUTRAL_TO_BAD);
            talk_to_set_up_fidget(dialogue_head, FIDGET_BAD);
            break;
        case FIDGET_BAD:
            talk_to_play_transition(HEAD_ANIMATION_VERY_BAD_REACTION);
            talk_to_set_up_fidget(dialogue_head, FIDGET_BAD);
            break;
        }
        break;
    }
}

// 0x43FF34
static void talk_to_scroll_subwin(int win, int a2, unsigned char* a3, unsigned char* a4, unsigned char* a5, int a6, int a7)
{
    int v7;
    unsigned char* v9;
    Rect rect;
    unsigned int tick;

    v7 = a6;
    v9 = a4;

    if (a2 == 1) {
        rect.ulx = 0;
        rect.lrx = GAME_DIALOG_WINDOW_WIDTH - 1;
        rect.lry = a6 - 1;

        int v18 = a6 / 10;
        if (a7 == -1) {
            rect.uly = 10;
            v18 = 0;
        } else {
            rect.uly = v18 * 10;
            v7 = a6 % 10;
            v9 += GAME_DIALOG_WINDOW_WIDTH * rect.uly;
        }

        for (; v18 >= 0; v18--) {
            sharedFpsLimiter.mark();

            soundUpdate();
            buf_to_buf(a3,
                GAME_DIALOG_WINDOW_WIDTH,
                v7,
                GAME_DIALOG_WINDOW_WIDTH,
                v9,
                GAME_DIALOG_WINDOW_WIDTH);
            rect.uly -= 10;
            win_draw_rect(win, &rect);
            v7 += 10;
            v9 -= 10 * (GAME_DIALOG_WINDOW_WIDTH);

            tick = get_time();
            while (elapsed_time(tick) < 33) {
            }

            renderPresent();
            sharedFpsLimiter.throttle();
        }
    } else {
        rect.lrx = GAME_DIALOG_WINDOW_WIDTH - 1;
        rect.lry = a6 - 1;
        rect.ulx = 0;
        rect.uly = 0;

        for (int index = a6 / 10; index > 0; index--) {
            sharedFpsLimiter.mark();

            soundUpdate();

            buf_to_buf(a5,
                GAME_DIALOG_WINDOW_WIDTH,
                10,
                GAME_DIALOG_WINDOW_WIDTH,
                v9,
                GAME_DIALOG_WINDOW_WIDTH);

            v9 += 10 * (GAME_DIALOG_WINDOW_WIDTH);
            v7 -= 10;
            a5 += 10 * (GAME_DIALOG_WINDOW_WIDTH);

            buf_to_buf(a3,
                GAME_DIALOG_WINDOW_WIDTH,
                v7,
                GAME_DIALOG_WINDOW_WIDTH,
                v9,
                GAME_DIALOG_WINDOW_WIDTH);

            win_draw_rect(win, &rect);

            rect.uly += 10;

            tick = get_time();
            while (elapsed_time(tick) < 33) {
            }

            renderPresent();
            sharedFpsLimiter.throttle();
        }
    }
}

// 0x440100
static int gdialog_review()
{
    GdialogForeground foreground;
    int win;

    if (gdialog_review_init(&win) == -1) {
        debug_printf("\nError initializing review window!");
        return -1;
    }

    int top_line = 0;
    gdialog_review_display(win, top_line);

    while (true) {
        sharedFpsLimiter.mark();

        if (coopnet_get_role() == CoopRole::Client) {
            coopnet_poll();
            if (!g_coopClientDialogueVisualActive) {
                break;
            }
        }

        int keyCode = get_input();

        if (keyCode == KEY_ESCAPE) {
            break;
        }

        if (keyCode == KEY_ARROW_UP) {
            top_line -= 1;
            if (top_line >= 0) {
                gdialog_review_display(win, top_line);
            } else {
                top_line = 0;
            }
        } else if (keyCode == KEY_ARROW_DOWN) {
            top_line += 1;
            if (top_line <= curReviewSlot - 1) {
                gdialog_review_display(win, top_line);
            } else {
                top_line = curReviewSlot - 1;
            }
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    if (gdialog_review_exit(&win) == -1) {
        return -1;
    }

    return 0;
}

// 0x44017C
static int gdialog_review_init(int* win)
{
    if (gdialog_speech_playing) {
        if (soundPlaying(lip_info.sound)) {
            gdialog_free_speech();
        }
    }

    reviewOldFont = text_curr();

    if (win == NULL) {
        return -1;
    }

    int reviewWindowX = (screenGetWidth() - GAME_DIALOG_REVIEW_WINDOW_WIDTH) / 2;
    int reviewWindowY = (screenGetHeight() - GAME_DIALOG_REVIEW_WINDOW_HEIGHT) / 2;
    *win = win_add(reviewWindowX,
        reviewWindowY,
        GAME_DIALOG_REVIEW_WINDOW_WIDTH,
        GAME_DIALOG_REVIEW_WINDOW_HEIGHT,
        256,
        WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (*win == -1) {
        return -1;
    }

    int fid = art_id(OBJ_TYPE_INTERFACE, 102, 0, 0, 0);
    unsigned char* backgroundFrmData = art_ptr_lock_data(fid, 0, 0, &reviewBackKey);
    if (backgroundFrmData == NULL) {
        win_delete(*win);
        *win = -1;
        return -1;
    }

    unsigned char* windowBuffer = win_get_buf(*win);
    buf_to_buf(backgroundFrmData,
        GAME_DIALOG_REVIEW_WINDOW_WIDTH,
        GAME_DIALOG_REVIEW_WINDOW_HEIGHT,
        GAME_DIALOG_REVIEW_WINDOW_WIDTH,
        windowBuffer,
        GAME_DIALOG_REVIEW_WINDOW_WIDTH);

    art_ptr_unlock(reviewBackKey);
    reviewBackKey = INVALID_CACHE_ENTRY;

    unsigned char* buttonFrmData[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_COUNT];

    int index;
    for (index = 0; index < GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_COUNT; index++) {
        int fid = art_id(OBJ_TYPE_INTERFACE, reviewFids[index], 0, 0, 0);
        buttonFrmData[index] = art_ptr_lock_data(fid, 0, 0, &(reviewKeys[index]));
        if (buttonFrmData[index] == NULL) {
            break;
        }
    }

    if (index != GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_COUNT) {
        gdialog_review_exit(win);
        return -1;
    }

    int upBtn = win_register_button(*win,
        475,
        152,
        reviewFidWids[GAME_DIALOG_REVIEW_WINDOW_BUTTON_SCROLL_UP],
        reviewFidLens[GAME_DIALOG_REVIEW_WINDOW_BUTTON_SCROLL_UP],
        -1,
        -1,
        -1,
        KEY_ARROW_UP,
        buttonFrmData[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_UP_NORMAL],
        buttonFrmData[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_UP_PRESSED],
        NULL,
        BUTTON_FLAG_TRANSPARENT);
    if (upBtn == -1) {
        gdialog_review_exit(win);
        return -1;
    }

    win_register_button_sound_func(upBtn, gsound_med_butt_press, gsound_med_butt_release);

    int downBtn = win_register_button(*win,
        475,
        191,
        reviewFidWids[GAME_DIALOG_REVIEW_WINDOW_BUTTON_SCROLL_DOWN],
        reviewFidLens[GAME_DIALOG_REVIEW_WINDOW_BUTTON_SCROLL_DOWN],
        -1,
        -1,
        -1,
        KEY_ARROW_DOWN,
        buttonFrmData[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_DOWN_NORMAL],
        buttonFrmData[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_ARROW_DOWN_PRESSED],
        NULL,
        BUTTON_FLAG_TRANSPARENT);
    if (downBtn == -1) {
        gdialog_review_exit(win);
        return -1;
    }

    win_register_button_sound_func(downBtn, gsound_med_butt_press, gsound_med_butt_release);

    int doneBtn = win_register_button(*win,
        499,
        398,
        reviewFidWids[GAME_DIALOG_REVIEW_WINDOW_BUTTON_DONE],
        reviewFidLens[GAME_DIALOG_REVIEW_WINDOW_BUTTON_DONE],
        -1,
        -1,
        -1,
        KEY_ESCAPE,
        buttonFrmData[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_DONE_NORMAL],
        buttonFrmData[GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_DONE_PRESSED],
        NULL,
        BUTTON_FLAG_TRANSPARENT);
    if (doneBtn == -1) {
        gdialog_review_exit(win);
        return -1;
    }

    win_register_button_sound_func(doneBtn, gsound_red_butt_press, gsound_red_butt_release);

    text_font(101);

    win_draw(*win);

    remove_bk_process(head_bk);

    int backgroundFid = art_id(OBJ_TYPE_INTERFACE, 102, 0, 0, 0);
    reviewDispBuf = art_ptr_lock_data(backgroundFid, 0, 0, &reviewDispBackKey);
    if (reviewDispBuf == NULL) {
        gdialog_review_exit(win);
        return -1;
    }

    return 0;
}

// 0x44045C
static int gdialog_review_exit(int* win)
{
    add_bk_process(head_bk);

    for (int index = 0; index < GAME_DIALOG_REVIEW_WINDOW_BUTTON_FRM_COUNT; index++) {
        if (reviewKeys[index] != INVALID_CACHE_ENTRY) {
            art_ptr_unlock(reviewKeys[index]);
            reviewKeys[index] = INVALID_CACHE_ENTRY;
        }
    }

    if (reviewDispBackKey != INVALID_CACHE_ENTRY) {
        art_ptr_unlock(reviewDispBackKey);
        reviewDispBackKey = INVALID_CACHE_ENTRY;
        reviewDispBuf = NULL;
    }

    text_font(reviewOldFont);

    if (win == NULL) {
        return -1;
    }

    win_delete(*win);
    *win = -1;

    return 0;
}

// 0x4404E4
static void gdialog_review_display(int win, int origin)
{
    Rect entriesRect;
    entriesRect.ulx = 113;
    entriesRect.uly = 76;
    entriesRect.lrx = 422;
    entriesRect.lry = 418;

    int v20 = text_height() + 2;
    unsigned char* windowBuffer = win_get_buf(win);
    if (windowBuffer == NULL) {
        debug_printf("\nError: gdialog: review: can't find buffer!");
        return;
    }

    int width = GAME_DIALOG_WINDOW_WIDTH;
    buf_to_buf(
        reviewDispBuf + width * entriesRect.uly + entriesRect.ulx,
        width,
        entriesRect.lry - entriesRect.uly + 15,
        width,
        windowBuffer + width * entriesRect.uly + entriesRect.ulx,
        width);

    int y = 76;
    for (int index = origin; index < curReviewSlot; index++) {
        GameDialogReviewEntry* dialogReviewEntry = &(reviewList[index]);

        char name[60];
        snprintf(name, sizeof(name), "%s:", object_name(gdReviewNpc != NULL ? gdReviewNpc : dialog_target));
        win_print(win, name, 180, 88, y, colorTable[992] | 0x2000000);
        entriesRect.uly += v20;

        char* replyText;
        if (dialogReviewEntry->replyMessageListId <= -3) {
            replyText = dialogReviewEntry->replyText;
        } else {
            replyText = scr_get_msg_str(dialogReviewEntry->replyMessageListId, dialogReviewEntry->replyMessageId);
        }

        if (replyText == NULL) {
            GNWSystemError("\nGDialog::Error Grabbing text message!");
            exit(1);
        }

        // NOTE: Uninline.
        y = text_to_rect_wrapped(windowBuffer + 113,
            &entriesRect,
            replyText,
            NULL,
            text_height(),
            640,
            colorTable[768] | 0x2000000);

        if (dialogReviewEntry->optionMessageListId != -3) {
            snprintf(name, sizeof(name), "%s:", object_name(gdReviewMe != NULL ? gdReviewMe : obj_dude));
            win_print(win, name, 180, 88, y, colorTable[21140] | 0x2000000);
            entriesRect.uly += v20;

            char* optionText;
            if (dialogReviewEntry->optionMessageListId <= -3) {
                optionText = dialogReviewEntry->optionText;
            } else {
                optionText = scr_get_msg_str(dialogReviewEntry->optionMessageListId, dialogReviewEntry->optionMessageId);
            }

            if (optionText == NULL) {
                GNWSystemError("\nGDialog::Error Grabbing text message!");
                exit(1);
            }

            // NOTE: Uninline.
            y = text_to_rect_wrapped(windowBuffer + 113,
                &entriesRect,
                optionText,
                NULL,
                text_height(),
                640,
                colorTable[15855] | 0x2000000);
        }

        if (y >= 407) {
            break;
        }
    }

    entriesRect.ulx = 88;
    entriesRect.uly = 76;
    entriesRect.lry += 14;
    entriesRect.lrx = 434;
    win_draw_rect(win, &entriesRect);
}

// 0x440748
static int text_to_rect_wrapped(unsigned char* buffer, Rect* rect, char* string, int* a4, int height, int pitch, int color)
{
    return text_to_rect_func(buffer, rect, string, a4, height, pitch, color, 1);
}

// 0x440768
static int text_to_rect_func(unsigned char* buffer, Rect* rect, char* string, int* a4, int height, int pitch, int color, int a7)
{
    char* start;
    if (a4 != NULL) {
        start = string + *a4;
    } else {
        start = string;
    }

    int maxWidth = rect->lrx - rect->ulx;
    char* end = NULL;
    while (start != NULL && *start != '\0') {
        if (text_width(start) > maxWidth) {
            end = start + 1;
            while (*end != '\0' && *end != ' ') {
                end++;
            }

            if (*end != '\0') {
                char* lookahead = end + 1;
                while (lookahead != NULL) {
                    while (*lookahead != '\0' && *lookahead != ' ') {
                        lookahead++;
                    }

                    if (*lookahead == '\0') {
                        lookahead = NULL;
                    } else {
                        *lookahead = '\0';
                        if (text_width(start) >= maxWidth) {
                            *lookahead = ' ';
                            lookahead = NULL;
                        } else {
                            end = lookahead;
                            *lookahead = ' ';
                            lookahead++;
                        }
                    }
                }

                if (*end == ' ') {
                    *end = '\0';
                }
            } else {
                if (rect->lry - text_height() < rect->uly) {
                    return rect->uly;
                }

                if (a7 != 1 || start == string) {
                    text_to_buf(buffer + pitch * rect->uly + 10, start, maxWidth, pitch, color);
                } else {
                    text_to_buf(buffer + pitch * rect->uly, start, maxWidth, pitch, color);
                }

                if (a4 != NULL) {
                    *a4 += strlen(start) + 1;
                }

                rect->uly += height;
                return rect->uly;
            }
        }

        if (text_width(start) > maxWidth) {
            debug_printf("\nError: display_msg: word too long!");
            break;
        }

        if (a7 != 0) {
            if (rect->lry - text_height() < rect->uly) {
                if (end != NULL && *end == '\0') {
                    *end = ' ';
                }
                return rect->uly;
            }

            unsigned char* dest;
            if (a7 != 1 || start == string) {
                dest = buffer + 10;
            } else {
                dest = buffer;
            }
            text_to_buf(dest + pitch * rect->uly, start, maxWidth, pitch, color);
        }

        if (a4 != NULL && end != NULL) {
            *a4 += strlen(start) + 1;
        }

        rect->uly += height;

        if (end != NULL) {
            start = end + 1;
            if (*end == '\0') {
                *end = ' ';
            }
            end = NULL;
        } else {
            start = NULL;
        }
    }

    if (a4 != NULL) {
        *a4 = 0;
    }

    return rect->uly;
}

// 0x4409DC
void gdialogSetBarterMod(int modifier)
{
    gdBarterMod = modifier;
}

// 0x4409E4
int gdActivateBarter(int modifier)
{
    if (!dialog_state_fix) {
        return -1;
    }

    gdBarterMod = modifier;
    talk_to_pressed_barter(-1, -1);
    dialogue_state = 4;
    dialogue_switch_mode = 2;

    return 0;
}

// 0x440A30
void barter_end_to_talk_to()
{
    dialogQuit();
    dialogClose();
    updatePrograms();
    updateWindows();
    dialogue_state = 1;
    dialogue_switch_mode = 1;
}

// 0x440A58
static int talk_to_create_barter_win()
{
    int fid;
    unsigned char* normal;
    unsigned char* pressed;

    dialogue_state = 4;

    int backgroundFid = art_id(OBJ_TYPE_INTERFACE, 111, 0, 0, 0);
    CacheEntry* backgroundHandle;
    Art* backgroundFrm = art_ptr_lock(backgroundFid, &backgroundHandle);
    if (backgroundFrm == NULL) {
        return -1;
    }

    unsigned char* backgroundData = art_frame_data(backgroundFrm, 0, 0);
    if (backgroundData == NULL) {
        art_ptr_unlock(backgroundHandle);
        return -1;
    }

    dialogue_subwin_len = art_frame_length(backgroundFrm, 0, 0);

    int barterWindowX = (screenGetWidth() - GAME_DIALOG_WINDOW_WIDTH) / 2;
    int barterWindowY = (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2 + GAME_DIALOG_WINDOW_HEIGHT - dialogue_subwin_len;
    dialogueWindow = win_add(barterWindowX,
        barterWindowY,
        GAME_DIALOG_WINDOW_WIDTH,
        dialogue_subwin_len,
        256,
        WINDOW_DONT_MOVE_TOP);
    if (dialogueWindow == -1) {
        art_ptr_unlock(backgroundHandle);
        return -1;
    }

    int width = GAME_DIALOG_WINDOW_WIDTH;

    unsigned char* windowBuffer = win_get_buf(dialogueWindow);
    unsigned char* backgroundWindowBuffer = win_get_buf(dialogueBackWindow);
    buf_to_buf(backgroundWindowBuffer + width * (480 - dialogue_subwin_len), width, dialogue_subwin_len, width, windowBuffer, width);

    talk_to_scroll_subwin(dialogueWindow, 1, backgroundData, windowBuffer, NULL, dialogue_subwin_len, 0);

    art_ptr_unlock(backgroundHandle);

    fid = art_id(OBJ_TYPE_INTERFACE, 96, 0, 0, 0);
    normal = art_ptr_lock_data(fid, 0, 0, &dialogue_redbut_Key1);
    if (normal == NULL) {
        return -1;
    }

    fid = art_id(OBJ_TYPE_INTERFACE, 95, 0, 0, 0);
    pressed = art_ptr_lock_data(fid, 0, 0, &dialogue_redbut_Key2);
    if (pressed == NULL) {
        return -1;
    }

    // TRADE
    dialogue_bids[0] = win_register_button(dialogueWindow,
        41,
        163,
        14,
        14,
        -1,
        -1,
        -1,
        KEY_LOWERCASE_M,
        normal,
        pressed,
        0,
        BUTTON_FLAG_TRANSPARENT);
    if (dialogue_bids[0] != -1) {
        win_register_button_sound_func(dialogue_bids[0], gsound_med_butt_press, gsound_med_butt_release);
    }

    // TALK
    dialogue_bids[1] = win_register_button(dialogueWindow,
        584,
        162,
        14,
        14,
        -1,
        -1,
        -1,
        KEY_LOWERCASE_T,
        normal,
        pressed,
        0,
        BUTTON_FLAG_TRANSPARENT);
    if (dialogue_bids[1] != -1) {
        win_register_button_sound_func(dialogue_bids[1], gsound_med_butt_press, gsound_med_butt_release);
    }

    if (obj_new(&peon_table_obj, -1, -1) == -1) {
        return -1;
    }

    peon_table_obj->flags |= OBJECT_HIDDEN;

    if (obj_new(&barterer_table_obj, -1, -1) == -1) {
        return -1;
    }

    barterer_table_obj->flags |= OBJECT_HIDDEN;

    if (obj_new(&barterer_temp_obj, dialog_target->fid, -1) == -1) {
        return -1;
    }

    barterer_temp_obj->flags |= OBJECT_HIDDEN | OBJECT_NO_SAVE;
    barterer_temp_obj->sid = -1;
    return 0;
}

// 0x440CEC
static void talk_to_destroy_barter_win()
{
    if (dialogueWindow == -1) {
        return;
    }

    obj_erase_object(barterer_temp_obj, 0);
    obj_erase_object(barterer_table_obj, 0);
    obj_erase_object(peon_table_obj, 0);

    for (int index = 0; index < 2; index++) {
        win_delete_button(dialogue_bids[index]);
    }

    art_ptr_unlock(dialogue_redbut_Key1);
    art_ptr_unlock(dialogue_redbut_Key2);

    unsigned char* backgroundWindowBuffer = win_get_buf(dialogueBackWindow);
    backgroundWindowBuffer += (GAME_DIALOG_WINDOW_WIDTH) * (480 - dialogue_subwin_len);

    CacheEntry* backgroundFrmHandle;
    int fid = art_id(OBJ_TYPE_INTERFACE, 111, 0, 0, 0);
    unsigned char* backgroundFrmData = art_ptr_lock_data(fid, 0, 0, &backgroundFrmHandle);
    if (backgroundFrmData != NULL) {
        unsigned char* windowBuffer = win_get_buf(dialogueWindow);
        talk_to_scroll_subwin(dialogueWindow, 0, backgroundFrmData, windowBuffer, backgroundWindowBuffer, dialogue_subwin_len, 0);
        art_ptr_unlock(backgroundFrmHandle);
        win_delete(dialogueWindow);
        dialogueWindow = -1;
    }
}

// 0x440DE4
static void dialogue_barter_cleanup_tables()
{
    Inventory* inventory;
    int length;

    inventory = &(peon_table_obj->data.inventory);
    length = inventory->length;
    for (int index = 0; index < length; index++) {
        Object* item = inventory->items->item;
        int quantity = item_count(peon_table_obj, item);
        item_move_force(peon_table_obj, obj_dude, item, quantity);
    }

    inventory = &(barterer_table_obj->data.inventory);
    length = inventory->length;
    for (int index = 0; index < length; index++) {
        Object* item = inventory->items->item;
        int quantity = item_count(barterer_table_obj, item);
        item_move_force(barterer_table_obj, dialog_target, item, quantity);
    }

    if (barterer_temp_obj != NULL) {
        inventory = &(barterer_temp_obj->data.inventory);
        length = inventory->length;
        for (int index = 0; index < length; index++) {
            Object* item = inventory->items->item;
            int quantity = item_count(barterer_temp_obj, item);
            item_move_force(barterer_temp_obj, dialog_target, item, quantity);
        }
    }
}

// 0x440EC4
static void talk_to_pressed_barter(int btn, int keyCode)
{
    // Coop: in a talk between players, Barter is their trade.
    if (coopnet_ptalk_active()) {
        coopnet_ptalk_key('2');
        return;
    }
    // Coop: the client's puppet dialogue window has these same buttons but no
    // real dialog_target of its own (it is NULL there) -- pressing one crashed
    // the client (confirmed via testing). Barter / "tell me about" / review are
    // not client-driven yet, so they do nothing on the client.
    if (coopnet_get_role() == CoopRole::Client) {
        // The button press is a driver command for the host, which runs the
        // real trade screen (and streams it back) -- see the remote screen in
        // coopnet.cc.
        debug_printf("\nCoop-barter: Barter pressed on the client's conversation window\n");
        coopnet_on_client_dialogue_command(2);
        return;
    }

    if (PID_TYPE(dialog_target->pid) != OBJ_TYPE_CRITTER) {
        debug_printf("\nCoop-barter: not a critter, no barter\n");
        return;
    }

    Script* script;
    if (scr_ptr(dialog_target->sid, &script) == -1) {
        debug_printf("\nCoop-barter: no script, no barter\n");
        return;
    }

    Proto* proto;
    proto_ptr(dialog_target->pid, &proto);
    debug_printf("\nCoop-barter: barter asked of pid %d: trades %d, state %d, switch mode %d\n", dialog_target->pid,
        (proto->critter.data.flags & CRITTER_BARTER) != 0 ? 1 : 0, dialogue_state, dialogue_switch_mode);
    if ((proto->critter.data.flags & CRITTER_BARTER) != 0) {
        if (gdialog_speech_playing) {
            if (soundPlaying(lip_info.sound)) {
                gdialog_free_speech();
            }
        }

        dialogue_switch_mode = 2;
        dialogue_state = 4;

        // NOTE: Uninline.
        gdialog_hide();
    } else {
        MessageListItem messageListItem;
        // This person will not barter with you.
        messageListItem.num = 903;

        if (message_search(&proto_main_msg_file, &messageListItem)) {
            gdialog_display_msg(messageListItem.text);
        } else {
            debug_printf("\nError: gdialog: Can't find message!");
        }
    }
}

// 0x440FB4
static void talk_to_pressed_about(int btn, int keyCode)
{
    // Coop: in a talk between players, Tell me about is Say something.
    if (coopnet_ptalk_active()) {
        coopnet_ptalk_key('1');
        return;
    }
    // Coop: see talk_to_pressed_barter()'s comment.
    if (coopnet_get_role() == CoopRole::Client) {
        coopnet_on_client_dialogue_command(3);
        return;
    }

    MessageListItem mesg;
    int reaction;
    int reaction_level;

    if (PID_TYPE(dialog_target->pid) == OBJ_TYPE_CRITTER) {
        reaction = reaction_get(dialog_target);
        reaction_level = reaction_to_level(reaction);
        if (reaction_level != 0) {
            if (map_data.field_34 != 35) {
                if (gdialog_speech_playing == 1) {
                    if (soundPlay(lip_info.sound)) {
                        gdialog_free_speech();
                    }
                }

                dialogue_switch_mode = 5;
                gdialog_hide();
            } else {
                mesg.num = 904;
                if (message_search(&proto_main_msg_file, &mesg) != 1) {
                    debug_printf("\nError: gdialog: Can't find message!");
                }
                gdialog_display_msg(mesg.text);
            }
        } else {
            mesg.num = 904;
            if (message_search(&proto_main_msg_file, &mesg) != 1) {
                debug_printf("\nError: gdialog: Can't find message!");
            }
            // NOTE: Message is not used.
        }
    } else {
        mesg.num = 904;
        if (message_search(&proto_main_msg_file, &mesg) != 1) {
            debug_printf("\nError: gdialog: Can't find message!");
        }
        // NOTE: Message is not used.
    }
}

// NOTE: Uncollapsed 0x445CA0 with different signature.
static void talk_to_pressed_review(int btn, int keyCode)
{
    // Coop: the friend's own review, in its own game (the host's would hold the host's game).
    if (coopnet_get_role() == CoopRole::Client) {
        if (g_coopClientDialogueVisualActive) {
            gdialog_client_review();
        }
        return;
    }

    gdialog_review();
}

// Tests: press the conversation's Review button on the next main loop pass (not from inside a test step).
static bool gdReviewPressPending = false;

void gdialog_test_press_review()
{
    gdReviewPressPending = true;
}

void gdialog_main_tick()
{
    if (gdReviewPressPending) {
        gdReviewPressPending = false;
        talk_to_pressed_review(-1, -1);
    }
}

// 0x4410D8
static int talk_to_create_dialogue_win()
{
    int fid;
    unsigned char* normal;
    unsigned char* pressed;
    const int screenWidth = GAME_DIALOG_WINDOW_WIDTH;

    if (dial_win_created) {
        return -1;
    }

    dial_win_created = true;

    CacheEntry* backgroundFrmHandle;
    int backgroundFid = art_id(OBJ_TYPE_INTERFACE, 99, 0, 0, 0);
    Art* backgroundFrm = art_ptr_lock(backgroundFid, &backgroundFrmHandle);
    if (backgroundFrm == NULL) {
        return -1;
    }

    unsigned char* backgroundFrmData = art_frame_data(backgroundFrm, 0, 0);
    if (backgroundFrmData == NULL) {
        return -1;
    }

    dialogue_subwin_len = art_frame_length(backgroundFrm, 0, 0);

    int dialogSubwindowX = (screenGetWidth() - GAME_DIALOG_WINDOW_WIDTH) / 2;
    int dialogSubwindowY = (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2 + GAME_DIALOG_WINDOW_HEIGHT - dialogue_subwin_len;
    dialogueWindow = win_add(dialogSubwindowX,
        dialogSubwindowY,
        screenWidth,
        dialogue_subwin_len,
        256,
        WINDOW_DONT_MOVE_TOP);
    if (dialogueWindow == -1) {
        return -1;
    }

    unsigned char* v10 = win_get_buf(dialogueWindow);
    unsigned char* v14 = win_get_buf(dialogueBackWindow);
    buf_to_buf(v14 + screenWidth * (GAME_DIALOG_WINDOW_HEIGHT - dialogue_subwin_len),
        screenWidth,
        dialogue_subwin_len,
        screenWidth,
        v10,
        screenWidth);

    if (dialogue_just_started) {
        win_draw(dialogueBackWindow);
        talk_to_scroll_subwin(dialogueWindow, 1, backgroundFrmData, v10, 0, dialogue_subwin_len, -1);
        dialogue_just_started = 0;
    } else {
        talk_to_scroll_subwin(dialogueWindow, 1, backgroundFrmData, v10, 0, dialogue_subwin_len, 0);
    }

    art_ptr_unlock(backgroundFrmHandle);

    fid = art_id(OBJ_TYPE_INTERFACE, 96, 0, 0, 0);
    normal = art_ptr_lock_data(fid, 0, 0, &dialogue_redbut_Key1);
    if (normal == NULL) {
        return -1;
    }

    fid = art_id(OBJ_TYPE_INTERFACE, 95, 0, 0, 0);
    pressed = art_ptr_lock_data(fid, 0, 0, &dialogue_redbut_Key2);
    if (pressed == NULL) {
        return -1;
    }

    // BARTER/TRADE
    dialogue_bids[0] = win_register_button(dialogueWindow,
        593,
        41,
        14,
        14,
        -1,
        -1,
        -1,
        -1,
        normal,
        pressed,
        NULL,
        BUTTON_FLAG_TRANSPARENT);
    if (dialogue_bids[0] != -1) {
        win_register_button_func(dialogue_bids[0], NULL, NULL, NULL, talk_to_pressed_barter);
        win_register_button_sound_func(dialogue_bids[0], gsound_med_butt_press, gsound_med_butt_release);
    }

    // ASK ABOUT
    dialogue_bids[1] = win_register_button(dialogueWindow,
        593,
        116,
        14,
        14,
        -1,
        -1,
        -1,
        -1,
        normal,
        pressed,
        0,
        BUTTON_FLAG_TRANSPARENT);
    if (dialogue_bids[1] != -1) {
        win_register_button_func(dialogue_bids[1], NULL, NULL, NULL, talk_to_pressed_about);
        win_register_button_sound_func(dialogue_bids[1], gsound_med_butt_press, gsound_med_butt_release);
    }

    fid = art_id(OBJ_TYPE_INTERFACE, 97, 0, 0, 0);
    normal = art_ptr_lock_data(fid, 0, 0, &dialogue_rest_Key1);
    if (normal == NULL) {
        return -1;
    }

    fid = art_id(OBJ_TYPE_INTERFACE, 98, 0, 0, 0);
    pressed = art_ptr_lock_data(fid, 0, 0, &dialogue_rest_Key2);

    // REVIEW
    dialogue_bids[2] = win_register_button(dialogueWindow,
        13,
        154,
        51,
        29,
        -1,
        -1,
        -1,
        -1,
        normal,
        pressed,
        NULL,
        0);
    if (dialogue_bids[2] != -1) {
        win_register_button_func(dialogue_bids[2], NULL, NULL, NULL, talk_to_pressed_review);
        win_register_button_sound_func(dialogue_bids[2], gsound_red_butt_press, gsound_red_butt_release);
    }

    return 0;
}

// 0x441430
static void talk_to_destroy_dialogue_win()
{
    if (dialogueWindow == -1) {
        return;
    }

    for (int index = 0; index < 3; index++) {
        win_delete_button(dialogue_bids[index]);
    }

    art_ptr_unlock(dialogue_redbut_Key1);
    art_ptr_unlock(dialogue_redbut_Key2);
    art_ptr_unlock(dialogue_rest_Key1);
    art_ptr_unlock(dialogue_rest_Key2);

    int offset = (GAME_DIALOG_WINDOW_WIDTH) * (480 - dialogue_subwin_len);
    unsigned char* backgroundWindowBuffer = win_get_buf(dialogueBackWindow) + offset;

    CacheEntry* backgroundFrmHandle;
    int fid = art_id(OBJ_TYPE_INTERFACE, 99, 0, 0, 0);
    unsigned char* backgroundFrmData = art_ptr_lock_data(fid, 0, 0, &backgroundFrmHandle);
    if (backgroundFrmData != NULL) {
        unsigned char* windowBuffer = win_get_buf(dialogueWindow);
        talk_to_scroll_subwin(dialogueWindow, 0, backgroundFrmData, windowBuffer, backgroundWindowBuffer, dialogue_subwin_len, 0);
        art_ptr_unlock(backgroundFrmHandle);
        win_delete(dialogueWindow);
        dial_win_created = 0;
        dialogueWindow = -1;
    }
}

// 0x441524
static int talk_to_create_background_window()
{
    int backgroundWindowX = (screenGetWidth() - GAME_DIALOG_WINDOW_WIDTH) / 2;
    int backgroundWindowY = (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2;
    dialogueBackWindow = win_add(backgroundWindowX,
        backgroundWindowY,
        GAME_DIALOG_WINDOW_WIDTH,
        GAME_DIALOG_WINDOW_HEIGHT,
        256,
        WINDOW_DONT_MOVE_TOP);

    if (dialogueBackWindow != -1) {
        return 0;
    }

    return -1;
}

// 0x441564
static int talk_to_refresh_background_window()
{
    CacheEntry* backgroundFrmHandle;
    // alltlk.frm - dialog screen background
    int fid = art_id(OBJ_TYPE_INTERFACE, 103, 0, 0, 0);
    unsigned char* backgroundFrmData = art_ptr_lock_data(fid, 0, 0, &backgroundFrmHandle);
    if (backgroundFrmData == NULL) {
        return -1;
    }

    int windowWidth = GAME_DIALOG_WINDOW_WIDTH;
    unsigned char* windowBuffer = win_get_buf(dialogueBackWindow);
    buf_to_buf(backgroundFrmData, windowWidth, 480, windowWidth, windowBuffer, windowWidth);
    art_ptr_unlock(backgroundFrmHandle);

    if (!dialogue_just_started) {
        win_draw(dialogueBackWindow);
    }

    return 0;
}

// 0x4415F4
static int talk_to_create_head_window()
{
    dialogue_state = 1;

    int windowWidth = GAME_DIALOG_WINDOW_WIDTH;

    // NOTE: Uninline.
    talk_to_create_background_window();
    talk_to_refresh_background_window();

    unsigned char* buf = win_get_buf(dialogueBackWindow);

    for (int index = 0; index < 8; index++) {
        soundUpdate();

        Rect* rect = &(backgrndRects[index]);
        int width = rect->lrx - rect->ulx;
        int height = rect->lry - rect->uly;
        backgrndBufs[index] = (unsigned char*)mem_malloc(width * height);
        if (backgrndBufs[index] == NULL) {
            return -1;
        }

        unsigned char* src = buf;
        src += windowWidth * rect->uly + rect->ulx;

        buf_to_buf(src, width, height, windowWidth, backgrndBufs[index], width);
    }

    talk_to_create_dialogue_win();

    headWindowBuffer = win_get_buf(dialogueBackWindow) + windowWidth * 14 + 126;

    if (headWindowBuffer == NULL) {
        talk_to_destroy_head_window();
        return -1;
    }

    return 0;
}

// 0x44172C
static void talk_to_destroy_head_window()
{
    if (dialogueWindow != -1) {
        headWindowBuffer = NULL;
    }

    if (dialogue_state == 1) {
        talk_to_destroy_dialogue_win();
    } else if (dialogue_state == 4) {
        talk_to_destroy_barter_win();
    }

    if (dialogueBackWindow != -1) {
        win_delete(dialogueBackWindow);
        dialogueBackWindow = -1;
    }

    for (int index = 0; index < 8; index++) {
        mem_free(backgrndBufs[index]);
    }
}

// 0x441798
static void talk_to_set_up_fidget(int headFrmId, int reaction)
{
    // 0x505228
    static int phone_anim = 0;

    fidgetFrameCounter = 0;

    if (headFrmId == -1) {
        fidgetFID = -1;
        fidgetFp = NULL;
        fidgetKey = INVALID_CACHE_ENTRY;
        fidgetAnim = -1;
        fidgetTocksPerFrame = 0;
        fidgetLastTime = 0;
        talk_to_display_frame(NULL, 0);
        lipsFID = 0;
        lipsKey = NULL;
        lipsFp = 0;
        return;
    }

    int anim = HEAD_ANIMATION_NEUTRAL_PHONEMES;
    switch (reaction) {
    case FIDGET_GOOD:
        anim = HEAD_ANIMATION_GOOD_PHONEMES;
        break;
    case FIDGET_BAD:
        anim = HEAD_ANIMATION_BAD_PHONEMES;
        break;
    }

    if (lipsFID != 0) {
        if (anim != phone_anim) {
            if (art_ptr_unlock(lipsKey) == -1) {
                debug_printf("failure unlocking lips frame!\n");
            }
            lipsKey = NULL;
            lipsFp = NULL;
            lipsFID = 0;
        }
    }

    if (lipsFID == 0) {
        phone_anim = anim;
        lipsFID = art_id(OBJ_TYPE_HEAD, headFrmId, anim, 0, 0);
        lipsFp = art_ptr_lock(lipsFID, &lipsKey);
        if (lipsFp == NULL) {
            debug_printf("failure!\n");

            char stats[200];
            cache_stats(&art_cache, stats, sizeof(stats));
            debug_printf("%s", stats);
        }
    }

    int fid = art_id(OBJ_TYPE_HEAD, headFrmId, reaction, 0, 0);
    int fidgetCount = art_head_fidgets(fid);
    if (fidgetCount == -1) {
        debug_printf("\tError - No available fidgets for given frame id\n");
        return;
    }

    int chance = roll_random(1, 100) + dialogue_seconds_since_last_input / 2;

    int fidget = fidgetCount;
    switch (fidgetCount) {
    case 1:
        fidget = 1;
        break;
    case 2:
        if (chance < 68) {
            fidget = 1;
        } else {
            fidget = 2;
        }
        break;
    case 3:
        dialogue_seconds_since_last_input = 0;
        if (chance < 52) {
            fidget = 1;
        } else if (chance < 77) {
            fidget = 2;
        } else {
            fidget = 3;
        }
        break;
    }

    debug_printf("Choosing fidget %d out of %d\n", fidget, fidgetCount);

    if (fidgetFp != NULL) {
        if (art_ptr_unlock(fidgetKey) == -1) {
            debug_printf("failure!\n");
        }
    }

    fidgetFID = art_id(OBJ_TYPE_HEAD, headFrmId, reaction, fidget, 0);
    fidgetFrameCounter = 0;
    fidgetFp = art_ptr_lock(fidgetFID, &fidgetKey);
    if (fidgetFp == NULL) {
        debug_printf("failure!\n");

        char stats[200];
        cache_stats(&art_cache, stats, sizeof(stats));
        debug_printf("%s", stats);
    }

    fidgetLastTime = 0;
    fidgetAnim = reaction;
    fidgetTocksPerFrame = 1000 / art_frame_fps(fidgetFp);
}

// 0x441A30
static void talk_to_wait_for_fidget()
{
    if (fidgetFp == NULL) {
        return;
    }

    if (dialogueWindow == -1) {
        return;
    }

    if (coopnet_get_role() == CoopRole::Client) {
        return;
    }

    debug_printf("Waiting for fidget to complete...\n");

    while (art_frame_max_frame(fidgetFp) > fidgetFrameCounter) {
        sharedFpsLimiter.mark();

        if (elapsed_time(fidgetLastTime) >= fidgetTocksPerFrame) {
            talk_to_display_frame(fidgetFp, fidgetFrameCounter);
            fidgetLastTime = get_time();
            fidgetFrameCounter++;
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    fidgetFrameCounter = 0;
}

// 0x441AAC
static void talk_to_play_transition(int anim)
{
    if (fidgetFp == NULL) {
        return;
    }

    if (dialogueWindow == -1) {
        return;
    }

    // Coop: the host's transition frames arrive over the network.
    if (coopnet_get_role() == CoopRole::Client) {
        return;
    }

    mouse_hide();

    debug_printf("Starting transition...\n");

    talk_to_wait_for_fidget();

    if (fidgetFp != NULL) {
        if (art_ptr_unlock(fidgetKey) == -1) {
            debug_printf("\tError unlocking fidget in transition func...");
        }
        fidgetFp = NULL;
    }

    CacheEntry* headFrmHandle;
    int headFid = art_id(OBJ_TYPE_HEAD, dialogue_head, anim, 0, 0);
    Art* headFrm = art_ptr_lock(headFid, &headFrmHandle);
    if (headFrm == NULL) {
        debug_printf("\tError locking transition...\n");
    }

    unsigned int delay = 1000 / art_frame_fps(headFrm);

    headTransitionFid = headFid;

    int frame = 0;
    unsigned int time = 0;
    while (frame < art_frame_max_frame(headFrm)) {
        sharedFpsLimiter.mark();

        if (elapsed_time(time) >= delay) {
            talk_to_display_frame(headFrm, frame);
            time = get_time();
            frame++;
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    if (art_ptr_unlock(headFrmHandle) == -1) {
        debug_printf("\tError unlocking transition...\n");
    }

    debug_printf("Finished transition...\n");
    mouse_show();
}

// 0x441BBC
static void talk_to_translucent_trans_buf_to_buf(unsigned char* src, int srcWidth, int srcHeight, int srcPitch, unsigned char* dest, int destX, int destY, int destPitch, unsigned char* a9, unsigned char* a10)
{
    int srcStep = srcPitch - srcWidth;
    int destStep = destPitch - srcWidth;

    dest += destPitch * destY + destX;

    for (int y = 0; y < srcHeight; y++) {
        for (int x = 0; x < srcWidth; x++) {
            unsigned char v1 = *src++;
            if (v1 != 0) {
                v1 = (256 - v1) >> 4;
            }

            unsigned char v15 = *dest;
            *dest++ = a9[256 * v1 + v15];
        }
        src += srcStep;
        dest += destStep;
    }
}

// 0x441C50
static void talk_to_display_frame(Art* headFrm, int frame)
{
    // 0x50522C
    static int totalHotx = 0;

    if (dialogueWindow == -1) {
        return;
    }

    // Coop: the client draws exactly the frames the host draws (see
    // coopnet_client_apply_head_frame()) instead of animating its own copy.
    if (headFrm != NULL && coopnet_get_role() == CoopRole::Host) {
        int shownFid = headFrm == fidgetFp ? fidgetFID : (headFrm == lipsFp ? lipsFID : headTransitionFid);
        coopnet_notify_head_frame(shownFid, frame);
    }

    if (headFrm != NULL) {
        if (frame == 0) {
            totalHotx = 0;
        }

        int backgroundFid = art_id(OBJ_TYPE_BACKGROUND, backgroundIndex, 0, 0, 0);

        CacheEntry* backgroundHandle;
        Art* backgroundFrm = art_ptr_lock(backgroundFid, &backgroundHandle);
        if (backgroundFrm == NULL) {
            debug_printf("\tError locking background in display...\n");
        }

        unsigned char* backgroundFrmData = art_frame_data(backgroundFrm, 0, 0);
        if (backgroundFrmData != NULL) {
            buf_to_buf(backgroundFrmData, 388, 200, 388, headWindowBuffer, GAME_DIALOG_WINDOW_WIDTH);
        } else {
            debug_printf("\tError getting background data in display...\n");
        }

        art_ptr_unlock(backgroundHandle);

        int width = art_frame_width(headFrm, frame, 0);
        int height = art_frame_length(headFrm, frame, 0);
        unsigned char* data = art_frame_data(headFrm, frame, 0);

        int a3;
        int v8;
        art_frame_offset(headFrm, 0, &a3, &v8);

        int a4;
        int a5;
        art_frame_hot(headFrm, frame, 0, &a4, &a5);

        totalHotx += a4;
        a3 += totalHotx;

        if (data != NULL) {
            int destWidth = GAME_DIALOG_WINDOW_WIDTH;
            int destOffset = destWidth * (200 - height) + a3 + (388 - width) / 2;
            if (destOffset + width * v8 > 0) {
                destOffset += width * v8;
            }

            trans_buf_to_buf(
                data,
                width,
                height,
                width,
                headWindowBuffer + destOffset,
                destWidth);
            // Coop (graphics, UPSCALED): the same head at 2x for the screen (gfx_hd.cc).
            int shownHeadFid = headFrm == fidgetFp ? fidgetFID : (headFrm == lipsFp ? lipsFID : headTransitionFid);
            gfx_hd_head(dialogueBackWindow, 126, 14, headWindowBuffer, 388, 200, destWidth, backgroundFid, shownHeadFid, frame,
                destOffset % destWidth, destOffset / destWidth);
        } else {
            debug_printf("\tError getting head data in display...\n");
        }
    } else {
        gfx_hd_head_clear();
        if (talk_need_to_center == 1) {
            talk_need_to_center = 0;
            tile_refresh_display();
        }

        unsigned char* src = win_get_buf(display_win);
        buf_to_buf(
            src + ((win_height(display_win) - 232) / 2) * win_width(display_win) + (win_width(display_win) - 388) / 2,
            388,
            200,
            win_width(display_win),
            headWindowBuffer,
            GAME_DIALOG_WINDOW_WIDTH);
    }

    Rect v27;
    v27.ulx = 126;
    v27.uly = 14;
    v27.lrx = 514;
    v27.lry = 214;

    unsigned char* dest = win_get_buf(dialogueBackWindow);

    unsigned char* data1 = art_frame_data(upper_hi_fp, 0, 0);
    talk_to_translucent_trans_buf_to_buf(data1, upper_hi_wid, upper_hi_len, upper_hi_wid, dest, 426, 15, GAME_DIALOG_WINDOW_WIDTH, light_BlendTable, light_GrayTable);

    unsigned char* data2 = art_frame_data(lower_hi_fp, 0, 0);
    talk_to_translucent_trans_buf_to_buf(data2, lower_hi_wid, lower_hi_len, lower_hi_wid, dest, 129, 214 - lower_hi_len - 2, GAME_DIALOG_WINDOW_WIDTH, dark_BlendTable, dark_GrayTable);

    for (int index = 0; index < 8; ++index) {
        Rect* rect = &(backgrndRects[index]);
        int width = rect->lrx - rect->ulx;

        trans_buf_to_buf(backgrndBufs[index],
            width,
            rect->lry - rect->uly,
            width,
            dest + GAME_DIALOG_WINDOW_WIDTH * rect->uly + rect->ulx,
            GAME_DIALOG_WINDOW_WIDTH);
    }

    win_draw_rect(dialogueBackWindow, &v27);
}

// 0x441FD4
static void talk_to_blend_table_init()
{
    for (int color = 0; color < 256; color++) {
        int r = (Color2RGB(color) & 0x7C00) >> 10;
        int g = (Color2RGB(color) & 0x3E0) >> 5;
        int b = Color2RGB(color) & 0x1F;
        light_GrayTable[color] = ((r + 2 * g + 2 * b) / 10) >> 2;
        dark_GrayTable[color] = ((r + g + b) / 10) >> 2;
    }

    light_GrayTable[0] = 0;
    dark_GrayTable[0] = 0;

    light_BlendTable = getColorBlendTable(colorTable[17969]);
    dark_BlendTable = getColorBlendTable(colorTable[22187]);

    // hilight1.frm - dialogue upper hilight
    int upperHighlightFid = art_id(OBJ_TYPE_INTERFACE, 115, 0, 0, 0);
    upper_hi_fp = art_ptr_lock(upperHighlightFid, &upper_hi_key);
    upper_hi_wid = art_frame_width(upper_hi_fp, 0, 0);
    upper_hi_len = art_frame_length(upper_hi_fp, 0, 0);

    // hilight2.frm - dialogue lower hilight
    int lowerHighlightFid = art_id(OBJ_TYPE_INTERFACE, 116, 0, 0, 0);
    lower_hi_fp = art_ptr_lock(lowerHighlightFid, &lower_hi_key);
    lower_hi_wid = art_frame_width(lower_hi_fp, 0, 0);
    lower_hi_len = art_frame_length(lower_hi_fp, 0, 0);
}

// 0x442128
static void talk_to_blend_table_exit()
{
    freeColorBlendTable(colorTable[17969]);
    freeColorBlendTable(colorTable[22187]);

    art_ptr_unlock(upper_hi_key);
    art_ptr_unlock(lower_hi_key);
}

// 0x442154
static int about_init()
{
    int fid;
    CacheEntry* background_key;
    Art* background_frm;
    unsigned char* background_data;
    int background_width;
    int background_height;
    MessageList msg_file;
    MessageListItem mesg;
    int width;
    Art* button_up_frm;
    unsigned char* button_up_data;
    Art* button_down_frm;
    unsigned char* button_down_data;
    int button_width;
    int button_height;
    int btn;

    if (about_win == -1) {
        about_old_font = text_curr();

        fid = art_id(OBJ_TYPE_INTERFACE, 238, 0, 0, 0);
        background_frm = art_ptr_lock(fid, &background_key);
        if (background_frm != NULL) {
            background_data = art_frame_data(background_frm, 0, 0);
            if (background_data != NULL) {
                background_width = art_frame_width(background_frm, 0, 0);
                background_height = art_frame_length(background_frm, 0, 0);
                about_win_width = background_width;
                about_win = win_add((screenGetWidth() - background_width) / 2,
                    (screenGetHeight() - GAME_DIALOG_WINDOW_HEIGHT) / 2 + 356,
                    background_width,
                    background_height,
                    colorTable[0],
                    WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
                if (about_win != -1) {
                    about_win_buf = win_get_buf(about_win);
                    if (about_win_buf != NULL) {
                        buf_to_buf(background_data,
                            background_width,
                            background_height,
                            background_width,
                            about_win_buf,
                            background_width);

                        text_font(103);

                        if (message_init(&msg_file) == 1 && message_load(&msg_file, "game\\misc.msg") == 1) {
                            mesg.num = 6000;
                            if (message_search(&msg_file, &mesg) == 1) {
                                width = text_width(mesg.text);
                                text_to_buf(about_win_buf + background_width * 7 + (background_width - width) / 2,
                                    mesg.text,
                                    background_width - (background_width - width) / 2,
                                    background_width,
                                    colorTable[18979]);
                                message_exit(&msg_file);

                                text_font(103);

                                if (message_init(&msg_file) == 1 && message_load(&msg_file, "game\\dbox.msg") == 1) {
                                    mesg.num = 100;
                                    if (message_search(&msg_file, &mesg) == 1) {
                                        text_to_buf(about_win_buf + background_width * 57 + 56,
                                            mesg.text,
                                            background_width - 56,
                                            background_width,
                                            colorTable[18979]);

                                        mesg.num = 103;
                                        if (message_search(&msg_file, &mesg) == 1) {
                                            text_to_buf(about_win_buf + background_width * 57 + 181,
                                                mesg.text,
                                                background_width - 181,
                                                background_width,
                                                colorTable[18979]);
                                            message_exit(&msg_file);

                                            fid = art_id(OBJ_TYPE_INTERFACE, 8, 0, 0, 0);
                                            button_up_frm = art_ptr_lock(fid, &about_button_up_key);
                                            if (button_up_frm != NULL) {
                                                button_up_data = art_frame_data(button_up_frm, 0, 0);
                                                if (button_up_data != NULL) {
                                                    fid = art_id(OBJ_TYPE_INTERFACE, 9, 0, 0, 0);
                                                    button_down_frm = art_ptr_lock(fid, &about_button_down_key);
                                                    if (button_down_frm != NULL) {
                                                        button_down_data = art_frame_data(button_down_frm, 0, 0);
                                                        if (button_down_data != NULL) {
                                                            button_width = art_frame_width(button_down_frm, 0, 0);
                                                            button_height = art_frame_length(button_down_frm, 0, 0);

                                                            btn = win_register_button(about_win,
                                                                34,
                                                                58,
                                                                button_width,
                                                                button_height,
                                                                -1,
                                                                -1,
                                                                -1,
                                                                KEY_RETURN,
                                                                button_up_data,
                                                                button_down_data,
                                                                NULL,
                                                                BUTTON_FLAG_TRANSPARENT);
                                                            if (btn != -1) {
                                                                win_register_button_sound_func(btn, gsound_red_butt_press, gsound_red_butt_release);

                                                                btn = win_register_button(about_win,
                                                                    160,
                                                                    58,
                                                                    button_width,
                                                                    button_height,
                                                                    -1,
                                                                    -1,
                                                                    -1,
                                                                    KEY_ESCAPE,
                                                                    button_up_data,
                                                                    button_down_data,
                                                                    NULL,
                                                                    BUTTON_FLAG_TRANSPARENT);
                                                                if (btn != -1) {
                                                                    win_register_button_sound_func(btn, gsound_red_butt_press, gsound_red_butt_release);

                                                                    about_input_string = (char*)mem_malloc(128);
                                                                    if (about_input_string != NULL) {
                                                                        strcpy(about_restore_string, dialogBlock.replyText);
                                                                        about_reset_string();
                                                                        about_last_time = get_time();
                                                                        about_update_display(0);

                                                                        art_ptr_unlock(background_key);

                                                                        win_draw(about_win);
                                                                        return 0;
                                                                    }
                                                                }
                                                            }
                                                        }
                                                        art_ptr_unlock(about_button_down_key);
                                                    }
                                                }
                                                art_ptr_unlock(about_button_up_key);
                                            }
                                        }
                                    }
                                }
                            }
                            message_exit(&msg_file);
                        }
                    }
                    win_delete(about_win);
                    about_win = -1;
                }
            }

            art_ptr_unlock(background_key);
        }
    }

    text_font(about_old_font);
    GNWSystemError("Unable to create dialog box.");
    return -1;
}

// 0x442578
static void about_exit()
{
    if (about_win != -1) {
        if (about_input_string != NULL) {
            mem_free(about_input_string);
            about_input_string = NULL;
        }

        if (about_button_up_key != NULL) {
            art_ptr_unlock(about_button_up_key);
            about_button_up_key = NULL;
        }

        if (about_button_down_key != NULL) {
            art_ptr_unlock(about_button_down_key);
            about_button_down_key = NULL;
        }

        win_delete(about_win);
        about_win = -1;

        text_font(about_old_font);
    }
}

// 0x4425F8
static void about_loop()
{
    GdialogForeground foreground;
    if (about_init() != 0) {
        return;
    }

    beginTextInput();

    while (1) {
        sharedFpsLimiter.mark();

        if (about_process_input(get_input()) == -1) {
            break;
        }

        // Coop: the letters come from what Windows says was typed (so a Russian layout gives Russian letters).
        int typed;
        while ((typed = text_input_take()) != -1) {
            about_process_input(-1000 - typed);
        }

        renderPresent();
        sharedFpsLimiter.throttle();
    }

    endTextInput();

    about_exit();
    strcpy(dialogBlock.replyText, about_restore_string);
    dialogue_switch_mode = 0;
    talk_to_create_dialogue_win();
    gdialog_unhide();
    gDialogProcessReply();
}

// Coop, friend: "tell me about" in a background conversation: the box is here, each word goes to the host (the
// NPC's script is there), the answer comes back as a reply.

void gdialog_client_about()
{
    if (!g_coopClientDialogueVisualActive) {
        coopnet_client_about_send(NULL, true);
        return;
    }
    gdialog_hide();
    if (about_init() != 0) {
        gdialog_unhide();
        coopnet_client_about_send(NULL, true);
        return;
    }
    gdClientAboutActive = true;
    beginTextInput();
    while (1) {
        sharedFpsLimiter.mark();
        coopnet_poll();
        if (!g_coopClientDialogueVisualActive) {
            break;
        }
        if (about_process_input(get_input()) == -1) {
            break;
        }
        int typed;
        while ((typed = text_input_take()) != -1) {
            about_process_input(-1000 - typed);
        }
        renderPresent();
        sharedFpsLimiter.throttle();
    }
    endTextInput();
    gdClientAboutActive = false;
    about_exit();
    if (g_coopClientDialogueVisualActive) {
        gdialog_unhide();
    }
    coopnet_client_about_send(NULL, true);
}

// Coop, host: the friend's "tell me about" box is in the friend's game: its words are looked up here.
static void about_loop_remote(Object* asker)
{
    if (about_init() != 0) {
        return;
    }
    char word[128];
    int got;
    while ((got = coopnet_host_about_take(asker, word, sizeof(word))) != -1) {
        if (got == 1) {
            debug_printf("\nCoop-about: the friend asks about '%s'\n", word);
            snprintf(about_input_string, 127, "%s", word);
            about_input_index = static_cast<int>(strlen(about_input_string));
            about_process_string();
            coopnet_dialogue_sync_tick();
        }
        gdialog_background_yield();
    }
    about_exit();
    strcpy(dialogBlock.replyText, about_restore_string);
    dialogue_switch_mode = 0;
    talk_to_create_dialogue_win();
    gdialog_unhide();
    gDialogProcessReply();
}

// 0x44267C
static int about_process_input(int input)
{
    if (about_win == -1) {
        return -1;
    }

    switch (input) {
    case KEY_BACKSPACE:
        if (about_input_index > 0) {
            about_input_index--;
            about_input_string[about_input_index] = about_input_cursor;
            about_input_string[about_input_index + 1] = '\0';
            about_update_display(1);
        }
        break;
    case KEY_RETURN:
        if (gdClientAboutActive) {
            // Coop: the friend's box: the word goes to the host, which looks it up.
            about_input_string[about_input_index] = '\0';
            coopnet_client_about_send(about_input_string, false);
            about_reset_string();
            about_update_display(1);
        } else {
            about_process_string();
        }
        break;
    case KEY_ESCAPE:
        if (gdialog_speech_playing == 1) {
            if (soundPlaying(lip_info.sound)) {
                gdialog_free_speech();
            }
        }
        return -1;
    default:
        // Coop: letters arrive as typed text (-1000 - character, from about_loop); the keys' own letters are
        // ignored -- they follow the English key positions whatever the layout.
        if (input <= -1000) {
            input = -1000 - input;
        } else if (input >= 0 && input < 256) {
            input = -1;
        }
        if (input >= 0 && about_input_index < 126) {
            text_font(101);
            about_input_string[about_input_index] = '_';

            if (text_width(about_input_string) + text_char_width(input) < 244) {
                about_input_string[about_input_index] = input;
                about_input_string[about_input_index + 1] = about_input_cursor;
                about_input_string[about_input_index + 2] = '\0';
                about_input_index++;
                about_update_display(1);
            }

            about_input_string[about_input_index] = about_input_cursor;
        }
        break;
    }

    if (elapsed_time(about_last_time) > 333) {
        if (about_input_cursor == '_') {
            about_input_cursor = ' ';
        } else {
            about_input_cursor = '_';
        }
        about_input_string[about_input_index] = about_input_cursor;
        about_update_display(1);
        about_last_time = get_time();
    }

    return 0;
}

// 0x442800
static void about_update_display(unsigned char should_redraw)
{
    int old_font;
    int width;
    int skip = 0;

    old_font = text_curr();
    about_clear_display(0);
    text_font(101);

    width = text_width(about_input_string) - 244;
    while (width > 0) {
        width -= text_char_width(about_input_string[skip++]);
    }

    text_to_buf(about_win_buf + about_win_width * 32 + 22,
        about_input_string + skip,
        244,
        about_win_width,
        colorTable[992]);

    if (should_redraw) {
        win_draw_rect(about_win, &about_input_rect);
    }

    text_font(old_font);
}

// 0x4428C8
static void about_clear_display(unsigned char should_redraw)
{
    win_fill(about_win, 22, 32, 244, 14, colorTable[0]);

    if (should_redraw) {
        win_draw_rect(about_win, &about_input_rect);
    }
}

// 0x442910
static void about_reset_string()
{
    about_input_index = 0;
    about_input_string[0] = about_input_cursor;
    about_input_string[1] = '\0';
}

// 0x44292C
static void about_process_string()
{
    static const char* delimeters = " \t.,";
    int found = 0;
    char* tok;
    Script* scr;
    int count;
    int message_id;
    char* str;
    int random_msg_num;

    about_input_string[about_input_index] = '\0';

    if (about_input_string[0] != '\0') {
        tok = strtok(about_input_string, delimeters);
        while (tok != NULL) {
            if (about_lookup_word(tok) || about_lookup_name(tok)) {
                found = 1;
                break;
            }
            tok = strtok(NULL, delimeters);
        }

        if (!found) {
            if (scr_ptr(dialog_target->sid, &scr) != -1) {
                count = 0;
                for (message_id = 980; message_id < 1000; message_id++) {
                    str = scr_get_msg_str(scr->scr_script_idx + 1, message_id);
                    if (str != NULL && compat_stricmp(str, "error") != 0) {
                        count++;
                    }
                }

                if (count != 0) {
                    random_msg_num = roll_random(1, count);
                    for (message_id = 980; message_id < 1000; message_id++) {
                        str = scr_get_msg_str(scr->scr_script_idx + 1, message_id);
                        if (str != NULL && compat_stricmp(str, "error") != 0) {
                            random_msg_num--;
                            if (random_msg_num == 0) {
                                strncpy(dialogBlock.replyText, scr_get_msg_str_speech(scr->scr_script_idx + 1, message_id, 1), sizeof(dialogBlock.replyText) - 1);
                                *(dialogBlock.replyText + sizeof(dialogBlock.replyText) - 1) = '\0';
                                gdialog_unhide_reply();
                                gDialogProcessReply();
                            }
                        }
                    }
                } else {
                    for (message_id = 980; message_id < 1000; message_id++) {
                        str = scr_get_msg_str(1, message_id);
                        if (str != NULL && compat_stricmp(str, "error") != 0) {
                            count++;
                        }
                    }

                    if (count != 0) {
                        random_msg_num = roll_random(1, count);
                        for (message_id = 980; message_id < 1000; message_id++) {
                            str = scr_get_msg_str(1, message_id);
                            if (str != NULL && compat_stricmp(str, "error") != 0) {
                                random_msg_num--;
                                if (random_msg_num == 0) {
                                    strncpy(dialogBlock.replyText, scr_get_msg_str_speech(1, message_id, 1), sizeof(dialogBlock.replyText) - 1);
                                    *(dialogBlock.replyText + sizeof(dialogBlock.replyText) - 1) = '\0';
                                    gdialog_unhide_reply();
                                    gDialogProcessReply();
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    about_reset_string();
    about_update_display(1);
}

// Coop: Tell Me About matches without minding upper or lower case, Russian letters too (Windows-1251), and
// ё the same as е; spaces around the word don't count.
static int about_fold(unsigned char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return ch + 32;
    }
    if (ch >= 0xC0 && ch <= 0xDF) {
        ch = static_cast<unsigned char>(ch + 32);
    }
    if (ch == 0xA8 || ch == 0xB8) {
        return 0xE5;
    }
    return ch;
}

static bool about_same_word(const char* a, const char* b)
{
    while (*a == ' ') {
        a++;
    }
    while (*b == ' ') {
        b++;
    }
    size_t lengthA = strlen(a);
    size_t lengthB = strlen(b);
    while (lengthA > 0 && a[lengthA - 1] == ' ') {
        lengthA--;
    }
    while (lengthB > 0 && b[lengthB - 1] == ' ') {
        lengthB--;
    }
    if (lengthA != lengthB) {
        return false;
    }
    for (size_t index = 0; index < lengthA; index++) {
        if (about_fold(static_cast<unsigned char>(a[index])) != about_fold(static_cast<unsigned char>(b[index]))) {
            return false;
        }
    }
    return true;
}

// 0x442B54
static int about_lookup_word(const char* search)
{
    Script* scr;
    int found = -1;
    int message_list_id;
    int message_id;
    char* str;

    if (scr_ptr(dialog_target->sid, &scr) != -1) {
        message_list_id = scr->scr_script_idx + 1;
        for (message_id = 1000; message_id < 1100; message_id++) {
            str = scr_get_msg_str(message_list_id, message_id);
            if (str != NULL && about_same_word(str, search)) {
                found = message_id + 100;
                break;
            }
        }
    }

    if (found == -1) {
        message_list_id = 1;
        for (message_id = 600 * map_data.field_34 + 1000; message_id < 600 * map_data.field_34 + 1100; message_id++) {
            str = scr_get_msg_str(message_list_id, message_id);
            if (str != NULL && about_same_word(str, search)) {
                found = message_id + 100;
                break;
            }
        }
    }

    if (found == -1) {
        return 0;
    }

    strncpy(dialogBlock.replyText, scr_get_msg_str_speech(message_list_id, found, 1), sizeof(dialogBlock.replyText) - 1);
    *(dialogBlock.replyText + sizeof(dialogBlock.replyText) - 1) = '\0';

    // Coop: what you were told is kept in the Pip-Boy's CLUES, under who told you ("Keyword: answer").
    if (PID_TYPE(dialog_target->pid) == OBJ_TYPE_CRITTER) {
        const char* speaker = critter_name(dialog_target);
        const char* keyword = scr_get_msg_str(message_list_id, found - 100);
        if (speaker != NULL && keyword != NULL) {
            char note[1200];
            snprintf(note, sizeof(note), "%s: %s", keyword, dialogBlock.replyText);
            clues_add(speaker, note);
        }
    }

    gdialog_unhide_reply();
    gDialogProcessReply();
    return 1;
}

// 0x442C58
static int about_lookup_name(const char* search)
{
    const char* name;
    Script* scr;
    int message_id;
    char* str;
    int count;
    int random_msg_num;

    if (PID_TYPE(dialog_target->pid) != OBJ_TYPE_CRITTER) {
        return 0;
    }

    name = critter_name(dialog_target);
    if (name == NULL) {
        return 0;
    }

    // NOTE: Implementation looks broken - why it checks against it's own name?
    // This defeats the purpose of looking up known names.
    if (!about_same_word(search, name)) {
        return 0;
    }

    if (scr_ptr(dialog_target->sid, &scr) == -1) {
        return 0;
    }

    count = 0;
    for (message_id = 970; message_id < 980; message_id++) {
        str = scr_get_msg_str(scr->scr_script_idx + 1, message_id);
        if (str != NULL && compat_stricmp(str, "error") != 0) {
            count++;
        }
    }

    if (count != 0) {
        random_msg_num = roll_random(1, count);
        for (message_id = 970; message_id < 980; message_id++) {
            str = scr_get_msg_str(scr->scr_script_idx + 1, message_id);
            if (str != NULL && compat_stricmp(str, "error") != 0) {
                random_msg_num--;
                if (random_msg_num == 0) {
                    strncpy(dialogBlock.replyText, scr_get_msg_str_speech(scr->scr_script_idx + 1, message_id, 1), sizeof(dialogBlock.replyText) - 1);
                    *(dialogBlock.replyText + sizeof(dialogBlock.replyText) - 1) = '\0';
                    gdialog_unhide_reply();
                    gDialogProcessReply();
                    return 1;
                }
            }
        }
    } else {
        for (message_id = 970; message_id < 980; message_id++) {
            str = scr_get_msg_str(1, message_id);
            if (str != NULL && compat_stricmp(str, "error") != 0) {
                count++;
            }
        }

        if (count != 0) {
            random_msg_num = roll_random(1, count);
            for (message_id = 970; message_id < 980; message_id++) {
                str = scr_get_msg_str(1, message_id);
                if (str != NULL && compat_stricmp(str, "error") != 0) {
                    random_msg_num--;
                    if (random_msg_num == 0) {
                        strncpy(dialogBlock.replyText, scr_get_msg_str_speech(1, message_id, 1), sizeof(dialogBlock.replyText) - 1);
                        *(dialogBlock.replyText + sizeof(dialogBlock.replyText) - 1) = '\0';
                        gdialog_unhide_reply();
                        gDialogProcessReply();
                        return 1;
                    }
                }
            }
        }
    }

    return 0;
}

} // namespace fallout
