#ifndef FALLOUT_GAME_MAPCFG_H_
#define FALLOUT_GAME_MAPCFG_H_

#include "game/object_types.h"

namespace fallout {

// Coop: settings of a map of your own, DATA\EDITOR\MYMAPnn.CFG (written by the map editor, editable in Notepad):
//   light = 8                  how bright the map is, in percent of daylight (night is 25; less is darker still)
//   player_light = 1           how far the player's own light reaches, in hexes (normally 4; 0 = none)
//   rope = <tile> <elevation> <ropes> MYMAPnn
//                              a hole you climb down with that many ropes tied together (use a rope on it)
// Other maps are as the game makes them.

// The music of this map of your own ("music = ALIENCAV" in its .CFG: DATA\SOUND\MUSIC\ALIENCAV.ACM, an ACM or a
// WAV so named), or NULL.
const char* mapcfg_music();
// Sets it for the map of your own that is on (saved in its .CFG); NULL or "" = the desert's.
void mapcfg_set_music(const char* name);

// A map was just entered: its light, as its settings say (or back to normal).
void mapcfg_map_entered();
// After the player is placed on a newly entered map (map.cc): when they came by a rope (down a hole, or up a
// hanging rope), they are moved beside its other end -- the hanging rope below, the hole above.
void mapcfg_arrived();
// A rope used on something (protinst.cc): true when it was a rope hole of this map (handled; *consumed = the
// rope item is used up and is to be destroyed).
bool mapcfg_use_item_on(Object* user, Object* target, Object* item, bool* consumed);
// Something used (clicked) (protinst.cc): true when it was a rope hole (down, if a rope is tied there).
bool mapcfg_use(Object* user, Object* target);
// Every so often while a map is on: experience for finds the player has come near (discover = ...).
void mapcfg_tick();
// The editor's D: finding the object under the mouse gives experience (again: more, then none).
void mapcfg_editor_discover(Object* target);

// The numbers n of your maps (EDITOR\MYMAPnn.MAP), smallest first; returns how many.
int mapcfg_own_maps(int* numbers, int max);

// For the editor's markers: the special spots of this map (rope holes, ropes up, finds). Each is a tile, an
// elevation and a short label; returns how many were written.
typedef struct MapcfgMarker {
    int tile;
    int elevation;
    char label[48];
} MapcfgMarker;
int mapcfg_markers(MapcfgMarker* markers, int max);
// The editor's MUSIC button: the next track of SOUND\MUSIC for this map (and plays it); NULL = the desert's.
const char* mapcfg_editor_music_next();

// The map editor: L cycles the map's light; U makes the object under the mouse a rope hole (again: more ropes,
// then none); Ctrl+U the next of your maps it leads to.
void mapcfg_editor_light();
void mapcfg_editor_rope(Object* target);
void mapcfg_editor_rope_destination(Object* target);

} // namespace fallout

#endif /* FALLOUT_GAME_MAPCFG_H_ */
