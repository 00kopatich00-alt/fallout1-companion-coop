#ifndef FALLOUT_GAME_COOPNET_LAN_H_
#define FALLOUT_GAME_COOPNET_LAN_H_

namespace fallout {

// Coop: joining without Radmin or router settings.
// - UPnP: while hosting, the router is asked (in the background) to open the game's port, and the internet
//   address friends elsewhere type in is found out.
// - LAN: a host says "here I am" on the home network every 2 seconds; the join page lists those games.

// Host: started / stopped with hosting. The tick sends the LAN announcement.
void coopnet_lan_host_begin(int port);
void coopnet_lan_host_end();
void coopnet_lan_host_tick(const char* name, int freeSeats, int maxSeats);
// Host: a line about the router (port opened, internet address, or why not) once it is known; NULL otherwise.
// Each line is handed out once.
const char* coopnet_lan_take_message();
// The internet address found by UPnP ("" while unknown).
const char* coopnet_lan_external_ip();
// 0 asking the router (or not hosting), 1 the router opened the port, 2 it did not.
int coopnet_lan_upnp_state();

// Join page: listens for hosts (call every frame while the page is open), and the games heard lately.
typedef struct CoopLanGame {
    char ip[64];
    char name[32];
    int port;
    int freeSeats;
    int maxSeats;
} CoopLanGame;
void coopnet_lan_listen_tick();
void coopnet_lan_listen_stop();
int coopnet_lan_games(CoopLanGame* out, int max);

} // namespace fallout

#endif /* FALLOUT_GAME_COOPNET_LAN_H_ */
