#ifndef FALLOUT_GAME_MAPEDIT_H_
#define FALLOUT_GAME_MAPEDIT_H_

namespace fallout {

// Map editor (main menu, MAP EDITOR): place and remove objects with the keyboard, then save the map
// to DATA\EDITOR, apart from the game's maps and saves. Returns true when the key was the editor's.
bool mapedit_handle_key(int eventCode);
bool mapedit_is_on();

// The editor's own session, started from the main menu.
// `start`: 0 a new empty map, 1 your own maps (a new one when there are none), 2 the game's maps.
void mapedit_begin_session(int start);
void mapedit_end_session();

// True during the editor's session (editing or play-testing): no saved games there.
bool mapedit_in_session();

// While editing: draws the markers of what is otherwise invisible (exits and where they lead, blockers, rope
// holes, ropes up, finds, your characters, the start) into the map picture being redrawn (map.cc).
struct Rect;
void mapedit_draw_markers(unsigned char* buf, int pitch, Rect* rect);

// Build scripts: a set from the walls/scenery in a hex box (returns how many); a set placed at a tile.
int mapedit_set_from_box(const char* name, int x0, int y0, int x1, int y1);
void mapedit_place_set_at(const char* name, int tile);
// Tests: the GROUND tab with floor picture `index` picked (PLACE tool); mix: the MIX brush.
void mapedit_test_pick_floor(int index, bool mix);

} // namespace fallout

#endif /* FALLOUT_GAME_MAPEDIT_H_ */
