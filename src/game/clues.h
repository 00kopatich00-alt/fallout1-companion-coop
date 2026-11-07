#ifndef FALLOUT_GAME_CLUES_H_
#define FALLOUT_GAME_CLUES_H_

#include <stdio.h>

namespace fallout {

// Coop: the Pip-Boy's CLUES (the button Fallout cut, Fixt brings back): what you know that matters, by topic.
// It fills itself from three places:
//   - hints about quests and holodisks: TEXT\<language>\GAME\CLUES.TXT, each line "<when> | <topic> | <hint>",
//     added once its "when" holds (a quest showing in STATUS, a holodisk you have, a global variable);
//   - what people tell you: every Tell Me About answer, under the speaker's name;
//   - your own characters' "clue <topic> <text>" (npcs.cc).
// Kept in the savegame (MOD.DAT, improve.cc).

void clues_add(const char* topic, const char* text);
// Checks CLUES.TXT's rules again (the Pip-Boy calls it when CLUES opens).
void clues_update();
int clues_topic_count();
const char* clues_topic(int index);
int clues_line_count(int topic);
const char* clues_line(int topic, int index);

void clues_reset();
void clues_save(FILE* file);
bool clues_load_word(const char* word, FILE* file);

} // namespace fallout

#endif /* FALLOUT_GAME_CLUES_H_ */
