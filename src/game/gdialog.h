#ifndef FALLOUT_GAME_GDIALOG_H_
#define FALLOUT_GAME_GDIALOG_H_

#include "game/art.h"
#include "game/object_types.h"
#include "int/intrpret.h"

namespace fallout {

extern unsigned char* light_BlendTable;
extern unsigned char* dark_BlendTable;
extern Object* dialog_target;
// Coop: a friend's conversation in the background (the host plays on meanwhile).
bool gdialog_background_start(Object* target);
void gdialog_background_tick();
bool gdialog_background_active();
bool gdialog_in_background();
void gdialog_client_barter(Object* merchant, Object* me, int mod);
void gdialog_client_about();
void gdialog_client_note_pick(int index);
// Tests: the Review button, pressed on the next main loop pass.
void gdialog_test_press_review();
void gdialog_main_tick();
extern bool dialog_target_is_party;
extern int dialogue_head;
extern int dialogue_scr_id;

extern unsigned char light_GrayTable[256];
extern unsigned char dark_GrayTable[256];

int gdialog_init();
int gdialog_reset();
int gdialog_exit();
bool dialog_active();
void gdialog_enter(Object* target, int a2);
void dialogue_system_enter();
void gdialog_setup_speech(const char* audioFileName);
void gdialog_free_speech();
int gDialogEnableBK();
int gDialogDisableBK();
int scr_dialogue_init(int headFid, int reaction);
int scr_dialogue_exit();
void gdialog_set_background(int a1);
int gdialog_get_background();
void gdialog_display_msg(char* msg);
int gDialogStart();
int gDialogSayMessage();
int gDialogOption(int messageListId, int messageId, const char* proc, int reaction);
int gDialogOptionStr(int messageListId, const char* text, const char* proc, int reaction);
int gDialogOptionProc(int messageListId, int messageId, int proc, int reaction);
int gDialogOptionProcStr(int messageListId, const char* text, int proc, int reaction);
int gDialogReply(Program* program, int messageListId, int messageId);
int gDialogReplyStr(Program* program, int messageListId, const char* text);
int gDialogGo();

// Coop: the 1997 demo's scripts talk with the interpreter's older dialogue commands (sayStart, sayReply,
// sayOption, sayEnd...: a whole tree of named replies built first, then run). They are shown on the
// game's own conversation screen (gdialog.cc).
void gdialog_demo_say_start();
void gdialog_demo_say_reply(Program* program, const char* name, const char* text);
void gdialog_demo_say_option(const char* text, const char* target, int proc);
void gdialog_demo_say_goto(const char* name);
void gdialog_demo_say_message(Program* program, const char* text);
void gdialog_demo_say_end(Program* program, int start);
void gdialog_demo_say_quit();
void talk_to_critter_reacts(int a1);
void gdialogSetBarterMod(int modifier);
int gdActivateBarter(int modifier);
void barter_end_to_talk_to();

// Client-side only: puppet functions for the real visual dialogue system
// (background/frame art, animated head portrait, voice audio), driven by
// network-synced data from the host instead of a local script +
// gDialogProcess() loop. See coopnet_notify_dialogue_visual_begin()'s
// comment in coopnet.h for the full picture. Defined in gdialog.cc, which
// already has direct access to dialogBlock/gReplyWin/gOptionWin/etc.
bool coopnet_client_dialogue_visual_active();
void coopnet_client_apply_head_frame(int fid, int frame);
bool coopnet_client_dialogue_hover(int keyCode);
void coopnet_client_begin_dialogue_visual(int headFid, int reaction, int targetTile, int targetElevation);
void coopnet_client_apply_dialogue_visual_state(int replyListId, int replyMsgId, const char* replyText,
    int optionCount, const int* optionListIds, const int* optionMsgIds, const int* optionReactions,
    const char* const* optionTexts);
void coopnet_client_end_dialogue_visual();
// Coop: players talking to each other (the conversation screen with given text).
void gdialog_ptalk_show(const char* reply, const char* const* options, int count, bool review);

// Coop: what a Talk led to, for the log (counted by the script opcodes start_gdialog and float_msg while the
// conversation's script runs): a conversation opened, a floating line was said.
extern int gdialog_talk_opened;
extern int gdialog_talk_floated;
// Autotest (talk_sweep): the next Talk only finds out whether the NPC would talk -- the conversation is counted
// but not opened (as when combat is on), so nothing is chosen in it. Cleared once that Talk's result is logged.
extern bool gdialog_probe_only;
// Autotest: the answers on screen now; set to leave the open conversation at once.
int gdialog_option_count();
void gdialog_log_lines();
extern bool gdialog_autotest_leave;

// Coop: what a Talk led to, for the log (counted by the script opcodes start_gdialog and float_msg while the
// conversation's script runs): a conversation opened, a floating line was said.
extern int gdialog_talk_opened;
extern int gdialog_talk_floated;
// Autotest (talk_sweep): the next Talk only finds out whether the NPC would talk -- the conversation is counted
// but not opened (as when combat is on), so nothing is chosen in it. Cleared once that Talk's result is logged.
extern bool gdialog_probe_only;
// Autotest: the answers on screen now; set to leave the open conversation at once.
int gdialog_option_count();
void gdialog_log_lines();
extern bool gdialog_autotest_leave;

} // namespace fallout

#endif /* FALLOUT_GAME_GDIALOG_H_ */
