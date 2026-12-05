#ifndef FALLOUT_GAME_MESSAGE_H_
#define FALLOUT_GAME_MESSAGE_H_

#include <stddef.h>

namespace fallout {

// TODO: Probably should be private.
#define MESSAGE_LIST_ITEM_FIELD_MAX_SIZE 1024

typedef struct MessageListItem {
    int num;
    char* audio;
    char* text;
} MessageListItem;

typedef struct MessageList {
    int entries_num;
    MessageListItem* entries;
} MessageList;

int init_message();
void exit_message();
bool message_init(MessageList* msg);
bool message_exit(MessageList* msg);
bool message_load(MessageList* msg, const char* path);
bool message_search(MessageList* msg, MessageListItem* entry);

// Coop: language switch without a restart. While recording (the game's start), every loaded list is
// remembered; message_reload_recorded loads them all again in the current language and returns how many.
void message_record(bool on);
int message_reload_recorded();
bool message_make_path(char* dest, size_t size, const char* path);
// Coop: the TEXT\<language> folder the game's texts are read from -- the chosen language when this install
// has it, otherwise "english" (a Russian pick on a game with only TEXT\ENGLISH used to stop it from starting).
const char* message_text_language();
char* getmsg(MessageList* msg, MessageListItem* entry, int num);
bool message_filter(MessageList* messageList);

} // namespace fallout

#endif /* FALLOUT_GAME_MESSAGE_H_ */
