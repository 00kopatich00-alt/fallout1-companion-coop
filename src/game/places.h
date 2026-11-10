#ifndef FALLOUT_GAME_PLACES_H_
#define FALLOUT_GAME_PLACES_H_

namespace fallout {

// Coop: places of your own on the world map -- a map made in the map editor (MYMAPnn.MAP) at a spot of the
// world map, listed in DATA\EDITOR\PLACES.TXT (one per line: map, world x, world y, name). A place shows on
// the world map once its square has been explored; clicking the party marker on it enters the map.

void places_load();
int places_count();
// The place on the world map square holding world position (x, y), or -1.
int places_at(int worldX, int worldY);
const char* places_map(int index);
const char* places_name(int index);
int places_x(int index);
int places_y(int index);

// The map editor's W: the world map opens in "pick a spot" mode for map `mapName`; clicking the party marker
// there puts the map on that spot (places_pick_take) and closes the world map.
void places_pick_begin(const char* mapName);
bool places_pick_active();
bool places_pick_take(int worldX, int worldY);
void places_pick_cancel();
// Takes map `mapName` off the world map (the editor's Ctrl+WORLD). False when it was not on it.
bool places_remove(const char* mapName);

} // namespace fallout

#endif /* FALLOUT_GAME_PLACES_H_ */
