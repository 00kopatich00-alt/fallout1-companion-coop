#include "game/coopserver.h"

#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "game/coopnet.h"
#include "game/coopworld.h"
#include "game/critter.h"
#include "game/game.h"
#include "game/loadsave.h"
#include "game/map.h"
#include "game/object.h"
#include "game/stat.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"

namespace fallout {

static bool server_active = false;
static char server_load[32] = "world";
static int server_port = 29999;
static unsigned int server_idle_ms = 600000;
static unsigned int server_empty_since = 0;
static bool server_had_friends = false;
static unsigned int server_last_report = 0;

void coopserver_parse_command_line(int argc, char** argv)
{
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--coop-server") == 0) {
            server_active = true;
        } else if (strncmp(argv[i], "--server-load=", 14) == 0) {
            snprintf(server_load, sizeof(server_load), "%s", argv[i] + 14);
        } else if (strncmp(argv[i], "--server-port=", 14) == 0) {
            server_port = atoi(argv[i] + 14);
        } else if (strncmp(argv[i], "--server-idle=", 14) == 0) {
            server_idle_ms = static_cast<unsigned int>(atoi(argv[i] + 14)) * 1000u;
        }
    }
    if (server_active) {
        // No sound card needed (and nothing to hear).
        SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    }
}

bool coopserver_active()
{
    return server_active;
}

bool coopserver_load_world()
{
    int rc;
    if (strcmp(server_load, "world") == 0) {
        rc = ls_world_load();
    } else {
        rc = ls_test_quick(atoi(server_load) - 1, true);
    }
    debug_printf("\nCoop-server: loading %s: %s\n", server_load, rc == 1 ? "ok" : "failed");
    return rc == 1;
}

void coopserver_start_hosting()
{
    coopnet_start_host(server_port);
    server_empty_since = get_time();
    debug_printf("\nCoop-server: ready, hosting on port %d (map %s)\n", server_port, map_data.name);
}

static Object* coopserver_first_friend()
{
    for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
        Object* body = coopnet_get_companion_slot(slot);
        if (body != NULL && coopnet_world_slot_ready(slot) && body->tile != -1) {
            return body;
        }
    }
    return NULL;
}

static bool coopserver_exit_grid_at(int tile, int elevation)
{
    for (Object* o = obj_find_first_at(elevation); o != NULL; o = obj_find_next_at()) {
        if (o->tile == tile && o->pid >= 0x5000010 && o->pid <= 0x5000017) {
            return true;
        }
    }
    return false;
}

void coopserver_tick()
{
    if (!server_active || obj_dude == NULL || coopnet_get_role() != CoopRole::Host) {
        return;
    }

    // The observer: invisible, in nobody's way, never hurt.
    if ((obj_dude->flags & OBJECT_HIDDEN) == 0) {
        Rect rect;
        obj_turn_off(obj_dude, &rect);
    }
    obj_dude->flags |= OBJECT_NO_BLOCK;
    int maxHp = stat_level(obj_dude, STAT_MAXIMUM_HIT_POINTS);
    if (obj_dude->data.critter.hp < maxHp) {
        obj_dude->data.critter.hp = maxHp;
    }

    // Beside the first friend: NPC scripts measure "the player's" distance all the time, so the observer stands
    // where the friends are (never on an exit grid: that would take everybody away).
    Object* leader = coopserver_first_friend();
    if (leader != NULL && (leader->tile != obj_dude->tile || leader->elevation != obj_dude->elevation)
        && !coopserver_exit_grid_at(leader->tile, leader->elevation)) {
        Rect rect;
        obj_move_to_tile(obj_dude, leader->tile, leader->elevation, &rect);
    }

    // Wanted only while somebody plays: empty for the idle time -> save the world and stop.
    unsigned int now = get_time();
    if (leader != NULL) {
        server_empty_since = 0;
        server_had_friends = true;
    } else if (server_empty_since == 0) {
        server_empty_since = now;
        debug_printf("\nCoop-server: nobody is connected; closing in %u s unless somebody joins\n", server_idle_ms / 1000);
    } else if (now - server_empty_since >= server_idle_ms) {
        debug_printf("\nCoop-server: empty for %u s: saving the world and closing\n", server_idle_ms / 1000);
        ls_world_save();
        game_user_wants_to_quit = 2;
    }
    if (now - server_last_report > 60000) {
        server_last_report = now;
        debug_printf("\nCoop-server: map %s, %s\n", map_data.name, leader != NULL ? "friends playing" : "empty");
    }
}

bool coopserver_protects(Object* critter)
{
    return server_active && critter != NULL && critter == obj_dude && (obj_dude->flags & OBJECT_HIDDEN) != 0;
}

} // namespace fallout
