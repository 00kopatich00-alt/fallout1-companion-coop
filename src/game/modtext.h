#ifndef FALLOUT_GAME_MODTEXT_H_
#define FALLOUT_GAME_MODTEXT_H_

namespace fallout {

// Coop: the mod's own text (its menus, the map editor, co-op, its messages) in the game's language. The game's
// own text comes from its .MSG files; the mod's is English in the code and, for Russian, MODTEXT_RU.TXT (next
// to the game, UTF-8, "English<TAB>Russian" per line, %d/%s for numbers and names) gives the translation.
// Returns the text itself when there is none.
const char* mod_text(const char* english);

} // namespace fallout

#endif /* FALLOUT_GAME_MODTEXT_H_ */
