#include "game/mapcfg.h"
#include "game/coopcontent.h"
#include "game/gamemode.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "game/display.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/light.h"
#include "game/map.h"
#include "game/npcs.h"
#include "game/object.h"
#include "game/stat.h"
#include "game/tile.h"
#include "platform_compat.h"
#include "plib/db/db.h"
#include "plib/gnw/debug.h"

namespace fallout {

#define MAPCFG_ROPE_PID 127
// The hanging Rope (scenery 911, the Glow's rope picture), made for climbing back up out of a cave.
#define MAPCFG_HANGING_ROPE_PID (0x02000000 | 911)
#define MAPCFG_PLAYER_LIGHT_DISTANCE 4
#define MAPCFG_PLAYER_LIGHT_INTENSITY 0x10000

typedef struct MapcfgRope {
    int tile;
    int elevation;
    int ropes;
    int destination; // a map number: MAP_OWN_BASE + n
} MapcfgRope;

// A rope hanging down (the way back up from a cave): using what stands on the tile takes the player there.
typedef struct MapcfgClimb {
    int tile;
    int elevation;
    int destination; // a map number: MAP_OWN_BASE + n
} MapcfgClimb;

// A find: coming within `radius` hexes of the tile the first time gives experience and a message.
typedef struct MapcfgDiscovery {
    int tile;
    int elevation;
    int radius;
    int xp;
    std::string message;
} MapcfgDiscovery;

typedef struct MapcfgSettings {
    int light = 100;
    int playerLight = MAPCFG_PLAYER_LIGHT_DISTANCE;
    std::vector<MapcfgRope> ropes;
    std::vector<MapcfgClimb> climbs;
    std::vector<MapcfgDiscovery> discoveries;
    // The music while on this map: a file of SOUND\MUSIC without .ACM (8 letters); empty = the desert's.
    std::string music;
} MapcfgSettings;

static MapcfgSettings mapcfg_current;
static std::string mapcfg_current_map;
static bool mapcfg_changed_light = false;

static void mapcfg_say(const char* text)
{
    char line[260];
    snprintf(line, sizeof(line), "%s", text);
    display_print(line);
    debug_printf("\nCoop-mapcfg: %s\n", text);
}

static std::string mapcfg_map_base()
{
    char name[16];
    map_get_name(name);
    std::string base = name;
    size_t dot = base.find('.');
    return dot == std::string::npos ? base : base.substr(0, dot);
}

static void mapcfg_read(const std::string& base, MapcfgSettings* settings)
{
    *settings = MapcfgSettings();
    // Coop: your settings for a game map (light, finds...) only in a playthrough with MY MAPS on (or the editor).
    if (!map_is_own_name(base.c_str()) && !game_user_content()) {
        return;
    }
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "%s\\%s.CFG", coopcontent_editor_dir(), base.c_str());
    DB_FILE* stream = db_fopen(path, "rt");
    if (stream == NULL) {
        return;
    }
    char line[200];
    while (db_fgets(line, sizeof(line), stream) != NULL) {
        char* equals = strchr(line, '=');
        if (line[0] == '#' || equals == NULL) {
            continue;
        }
        *equals = '\0';
        char key[32];
        if (sscanf(line, "%31s", key) != 1) {
            continue;
        }
        const char* value = equals + 1;
        if (compat_stricmp(key, "light") == 0) {
            settings->light = atoi(value);
        } else if (compat_stricmp(key, "player_light") == 0) {
            settings->playerLight = atoi(value);
        } else if (compat_stricmp(key, "rope") == 0) {
            MapcfgRope rope;
            char destination[32];
            if (sscanf(value, "%d %d %d %31s", &rope.tile, &rope.elevation, &rope.ropes, destination) == 4
                && map_is_own_name(destination)) {
                rope.destination = MAP_OWN_BASE + atoi(destination + 5);
                settings->ropes.push_back(rope);
            }
        } else if (compat_stricmp(key, "climb") == 0) {
            // climb = <tile> <elevation> MYMAPnn
            MapcfgClimb climb;
            char destination[32];
            if (sscanf(value, "%d %d %31s", &climb.tile, &climb.elevation, destination) == 3 && map_is_own_name(destination)) {
                climb.destination = MAP_OWN_BASE + atoi(destination + 5);
                settings->climbs.push_back(climb);
            }
        } else if (compat_stricmp(key, "music") == 0) {
            char name[16] = "";
            if (sscanf(value, "%15s", name) == 1) {
                settings->music = name;
            }
        } else if (compat_stricmp(key, "discover") == 0) {
            // discover = <tile> <elevation> <radius> <xp> <message, to the end of the line>
            MapcfgDiscovery find;
            int used = 0;
            if (sscanf(value, "%d %d %d %d %n", &find.tile, &find.elevation, &find.radius, &find.xp, &used) >= 4) {
                std::string message = value + used;
                while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == ' ')) {
                    message.pop_back();
                }
                find.message = message;
                settings->discoveries.push_back(find);
            }
        }
    }
    db_fclose(stream);
}

static void mapcfg_write()
{
    if (mapcfg_current_map.empty()) {
        return;
    }
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "EDITOR\\%s.CFG", mapcfg_current_map.c_str());
    DB_FILE* stream = db_fopen(path, "wt");
    if (stream == NULL) {
        return;
    }
    db_fprintf(stream, "# Settings of %s (map editor: L light, U rope hole, Ctrl+U where it leads).\n", mapcfg_current_map.c_str());
    db_fprintf(stream, "# light: percent of daylight (night is 25, less is darker). player_light: hexes the player's own light reaches (normally 4).\n");
    db_fprintf(stream, "light = %d\n", mapcfg_current.light);
    db_fprintf(stream, "player_light = %d\n", mapcfg_current.playerLight);
    if (!mapcfg_current.music.empty()) {
        db_fprintf(stream, "# music: a track of DATA\\SOUND\\MUSIC (its name without .ACM).\n");
        db_fprintf(stream, "music = %s\n", mapcfg_current.music.c_str());
    }
    for (const MapcfgRope& rope : mapcfg_current.ropes) {
        db_fprintf(stream, "rope = %d %d %d MYMAP%02d\n", rope.tile, rope.elevation, rope.ropes, rope.destination - MAP_OWN_BASE);
    }
    for (const MapcfgClimb& climb : mapcfg_current.climbs) {
        db_fprintf(stream, "climb = %d %d MYMAP%02d\n", climb.tile, climb.elevation, climb.destination - MAP_OWN_BASE);
    }
    if (!mapcfg_current.discoveries.empty()) {
        db_fprintf(stream, "# discover = tile elevation radius xp message: experience the first time the player comes near.\n");
    }
    for (const MapcfgDiscovery& find : mapcfg_current.discoveries) {
        db_fprintf(stream, "discover = %d %d %d %d %s\n", find.tile, find.elevation, find.radius, find.xp, find.message.c_str());
    }
    db_fclose(stream);
}

static void mapcfg_apply_light()
{
    if (obj_dude == NULL) {
        return;
    }
    // Own maps have no map script to set their light: always set it (at 100 too -- otherwise the light of the map
    // before stayed, e.g. the dark of Vault 13's cave).
    if (map_is_own()) {
        int level = LIGHT_LEVEL_MAX / 100 * mapcfg_current.light;
        light_set_floor(level < LIGHT_LEVEL_MIN ? level : LIGHT_LEVEL_MIN);
        light_set_ambient(level, true);
        Rect rect;
        obj_set_light(obj_dude, mapcfg_current.playerLight > 0 ? mapcfg_current.playerLight : 0,
            mapcfg_current.playerLight > 0 ? MAPCFG_PLAYER_LIGHT_INTENSITY : 0, &rect);
        mapcfg_changed_light = true;
        debug_printf("\nCoop-mapcfg: %s light %d%%, player light %d\n", mapcfg_current_map.c_str(), mapcfg_current.light, mapcfg_current.playerLight);
    } else if (mapcfg_changed_light) {
        // Back to normal (the map's own scripts set its light as usual).
        light_set_floor(LIGHT_LEVEL_MIN);
        Rect rect;
        obj_set_light(obj_dude, MAPCFG_PLAYER_LIGHT_DISTANCE, MAPCFG_PLAYER_LIGHT_INTENSITY, &rect);
        mapcfg_changed_light = false;
    }
}

// Daylight falls down the hole onto a hanging rope that climbs up: where you arrive at the bottom is lit.
static void mapcfg_light_ropes()
{
    if (!map_is_own()) {
        return;
    }
    for (const MapcfgClimb& climb : mapcfg_current.climbs) {
        for (Object* o = obj_find_first_at(climb.elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile == climb.tile && o->pid == MAPCFG_HANGING_ROPE_PID) {
                Rect rect;
                obj_set_light(o, 5, 0x10000, &rect);
                tile_refresh_rect(&rect, o->elevation);
                break;
            }
        }
    }
}

void mapcfg_map_entered()
{
    char name[16];
    map_get_name(name);
    debug_printf("\nCoop-mapcfg: map entered: \"%s\" (own %d)\n", name, map_is_own() ? 1 : 0);
    mapcfg_current_map = map_is_own() ? mapcfg_map_base() : "";
    if (mapcfg_current_map.empty()) {
        mapcfg_current = MapcfgSettings();
    } else {
        mapcfg_read(mapcfg_current_map, &mapcfg_current);
        debug_printf("\nCoop-mapcfg: entered %s: light %d, player light %d, %d rope hole(s)\n", mapcfg_current_map.c_str(),
            mapcfg_current.light, mapcfg_current.playerLight, (int)mapcfg_current.ropes.size());
    }
    mapcfg_apply_light();
    mapcfg_light_ropes();
}

static MapcfgRope* mapcfg_rope_at(Object* target)
{
    if (target == NULL) {
        return NULL;
    }
    for (MapcfgRope& rope : mapcfg_current.ropes) {
        if (rope.tile == target->tile && rope.elevation == target->elevation) {
            return &rope;
        }
    }
    return NULL;
}

// "A rope is tied at this hole" -- a flag of the game being played (saved with it), not of the map's file.
static std::string mapcfg_tied_flag(const MapcfgRope* rope)
{
    char name[64];
    snprintf(name, sizeof(name), "rope_%s_%d_%d", mapcfg_current_map.c_str(), rope->elevation, rope->tile);
    return name;
}

// The map (number) a rope was just climbed from, until the next map is entered; -1 = not by rope.
static int mapcfg_arrive_from = -1;

static int mapcfg_current_number()
{
    return mapcfg_current_map.size() > 5 ? MAP_OWN_BASE + atoi(mapcfg_current_map.c_str() + 5) : -1;
}

void mapcfg_arrived()
{
    int from = mapcfg_arrive_from;
    mapcfg_arrive_from = -1;
    if (from == -1 || !map_is_own() || obj_dude == NULL) {
        return;
    }
    // Came up: beside the hole that leads down to where they were. Came down: beside the rope that leads back up.
    int target = -1;
    int elevation = 0;
    for (const MapcfgRope& rope : mapcfg_current.ropes) {
        if (rope.destination == from) {
            target = rope.tile;
            elevation = rope.elevation;
            break;
        }
    }
    if (target == -1) {
        for (const MapcfgClimb& climb : mapcfg_current.climbs) {
            if (climb.destination == from) {
                target = climb.tile;
                elevation = climb.elevation;
                break;
            }
        }
    }
    if (target == -1) {
        return;
    }
    // The nearest free hex (the hole itself may stand in a fenced-off pit).
    for (int radius = 1; radius <= 8; radius++) {
        for (int dy = -radius * 2; dy <= radius * 2; dy++) {
            for (int dx = -radius; dx <= radius; dx++) {
                int x = target % 200 + dx;
                int y = target / 200 + dy;
                if (x < 0 || x >= 200 || y < 0 || y >= 200) {
                    continue;
                }
                int tile = y * 200 + x;
                if (tile_dist(target, tile) != radius || obj_blocking_at(NULL, tile, elevation) != NULL) {
                    continue;
                }
                Rect rect;
                obj_move_to_tile(obj_dude, tile, elevation, &rect);
                map_set_elevation(elevation);
                debug_printf("\nCoop-mapcfg: arrived by rope from map %d: beside tile %d, at %d\n", from, target, tile);
                return;
            }
        }
    }
}

static void mapcfg_climb_down(const MapcfgRope* rope)
{
    mapcfg_arrive_from = mapcfg_current_number();
    MapTransition transition;
    memset(&transition, 0, sizeof(transition));
    transition.map = rope->destination;
    transition.elevation = 0;
    transition.tile = -1;
    map_leave_map(&transition);
}

bool mapcfg_use(Object* user, Object* target)
{
    // A rope hanging down: up it goes.
    if (map_is_own() && target != NULL) {
        for (const MapcfgClimb& climb : mapcfg_current.climbs) {
            if (climb.tile == target->tile && climb.elevation == target->elevation) {
                mapcfg_say("You climb up the rope.");
                mapcfg_arrive_from = mapcfg_current_number();
                MapTransition transition;
                memset(&transition, 0, sizeof(transition));
                transition.map = climb.destination;
                transition.elevation = 0;
                transition.tile = -1;
                map_leave_map(&transition);
                return true;
            }
        }
    }

    MapcfgRope* rope = map_is_own() ? mapcfg_rope_at(target) : NULL;
    if (rope == NULL) {
        return false;
    }
    if (npcs_get_flag(mapcfg_tied_flag(rope).c_str()) == 0) {
        char text[200];
        snprintf(text, sizeof(text), rope->ropes > 1 ? "A deep hole. You would need %d ropes tied together to climb down (use a rope on it)."
                                                     : "A deep hole. You would need a rope to climb down (use it on the hole).",
            rope->ropes);
        mapcfg_say(text);
        return true;
    }
    mapcfg_say("You climb down the rope into the dark.");
    mapcfg_climb_down(rope);
    return true;
}

bool mapcfg_use_item_on(Object* user, Object* target, Object* item, bool* consumed)
{
    *consumed = false;
    if (item == NULL || item->pid != MAPCFG_ROPE_PID || !map_is_own()) {
        return false;
    }
    MapcfgRope* rope = mapcfg_rope_at(target);
    if (rope == NULL) {
        return false;
    }
    if (npcs_get_flag(mapcfg_tied_flag(rope).c_str()) != 0) {
        // Already tied there: down without another rope.
        return mapcfg_use(user, target);
    }
    int have = item_count(user, item);
    char text[200];
    if (have < rope->ropes) {
        snprintf(text, sizeof(text), "It is a long way down. You need %d ropes tied together; you have %d.", rope->ropes, inven_pid_quantity_carried(user, MAPCFG_ROPE_PID));
        mapcfg_say(text);
        return true;
    }
    // The ropes stay tied to the edge.
    if (have > rope->ropes) {
        item_remove_mult(user, item, rope->ropes);
    } else {
        if (rope->ropes > 1) {
            item_remove_mult(user, item, rope->ropes - 1);
        }
        *consumed = true;
    }
    snprintf(text, sizeof(text), rope->ropes > 1 ? "You tie %d ropes together and climb down into the dark." : "You tie the rope and climb down into the dark.", rope->ropes);
    mapcfg_say(text);
    // The rope stays tied: next time the hole is just used.
    npcs_set_flag(mapcfg_tied_flag(rope).c_str(), 1);
    mapcfg_climb_down(rope);
    return true;
}

// ---- The map editor ----

void mapcfg_editor_light()
{
    if (!map_is_own()) {
        mapcfg_say("Editor: light is a setting of your own maps only.");
        return;
    }
    mapcfg_current_map = mapcfg_map_base();
    static const int steps[] = { 100, 60, 40, 25, 12, 5 };
    int next = 0;
    for (int index = 0; index < 6; index++) {
        if (steps[index] == mapcfg_current.light) {
            next = (index + 1) % 6;
        }
    }
    mapcfg_current.light = steps[next];
    // A dark map: the player's own light is small too (flares help).
    mapcfg_current.playerLight = mapcfg_current.light >= 25 ? MAPCFG_PLAYER_LIGHT_DISTANCE : (mapcfg_current.light >= 10 ? 2 : 1);
    mapcfg_write();
    mapcfg_apply_light();
    char text[200];
    snprintf(text, sizeof(text), "Editor: light %d%% of daylight (night is 25), the player's own light %d hexes. L again: darker. (Saved to EDITOR\\%s.CFG)",
        mapcfg_current.light, mapcfg_current.playerLight, mapcfg_current_map.c_str());
    mapcfg_say(text);
}

int mapcfg_own_maps(int* numbers, int max)
{
    // db_get_file_list understands only "*.EXT": every map in EDITOR, then the MYMAPnn ones.
    char** files;
    int count = db_get_file_list("EDITOR\\*.MAP", &files, NULL, 0);
    bool seen[100] = { false };
    for (int index = 0; index < count; index++) {
        const char* name = files[index];
        const char* slash = strrchr(name, '\\');
        if (slash != NULL) {
            name = slash + 1;
        }
        if (compat_strnicmp(name, "MYMAP", 5) == 0) {
            int number = atoi(name + 5);
            if (number > 0 && number < 100) {
                seen[number] = true;
            }
        }
    }
    if (count > 0) {
        db_free_file_list(&files, NULL);
    }
    int found = 0;
    for (int number = 1; number < 100 && found < max; number++) {
        if (seen[number]) {
            numbers[found++] = number;
        }
    }
    return found;
}

static int mapcfg_next_own_map(int current)
{
    int numbers[100];
    int count = mapcfg_own_maps(numbers, 100);
    std::vector<int> maps;
    for (int index = 0; index < count; index++) {
        maps.push_back(MAP_OWN_BASE + numbers[index]);
    }
    if (maps.empty()) {
        return -1;
    }
    for (size_t index = 0; index < maps.size(); index++) {
        if (maps[index] == current) {
            return maps[(index + 1) % maps.size()];
        }
    }
    return maps[0];
}

void mapcfg_editor_rope(Object* target)
{
    if (!map_is_own()) {
        mapcfg_say("Editor: rope holes are for your own maps only.");
        return;
    }
    if (target == NULL) {
        mapcfg_say("Editor: put the mouse on the hole (scenery tab: Hole, Sewer Hole, Manhole...), then U.");
        return;
    }
    mapcfg_current_map = mapcfg_map_base();
    char text[200];

    // A hanging Rope (scenery 911): the way up -- clicking it takes the player to one of your maps.
    if (target->pid == MAPCFG_HANGING_ROPE_PID) {
        for (const MapcfgClimb& climb : mapcfg_current.climbs) {
            if (climb.tile == target->tile && climb.elevation == target->elevation) {
                snprintf(text, sizeof(text), "Editor: this rope already takes the player up to MYMAP%02d (Ctrl+U: another map).", climb.destination - MAP_OWN_BASE);
                mapcfg_say(text);
                return;
            }
        }
        int destination = mapcfg_next_own_map(-1);
        if (destination == -1) {
            mapcfg_say("Editor: make the map above first, then U here.");
            return;
        }
        MapcfgClimb climb;
        climb.tile = target->tile;
        climb.elevation = target->elevation;
        climb.destination = destination;
        mapcfg_current.climbs.push_back(climb);
        mapcfg_write();
        mapcfg_light_ropes();
        snprintf(text, sizeof(text), "Editor: clicking this rope takes the player up to MYMAP%02d. Ctrl+U: another map.", destination - MAP_OWN_BASE);
        mapcfg_say(text);
        return;
    }

    MapcfgRope* rope = mapcfg_rope_at(target);
    if (rope == NULL) {
        int destination = mapcfg_next_own_map(-1);
        if (destination == -1) {
            mapcfg_say("Editor: make the map below first (Ctrl+N), then U here.");
            return;
        }
        MapcfgRope fresh;
        fresh.tile = target->tile;
        fresh.elevation = target->elevation;
        fresh.ropes = 1;
        fresh.destination = destination;
        mapcfg_current.ropes.push_back(fresh);
        rope = &mapcfg_current.ropes.back();
    } else if (rope->ropes < 5) {
        rope->ropes++;
    } else {
        for (size_t index = 0; index < mapcfg_current.ropes.size(); index++) {
            if (&mapcfg_current.ropes[index] == rope) {
                mapcfg_current.ropes.erase(mapcfg_current.ropes.begin() + index);
                break;
            }
        }
        mapcfg_write();
        mapcfg_say("Editor: not a rope hole any more. U again: one rope.");
        return;
    }
    mapcfg_write();
    snprintf(text, sizeof(text), "Editor: a rope hole: %d rope(s) tied together take the player down to MYMAP%02d. U: more ropes, Ctrl+U: another map.",
        rope->ropes, rope->destination - MAP_OWN_BASE);
    mapcfg_say(text);
}

const char* mapcfg_music()
{
    return mapcfg_current.music.empty() ? NULL : mapcfg_current.music.c_str();
}

int mapcfg_markers(MapcfgMarker* markers, int max)
{
    int count = 0;
    if (!map_is_own()) {
        return 0;
    }
    for (const MapcfgRope& rope : mapcfg_current.ropes) {
        if (count < max) {
            markers[count].tile = rope.tile;
            markers[count].elevation = rope.elevation;
            snprintf(markers[count].label, sizeof(markers[count].label), "ROPE HOLE x%d > MYMAP%02d", rope.ropes, rope.destination - MAP_OWN_BASE);
            count++;
        }
    }
    for (const MapcfgClimb& climb : mapcfg_current.climbs) {
        if (count < max) {
            markers[count].tile = climb.tile;
            markers[count].elevation = climb.elevation;
            snprintf(markers[count].label, sizeof(markers[count].label), "UP > MYMAP%02d", climb.destination - MAP_OWN_BASE);
            count++;
        }
    }
    for (const MapcfgDiscovery& find : mapcfg_current.discoveries) {
        if (count < max) {
            markers[count].tile = find.tile;
            markers[count].elevation = find.elevation;
            snprintf(markers[count].label, sizeof(markers[count].label), "FIND %d XP", find.xp);
            count++;
        }
    }
    return count;
}

const char* mapcfg_editor_music_next()
{
    if (!map_is_own()) {
        mapcfg_say("Editor: music is a setting of your own maps only.");
        return NULL;
    }
    // The tracks: every .ACM of SOUND\MUSIC (the game's and your own), then "none" (the desert's).
    std::vector<std::string> tracks;
    char** files;
    int count = db_get_file_list("SOUND\\MUSIC\\*.ACM", &files, NULL, 0);
    for (int index = 0; index < count; index++) {
        std::string name = files[index];
        size_t slash = name.find_last_of('\\');
        if (slash != std::string::npos) {
            name = name.substr(slash + 1);
        }
        size_t dot = name.find('.');
        if (dot != std::string::npos) {
            name = name.substr(0, dot);
        }
        for (char& c : name) {
            c = (char)toupper((unsigned char)c);
        }
        tracks.push_back(name);
    }
    if (count > 0) {
        db_free_file_list(&files, NULL);
    }
    size_t next = 0;
    for (size_t index = 0; index < tracks.size(); index++) {
        if (compat_stricmp(tracks[index].c_str(), mapcfg_current.music.c_str()) == 0) {
            next = index + 1;
        }
    }
    const char* chosen = next < tracks.size() ? tracks[next].c_str() : NULL;
    mapcfg_set_music(chosen);
    char text[120];
    snprintf(text, sizeof(text), "Editor: music of this map: %s.", chosen != NULL ? chosen : "the desert's (none set)");
    mapcfg_say(text);
    return mapcfg_music();
}

void mapcfg_set_music(const char* name)
{
    if (!map_is_own()) {
        return;
    }
    mapcfg_current_map = mapcfg_map_base();
    mapcfg_current.music = name != NULL ? name : "";
    mapcfg_write();
}

// ---- Finds: experience for coming near something (the aliens' ship) ----

static std::string mapcfg_found_flag(const MapcfgDiscovery& find)
{
    char name[64];
    snprintf(name, sizeof(name), "found_%s_%d_%d", mapcfg_current_map.c_str(), find.elevation, find.tile);
    return name;
}

void mapcfg_tick()
{
    if (obj_dude == NULL || mapcfg_current.discoveries.empty() || !map_is_own()) {
        return;
    }
    for (const MapcfgDiscovery& find : mapcfg_current.discoveries) {
        if (find.elevation != obj_dude->elevation || tile_dist(obj_dude->tile, find.tile) > find.radius) {
            continue;
        }
        std::string flag = mapcfg_found_flag(find);
        if (npcs_get_flag(flag.c_str()) != 0) {
            continue;
        }
        npcs_set_flag(flag.c_str(), 1);
        if (!find.message.empty()) {
            mapcfg_say(find.message.c_str());
        }
        if (find.xp > 0) {
            stat_pc_add_experience(find.xp);
            char text[120];
            snprintf(text, sizeof(text), "You gain %d experience points for this discovery.", find.xp);
            mapcfg_say(text);
        }
    }
}

void mapcfg_editor_discover(Object* target)
{
    if (!map_is_own()) {
        mapcfg_say("Editor: finds are for your own maps only.");
        return;
    }
    if (target == NULL) {
        mapcfg_say("Editor: put the mouse on the thing to be found (the ship...), then D.");
        return;
    }
    mapcfg_current_map = mapcfg_map_base();
    static const int steps[] = { 250, 500, 1000, 2000 };
    MapcfgDiscovery* find = NULL;
    size_t index = 0;
    for (; index < mapcfg_current.discoveries.size(); index++) {
        if (mapcfg_current.discoveries[index].tile == target->tile && mapcfg_current.discoveries[index].elevation == target->elevation) {
            find = &mapcfg_current.discoveries[index];
            break;
        }
    }
    char text[200];
    if (find == NULL) {
        MapcfgDiscovery fresh;
        fresh.tile = target->tile;
        fresh.elevation = target->elevation;
        fresh.radius = 6;
        fresh.xp = steps[0];
        char* name = object_name(target);
        snprintf(text, sizeof(text), "You found: %s.", name != NULL ? name : "something");
        fresh.message = text;
        mapcfg_current.discoveries.push_back(fresh);
        find = &mapcfg_current.discoveries.back();
    } else {
        int next = -1;
        for (int step = 0; step < 4; step++) {
            if (steps[step] == find->xp) {
                next = step + 1;
            }
        }
        if (next < 0 || next >= 4) {
            mapcfg_current.discoveries.erase(mapcfg_current.discoveries.begin() + index);
            mapcfg_write();
            mapcfg_say("Editor: no experience for finding this any more. D again: 250.");
            return;
        }
        find->xp = steps[next];
    }
    mapcfg_write();
    snprintf(text, sizeof(text), "Editor: finding this (within %d hexes) gives %d experience, once. D: more. (Message and distance: EDITOR\\%s.CFG)",
        find->radius, find->xp, mapcfg_current_map.c_str());
    mapcfg_say(text);
}

void mapcfg_editor_rope_destination(Object* target)
{
    if (map_is_own() && target != NULL) {
        for (MapcfgClimb& climb : mapcfg_current.climbs) {
            if (climb.tile == target->tile && climb.elevation == target->elevation) {
                climb.destination = mapcfg_next_own_map(climb.destination);
                mapcfg_write();
                char text[160];
                snprintf(text, sizeof(text), "Editor: this rope takes the player up to MYMAP%02d now. Ctrl+U again: the next.", climb.destination - MAP_OWN_BASE);
                mapcfg_say(text);
                return;
            }
        }
    }

    MapcfgRope* rope = map_is_own() ? mapcfg_rope_at(target) : NULL;
    if (rope == NULL) {
        mapcfg_say("Editor: put the mouse on a rope hole first (U makes one).");
        return;
    }
    rope->destination = mapcfg_next_own_map(rope->destination);
    mapcfg_write();
    char text[160];
    snprintf(text, sizeof(text), "Editor: this rope hole leads to MYMAP%02d now. Ctrl+U again: the next.", rope->destination - MAP_OWN_BASE);
    mapcfg_say(text);
}

} // namespace fallout
