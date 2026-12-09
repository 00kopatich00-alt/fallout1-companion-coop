#include "game/cheats.h"
#include "game/protinst.h"
#include "game/gmouse.h"
#include "game/improve.h"
#include "plib/gnw/input.h"
#include "game/coop_autotest.h"
#include "game/achieve.h"
#include "game/gfx.h"
#include "game/gfx_hdtool.h"
#include "game/coopserver.h"

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "game/gconfig.h"

#include <SDL.h>

#include "game/actions.h"
#include "game/anim.h"
#include "game/arena.h"
#include "game/game.h"
#include "game/survival.h"
#include "game/gdialog.h"
#include "game/npcs.h"
#include "game/pipboy.h"
#include "game/places.h"
#include "game/worldmap.h"
#include "game/combat.h"
#include "game/combatai.h"
#include "game/combat_defs.h"
#include "game/coopnet.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/gmouse.h"
#include "game/intface.h"
#include "game/gmovie.h"
#include "game/inventry.h"
#include "game/map.h"
#include "game/mapedit.h"
#include "game/object.h"
#include "game/party.h"
#include "game/perk.h"
#include "game/proto.h"
#include "game/proto_types.h"
#include "game/queue.h"
#include "game/scripts.h"
#include "game/item.h"
#include "game/mapcfg.h"
#include "game/light.h"
#include "game/stat.h"
#include "game/loadsave.h"
#include "game/gamemode.h"
#include "game/gsound.h"
#include "game/intface.h"
#include "game/tile.h"
#include "game/trait.h"
#include "platform_compat.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/kb.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/svga.h"

namespace fallout {

// The object and tile a two-step feature test (push, door) looks at again.
static Object* g_testObject = NULL;
static int g_testTile = -1;


namespace {

enum StepKind {
    STEP_KEY_DOWN,
    STEP_KEY_UP,
    STEP_MOUSE_MOVE,
    STEP_MOUSE_BUTTONS,
};

struct Step {
    uint32_t delayMs; // wait this long after the previous step before doing this one
    StepKind kind;
    int a;
    int b;
};

bool g_active = false;
bool g_hidden = false;
bool g_havePos = false;
int g_calledShot = -1;
int g_posX = 0;
int g_posY = 0;
bool g_started = false;
bool g_inTick = false;
// How many script commands are being executed right now (a command can start a screen with its own
// input loop -- a death scene, a conversation -- and that loop must still be able to run the rest of
// the script, otherwise the game waits for a key the script can never press).
int g_commandDepth = 0;

std::vector<std::string> g_lines;
size_t g_next = 0;
std::string g_scriptPath;
std::string g_outDir = "autotest_out";
uint32_t g_timeoutMs = 600000;
uint32_t g_startMs = 0;

uint32_t g_waitUntil = 0;
static int g_pressX = 0; // press_near: where the button went down
static int g_pressY = 0;
std::deque<Step> g_steps;
uint32_t g_stepDue = 0;
int g_buttons = 0;
bool g_abortOnFail = false;
bool g_godMode = false;
static bool g_continueMenu = false; // continue_menu: the co-op game-over offer shows in this test
bool g_keyHeld[512] = { false }; // keys the script holds down (see autotest_key_held())

// Where the log stood when the script last pressed or clicked something: a wait_for after it also
// sees what the press itself caused (loading a save prints its lines before the next command runs).
size_t g_actionMark = 0;
bool g_haveActionMark = false;

// wait_for <ms> <text>
bool g_waitingFor = false;
std::string g_waitText;
size_t g_waitMark = 0;
uint32_t g_waitDeadline = 0;

// The tail of everything the engine wrote to its debug log while the script runs.
std::string g_log;
size_t g_logDropped = 0;

int g_pass = 0;
int g_fail = 0;
int g_failShots = 0;
FILE* g_result = NULL;

size_t log_position()
{
    return g_logDropped + g_log.size();
}

bool log_contains_since(const std::string& text, size_t absoluteMark)
{
    size_t from = absoluteMark > g_logDropped ? absoluteMark - g_logDropped : 0;
    if (from > g_log.size()) {
        return false;
    }
    return g_log.find(text, from) != std::string::npos;
}

void result_line(const char* format, ...)
{
    char text[600];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);

    if (g_result != NULL) {
        fprintf(g_result, "%s\n", text);
        fflush(g_result);
    }
    debug_printf("\nAutotest: %s\n", text);
}

bool save_screenshot(const std::string& name)
{
    if (gSdlSurface == NULL) {
        return false;
    }
    std::string path = g_outDir + "/" + name + ".bmp";
    return SDL_SaveBMP(gSdlSurface, path.c_str()) == 0;
}

void check_failed(const std::string& what)
{
    g_fail++;
    result_line("FAIL %s", what.c_str());
    char name[40];
    snprintf(name, sizeof(name), "fail_%d", ++g_failShots);
    save_screenshot(name);
}

void check_passed(const std::string& what)
{
    g_pass++;
    result_line("PASS %s", what.c_str());
}

[[noreturn]] void finish(int code)
{
    result_line("SUMMARY pass=%d fail=%d exit=%d seconds=%u", g_pass, g_fail, code, (SDL_GetTicks() - g_startMs) / 1000);
    if (g_result != NULL) {
        fclose(g_result);
        g_result = NULL;
    }
    // Leave at once: the engine's own shutdown needs a player and a window.
    std::_Exit(code);
}

int scancode_for(const std::string& name)
{
    if (name.size() == 1) {
        char c = name[0];
        if (c >= 'a' && c <= 'z') return SDL_SCANCODE_A + (c - 'a');
        if (c >= 'A' && c <= 'Z') return SDL_SCANCODE_A + (c - 'A');
        if (c >= '1' && c <= '9') return SDL_SCANCODE_1 + (c - '1');
        if (c == '0') return SDL_SCANCODE_0;
        if (c == '.') return SDL_SCANCODE_PERIOD;
        if (c == '-') return SDL_SCANCODE_MINUS;
        if (c == ' ') return SDL_SCANCODE_SPACE;
        if (c == '=') return SDL_SCANCODE_EQUALS;
        if (c == ',') return SDL_SCANCODE_COMMA;
        return -1;
    }
    struct Named {
        const char* name;
        int code;
    };
    static const Named named[] = {
        { "enter", SDL_SCANCODE_RETURN }, { "return", SDL_SCANCODE_RETURN },
        { "esc", SDL_SCANCODE_ESCAPE }, { "escape", SDL_SCANCODE_ESCAPE },
        { "space", SDL_SCANCODE_SPACE }, { "tab", SDL_SCANCODE_TAB },
        { "backspace", SDL_SCANCODE_BACKSPACE }, { "delete", SDL_SCANCODE_DELETE },
        { "up", SDL_SCANCODE_UP }, { "down", SDL_SCANCODE_DOWN },
        { "left", SDL_SCANCODE_LEFT }, { "right", SDL_SCANCODE_RIGHT },
        { "home", SDL_SCANCODE_HOME }, { "end", SDL_SCANCODE_END },
        { "pageup", SDL_SCANCODE_PAGEUP }, { "pagedown", SDL_SCANCODE_PAGEDOWN },
        { "period", SDL_SCANCODE_PERIOD }, { "dot", SDL_SCANCODE_PERIOD },
        { "minus", SDL_SCANCODE_MINUS }, { "plus", SDL_SCANCODE_EQUALS },
        { "shift", SDL_SCANCODE_LSHIFT }, { "ctrl", SDL_SCANCODE_LCTRL }, { "alt", SDL_SCANCODE_LALT },
        { "f1", SDL_SCANCODE_F1 }, { "f2", SDL_SCANCODE_F2 }, { "f3", SDL_SCANCODE_F3 },
        { "f4", SDL_SCANCODE_F4 }, { "f5", SDL_SCANCODE_F5 }, { "f6", SDL_SCANCODE_F6 },
        { "f7", SDL_SCANCODE_F7 }, { "f8", SDL_SCANCODE_F8 }, { "f9", SDL_SCANCODE_F9 },
        { "f10", SDL_SCANCODE_F10 }, { "f11", SDL_SCANCODE_F11 }, { "f12", SDL_SCANCODE_F12 },
    };
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        if (name == named[i].name) {
            return named[i].code;
        }
    }
    return -1;
}

void queue_key(int scancode, uint32_t holdMs, uint32_t delayBefore = 0)
{
    g_actionMark = log_position();
    g_haveActionMark = true;
    g_steps.push_back({ delayBefore, STEP_KEY_DOWN, scancode, 0 });
    g_steps.push_back({ holdMs, STEP_KEY_UP, scancode, 0 });
}

void queue_click(int x, int y, int button, bool twice)
{
    g_actionMark = log_position();
    g_haveActionMark = true;
    g_steps.push_back({ 0, STEP_MOUSE_MOVE, x, y });
    for (int i = 0; i < (twice ? 2 : 1); i++) {
        g_steps.push_back({ i == 0 ? 250u : 120u, STEP_MOUSE_BUTTONS, button, 0 });
        g_steps.push_back({ 180, STEP_MOUSE_BUTTONS, 0, 0 });
    }
}

void apply_step(const Step& step)
{
    switch (step.kind) {
    case STEP_KEY_DOWN:
    case STEP_KEY_UP: {
        KeyboardData data;
        data.key = step.a;
        data.down = step.kind == STEP_KEY_DOWN ? 1 : 0;
        kb_simulate_key(&data);
        if (step.a >= 0 && step.a < 512) {
            g_keyHeld[step.a] = data.down != 0;
        }
        break;
    }
    case STEP_MOUSE_MOVE: {
        int x, y;
        mouse_get_position(&x, &y);
        mouse_simulate_input(step.a - x, step.b - y, g_buttons);
        break;
    }
    case STEP_MOUSE_BUTTONS:
        g_buttons = step.a;
        mouse_set_injected_hold(g_buttons != 0 && step.b == 1);
        mouse_simulate_input(0, 0, g_buttons);
        break;
    }
}

std::vector<std::string> split_words(const std::string& line)
{
    std::vector<std::string> words;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
        size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') i++;
        if (i > start) {
            words.push_back(line.substr(start, i - start));
        }
    }
    return words;
}

// The text after the first `skip` words of the line.
std::string rest_of_line(const std::string& line, size_t skip)
{
    size_t i = 0;
    for (size_t w = 0; w < skip; w++) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') i++;
    }
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
    return line.substr(i);
}

int perk_for_name(const std::string& name)
{
    struct Named {
        const char* name;
        int perk;
    };
    static const Named names[] = {
        { "bonus_hth_attacks", PERK_BONUS_HTH_ATTACKS }, { "bonus_hth_damage", PERK_BONUS_HTH_DAMAGE },
        { "bonus_move", PERK_BONUS_MOVE }, { "bonus_ranged_damage", PERK_BONUS_RANGED_DAMAGE },
        { "bonus_rate_of_fire", PERK_BONUS_RATE_OF_FIRE }, { "more_criticals", PERK_MORE_CRITICALS },
        { "toughness", PERK_TOUGHNESS }, { "sharpshooter", PERK_SHARPSHOOTER },
        { "better_criticals", PERK_BETTER_CRITICALS }, { "slayer", PERK_SLAYER },
        { "sniper", PERK_SNIPER }, { "action_boy", PERK_ACTION_BOY },
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (name == names[i].name) {
            return names[i].perk;
        }
    }
    return atoi(name.c_str()) > 0 ? atoi(name.c_str()) : -1;
}

int trait_for_name(const std::string& name)
{
    struct Named {
        const char* name;
        int trait;
    };
    static const Named names[] = {
        { "fast_metabolism", TRAIT_FAST_METABOLISM }, { "bruiser", TRAIT_BRUISER }, { "small_frame", TRAIT_SMALL_FRAME },
        { "one_hander", TRAIT_ONE_HANDER }, { "finesse", TRAIT_FINESSE }, { "kamikaze", TRAIT_KAMIKAZE },
        { "heavy_handed", TRAIT_HEAVY_HANDED }, { "fast_shot", TRAIT_FAST_SHOT }, { "bloody_mess", TRAIT_BLOODY_MESS },
        { "jinxed", TRAIT_JINXED }, { "good_natured", TRAIT_GOOD_NATURED }, { "chem_reliant", TRAIT_CHEM_RELIANT },
        { "chem_resistant", TRAIT_CHEM_RESISTANT }, { "night_person", TRAIT_NIGHT_PERSON }, { "skilled", TRAIT_SKILLED },
        { "gifted", TRAIT_GIFTED },
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (name == names[i].name) {
            return names[i].trait;
        }
    }
    return -1;
}

// ---- explore <seconds> [seed]: a bot that plays on its own (travel the world map, fight what it meets, leave
// every map by an exit grid) so a long run shows crashes, hangs and desyncs in encounters and special places.
uint32_t g_exploreUntil = 0;
uint32_t g_exploreNext = 0;
uint32_t g_exploreNote = 0;
uint32_t g_exploreRng = 12345;
int g_exploreDecisions = 0;
int g_exploreCombatRounds = 0;
int g_exploreCombats = 0;
int g_exploreShots = 0;
int g_exploreDialogKeys = 0;
int g_exploreIdleRounds = 0;
int g_exploreLastTile = -1;
bool g_exploreWasCombat = false;
char g_exploreLastMap[20] = "";
std::vector<std::string> g_exploreMaps;
// Lines the bot wants run next, ahead of the script's own.
std::deque<std::string> g_injected;

// A test script's (UTF-8) text in the game's codepage (Russian letters as Windows-1251).
static std::string autotest_game_text(const std::string& utf8)
{
    while (text_input_take() != -1) {
    }
    text_input_add_utf8(utf8.c_str());
    std::string text;
    int ch;
    while ((ch = text_input_take()) != -1) {
        text += static_cast<char>(ch);
    }
    return text;
}

int explore_random(int limit)
{
    g_exploreRng = g_exploreRng * 1664525u + 1013904223u;
    return static_cast<int>((g_exploreRng >> 8) % static_cast<uint32_t>(limit));
}

Object* explore_find_enemy()
{
    Object* best = NULL;
    int bestDistance = 1 << 30;
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1
            || (o->flags & OBJECT_HIDDEN) != 0 || critter_is_dead(o) || o->data.critter.combat.team == obj_dude->data.critter.combat.team) {
            continue;
        }
        Rect visible;
        obj_bound(o, &visible);
        int cx = (visible.ulx + visible.lrx) / 2;
        int cy = (visible.uly + visible.lry) / 2;
        if (cx < 20 || cx > 620 || cy < 20 || cy > 360) {
            continue;
        }
        int d = tile_dist(o->tile, obj_dude->tile);
        if (d < bestDistance) {
            bestDistance = d;
            best = o;
        }
    }
    return best;
}

Object* explore_nearest_exit(Object* me, bool anyOne)
{
    Object* best = NULL;
    int bestDistance = 1 << 30;
    int seen = 0;
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        if (FID_TYPE(o->fid) != OBJ_TYPE_MISC || o->pid < 0x5000010 || o->pid > 0x5000017 || o->tile == -1) {
            continue;
        }
        if (anyOne) {
            seen++;
            if (explore_random(seen) == 0) {
                best = o;
            }
            continue;
        }
        // Exits to the world map first (map 0 / -1 / -2), then everything else: the nearest exit
        // alone kept the bot walking between two town maps forever.
        int d = tile_dist(o->tile, me->tile);
        if (o->data.misc.map > 0) {
            d += 1000;
        }
        if (d < bestDistance) {
            bestDistance = d;
            best = o;
        }
    }
    return best;
}

int explore_run_to(int tile)
{
    register_begin(ANIMATION_REQUEST_RESERVED);
    register_object_run_to_tile(obj_dude, tile, obj_dude->elevation, -1, 0);
    return register_end();
}

void explore_inject(const char* line)
{
    g_injected.push_back(line);
}

void explore_decide(uint32_t now)
{
    bool client = coopnet_get_role() == CoopRole::Client;
    g_godMode = true;
    g_exploreDecisions++;

    // A new map: note it, and keep a picture of the first ones.
    if (map_data.name[0] != '\0' && strcmp(map_data.name, g_exploreLastMap) != 0) {
        snprintf(g_exploreLastMap, sizeof(g_exploreLastMap), "%s", map_data.name);
        g_exploreMaps.push_back(g_exploreLastMap);
        result_line("EXPLORE map %s (map number %d, %d combats so far)", g_exploreLastMap, static_cast<int>(g_exploreMaps.size()), g_exploreCombats);
        if (g_exploreShots < 30) {
            char name[48];
            snprintf(name, sizeof(name), "explore_%02d_%s", ++g_exploreShots, g_exploreLastMap);
            save_screenshot(name);
        }
        g_exploreIdleRounds = 0;
    }
    if (now - g_exploreNote > 60000) {
        g_exploreNote = now;
        result_line("EXPLORE alive: map %s, combat %d, world map %d, %d decisions", g_exploreLastMap, isInCombat() ? 1 : 0, world_map_screen_open() ? 1 : 0, g_exploreDecisions);
    }

    bool combat = isInCombat() || (client && coopnet_is_client_in_synced_combat());
    if (combat && !g_exploreWasCombat) {
        g_exploreCombats++;
        g_exploreCombatRounds = 0;
        result_line("EXPLORE combat %d begins on %s", g_exploreCombats, g_exploreLastMap);
    }
    g_exploreWasCombat = combat;

    if (!client && town_map_screen_open()) {
        // The town map comes before the world map when leaving a town: its world-map button goes on.
        explore_inject("click 527 446");
        explore_inject("wait 3000");
        return;
    }

    if (!client && world_map_screen_open()) {
        // Travel somewhere else on the map (the party dot's own surroundings enter a local map).
        char line[48];
        snprintf(line, sizeof(line), "click %d %d", 60 + explore_random(380), 60 + explore_random(360));
        explore_inject(line);
        explore_inject("wait 9000");
        return;
    }

    if (!client && dialog_active()) {
        // Easter eggs and strangers talk: answer, and leave if it drags on.
        if (++g_exploreDialogKeys > 24) {
            explore_inject("key esc");
        } else {
            const char* keys[] = { "key 1", "key 2", "key 1", "key 3" };
            explore_inject(keys[explore_random(4)]);
        }
        explore_inject("wait 1500");
        return;
    }
    g_exploreDialogKeys = 0;

    if (combat) {
        bool myTurn = client ? coopnet_is_companion_turn_active() : combat_whose_turn() == obj_dude;
        if (!myTurn) {
            return;
        }
        g_exploreCombatRounds++;
        // A fight that drags on: the host walks out of it through an exit grid (leaving mid-fight is
        // allowed and is worth testing anyway), so one long encounter can't eat the whole run.
        Object* fightExit = !client && g_exploreCombatRounds > 12 ? explore_nearest_exit(obj_dude, false) : NULL;
        if (fightExit != NULL) {
            int target = fightExit->tile;
            int hop = obj_dude->tile;
            for (int step = 0; step < 12 && hop != target; step++) {
                int next = tile_num_in_direction(hop, tile_dir(hop, target), 1);
                if (next < 0 || next >= 40000) {
                    break;
                }
                hop = next;
            }
            if (g_exploreCombatRounds == 13) {
                result_line("EXPLORE leaving a long fight on %s through the exit at tile %d", g_exploreLastMap, target);
            }
            register_begin(ANIMATION_REQUEST_RESERVED);
            register_object_move_to_tile(obj_dude, hop, obj_dude->elevation, obj_dude->data.critter.combat.ap, 0);
            register_end();
            explore_inject("wait 4000");
            explore_inject("key space");
            explore_inject("wait 3000");
            return;
        }
        // The last shot was refused for lack of action points: end the turn like a player would.
        static size_t attackMark = 0;
        bool outOfAp = attackMark != 0 && (log_contains_since("attack not sent", attackMark) || log_contains_since("check=3", attackMark));
        attackMark = 0;
        if (!outOfAp && g_exploreCombatRounds % 5 != 0 && explore_find_enemy() != NULL) {
            attackMark = log_position();
            explore_inject("cursor attack");
            explore_inject("hover_enemy");
            explore_inject("wait 900");
            explore_inject("click_here");
            explore_inject("wait 5000");
        } else {
            explore_inject("key space");
            explore_inject("wait 3500");
        }
        return;
    }

    if (client) {
        // Between fights the friend walks after the host like a player would (its character only
        // moves when told to, so without this it stayed behind and missed every fight).
        Object* me = coopnet_get_view_companion();
        if (me != NULL && obj_dude != NULL && me->elevation == obj_dude->elevation && !anim_busy(me)
            && tile_dist(me->tile, obj_dude->tile) > 4 && !world_map_screen_open()) {
            int target = tile_num_in_direction(obj_dude->tile, explore_random(6), 2);
            coopnet_on_client_click(target >= 0 ? target : obj_dude->tile);
            explore_inject("wait 2000");
        }
        return;
    }

    // Peaceful on a map: go to the nearest exit grid; if that goes nowhere, stroll somewhere else first.
    int anim = FID_ANIM_TYPE(obj_dude->fid);
    if (g_exploreDecisions < 16) {
        result_line("EXPLORE decision %d: my tile %d, anim %d, offset %d,%d, combat %d", g_exploreDecisions, obj_dude->tile, anim, obj_dude->x, obj_dude->y, isInCombat() ? 1 : 0);
    }
    if (anim == ANIM_WALK || anim == ANIM_RUNNING) {
        return;
    }
    if (obj_dude->tile == g_exploreLastTile) {
        g_exploreIdleRounds++;
    } else {
        g_exploreIdleRounds = 0;
    }
    g_exploreLastTile = obj_dude->tile;

    Object* exitObj = explore_nearest_exit(obj_dude, false);
    if (exitObj != NULL && g_exploreIdleRounds < 3) {
        // The engine's path search gives up on long paths: head for a far exit in hops.
        int target = exitObj->tile;
        if (tile_dist(obj_dude->tile, target) > 14) {
            int hop = obj_dude->tile;
            for (int step = 0; step < 12; step++) {
                int next = tile_num_in_direction(hop, tile_dir(hop, target), 1);
                if (next < 0 || next >= 40000) {
                    break;
                }
                hop = next;
            }
            target = hop;
        }
        int rc = explore_run_to(target);
        if (g_exploreDecisions % 10 == 0 || rc != 0) {
            result_line("EXPLORE run to exit tile %d, %d tiles away from tile %d: rc %d, idle rounds %d", exitObj->tile, tile_dist(exitObj->tile, obj_dude->tile), obj_dude->tile, rc, g_exploreIdleRounds);
        }
    } else {
        if (exitObj == NULL && g_exploreDecisions % 10 == 0) {
            result_line("EXPLORE no exit grid on %s", g_exploreLastMap);
        }
        int tile = obj_dude->tile + (explore_random(21) - 10) + 200 * (explore_random(21) - 10);
        if (tile >= 0 && tile < 40000) {
            explore_run_to(tile);
        }
        if (g_exploreIdleRounds > 5) {
            g_exploreIdleRounds = 0;
        }
    }
    explore_inject("wait 2500");
}

void explore_finish()
{
    std::string maps;
    for (size_t i = 0; i < g_exploreMaps.size(); i++) {
        maps += (i == 0 ? "" : ", ") + g_exploreMaps[i];
    }
    result_line("EXPLORE done: %d maps visited (%s), %d combats, %d decisions", static_cast<int>(g_exploreMaps.size()), maps.c_str(), g_exploreCombats, g_exploreDecisions);
    check_passed("explore finished");
}

// "dude", "companion" (friend 1's character) or "companionN" (friend N's, on the host).
// The last scenery place_scenery put down (rope_hole, use_item_on, use_scenery).
static Object* autotest_scenery = NULL;

// The last character spawn_follower added (wield follower ...).
static Object* autotest_follower = NULL;

// Takes an object off the map the way the map editor does (its pending animations and combat place too).
static void autotest_erase(Object* object)
{
    if (object == autotest_scenery) {
        autotest_scenery = NULL;
    }
    if (PID_TYPE(object->pid) == OBJ_TYPE_CRITTER) {
        combat_delete_critter(object);
    }
    // Its script goes with it: left behind with no object, it hangs the game when the map is left (the script
    // list's clean-up never ends).
    if (object->sid != -1) {
        scr_remove(object->sid);
        object->sid = -1;
    }
    register_clear(object);
    Rect rect;
    obj_erase_object(object, &rect);
}

// "companion": the friend's character -- on the host, the first seat that has one (a friend whose name isn't the
// save's record for seat 1 sits in seat 2: that seat is kept for its own character).
static Object* autotest_any_companion()
{
    for (int slot = 0; slot < 8; slot++) {
        Object* who = coopnet_get_companion_slot(slot);
        if (who != NULL) {
            return who;
        }
    }
    return coopnet_get_companion();
}

static Object* autotest_target(const std::string& name)
{
    if (name == "dude") {
        return obj_dude;
    }
    if (name == "follower") {
        return autotest_follower;
    }
    if (name.size() > 9 && name.compare(0, 9, "companion") == 0) {
        return coopnet_get_companion_slot(atoi(name.c_str() + 9) - 1);
    }
    return autotest_any_companion();
}

// Coop: the newer commands (execute_line()'s else-if chain had grown past the compiler's limit). True: handled.
// The newer test commands (the else-if chain below got too long for the compiler).
static bool execute_extra_command2(const std::string& cmd, const std::vector<std::string>& w)
{
    if (cmd == "put" && w.size() >= 3) {
        // put <dude|companion|companionN> <tile>: that player stands there (this elevation), at once.
        Object* who = autotest_target(w[1]);
        int tile = atoi(w[2].c_str());
        if (who == NULL) {
            check_failed("put: no " + w[1]);
        } else {
            Rect rect;
            register_clear(who);
            obj_move_to_tile(who, tile, obj_dude->elevation, &rect);
            if (who == obj_dude) {
                tile_set_center(obj_dude->tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
            }
            tile_refresh_display();
            check_passed("put " + w[1] + " " + w[2]);
        }
        return true;
    }
    if (cmd == "script_pay" && w.size() >= 3) {
        // script_pay <script name> <caps>: as if that script paid the player (item_caps_adjust on dude_obj).
        int amount = atoi(w[2].c_str());
        item_caps_adjust(obj_dude, amount);
        std::string path = "scripts\\" + w[1] + ".int";
        coopnet_script_paid_dude(path.c_str(), amount);
        check_passed("script_pay " + w[1]);
        return true;
    }
    if (cmd == "caps" && w.size() >= 2) {
        // caps <dude|companion>: how many caps that player carries (a NOTE line "caps <who> <n>").
        Object* who = autotest_target(w[1]);
        result_line("NOTE caps %s %d", w[1].c_str(), who != NULL ? item_caps_total(who) : -1);
        check_passed("caps " + w[1]);
        return true;
    }
    if (cmd == "use_table" && w.size() >= 3) {
        // use_table <dude|companion> <tile>: that player uses the scenery on that tile (a casino table).
        Object* who = autotest_target(w[1]);
        Object* table = NULL;
        int tile = atoi(w[2].c_str());
        for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile == tile && FID_TYPE(o->fid) == OBJ_TYPE_SCENERY) {
                table = o;
            }
        }
        if (who == NULL || table == NULL) {
            check_failed("use_table: nobody or nothing there");
        } else {
            obj_use(who, table);
            check_passed("use_table " + w[1] + " " + w[2]);
        }
        return true;
    }
    if (cmd == "friend_talk") {
        // A click on the other player's character (a friend clicks the host's, the host clicks the first friend's).
        Object* target = coopnet_get_role() == CoopRole::Client ? obj_dude : coopnet_get_companion_slot(0);
        if (coopnet_ptalk_click(target)) {
            check_passed("friend_talk");
        } else {
            check_failed("friend_talk: not another player");
        }
        return true;
    }
    if (cmd == "review") {
        // The conversation's Review button (pressed on the next main loop pass).
        gdialog_test_press_review();
        check_passed("review");
        return true;
    }
    if (cmd == "about" && coopnet_get_role() == CoopRole::Client) {
        // A friend presses the conversation's "Tell me about" button.
        coopnet_on_client_dialogue_command(3);
        check_passed("about");
        return true;
    }
    if (cmd == "friend_steal_new" && w.size() >= 4) {
        // friend_steal_new <critter pid> <item pid> <quantity>: a living character 2 hexes from the player carrying
        // those items; the first friend uses Steal on it.
        Object* critter = NULL;
        Object* item = NULL;
        if (obj_pid_new(&critter, atoi(w[1].c_str())) == -1 || critter == NULL) {
            check_failed("friend_steal_new: no critter");
            return true;
        }
        obj_move_to_tile(critter, tile_num_in_direction(obj_dude->tile, 2, 2), obj_dude->elevation, NULL);
        if (obj_pid_new(&item, atoi(w[2].c_str())) != -1 && item != NULL) {
            item_add_force(critter, item, atoi(w[3].c_str()));
            obj_disconnect(item, NULL);
        }
        result_line("NOTE friend_steal_new: character id %d at %d", critter->id, critter->tile);
        coopnet_autotest_friend_skill(critter, SKILL_STEAL);
        check_passed("friend_steal_new");
        return true;
    }
    if (cmd == "seen_by") {
        // seen_by: does the nearest NPC notice the first friend's character (its sneaking counted), and from how far.
        Object* body = coopnet_get_companion_slot(0);
        Object* best = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); body != NULL && o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || o == body || critter_is_dead(o) || coopnet_is_companion(o)) {
                continue;
            }
            int d = obj_dist(o, body);
            if (d < bestDistance) {
                bestDistance = d;
                best = o;
            }
        }
        if (best != NULL) {
            result_line("NOTE seen_by: NPC pid %d at %d hexes sees the friend: %d (friend sneaking %d, unseen %d)", best->pid, bestDistance,
                is_within_perception(best, body) ? 1 : 0, coopnet_critter_sneaking(body) ? 1 : 0, coopnet_critter_sneak_working(body) ? 1 : 0);
        }
        return true;
    }
    if (cmd == "loot_take_all") {
        coopnet_autotest_loot_take_all();
        check_passed("loot_take_all");
        return true;
    }
    if (cmd == "friend_loot_new" && w.size() >= 4) {
        // friend_loot_new <critter pid> <item pid> <quantity>: a body 3 hexes from the player holding those items;
        // the first friend loots it (as its click would).
        Object* critter = NULL;
        Object* item = NULL;
        if (obj_pid_new(&critter, atoi(w[1].c_str())) == -1 || critter == NULL) {
            check_failed("friend_loot_new: no critter");
            return true;
        }
        obj_move_to_tile(critter, tile_num_in_direction(obj_dude->tile, 2, 3), obj_dude->elevation, NULL);
        critter_kill(critter, -1, true);
        if (obj_pid_new(&item, atoi(w[2].c_str())) != -1 && item != NULL) {
            item_add_force(critter, item, atoi(w[3].c_str()));
            obj_disconnect(item, NULL);
        }
        result_line("NOTE friend_loot_new: body id %d at %d", critter->id, critter->tile);
        coopnet_autotest_friend_loot(critter);
        check_passed("friend_loot_new");
        return true;
    }
    if (cmd == "hurt_talker" && w.size() >= 2) {
        // hurt_talker <hit points>: whoever the conversation is with loses that many (as if another player hit them).
        if (dialog_target != NULL && FID_TYPE(dialog_target->fid) == OBJ_TYPE_CRITTER) {
            critter_adjust_hits(dialog_target, -atoi(w[1].c_str()));
            check_passed("hurt_talker " + w[1]);
        } else {
            check_failed("hurt_talker: no conversation");
        }
        return true;
    }
    if (cmd == "editor_floor" && w.size() >= 2) {
        // editor_floor <picture> [mix]: the editor's GROUND tab with that floor picked (PLACE tool).
        mapedit_test_pick_floor(atoi(w[1].c_str()), w.size() >= 3 && w[2] == "mix");
        check_passed("editor_floor " + w[1]);
        return true;
    }
    if (cmd == "hold" && w.size() >= 3) {
        // hold <shift|ctrl|alt> <on|off>: the key counts as held (Shift+drag in the editor...).
        int code = w[1] == "shift" ? SDL_SCANCODE_LSHIFT : (w[1] == "ctrl" ? SDL_SCANCODE_LCTRL : SDL_SCANCODE_LALT);
        keys[code] = w[2] == "on" ? KEY_STATE_DOWN : KEY_STATE_UP;
        check_passed("hold " + w[1] + " " + w[2]);
        return true;
    }
    if (cmd == "clock" && w.size() >= 2) {
        // clock <HHMM>: the clock set to that time of the same day (for pictures of the light at a known hour).
        int hhmm = atoi(w[1].c_str());
        unsigned int day = game_time() / (GAME_TIME_TICKS_PER_HOUR * 24);
        set_game_time(static_cast<int>(day * GAME_TIME_TICKS_PER_HOUR * 24 + (hhmm / 100) * GAME_TIME_TICKS_PER_HOUR
            + (hhmm % 100) * (GAME_TIME_TICKS_PER_HOUR / 60)));
        result_line("NOTE clock %04d", game_time_hour());
        check_passed("clock " + w[1]);
        return true;
    }
    if (cmd == "gfx_source" && w.size() >= 2) {
        // gfx_source <kind>: the view centred on the first light source of that kind (lamp, fire, screen, glow, sign,
        // slime) on this map.
        int count = gfx_center_on_source(w[1].c_str());
        result_line("NOTE gfx_source %s: %d on the map", w[1].c_str(), count);
        check_passed("gfx_source " + w[1]);
        return true;
    }
    if (cmd == "my_walk" && w.size() >= 2) {
        // my_walk <hexes>: a friend clicks that many hexes to the left of its own character (it walks there).
        Object* me = coopnet_get_view_companion();
        if (me == NULL) {
            check_failed("my_walk: not a friend");
            return true;
        }
        int target = me->tile;
        for (int step = 0; step < atoi(w[1].c_str()); step++) {
            target = tile_num_in_direction(target, 4, 1);
        }
        result_line("NOTE my_walk from %d to %d", me->tile, target);
        coopnet_on_client_click(target);
        check_passed("my_walk");
        return true;
    }
    if (cmd == "my_tile") {
        Object* me = coopnet_get_view_companion();
        result_line("NOTE my_tile %d", me != NULL ? me->tile : -1);
        return true;
    }
    if (cmd == "stack_friend") {
        // stack_friend: the first friend's character is put on the player's own hex (as random encounters did).
        Object* body = coopnet_get_companion_slot(0);
        if (body == NULL) {
            check_failed("stack_friend: no friend");
        } else {
            Rect rect;
            obj_move_to_tile(body, obj_dude->tile, obj_dude->elevation, &rect);
            result_line("NOTE stack_friend: friend on tile %d (the player's)", obj_dude->tile);
            check_passed("stack_friend");
        }
        return true;
    }
    if (cmd == "friend_tile") {
        // friend_tile: where the first friend's character stands, and whether that is the player's hex.
        Object* body = coopnet_get_companion_slot(0);
        if (body != NULL) {
            result_line("NOTE friend_tile %d, player %d, %s", body->tile, obj_dude->tile, body->tile == obj_dude->tile ? "STACKED" : "apart");
        }
        return true;
    }
    if (cmd == "hexes") {
        // hexes: how many hex-cursor objects (the red outline under the mouse) are on the map -- there must be one.
        int count = 0;
        int fid = obj_mouse_flat != NULL ? obj_mouse_flat->fid : -1;
        for (int elevation = 0; elevation < ELEVATION_COUNT; elevation++) {
            for (Object* o = obj_find_first_at(elevation); o != NULL; o = obj_find_next_at()) {
                if ((o->fid & 0xFFFFFF) == (fid & 0xFFFFFF)) {
                    result_line("NOTE hex cursor object %p tile %d elevation %d hidden %d %s", (void*)o, o->tile, elevation,
                        (o->flags & OBJECT_HIDDEN) != 0 ? 1 : 0, o == obj_mouse_flat ? "(the current one)" : "(LEFT OVER)");
                    count++;
                }
            }
        }
        result_line("NOTE hexes: %d", count);
        return true;
    }
    if (cmd == "language" && w.size() >= 2) {
        // language <english|russian>: switched as the settings screen switches it (all text again at once).
        config_set_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, w[1].c_str());
        game_apply_language();
        check_passed("language " + w[1]);
        return true;
    }
    if (cmd == "dialog_lines") {
        // dialog_lines: the conversation's reply and answers as shown (Coop-dialoglines lines in the log).
        gdialog_log_lines();
        check_passed("dialog_lines");
        return true;
    }
    if (cmd == "use_carried" && w.size() >= 2) {
        // use_carried <pid>: the player uses that item from the inventory (as its Use does); notes if it is still carried.
        int pid = atoi(w[1].c_str());
        Object* item = NULL;
        Inventory* inventory = &(obj_dude->data.inventory);
        for (int i = 0; i < inventory->length; i++) {
            if (inventory->items[i].item != NULL && inventory->items[i].item->pid == pid) {
                item = inventory->items[i].item;
            }
        }
        if (item == NULL) {
            check_failed("use_carried: no item " + w[1] + " carried");
        } else {
            result_line("NOTE use_carried %d: script %d", pid, item->sid);
            obj_use_item(obj_dude, item);
            result_line("NOTE use_carried %d: still carried %d", pid, inven_pid_is_carried(obj_dude, pid) ? 1 : 0);
            check_passed("use_carried " + w[1]);
        }
    } else if (cmd == "looks_anywhere") {
        // looks_anywhere: hero looks outside Fixt too (for the co-op test folders).
        game_mode_looks_anywhere = true;
        check_passed("looks_anywhere");
    } else if (cmd == "looks_report") {
        // looks_report: the body art every player character is drawn with on this PC (Coop-looksreport lines).
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER) {
                continue;
            }
            bool player = o == obj_dude || o == coopnet_get_view_companion() || coopnet_is_friend_character(o);
            if (!player) {
                continue;
            }
            char* name = art_get_name(o->fid);
            result_line("NOTE looks_report: %s%s -> %s", critter_name(o), o == obj_dude ? " (obj_dude)" : "",
                name != NULL ? name : "?");
            debug_printf("\nCoop-looksreport: %s -> %s\n", critter_name(o), name != NULL ? name : "?");
        }
        check_passed("looks_report");
    } else if (cmd == "name_color" && w.size() >= 2) {
        // name_color <0..6>: this player's name colour, as the F9 menu's N sets it.
        coopnet_set_my_name_color(atoi(w[1].c_str()));
        check_passed("name_color");
    } else if (cmd == "names_report") {
        // names_report: the colour (colorTable index) of every player's name label on this PC (Coop-namesreport lines).
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER) {
                continue;
            }
            int color = coopnet_name_label_color(o);
            if (color < 0) {
                continue;
            }
            const char* who = o == obj_dude && coopnet_get_role() == CoopRole::Client ? coopnet_host_name() : critter_name(o);
            const char* friendName = coopnet_friend_name(o);
            if (friendName != NULL) {
                who = friendName;
            }
            result_line("NOTE names_report: %s%s -> %d", who, o == obj_dude ? " (obj_dude)" : "", color);
            debug_printf("\nCoop-namesreport: %s -> %d\n", who, color);
            debug_printf("\nCoop-namesdebug: role %d obj %p pid %x dude %p view %p friend %s\n", (int)coopnet_get_role(), (void*)o, o->pid,
                (void*)obj_dude, (void*)coopnet_get_view_companion(), friendName != NULL ? friendName : "-");
        }
        check_passed("names_report");
    } else if (cmd == "look_of" && w.size() >= 3) {
        // look_of <me|friend|host> <yes|no>: whether that character is drawn in a hero look (its art name LK...).
        Object* who = NULL;
        if (w[1] == "me") {
            who = coopnet_get_role() == CoopRole::Client && coopnet_get_view_companion() != NULL ? coopnet_get_view_companion() : obj_dude;
        } else if (w[1] == "friend") {
            who = coopnet_get_companion_slot(0);
        } else if (w[1] == "host") {
            // On a friend's PC: the host's character (the other player there).
            for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
                if (FID_TYPE(o->fid) == OBJ_TYPE_CRITTER && o != obj_dude && o != coopnet_get_view_companion() && (o->pid == 0x1000000)) {
                    who = o;
                }
            }
        }
        char* name = who != NULL ? art_get_name(who->fid) : NULL;
        bool inLook = name != NULL && strstr(name, "lk") != NULL;
        result_line("NOTE look_of %s: %s", w[1].c_str(), name != NULL ? name : "(nobody)");
        if (inLook == (w[2] == "yes")) {
            check_passed("look_of " + w[1] + " " + w[2]);
        } else {
            check_failed(std::string("look_of ") + w[1] + ": " + (name != NULL ? name : "nobody"));
        }
    } else if (cmd == "hero_look" && w.size() >= 3) {
        // hero_look <0 male|1 female> <look>: as the MALE / FEMALE window's arrows set it (shown at once).
        game_mode_set_hero_look(atoi(w[1].c_str()), atoi(w[2].c_str()));
        check_passed("hero_look " + w[1] + " " + w[2]);
    } else if (cmd == "difficulty" && w.size() >= 3) {
        // difficulty <game 0-2> <combat 0-2>: as the options screen would set them (Hard = 2 2).
        config_set_value(&game_config, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_GAME_DIFFICULTY_KEY, atoi(w[1].c_str()));
        config_set_value(&game_config, GAME_CONFIG_PREFERENCES_KEY, GAME_CONFIG_COMBAT_DIFFICULTY_KEY, atoi(w[2].c_str()));
        check_passed("difficulty " + w[1] + " " + w[2]);
    } else if (cmd == "press" && w.size() >= 3) {
        // press x y: the left button goes down there and stays down (release lets go) -- menus that open while held.
        g_steps.push_back({ 0, STEP_MOUSE_MOVE, atoi(w[1].c_str()), atoi(w[2].c_str()) });
        g_steps.push_back({ 100, STEP_MOUSE_BUTTONS, MOUSE_STATE_LEFT_BUTTON_DOWN, 1 });
    } else if (cmd == "press_near") {
        // press_near: the left button goes down (and stays) on the nearest living character on the screen -- its
        // action menu opens; mouse_rel moves from there.
        static int nearX = 0;
        Object* best = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1
                || (o->flags & OBJECT_HIDDEN) != 0 || critter_is_dead(o)) {
                continue;
            }
            Rect visible;
            obj_bound(o, &visible);
            int cx = (visible.ulx + visible.lrx) / 2;
            int cy = (visible.uly + visible.lry) / 2;
            if (cx < 40 || cx > 560 || cy < 40 || cy > 340) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                best = o;
            }
        }
        (void)nearX;
        if (best == NULL) {
            check_failed("press_near: nobody on the screen");
        } else {
            Rect r;
            obj_bound(best, &r);
            g_pressX = (r.ulx + r.lrx) / 2;
            g_pressY = (r.uly + r.lry) / 2;
            result_line("NOTE press_near pid %d at %d,%d", best->pid, g_pressX, g_pressY);
            g_steps.push_back({ 0, STEP_MOUSE_MOVE, g_pressX, g_pressY });
            g_steps.push_back({ 100, STEP_MOUSE_BUTTONS, MOUSE_STATE_LEFT_BUTTON_DOWN, 1 });
            check_passed("press_near");
        }
    } else if (cmd == "mouse_rel" && w.size() >= 3) {
        g_steps.push_back({ 0, STEP_MOUSE_MOVE, g_pressX + atoi(w[1].c_str()), g_pressY + atoi(w[2].c_str()) });
    } else if (cmd == "menu_show" && w.size() >= 4) {
        // menu_show <x> <y> <highlight>: a character's action menu shown there (gmouse_test_show_menu).
        if (gmouse_test_show_menu(atoi(w[1].c_str()), atoi(w[2].c_str()), atoi(w[3].c_str())) == 0) {
            check_passed("menu_show");
        } else {
            check_failed("menu_show: could not be shown");
        }
    } else if (cmd == "release") {
        g_steps.push_back({ 0, STEP_MOUSE_BUTTONS, 0, 0 });
    } else {
        return false;
    }
    return true;
}

static bool execute_extra_command(const std::string& cmd, const std::vector<std::string>& w)
{
    if (execute_extra_command2(cmd, w)) {
        return true;
    }
    if (cmd == "mark") {
        // mark: later wait_for lines only count what is logged from here on.
        g_actionMark = log_position();
        g_haveActionMark = true;
        check_passed("mark");
    } else if (cmd == "coop_leave") {
        // coop_leave: this PC leaves the session the way the menu does (a host hands the world over).
        g_actionMark = log_position();
        g_haveActionMark = true;
        coopnet_end_session();
        check_passed("coop_leave");
    } else if (cmd == "crash_exit") {
        // crash_exit: the game is gone at once (a crash, the plug pulled): nothing is said to anyone.
        debug_printf("\nAutotest: crash_exit\n");
        fflush(NULL);
        _Exit(3);
    } else if (cmd == "start_server") {
        // start_server: as the co-op screen's V -- a server for this world on this PC, and this game joins it.
        g_actionMark = log_position();
        g_haveActionMark = true;
        if (coopserver_spawn_for_this_world(29999) && coopnet_start_client("127.0.0.1", 29999)) {
            check_passed("start_server");
        } else {
            check_failed("start_server: the server could not be started");
        }
    } else if (cmd == "corpse_here" && w.size() >= 2) {
        // corpse_here <critter pid>: a dead one 3 tiles from the player, and the mouse on it (cursor pictures).
        Object* critter = NULL;
        int tile = tile_num_in_direction(obj_dude->tile, 2, 3);
        if (obj_pid_new(&critter, atoi(w[1].c_str())) != -1 && critter != NULL) {
            Rect rect;
            obj_move_to_tile(critter, tile, obj_dude->elevation, &rect);
            critter_kill(critter, -1, true);
            int x = 0;
            int y = 0;
            tile_coord(critter->tile, &x, &y, critter->elevation);
            g_steps.push_back({ 0, STEP_MOUSE_MOVE, x + 16, y + 8 });
            result_line("NOTE corpse at tile %d, screen %d,%d", critter->tile, x + 16, y + 8);
            check_passed("corpse_here");
        } else {
            check_failed("corpse_here: no critter");
        }
    } else if (cmd == "arrow_mode") {
        // arrow_mode: the right-click arrow (command) cursor, as the player switches to it.
        gmouse_3d_set_mode(GAME_MOUSE_MODE_ARROW);
        check_passed("arrow_mode");
    } else if (cmd == "item_here" && w.size() >= 2) {
        // item_here <item pid>: an item on the ground 3 tiles from the player, and the mouse on it.
        Object* item = NULL;
        int tile = tile_num_in_direction(obj_dude->tile, 4, 3);
        if (obj_pid_new(&item, atoi(w[1].c_str())) != -1 && item != NULL) {
            Rect rect;
            obj_move_to_tile(item, tile, obj_dude->elevation, &rect);
            int x = 0;
            int y = 0;
            tile_coord(item->tile, &x, &y, item->elevation);
            g_steps.push_back({ 0, STEP_MOUSE_MOVE, x + 16, y + 8 });
            result_line("NOTE item at tile %d, screen %d,%d", item->tile, x + 16, y + 8);
            check_passed("item_here");
        } else {
            check_failed("item_here: no item");
        }
    } else if (cmd == "gfx_mode" && w.size() >= 2) {
        // gfx_mode <0|1|2>: the graphics type (original, colours, upscaled).
        gfx_set_mode(atoi(w[1].c_str()));
        check_passed("gfx_mode " + w[1]);
    } else if (cmd == "ambient" && w.size() >= 2) {
        // ambient <percent>: the map's daylight right now (25 = night), for looking at lighting.
        light_set_ambient(LIGHT_LEVEL_MAX * atoi(w[1].c_str()) / 100, true);
        tile_refresh_display();
        check_passed("ambient " + w[1]);
    } else if (cmd == "gfx_lights") {
        // gfx_lights [look]: the light sources here into the log (and the view on the first coloured one).
        int coloured = gfx_debug_lights(w.size() >= 2 && w[1] == "look");
        result_line("NOTE coloured lights: %d", coloured);
        check_passed("gfx_lights");
    } else if (cmd == "shot_lit" && w.size() >= 2) {
        // shot_lit <name>: the picture as it went to the screen (with the graphics type's light), <name>.bmp.
        std::string path = g_outDir + "/" + w[1] + ".bmp";
        if (gfx_save_last_frame(path.c_str())) {
            check_passed("shot_lit " + w[1]);
        } else {
            check_failed("shot_lit: no picture yet");
        }
    } else if (cmd == "doors_near" && w.size() >= 2) {
        // doors_near <radius>: the doors around the player: pid, tile, distance, open or not, blocking or not.
        int radius = atoi(w[1].c_str());
        for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
            if (PID_TYPE(o->pid) != OBJ_TYPE_SCENERY || o->tile < 0) {
                continue;
            }
            Proto* proto = NULL;
            if (proto_ptr(o->pid, &proto) == -1 || proto == NULL || proto->scenery.type != SCENERY_TYPE_DOOR) {
                continue;
            }
            int distance = tile_dist(o->tile, obj_dude->tile);
            if (distance > radius) {
                continue;
            }
            result_line("NOTE door pid %d art %s tile %d distance %d open %d noblock %d frame %d", o->pid, art_get_name(o->fid), o->tile, distance,
                obj_is_open(o) ? 1 : 0, (o->flags & OBJECT_NO_BLOCK) != 0 ? 1 : 0, o->frame);
        }
        result_line("NOTE player at tile %d", obj_dude->tile);
        check_passed("doors_near");
    } else if (cmd == "objects_near" && w.size() >= 3) {
        // objects_near <tile> <radius>: every object around a tile on this elevation (pid, tile, blocks or not).
        int center = atoi(w[1].c_str());
        int radius = atoi(w[2].c_str());
        for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile < 0 || tile_dist(o->tile, center) > radius) {
                continue;
            }
            result_line("NOTE obj pid %d (type %d) tile %d noblock %d flat %d hidden %d", o->pid, PID_TYPE(o->pid), o->tile,
                (o->flags & OBJECT_NO_BLOCK) != 0 ? 1 : 0, (o->flags & OBJECT_FLAT) != 0 ? 1 : 0, (o->flags & OBJECT_HIDDEN) != 0 ? 1 : 0);
        }
        check_passed("objects_near");
    } else if (cmd == "walk_to" && w.size() >= 2) {
        // walk_to <tile>: the player walks there (really, step by step, doors and all).
        int tile = atoi(w[1].c_str());

        register_begin(ANIMATION_REQUEST_RESERVED);
        register_object_move_to_tile(obj_dude, tile, obj_dude->elevation, -1, 0);
        register_end();
        check_passed("walk_to " + w[1]);
    } else if (cmd == "walk_through_door") {
        // walk_through_door: the nearest closed, unlocked door; the player walks to a tile two steps past it.
        Object* best = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
            Proto* proto = NULL;
            if (PID_TYPE(o->pid) != OBJ_TYPE_SCENERY || o->tile < 0 || proto_ptr(o->pid, &proto) == -1 || proto == NULL
                || proto->scenery.type != SCENERY_TYPE_DOOR || obj_is_open(o) || obj_is_locked(o)) {
                continue;
            }
            int distance = tile_dist(o->tile, obj_dude->tile);
            if (distance < bestDistance) {
                bestDistance = distance;
                best = o;
            }
        }
        if (best == NULL) {
            check_failed("walk_through_door: no closed unlocked door here");
        } else {
            int target = tile_num_beyond(obj_dude->tile, best->tile, bestDistance + 2);
            result_line("NOTE door at %d (%d away), walking from %d to %d", best->tile, bestDistance, obj_dude->tile, target);
            register_begin(ANIMATION_REQUEST_RESERVED);
            register_object_move_to_tile(obj_dude, target, obj_dude->elevation, -1, 0);
            register_end();
            check_passed("walk_through_door");
        }
    } else if (cmd == "block_map" && w.size() >= 3) {
        // block_map <tile> <radius>: the tiles around one, a row of text per hex row (screen left first):
        // P player, D door, # blocked, E exit grid, r reachable by walking, . free but not reachable.
        int center = atoi(w[1].c_str());
        int radius = atoi(w[2].c_str());
        int cx = center % 200;
        int cy = center / 200;
        for (int y = cy - radius; y <= cy + radius; y++) {
            std::string row;
            for (int x = cx + radius; x >= cx - radius; x--) {
                int tile = y * 200 + x;
                char c = '.';
                if (x < 0 || x >= 200 || y < 0 || y >= 200) {
                    c = ' ';
                } else if (tile == obj_dude->tile) {
                    c = 'P';
                } else {
                    Object* blocker = obj_blocking_at(obj_dude, tile, obj_dude->elevation);
                    Proto* proto = NULL;
                    bool door = blocker != NULL && PID_TYPE(blocker->pid) == OBJ_TYPE_SCENERY && proto_ptr(blocker->pid, &proto) != -1
                        && proto != NULL && proto->scenery.type == SCENERY_TYPE_DOOR;
                    bool exitGrid = false;
                    for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL && !exitGrid; o = obj_find_next_at()) {
                        exitGrid = o->tile == tile && o->pid >= 0x5000010 && o->pid <= 0x5000017;
                    }
                    if (door) {
                        c = 'D';
                    } else if (blocker != NULL) {
                        c = '#';
                    } else if (exitGrid) {
                        c = 'E';
                    } else if (make_path(obj_dude, obj_dude->tile, tile, NULL, 1) > 0) {
                        c = 'r';
                    }
                }
                row += c;
            }
            result_line("NOTE map %5d %s", y * 200 + cx, row.c_str());
        }
        check_passed("block_map");
    } else if (cmd == "where") {
        result_line("NOTE player at tile %d", obj_dude->tile);
        check_passed("where");
    } else if (cmd == "path_len" && w.size() >= 2) {
        // path_len <tile>: how many steps the player's path to that tile has (0 = no way there).
        int tile = atoi(w[1].c_str());
        unsigned char rotations[800];
        int steps = make_path(obj_dude, obj_dude->tile, tile, rotations, 1);
        result_line("NOTE path from %d to %d: %d steps, blocked at the tile: %d", obj_dude->tile, tile, steps,
            obj_blocking_at(obj_dude, tile, obj_dude->elevation) != NULL ? 1 : 0);
        std::string route;
        int at = obj_dude->tile;
        for (int i = 0; i < steps && i < 800; i++) {
            at = tile_num_in_direction(at, rotations[i], 1);
            route += " " + std::to_string(at);
        }
        result_line("NOTE route:%s", route.c_str());
        check_passed("path_len");
    } else if (cmd == "continue_server") {
        // continue_server: as the main menu's SERVER: CONTINUE ITS WORLD -- a server for the saved world, and join it.
        g_actionMark = log_position();
        g_haveActionMark = true;
        if (!coopserver_world_exists()) {
            check_failed("continue_server: no server world");
        } else if (coopserver_spawn_saved_world(29999) && coopnet_start_client("127.0.0.1", 29999)) {
            check_passed("continue_server");
        } else {
            check_failed("continue_server: could not start");
        }
    } else if (cmd == "whoami") {
        result_line("NOTE player %s, role %d", obj_dude != NULL ? critter_name(obj_dude) : "-", static_cast<int>(coopnet_get_role()));
        check_passed("whoami");
    } else if (cmd == "friend_skill_ok" && w.size() >= 2) {
        // friend_skill_ok <skill>: (host) as if the first friend's character just used that skill with success.
        achieve_skill_success(coopnet_get_companion_slot(0), atoi(w[1].c_str()));
        check_passed("friend_skill_ok " + w[1]);
    } else if (cmd == "coop_tape") {
        // coop_tape: the co-op holodisk's lines as this player's Pip-boy shows them, into the log.
        std::string text = pipboy_coop_tape_text();
        debug_printf("\nCoop-tape: %s\n", text.c_str());
        if (text.empty()) {
            check_failed("coop_tape: no text");
        } else {
            check_passed("coop_tape");
        }
    } else if (cmd == "places_count" && w.size() >= 2) {
        // places_count <n>: the places of your own the world map shows now (MY MAPS decides, the mod's own always).
        places_load();
        int count = places_count();
        if (count == atoi(w[1].c_str())) {
            check_passed("places_count " + w[1]);
        } else {
            check_failed("places_count: " + std::to_string(count) + ", wanted " + w[1]);
        }
    } else if (cmd == "continue_menu") {
        // continue_menu: the offer after a co-op game over (CONTINUE WITH FRIENDS / JOIN AGAIN) shows in this test too.
        g_continueMenu = true;
        check_passed("continue_menu on");
    } else if (cmd == "game_mode" && w.size() >= 3) {
        // game_mode <hardcore|survival|water> <value>: a game mode of this playthrough (normally picked before New Game).
        game_mode_set(w[1].c_str(), atoi(w[2].c_str()));
        check_passed("game_mode " + w[1] + " " + w[2]);
    } else if (cmd == "lvars" && w.size() >= 2) {
        // lvars <script index>: for every object on the map run by that script (SCRIPTS.LST line - 1), where its
        // local variables sit in the map's array and the first four.
        int wanted = atoi(w[1].c_str());
        int found = 0;
        for (Object* obj = obj_find_first(); obj != NULL; obj = obj_find_next()) {
            Script* script;
            if (obj->sid == -1 || scr_ptr(obj->sid, &script) == -1 || script->scr_script_idx != wanted) {
                continue;
            }
            int v[4] = { 0, 0, 0, 0 };
            for (int i = 0; i < 4 && i < script->scr_num_local_vars; i++) {
                ProgramValue value;
                if (scr_get_local_var(obj->sid, i, value) == 0) {
                    v[i] = value.integerValue;
                }
            }
            result_line("NOTE lvars obj %d tile %d offset %d count %d: %d %d %d %d", obj->id, obj->tile,
                script->scr_local_var_offset, script->scr_num_local_vars, v[0], v[1], v[2], v[3]);
            found++;
        }
        result_line("NOTE lvars total map local vars %d, objects %d", num_map_local_vars, found);
        // Every script's slice of the map's local variables: two scripts sharing slots, or a slice past the end.
        std::vector<std::pair<int, int>> slices; // offset, count
        std::vector<int> owners;
        for (Object* obj = obj_find_first(); obj != NULL; obj = obj_find_next()) {
            Script* script;
            if (obj->sid != -1 && scr_ptr(obj->sid, &script) != -1 && script->scr_num_local_vars > 0) {
                slices.push_back({ script->scr_local_var_offset, script->scr_num_local_vars });
                owners.push_back(script->scr_script_idx);
            }
        }
        int overlaps = 0;
        for (size_t a = 0; a < slices.size(); a++) {
            if (slices[a].first < 0 || slices[a].first + slices[a].second > num_map_local_vars) {
                result_line("NOTE lvars slice past the end: script %d offset %d count %d", owners[a], slices[a].first, slices[a].second);
                overlaps++;
            }
            for (size_t b = a + 1; b < slices.size(); b++) {
                if (slices[a].first < slices[b].first + slices[b].second && slices[b].first < slices[a].first + slices[a].second) {
                    result_line("NOTE lvars shared: script %d (offset %d count %d) and script %d (offset %d count %d)",
                        owners[a], slices[a].first, slices[a].second, owners[b], slices[b].first, slices[b].second);
                    overlaps++;
                }
            }
        }
        result_line("NOTE lvars objects with variables %d, problems %d", static_cast<int>(slices.size()), overlaps);
        check_passed("lvars");
    } else if (cmd == "list_inven") {
        // list_inven: what the player carries (pid, count, name).
        Inventory* inventory = &(obj_dude->data.inventory);
        for (int index = 0; index < inventory->length; index++) {
            Object* item = inventory->items[index].item;
            result_line("NOTE carries pid %d x%d %s", item->pid, inventory->items[index].quantity, object_name(item));
        }
        check_passed("list_inven");
    } else if (cmd == "type_counts") {
        // type_counts: how many objects of each kind are on this floor, and the misc ones by pid.
        int counts[6] = { 0 };
        std::map<int, int> misc;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            int type = FID_TYPE(o->fid);
            if (type >= 0 && type < 6) {
                counts[type]++;
            }
            if (type == OBJ_TYPE_MISC || type == OBJ_TYPE_INTERFACE) {
                misc[o->pid]++;
            }
            if (o->pid == -1) {
                result_line("NOTE   no-proto object %p fid 0x%x tile %d flags 0x%x is the mouse %d, the flat mouse %d", (void*)o, o->fid, o->tile, o->flags,
                    o == obj_mouse ? 1 : 0, o == obj_mouse_flat ? 1 : 0);
            }
        }
        result_line("NOTE mouse objects: mouse %p fid 0x%x tile %d, flat %p fid 0x%x tile %d", (void*)obj_mouse, obj_mouse != NULL ? obj_mouse->fid : 0,
            obj_mouse != NULL ? obj_mouse->tile : 0, (void*)obj_mouse_flat, obj_mouse_flat != NULL ? obj_mouse_flat->fid : 0, obj_mouse_flat != NULL ? obj_mouse_flat->tile : 0);
        result_line("NOTE kinds: items %d critters %d scenery %d walls %d tiles %d misc %d", counts[0], counts[1], counts[2], counts[3], counts[4], counts[5]);
        for (const auto& entry : misc) {
            result_line("NOTE   misc pid %d x%d", entry.first, entry.second);
        }
        check_passed("type_counts");
    } else if (cmd == "ui_state") {
        // ui_state: whether the interface takes clicks and the game's sound state (after a load, a conversation).
        result_line("NOTE ui disabled %d, interface enabled %d, game state %d, combat %d, interface bar shown %d, sound effects %d, music %d", game_ui_is_disabled() ? 1 : 0, intface_is_enabled() ? 1 : 0, game_state(), isInCombat() ? 1 : 0,
            intface_is_hidden() ? 0 : 1, gsound_sfx_is_enabled() ? 1 : 0, gsound_background_is_enabled() ? 1 : 0);
        check_passed("ui_state");
    } else if (cmd == "quick_save" || cmd == "quick_load") {
        // quick_save <slot> / quick_load <slot>: saves to / loads from that slot (0-9) with no screens.
        int rc = ls_test_quick(w.size() >= 2 ? atoi(w[1].c_str()) : 0, cmd == "quick_load");
        result_line("NOTE %s rc %d", cmd.c_str(), rc);
        check_passed(cmd);
    } else if (cmd == "examine_all") {
        // examine_all: looks at every object of this elevation (the look cursor), as a player poking around.
        int looked = 0;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (o == obj_dude || o->tile == -1 || FID_TYPE(o->fid) == OBJ_TYPE_TILE) {
                continue;
            }
            obj_examine_func(obj_dude, o, display_print);
            looked++;
        }
        result_line("NOTE examined %d objects", looked);
        check_passed("examine_all");
    } else if (cmd == "survival_road") {
        // survival_road: the game time since the needs' last update counts as spent on the road (no town water).
        survival_map_leaving();
        check_passed("survival_road");
    } else if (cmd == "survival" && w.size() >= 3) {
        // survival <hunger> <thirst> [seat]: set the needs (-1 keeps one) of the player here, or of the friend
        // on that seat (host); the result line shows them and that character's stats.
        int hunger = atoi(w[1].c_str());
        int thirst = atoi(w[2].c_str());
        int slot = w.size() >= 4 ? 1 + atoi(w[3].c_str()) : 0;
        // That seat empty: the first seat with a friend (one whose name isn't the save's record sits further on).
        for (int seat = 0; slot > 0 && coopnet_host_seat_character(slot - 1) == NULL && seat < 7; seat++) {
            if (coopnet_host_seat_character(seat) != NULL) {
                slot = seat + 1;
            }
        }
        Object* who = slot == 0 ? obj_dude : coopnet_host_seat_character(slot - 1);
        survival_debug_set(slot, hunger < 0 ? survival_hunger_value(slot) : hunger, thirst < 0 ? survival_thirst_value(slot) : thirst);
        if (who != NULL) {
            result_line("NOTE survival slot %d hunger %d thirst %d ST %d PE %d EN %d AG %d", slot, survival_hunger_value(slot), survival_thirst_value(slot),
                stat_level(who, STAT_STRENGTH), stat_level(who, STAT_PERCEPTION), stat_level(who, STAT_ENDURANCE),
                stat_level(who, STAT_AGILITY));
        }
        check_passed("survival " + w[1] + " " + w[2]);
    } else if (cmd == "first_aid_on" && w.size() >= 2) {
        // first_aid_on <dude|companion>: the host's character uses First Aid on it (in a fight: CO-OP REVIVE).
        Object* who = autotest_target(w[1]);
        int rc = who != NULL ? action_use_skill_on(obj_dude, who, SKILL_FIRST_AID) : -1;
        if (rc == -1) {
            result_line("NOTE first_aid_on: refused");
        } else {
            check_passed("first_aid_on " + w[1]);
        }
    } else if (cmd == "combat_round") {
        // combat_round: what the end of a combat round does to the downed (CO-OP REVIVE's bleeding out).
        coopnet_combat_round();
        check_passed("combat_round");
    } else if (cmd == "koth_to_hill") {
        // Host, king of the hill: the player's character steps onto the hill.
        if (arena_koth_test_to_hill(obj_dude)) {
            check_passed("koth_to_hill");
        } else {
            result_line("FAIL koth_to_hill");
        }
    } else if (cmd == "attack_player") {
        // Host, arena team fight: the player's character attacks the nearest player of the other team.
        Object* target = NULL;
        int bestDistance = 1 << 30;
        int myTeam = arena_pvp_team(obj_dude);
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            int team = arena_pvp_team(o);
            if (team < 0 || team == myTeam || critter_is_dead(o)) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                target = o;
            }
        }
        if (target == NULL) {
            result_line("NOTE attack_player: nobody of the other team");
        } else {
            combat_attack_this(target);
            check_passed("attack_player " + std::string(critter_name(target)));
        }
    } else if (cmd == "attack_host") {
        // Friend: attack the host's character (the arena's team fight).
        coopnet_on_client_attack(obj_dude);
        check_passed("attack_host");
    } else if (cmd == "extras" && w.size() >= 2) {
        // extras on: the Fixt-only options (Improvements) can be switched on in this Original-data test.
        game_test_extras = w[1] == "on";
        check_passed("extras " + w[1]);
    } else {
        return false;
    }
    return true;
}

void execute_line(const std::string& rawLine, uint32_t now)
{
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
    }
    size_t firstChar = line.find_first_not_of(" \t");
    if (firstChar == std::string::npos || line[firstChar] == '#') {
        return;
    }

    std::vector<std::string> w = split_words(line);
    const std::string& cmd = w[0];

    if (execute_extra_command(cmd, w)) {
        // done
    } else if (cmd == "wait" && w.size() >= 2) {
        g_waitUntil = now + static_cast<uint32_t>(atoi(w[1].c_str()));
    } else if (cmd == "key" && w.size() >= 2) {
        int code = scancode_for(w[1]);
        if (code < 0) {
            check_failed("unknown key '" + w[1] + "'");
            return;
        }
        uint32_t hold = w.size() >= 3 ? static_cast<uint32_t>(atoi(w[2].c_str())) : 100u;
        queue_key(code, hold);
        g_waitUntil = now + 250; // the screen needs a moment to react
    } else if (cmd == "keys" && w.size() >= 3) {
        // keys <name> <count>: the same key several times (arrow down in a list)
        int code = scancode_for(w[1]);
        if (code < 0) {
            check_failed("unknown key '" + w[1] + "'");
            return;
        }
        for (int i = 0; i < atoi(w[2].c_str()); i++) {
            queue_key(code, 60, 140);
        }
    } else if (cmd == "type") {
        // type <text>: the keys pressed one by one, and the text as Windows hands it over (what the Tell Me About
        // box reads -- Russian letters too, which have no key of their own here).
        std::string text = rest_of_line(line, 1);
        text_input_add_utf8(text.c_str());
        for (size_t i = 0; i < text.size(); i++) {
            int code = scancode_for(std::string(1, text[i]));
            if (code >= 0) {
                queue_key(code, 50, 70);
            }
        }
    } else if (cmd == "mouse" && w.size() >= 3) {
        g_steps.push_back({ 0, STEP_MOUSE_MOVE, atoi(w[1].c_str()), atoi(w[2].c_str()) });
    } else if (cmd == "click" && w.size() >= 3) {
        int button = 0;
        bool twice = false;
        for (size_t i = 3; i < w.size(); i++) {
            if (w[i] == "right") button = MOUSE_STATE_RIGHT_BUTTON_DOWN;
            if (w[i] == "double") twice = true;
        }
        queue_click(atoi(w[1].c_str()), atoi(w[2].c_str()), button != 0 ? button : MOUSE_STATE_LEFT_BUTTON_DOWN, twice);
        g_waitUntil = now + 300;
    } else if (cmd == "drag" && w.size() >= 5) {
        // drag x1 y1 x2 y2 [holdMs]: the button held that long before the move and again before the release
        // (an inventory drag needs a few frames of a held button: a hidden, low-priority game draws few).
        uint32_t hold = static_cast<uint32_t>(w.size() >= 6 ? atoi(w[5].c_str()) : 150);
        int x1 = atoi(w[1].c_str());
        int y1 = atoi(w[2].c_str());
        int x2 = atoi(w[3].c_str());
        int y2 = atoi(w[4].c_str());
        g_steps.push_back({ 0, STEP_MOUSE_MOVE, x1, y1 });
        g_steps.push_back({ 100, STEP_MOUSE_BUTTONS, MOUSE_STATE_LEFT_BUTTON_DOWN, 1 }); // 1: held until released
        if (w.size() >= 6) {
            g_steps.push_back({ hold, STEP_MOUSE_MOVE, (x1 + x2) / 2, (y1 + y2) / 2 });
        }
        g_steps.push_back({ hold, STEP_MOUSE_MOVE, x2, y2 });
        g_steps.push_back({ w.size() >= 6 ? hold : 200u, STEP_MOUSE_BUTTONS, 0, 0 });
    } else if ((cmd == "shot" || cmd == "shot_color" || cmd == "shot_movie") && w.size() >= 2) {
        // (shot_color <name>: the full-colour picture of the game's screen; shot_movie <name>: the cutscene
        // frame at the monitor's resolution.)
        std::string colorPath = g_outDir + "/" + w[1] + ".bmp";
        bool saved = cmd == "shot_color"
            ? gSdlTextureSurface != NULL && SDL_SaveBMP(gSdlTextureSurface, colorPath.c_str()) == 0
            : (cmd == "shot_movie" ? svga_save_movie_overlay(colorPath.c_str()) : save_screenshot(w[1]));
        if (saved) {
            result_line("SHOT %s.bmp", w[1].c_str());
        } else {
            check_failed("screenshot " + w[1] + " could not be saved");
        }
    } else if (cmd == "log") {
        result_line("NOTE %s", rest_of_line(line, 1).c_str());
    } else if (cmd == "wait_for" && w.size() >= 3) {
        g_waitingFor = true;
        g_waitText = rest_of_line(line, 2);
        g_waitMark = g_haveActionMark ? g_actionMark : log_position();
        // The script starts once the main menu is up: that line is already behind us (it waited 90 s for nothing).
        if (g_waitText.find("main menu reached") != std::string::npos) {
            g_waitMark = 0;
        }
        g_waitDeadline = now + static_cast<uint32_t>(atoi(w[1].c_str()));
    } else if (cmd == "expect") {
        std::string text = rest_of_line(line, 1);
        if (log_contains_since(text, 0)) {
            check_passed("expect '" + text + "'");
        } else {
            check_failed("expect '" + text + "' (not in the log)");
        }
    } else if (cmd == "mark") {
        // The next wait_for only counts lines written from here on (e.g. a SECOND map load).
        g_actionMark = log_position();
        g_haveActionMark = true;
        check_passed("mark");
    } else if (cmd == "expect_not") {
        std::string text = rest_of_line(line, 1);
        if (!log_contains_since(text, 0)) {
            check_passed("expect_not '" + text + "'");
        } else {
            check_failed("expect_not '" + text + "' (found in the log)");
        }
    } else if (cmd == "on_fail" && w.size() >= 2) {
        g_abortOnFail = w[1] == "abort";
    } else if (cmd == "coop_host") {
        bool ok = coopnet_start_host(w.size() >= 2 ? atoi(w[1].c_str()) : 29999);
        if (ok) {
            check_passed("coop_host");
        } else {
            check_failed("coop_host could not start hosting");
        }
    } else if (cmd == "coop_drop") {
        // The connection drops (a Wi-Fi hiccup, a cable pulled): the session is closed at once, no goodbye.
        g_actionMark = log_position();
        g_haveActionMark = true;
        coopnet_shutdown();
        check_passed("coop_drop");
    } else if (cmd == "name" && w.size() >= 2) {
        // Renames this PC's character (friends loading the same save need different names).
        critter_pc_set_name(w[1].c_str());
        check_passed("name " + w[1]);
    } else if (cmd == "coop_join" && w.size() >= 2) {
        // A later wait_for must see only what this join causes, not an earlier session's lines.
        g_actionMark = log_position();
        g_haveActionMark = true;
        bool ok = coopnet_start_client(w[1].c_str(), w.size() >= 3 ? atoi(w[2].c_str()) : 29999);
        if (ok) {
            check_passed("coop_join " + w[1]);
        } else {
            check_failed("coop_join " + w[1] + " could not start");
        }
    } else if (cmd == "perk" && w.size() >= 2) {
        // Test helper: give the player character a perk rank (no requirements).
        int perk = perk_for_name(w[1]);
        int count = w.size() >= 3 ? atoi(w[2].c_str()) : 1;
        int given = 0;
        for (int i = 0; i < count && perk >= 0; i++) {
            if (perk_add_forced(perk) == 0) {
                given++;
            }
        }
        if (perk >= 0 && given > 0) {
            check_passed("perk " + w[1] + " x" + std::to_string(given));
        } else {
            check_failed("perk " + w[1] + " could not be given");
        }
    } else if (cmd == "trait" && w.size() >= 2) {
        int a = trait_for_name(w[1]);
        int b = w.size() >= 3 ? trait_for_name(w[2]) : -1;
        if (a >= 0) {
            trait_set(a, b);
            check_passed("trait " + w[1] + (w.size() >= 3 ? " " + w[2] : ""));
        } else {
            check_failed("unknown trait " + w[1]);
        }
    } else if (cmd == "char_changed") {
        // Same thing that closing the character screen does: tell the host about the character.
        coopnet_on_character_screen_closed();
        check_passed("char_changed");
    } else if (cmd == "dump_companion" || cmd == "dump_dude") {
        Object* who = cmd == "dump_dude" ? obj_dude : autotest_any_companion();
        if (who == NULL) {
            check_failed(cmd + ": no such character");
        } else {
            char perks[400] = "";
            for (int i = 0; i < PERK_COUNT; i++) {
                int rank = perk_level_of(who, i);
                if (rank > 0) {
                    char one[24];
                    snprintf(one, sizeof(one), " %d=%d", i, rank);
                    strncat(perks, one, sizeof(perks) - strlen(perks) - 1);
                }
            }
            result_line("DUMP %s hp=%d/%d ap=%d ac=%d crit=%d better_crit=%d seq=%d melee=%d dt=%d dr=%d perks:%s",
                cmd == "dump_dude" ? "dude" : "companion",
                who->data.critter.hp, stat_level(who, STAT_MAXIMUM_HIT_POINTS), stat_level(who, STAT_MAXIMUM_ACTION_POINTS),
                stat_level(who, STAT_ARMOR_CLASS), stat_level(who, STAT_CRITICAL_CHANCE), stat_level(who, STAT_BETTER_CRITICALS),
                stat_level(who, STAT_SEQUENCE), stat_level(who, STAT_MELEE_DAMAGE),
                stat_level(who, STAT_DAMAGE_THRESHOLD), stat_level(who, STAT_DAMAGE_RESISTANCE), perks);
        }
    } else if (cmd == "spawn" && w.size() >= 2) {
        // spawn <critter pid> [count] [distance]: hostile critters near the player (host side).
        int pid = atoi(w[1].c_str());
        int count = w.size() >= 3 ? atoi(w[2].c_str()) : 1;
        int distance = w.size() >= 4 ? atoi(w[3].c_str()) : 6;
        int made = 0;
        Object* shooterB = autotest_any_companion();
        // Open ground with a clear line of fire from both players (a shot behind a wall is refused).
        for (int ring = distance; ring < distance + 6 && made < count; ring++) {
            for (int dir = 0; dir < 6 && made < count; dir++) {
                int tile = tile_num_in_direction(obj_dude->tile, dir, ring);
                if (tile == -1 || obj_blocking_at(NULL, tile, obj_dude->elevation) != NULL) {
                    continue;
                }
                if (combat_is_shot_blocked(obj_dude, obj_dude->tile, tile, NULL, NULL)
                    || (shooterB != NULL && combat_is_shot_blocked(shooterB, shooterB->tile, tile, NULL, NULL))) {
                    continue;
                }
                Object* critter = NULL;
                if (obj_pid_new(&critter, pid) == -1 || critter == NULL) {
                    continue;
                }
                Rect rect;
                obj_move_to_tile(critter, tile, obj_dude->elevation, &rect);
                critter->data.critter.combat.team = 1000;
                made++;
            }
        }
        tile_refresh_display();
        if (made > 0) {
            check_passed("spawn " + std::to_string(made) + " critter(s) of pid " + w[1]);
        } else {
            check_failed("spawn pid " + w[1] + " found no free tile");
        }
    } else if (cmd == "event" && w.size() >= 2) {
        // event <code>: a game input code straight into the queue (19 = Ctrl+S, 96 = ~).
        GNW_add_input_buffer(atoi(w[1].c_str()));
        check_passed("event " + w[1]);
    } else if (cmd == "map_name" && w.size() >= 2) {
        // map_name <FILE.MAP>: load that map (the player at its entrance).
        char name[32];
        snprintf(name, sizeof(name), "%s", w[1].c_str());
        if (map_load(name) == 0) {
            tile_set_center(obj_dude->tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
            check_passed("map " + w[1]);
        } else {
            check_failed("map " + w[1] + " did not load");
        }
    } else if (cmd == "transition" && w.size() >= 2) {
        // transition <FILE.MAP>: go to that map the way an exit grid does (its entrance); MYMAPnn.MAP is one of
        // your own maps (map editor).
        int map = map_is_own_name(w[1].c_str()) ? MAP_OWN_BASE + atoi(w[1].c_str() + 5) : map_match_map_name(w[1].c_str());
        if (map < 0) {
            check_failed("transition: no map " + w[1]);
        } else {
            MapTransition transition = { map, 0, -1, 0 };
            map_leave_map(&transition);
            check_passed("transition to " + w[1]);
        }
    } else if (cmd == "worldmap") {
        // worldmap: leave for the world map the way an exit grid set to it does.
        MapTransition transition = { -2, 0, -1, 0 };
        map_leave_map(&transition);
        check_passed("worldmap");
    } else if (cmd == "place_add" && w.size() >= 4) {
        // place_add <MYMAPnn.MAP> <world x> <world y>: puts that map of your own on the world map (as the map
        // editor's W does), keeping the other places.
        places_pick_begin(w[1].c_str());
        if (places_pick_take(atoi(w[2].c_str()), atoi(w[3].c_str()))) {
            check_passed("place_add " + w[1]);
        } else {
            check_failed("place_add " + w[1]);
        }
    } else if (cmd == "world_click_place" && w.size() >= 2) {
        // world_click_place <n>: on the world map, click the square of place n (travel there; clicked again
        // where the party stands, it enters the map).
        places_load();
        int x;
        int y;
        if (!worldmap_place_screen_pos(atoi(w[1].c_str()), &x, &y)) {
            check_failed("world_click_place: no world map or no such place");
        } else {
            g_injected.push_front("click " + std::to_string(x) + " " + std::to_string(y));
            check_passed("world_click_place " + w[1] + " at " + std::to_string(x) + "," + std::to_string(y));
        }
    } else if (cmd == "map_is" && w.size() >= 2) {
        // map_is <FILE.MAP>: the map the player is on now.
        // Compared without the extension: a map visited before is loaded from its .SAV.
        char name[16];
        map_get_name(name);
        std::string want = w[1].substr(0, w[1].find('.'));
        std::string have = std::string(name).substr(0, std::string(name).find('.'));
        if (compat_stricmp(have.c_str(), want.c_str()) == 0) {
            check_passed("map is " + w[1]);
        } else {
            check_failed("map is " + std::string(name) + ", not " + w[1]);
        }
    } else if (cmd == "push_test") {
        // push_test: someone right next to the player is pushed (Fallout 2's Push); push_check after a wait.
        g_testObject = NULL;
        for (int dir = 0; dir < 6 && g_testObject == NULL; dir++) {
            int tile = tile_num_in_direction(obj_dude->tile, dir, 1);
            if (tile == -1 || obj_blocking_at(NULL, tile, obj_dude->elevation) != NULL) {
                continue;
            }
            Object* critter = NULL;
            if (obj_pid_new(&critter, 16777264) == -1 || critter == NULL) {
                break;
            }
            Rect rect;
            obj_move_to_tile(critter, tile, obj_dude->elevation, &rect);
            // Friendly: a hostile one starts a fight, and nobody gets pushed in a fight.
            critter->data.critter.combat.team = obj_dude->data.critter.combat.team;
            g_testObject = critter;
            g_testTile = tile;
        }
        if (g_testObject == NULL) {
            check_failed("push_test: no room next to the player");
        } else {
            gmouse_push_critter(g_testObject);
            check_passed("push_test: pushed");
        }
    } else if (cmd == "push_check") {
        if (g_testObject != NULL && g_testObject->tile != g_testTile) {
            check_passed("push: moved from " + std::to_string(g_testTile) + " to " + std::to_string(g_testObject->tile));
        } else {
            check_failed("push: the critter did not move");
        }
    } else if (cmd == "door_test") {
        // door_test: the player walks through the nearest closed, unlocked door (auto doors); door_check after a wait.
        // door_test: the player walks through the nearest closed, unlocked door that has free floor on both
        // sides (auto doors); door_check after a wait.
        g_testObject = NULL;
        int bestDistance = 1 << 30;
        int bestBefore = -1;
        int bestBeyond = -1;
        for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
            Proto* proto = NULL;
            if (FID_TYPE(o->fid) != OBJ_TYPE_SCENERY || o->tile == -1 || proto_ptr(o->pid, &proto) == -1 || proto == NULL
                || proto->scenery.type != SCENERY_TYPE_DOOR || obj_is_locked(o) || obj_is_open(o)) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d >= bestDistance) {
                continue;
            }
            for (int direction = 0; direction < 6; direction++) {
                int before = tile_num_in_direction(o->tile, (direction + 3) % 6, 1);
                int beyond = tile_num_in_direction(o->tile, direction, 2);
                int between = tile_num_in_direction(o->tile, direction, 1);
                if (before == -1 || beyond == -1 || between == -1
                    || obj_blocking_at(obj_dude, before, o->elevation) != NULL
                    || obj_blocking_at(obj_dude, between, o->elevation) != NULL
                    || obj_blocking_at(obj_dude, beyond, o->elevation) != NULL) {
                    continue;
                }
                bestDistance = d;
                g_testObject = o;
                bestBefore = before;
                bestBeyond = beyond;
                break;
            }
        }
        if (g_testObject == NULL) {
            check_failed("door_test: no closed unlocked door with room on both sides");
        } else {
            obj_move_to_tile(obj_dude, bestBefore, obj_dude->elevation, NULL);
            g_testTile = obj_dude->tile;
            register_begin(ANIMATION_REQUEST_RESERVED);
            register_object_move_to_tile(obj_dude, bestBeyond, obj_dude->elevation, -1, 0);
            register_end();
            check_passed("door_test: walking through a door " + std::to_string(bestDistance) + " hexes away");
        }
    } else if (cmd == "door_check") {
        if (g_testObject == NULL) {
            check_failed("door_check: no door_test before");
        } else if (obj_dude->tile == g_testTile) {
            check_failed("door: the player did not get through");
        } else if (obj_is_open(g_testObject)) {
            check_failed("door: walked through, but the door stayed open");
        } else {
            check_passed("door: walked through and it closed behind");
        }
    } else if (cmd == "restock_test") {
        // restock_test: a merchant's sold stock comes back after a week (Improvements: restock).
        Object* merchant = NULL;
        for (int ring = 2; ring < 8 && merchant == NULL; ring++) {
            int tile = tile_num_in_direction(obj_dude->tile, 0, ring);
            if (tile != -1 && obj_blocking_at(NULL, tile, obj_dude->elevation) == NULL && obj_pid_new(&merchant, 16777264) != -1) {
                obj_move_to_tile(merchant, tile, obj_dude->elevation, NULL);
                merchant->data.critter.combat.team = obj_dude->data.critter.combat.team + 1;
                merchant->data.critter.combat.aiPacket = obj_dude->data.critter.combat.aiPacket;
            }
        }
        Proto* proto = NULL;
        if (merchant == NULL || proto_ptr(merchant->pid, &proto) == -1) {
            check_failed("restock_test: no merchant");
        } else {
            int oldFlags = proto->critter.data.flags;
            proto->critter.data.flags |= CRITTER_BARTER;
            Object* stock = NULL;
            obj_pid_new(&stock, 40);
            item_add_force(merchant, stock, 3);
            obj_disconnect(stock, NULL);
            improve_map_entered(); // first seen: 3 remembered
            item_remove_mult(merchant, stock, 2); // 2 sold
            inc_game_time(8 * GAME_TIME_TICKS_PER_DAY);
            improve_map_entered(); // a week later
            int count = item_count(merchant, stock);
            int total = 0;
            for (int i = 0; i < merchant->data.inventory.length; i++) {
                if (merchant->data.inventory.items[i].item->pid == 40) {
                    total += merchant->data.inventory.items[i].quantity;
                }
            }
            proto->critter.data.flags = oldFlags;
            if (total == 3) {
                check_passed("restock: 3 of 3 back on the shelf");
            } else {
                check_failed("restock: " + std::to_string(total) + " of 3 (" + std::to_string(count) + ")");
            }
        }
    } else if (cmd == "level_test") {
        // level_test: a companion (the player's team) gains with the player's level 3 (Improvements: party levels).
        Object* companion = NULL;
        for (Object* o = obj_find_first(); o != NULL; o = obj_find_next()) {
            if (PID_TYPE(o->pid) == OBJ_TYPE_CRITTER && o != obj_dude && !critter_is_dead(o)
                && o->data.critter.combat.team == obj_dude->data.critter.combat.team) {
                companion = o;
            }
        }
        if (companion == NULL) {
            check_failed("level_test: no companion (spawn_follower first)");
        } else {
            int before = stat_level(companion, STAT_MAXIMUM_HIT_POINTS);
            while (stat_pc_get(PC_STAT_LEVEL) < 3) {
                stat_pc_add_experience(stat_pc_min_exp() - stat_pc_get(PC_STAT_EXPERIENCE));
            }
            int after = stat_level(companion, STAT_MAXIMUM_HIT_POINTS);
            if (after > before) {
                check_passed("party levels: companion max HP " + std::to_string(before) + " -> " + std::to_string(after));
            } else {
                check_failed("party levels: companion max HP stayed " + std::to_string(before));
            }
        }
    } else if (cmd == "ending_test") {
        // ending_test: the scripts' "end the game" signal keeps the game going and shuts the Vault (Improvements: after ending).
        bool goesOn = improve_end_game_signal();
        bool shut = improve_blocks_map(MAP_VAULT13);
        bool caveOpen = !improve_blocks_map(MAP_V13ENT);
        improve_reset();
        if (goesOn && game_user_wants_to_quit == 0 && shut && caveOpen) {
            check_passed("after ending: the game goes on, the Vault is shut, the cave open");
        } else {
            check_failed("after ending: goes on " + std::to_string(goesOn) + ", vault shut " + std::to_string(shut) + ", cave open " + std::to_string(caveOpen));
        }
    } else if (cmd == "god_check") {
        // god_check: with the god mode cheat on, the player takes no damage.
        int before = obj_dude->data.critter.hp;
        critter_adjust_hits(obj_dude, -10);
        if (cheats_god_mode() && obj_dude->data.critter.hp == before) {
            check_passed("god mode: no damage taken");
        } else {
            check_failed("god mode: " + std::string(cheats_god_mode() ? "on" : "off") + ", hp " + std::to_string(before) + " -> " + std::to_string(obj_dude->data.critter.hp));
        }
    } else if (cmd == "spawn_follower" && w.size() >= 2) {
        // spawn_follower <critter pid>: a character that joins the host's party and follows it, like Ian.
        int pid = atoi(w[1].c_str());
        Object* follower = NULL;
        for (int ring = 2; ring < 8 && follower == NULL; ring++) {
            for (int dir = 0; dir < 6 && follower == NULL; dir++) {
                int tile = tile_num_in_direction(obj_dude->tile, dir, ring);
                if (tile == -1 || obj_blocking_at(NULL, tile, obj_dude->elevation) != NULL) {
                    continue;
                }
                if (obj_pid_new(&follower, pid) == -1 || follower == NULL) {
                    follower = NULL;
                    break;
                }
                Rect rect;
                obj_move_to_tile(follower, tile, obj_dude->elevation, &rect);
            }
        }
        if (follower == NULL) {
            check_failed("spawn_follower pid " + w[1] + " failed");
        } else {
            follower->data.critter.combat.team = obj_dude->data.critter.combat.team;
            int rc = partyMemberAdd(follower);
            autotest_follower = follower;
            tile_refresh_display();
            result_line("NOTE follower pid %d id %d on tile %d, party add rc %d", follower->pid, follower->id, follower->tile, rc);
            check_passed("spawn_follower " + w[1]);
        }
    } else if (cmd == "end_dialog") {
        // end_dialog: a conversation someone started is answered and left (as explore does), so the script can
        // go on -- while one is open, teleports and the rest wait. Nothing happens when none is open.
        static int tries = 0;
        if (!dialog_active()) {
            tries = 0;
        } else {
            tries++;
            g_injected.push_front("end_dialog");
            g_injected.push_front("wait 1200");
            // The last answer (most often the goodbye); after a few, the conversation is simply left.
            int options = gdialog_option_count();
            if (tries > 6 || options <= 0) {
                gdialog_autotest_leave = true;
            } else if (coopnet_dialogue_driven_by_client()) {
                // A friend drives it: the host's keys are ignored, the answer is the friend's.
                coopnet_autotest_friend_pick(options - 1);
            } else {
                static char key[16];
                snprintf(key, sizeof(key), "key %d", options < 9 ? options : 9);
                g_injected.push_front(key);
            }
            if (tries > 24) {
                tries = 0;
                g_injected.pop_front();
                g_injected.pop_front();
                g_injected.pop_front();
                check_failed("end_dialog: the conversation would not end");
            }
        }
    } else if (cmd == "start_combat") {
        scripts_request_combat(NULL);
        check_passed("start_combat");
    } else if (cmd == "click_enemy" || cmd == "hover_enemy") {
        bool hoverOnly = cmd == "hover_enemy";
        // Click the nearest living critter that is not one of the players.
        Object* best = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1
                || (o->flags & OBJECT_HIDDEN) != 0 || critter_is_dead(o) || o->data.critter.combat.team == obj_dude->data.critter.combat.team) {
                continue;
            }
            Rect visible;
            obj_bound(o, &visible);
            int cx = (visible.ulx + visible.lrx) / 2;
            int cy = (visible.uly + visible.lry) / 2;
            if (cx < 20 || cx > 620 || cy < 20 || cy > 360) {
                continue; // not on the screen
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                best = o;
            }
        }
        if (best == NULL) {
            check_failed("click_enemy: no enemy on the map");
        } else {
            Rect r;
            obj_bound(best, &r);
            int x = (r.ulx + r.lrx) / 2;
            int y = (r.uly + r.lry) / 2;
            result_line("NOTE click_enemy pid %d at tile %d, screen %d,%d", best->pid, best->tile, x, y);
            if (hoverOnly) {
                g_steps.push_back({ 0, STEP_MOUSE_MOVE, x, y });
                g_waitUntil = now + 900;
            } else {
                queue_click(x, y, MOUSE_STATE_LEFT_BUTTON_DOWN, false);
                g_waitUntil = now + 300;
            }
        }
    } else if (cmd == "explore" && w.size() >= 2) {
        g_exploreUntil = now + static_cast<uint32_t>(atoi(w[1].c_str())) * 1000u;
        g_exploreNext = now;
        g_exploreNote = now;
        if (w.size() >= 3) {
            g_exploreRng = static_cast<uint32_t>(atoi(w[2].c_str()));
        }
        result_line("EXPLORE starts for %s seconds", w[1].c_str());
    } else if (cmd == "goto_exit") {
        // Client: click the exit grid nearest to its own character (a combat move during a fight).
        Object* me = coopnet_get_view_companion();
        if (me == NULL) {
            me = obj_dude;
        }
        Object* best = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_MISC || o->pid < 0x5000010 || o->pid > 0x5000017 || o->tile == -1) {
                continue;
            }
            // "goto_exit world": only an exit out to the world map (destination map -1).
            if (w.size() >= 2 && w[1] == "world" && o->data.misc.map != -1) {
                continue;
            }
            int d = tile_dist(o->tile, me->tile);
            if (d < bestDistance) {
                bestDistance = d;
                best = o;
            }
        }
        if (best == NULL && w.size() >= 2 && w[1] == "world") {
            // Already out (the world map has no exit grids): repeating the hop is harmless.
            result_line("NOTE goto_exit world: no exit grid here (already left?)");
        } else if (best == NULL) {
            check_failed("goto_exit: no exit grid on this map level");
        } else {
            // A far exit is reached in hops of up to 25 tiles, like a player clicking across the
            // screen: one click a hundred tiles away is more than the pathfinder plans.
            int target = best->tile;
            if (bestDistance > 25) {
                target = me->tile;
                for (int step = 0; step < 25; step++) {
                    target = tile_num_in_direction(target, tile_dir(target, best->tile), 1);
                }
            }
            result_line("NOTE goto_exit tile %d, %d tiles away (walking to %d)", best->tile, bestDistance, target);
            if (coopnet_is_client_in_synced_combat()) {
                coopnet_on_client_combat_move_click(target);
            } else {
                coopnet_on_client_click(target);
            }
            check_passed("goto_exit");
        }
    } else if (cmd == "xp" && w.size() >= 2) {
        stat_pc_add_experience(atoi(w[1].c_str()));
        check_passed("xp " + w[1]);
    } else if ((cmd == "hp" || cmd == "damage" || cmd == "rads" || cmd == "poison" || cmd == "give") && w.size() >= 3) {
        // <command> <dude|companion> <number> ...   (test helpers: set or change health, radiation, poison; give items)
        Object* who = autotest_target(w[1]);
        int amount = atoi(w[2].c_str());
        if (who == NULL) {
            check_failed(cmd + ": no " + w[1]);
        } else if (cmd == "hp") {
            who->data.critter.hp = amount;
            check_passed("hp " + w[1] + " " + w[2]);
        } else if (cmd == "damage") {
            critter_adjust_hits(who, -amount);
            check_passed("damage " + w[1] + " " + w[2]);
        } else if (cmd == "rads") {
            critter_adjust_rads(who, amount);
            check_passed("rads " + w[1] + " " + w[2]);
        } else if (cmd == "poison") {
            critter_adjust_poison(who, amount);
            check_passed("poison " + w[1] + " " + w[2]);
        } else {
            // give <who> <item pid> [quantity]
            Object* item = NULL;
            int quantity = w.size() >= 4 ? atoi(w[3].c_str()) : 1;
            if (obj_pid_new(&item, amount) == -1 || item == NULL || item_add_force(who, item, quantity) != 0) {
                check_failed("give " + w[1] + " pid " + w[2] + " failed");
            } else {
                obj_disconnect(item, NULL); // the inventory owns it now (else the next map load frees it from under the inventory)
                check_passed("give " + w[1] + " pid " + w[2] + " x" + std::to_string(quantity));
            }
        }
    } else if (cmd == "godmode" && w.size() >= 2) {
        g_godMode = w[1] == "on";
        check_passed("godmode " + w[1]);
    } else if (cmd == "start_fight") {
        // The nearest enemy attacks the player: that is how a fight starts in the real game.
        Object* attacker = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1
                || critter_is_dead(o) || o->data.critter.combat.team == obj_dude->data.critter.combat.team) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                attacker = o;
            }
        }
        if (attacker == NULL) {
            check_failed("start_fight: no enemy on the map");
        } else {
            STRUCT_664980 request;
            memset(&request, 0, sizeof(request));
            request.attacker = attacker;
            request.defender = obj_dude;
            request.minDamage = 0;
            request.maxDamage = 2147483647;
            scripts_request_combat(&request);
            check_passed("start_fight with pid " + std::to_string(attacker->pid));
        }
    } else if (cmd == "cursor" && w.size() >= 2) {
        gmouse_3d_set_mode(w[1] == "attack" ? GAME_MOUSE_MODE_CROSSHAIR : GAME_MOUSE_MODE_MOVE);
        check_passed("cursor " + w[1]);
    } else if (cmd == "improvement" && w.size() >= 3) {
        // improvement <key> <0|1>: one of the main menu's Improvements for this run (fallout.cfg is put back
        // by run_one.ps1).
        config_set_value(&game_config, "improvements", w[1].c_str(), atoi(w[2].c_str()));
        check_passed("improvement " + w[1] + " = " + w[2]);
    } else if (cmd == "wield" && w.size() >= 3) {
        // wield <dude|companion> <weapon pid> [ammo pid]: a loaded weapon in the right hand.
        Object* who = autotest_target(w[1]);
        Object* weapon = NULL;
        int weaponPid = atoi(w[2].c_str());
        int ammoPid = w.size() >= 4 ? atoi(w[3].c_str()) : -1;
        if (who == NULL || obj_pid_new(&weapon, weaponPid) == -1 || weapon == NULL || item_add_force(who, weapon, 1) != 0) {
            check_failed("wield " + w[1] + " pid " + w[2] + " failed");
        } else {
            obj_disconnect(weapon, NULL);
            if (ammoPid > 0) {
                weapon->data.item.weapon.ammoTypePid = ammoPid;
                weapon->data.item.weapon.ammoQuantity = 12;
            }
            // Left hand = the first slot, the one a fresh character fights with; a follower (an NPC) fights with
            // its right hand.
            inven_wield(who, weapon, who == autotest_follower ? 1 : 0);
            // As the inventory screen does: the bar's hand slots (attacks use them) show the new weapon.
            intface_update_items(false);
            tile_refresh_display();
            check_passed("wield " + w[1] + " pid " + w[2]);
        }
    } else if (cmd == "holster" && w.size() >= 2) {
        // holster <dude|companion>: nothing in either hand (people don't talk to someone holding a weapon).
        Object* who = autotest_target(w[1]);
        if (who == NULL) {
            check_failed("holster: no " + w[1]);
        } else {
            inven_unwield(who, 0);
            inven_unwield(who, 1);
            intface_update_items(false);
            tile_refresh_display();
            check_passed("holster " + w[1]);
        }
    } else if (cmd == "movies_play") {
        // movies_play: from now on movies really play in this test (they are skipped otherwise).
        gmovie_test_plays = true;
        check_passed("movies_play");
    } else if (cmd == "movie" && w.size() >= 2) {
        // Play a cutscene by its number on this game (on the host the client plays it too).
        int rc = gmovie_play(atoi(w[1].c_str()), GAME_MOVIE_FADE_IN | GAME_MOVIE_FADE_OUT | GAME_MOVIE_STOP_MUSIC);
        tile_refresh_display();
        if (rc == 0) {
            check_passed("movie " + w[1]);
        } else {
            check_failed("movie " + w[1] + " could not be played");
        }
    } else if (cmd == "attack_enemy") {
        // Our own turn: the player's character attacks the nearest enemy with its current weapon.
        Object* target = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1
                || critter_is_dead(o) || o->data.critter.combat.team == obj_dude->data.critter.combat.team) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                target = o;
            }
        }
        if (target == NULL) {
            result_line("NOTE attack_enemy: no enemy left");
        } else {
            combat_attack_this(target);
            check_passed("attack_enemy pid " + std::to_string(target->pid));
        }
    } else if (cmd == "attack_pid" && w.size() >= 2) {
        // attack_pid <pid>: our own turn: the player's character attacks the nearest living critter of that kind,
        // whatever its team (a villager, a child), with its current weapon.
        // The one picked with pick_pid comes first, while it lives.
        int pid = atoi(w[1].c_str());
        Object* target = NULL;
        int bestDistance = 1 << 30;
        if (autotest_scenery != NULL && autotest_scenery->pid == pid && autotest_scenery->tile != -1 && !critter_is_dead(autotest_scenery)) {
            target = autotest_scenery;
            bestDistance = tile_dist(target->tile, obj_dude->tile);
        }
        for (Object* o = obj_find_first_at(map_elevation); o != NULL && target != autotest_scenery; o = obj_find_next_at()) {
            if (o->pid != pid || o->tile == -1 || critter_is_dead(o)) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                target = o;
            }
        }
        if (target == NULL) {
            result_line("NOTE attack_pid: none of pid %d alive", pid);
        } else {
            result_line("NOTE attack_pid: target id %d hp %d distance %d", target->id, target->data.critter.hp, bestDistance);
            combat_attack_this(target);
            check_passed("attack_pid " + w[1]);
        }
    } else if (cmd == "time" && w.size() >= 2) {
        // time <hours>: let game time pass (poison, radiation and other timed effects happen over game time).
        int hours = atoi(w[1].c_str());
        for (int h = 0; h < hours; h++) {
            inc_game_time(GAME_TIME_TICKS_PER_HOUR);
            queue_process();
        }
        check_passed("time +" + w[1] + " hours");
    } else if (cmd == "use_door") {
        // The player's character opens/closes the nearest door (a reach gesture, mirrored to the client).
        Object* door = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_SCENERY || o->tile == -1 || (o->flags & OBJECT_HIDDEN) != 0) {
                continue;
            }
            Proto* proto = NULL;
            if (proto_ptr(o->pid, &proto) == -1 || proto == NULL || proto->scenery.type != SCENERY_TYPE_DOOR) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                door = o;
            }
        }
        if (door == NULL) {
            check_failed("use_door: no door on this map");
        } else {
            action_use_an_object(obj_dude, door);
            check_passed("use_door at distance " + std::to_string(bestDistance));
        }
    } else if (cmd == "chat" && w.size() >= 2) {
        // chat <text>: a co-op chat line, as if typed after T.
        coopnet_chat_send(rest_of_line(line, 1).c_str());
        check_passed("chat");
    } else if (cmd == "list_walls" && w.size() >= 3) {
        // list_walls <first> <last>: the tile of every wall numbered first..last on this floor (cutting kits).
        int first = atoi(w[1].c_str());
        int last = atoi(w[2].c_str());
        int count = 0;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            int number = o->pid & 0xFFFFFF;
            if (FID_TYPE(o->fid) == OBJ_TYPE_WALL && o->tile >= 0 && number >= first && number <= last) {
                result_line("NOTE wall %d tile %d x %d y %d", number, o->tile, o->tile % 200, o->tile / 200);
                count++;
            }
        }
        check_passed("list_walls " + std::to_string(count));
    } else if (cmd == "count_objects") {
        // count_objects [expected]: scenery + walls + items on this floor (the map editor's undo / paste tests).
        int count = 0;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            int type = FID_TYPE(o->fid);
            if (o->tile >= 0 && (type == OBJ_TYPE_SCENERY || type == OBJ_TYPE_WALL || type == OBJ_TYPE_ITEM)) {
                count++;
            }
        }
        result_line("NOTE objects on this floor: %d", count);
        if (w.size() >= 2 && atoi(w[1].c_str()) != count) {
            check_failed("count_objects: " + std::to_string(count) + ", expected " + w[1]);
        } else {
            check_passed("count_objects " + std::to_string(count));
        }
    } else if (cmd == "find_elevators") {
        // find_elevators: every elevator on the map (all floors) -- scenery of the elevator type, or with a
        // script whose name has "elev" in it; plus the map's exit grids on this floor.
        int count = 0;
        for (Object* o = obj_find_first(); o != NULL; o = obj_find_next()) {
            if (PID_TYPE(o->pid) != OBJ_TYPE_SCENERY) {
                continue;
            }
            Proto* proto = NULL;
            char scriptName[64] = "";
            Script* script;
            if (o->sid != -1 && scr_ptr(o->sid, &script) != -1) {
                scr_list_str(script->scr_script_idx, scriptName, sizeof(scriptName));
            }
            bool elevatorType = proto_ptr(o->pid, &proto) != -1 && proto != NULL && proto->scenery.type == SCENERY_TYPE_ELEVATOR;
            if (elevatorType || strstr(scriptName, "lev") != NULL || strstr(scriptName, "LEV") != NULL) {
                result_line("NOTE elevator-like pid %d tile %d floor %d type %d script '%s'", o->pid, o->tile, o->elevation,
                    proto != NULL ? proto->scenery.type : -1, scriptName);
                count++;
            }
        }
        result_line("NOTE %d elevator-like objects on this map (I am on floor %d)", count, map_elevation);
        // Fallout 1's Vault elevators are spatial scripts (floor triggers in the lift), not objects.
        Object* me = coopnet_get_role() == CoopRole::Client ? coopnet_get_view_companion() : obj_dude;
        for (Script* spatial = scr_find_first_at(map_elevation); spatial != NULL; spatial = scr_find_next_at()) {
            char spatialName[64] = "";
            scr_list_str(spatial->scr_script_idx, spatialName, sizeof(spatialName));
            int tile = builtTileGetTile(spatial->sp.built_tile);
            result_line("NOTE spatial script '%s' at tile %d radius %d, %d tiles away", spatialName, tile, spatial->sp.radius,
                me != NULL ? tile_dist(tile, me->tile) : -1);
        }
        check_passed("find_elevators");
    } else if (cmd == "use_elevator") {
        // Use the nearest elevator: a friend asks the host (its own character walks over and uses it,
        // and the friend then drives the floor choice); the host uses it with its own character.
        Object* me = coopnet_get_role() == CoopRole::Client ? coopnet_get_view_companion() : obj_dude;
        if (me == NULL) {
            me = obj_dude;
        }
        Object* elevator = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_SCENERY || o->tile == -1 || (o->flags & OBJECT_HIDDEN) != 0) {
                continue;
            }
            // Most elevator panels (Vault 13 too) are plain scenery whose script opens the floor screen, so
            // a script file named "elev..." counts as well as the prototype's elevator type (the shown name
            // depends on the game's language).
            Proto* proto = NULL;
            bool namedElevator = false;
            Script* script;
            char scriptName[64];
            if (o->sid != -1 && scr_ptr(o->sid, &script) != -1
                && scr_list_str(script->scr_script_idx, scriptName, sizeof(scriptName)) != -1) {
                namedElevator = compat_strnicmp(scriptName, "elev", 4) == 0 || strstr(scriptName, "ELEV") != NULL
                    || strstr(scriptName, "elev") != NULL;
            }
            if (proto_ptr(o->pid, &proto) == -1 || proto == NULL
                || (proto->scenery.type != SCENERY_TYPE_ELEVATOR && !namedElevator)) {
                continue;
            }
            int d = tile_dist(o->tile, me->tile);
            if (d < bestDistance) {
                bestDistance = d;
                elevator = o;
            }
        }
        // Fallout 1's Vault elevators are floor triggers (spatial scripts "elev*.int") in the lift: walk onto one.
        int liftTile = -1;
        int liftDistance = 1 << 30;
        if (elevator == NULL) {
            for (Script* spatial = scr_find_first_at(map_elevation); spatial != NULL; spatial = scr_find_next_at()) {
                char spatialName[64] = "";
                scr_list_str(spatial->scr_script_idx, spatialName, sizeof(spatialName));
                if (compat_strnicmp(spatialName, "elev", 4) != 0) {
                    continue;
                }
                int tile = builtTileGetTile(spatial->sp.built_tile);
                int d = tile_dist(tile, me->tile);
                if (d < liftDistance) {
                    liftDistance = d;
                    liftTile = tile;
                }
            }
        }
        if (elevator == NULL && liftTile != -1) {
            result_line("NOTE use_elevator: walking into the lift (floor trigger at tile %d, %d tiles away)", liftTile, liftDistance);
            if (coopnet_get_role() == CoopRole::Client) {
                coopnet_on_client_click(liftTile);
            } else {
                register_begin(ANIMATION_REQUEST_RESERVED);
                register_object_move_to_tile(obj_dude, liftTile, obj_dude->elevation, -1, 0);
                register_end();
            }
            check_passed("use_elevator (lift floor trigger)");
        } else if (elevator == NULL) {
            // List the nearest scenery so the right name can be added.
            int listed = 0;
            for (Object* o = obj_find_first_at(map_elevation); o != NULL && listed < 12; o = obj_find_next_at()) {
                Script* script;
                char scriptName[64];
                if (FID_TYPE(o->fid) == OBJ_TYPE_SCENERY && o->tile != -1 && o->sid != -1
                    && scr_ptr(o->sid, &script) != -1
                    && scr_list_str(script->scr_script_idx, scriptName, sizeof(scriptName)) != -1) {
                    result_line("NOTE scripted scenery '%s' pid %d at tile %d, %d tiles away", scriptName, o->pid,
                        o->tile, tile_dist(o->tile, me->tile));
                    listed++;
                }
            }
            // How many objects of each kind (and scenery of each type) this level has, and the closest ones.
            int kinds[8] = { 0 };
            int sceneryTypes[8] = { 0 };
            for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
                kinds[FID_TYPE(o->fid) & 7]++;
                Proto* proto = NULL;
                if (FID_TYPE(o->fid) == OBJ_TYPE_SCENERY && proto_ptr(o->pid, &proto) != -1 && proto != NULL) {
                    sceneryTypes[proto->scenery.type & 7]++;
                }
                if (o->tile != -1 && tile_dist(o->tile, me->tile) <= 12 && FID_TYPE(o->fid) != OBJ_TYPE_WALL
                    && FID_TYPE(o->fid) != OBJ_TYPE_MISC) {
                    result_line("NOTE near: kind %d pid %d at tile %d, %d tiles away, scenery type %d",
                        FID_TYPE(o->fid), o->pid, o->tile, tile_dist(o->tile, me->tile),
                        FID_TYPE(o->fid) == OBJ_TYPE_SCENERY && proto != NULL ? proto->scenery.type : -1);
                }
            }
            result_line("NOTE level %d (me at tile %d): kinds item %d critter %d scenery %d wall %d tile %d misc %d; "
                "scenery types door %d stairs %d elevator %d ladder-up %d ladder-down %d generic %d",
                map_elevation, me->tile, kinds[0], kinds[1], kinds[2], kinds[3], kinds[4], kinds[5],
                sceneryTypes[0], sceneryTypes[1], sceneryTypes[2], sceneryTypes[3], sceneryTypes[4], sceneryTypes[5]);
            check_failed("use_elevator: no elevator on this map level");
        } else {
            result_line("NOTE elevator pid %d at tile %d, %d tiles away", elevator->pid, elevator->tile, bestDistance);
            g_actionMark = log_position();
            g_haveActionMark = true;
            if (coopnet_get_role() == CoopRole::Client) {
                coopnet_on_client_use_click(elevator->pid, elevator->tile, elevator->elevation);
            } else {
                action_use_an_object(obj_dude, elevator);
            }
            check_passed("use_elevator");
        }
    } else if (cmd == "drop_item" && w.size() >= 2) {
        // An item on the ground next to the player's character.
        Object* item = NULL;
        int tile = tile_num_in_direction(obj_dude->tile, 3, 1);
        if (tile == -1 || obj_pid_new(&item, atoi(w[1].c_str())) == -1 || item == NULL) {
            check_failed("drop_item " + w[1] + " failed");
        } else {
            Rect rect;
            obj_move_to_tile(item, tile, obj_dude->elevation, &rect);
            tile_refresh_rect(&rect, obj_dude->elevation);
            check_passed("drop_item " + w[1]);
        }
    } else if (cmd == "pickup_item") {
        // The player's character picks up the nearest item lying on the ground (reach gesture + inventory change).
        Object* nearest = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_ITEM || o->tile == -1 || (o->flags & OBJECT_HIDDEN) != 0) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                nearest = o;
            }
        }
        if (nearest == NULL || bestDistance > 6) {
            check_failed("pickup_item: no item within reach");
        } else {
            action_get_an_object(obj_dude, nearest);
            check_passed("pickup_item at distance " + std::to_string(bestDistance));
        }
    } else if (cmd == "talk_sweep" && w.size() >= 3) {
        // talk_sweep <host|friend> <n>: (host) the n-th person of this elevation one can talk to (scripted, alive,
        // not in the party; ordered by object id, the same on every run of a map): the host's character, or the
        // first friend's, is put beside them and talks (a friend through action_talk_to, as its real click does).
        // The outcome goes to the log (Coop-talkresult). Past the last one: passes with a note.
        bool asFriend = w[1] == "friend";
        int wanted = atoi(w[2].c_str());
        Object* speaker = asFriend ? coopnet_get_companion_slot(0) : obj_dude;
        std::vector<Object*> people;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1
                || (o->flags & OBJECT_HIDDEN) != 0 || critter_is_dead(o) || o->sid == -1 || isPartyMember(o)) {
                continue;
            }
            people.push_back(o);
        }
        std::sort(people.begin(), people.end(), [](Object* a, Object* b) { return a->id < b->id; });
        if (speaker == NULL) {
            check_failed("talk_sweep: no " + w[1] + " character");
        } else if (wanted >= static_cast<int>(people.size())) {
            result_line("NOTE talk_sweep: only %d people here", static_cast<int>(people.size()));
            check_passed("talk_sweep (none left)");
        } else {
            Object* person = people[wanted];
            // Beside them: the nearest free hex around.
            bool placed = tile_dist(speaker->tile, person->tile) <= 1;
            for (int ring = 1; ring < 5 && !placed; ring++) {
                for (int dir = 0; dir < 6 && !placed; dir++) {
                    int tile = tile_num_in_direction(person->tile, dir, ring);
                    if (tile != -1 && obj_blocking_at(speaker, tile, person->elevation) == NULL) {
                        Rect rect;
                        obj_move_to_tile(speaker, tile, person->elevation, &rect);
                        placed = true;
                    }
                }
            }
            if (!asFriend) {
                tile_set_center(obj_dude->tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
            }
            result_line("NOTE talk_sweep %s %d: id %d pid %d (%s)", w[1].c_str(), wanted, person->id, person->pid,
                critter_name(person) != NULL ? critter_name(person) : "?");
            debug_printf("\nCoop-talksweep: %s %d id %d pid %d\n", w[1].c_str(), wanted, person->id, person->pid);
            gdialog_probe_only = true;
            if (asFriend) {
                action_talk_to(speaker, person);
            } else {
                scripts_request_dialog(person);
            }
            check_passed("talk_sweep " + w[1] + " " + w[2]);
        }
    } else if (cmd == "talk") {
        // talk [name part]: start a conversation with the nearest person (or the one whose name contains the text).
        std::string wanted = w.size() >= 2 ? autotest_game_text(rest_of_line(line, 1)) : "";
        Object* person = NULL;
        int bestDistance = 1 << 30;
        // On a friend's PC: its own character talks (the click goes to the host, as a player's would).
        const bool asFriend = coopnet_get_role() == CoopRole::Client && coopnet_get_view_companion() != NULL;
        Object* me = asFriend ? coopnet_get_view_companion() : obj_dude;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || o == me || coopnet_is_companion(o) || o->tile == -1
                || (o->flags & OBJECT_HIDDEN) != 0 || critter_is_dead(o) || (!asFriend && o->sid == -1 && npcs_file_of(o) == NULL)
                || o->data.critter.combat.team != obj_dude->data.critter.combat.team * 0 + o->data.critter.combat.team) {
                continue;
            }
            if (wanted.rfind("pid:", 0) == 0) {
                // talk pid:<number>: by its prototype, whatever the language of its name.
                if (o->pid != atoi(wanted.c_str() + 4)) {
                    continue;
                }
            } else if (!wanted.empty()) {
                const char* name = critter_name(o);
                if (name == NULL || std::string(name).find(wanted) == std::string::npos) {
                    continue;
                }
            }
            int d = tile_dist(o->tile, me->tile);
            if (d < bestDistance) {
                bestDistance = d;
                person = o;
            }
        }
        if (person != NULL && asFriend) {
            // The friend's click: the host walks its character there and starts the conversation.
            result_line("NOTE talk (as the friend) to %s (pid %d) at distance %d", critter_name(person) != NULL ? critter_name(person) : "?", person->pid, bestDistance);
            coopnet_on_client_talk_click(person);
            check_passed("talk");
        } else if (person == NULL) {
            // Who is here, to see why (names in the game's codepage).
            for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
                if (FID_TYPE(o->fid) == OBJ_TYPE_CRITTER && o != obj_dude && o->tile != -1 && !critter_is_dead(o)) {
                    const char* name = critter_name(o);
                    result_line("NOTE here: %s (sid %d)", name != NULL ? name : "?", o->sid);
                }
            }
            check_failed("talk: nobody to talk to");
        } else {
            result_line("NOTE talk to %s (pid %d) at distance %d", critter_name(person) != NULL ? critter_name(person) : "?", person->pid, bestDistance);
            // Far off (a conversation starts only within 12 tiles): the player is put next to them first.
            if (bestDistance > 8) {
                for (int ring = 2; ring < 6 && tile_dist(obj_dude->tile, person->tile) > 8; ring++) {
                    for (int dir = 0; dir < 6; dir++) {
                        int tile = tile_num_in_direction(person->tile, dir, ring);
                        if (tile != -1 && obj_blocking_at(obj_dude, tile, person->elevation) == NULL) {
                            Rect rect;
                            obj_move_to_tile(obj_dude, tile, person->elevation, &rect);
                            tile_set_center(obj_dude->tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
                            break;
                        }
                    }
                }
            }
            scripts_request_dialog(person);
            check_passed("talk");
        }
    } else if (cmd == "npc_cycle") {
        // npc_cycle: the map editor's T on the nearest other character (ties it to the next NPC file).
        Object* nearest = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || o->tile == -1 || critter_is_dead(o)) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                nearest = o;
            }
        }
        const char* tiedBefore = nearest != NULL ? npcs_file_of(nearest) : NULL;
        std::string before = tiedBefore != NULL ? tiedBefore : "nothing";
        const char* file = nearest != NULL ? npcs_editor_cycle(nearest) : NULL;
        if (file == NULL) {
            char** files;
            int count = db_get_file_list("EDITOR\\NPC\\*.TXT", &files, NULL, 0);
            if (count > 0) {
                db_free_file_list(&files, NULL);
            }
            result_line("NOTE npc_cycle: nearest %s (id %d, distance %d) was tied to %s; %d NPC file(s)",
                nearest != NULL ? critter_name(nearest) : "-", nearest != NULL ? nearest->id : -1, bestDistance,
                before.c_str(), count);
            check_failed("npc_cycle: no character or no NPC file");
        } else {
            result_line("NOTE npc_cycle: %s is %s now", file, critter_name(nearest));
            check_passed("npc_cycle " + std::string(file));
        }
    } else if (cmd == "npc_set" && w.size() >= 2) {
        // npc_set <FILE>: the nearest critter not yet tied to an NPC file becomes that character.
        Object* nearest = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || o->tile == -1 || npcs_file_of(o) != NULL) {
                continue;
            }
            int d = tile_dist(o->tile, obj_dude->tile);
            if (d < bestDistance) {
                bestDistance = d;
                nearest = o;
            }
        }
        if (nearest != NULL && npcs_editor_set(nearest, w[1].c_str())) {
            result_line("NOTE npc_set: %s (id %d) is %s now, dead %d, anim %d", w[1].c_str(), nearest->id,
                critter_name(nearest), critter_is_dead(nearest) ? 1 : 0, FID_ANIM_TYPE(nearest->fid));
            check_passed("npc_set " + w[1]);
        } else {
            check_failed("npc_set " + w[1] + ": no untied critter or no such file");
        }
    } else if (cmd == "place_scenery" && w.size() >= 3) {
        // place_scenery <pid> <distance>: a piece of scenery that many hexes east of the player.
        Object* thing = NULL;
        int tile = tile_num_in_direction(obj_dude->tile, 2, atoi(w[2].c_str()));
        if (tile != -1 && obj_pid_new(&thing, atoi(w[1].c_str())) != -1 && thing != NULL) {
            Rect rect;
            obj_move_to_tile(thing, tile, obj_dude->elevation, &rect);
            tile_refresh_display();
            autotest_scenery = thing;
            result_line("NOTE place_scenery pid %d on tile %d", thing->pid, tile);
            check_passed("place_scenery " + w[1]);
        } else {
            check_failed("place_scenery " + w[1]);
        }
    } else if (cmd == "rope_hole") {
        // rope_hole [presses]: the editor's U on the last placed scenery (each press: one more rope).
        int presses = w.size() >= 2 ? atoi(w[1].c_str()) : 1;
        for (int press = 0; press < presses; press++) {
            mapcfg_editor_rope(autotest_scenery);
        }
        check_passed("rope_hole x" + std::to_string(presses));
    } else if (cmd == "give_item" && w.size() >= 3) {
        // give_item <pid> <count>: into the player's inventory.
        Object* item = NULL;
        if (obj_pid_new(&item, atoi(w[1].c_str())) != -1 && item != NULL && item_add_force(obj_dude, item, atoi(w[2].c_str())) == 0) {
            obj_disconnect(item, NULL);
            check_passed("give_item " + w[1] + " x" + w[2]);
        } else {
            check_failed("give_item " + w[1]);
        }
    } else if (cmd == "use_item_on" && w.size() >= 2) {
        // use_item_on <item pid>: the player uses that item (from the inventory) on the last placed scenery.
        Object* item = inven_pid_is_carried_ptr(obj_dude, atoi(w[1].c_str()));
        if (item == NULL || autotest_scenery == NULL) {
            check_failed("use_item_on: no such item or no scenery");
        } else {
            obj_use_item_on(obj_dude, autotest_scenery, item);
            check_passed("use_item_on " + w[1]);
        }
    } else if (cmd == "use_scenery") {
        // use_scenery: the player uses (clicks) the last placed scenery.
        if (autotest_scenery == NULL) {
            check_failed("use_scenery: none placed");
        } else {
            obj_use(obj_dude, autotest_scenery);
            check_passed("use_scenery");
        }
    } else if (cmd == "pick_pid" && w.size() >= 2) {
        // pick_pid <pid>: the nearest object of that kind becomes "the last placed" (use_item_on, goto_last...).
        int pid = atoi(w[1].c_str());
        Object* best = NULL;
        int bestDistance = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (o->pid == pid && o->tile >= 0 && tile_dist(o->tile, obj_dude->tile) < bestDistance) {
                bestDistance = tile_dist(o->tile, obj_dude->tile);
                best = o;
            }
        }
        autotest_scenery = best;
        if (best != NULL) {
            result_line("NOTE pick_pid %d: tile %d, %d hexes away", pid, best->tile, bestDistance);
            check_passed("pick_pid " + w[1]);
        } else {
            check_failed("pick_pid " + w[1] + ": none here");
        }
    } else if (cmd == "clear_map") {
        // clear_map: everything off this elevation but the player -- walls, scenery, items, critters, exits (a map
        // to be built anew by the commands that follow).
        std::vector<Object*> gone;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile >= 0 && o != obj_dude && !coopnet_is_companion(o) && FID_TYPE(o->fid) != OBJ_TYPE_TILE) {
                gone.push_back(o);
            }
        }
        std::sort(gone.begin(), gone.end());
        gone.erase(std::unique(gone.begin(), gone.end()), gone.end());
        for (Object* o : gone) {
            if (obj_is_alive(o)) {
                autotest_erase(o);
            }
        }
        tile_refresh_display();
        result_line("NOTE clear_map: %d removed", (int)gone.size());
        check_passed("clear_map");
    } else if (cmd == "floor_fill" && w.size() >= 2) {
        // floor_fill <art>: every floor square of this elevation that picture (1 = nothing, black).
        int picture = atoi(w[1].c_str()) & 0xFFF;
        int* squares = square_data[map_elevation].field_0;
        for (int index = 0; index < SQUARE_GRID_SIZE; index++) {
            squares[index] = (squares[index] & ~0xFFF) | picture;
        }
        tile_refresh_display();
        check_passed("floor_fill " + w[1]);
    } else if (cmd == "set_flag" && w.size() >= 3) {
        // set_flag <name> <value>: a flag of the NPC files (quests are flags too: 1 running, 2 done).
        npcs_set_flag(w[1].c_str(), atoi(w[2].c_str()));
        check_passed("set_flag " + w[1]);
    } else if (cmd == "game_lines") {
        // game_lines: the editor's NPC tool with Ctrl on the nearest person with a script (a character of the
        // game): its extra-lines file from the example.
        Object* person = NULL;
        int best = 1 << 30;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) == OBJ_TYPE_CRITTER && o != obj_dude && o->sid != -1 && o->tile != -1 && !critter_is_dead(o) && (o->flags & OBJECT_HIDDEN) == 0
                && !coopnet_is_companion(o) && tile_dist(o->tile, obj_dude->tile) < best) {
                best = tile_dist(o->tile, obj_dude->tile);
                person = o;
            }
        }
        const char* path = person != NULL ? npcs_editor_game(person) : NULL;
        if (path != NULL) {
            result_line("NOTE game_lines: pid %d -> %s", person->pid, path);
            check_passed("game_lines");
        } else {
            check_failed("game_lines: nobody with a script here");
        }
    } else if (cmd == "list_critters" || cmd == "list_scripted") {
        // list_critters: every critter of this elevation: pid, tile, hp, dead or not, script, NPC tie.
        if (cmd == "list_scripted") {
            // list_scripted: every object of this elevation that is not a critter and has a script: pid, tile, script index.
            int total = 0;
            for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
                if (FID_TYPE(o->fid) == OBJ_TYPE_CRITTER || o->tile == -1 || o->sid == -1) {
                    continue;
                }
                Script* scr = NULL;
                if (scr_ptr(o->sid, &scr) == -1 || scr == NULL) {
                    continue;
                }
                total++;
                result_line("NOTE scripted pid %d type %d tile %d script %d", o->pid, FID_TYPE(o->fid), o->tile, scr->scr_script_idx);
            }
            result_line("NOTE scripted objects: %d", total);
            check_passed("list_scripted");
            return;
        }
        int total = 0;
        int dead = 0;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o->tile == -1 || (o->flags & OBJECT_HIDDEN) != 0) {
                continue;
            }
            total++;
            bool isDead = critter_is_dead(o);
            dead += isDead ? 1 : 0;
            const char* tie = npcs_file_of(o);
            Script* scr = NULL;
            int scriptIndex = (o->sid != -1 && scr_ptr(o->sid, &scr) != -1 && scr != NULL) ? scr->scr_script_idx : -1;
            result_line("NOTE critter pid %d id %d tile %d hp %d dead %d results 0x%x sid %d script %d tie %s", o->pid, o->id, o->tile,
                o->data.critter.hp, isDead ? 1 : 0, o->data.critter.combat.results, o->sid, scriptIndex, tie != NULL ? tie : "-");
        }
        result_line("NOTE critters: %d, dead %d", total, dead);
        check_passed("list_critters");
    } else if (cmd == "pose_last") {
        // pose_last: the editor's NPC tool with Shift on the last placed critter (lying, then dead).
        const char* pose = autotest_scenery != NULL ? npcs_editor_pose(autotest_scenery) : NULL;
        if (pose != NULL) {
            check_passed(std::string("pose_last ") + pose);
        } else {
            check_failed("pose_last: no critter, or a body already");
        }
    } else if (cmd == "loot_last") {
        // loot_last: the loot screen of the last placed/picked object (a critter is killed first, to be a body).
        if (autotest_scenery == NULL) {
            check_failed("loot_last: nothing placed");
        } else {
            if (FID_TYPE(autotest_scenery->fid) == OBJ_TYPE_CRITTER && !critter_is_dead(autotest_scenery)) {
                critter_kill(autotest_scenery, -1, false);
            }
            check_passed("loot_last");
            loot_container(obj_dude, autotest_scenery);
        }
    } else if (cmd == "set_from_box" && w.size() >= 6) {
        // set_from_box <NAME> <x0> <y0> <x1> <y1>: the walls and scenery in that hex box become the editor set NAME.
        int count = mapedit_set_from_box(w[1].c_str(), atoi(w[2].c_str()), atoi(w[3].c_str()), atoi(w[4].c_str()), atoi(w[5].c_str()));
        if (count > 0) {
            check_passed("set_from_box " + w[1] + ": " + std::to_string(count));
        } else {
            check_failed("set_from_box " + w[1] + ": nothing in the box");
        }
    } else if (cmd == "place_set" && w.size() >= 3) {
        // place_set <NAME> <tile> [tile ...]: the editor set placed with its corner on each tile.
        for (size_t i = 2; i < w.size(); i++) {
            mapedit_place_set_at(w[1].c_str(), atoi(w[i].c_str()));
        }
        tile_refresh_display();
        check_passed("place_set " + w[1]);
    } else if (cmd == "roof_fill" && w.size() >= 2) {
        // roof_fill <art>: every roof square of this elevation that picture (1 = no roof). A map copied from
        // another kept its roofs, drawn over everything built anew (a black screen).
        int picture = atoi(w[1].c_str()) & 0xFFF;
        int* squares = square_data[map_elevation].field_0;
        for (int index = 0; index < SQUARE_GRID_SIZE; index++) {
            squares[index] = (squares[index] & ~(0xFFF << 16)) | (picture << 16);
        }
        tile_refresh_display();
        check_passed("roof_fill " + w[1]);
    } else if (cmd == "floor_hexes" && w.size() >= 3) {
        // floor_hexes <art> <tile> [tile ...]: the floor square under each of those hexes that picture.
        int picture = atoi(w[1].c_str()) & 0xFFF;
        int* squares = square_data[map_elevation].field_0;
        for (size_t i = 2; i < w.size(); i++) {
            int tile = atoi(w[i].c_str());
            int square = (tile / 200 / 2) * 100 + (tile % 200) / 2;
            if (square >= 0 && square < SQUARE_GRID_SIZE) {
                squares[square] = (squares[square] & ~0xFFF) | picture;
            }
        }
        check_passed("floor_hexes");
    } else if (cmd == "place_at" && w.size() >= 3) {
        // place_at <pid> <tile> [tile ...]: one of that object on each of those hexes.
        int pid = atoi(w[1].c_str());
        int placed = 0;
        for (size_t i = 2; i < w.size(); i++) {
            Object* thing = NULL;
            if (obj_pid_new(&thing, pid) != -1 && thing != NULL) {
                Rect rect;
                obj_move_to_tile(thing, atoi(w[i].c_str()), map_elevation, &rect);
                autotest_scenery = thing;
                placed++;
            }
        }
        if (placed == (int)w.size() - 2) {
            check_passed("place_at " + w[1]);
        } else {
            check_failed("place_at " + w[1]);
        }
    } else if (cmd == "player_to" && w.size() >= 2) {
        // player_to <tile>: the player stands there (the map's start, once saved with set_start).
        Rect rect;
        obj_move_to_tile(obj_dude, atoi(w[1].c_str()), map_elevation, &rect);
        tile_set_center(obj_dude->tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
        check_passed("player_to " + w[1]);
    } else if (cmd == "set_start") {
        // set_start: this map of your own starts where the player stands (as the editor's Ctrl+S does).
        map_data.enteringTile = obj_dude->tile;
        map_data.enteringElevation = obj_dude->elevation;
        map_data.enteringRotation = obj_dude->rotation;
        check_passed("set_start");
    } else if (cmd == "block_oval" && w.size() >= 6) {
        // block_oval <pid> <dx> <dy> <rx> <ry>: that object (an invisible blocking hex) on every free hex inside an
        // oval of the screen: its middle dx, dy pixels from the last object's hex, rx, ry its half-width and height.
        int pid = atoi(w[1].c_str());
        int dx = atoi(w[2].c_str());
        int dy = atoi(w[3].c_str());
        int rx = atoi(w[4].c_str());
        int ry = atoi(w[5].c_str());
        int placed = 0;
        if (autotest_scenery != NULL && rx > 0 && ry > 0) {
            int ax;
            int ay;
            tile_coord(autotest_scenery->tile, &ax, &ay, autotest_scenery->elevation);
            int cx = ax + dx;
            int cy = ay + dy;
            int around = (rx > ry ? rx : ry) / 16 + 4;
            std::vector<int> tiles;
            for (int r = 0; r <= around; r++) {
                for (int dir = 0; dir < 6; dir++) {
                    int edge = tile_num_in_direction(autotest_scenery->tile, dir, r);
                    for (int step = 0; step < (r == 0 ? 1 : r); step++) {
                        int tile = r == 0 ? autotest_scenery->tile : tile_num_in_direction(edge, (dir + 2) % 6, step);
                        if (tile >= 0) {
                            tiles.push_back(tile);
                        }
                    }
                }
            }
            for (int tile : tiles) {
                int x;
                int y;
                tile_coord(tile, &x, &y, autotest_scenery->elevation);
                // tile_coord gives the hex's top left corner; its middle is 16, 8 further.
                double fx = (x + 16 - cx) / (double)rx;
                double fy = (y + 8 - cy) / (double)ry;
                if (fx * fx + fy * fy > 1.0 || obj_blocking_at(NULL, tile, autotest_scenery->elevation) != NULL) {
                    continue;
                }
                Object* block = NULL;
                if (obj_pid_new(&block, pid) != -1 && block != NULL) {
                    Rect rect;
                    obj_move_to_tile(block, tile, autotest_scenery->elevation, &rect);
                    placed++;
                }
            }
        }
        tile_refresh_display();
        result_line("NOTE block_oval: %d hexes", placed);
        if (placed > 0) {
            check_passed("block_oval");
        } else {
            check_failed("block_oval: none placed");
        }
    } else if (cmd == "replace_last" && w.size() >= 2) {
        // replace_last <pid>: the last placed/picked object is swapped for a new one of that kind on the same hex
        // (its settings by tile -- a rope hole -- stay with the hex).
        Object* old = autotest_scenery;
        Object* fresh = NULL;
        if (old != NULL && obj_pid_new(&fresh, atoi(w[1].c_str())) != -1 && fresh != NULL) {
            int tile = old->tile;
            int elevation = old->elevation;
            autotest_erase(old);
            Rect rect;
            obj_move_to_tile(fresh, tile, elevation, &rect);
            autotest_scenery = fresh;
            tile_refresh_display();
            result_line("NOTE replace_last: pid %d on tile %d", fresh->pid, tile);
            check_passed("replace_last " + w[1]);
        } else {
            check_failed("replace_last " + w[1]);
        }
    } else if (cmd == "goto_last" && w.size() >= 2) {
        // goto_last <hexes>: the player is put on a free hex that many hexes from the last placed/picked object.
        bool moved = false;
        if (autotest_scenery != NULL) {
            int want = atoi(w[1].c_str());
            for (int r = want; r < want + 6 && !moved; r++) {
                for (int dir = 0; dir < 6 && !moved; dir++) {
                    int tile = tile_num_in_direction(autotest_scenery->tile, dir, r);
                    if (tile >= 0 && obj_blocking_at(obj_dude, tile, map_elevation) == NULL) {
                        Rect rect;
                        obj_move_to_tile(obj_dude, tile, map_elevation, &rect);
                        tile_set_center(obj_dude->tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS);
                        moved = true;
                    }
                }
            }
        }
        if (moved) {
            check_passed("goto_last " + w[1]);
        } else {
            check_failed("goto_last: nowhere to stand");
        }
    } else if (cmd == "npcs_paused" && w.size() >= 2) {
        npcs_set_paused(w[1] == "on");
        check_passed("npcs_paused " + w[1]);
    } else if (cmd == "clear_exits") {
        // clear_exits: the base map's own exit grids out (they lead to its old places).
        std::vector<Object*> gone;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile >= 0 && FID_TYPE(o->fid) == OBJ_TYPE_MISC && o->pid >= 0x5000010 && o->pid <= 0x5000017) {
                gone.push_back(o);
            }
        }
        std::sort(gone.begin(), gone.end());
        gone.erase(std::unique(gone.begin(), gone.end()), gone.end());
        for (Object* o : gone) {
            if (obj_is_alive(o)) {
                autotest_erase(o);
            }
        }
        result_line("NOTE clear_exits: %d removed", (int)gone.size());
        check_passed("clear_exits");
    } else if (cmd == "clear_critters") {
        // clear_critters: every critter on this elevation but the player (a base map's own creatures out).
        std::vector<Object*> gone;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile >= 0 && FID_TYPE(o->fid) == OBJ_TYPE_CRITTER && o != obj_dude && !coopnet_is_companion(o)) {
                gone.push_back(o);
            }
        }
        std::sort(gone.begin(), gone.end());
        gone.erase(std::unique(gone.begin(), gone.end()), gone.end());
        for (Object* o : gone) {
            if (obj_is_alive(o)) {
                autotest_erase(o);
            }
        }
        tile_refresh_display();
        result_line("NOTE clear_critters: %d removed", (int)gone.size());
        check_passed("clear_critters");
    } else if (cmd == "place_far" && w.size() >= 3) {
        // place_far <pid> <steps> [NPC file]: a free hex about that many walking steps from the player (the first
        // found at that distance, going round), the object put there; with an NPC file it becomes that character.
        int pid = atoi(w[1].c_str());
        int steps = atoi(w[2].c_str());
        static int distanceTo[40000];
        for (int i = 0; i < 40000; i++) {
            distanceTo[i] = -1;
        }
        std::vector<int> queue;
        queue.push_back(obj_dude->tile);
        distanceTo[obj_dude->tile] = 0;
        std::vector<int> candidates;
        for (size_t head = 0; head < queue.size(); head++) {
            int tile = queue[head];
            if (distanceTo[tile] == steps) {
                candidates.push_back(tile);
                continue;
            }
            for (int dir = 0; dir < 6; dir++) {
                int next = tile_num_in_direction(tile, dir, 1);
                if (next < 0 || next >= 40000 || distanceTo[next] != -1 || obj_blocking_at(NULL, next, map_elevation) != NULL) {
                    continue;
                }
                distanceTo[next] = distanceTo[tile] + 1;
                queue.push_back(next);
            }
        }
        // Spread: placed ones (a few per command line) take candidates in turn; "far" = the farthest reached.
        static int turn = 0;
        if (candidates.empty() && !queue.empty()) {
            candidates.push_back(queue.back());
        }
        Object* thing = NULL;
        if (!candidates.empty() && obj_pid_new(&thing, pid) != -1 && thing != NULL) {
            int tile = candidates[(turn * 7919) % candidates.size()];
            turn++;
            Rect rect;
            obj_move_to_tile(thing, tile, map_elevation, &rect);
            if (FID_TYPE(thing->fid) == OBJ_TYPE_CRITTER) {
                obj_set_rotation(thing, (turn * 5) % 6, &rect);
            }
            autotest_scenery = thing;
            if (w.size() >= 4) {
                npcs_editor_set(thing, w[3].c_str());
            }
            tile_refresh_display();
            result_line("NOTE place_far pid %d at %d steps: tile %d (of %d spots)", pid, steps, tile, (int)candidates.size());
            check_passed("place_far " + w[1]);
        } else {
            check_failed("place_far " + w[1] + ": no spot");
        }
    } else if (cmd == "place_near_last" && w.size() >= 3) {
        // place_near_last <pid> <count> [ring]: that many of it on free hexes around the last placed object.
        int pid = atoi(w[1].c_str());
        int count = atoi(w[2].c_str());
        int ring = w.size() >= 4 ? atoi(w[3].c_str()) : 3;
        int placed = 0;
        if (autotest_scenery != NULL) {
            for (int r = 1; r <= ring + 3 && placed < count; r++) {
                for (int dir = 0; dir < 6 && placed < count; dir++) {
                    int tile = tile_num_in_direction(tile_num_in_direction(autotest_scenery->tile, dir, r), (dir + 2) % 6, (r + dir) % 2);
                    if (tile < 0 || obj_blocking_at(NULL, tile, map_elevation) != NULL) {
                        continue;
                    }
                    Object* thing = NULL;
                    if (obj_pid_new(&thing, pid) != -1 && thing != NULL) {
                        Rect rect;
                        obj_move_to_tile(thing, tile, map_elevation, &rect);
                        placed++;
                    }
                }
            }
        }
        tile_refresh_display();
        if (placed == count) {
            check_passed("place_near_last " + w[1] + " x" + w[2]);
        } else {
            check_failed("place_near_last " + w[1] + ": placed " + std::to_string(placed) + " of " + w[2]);
        }
    } else if (cmd == "exit_far" && w.size() >= 3) {
        // exit_far <steps> <map number> : exit grids (3) about that many steps away, leading to that map (200 + n
        // for MYMAPnn, -2 the world map), where it starts.
        int steps = atoi(w[1].c_str());
        int destination = atoi(w[2].c_str());
        execute_line("place_far 83886096 " + std::to_string(steps), now);
        Object* first = autotest_scenery;
        int made = 0;
        if (first != NULL && first->pid == 0x5000010) {
            std::vector<Object*> grids;
            grids.push_back(first);
            for (int dir = 0; dir < 6 && grids.size() < 3; dir++) {
                int tile = tile_num_in_direction(first->tile, dir, 1);
                if (tile < 0 || obj_blocking_at(NULL, tile, map_elevation) != NULL) {
                    continue;
                }
                Object* grid = NULL;
                if (obj_pid_new(&grid, 0x5000010) != -1 && grid != NULL) {
                    Rect rect;
                    obj_move_to_tile(grid, tile, map_elevation, &rect);
                    grids.push_back(grid);
                }
            }
            for (Object* grid : grids) {
                grid->data.misc.map = destination;
                grid->data.misc.tile = -1;
                grid->data.misc.elevation = 0;
                grid->data.misc.rotation = 0;
                made++;
            }
        }
        if (made > 0) {
            result_line("NOTE exit_far: %d exit grid(s) at tile %d to map %d", made, first->tile, destination);
            check_passed("exit_far to " + w[2]);
        } else {
            check_failed("exit_far: none placed");
        }
    } else if (cmd == "exit_at" && w.size() >= 3) {
        // exit_at <map number> <tile> [tile ...]: an exit grid on each tile, leading to that map (200 + n for
        // MYMAPnn, -2 the world map), where it starts.
        int made = 0;
        for (size_t i = 2; i < w.size(); i++) {
            Object* grid = NULL;
            if (obj_pid_new(&grid, 0x5000010) != -1 && grid != NULL) {
                Rect rect;
                obj_move_to_tile(grid, atoi(w[i].c_str()), map_elevation, &rect);
                grid->data.misc.map = atoi(w[1].c_str());
                grid->data.misc.tile = -1;
                grid->data.misc.elevation = 0;
                grid->data.misc.rotation = 0;
                made++;
            }
        }
        check_passed("exit_at " + w[1] + ": " + std::to_string(made));
    } else if (cmd == "map_music" && w.size() >= 2) {
        // map_music <NAME>: this map of your own plays SOUND\MUSIC\<NAME>.ACM (saved in its .CFG).
        mapcfg_set_music(w[1].c_str());
        check_passed("map_music " + w[1]);
    } else if (cmd == "music_is") {
        result_line("NOTE music: %s", mapcfg_music() != NULL ? mapcfg_music() : "(the desert's)");
        check_passed("music_is");
    } else if (cmd == "map_light" && w.size() >= 2) {
        // map_light <presses>: the editor's L that many times (100 -> 60 -> 40 -> 25 -> 12 -> 5 percent).
        for (int press = 0; press < atoi(w[1].c_str()); press++) {
            mapcfg_editor_light();
        }
        check_passed("map_light x" + w[1]);
    } else if (cmd == "rope_dest" && w.size() >= 2) {
        // rope_dest <presses>: the editor's Ctrl+U on the last placed scenery (the next of your maps each time).
        for (int press = 0; press < atoi(w[1].c_str()); press++) {
            mapcfg_editor_rope_destination(autotest_scenery);
        }
        check_passed("rope_dest x" + w[1]);
    } else if (cmd == "discover_last" && w.size() >= 2) {
        // discover_last <presses>: the editor's D on the last placed object (250, 500, 1000, 2000 experience).
        for (int press = 0; press < atoi(w[1].c_str()); press++) {
            mapcfg_editor_discover(autotest_scenery);
        }
        check_passed("discover_last x" + w[1]);
    } else if (cmd == "save_own_map") {
        // save_own_map: this map of your own into DATA\EDITOR\<its name> (as the editor's Ctrl+S, the start kept).
        char path[COMPAT_MAX_PATH];
        snprintf(path, sizeof(path), "EDITOR\\%s", map_data.name);
        DB_FILE* stream = map_is_own() ? db_fopen(path, "wb") : NULL;
        int rc = -1;
        if (stream != NULL) {
            rc = map_save_file(stream);
            db_fclose(stream);
        }
        if (rc == 0) {
            check_passed(std::string("save_own_map ") + path);
        } else {
            check_failed(std::string("save_own_map ") + path);
        }
    } else if (cmd == "dump_map") {
        // dump_map: a text picture of the map on this elevation (map_<elevation>.txt in the results): # wall,
        // s scenery that blocks, , flat scenery, c critter, E exit grid, i item, @ the player. The screen's left is
        // the picture's left (hex x grows to the left in Fallout): column = 199 - x.
        static char grid[200][201];
        for (int y = 0; y < 200; y++) {
            memset(grid[y], ' ', 200);
            grid[y][200] = '\0';
        }
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (o->tile < 0 || o->tile >= 40000) {
                continue;
            }
            int x = o->tile % 200;
            int y = o->tile / 200;
            char c = ' ';
            switch (FID_TYPE(o->fid)) {
            case OBJ_TYPE_WALL:
                c = '#';
                break;
            case OBJ_TYPE_SCENERY:
                c = (o->flags & OBJECT_NO_BLOCK) != 0 ? ',' : 's';
                break;
            case OBJ_TYPE_CRITTER:
                c = o == obj_dude ? '@' : 'c';
                break;
            case OBJ_TYPE_MISC:
                c = (o->pid >= 0x5000010 && o->pid <= 0x5000017) ? 'E' : ' ';
                break;
            case OBJ_TYPE_ITEM:
                c = 'i';
                break;
            }
            if (c != ' ' && (grid[y][199 - x] == ' ' || c == '@' || c == 'E')) {
                grid[y][199 - x] = c;
            }
        }
        std::string mapName = map_data.name;
        if (mapName.find('.') != std::string::npos) {
            mapName = mapName.substr(0, mapName.find('.'));
        }
        std::string path = g_outDir + "\\map_" + mapName + "_" + std::to_string(map_elevation) + ".txt";
        FILE* f = compat_fopen(path.c_str(), "w");
        if (f != NULL) {
            fprintf(f, "map %s elevation %d, player on tile %d (x %d, y %d). Column = 199 - x.\n",
                map_data.name, map_elevation, obj_dude->tile, obj_dude->tile % 200, obj_dude->tile / 200);
            fprintf(f, "player elevation %d, flags 0x%x, fid 0x%x; view center %d; map flags 0x%x\n",
                obj_dude->elevation, obj_dude->flags, obj_dude->fid, tile_center_tile, map_data.flags);
            for (int y = 0; y < 200; y++) {
                std::string row = grid[y];
                if (row.find_first_not_of(' ') == std::string::npos) {
                    continue;
                }
                fprintf(f, "%3d|%s|\n", y, row.c_str());
            }
            fclose(f);
            // And every wall and scenery object: "tile pid flags" (what a cave is made of, piece by piece).
            std::string objectsPath = g_outDir + "\\objects_" + mapName + "_" + std::to_string(map_elevation) + ".txt";
            FILE* objects = compat_fopen(objectsPath.c_str(), "w");
            if (objects != NULL) {
                for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
                    int type = FID_TYPE(o->fid);
                    if (o->tile >= 0 && (type == OBJ_TYPE_WALL || type == OBJ_TYPE_SCENERY)) {
                        fprintf(objects, "%d %d %d 0x%x\n", o->tile, type, o->pid & 0xFFFFFF, o->flags);
                    }
                }
                fclose(objects);
            }
            check_passed("dump_map " + path);
        } else {
            check_failed("dump_map: cannot write " + path);
        }
    } else if (cmd == "light_is") {
        result_line("NOTE light: ambient %d (of 65536)", light_get_ambient());
        check_passed("light_is");
    } else if (cmd == "kill_enemies") {
        // kill_enemies: everyone in a fight who is not on the player's team dies, so the fight ends -- while
        // one is going on, teleports wait. Nothing happens outside a fight.
        int killed = 0;
        if (isInCombat()) {
            for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
                if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || o->tile == -1 || critter_is_dead(o)
                    || isPartyMember(o) || o->data.critter.combat.team == obj_dude->data.critter.combat.team) {
                    continue;
                }
                critter_adjust_hits(o, -999);
                killed++;
            }
        }
        result_line("NOTE kill_enemies: %d", killed);
    } else if (cmd == "kill_party" || cmd == "list_party") {
        // Host: kill (or just list) the party NPCs that follow the host, e.g. Ian.
        int found = 0;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1 || !isPartyMember(o)) {
                continue;
            }
            found++;
            result_line("NOTE party member pid %d tile %d dead %d", o->pid, o->tile, critter_is_dead(o) ? 1 : 0);
            if (cmd == "kill_party" && !critter_is_dead(o)) {
                critter_adjust_hits(o, -999);
            }
        }
        if (found == 0) {
            check_failed(cmd + ": no party member on this map");
        } else {
            check_passed(cmd);
        }
    } else if (cmd == "talk_barterer") {
        // talk_barterer [n]: start a conversation with the n-th nearest person who trades (0 = nearest);
        // the client asks the host, and drives it. Every candidate is listed once in the log.
        Object* me = coopnet_get_role() == CoopRole::Client ? coopnet_get_view_companion() : obj_dude;
        int wanted = w.size() >= 2 ? atoi(w[1].c_str()) : 0;
        std::vector<std::pair<int, Object*>> found;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || coopnet_is_companion(o) || o->tile == -1
                || (o->flags & OBJECT_HIDDEN) != 0 || critter_is_dead(o) || (o->sid == -1 && coopnet_get_role() != CoopRole::Client) || isPartyMember(o)) {
                continue;
            }
            Proto* proto = NULL;
            if (proto_ptr(o->pid, &proto) == -1 || proto == NULL || (proto->critter.data.flags & CRITTER_BARTER) == 0) {
                continue;
            }
            found.push_back(std::make_pair(me != NULL ? tile_dist(o->tile, me->tile) : 0, o));
        }
        std::sort(found.begin(), found.end(), [](const std::pair<int, Object*>& a, const std::pair<int, Object*>& b) { return a.first < b.first; });
        for (size_t i = 0; i < found.size() && i < 8; i++) {
            result_line("NOTE trader %d: pid %d at distance %d", static_cast<int>(i), found[i].second->pid, found[i].first);
        }
        Object* best = wanted >= 0 && wanted < static_cast<int>(found.size()) ? found[wanted].second : NULL;
        int bestDistance = best != NULL ? found[wanted].first : 0;
        if (best == NULL) {
            check_failed("talk_barterer: nobody here trades");
        } else {
            result_line("NOTE barterer pid %d at distance %d", best->pid, bestDistance);
            g_actionMark = log_position();
            g_haveActionMark = true;
            if (coopnet_get_role() == CoopRole::Client) {
                coopnet_on_client_talk_click(best);
            } else {
                action_talk_to(obj_dude, best); // walks up first, like a click on the person
            }
            check_passed("talk_barterer");
        }
    } else if (cmd == "barter") {
        // Press the conversation's Barter button.
        g_actionMark = log_position();
        g_haveActionMark = true;
        if (coopnet_get_role() == CoopRole::Client) {
            coopnet_on_client_dialogue_command(2);
        } else {
            gdActivateBarter(0);
        }
        check_passed("barter");
    } else if (cmd == "quest_state") {
        // A fingerprint of every global variable (quests, story, karma...) and this player's experience:
        // host and client must show the same fingerprint once the host's changes have been sent.
        uint32_t hash = 2166136261u;
        for (int i = 0; i < num_game_global_vars; i++) {
            hash = (hash ^ static_cast<uint32_t>(game_global_vars[i])) * 16777619u;
        }
        result_line("QUEST-STATE vars %d hash %08x, experience %d, level %d", num_game_global_vars, hash,
            stat_pc_get(PC_STAT_EXPERIENCE), stat_pc_get(PC_STAT_LEVEL));
        check_passed("quest_state");
    } else if (cmd == "gvar" && w.size() == 2) {
        // gvar <number>: what a global variable holds.
        int index = atoi(w[1].c_str());
        if (index < 0 || index >= num_game_global_vars) {
            check_failed("gvar: no global variable " + w[1]);
        } else {
            result_line("NOTE gvar %d = %d", index, game_get_global_var(index));
        }
    } else if (cmd == "gvar" && w.size() >= 3) {
        // gvar <number> <value>: set a global variable (a long test run pushes the water and invasion
        // deadlines away, or the game ends on day 150 in the middle of it).
        int index = atoi(w[1].c_str());
        if (index < 0 || index >= num_game_global_vars) {
            check_failed("gvar: no global variable " + w[1]);
        } else {
            game_set_global_var(index, atoi(w[2].c_str()));
            check_passed("gvar " + w[1] + " = " + w[2]);
        }
    } else if (cmd == "quest_step" && w.size() >= 2) {
        // quest_step <+n>: move the last global variable on by n (stands in for a quest advancing on the host).
        int index = num_game_global_vars - 1;
        int value = game_get_global_var(index) + atoi(w[1].c_str());
        game_set_global_var(index, value);
        result_line("NOTE global variable %d set to %d", index, value);
        check_passed("quest_step " + w[1]);
    } else if (cmd == "list_dead") {
        // Every dead critter on this map (a corpse of the friend's character where none should be shows up here).
        int dead = 0;
        int friendCorpses = 0;
        for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o->tile == -1 || !critter_is_dead(o)) {
                continue;
            }
            dead++;
            bool friendLike = o->pid == 0x10003E7 || o->pid == 16778215 || o->pid == 16777216;
            if (friendLike && o != obj_dude && o != autotest_any_companion()) {
                friendCorpses++;
            }
            result_line("DEAD pid=%d tile=%d fid=0x%x%s", o->pid, o->tile, o->fid, friendLike ? " <-- a player-character body" : "");
        }
        result_line("DEAD summary: %d dead critter(s), %d player-character body(ies)", dead, friendCorpses);
        if (friendCorpses == 0) {
            check_passed("no stray player-character bodies");
        } else {
            check_failed("a stray player-character body is on the map");
        }
    } else if (cmd == "caption") {
        // A caption for a recording: shown in the window's title bar and in the game's message pane.
        std::string text = rest_of_line(line, 1);
        if (gSdlWindow != NULL) {
            std::string title = "FALLOUT  -  " + text;
            SDL_SetWindowTitle(gSdlWindow, title.c_str());
        }
        char message[160];
        snprintf(message, sizeof(message), "%s", text.c_str());
        display_print(message);
        result_line("CAPTION %s", text.c_str());
    } else if (cmd == "called_shot" && w.size() >= 2) {
        // called_shot <head|left_arm|right_arm|torso|right_leg|left_leg|eyes|groin|off>: the body part an aimed shot hits.
        static const char* names[] = { "head", "left_arm", "right_arm", "torso", "right_leg", "left_leg", "eyes", "groin" };
        g_calledShot = -1;
        for (int i = 0; i < 8; i++) {
            if (w[1] == names[i]) {
                g_calledShot = i;
            }
        }
        check_passed("called_shot " + w[1]);
    } else if (cmd == "aim" && w.size() >= 2) {
        // aim on|off: switch the weapon to its aimed (called shot) mode, or back to a plain shot.
        bool wantAiming = w[1] == "on";
        for (int i = 0; i < 6; i++) {
            int hitMode;
            bool aiming = false;
            if (intface_get_attack(&hitMode, &aiming) == -1 || aiming == wantAiming) {
                break;
            }
            intface_toggle_item_state();
        }
        int hitMode;
        bool aimingNow = false;
        intface_get_attack(&hitMode, &aimingNow);
        if (aimingNow == wantAiming) {
            check_passed("aim " + w[1]);
        } else {
            check_failed("aim " + w[1] + " (this weapon has no aimed mode)");
        }
    } else if (cmd == "click_here") {
        int hx, hy;
        mouse_get_position(&hx, &hy);
        queue_click(hx, hy, MOUSE_STATE_LEFT_BUTTON_DOWN, false);
        g_waitUntil = now + 300;
    } else if (cmd == "quit") {
        finish(w.size() >= 2 ? atoi(w[1].c_str()) : (g_fail > 0 ? 1 : 0));
    } else {
        check_failed("unknown command: " + line);
    }

    if (g_abortOnFail && g_fail > 0) {
        finish(1);
    }
}

} // namespace

void autotest_parse_command_line(int argc, char** argv)
{
    for (int i = 0; i < argc; i++) {
        if (strncmp(argv[i], "--autotest=", 11) == 0) {
            g_scriptPath = argv[i] + 11;
        } else if (strncmp(argv[i], "--autotest-out=", 15) == 0) {
            g_outDir = argv[i] + 15;
        } else if (strncmp(argv[i], "--autotest-timeout=", 19) == 0) {
            g_timeoutMs = static_cast<uint32_t>(atoi(argv[i] + 19));
        } else if (strcmp(argv[i], "--autotest-hidden") == 0) {
            g_hidden = true;
        } else if (strncmp(argv[i], "--autotest-pos=", 15) == 0) {
            g_havePos = sscanf(argv[i] + 15, "%d,%d", &g_posX, &g_posY) == 2;
        }
    }

    if (g_scriptPath.empty()) {
        return;
    }

    FILE* script = compat_fopen(g_scriptPath.c_str(), "rb");
    if (script == NULL) {
        // A test that can't read its script must not go on as a normal, visible game.
        fprintf(stderr, "autotest: cannot open %s\n", g_scriptPath.c_str());
        exit(3);
    }
    std::string current;
    int c;
    while ((c = fgetc(script)) != EOF) {
        if (c == '\n') {
            g_lines.push_back(current);
            current.clear();
        } else {
            current.push_back(static_cast<char>(c));
        }
    }
    if (!current.empty()) {
        g_lines.push_back(current);
    }
    fclose(script);

    compat_mkdir(g_outDir.c_str());
    std::string resultPath = g_outDir + "/result.txt";
    g_result = compat_fopen(resultPath.c_str(), "wt");
    g_active = true;
}


bool autotest_god_mode()
{
    return g_godMode;
}

bool autotest_active()
{
    return g_active;
}

bool autotest_continue_menu()
{
    return g_continueMenu;
}

bool autotest_hidden()
{
    // A server (coopserver.cc) has no window either.
    return (g_active && g_hidden) || coopserver_active() || gfx_hdtool_active();
}

int autotest_mouse_buttons()
{
    return g_active ? g_buttons : 0;
}

bool autotest_key_held(int scancode)
{
    return g_active && scancode >= 0 && scancode < 512 && g_keyHeld[scancode];
}

int autotest_called_shot()
{
    return g_active ? g_calledShot : -1;
}

bool autotest_window_position(int* x, int* y)
{
    if (!g_active || !g_havePos) {
        return false;
    }
    *x = g_posX;
    *y = g_posY;
    return true;
}

void autotest_note_debug(const char* text)
{
    if (!g_active || text == NULL) {
        return;
    }
    g_log.append(text);
    if (g_log.size() > 600000) {
        g_log.erase(0, 300000);
        g_logDropped += 300000;
    }
}

void autotest_tick()
{
    if (!g_active || (g_inTick && (g_commandDepth == 0 || g_commandDepth > 3))) {
        return;
    }
    bool wasInTick = g_inTick;
    g_inTick = true;

    if (g_godMode) {
        for (Object* who : { obj_dude, autotest_any_companion() }) {
            if (who != NULL && who->data.critter.hp > 0 && who->data.critter.hp < 30) {
                who->data.critter.hp = 30;
            }
        }
    }

    uint32_t now = SDL_GetTicks();
    if (!g_started) {
        g_started = true;
        g_startMs = now;
        result_line("START script=%s lines=%d out=%s", g_scriptPath.c_str(), static_cast<int>(g_lines.size()), g_outDir.c_str());
    }

    if (now - g_startMs > g_timeoutMs) {
        check_failed("the script did not finish within the time limit");
        finish(2);
    }

    // One input step per tick, so a press and its release land on different frames.
    if (!g_steps.empty()) {
        if (g_stepDue == 0) {
            g_stepDue = now + g_steps.front().delayMs;
        }
        if (now >= g_stepDue) {
            apply_step(g_steps.front());
            g_steps.pop_front();
            g_stepDue = g_steps.empty() ? 0 : now + g_steps.front().delayMs;
        }
        g_inTick = wasInTick;
        return;
    }

    if (now < g_waitUntil) {
        g_inTick = wasInTick;
        return;
    }

    if (g_waitingFor) {
        if (log_contains_since(g_waitText, g_waitMark)) {
            g_waitingFor = false;
            check_passed("wait_for '" + g_waitText + "'");
        } else if (now >= g_waitDeadline) {
            g_waitingFor = false;
            check_failed("wait_for '" + g_waitText + "' (timed out)");
            if (g_abortOnFail) {
                finish(1);
            }
        } else {
            g_inTick = wasInTick;
            return;
        }
    }

    // The explore bot decides what to do next whenever it has nothing queued.
    if (g_exploreUntil != 0 && g_injected.empty()) {
        if (now >= g_exploreUntil) {
            g_exploreUntil = 0;
            explore_finish();
        } else if (now >= g_exploreNext) {
            g_commandDepth++;
            explore_decide(now);
            g_commandDepth--;
            g_exploreNext = now + 1200;
        }
    }

    while ((!g_injected.empty() || (g_exploreUntil == 0 && g_next < g_lines.size())) && g_steps.empty() && now >= g_waitUntil && !g_waitingFor) {
        std::string line;
        if (!g_injected.empty()) {
            line = g_injected.front();
            g_injected.pop_front();
        } else {
            line = g_lines[g_next++];
        }
        g_commandDepth++;
        execute_line(line, now);
        g_commandDepth--;
    }

    if (g_next >= g_lines.size() && g_exploreUntil == 0 && g_injected.empty() && g_steps.empty() && !g_waitingFor && now >= g_waitUntil) {
        finish(g_fail > 0 ? 1 : 0);
    }

    g_inTick = wasInTick;
}

} // namespace fallout
