#ifndef FALLOUT_GAME_COOPWORLD_H_
#define FALLOUT_GAME_COOPWORLD_H_

#include <stdint.h>

namespace fallout {

// Coop: the shared world's copy. The host saves its game quietly (WRLD01, see ls_world_save()) after a change
// of map, every few minutes and before it leaves, and sends that save to every friend in the background. A
// friend keeps the newest copy, so when the host goes away one of them can carry on hosting the same world.

// Wire message numbers (coopnet.cc's list, kept here with the code that uses them).
enum {
    COOP_MSG_WORLD_BEGIN = 83, // host -> client, a world copy starts (CoopWorldBegin)
    COOP_MSG_WORLD_CHUNK = 84, // host -> client, a piece of it (CoopWorldChunk header + data)
    COOP_MSG_WORLD_END = 85, // host -> client, all of it sent (CoopWorldEnd)
};

// Host, from the main game loop (a safe moment to save): makes a new copy when one is due.
void coopworld_main_tick();
// Host, every network tick: sends the copy on to the friends a little at a time.
void coopworld_host_tick();
// Host: make a new copy at the next safe moment (a map change, before leaving...).
void coopworld_request(const char* reason);
// Host: make a copy right now and send all of it before returning (leaving: the friends must have the
// latest world). False when it could not be made or sent.
bool coopworld_host_snapshot_and_flush(int timeoutMs);
// Client: one of the messages above arrived.
void coopworld_client_message(uint8_t type, const unsigned char* payload, int payloadLen);
// Client: a complete copy is on disk (its number, the host's game time when it was made).
bool coopworld_client_has_world();
int coopworld_client_world_id();
// A new session: forget the copy being sent or received (the one on disk stays).
void coopworld_reset();

} // namespace fallout

#endif /* FALLOUT_GAME_COOPWORLD_H_ */
