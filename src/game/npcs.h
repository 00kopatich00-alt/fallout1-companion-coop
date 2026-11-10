#ifndef FALLOUT_GAME_NPCS_H_
#define FALLOUT_GAME_NPCS_H_

#include <stdio.h>

#include "game/object_types.h"

namespace fallout {

// Coop: characters of your own, made in the map editor. Each is a text file, DATA\EDITOR\NPC\<NAME>.TXT: who
// it is (name, look, health, team, gear) and what it says (dialogue sections with numbered answers). On a map
// a critter is tied to such a file by DATA\EDITOR\<MAP>.NPC (one line each: object id, file name), written by
// the editor's T. The files are read again whenever needed, so they can be edited while the game runs.

// The NPC file tied to `critter` on this map, or NULL.
const char* npcs_file_of(Object* critter);
// Its name from the file (critter_name), or NULL.
const char* npcs_name(Object* critter);
// Talk: the conversation from its file, run in the game's dialogue window. False when it has no dialogue.
bool npcs_talk(Object* critter);
// A character of the game with extra lines (EDITOR\NPC\GAME\<object number>.TXT): runs them first (gdialog.cc).
// 0 = none, talk as usual; 1 = done (no game conversation after); 2 = go on to its own conversation.
int npcs_talk_extra(Object* critter);
// The editor's NPC tool with Ctrl on a character of the game: its extra-lines file (made from an example when
// it is not there yet); returns the path.
const char* npcs_editor_game(Object* critter);
// The dialogue window's answer `proc` was chosen (gdialog.cc, for a conversation from npcs_talk).
void npcs_answer(int proc);
// Hostile ones attack the player on sight (a background process while a map is on).
void npcs_tick();
// The map-building autotest: no attacks on sight while it places characters.
void npcs_set_paused(bool paused);
// A map was just entered: its characters take their poses ("pose = lying" / "pose = dead" in their files).
void npcs_map_entered();

// Flags and quests the files set (set / add / quest / done), kept in the savegame's MOD.DAT (improve.cc).
void npcs_reset();
// A flag of this game (the same flags the NPC files set), e.g. a rope tied at a hole.
int npcs_get_flag(const char* name);
void npcs_set_flag(const char* name, int value);
void npcs_save(FILE* file);
bool npcs_load_word(const char* word, FILE* file);
// For the Pip-Boy: the places with quests of your own, and their quests (done = crossed out).
int npcs_quest_place_count();
const char* npcs_quest_place(int index);
int npcs_quest_count(const char* place);
const char* npcs_quest_text(const char* place, int index, bool* done);

// The editor's T: ties the next NPC file to `critter` (in turn; none after the last) and dresses it as the file
// says. Returns the file's name, or NULL when it is untied now.
const char* npcs_editor_cycle(Object* critter);
// Ties the NPC file `file` (its name, without .TXT) to `critter` and dresses it. False when there is no such file.
bool npcs_editor_set(Object* critter, const char* file);
// The editor's Ctrl+T: a new NPC file from the template, tied to `critter`; returns its path.
const char* npcs_editor_new(Object* critter);
// The editor's NPC tool: the CHARACTER window for `critter` (its settings and, from there, the DIALOGUE
// window), saved into its NPC file. `fresh`: a new character file straight away.
void npcs_editor_form(Object* critter, bool fresh);
// The editor's NPC tool with Shift: this critter's own pose, in turn: lying (alive, on the ground), dead (a body
// to loot; no NPC file needed). Returns the new pose, or NULL when it is a body already.
const char* npcs_editor_pose(Object* critter);

} // namespace fallout

#endif /* FALLOUT_GAME_NPCS_H_ */
