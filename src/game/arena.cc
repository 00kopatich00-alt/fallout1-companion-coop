#include "game/arena.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "game/anim.h"
#include "game/art.h"
#include "game/combat.h"
#include "game/combat_defs.h"
#include "game/coopnet.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/gamemode.h"
#include "game/gconfig.h"
#include "game/intface.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/object.h"
#include "game/proto.h"
#include "game/scripts.h"
#include "game/stat.h"
#include "game/tile.h"
#include "platform_compat.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"

namespace fallout {

// The bot: a raider (critters 75); both sides get the same kit.
static const int kBotPid = 0x01000000 | 75;
static const int kLeatherArmorPid = 1;
static const int kPistolPid = 8;
static const int kJhpPid = 29;
static const int kStimpakPid = 40;
// The bot's side: anybody's but the player's.
static const int kBotTeam = 1000;
// TEAM FIGHT: team B's side (team A shares the host's).
static const int kPvpTeamB = 1001;

char arena_map_name[] = "DESERT1.MAP";

static int arena_mode_value = ARENA_NONE;
static Object* arena_bot = NULL;
static unsigned int arena_next_bot_at = 0;
static bool arena_next_bot_pending = false;
static int arena_wins = 0;
static bool arena_pvp_on = false; // TEAM FIGHT (the host plays it with friends)
static bool arena_koth_on = false; // ... as KING OF THE HILL

static bool arena_russian()
{
    char* language = NULL;
    return config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language)
        && language != NULL && compat_stricmp(language, "russian") == 0;
}

static void arena_say(const char* english, const char* russian)
{
    char text[200];
    snprintf(text, sizeof(text), "%s", arena_russian() ? russian : english);
    display_print(text);
}

int arena_mode()
{
    return arena_mode_value;
}

bool arena_ctb_active()
{
    // The arena: alone. The game mode: alone or hosting (the friends' games only mirror the host's fight).
    return (arena_mode_value == ARENA_CTB && (coopnet_get_role() == CoopRole::None || (arena_pvp_on && coopnet_get_role() == CoopRole::Host)))
        || (arena_mode_value == ARENA_NONE && game_mode_ctb() && coopnet_get_role() != CoopRole::Client);
}

int combat_speed_setting()
{
    if (arena_mode_value == ARENA_TURBO) {
        return 100;
    }
    int combatSpeed = 0;
    config_get_value(&game_config, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_SPEED_KEY, &combatSpeed);
    return combatSpeed;
}

void arena_begin(int mode, bool pvp, bool koth)
{
    arena_mode_value = mode;
    arena_pvp_on = pvp;
    arena_koth_on = pvp && koth;
    arena_bot = NULL;
    arena_next_bot_pending = false;
    arena_wins = 0;
    debug_printf("\nCoop-arena: begin, mode %s\n", mode == ARENA_CTB ? "continuous turn-based" : "turbo");
}

void arena_end()
{
    if (arena_mode_value != ARENA_NONE) {
        debug_printf("\nCoop-arena: end after %d win(s)\n", arena_wins);
    }
    arena_mode_value = ARENA_NONE;
    arena_pvp_on = false;
    arena_koth_on = false;
    arena_bot = NULL;
    arena_next_bot_pending = false;
}

static Object* arena_give(Object* who, int pid, int quantity)
{
    Object* item = NULL;
    if (obj_pid_new(&item, pid) == -1 || item == NULL) {
        return NULL;
    }
    if (item_add_force(who, item, quantity) != 0) {
        return NULL;
    }
    obj_disconnect(item, NULL);
    return item;
}

// The kinds of fighting to try: a pistol, a burst (SMG), aimed shots at range (rifle), melee (spear, sledgehammer).
struct ArenaWeapon {
    int pid;
    int ammoPid; // -1: none
    const char* english;
    const char* russian;
};
static const ArenaWeapon kArenaWeapons[] = {
    { kPistolPid, kJhpPid, "a 10mm pistol", "\xEF\xE8\xF1\xF2\xEE\xEB\xE5\xF2 10\xEC\xEC" },
    { 9, kJhpPid, "a 10mm SMG (bursts)", "\xEF\xE8\xF1\xF2\xEE\xEB\xE5\xF2-\xEF\xF3\xEB\xE5\xEC\xE5\xF2 10\xEC\xEC (\xEE\xF7\xE5\xF0\xE5\xE4\xE8)" },
    { 10, 34, "a hunting rifle", "\xEE\xF5\xEE\xF2\xED\xE8\xF7\xFC\xFF \xE2\xE8\xED\xF2\xEE\xE2\xEA\xE0" },
    { 7, -1, "a spear (melee)", "\xEA\xEE\xEF\xFC\xE5 (\xE1\xEB\xE8\xE6\xED\xE8\xE9 \xE1\xEE\xE9)" },
    { 6, -1, "a sledgehammer (melee)", "\xEA\xF3\xE2\xE0\xEB\xE4\xE0 (\xE1\xEB\xE8\xE6\xED\xE8\xE9 \xE1\xEE\xE9)" },
};
static const int kArenaWeaponCount = sizeof(kArenaWeapons) / sizeof(kArenaWeapons[0]);

static Object* arena_give_weapon(Object* who, const ArenaWeapon& kind)
{
    Object* weapon = arena_give(who, kind.pid, 1);
    if (weapon != NULL && kind.ammoPid != -1) {
        weapon->data.item.weapon.ammoTypePid = kind.ammoPid;
        weapon->data.item.weapon.ammoQuantity = item_w_max_ammo(weapon);
    }
    return weapon;
}

// Leather armour worn and one weapon in hand: the player starts with the pistol and carries every other kind
// (the SMG, the rifle, the spear, the sledgehammer, brass knuckles, grenades, throwing knives) to switch to in the
// inventory; the bot gets the kind it is given (weaponIndex), its spare ammo too.
static void arena_kit(Object* who, int hand, int weaponIndex)
{
    Object* armor = arena_give(who, kLeatherArmorPid, 1);
    if (armor != NULL) {
        inven_wield(who, armor, 2);
    }
    Object* pistol = NULL;
    const bool player = who == obj_dude || coopnet_is_friend_character(who);
    if (player) {
        for (int index = 0; index < kArenaWeaponCount; index++) {
            Object* weapon = arena_give_weapon(who, kArenaWeapons[index]);
            if (index == 0) {
                pistol = weapon;
            }
        }
        arena_give(who, 21, 1); // brass knuckles
        arena_give(who, 25, 4); // frag grenades
        arena_give(who, 45, 5); // throwing knives
        arena_give(who, kJhpPid, 6);
        arena_give(who, 34, 4); // .223 FMJ
        if (pistol != NULL) {
            inven_wield(who, pistol, hand);
        }
    } else {
        const ArenaWeapon& kind = kArenaWeapons[weaponIndex % kArenaWeaponCount];
        pistol = arena_give_weapon(who, kind);
        // Its body may have no art for that weapon (inven_wield refuses it): the pistol then.
        if (pistol != NULL && inven_wield(who, pistol, hand) == -1) {
            pistol = arena_give_weapon(who, kArenaWeapons[0]);
            if (pistol != NULL) {
                inven_wield(who, pistol, hand);
            }
        }
        if (kind.ammoPid != -1) {
            arena_give(who, kind.ammoPid, 4);
        }
        arena_give(who, kJhpPid, 2);
        if (pistol != NULL) {
            char text[160];
            snprintf(text, sizeof(text), arena_russian() ? "\xC1\xEE\xF2 \xE2\xEE\xEE\xF0\xF3\xE6\xE5\xED: %s." : "The bot fights with %s.", item_name(pistol));
            display_print(text);
        }
    }
    arena_give(who, kStimpakPid, 3);

    // inven_wield changes the look through queued animations: a fight starting at once clears them (the bot "held"
    // the pistol with no art to aim or fire it), and the armour's change, played after the pistol's, dropped the
    // pistol from the player's look. The finished look, set now.
    register_clear(who);
    int body = who->fid & 0xFFF;
    if (player && armor != NULL) {
        int armorBody = stat_level(who, STAT_GENDER) == GENDER_FEMALE ? item_ar_female_fid(armor) : item_ar_male_fid(armor);
        if (armorBody != -1) {
            body = armorBody;
        }
    }
    int weaponCode = pistol != NULL ? item_w_anim_code(pistol) : 0;
    int fid = art_id(OBJ_TYPE_CRITTER, body, ANIM_STAND, weaponCode, who->rotation + 1);
    if (!art_exists(fid)) {
        fid = art_id(OBJ_TYPE_CRITTER, who->fid & 0xFFF, ANIM_STAND, weaponCode, who->rotation + 1);
    }
    Rect rect;
    obj_change_fid(who, fid, &rect);
    debug_printf("\nCoop-arena: %s armed (fid 0x%x, weapon code %d)\n", player ? critter_name(who) : "bot", fid, weaponCode);
}

static void arena_heal_player()
{
    int maxHp = stat_level(obj_dude, STAT_MAXIMUM_HIT_POINTS);
    obj_dude->data.critter.hp = maxHp;
    obj_dude->data.critter.combat.results &= ~(DAM_KNOCKED_DOWN | DAM_KNOCKED_OUT);
    intface_update_hit_points(false);
}

// The bot on open ground some steps away, with a clear line of fire both ways; then the fight starts.
static bool arena_spawn_bot()
{
    Object* bot = NULL;
    for (int ring = 8; ring < 16 && bot == NULL; ring++) {
        for (int dir = 0; dir < 6 && bot == NULL; dir++) {
            int tile = tile_num_in_direction(obj_dude->tile, dir, ring);
            if (tile == -1 || obj_blocking_at(NULL, tile, obj_dude->elevation) != NULL) {
                continue;
            }
            if (combat_is_shot_blocked(obj_dude, obj_dude->tile, tile, NULL, NULL)) {
                continue;
            }
            if (obj_pid_new(&bot, kBotPid) == -1 || bot == NULL) {
                bot = NULL;
                return false;
            }
            Rect rect;
            obj_move_to_tile(bot, tile, obj_dude->elevation, &rect);
        }
    }
    if (bot == NULL) {
        debug_printf("\nCoop-arena: no free tile for the bot\n");
        return false;
    }
    bot->data.critter.combat.team = kBotTeam;
    arena_kit(bot, 1, arena_wins);
    bot->data.critter.hp = stat_level(bot, STAT_MAXIMUM_HIT_POINTS);
    bot->data.critter.combat.whoHitMe = obj_dude;
    arena_bot = bot;
    tile_refresh_display();
    debug_printf("\nCoop-arena: bot %d on tile %d (hp %d, AP %d)\n", arena_wins + 1, bot->tile, bot->data.critter.hp,
        stat_level(bot, STAT_MAXIMUM_ACTION_POINTS));

    STRUCT_664980 attack;
    memset(&attack, 0, sizeof(attack));
    attack.attacker = bot;
    attack.defender = obj_dude;
    scripts_request_combat(&attack);
    return true;
}

// The arena is the bot's and the player's alone: the map's own people and animals go (their scripts too, or they
// hang the map's exit).
static void arena_clear_map()
{
    std::vector<Object*> others;
    for (Object* object = obj_find_first(); object != NULL; object = obj_find_next()) {
        if (object != obj_dude && PID_TYPE(object->pid) == OBJ_TYPE_CRITTER) {
            others.push_back(object);
        }
    }
    for (Object* object : others) {
        if (object->sid != -1) {
            scr_remove(object->sid);
            object->sid = -1;
        }
        register_clear(object);
        Rect rect;
        obj_erase_object(object, &rect);
    }
    tile_refresh_display();
    debug_printf("\nCoop-arena: %d of the map's own critter(s) removed\n", static_cast<int>(others.size()));
}

// ---- TEAM PvP (EXTRAS > ARENA > TEAM FIGHT) ------------------------------------------------------------------
// The host plays the arena hosting a co-op game; friends join it as usual (CO-OP > JOIN A FRIEND). Players split
// into two teams by seat (the host and every second friend: team A, the others: team B) and fight rounds: both
// teams line up on either side of the arena, healed, and fight until one team has nobody standing -- a beaten
// player goes down (co-op's "downed" rule) instead of dying, and gets up for the next round. The score is kept.

enum ArenaPvpState {
    PVP_WAITING, // for players on both teams
    PVP_COUNTDOWN, // the next round starts at arena_pvp_at
    PVP_STARTING, // the fight is asked for; not on yet
    PVP_FIGHT,
    PVP_ROUND_OVER, // a short pause until arena_pvp_at
};

static ArenaPvpState arena_pvp_state = PVP_WAITING;
static unsigned int arena_pvp_at = 0;
static int arena_pvp_round = 0;
static int arena_pvp_score[2] = { 0, 0 };
static int arena_pvp_center = -1;
static std::vector<int> arena_pvp_kitted; // object ids of the players already given the arena kit
static unsigned int arena_pvp_waiting_said = 0;
// The team each player picked (index 0 the host, 1 + seat a friend; -1: by seat, as before).
static int arena_pvp_choice[1 + COOP_MAX_FRIENDS] = { -1, -1, -1, -1, -1, -1, -1, -1 };
static std::vector<int> arena_pvp_offered; // object ids of the players already asked which team
static int arena_pvp_choice_next[1 + COOP_MAX_FRIENDS] = { -1, -1, -1, -1, -1, -1, -1, -1 }; // picked during a round: from the next
static bool arena_pvp_combat_seen = false; // combat_should_end asked us: the round's fight ran
// KING OF THE HILL (below)
static const int kKothTarget = 15;
static const int kKothRadius = 2;
static const int kKothDownRounds = 2;
static const int kRockPid = 19;
static int arena_koth_points[2] = { 0, 0 };
static int arena_koth_holder = -1; // the team that scored last (-1: nobody yet)
static std::vector<std::pair<int, int>> arena_koth_down; // (object id, combat rounds spent down)


static void arena_pvp_tick();
static bool arena_koth_over(const int* present);
static void arena_koth_reset();

bool arena_pvp()
{
    return arena_pvp_on && arena_mode_value != ARENA_NONE && coopnet_get_role() == CoopRole::Host;
}

// The players now on the map: the host's character first, then every friend's (seat order).
static int arena_pvp_players(Object** out, int* teams)
{
    int count = 0;
    if (obj_dude != NULL) {
        out[count] = obj_dude;
        teams[count] = arena_pvp_choice[0] >= 0 ? arena_pvp_choice[0] : 0;
        count++;
    }
    for (int seat = 0; seat < COOP_MAX_FRIENDS; seat++) {
        Object* body = coopnet_host_seat_character(seat);
        if (body != NULL && body->tile != -1 && body->elevation == obj_dude->elevation) {
            out[count] = body;
            teams[count] = arena_pvp_choice[1 + seat] >= 0 ? arena_pvp_choice[1 + seat] : (seat + 1) % 2;
            count++;
        }
    }
    return count;
}

int arena_pvp_team(Object* critter)
{
    if (!arena_pvp() || critter == NULL) {
        return -1;
    }
    Object* players[1 + COOP_MAX_FRIENDS];
    int teams[1 + COOP_MAX_FRIENDS];
    int count = arena_pvp_players(players, teams);
    for (int index = 0; index < count; index++) {
        if (players[index] == critter) {
            return teams[index];
        }
    }
    return -1;
}

static bool arena_pvp_standing(Object* critter)
{
    return !critter_is_dead(critter) && !coopnet_is_downed(critter)
        && (critter->data.critter.combat.results & DAM_KNOCKED_OUT) == 0;
}

// How many players of each team stand (counts[0] team A, counts[1] team B).
static void arena_pvp_count(int* standing, int* present)
{
    Object* players[1 + COOP_MAX_FRIENDS];
    int teams[1 + COOP_MAX_FRIENDS];
    int count = arena_pvp_players(players, teams);
    standing[0] = standing[1] = 0;
    present[0] = present[1] = 0;
    for (int index = 0; index < count; index++) {
        present[teams[index]]++;
        if (arena_pvp_standing(players[index])) {
            standing[teams[index]]++;
        }
    }
}

bool arena_pvp_round_open()
{
    return arena_pvp_state == PVP_STARTING || arena_pvp_state == PVP_FIGHT;
}

bool arena_pvp_combat_over()
{
    if (arena_pvp_state != PVP_STARTING && arena_pvp_state != PVP_FIGHT) {
        return true; // not a round: no fight between rounds
    }
    arena_pvp_combat_seen = true;
    int standing[2];
    int present[2];
    arena_pvp_count(standing, present);
    if (arena_koth_on) {
        return arena_koth_over(present); // the beaten get up again: points decide
    }
    return standing[0] == 0 || standing[1] == 0;
}

static void arena_pvp_say(const char* english, const char* russian)
{
    coopnet_say_all2(english, russian); // each player reads it in their own game's language
}

// Everyone's team in the engine's own terms: team A shares the host's team (0), team B is another (1), so the two
// sides are enemies and the fight runs between them.
static void arena_pvp_set_teams()
{
    Object* players[1 + COOP_MAX_FRIENDS];
    int teams[1 + COOP_MAX_FRIENDS];
    int count = arena_pvp_players(players, teams);
    for (int index = 0; index < count; index++) {
        players[index]->data.critter.combat.team = teams[index] == 0 ? obj_dude->data.critter.combat.team : kPvpTeamB;
    }
}

static void arena_pvp_heal(Object* critter)
{
    critter->data.critter.hp = stat_level(critter, STAT_MAXIMUM_HIT_POINTS);
    critter->data.critter.combat.results &= ~(DAM_KNOCKED_DOWN | DAM_KNOCKED_OUT | DAM_LOSE_TURN);
    critter->data.critter.combat.whoHitMe = NULL;
    if (critter == obj_dude) {
        intface_update_hit_points(false);
    }
}

// A free tile near `tile` (rings around it), or -1.
static int arena_pvp_free_tile(int tile, int elevation, Object* who)
{
    for (int ring = 0; ring < 6; ring++) {
        for (int dir = 0; dir < 6; dir++) {
            int candidate = ring == 0 ? tile : tile_num_in_direction(tile, dir, ring);
            if (candidate != -1 && (obj_blocking_at(who, candidate, elevation) == NULL || obj_blocking_at(who, candidate, elevation) == who)) {
                return candidate;
            }
            if (ring == 0) {
                break;
            }
        }
    }
    return -1;
}

// Both teams to their side of the arena (A to the west, B to the east), each player healed, facing the other side.
static void arena_pvp_line_up()
{
    Object* players[1 + COOP_MAX_FRIENDS];
    int teams[1 + COOP_MAX_FRIENDS];
    int count = arena_pvp_players(players, teams);
    int placed[2] = { 0, 0 };
    for (int index = 0; index < count; index++) {
        Object* who = players[index];
        int team = teams[index];
        int side = tile_num_in_direction(arena_pvp_center, team == 0 ? 4 : 1, 7);
        // Spread along the side: 0, +2, -2, +4, -4 ... steps (north-east / south-west).
        int n = placed[team]++;
        int offset = (n + 1) / 2 * 2;
        int spot = offset == 0 ? side : tile_num_in_direction(side, n % 2 == 1 ? 0 : 3, offset);
        if (spot == -1) {
            spot = side;
        }
        spot = arena_pvp_free_tile(spot, who->elevation, who);
        register_clear(who);
        arena_pvp_heal(who);
        if (spot != -1) {
            Rect rect;
            obj_move_to_tile(who, spot, who->elevation, &rect);
            obj_set_rotation(who, team == 0 ? 1 : 4, &rect);
        }
        bool fresh = std::find(arena_pvp_kitted.begin(), arena_pvp_kitted.end(), who->id) == arena_pvp_kitted.end();
        if (fresh && who != obj_dude) {
            arena_pvp_kitted.push_back(who->id);
            arena_kit(who, 0, 0);
        }
        debug_printf("\nCoop-pvp: %s, team %c, on tile %d\n", critter_name(who), team == 0 ? 'A' : 'B', who->tile);
    }
    tile_refresh_display();
}

// The players' picks made during a round count from the next one (the teams stay put while a fight is on).
static void arena_pvp_apply_choices()
{
    for (int index = 0; index < 1 + COOP_MAX_FRIENDS; index++) {
        if (arena_pvp_choice_next[index] >= 0) {
            arena_pvp_choice[index] = arena_pvp_choice_next[index];
            arena_pvp_choice_next[index] = -1;
        }
    }
}

void arena_pvp_choose_team(Object* who, int team)
{
    if (!arena_pvp() || who == NULL || team < 0 || team > 1) {
        return;
    }
    int index = -1;
    if (who == obj_dude) {
        index = 0;
    }
    for (int seat = 0; seat < COOP_MAX_FRIENDS && index == -1; seat++) {
        if (coopnet_host_seat_character(seat) == who) {
            index = 1 + seat;
        }
    }
    if (index == -1) {
        return;
    }
    arena_pvp_choice_next[index] = team;
    if (!arena_pvp_round_open()) {
        arena_pvp_apply_choices();
    }
    char english[200];
    char russian[200];
    if (arena_pvp_round_open()) {
        snprintf(english, sizeof(english), "%s will play for team %c from the next round.", critter_name(who), team == 0 ? 'A' : 'B');
        snprintf(russian, sizeof(russian), "%s \xE1\xF3\xE4\xE5\xF2 \xE8\xE3\xF0\xE0\xF2\xFC \xE7\xE0 \xEA\xEE\xEC\xE0\xED\xE4\xF3 %c \xF1\xEE \xF1\xEB\xE5\xE4\xF3\xFE\xF9\xE5\xE3\xEE \xF0\xE0\xF3\xED\xE4\xE0.", critter_name(who), team == 0 ? 'A' : 'B');
    } else {
        snprintf(english, sizeof(english), "%s plays for team %c.", critter_name(who), team == 0 ? 'A' : 'B');
        snprintf(russian, sizeof(russian), "%s \xE8\xE3\xF0\xE0\xE5\xF2 \xE7\xE0 \xEA\xEE\xEC\xE0\xED\xE4\xF3 %c.", critter_name(who), team == 0 ? 'A' : 'B');
    }
    arena_pvp_say(english, russian);
    debug_printf("\nCoop-team: %s picks team %c\n", critter_name(who), team == 0 ? 'A' : 'B');
    coopnet_names_resend();
    if (arena_pvp_state == PVP_COUNTDOWN && arena_pvp_at < get_time() + 4000) {
        arena_pvp_at = get_time() + 4000; // a moment to see the new line-up
    }
}

// Asks every player not asked yet which team to play in (a panel; no answer keeps the team they are in).
static void arena_pvp_offer_teams()
{
    Object* players[1 + COOP_MAX_FRIENDS];
    int teams[1 + COOP_MAX_FRIENDS];
    int count = arena_pvp_players(players, teams);
    int sizes[2] = { 0, 0 };
    for (int index = 0; index < count; index++) {
        sizes[teams[index]]++;
    }
    for (int index = 0; index < count; index++) {
        Object* who = players[index];
        if (std::find(arena_pvp_offered.begin(), arena_pvp_offered.end(), who->id) != arena_pvp_offered.end()) {
            continue;
        }
        arena_pvp_offered.push_back(who->id);
        char english[200];
        char russian[200];
        snprintf(english, sizeof(english), "You are in team %c. Team A: %d player(s), team B: %d. Which team do you play for?",
            teams[index] == 0 ? 'A' : 'B', sizes[0], sizes[1]);
        snprintf(russian, sizeof(russian), "\xC2\xFB \xE2 \xEA\xEE\xEC\xE0\xED\xE4\xE5 %c. \xC2 \xEA\xEE\xEC\xE0\xED\xE4\xE5 A \xE8\xE3\xF0\xEE\xEA\xEE\xE2: %d, \xE2 \xEA\xEE\xEC\xE0\xED\xE4\xE5 B: %d. \xC7\xE0 \xEA\xE0\xEA\xF3\xFE \xEA\xEE\xEC\xE0\xED\xE4\xF3 \xE8\xE3\xF0\xE0\xE5\xF2\xE5?",
            teams[index] == 0 ? 'A' : 'B', sizes[0], sizes[1]);
        coopnet_team_offer(who, english, russian, 15);
        debug_printf("\nCoop-team: %s asked which team (now %c)\n", critter_name(who), teams[index] == 0 ? 'A' : 'B');
    }
}

static void arena_pvp_start_round()
{
    coopnet_team_offer_close_all(); // the fight: no panel over it
    coopnet_names_resend();
    arena_pvp_apply_choices();
    Object* players[1 + COOP_MAX_FRIENDS];
    int teams[1 + COOP_MAX_FRIENDS];
    int count = arena_pvp_players(players, teams);
    Object* first[2] = { NULL, NULL };
    for (int index = 0; index < count; index++) {
        if (first[teams[index]] == NULL) {
            first[teams[index]] = players[index];
        }
    }
    if (first[0] == NULL || first[1] == NULL) {
        arena_pvp_state = PVP_WAITING;
        return;
    }
    arena_pvp_round++;
    arena_pvp_set_teams();
    arena_pvp_line_up();
    char english[200];
    char russian[200];
    if (arena_koth_on) {
        arena_koth_reset();
        snprintf(english, sizeof(english), "Match %d: KING OF THE HILL! Stand in the circle of rocks -- every round your team alone holds it is a point; first to %d. (matches A %d : %d B)",
            arena_pvp_round, kKothTarget, arena_pvp_score[0], arena_pvp_score[1]);
        snprintf(russian, sizeof(russian), "\xCC\xE0\xF2\xF7 %d: \xD6\xC0\xD0\xDC \xC3\xCE\xD0\xDB! \xC2\xF1\xF2\xE0\xED\xFC\xF2\xE5 \xE2 \xEA\xF0\xF3\xE3 \xE8\xE7 \xEA\xE0\xEC\xED\xE5\xE9 -- \xEA\xE0\xE6\xE4\xFB\xE9 \xF0\xE0\xF3\xED\xE4, \xEA\xEE\xE3\xE4\xE0 \xE2 \xED\xB8\xEC \xF2\xEE\xEB\xFC\xEA\xEE \xE2\xE0\xF8\xE0 \xEA\xEE\xEC\xE0\xED\xE4\xE0, \xE4\xE0\xB8\xF2 \xEE\xF7\xEA\xEE; \xE8\xE3\xF0\xE0\xE5\xEC \xE4\xEE %d. (\xEC\xE0\xF2\xF7\xE8 A %d : %d B)",
            arena_pvp_round, kKothTarget, arena_pvp_score[0], arena_pvp_score[1]);
        arena_pvp_say(english, russian);
    } else {
        snprintf(english, sizeof(english), "Round %d: FIGHT! (score A %d : %d B)", arena_pvp_round, arena_pvp_score[0], arena_pvp_score[1]);
    snprintf(russian, sizeof(russian), "\xD0\xE0\xF3\xED\xE4 %d: \xC2 \xC1\xCE\xC9! (\xF1\xF7\xB8\xF2 A %d : %d B)", arena_pvp_round, arena_pvp_score[0], arena_pvp_score[1]);
    arena_pvp_say(english, russian);
    }
    // Team B attacks team A: the fight takes everyone in (combat_add_noncoms lets every player join).
    first[1]->data.critter.combat.whoHitMe = first[0];
    first[0]->data.critter.combat.whoHitMe = first[1];
    STRUCT_664980 attack;
    memset(&attack, 0, sizeof(attack));
    attack.attacker = first[1];
    attack.defender = first[0];
    arena_pvp_combat_seen = false;
    scripts_request_combat(&attack);
    arena_pvp_state = PVP_STARTING;
    arena_pvp_at = get_time() + 5000;
    debug_printf("\nCoop-pvp: round %d asked for, %d player(s)\n", arena_pvp_round, count);
}

static void arena_pvp_tick()
{
    int standing[2];
    int present[2];
    if (!arena_pvp_round_open()) {
        arena_pvp_apply_choices();
        arena_pvp_offer_teams();
    }
    arena_pvp_count(standing, present);
    arena_pvp_set_teams();
    unsigned int now = get_time();

    switch (arena_pvp_state) {
    case PVP_WAITING:
        if (present[0] > 0 && present[1] > 0) {
            char english[200];
            char russian[200];
            const int seconds = arena_pvp_round == 0 ? 10 : 5;
            snprintf(english, sizeof(english), arena_koth_on ? "Team A: %d, team B: %d. The match starts in %d seconds." : "Team A: %d, team B: %d. The round starts in %d seconds.",
                present[0], present[1], seconds);
            snprintf(russian, sizeof(russian), arena_koth_on ? "\xCA\xEE\xEC\xE0\xED\xE4\xE0 A: %d, \xEA\xEE\xEC\xE0\xED\xE4\xE0 B: %d. \xCC\xE0\xF2\xF7 \xF7\xE5\xF0\xE5\xE7 %d \xF1\xE5\xEA\xF3\xED\xE4." : "\xCA\xEE\xEC\xE0\xED\xE4\xE0 A: %d, \xEA\xEE\xEC\xE0\xED\xE4\xE0 B: %d. \xD0\xE0\xF3\xED\xE4 \xF7\xE5\xF0\xE5\xE7 %d \xF1\xE5\xEA\xF3\xED\xE4.",
                present[0], present[1], seconds);
            arena_pvp_say(english, russian);
            arena_pvp_state = PVP_COUNTDOWN;
            arena_pvp_at = now + static_cast<unsigned int>(seconds) * 1000u; // the first: time to pick a team
        } else if (now - arena_pvp_waiting_said > 20000 || arena_pvp_waiting_said == 0) {
            arena_pvp_waiting_said = now == 0 ? 1 : now;
            if (present[0] + present[1] >= 2) {
                // Everybody in one team: ask everyone again.
                arena_pvp_offered.clear();
                arena_pvp_say("Everybody is in one team -- somebody has to play for the other.",
                    "\xC2\xF1\xE5 \xE2 \xEE\xE4\xED\xEE\xE9 \xEA\xEE\xEC\xE0\xED\xE4\xE5 -- \xEA\xEE\xEC\xF3-\xF2\xEE \xED\xE0\xE4\xEE \xE8\xE3\xF0\xE0\xF2\xFC \xE7\xE0 \xE4\xF0\xF3\xE3\xF3\xFE.");
                break;
            }
            arena_pvp_say("TEAM FIGHT: waiting for players on both teams (friends join with CO-OP > JOIN A FRIEND).",
                "\xCA\xCE\xCC\xC0\xCD\xC4\xCD\xDB\xC9 \xC1\xCE\xC9: \xE6\xE4\xB8\xEC \xE8\xE3\xF0\xEE\xEA\xEE\xE2 \xE2 \xEE\xE1\xE5\xE8\xF5 \xEA\xEE\xEC\xE0\xED\xE4\xE0\xF5 (\xE4\xF0\xF3\xE7\xFC\xFF \xE7\xE0\xF5\xEE\xE4\xFF\xF2 \xF7\xE5\xF0\xE5\xE7 \xCA\xCE\xCE\xCF\xC5\xD0\xC0\xD2\xC8\xC2 > \xCF\xD0\xC8\xD1\xCE\xC5\xC4\xC8\xCD\xC8\xD2\xDC\xD1\xDF).");
        }
        break;
    case PVP_COUNTDOWN:
        if (present[0] == 0 || present[1] == 0) {
            arena_pvp_state = PVP_WAITING;
        } else if (now >= arena_pvp_at) {
            arena_pvp_start_round();
        }
        break;
    case PVP_STARTING:
        if (isInCombat() || arena_pvp_combat_seen) {
            // (The fight runs inside the game loop's own call: this may only see it once it is over.)
            arena_pvp_state = PVP_FIGHT;
            arena_pvp_tick();
            debug_printf("\nCoop-pvp: round %d on\n", arena_pvp_round);
        } else if (now >= arena_pvp_at) {
            debug_printf("\nCoop-pvp: round %d never started, trying again\n", arena_pvp_round);
            arena_pvp_round--;
            arena_pvp_state = PVP_WAITING;
        }
        break;
    case PVP_FIGHT:
        if (!isInCombat() && arena_koth_on) {
            const int* points = arena_koth_points;
            int winner = points[0] > points[1] ? 0 : (points[1] > points[0] ? 1 : -1);
            char english[200];
            char russian[200];
            if (winner >= 0) {
                arena_pvp_score[winner]++;
                snprintf(english, sizeof(english), "Team %c is KING OF THE HILL, %d : %d! Matches A %d : %d B. Next match in 10 seconds.",
                    winner == 0 ? 'A' : 'B', points[0], points[1], arena_pvp_score[0], arena_pvp_score[1]);
                snprintf(russian, sizeof(russian), "\xCA\xEE\xEC\xE0\xED\xE4\xE0 %c -- \xD6\xC0\xD0\xDC \xC3\xCE\xD0\xDB, %d : %d! \xCC\xE0\xF2\xF7\xE8 A %d : %d B. \xD1\xEB\xE5\xE4\xF3\xFE\xF9\xE8\xE9 \xEC\xE0\xF2\xF7 \xF7\xE5\xF0\xE5\xE7 10 \xF1\xE5\xEA\xF3\xED\xE4.",
                    winner == 0 ? 'A' : 'B', points[0], points[1], arena_pvp_score[0], arena_pvp_score[1]);
            } else {
                snprintf(english, sizeof(english), "The match ends in a draw, %d : %d. Next match in 10 seconds.", points[0], points[1]);
                snprintf(russian, sizeof(russian), "\xCC\xE0\xF2\xF7 \xE7\xE0\xEA\xEE\xED\xF7\xE8\xEB\xF1\xFF \xE2\xED\xE8\xF7\xFC\xFE, %d : %d. \xD1\xEB\xE5\xE4\xF3\xFE\xF9\xE8\xE9 \xEC\xE0\xF2\xF7 \xF7\xE5\xF0\xE5\xE7 10 \xF1\xE5\xEA\xF3\xED\xE4.", points[0], points[1]);
            }
            arena_pvp_say(english, russian);
            debug_printf("\nCoop-koth: match %d over, points %d:%d, winner %d, matches %d:%d\n", arena_pvp_round, points[0], points[1], winner, arena_pvp_score[0], arena_pvp_score[1]);
            arena_pvp_state = PVP_ROUND_OVER;
            arena_pvp_at = now + 10000;
        } else if (!isInCombat()) {
            int winner = standing[0] > 0 && standing[1] == 0 ? 0 : (standing[1] > 0 && standing[0] == 0 ? 1 : -1);
            char english[200];
            char russian[200];
            if (winner >= 0) {
                arena_pvp_score[winner]++;
                snprintf(english, sizeof(english), "Round %d goes to team %c! Score A %d : %d B. Next round in 6 seconds.",
                    arena_pvp_round, winner == 0 ? 'A' : 'B', arena_pvp_score[0], arena_pvp_score[1]);
                snprintf(russian, sizeof(russian), "\xD0\xE0\xF3\xED\xE4 %d \xE7\xE0 \xEA\xEE\xEC\xE0\xED\xE4\xEE\xE9 %c! \xD1\xF7\xB8\xF2 A %d : %d B. \xD1\xEB\xE5\xE4\xF3\xFE\xF9\xE8\xE9 \xF0\xE0\xF3\xED\xE4 \xF7\xE5\xF0\xE5\xE7 6 \xF1\xE5\xEA\xF3\xED\xE4.",
                    arena_pvp_round, winner == 0 ? 'A' : 'B', arena_pvp_score[0], arena_pvp_score[1]);
            } else {
                snprintf(english, sizeof(english), "Round %d: a draw. Score A %d : %d B. Next round in 6 seconds.",
                    arena_pvp_round, arena_pvp_score[0], arena_pvp_score[1]);
                snprintf(russian, sizeof(russian), "\xD0\xE0\xF3\xED\xE4 %d: \xED\xE8\xF7\xFC\xFF. \xD1\xF7\xB8\xF2 A %d : %d B. \xD1\xEB\xE5\xE4\xF3\xFE\xF9\xE8\xE9 \xF0\xE0\xF3\xED\xE4 \xF7\xE5\xF0\xE5\xE7 6 \xF1\xE5\xEA\xF3\xED\xE4.",
                    arena_pvp_round, arena_pvp_score[0], arena_pvp_score[1]);
            }
            arena_pvp_say(english, russian);
            debug_printf("\nCoop-pvp: round %d over, winner %d, score %d:%d\n", arena_pvp_round, winner, arena_pvp_score[0], arena_pvp_score[1]);
            arena_pvp_state = PVP_ROUND_OVER;
            arena_pvp_at = now + 6000;
        }
        break;
    case PVP_ROUND_OVER:
        if (now >= arena_pvp_at) {
            arena_pvp_state = present[0] > 0 && present[1] > 0 ? PVP_COUNTDOWN : PVP_WAITING;
            arena_pvp_at = now;
        }
        break;
    }
}

// ---- KING OF THE HILL (EXTRAS > ARENA > KING OF THE HILL) ------------------------------------------------------
// The team fight's players and teams, one long fight instead of rounds: the hill is the circle of rocks in the
// middle. At the end of every combat round (5 seconds in continuous turns, everyone's turn in turn-based) the team
// that alone has somebody standing on it scores a point; the first to kKothTarget wins the match. A beaten player
// lies down for two combat rounds, then gets up at the team's side, healed.

bool arena_koth()
{
    return arena_pvp() && arena_koth_on;
}

// The circle of rocks around the hill (a ring just outside it), put down when the arena is ready.
static void arena_koth_mark_hill()
{
    int placed = 0;
    // The ring kKothRadius + 1 out: from each corner, walk along its side.
    for (int dir = 0; dir < 6; dir++) {
        int tile = tile_num_in_direction(arena_pvp_center, dir, kKothRadius + 1);
        for (int step = 0; step < kKothRadius + 1 && tile != -1; step++) {
            Object* rock = NULL;
            if (obj_pid_new(&rock, kRockPid) != -1 && rock != NULL) {
                Rect rect;
                obj_move_to_tile(rock, tile, obj_dude->elevation, &rect);
                placed++;
            }
            tile = tile_num_in_direction(tile, (dir + 2) % 6, 1);
        }
    }
    tile_refresh_display();
    debug_printf("\nCoop-koth: the hill marked with %d rock(s) around tile %d\n", placed, arena_pvp_center);
}

static void arena_koth_reset()
{
    arena_koth_points[0] = arena_koth_points[1] = 0;
    arena_koth_holder = -1;
    arena_koth_down.clear();
}

static bool arena_koth_on_hill(Object* critter)
{
    return critter->tile != -1 && tile_dist(critter->tile, arena_pvp_center) <= kKothRadius;
}

// Where a player of `team` gets up again: that team's side of the arena.
static int arena_pvp_side_tile(int team, Object* who)
{
    int side = tile_num_in_direction(arena_pvp_center, team == 0 ? 4 : 1, 7);
    return arena_pvp_free_tile(side, who->elevation, who);
}

static void arena_koth_respawn(Object* who, int team)
{
    int spot = arena_pvp_side_tile(team, who);
    register_clear(who);
    arena_pvp_heal(who);
    if (spot != -1) {
        Rect rect;
        obj_move_to_tile(who, spot, who->elevation, &rect);
        obj_set_rotation(who, team == 0 ? 1 : 4, &rect);
    }
    char english[200];
    char russian[200];
    snprintf(english, sizeof(english), "%s is back in the fight.", critter_name(who));
    snprintf(russian, sizeof(russian), "%s \xF1\xED\xEE\xE2\xE0 \xE2 \xE1\xEE\xFE.", critter_name(who));
    arena_pvp_say(english, russian);
    debug_printf("\nCoop-koth: %s gets up at team %c's side (tile %d)\n", critter_name(who), team == 0 ? 'A' : 'B', who->tile);
}

// Every combat round of the match: the hill's point, and the beaten getting up.
static void arena_koth_round()
{
    Object* players[1 + COOP_MAX_FRIENDS];
    int teams[1 + COOP_MAX_FRIENDS];
    int count = arena_pvp_players(players, teams);
    int onHill[2] = { 0, 0 };
    for (int index = 0; index < count; index++) {
        Object* who = players[index];
        if (arena_pvp_standing(who)) {
            if (arena_koth_on_hill(who)) {
                onHill[teams[index]]++;
            }
            for (size_t k = 0; k < arena_koth_down.size(); k++) {
                if (arena_koth_down[k].first == who->id) {
                    arena_koth_down.erase(arena_koth_down.begin() + k);
                    break;
                }
            }
            continue;
        }
        if (critter_is_dead(who)) {
            continue;
        }
        // Down: count its rounds; after kKothDownRounds it gets up at its side.
        bool found = false;
        for (auto& entry : arena_koth_down) {
            if (entry.first == who->id) {
                found = true;
                entry.second++;
                if (entry.second >= kKothDownRounds) {
                    entry.second = 0;
                    arena_koth_respawn(who, teams[index]);
                }
            }
        }
        if (!found) {
            arena_koth_down.push_back(std::make_pair(who->id, 0));
        }
    }

    int holder = onHill[0] > 0 && onHill[1] == 0 ? 0 : (onHill[1] > 0 && onHill[0] == 0 ? 1 : -1);
    if (holder == -1) {
        return;
    }
    arena_koth_points[holder]++;
    debug_printf("\nCoop-koth: team %c holds the hill, %d : %d\n", holder == 0 ? 'A' : 'B', arena_koth_points[0], arena_koth_points[1]);
    if (holder != arena_koth_holder || arena_koth_points[holder] % 5 == 0) {
        char english[200];
        char russian[200];
        snprintf(english, sizeof(english), "Team %c holds the hill! A %d : %d B (first to %d).",
            holder == 0 ? 'A' : 'B', arena_koth_points[0], arena_koth_points[1], kKothTarget);
        snprintf(russian, sizeof(russian), "\xCA\xEE\xEC\xE0\xED\xE4\xE0 %c \xE4\xE5\xF0\xE6\xE8\xF2 \xE3\xEE\xF0\xF3! A %d : %d B (\xE8\xE3\xF0\xE0\xE5\xEC \xE4\xEE %d).",
            holder == 0 ? 'A' : 'B', arena_koth_points[0], arena_koth_points[1], kKothTarget);
        arena_pvp_say(english, russian);
    }
    arena_koth_holder = holder;
}

void arena_pvp_combat_round()
{
    // (STARTING too: the fight runs inside the game loop, arena_pvp_tick sees it on only afterwards.)
    if (arena_koth() && arena_pvp_round_open()) {
        arena_koth_round();
    }
}

bool arena_koth_test_to_hill(Object* who)
{
    if (!arena_koth() || who == NULL) {
        return false;
    }
    int tile = arena_pvp_free_tile(arena_pvp_center, who->elevation, who);
    if (tile == -1) {
        return false;
    }
    Rect rect;
    obj_move_to_tile(who, tile, who->elevation, &rect);
    tile_refresh_display();
    debug_printf("\nCoop-koth: %s put on the hill (tile %d)\n", critter_name(who), tile);
    return true;
}

// The match is over: a team reached the target, or one side has nobody left in the game.
static bool arena_koth_over(const int* present)
{
    return arena_koth_points[0] >= kKothTarget || arena_koth_points[1] >= kKothTarget || present[0] == 0 || present[1] == 0;
}

void arena_map_ready()
{
    if (arena_mode_value == ARENA_NONE) {
        return;
    }
    arena_clear_map();
    arena_kit(obj_dude, 0, 0);
    arena_heal_player();
    intface_update_items(false);
    if (arena_mode_value == ARENA_CTB) {
        arena_say("ARENA: continuous turn-based. Your action points fill up by themselves -- act whenever you have enough.",
            "\xC0\xD0\xC5\xCD\xC0: \xED\xE5\xEF\xF0\xE5\xF0\xFB\xE2\xED\xFB\xE5 \xF5\xEE\xE4\xFB. \xCE\xF7\xEA\xE8 \xE4\xE5\xE9\xF1\xF2\xE2\xE8\xFF \xED\xE0\xEF\xEE\xEB\xED\xFF\xFE\xF2\xF1\xFF \xF1\xE0\xEC\xE8 - \xE4\xE5\xE9\xF1\xF2\xE2\xF3\xE9\xF2\xE5, \xEA\xEE\xE3\xE4\xE0 \xE8\xF5 \xF5\xE2\xE0\xF2\xE0\xE5\xF2.");
    } else {
        arena_say("ARENA: turn-based combat at TURBO speed.",
            "\xC0\xD0\xC5\xCD\xC0: \xEF\xEE\xF8\xE0\xE3\xEE\xE2\xFB\xE9 \xE1\xEE\xE9 \xED\xE0 \xF1\xEA\xEE\xF0\xEE\xF1\xF2\xE8 \xD2\xD3\xD0\xC1\xCE.");
    }
    if (arena_pvp_on) {
        // The team fight: no bot; rounds once friends have joined (arena_pvp_tick).
        arena_pvp_center = obj_dude->tile;
        arena_pvp_state = PVP_WAITING;
        arena_pvp_round = 0;
        arena_pvp_score[0] = arena_pvp_score[1] = 0;
        arena_pvp_kitted.clear();
        arena_pvp_offered.clear();
        for (int index = 0; index < 1 + COOP_MAX_FRIENDS; index++) {
            arena_pvp_choice[index] = -1;
            arena_pvp_choice_next[index] = -1;
        }
        arena_pvp_waiting_said = 0;
        if (arena_koth_on) {
            arena_koth_reset();
            arena_koth_mark_hill();
        }
        debug_printf("\nCoop-pvp: team fight arena ready\n");
        return;
    }
    arena_next_bot_at = get_time() + 2000;
    arena_next_bot_pending = true;
}

void arena_tick()
{
    if (arena_mode_value == ARENA_NONE || obj_dude == NULL || isInCombat()) {
        return;
    }
    if (arena_pvp_on) {
        if (arena_pvp()) {
            arena_pvp_tick();
        }
        return;
    }
    if ((obj_dude->data.critter.combat.results & DAM_DEAD) != 0) {
        return;
    }
    if (!arena_next_bot_pending) {
        if (arena_bot == NULL || critter_is_dead(arena_bot)) {
            if (arena_bot != NULL) {
                arena_wins++;
                debug_printf("\nCoop-arena: win %d\n", arena_wins);
                arena_say("Victory! The next bot comes in a few seconds.",
                    "\xCF\xEE\xE1\xE5\xE4\xE0! \xD1\xEB\xE5\xE4\xF3\xFE\xF9\xE8\xE9 \xE1\xEE\xF2 \xF7\xE5\xF0\xE5\xE7 \xED\xE5\xF1\xEA\xEE\xEB\xFC\xEA\xEE \xF1\xE5\xEA\xF3\xED\xE4.");
            }
            arena_bot = NULL;
            arena_next_bot_at = get_time() + 4000;
            arena_next_bot_pending = true;
        }
        return;
    }
    if (get_time() < arena_next_bot_at) {
        return;
    }
    arena_next_bot_pending = false;
    arena_heal_player();
    arena_spawn_bot();
}

} // namespace fallout
