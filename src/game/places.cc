#include "game/places.h"
#include "game/coopcontent.h"
#include "game/gamemode.h"
#include "game/map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform_compat.h"
#include "plib/db/db.h"
#include "plib/gnw/debug.h"

namespace fallout {

#define PLACES_MAX 16
#define PLACES_FILE "EDITOR\\PLACES.TXT"

typedef struct Place {
    char map[16];
    int x;
    int y;
    char name[40];
} Place;

static Place places[PLACES_MAX];
static int places_total = 0;
static char places_pick_map[16];
static bool places_picking = false;

void places_load()
{
    places_total = 0;
    // Coop: a friend playing with the host's content reads the host's places.
    char placesPath[64];
    snprintf(placesPath, sizeof(placesPath), "%s\\PLACES.TXT", coopcontent_editor_dir());
    DB_FILE* stream = db_fopen(placesPath, "rt");
    if (stream == NULL) {
        return;
    }
    char line[160];
    while (places_total < PLACES_MAX && db_fgets(line, sizeof(line), stream) != NULL) {
        Place* place = &(places[places_total]);
        int used = 0;
        if (sscanf(line, "%15s %d %d %n", place->map, &(place->x), &(place->y), &used) < 3) {
            continue;
        }
        snprintf(place->name, sizeof(place->name), "%s", line + used);
        size_t length = strlen(place->name);
        while (length > 0 && (place->name[length - 1] == '\n' || place->name[length - 1] == '\r' || place->name[length - 1] == ' ')) {
            place->name[--length] = '\0';
        }
        if (length == 0) {
            snprintf(place->name, sizeof(place->name), "%s", place->map);
        }
        // Coop: your own places only in a playthrough with MY MAPS on (or in the editor); the mod's own always.
        if (!game_user_content() && !map_is_mod_own_name(place->map)) {
            continue;
        }
        places_total++;
    }
    db_fclose(stream);
}

static void places_save()
{
    DB_FILE* stream = db_fopen(PLACES_FILE, "wt");
    if (stream == NULL) {
        debug_printf("\nPlaces: could not write %s\n", PLACES_FILE);
        return;
    }
    for (int index = 0; index < places_total; index++) {
        db_fprintf(stream, "%s %d %d %s\n", places[index].map, places[index].x, places[index].y, places[index].name);
    }
    db_fclose(stream);
}

int places_count()
{
    return places_total;
}

int places_at(int worldX, int worldY)
{
    for (int index = 0; index < places_total; index++) {
        if (places[index].x / 50 == worldX / 50 && places[index].y / 50 == worldY / 50) {
            return index;
        }
    }
    return -1;
}

const char* places_map(int index)
{
    return places[index].map;
}

const char* places_name(int index)
{
    return places[index].name;
}

int places_x(int index)
{
    return places[index].x;
}

int places_y(int index)
{
    return places[index].y;
}

void places_pick_begin(const char* mapName)
{
    snprintf(places_pick_map, sizeof(places_pick_map), "%s", mapName);
    places_picking = true;
}

bool places_pick_active()
{
    return places_picking;
}

void places_pick_cancel()
{
    places_picking = false;
}

bool places_pick_take(int worldX, int worldY)
{
    if (!places_picking) {
        return false;
    }
    places_picking = false;
    places_load();

    // The square's middle; a map already placed moves, a square already taken by another map is given to this one.
    int x = worldX / 50 * 50 + 25;
    int y = worldY / 50 * 50 + 25;
    int index = -1;
    for (int other = 0; other < places_total; other++) {
        if (compat_stricmp(places[other].map, places_pick_map) == 0) {
            index = other;
        }
    }
    int taken = places_at(x, y);
    if (taken != -1 && taken != index) {
        // The last place moves into the freed slot.
        places_total--;
        places[taken] = places[places_total];
        if (index == places_total) {
            index = taken;
        }
    }
    if (index == -1) {
        index = places_total;
        if (places_total == PLACES_MAX) {
            return false;
        }
        snprintf(places[index].map, sizeof(places[index].map), "%s", places_pick_map);
        // Its name: the map's, without .MAP (the line in PLACES.TXT can be renamed).
        snprintf(places[index].name, sizeof(places[index].name), "%s", places_pick_map);
        char* dot = strchr(places[index].name, '.');
        if (dot != NULL) {
            *dot = '\0';
        }
        places_total++;
    }
    places[index].x = x;
    places[index].y = y;
    places_save();
    debug_printf("\nPlaces: %s at %d,%d\n", places[index].map, x, y);
    return true;
}

bool places_remove(const char* mapName)
{
    places_load();
    for (int index = 0; index < places_total; index++) {
        if (compat_stricmp(places[index].map, mapName) == 0) {
            places_total--;
            for (int next = index; next < places_total; next++) {
                places[next] = places[next + 1];
            }
            places_save();
            debug_printf("\nPlaces: %s taken off the world map\n", mapName);
            return true;
        }
    }
    return false;
}

} // namespace fallout
