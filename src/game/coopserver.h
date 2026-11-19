#ifndef FALLOUT_GAME_COOPSERVER_H_
#define FALLOUT_GAME_COOPSERVER_H_

namespace fallout {

struct Object;

// Coop: a SERVER -- the game run with no window, no sound and nobody playing it, only hosting a world for
// friends who all join it the same way (nobody is "the host"). Started with --coop-server:
//   --server-load=world   the world copy (SAVEGAME\WRLD01), else --server-load=<slot number>
//   --server-port=<port>  (29999)
//   --server-idle=<s>     with nobody connected that long it saves the world and closes (600)
// It runs only while it is wanted: when the last friend has been gone for the idle time it saves and stops. Its
// own character is an observer: invisible, never hurt, never in anyone's way, always beside the first friend.
void coopserver_parse_command_line(int argc, char** argv);
bool coopserver_active();
// Main menu reached: load the world and host it until the server stops. False when there was no world.
bool coopserver_load_world();
void coopserver_start_hosting();
// The main loop, every frame.
void coopserver_tick();
// The observer (the server's own character): nothing hurts it.
bool coopserver_protects(Object* critter);

} // namespace fallout

#endif /* FALLOUT_GAME_COOPSERVER_H_ */
