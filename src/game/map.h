#ifndef FALLOUT_GAME_MAP_H_
#define FALLOUT_GAME_MAP_H_

#include "game/combat_defs.h"
#include "game/map_defs.h"
#include "game/message.h"
#include "int/intrpret.h"
#include "plib/db/db.h"
#include "plib/gnw/rect.h"

namespace fallout {

#define ORIGINAL_ISO_WINDOW_WIDTH 640
#define ORIGINAL_ISO_WINDOW_HEIGHT 380

// TODO: Probably not needed -> replace with array?
typedef struct TileData {
    int field_0[SQUARE_GRID_SIZE];
} TileData;

typedef struct MapHeader {
    // map_ver
    int version;

    // map_name
    char name[16];

    // map_ent_tile
    int enteringTile;

    // map_ent_elev
    int enteringElevation;

    // map_ent_rot
    int enteringRotation;

    // map_num_loc_vars
    int localVariablesCount;

    // 0map_script_idx
    int scriptIndex;

    // map_flags
    int flags;

    // map_darkness
    int darkness;

    // map_num_glob_vars
    int globalVariablesCount;

    // map_number
    int field_34;

    // Time in game ticks when PC last visited this map.
    int lastVisitTime;
    int field_3C[44];
} MapHeader;

typedef struct MapTransition {
    int map;
    int elevation;
    int tile;
    int rotation;
} MapTransition;

typedef void IsoWindowRefreshProc(Rect* rect);

extern char byte_50B058[];
extern char _aErrorF2[];
extern int map_script_id;
extern int* map_local_vars;
extern int* map_global_vars;
extern int num_map_local_vars;
extern int num_map_global_vars;
extern int map_elevation;

extern TileData square_data[ELEVATION_COUNT];
extern MessageList map_msg_file;
extern MapHeader map_data;
extern TileData* square[ELEVATION_COUNT];
extern int display_win;

int iso_init();
void iso_reset();
void iso_exit();
void map_init();
void map_reset();
void map_exit();
void map_enable_bk_processes();
bool map_disable_bk_processes();
bool map_disable_bk_processes_for_screen();
int map_set_elevation(int elevation);
bool map_is_elevation_empty(int elevation);
int map_set_global_var(int var, ProgramValue& value);
int map_get_global_var(int var, ProgramValue& value);
int map_set_local_var(int var, ProgramValue& value);
int map_get_local_var(int var, ProgramValue& value);
int map_malloc_local_var(int a1);
void map_set_entrance_hex(int a1, int a2, int a3);
void map_set_name(const char* name);
void map_get_name(char* name);
int map_get_name_idx(char* name, int map);
char* map_get_elev_idx(int map_num, int elev);
bool is_map_idx_same(int map_num1, int map_num2);
int get_map_idx_same(int map_num1, int map_num2);
char* map_get_short_name(int map_num);
char* map_get_description();
char* map_get_description_idx(int map_index);
int map_get_index_number();
int map_scroll(int dx, int dy);
char* map_file_path(char* name);
// Coop: maps of your own (MYMAPnn, map editor); an exit grid leads to one with map number MAP_OWN_BASE + nn.
#define MAP_OWN_BASE 200
// MYMAP50..79 are the mod's own locations (the alien caves...), shipped and updated with the mod; the player's
// maps are the other numbers (the updater keeps those, and NEW never picks one of these).
#define MAP_MOD_FIRST 50
#define MAP_MOD_LAST 79
bool map_is_own_name(const char* name);
// Coop: one of the mod's own maps (MYMAP50-79: the alien caves...), always part of Fallout Fixt.
bool map_is_mod_own_name(const char* name);
bool map_is_own();
// True while a map of your own is being loaded (it runs no map script).
extern bool map_loading_own;
struct MapLoadingOwnScope {
    bool previous;
    explicit MapLoadingOwnScope(bool own)
        : previous(map_loading_own)
    {
        map_loading_own = own;
    }
    ~MapLoadingOwnScope() { map_loading_own = previous; }
};
void map_new_map();
int map_load(char* fileName);
int map_load_idx(int map_index);
int map_load_file(DB_FILE* stream);
int map_load_in_game(char* fileName);
int map_leave_map(MapTransition* transition);
int map_check_state();

// Called from coopnet.cc right before a direct-by-name map_load() (the
// client's own map-transition sync, which bypasses map_leave_map()/
// map_check_state() entirely since it isn't a real in-engine exit trigger)
// -- map_load_file()'s own tail code reads the file-static map_state
// (rotation, "is this a real transition") to decide whether to apply a
// specific arrival rotation. Left stale/uninitialized on the client (never
// populated by map_leave_map() on that path), it can read garbage and call
// obj_set_rotation() with an invalid rotation -- confirmed via testing as
// a real crash (STATUS_ACCESS_VIOLATION). Resetting it first makes
// map_load_file() take its safe "not a real transition" branch instead.
void map_reset_transition_state();
void map_fix_critter_combat_data();
int map_save();
int map_save_file(DB_FILE* stream);
int map_save_in_game(bool a1);
void map_setup_paths();
int map_match_map_name(const char* name);

} // namespace fallout

#endif /* FALLOUT_GAME_MAP_H_ */
