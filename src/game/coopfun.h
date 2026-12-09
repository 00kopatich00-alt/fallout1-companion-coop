#ifndef FALLOUT_GAME_COOPFUN_H_
#define FALLOUT_GAME_COOPFUN_H_

#include "game/object_types.h"

namespace fallout {

// Coop: things to do together in Junktown (Fallout Fixt, played in co-op; the host runs them).
//   BOXING  two players step into the boxing ring by Gizmo's casino with empty hands: a match is announced, the
//           others get a panel to bet 25 caps on either fighter, then the two fight with fists. The first one down
//           loses (knocked out, not killed), so does one who takes up a weapon or leaves the ring. The bets on the
//           winner share the pot.
//   CASINO  a player uses a craps or roulette table in Gizmo's casino with another player near: the others get a
//           panel to play for 25 caps each. Craps: the challenger shoots (Gambling counts, as at the casino's own
//           table); roulette: the challenger is red, the other black, zero goes to the house. The winner takes 50.
// Away from these places (or alone) the tables and the ring are what they always were.

// A boxing match is being fought.
bool coopfun_box_on();
// `critter` is one of the two fighters of the match being fought.
bool coopfun_box_fighter(Object* critter);
// The match's fight is over (combat_should_end asks this during a match).
bool coopfun_box_combat_over();
// A player used something: true when it was a casino table taken over for a game with a friend.
bool coopfun_use(Object* user, Object* target);
// A player pressed a button of an offer panel (coopnet_offer): 0 the first, 1 the second.
void coopfun_answer(Object* who, int button);
// Every frame of the game loop (host).
void coopfun_tick();

} // namespace fallout

#endif /* FALLOUT_GAME_COOPFUN_H_ */
