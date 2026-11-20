#ifndef FALLOUT_GAME_COOPCONTENT_H_
#define FALLOUT_GAME_COOPCONTENT_H_

#include <stdint.h>

namespace fallout {

// Coop: the host's own content (map editor: its maps, its edited copies of game maps, places, characters) for the
// friends. A host playing with MY MAPS on sends its whole editor folder (half a megabyte or so) to every friend
// once per session; a friend keeps it apart from its own (DATA\EDITOR_HOST) and plays the session with it, so it
// needs nothing installed and its own maps are never touched.

enum {
    COOP_MSG_CONTENT_BEGIN = 88, // host -> client, the host's editor folder starts (CoopContentBegin)
    COOP_MSG_CONTENT_CHUNK = 89, // host -> client, a piece of it (CoopContentChunk header + data)
    COOP_MSG_CONTENT_END = 90, // host -> client, all of it sent
};

// Host, every network tick: sends the folder on to the friends who lack it.
void coopcontent_host_tick();
// Client: one of the messages above arrived.
void coopcontent_client_message(uint8_t type, const unsigned char* payload, int payloadLen);
// This game plays with a host's content (a friend that received it -- or took over hosting with it).
bool coopcontent_active();
// The folder the game reads its own content from: "EDITOR", or "EDITOR_HOST" while playing with a host's.
const char* coopcontent_editor_dir();
// A session ended (or a new one starts): a friend goes back to its own content.
void coopcontent_reset();

} // namespace fallout

#endif /* FALLOUT_GAME_COOPCONTENT_H_ */
