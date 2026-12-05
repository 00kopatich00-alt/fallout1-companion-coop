#ifndef FALLOUT_GAME_COOPSERVER_H_
#define FALLOUT_GAME_COOPSERVER_H_

namespace fallout {

struct Object;

// Coop: a SERVER -- the game run with no window, no sound and nobody playing it, only hosting a world for
// friends who all join it the same way (nobody is "the host"). Started with --coop-server:
//   --server-load=world   the world copy (SAVEGAME\WRLD01), else --server-load=<slot number>
//   --server-port=<port>  (29999)
//   --server-idle=<s>     with nobody connected that long it saves the world and closes (600)
//   --server-adopt        the loaded game is a player's: that player's character goes to seat 1 (they join and
//                         play it), the observer keeps nothing
//   --server-saves=<dir>  the save folder (a test's SAVETEST)
// It runs only while it is wanted: when the last friend has been gone for the idle time it saves and stops. Its
// own character is an observer: invisible, never hurt, never in anyone's way, always beside the first friend.
void coopserver_parse_command_line(int argc, char** argv);
bool coopserver_active();
// Main menu reached: load the world and host it until the server stops. False when there was no world.
bool coopserver_load_world();
void coopserver_start_hosting();
// The main loop, every frame.
void coopserver_tick();
// Saves the server's world (WRLD01), keeping the copy before it (WRLD01_PREV). Not in combat nor while
// a friend's background conversation runs (false then: tried again later).
bool coopserver_save_world(const char* why);
// The save folder given with --server-saves, or NULL.
const char* coopserver_save_folder();
// A player's game: start a server on this PC for the world being played (saved first as the world copy) -- a
// hidden copy of the game -- and join it. False when it could not be started.
bool coopserver_spawn_for_this_world(int port);
// Main menu: the world a server of this PC saved (SAVEGAME\WRLD01) -- is there one, and a server for it again.
bool coopserver_world_exists();
bool coopserver_spawn_saved_world(int port);
// The observer (the server's own character): nothing hurts it.
bool coopserver_protects(Object* critter);

} // namespace fallout

#endif /* FALLOUT_GAME_COOPSERVER_H_ */
