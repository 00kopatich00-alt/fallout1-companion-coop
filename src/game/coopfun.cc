#include "game/coopfun.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <utility>
#include <vector>

#include "game/combat.h"
#include "game/combat_defs.h"
#include "game/coopfun_text.h"
#include "game/coopnet.h"
#include "game/critter.h"
#include "game/game.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/map.h"
#include "game/object.h"
#include "game/roll.h"
#include "game/scripts.h"
#include "game/skill.h"
#include "game/skill_defs.h"
#include "game/tile.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"

namespace fallout {

static const int kFunStake = 25; // a bet, a game: as Gustofer's bets on Saul's fights
static const int kBoxTeamA = 1002;
static const int kBoxTeamB = 1003;
static const int kCasinoTableScript = 156; // the gambling tables in Gizmo's casino (an empty script in Fixt)
static const unsigned int kBoxCountdownMs = 15000;
static const unsigned int kGameLineMs = 1600;

// ---- players and places -----------------------------------------------------------------------------------------

// The players on this map: the host's character, then each friend's.
static int fun_players(Object** out)
{
    int count = 0;
    if (obj_dude == NULL) {
        return 0;
    }
    out[count++] = obj_dude;
    for (int seat = 0; seat < COOP_MAX_FRIENDS; seat++) {
        Object* body = coopnet_host_seat_character(seat);
        if (body != NULL && body->tile != -1 && body->elevation == obj_dude->elevation) {
            out[count++] = body;
        }
    }
    return count;
}

// `critter` is still one of the players (a friend who left is gone: never touch a stale pointer).
static bool fun_is_player(Object* critter)
{
    if (critter == NULL) {
        return false;
    }
    Object* players[1 + COOP_MAX_FRIENDS];
    int count = fun_players(players);
    for (int index = 0; index < count; index++) {
        if (players[index] == critter) {
            return true;
        }
    }
    return false;
}

static bool fun_active()
{
    if (!game_fixt_version || coopnet_get_role() != CoopRole::Host || obj_dude == NULL) {
        return false;
    }
    Object* players[1 + COOP_MAX_FRIENDS];
    return fun_players(players) >= 2;
}

// Gizmo's casino and the boxing ring beside it (JUNKCSNO).
static bool fun_casino_map()
{
    const char* want = "junkcsno";
    for (int index = 0; want[index] != '\0'; index++) {
        if (tolower(static_cast<unsigned char>(map_data.name[index])) != want[index]) {
            return false;
        }
    }
    return true;
}

// Inside the ropes: the fence runs along x 87 / 99 and y 69 / 82 of the casino map.
static bool fun_in_ring(Object* critter)
{
    if (critter == NULL || critter->tile < 0 || critter->elevation != 0) {
        return false;
    }
    int x = critter->tile % 200;
    int y = critter->tile / 200;
    return x >= 88 && x <= 98 && y >= 70 && y <= 81;
}

static bool fun_standing(Object* critter)
{
    return !critter_is_dead(critter) && !coopnet_is_downed(critter)
        && (critter->data.critter.combat.results & DAM_KNOCKED_OUT) == 0;
}

static bool fun_armed(Object* critter)
{
    Object* hands[2] = { inven_right_hand(critter), inven_left_hand(critter) };
    for (Object* item : hands) {
        if (item != NULL && item_get_type(item) == ITEM_TYPE_WEAPON) {
            return true;
        }
    }
    return false;
}

static const char* fun_name(Object* critter)
{
    const char* name = critter != NULL ? critter_name(critter) : NULL;
    return name != NULL ? name : "?";
}

// A line for everybody, each player reading it in their own game's language.
template <typename... Args>
static void fun_say(const char* english, const char* russian, Args... args)
{
    char en[200];
    char ru[200];
    snprintf(en, sizeof(en), english, args...);
    snprintf(ru, sizeof(ru), russian, args...);
    coopnet_say_all2(en, ru);
}

#define FT(key) FT_##key##_EN, FT_##key##_RU

// ---- offer panels -----------------------------------------------------------------------------------------------

enum {
    OFFER_BET = 1,
    OFFER_GAME = 2,
};

struct FunPending {
    Object* who;
    int kind;
};

static std::vector<FunPending> fun_pending;

static int fun_take_pending(Object* who)
{
    for (size_t index = 0; index < fun_pending.size(); index++) {
        if (fun_pending[index].who == who) {
            int kind = fun_pending[index].kind;
            fun_pending.erase(fun_pending.begin() + index);
            return kind;
        }
    }
    return 0;
}

static bool fun_any_pending(int kind)
{
    for (const FunPending& pending : fun_pending) {
        if (pending.kind == kind) {
            return true;
        }
    }
    return false;
}

static void fun_offer(Object* who, int kind, const CoopOfferText& text, int seconds)
{
    fun_take_pending(who);
    coopnet_offer(who, text, seconds);
    fun_pending.push_back({ who, kind });
}

static void fun_close_offers(int kind)
{
    for (size_t index = 0; index < fun_pending.size();) {
        if (fun_pending[index].kind == kind) {
            if (fun_is_player(fun_pending[index].who)) {
                coopnet_offer_close(fun_pending[index].who);
            }
            fun_pending.erase(fun_pending.begin() + index);
        } else {
            index++;
        }
    }
}

// ---- BOXING -----------------------------------------------------------------------------------------------------

enum {
    BOX_IDLE,
    BOX_COUNTDOWN,
    BOX_STARTING,
    BOX_FIGHT,
    BOX_REST,
};

enum {
    BOX_BY_KNOCKOUT,
    BOX_BY_WEAPON,
    BOX_BY_RING,
};

struct FunBet {
    Object* who;
    int on; // 0 / 1: the fighter
};

static int box_state = BOX_IDLE;
static Object* box_fighter[2] = { NULL, NULL };
static int box_team_before[2] = { 0, 0 };
static unsigned int box_at = 0;
static unsigned int box_pair_since = 0;
static unsigned int box_said_at = 0;
static bool box_said_ever = false;
static int box_winner = -1;
static int box_reason = BOX_BY_KNOCKOUT;
static bool box_seen_combat = false;
static bool box_need_step_out = false; // the same two start again only after one stepped out of the ring
static std::vector<FunBet> box_bets;

bool coopfun_box_on()
{
    return box_state == BOX_STARTING || box_state == BOX_FIGHT;
}

bool coopfun_box_fighter(Object* critter)
{
    return coopfun_box_on() && critter != NULL && (critter == box_fighter[0] || critter == box_fighter[1]);
}

// Settles who won, the first time it is clear: down, armed, out of the ring (or gone from the game).
static void box_check_result()
{
    if (box_winner >= 0) {
        return;
    }
    for (int index = 0; index < 2; index++) {
        Object* fighter = box_fighter[index];
        if (!fun_is_player(fighter) || !fun_standing(fighter)) {
            box_winner = 1 - index;
            box_reason = fun_is_player(fighter) ? BOX_BY_KNOCKOUT : BOX_BY_RING;
            return;
        }
    }
    for (int index = 0; index < 2; index++) {
        if (fun_armed(box_fighter[index])) {
            box_winner = 1 - index;
            box_reason = BOX_BY_WEAPON;
            return;
        }
    }
    for (int index = 0; index < 2; index++) {
        if (!fun_in_ring(box_fighter[index])) {
            box_winner = 1 - index;
            box_reason = BOX_BY_RING;
            return;
        }
    }
}

bool coopfun_box_combat_over()
{
    box_seen_combat = true;
    box_check_result();
    return box_winner >= 0;
}

static void box_refund()
{
    for (const FunBet& bet : box_bets) {
        if (fun_is_player(bet.who)) {
            item_caps_adjust(bet.who, kFunStake);
        }
    }
    box_bets.clear();
}

static void box_restore_teams()
{
    for (int index = 0; index < 2; index++) {
        if (fun_is_player(box_fighter[index])) {
            box_fighter[index]->data.critter.combat.team = box_team_before[index];
            box_fighter[index]->data.critter.combat.whoHitMe = NULL;
        }
    }
}

static void box_cancel(unsigned int now)
{
    fun_close_offers(OFFER_BET);
    box_refund();
    fun_say(FT(BOX_OFF));
    debug_printf("\nCoop-box: the match is off\n");
    box_state = BOX_REST;
    box_at = now + 4000;
    box_need_step_out = true;
}

static void box_announce(unsigned int now)
{
    box_bets.clear();
    box_winner = -1;
    fun_say(FT(BOX_ANNOUNCE), fun_name(box_fighter[0]), fun_name(box_fighter[1]), static_cast<int>(kBoxCountdownMs / 1000));
    Object* players[1 + COOP_MAX_FRIENDS];
    int count = fun_players(players);
    char en[120];
    char ru[160];
    snprintf(en, sizeof(en), FT_BOX_BET_ASK_EN, fun_name(box_fighter[0]), fun_name(box_fighter[1]));
    snprintf(ru, sizeof(ru), FT_BOX_BET_ASK_RU, fun_name(box_fighter[0]), fun_name(box_fighter[1]));
    CoopOfferText text = { FT(BET_TITLE), en, ru, fun_name(box_fighter[0]), fun_name(box_fighter[0]),
        fun_name(box_fighter[1]), fun_name(box_fighter[1]) };
    for (int index = 0; index < count; index++) {
        if (players[index] != box_fighter[0] && players[index] != box_fighter[1]) {
            fun_offer(players[index], OFFER_BET, text, static_cast<int>(kBoxCountdownMs / 1000) - 1);
        }
    }
    debug_printf("\nCoop-box: %s against %s announced\n", fun_name(box_fighter[0]), fun_name(box_fighter[1]));
    box_state = BOX_COUNTDOWN;
    box_at = now + kBoxCountdownMs;
}

static void box_begin_fight(unsigned int now)
{
    fun_close_offers(OFFER_BET);
    for (int index = 0; index < 2; index++) {
        Object* fighter = box_fighter[index];
        box_team_before[index] = fighter->data.critter.combat.team;
    }
    // The host's own character keeps its team (the player's side); the other fighter is against it.
    if (box_fighter[0] == obj_dude || box_fighter[1] == obj_dude) {
        Object* other = box_fighter[0] == obj_dude ? box_fighter[1] : box_fighter[0];
        other->data.critter.combat.team = kBoxTeamB;
    } else {
        box_fighter[0]->data.critter.combat.team = kBoxTeamA;
        box_fighter[1]->data.critter.combat.team = kBoxTeamB;
    }
    box_fighter[0]->data.critter.combat.whoHitMe = box_fighter[1];
    box_fighter[1]->data.critter.combat.whoHitMe = box_fighter[0];
    box_winner = -1;
    box_seen_combat = false;
    fun_say(FT(BOX_FIGHT));
    box_state = BOX_STARTING;
    box_at = now + 5000;
    STRUCT_664980 attack;
    memset(&attack, 0, sizeof(attack));
    attack.attacker = box_fighter[1];
    attack.defender = box_fighter[0];
    scripts_request_combat(&attack);
    debug_printf("\nCoop-box: the fight is asked for\n");
}

static void box_finish(unsigned int now)
{
    box_restore_teams();
    box_check_result();
    if (box_winner < 0) {
        fun_say(FT(BOX_DRAW));
        box_refund();
        debug_printf("\nCoop-box: no winner\n");
    } else {
        Object* winner = box_fighter[box_winner];
        Object* loser = box_fighter[1 - box_winner];
        const char* winnerName = fun_name(winner);
        const char* loserName = fun_is_player(loser) ? fun_name(loser) : "?";
        if (box_reason == BOX_BY_WEAPON) {
            fun_say(FT(BOX_DQ_WEAPON), loserName, winnerName);
        } else if (box_reason == BOX_BY_RING) {
            fun_say(FT(BOX_DQ_RING), loserName, winnerName);
        } else {
            fun_say(FT(BOX_KO), winnerName, loserName, winnerName);
        }
        debug_printf("\nCoop-box: %s wins (reason %d), %d bet(s)\n", winnerName, box_reason, static_cast<int>(box_bets.size()));
        int pot = static_cast<int>(box_bets.size()) * kFunStake;
        int winners = 0;
        for (const FunBet& bet : box_bets) {
            winners += bet.on == box_winner ? 1 : 0;
        }
        if (box_bets.empty()) {
            // nothing to settle
        } else if (winners == 0) {
            fun_say(FT(BOX_NO_WINNERS), winnerName);
            box_refund();
        } else {
            int share = pot / winners;
            for (const FunBet& bet : box_bets) {
                if (bet.on == box_winner && fun_is_player(bet.who)) {
                    item_caps_adjust(bet.who, share);
                    fun_say(FT(BOX_PAID), fun_name(bet.who), share);
                    debug_printf("\nCoop-box: %s wins %d caps on the bet\n", fun_name(bet.who), share);
                }
            }
            box_bets.clear();
        }
    }
    box_state = BOX_REST;
    box_at = now + 6000;
    box_need_step_out = true;
}

static void box_bet(Object* who, int on)
{
    if (box_state != BOX_COUNTDOWN || on < 0 || on > 1 || who == box_fighter[0] || who == box_fighter[1]) {
        return;
    }
    for (const FunBet& bet : box_bets) {
        if (bet.who == who) {
            return;
        }
    }
    if (item_caps_total(who) < kFunStake) {
        fun_say(FT(NO_CAPS), fun_name(who));
        return;
    }
    item_caps_adjust(who, -kFunStake);
    box_bets.push_back({ who, on });
    fun_say(FT(BOX_BET_TAKEN), fun_name(who), fun_name(box_fighter[on]));
    debug_printf("\nCoop-box: %s bets on %s\n", fun_name(who), fun_name(box_fighter[on]));
}

static void box_tick(unsigned int now)
{
    switch (box_state) {
    case BOX_IDLE: {
        if (!fun_casino_map() || isInCombat()) {
            box_fighter[0] = box_fighter[1] = NULL;
            return;
        }
        Object* players[1 + COOP_MAX_FRIENDS];
        int count = fun_players(players);
        Object* inside[1 + COOP_MAX_FRIENDS];
        int inRing = 0;
        for (int index = 0; index < count; index++) {
            if (fun_in_ring(players[index]) && fun_standing(players[index])) {
                inside[inRing++] = players[index];
            }
        }
        if (box_need_step_out) {
            // The last two fought: a new match once one of them is out of the ring.
            bool bothIn = fun_is_player(box_fighter[0]) && fun_is_player(box_fighter[1])
                && fun_in_ring(box_fighter[0]) && fun_in_ring(box_fighter[1]);
            if (bothIn) {
                return;
            }
            box_need_step_out = false;
            box_fighter[0] = box_fighter[1] = NULL;
        }
        if (inRing > 2) {
            if (!box_said_ever || now - box_said_at > 15000) {
                box_said_ever = true;
                box_said_at = now;
                fun_say(FT(BOX_TWO_ONLY));
            }
            box_fighter[0] = box_fighter[1] = NULL;
            return;
        }
        if (inRing < 2) {
            box_fighter[0] = box_fighter[1] = NULL;
            return;
        }
        bool samePair = (inside[0] == box_fighter[0] && inside[1] == box_fighter[1])
            || (inside[0] == box_fighter[1] && inside[1] == box_fighter[0]);
        if (!samePair) {
            box_fighter[0] = inside[0];
            box_fighter[1] = inside[1];
            box_pair_since = now;
            return;
        }
        if (now - box_pair_since < 2000) {
            return;
        }
        for (int index = 0; index < 2; index++) {
            if (fun_armed(box_fighter[index])) {
                if (!box_said_ever || now - box_said_at > 15000) {
                    box_said_ever = true;
                    box_said_at = now;
                    fun_say(FT(BOX_FISTS), fun_name(box_fighter[index]));
                }
                return;
            }
        }
        box_announce(now);
        break;
    }
    case BOX_COUNTDOWN:
        for (int index = 0; index < 2; index++) {
            Object* fighter = box_fighter[index];
            if (!fun_is_player(fighter) || !fun_in_ring(fighter) || !fun_standing(fighter) || isInCombat()) {
                box_cancel(now);
                return;
            }
        }
        if (now >= box_at) {
            for (int index = 0; index < 2; index++) {
                if (fun_armed(box_fighter[index])) {
                    fun_say(FT(BOX_FISTS), fun_name(box_fighter[index]));
                    box_cancel(now);
                    return;
                }
            }
            box_begin_fight(now);
        }
        break;
    case BOX_STARTING:
        if (isInCombat() || box_seen_combat) {
            box_state = BOX_FIGHT;
            debug_printf("\nCoop-box: the fight is on\n");
            if (!isInCombat()) {
                box_finish(now); // (the fight ran inside the game loop's own call and is over already)
            }
        } else if (now >= box_at) {
            debug_printf("\nCoop-box: the fight never started\n");
            box_restore_teams();
            box_cancel(now);
        }
        break;
    case BOX_FIGHT:
        if (!isInCombat()) {
            box_finish(now);
        }
        break;
    case BOX_REST:
        if (now >= box_at) {
            box_state = BOX_IDLE;
        }
        break;
    }
}

// ---- CASINO -----------------------------------------------------------------------------------------------------

enum {
    GAME_IDLE,
    GAME_ASKING,
    GAME_PLAYING,
};

static int casino_state = GAME_IDLE;
static bool game_roulette = false;
static Object* game_challenger = NULL;
static Object* game_opponent = NULL;
static Object* game_winner = NULL;
static unsigned int game_at = 0;
static std::vector<std::pair<std::string, std::string>> game_lines;
static size_t game_line_next = 0;

template <typename... Args>
static void game_line(const char* english, const char* russian, Args... args)
{
    char en[200];
    char ru[200];
    snprintf(en, sizeof(en), english, args...);
    snprintf(ru, sizeof(ru), russian, args...);
    game_lines.push_back({ en, ru });
}

// Craps by the casino's own table rules: the shooter's Gambling roll can decide it outright (a critical), else a
// 7 or 11 wins, 2, 3 or 12 loses, any other number is the point -- rolled again before a 7 it wins.
static void game_play_craps()
{
    Object* shooter = game_challenger;
    Object* other = game_opponent;
    const char* name = fun_name(shooter);
    int howMuch = 0;
    int roll = skill_result(shooter, SKILL_GAMBLING, roll_random(1, 20) - roll_random(5, 15), &howMuch);
    if (roll == ROLL_CRITICAL_SUCCESS) {
        game_line(FT(CRAPS_LUCKY), name);
        game_winner = shooter;
        return;
    }
    if (roll == ROLL_CRITICAL_FAILURE) {
        game_line(FT(CRAPS_SNAKE), name);
        game_winner = other;
        return;
    }
    int d1 = roll_random(1, 6);
    int d2 = roll_random(1, 6);
    int sum = d1 + d2;
    game_line(FT(CRAPS_ROLL), name, d1, d2, sum);
    if (sum == 7 || sum == 11) {
        game_line(FT(CRAPS_NATURAL), name);
        game_winner = shooter;
        return;
    }
    if (sum == 2 || sum == 3 || sum == 12) {
        game_line(FT(CRAPS_CRAPS), name);
        game_winner = other;
        return;
    }
    int point = sum;
    game_line(FT(CRAPS_POINT), point, name);
    for (int tries = 0; tries < 60; tries++) {
        d1 = roll_random(1, 6);
        d2 = roll_random(1, 6);
        sum = d1 + d2;
        game_line(FT(CRAPS_ROLL), name, d1, d2, sum);
        if (sum == point) {
            game_line(FT(CRAPS_MADE), name);
            game_winner = shooter;
            return;
        }
        if (sum == 7) {
            game_line(FT(CRAPS_SEVEN), name);
            game_winner = other;
            return;
        }
    }
    game_winner = NULL; // (never: sixty rolls without a 7 or the point)
}

// Roulette: the challenger is red, the other black; zero goes to the house.
static void game_play_roulette()
{
    static const int kRed[] = { 1, 3, 5, 7, 9, 12, 14, 16, 18, 19, 21, 23, 25, 27, 30, 32, 34, 36 };
    int number = roll_random(0, 36);
    bool red = false;
    for (int value : kRed) {
        red = red || value == number;
    }
    const char* colorEn = number == 0 ? FT_ZERO_EN : (red ? FT_RED_EN : FT_BLACK_EN);
    const char* colorRu = number == 0 ? FT_ZERO_RU : (red ? FT_RED_RU : FT_BLACK_RU);
    char en[200];
    char ru[200];
    snprintf(en, sizeof(en), FT_ROULETTE_SPIN_EN, number, colorEn);
    snprintf(ru, sizeof(ru), FT_ROULETTE_SPIN_RU, number, colorRu);
    game_lines.push_back({ en, ru });
    if (number == 0) {
        game_line(FT(ROULETTE_ZERO));
        game_winner = NULL;
    } else {
        game_winner = red ? game_challenger : game_opponent;
    }
}

static void game_start(Object* opponent, unsigned int now)
{
    fun_close_offers(OFFER_GAME);
    game_opponent = opponent;
    item_caps_adjust(game_challenger, -kFunStake);
    item_caps_adjust(game_opponent, -kFunStake);
    fun_say(FT(GAME_TAKEN), fun_name(opponent));
    game_lines.clear();
    game_line_next = 0;
    game_winner = NULL;
    if (game_roulette) {
        game_play_roulette();
    } else {
        game_play_craps();
    }
    if (game_winner != NULL) {
        Object* loser = game_winner == game_challenger ? game_opponent : game_challenger;
        game_line(FT(GAME_WON), fun_name(game_winner), fun_name(loser));
    }
    debug_printf("\nCoop-casino: %s against %s (%s), %d line(s), winner %s\n", fun_name(game_challenger), fun_name(opponent),
        game_roulette ? "roulette" : "craps", static_cast<int>(game_lines.size()), game_winner != NULL ? fun_name(game_winner) : "the house");
    casino_state = GAME_PLAYING;
    game_at = now + kGameLineMs;
}

static void game_reply(Object* who, int button, unsigned int now)
{
    if (casino_state != GAME_ASKING) {
        return;
    }
    if (button == 0) {
        if (!fun_is_player(game_challenger) || item_caps_total(game_challenger) < kFunStake) {
            fun_say(FT(NO_CAPS), fun_name(game_challenger));
            fun_close_offers(OFFER_GAME);
            casino_state = GAME_IDLE;
            return;
        }
        if (item_caps_total(who) < kFunStake) {
            fun_say(FT(NO_CAPS), fun_name(who));
        } else {
            game_start(who, now);
            return;
        }
    }
    if (!fun_any_pending(OFFER_GAME)) {
        fun_say(FT(GAME_NOBODY), fun_name(game_challenger));
        casino_state = GAME_IDLE;
    }
}

bool coopfun_use(Object* user, Object* target)
{
    if (!fun_active() || !fun_casino_map() || user == NULL || target == NULL || FID_TYPE(target->fid) != OBJ_TYPE_SCENERY
        || target->sid == -1 || !fun_is_player(user)) {
        return false;
    }
    Script* script = NULL;
    if (scr_ptr(target->sid, &script) == -1 || script == NULL || script->scr_script_idx != kCasinoTableScript) {
        return false;
    }
    int index = target->pid & 0xFFFFFF;
    bool craps = index >= 451 && index <= 460;
    bool roulette = index >= 546 && index <= 550;
    if (!craps && !roulette) {
        return false;
    }
    Object* players[1 + COOP_MAX_FRIENDS];
    int count = fun_players(players);
    Object* near[1 + COOP_MAX_FRIENDS];
    int nearCount = 0;
    for (int i = 0; i < count; i++) {
        Object* other = players[i];
        if (other != user && fun_standing(other) && !coopfun_box_fighter(other) && tile_dist(other->tile, user->tile) <= 6) {
            near[nearCount++] = other;
        }
    }
    if (nearCount == 0 || isInCombat()) {
        return false; // alone at the table: as it always was
    }
    if (casino_state != GAME_IDLE) {
        fun_say(FT(GAME_BUSY));
        return true;
    }
    if (item_caps_total(user) < kFunStake) {
        fun_say(FT(NO_CAPS), fun_name(user));
        return true;
    }
    game_roulette = roulette;
    game_challenger = user;
    game_opponent = NULL;
    char en[120];
    char ru[160];
    if (roulette) {
        snprintf(en, sizeof(en), FT_ROULETTE_ASK_EN, fun_name(user), fun_name(user));
        snprintf(ru, sizeof(ru), FT_ROULETTE_ASK_RU, fun_name(user), fun_name(user));
    } else {
        snprintf(en, sizeof(en), FT_CRAPS_ASK_EN, fun_name(user));
        snprintf(ru, sizeof(ru), FT_CRAPS_ASK_RU, fun_name(user));
    }
    CoopOfferText text = { roulette ? FT_ROULETTE_TITLE_EN : FT_CRAPS_TITLE_EN, roulette ? FT_ROULETTE_TITLE_RU : FT_CRAPS_TITLE_RU,
        en, ru, FT(YES), FT(NO) };
    for (int i = 0; i < nearCount; i++) {
        fun_offer(near[i], OFFER_GAME, text, 20);
    }
    fun_say(FT(GAME_WAIT), fun_name(user));
    debug_printf("\nCoop-casino: %s calls %d player(s) to %s\n", fun_name(user), nearCount, roulette ? "roulette" : "craps");
    casino_state = GAME_ASKING;
    game_at = get_time() + 20000;
    return true;
}

static void game_tick(unsigned int now)
{
    switch (casino_state) {
    case GAME_ASKING:
        if (now >= game_at || !fun_is_player(game_challenger)) {
            fun_close_offers(OFFER_GAME);
            fun_say(FT(GAME_NOBODY), fun_is_player(game_challenger) ? fun_name(game_challenger) : "?");
            casino_state = GAME_IDLE;
        }
        break;
    case GAME_PLAYING:
        if (now < game_at) {
            break;
        }
        if (game_line_next < game_lines.size()) {
            coopnet_say_all2(game_lines[game_line_next].first.c_str(), game_lines[game_line_next].second.c_str());
            game_line_next++;
            game_at = now + kGameLineMs;
            break;
        }
        if (game_winner != NULL && fun_is_player(game_winner)) {
            item_caps_adjust(game_winner, 2 * kFunStake);
        }
        casino_state = GAME_IDLE;
        break;
    }
}

// ---- both -------------------------------------------------------------------------------------------------------

void coopfun_answer(Object* who, int button)
{
    if (who == NULL) {
        return;
    }
    int kind = fun_take_pending(who);
    debug_printf("\nCoop-fun: %s pressed %d (offer %d)\n", fun_name(who), button, kind);
    if (kind == OFFER_BET) {
        box_bet(who, button);
    } else if (kind == OFFER_GAME) {
        game_reply(who, button, get_time());
    }
}

void coopfun_tick()
{
    if (!fun_active()) {
        if (box_state != BOX_IDLE || casino_state != GAME_IDLE || !fun_pending.empty()) {
            // Alone again (the friends left) or not the host: everything stops, stakes go back where they can.
            if (coopfun_box_on()) {
                box_restore_teams();
            }
            box_refund();
            if (casino_state == GAME_PLAYING) {
                // The game stopped before its end: both stakes go back.
                Object* both[2] = { game_challenger, game_opponent };
                for (Object* player : both) {
                    if (fun_is_player(player)) {
                        item_caps_adjust(player, kFunStake);
                    }
                }
            }
            fun_pending.clear();
            box_state = BOX_IDLE;
            casino_state = GAME_IDLE;
            box_fighter[0] = box_fighter[1] = NULL;
        }
        return;
    }
    unsigned int now = get_time();
    box_tick(now);
    game_tick(now);
}

} // namespace fallout
