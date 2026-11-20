#include "game/achieve.h"
#include "game/coopcontent.h"
#include "game/gamemode.h"
#include "game/npcs.h"
#include "game/modtext.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include <SDL.h>

#include "game/anim.h"
#include "game/art.h"
#include "game/clues.h"
#include "game/combat.h"
#include "game/combat_defs.h"
#include "game/combatai.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/gdialog.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/gconfig.h"
#include "game/map.h"
#include "game/mapcfg.h"
#include "game/mapedit.h"
#include "game/object.h"
#include "game/places.h"
#include "game/proto.h"
#include "game/roll.h"
#include "game/scripts.h"
#include "game/stat.h"
#include "game/tile.h"
#include "platform_compat.h"
#include "plib/db/db.h"
#include "plib/color/color.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/kb.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"

namespace fallout {

#define NPCS_TEAM_HOSTILE 77

// One NPC file, as read: its settings, and its dialogue sections in order.
typedef struct NpcAnswer {
    std::string condition; // shown only when this holds ("" = always)
    std::string text;
    std::string target; // a section name, or "end"
    std::vector<std::string> actions;
} NpcAnswer;

typedef struct NpcJump {
    std::string condition;
    std::string target;
} NpcJump;

typedef struct NpcSection {
    std::string name;
    std::string say;
    std::vector<NpcJump> jumps; // "if <condition> -> <section>": taken when the section comes up
    std::vector<NpcAnswer> answers;
} NpcSection;

typedef struct NpcDef {
    std::string name;
    std::string look;
    std::string team;
    std::string weapon;
    std::string armor;
    std::string items;
    int hp = 0;
    int caps = 0;
    // "" (stands as usual), "lying" (alive, on the ground: sick, wounded) or "dead" (a body, lootable).
    std::string pose;
    // Behaviour: how far (hexes) a hostile one notices the player, even in the dark (0 = as usual: what it can
    // see, up to 12); scouting at random within that many hexes of where it was placed (0 = stays); a patrol
    // route of tiles walked in turn, over and over (empty = none).
    int notice = 0;
    int wander = 0;
    std::vector<int> patrol;
    std::vector<NpcSection> sections;
} NpcDef;

static std::string npcs_trim(const std::string& text)
{
    size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

static std::string npcs_lower(std::string text)
{
    for (char& ch : text) {
        ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

static std::vector<std::string> npcs_split(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        size_t at = text.find(separator, start);
        parts.push_back(npcs_trim(text.substr(start, at == std::string::npos ? std::string::npos : at - start)));
        if (at == std::string::npos) {
            break;
        }
        start = at + 1;
    }
    return parts;
}

static bool npcs_read(const char* file, NpcDef* def)
{
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "%s\\NPC\\%s.TXT", coopcontent_editor_dir(), file);
    DB_FILE* stream = db_fopen(path, "rt");
    if (stream == NULL) {
        return false;
    }
    char line[512];
    NpcSection* section = NULL;
    while (db_fgets(line, sizeof(line), stream) != NULL) {
        std::string text = npcs_trim(line);
        if (text.empty() || text[0] == '#') {
            continue;
        }
        if (text[0] == '[') {
            size_t close = text.find(']');
            NpcSection fresh;
            fresh.name = npcs_lower(npcs_trim(text.substr(1, close == std::string::npos ? std::string::npos : close - 1)));
            def->sections.push_back(fresh);
            section = &(def->sections.back());
            continue;
        }
        if (section == NULL) {
            // Settings: key = value.
            size_t equals = text.find('=');
            if (equals == std::string::npos) {
                continue;
            }
            std::string key = npcs_lower(npcs_trim(text.substr(0, equals)));
            std::string value = npcs_trim(text.substr(equals + 1));
            if (key == "name") {
                def->name = value;
            } else if (key == "look") {
                def->look = value;
            } else if (key == "team") {
                def->team = npcs_lower(value);
            } else if (key == "weapon") {
                def->weapon = value;
            } else if (key == "armor") {
                def->armor = value;
            } else if (key == "items") {
                def->items = value;
            } else if (key == "hp") {
                def->hp = atoi(value.c_str());
            } else if (key == "caps") {
                def->caps = atoi(value.c_str());
            } else if (key == "pose") {
                def->pose = npcs_lower(value);
            } else if (key == "notice") {
                def->notice = atoi(value.c_str());
            } else if (key == "wander") {
                def->wander = atoi(value.c_str());
            } else if (key == "patrol") {
                for (const std::string& part : npcs_split(value, ' ')) {
                    if (!part.empty() && isdigit(static_cast<unsigned char>(part[0]))) {
                        def->patrol.push_back(atoi(part.c_str()));
                    }
                }
            }
            continue;
        }
        // A jump: "if <condition> -> section".
        if (npcs_lower(text).rfind("if ", 0) == 0 && text.find("->") != std::string::npos) {
            size_t arrow = text.find("->");
            NpcJump jump;
            jump.condition = npcs_trim(text.substr(3, arrow - 3));
            jump.target = npcs_lower(npcs_trim(text.substr(arrow + 2)));
            section->jumps.push_back(jump);
            continue;
        }
        // An answer: "1: text -> section | action | action", or "1 if <condition>: ..."; anything else is the
        // NPC's line.
        size_t colon = text.find(':');
        size_t digits = 0;
        while (digits < text.size() && isdigit(static_cast<unsigned char>(text[digits]))) {
            digits++;
        }
        std::string head = colon != std::string::npos ? npcs_trim(text.substr(digits, colon - digits)) : "";
        bool answerLine = digits > 0 && digits <= 2 && colon != std::string::npos
            && (head.empty() || npcs_lower(head).rfind("if ", 0) == 0);
        if (answerLine) {
            NpcAnswer answer;
            if (!head.empty()) {
                answer.condition = npcs_trim(head.substr(3));
            }
            std::string rest = text.substr(colon + 1);
            size_t arrow = rest.find("->");
            answer.text = npcs_trim(rest.substr(0, arrow));
            answer.target = "end";
            if (arrow != std::string::npos) {
                std::vector<std::string> parts = npcs_split(rest.substr(arrow + 2), '|');
                answer.target = npcs_lower(parts[0]);
                for (size_t index = 1; index < parts.size(); index++) {
                    if (!parts[index].empty()) {
                        answer.actions.push_back(parts[index]);
                    }
                }
            }
            section->answers.push_back(answer);
        } else {
            if (!section->say.empty()) {
                section->say += " ";
            }
            section->say += text;
        }
    }
    db_fclose(stream);
    return true;
}

// ---- Ties between critters on a map and NPC files: DATA\EDITOR\<MAP>.NPC ----

typedef struct NpcTie {
    int id;
    std::string file; // "-" = no file: only a pose (a body or someone lying, set with the editor's NPC tool)
    std::string pose; // this one's own pose ("" = the file's)
} NpcTie;

static std::string npcs_ties_map;
static std::vector<NpcTie> npcs_ties;

static std::string npcs_map_base()
{
    char name[16];
    map_get_name(name);
    std::string base = name;
    size_t dot = base.find('.');
    return dot == std::string::npos ? base : base.substr(0, dot);
}

static void npcs_ties_load()
{
    std::string base = npcs_map_base();
    if (base == npcs_ties_map) {
        return;
    }
    npcs_ties_map = base;
    npcs_ties.clear();
    if (base.empty()) {
        // Between maps (the name is cleared while the next one loads): no ties, and no file called ".NPC"
        // that every map would then share.
        return;
    }
    // Coop: your characters on a game map only in a playthrough with MY MAPS on (or in the editor).
    if (!map_is_own_name(base.c_str()) && !game_user_content()) {
        return;
    }
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "%s\\%s.NPC", coopcontent_editor_dir(), base.c_str());
    DB_FILE* stream = db_fopen(path, "rt");
    if (stream == NULL) {
        return;
    }
    char line[160];
    while (db_fgets(line, sizeof(line), stream) != NULL) {
        int id;
        char file[64];
        char pose[16] = "";
        if (sscanf(line, "%d %63s %15s", &id, file, pose) >= 2) {
            NpcTie tie;
            tie.id = id;
            tie.file = file;
            tie.pose = pose;
            npcs_ties.push_back(tie);
        }
    }
    db_fclose(stream);
}

static void npcs_ties_save()
{
    if (npcs_ties_map.empty()) {
        return;
    }
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "EDITOR\\%s.NPC", npcs_ties_map.c_str());
    DB_FILE* stream = db_fopen(path, "wt");
    if (stream == NULL) {
        return;
    }
    for (const NpcTie& tie : npcs_ties) {
        if (tie.pose.empty()) {
            db_fprintf(stream, "%d %s\n", tie.id, tie.file.c_str());
        } else {
            db_fprintf(stream, "%d %s %s\n", tie.id, tie.file.c_str(), tie.pose.c_str());
        }
    }
    db_fclose(stream);
}

const char* npcs_file_of(Object* critter)
{
    if (critter == NULL || critter == obj_dude || FID_TYPE(critter->fid) != OBJ_TYPE_CRITTER) {
        return NULL;
    }
    npcs_ties_load();
    for (const NpcTie& tie : npcs_ties) {
        if (tie.id == critter->id) {
            return tie.file.c_str();
        }
    }
    return NULL;
}

const char* npcs_name(Object* critter)
{
    static std::string name;
    const char* file = npcs_file_of(critter);
    if (file == NULL) {
        return NULL;
    }
    NpcDef def;
    if (!npcs_read(file, &def) || def.name.empty()) {
        return NULL;
    }
    name = def.name;
    return name.c_str();
}

// ---- Things in the files by the names the game shows ----

static int npcs_pid_by_name(int type, const std::string& wanted)
{
    std::string lower = npcs_lower(wanted);
    int count = proto_max_id(type);
    for (int index = 1; index <= count; index++) {
        int pid = (type << 24) | index;
        char* name = proto_name(pid);
        if (name != NULL && npcs_lower(name) == lower) {
            return pid;
        }
    }
    return -1;
}

// "Stimpak x2" -> the item's pid and 2.
static int npcs_item(const std::string& text, int* count)
{
    std::string name = npcs_trim(text);
    *count = 1;
    size_t times = npcs_lower(name).rfind(" x");
    if (times != std::string::npos && times + 2 < name.size() && isdigit(static_cast<unsigned char>(name[times + 2]))) {
        *count = atoi(name.c_str() + times + 2);
        name = npcs_trim(name.substr(0, times));
    }
    return npcs_pid_by_name(OBJ_TYPE_ITEM, name);
}

static Object* npcs_give_new(Object* owner, int pid, int count)
{
    Object* item = NULL;
    if (pid == -1 || obj_pid_new(&item, pid) == -1 || item == NULL) {
        return NULL;
    }
    if (item_add_force(owner, item, count > 0 ? count : 1) == -1) {
        obj_erase_object(item, NULL);
        return NULL;
    }
    // The inventory owns it now: off the map's list (else the next map load frees it from under the inventory).
    obj_disconnect(item, NULL);
    return item;
}

static void npcs_say(const char* text)
{
    char line[200];
    snprintf(line, sizeof(line), "%s", text);
    display_print(line);
    debug_printf("\nNPC: %s\n", text);
}

// Dresses `critter` as file `file` says: look, health, team, gear, caps. Kept with the map from then on.
static void npcs_apply_poses(bool readFiles);
static void npcs_apply_pose(Object* critter, const std::string& pose);

static void npcs_apply(Object* critter, const NpcDef& def)
{
    if (!def.look.empty()) {
        int pid = npcs_pid_by_name(OBJ_TYPE_CRITTER, def.look);
        Proto* proto;
        if (pid != -1 && proto_ptr(pid, &proto) != -1) {
            Rect rect;
            obj_change_fid(critter, proto->fid, &rect);
        } else {
            char text[160];
            snprintf(text, sizeof(text), "NPC: no critter called \"%s\" (look = a name from the editor's critter tab).", def.look.c_str());
            npcs_say(text);
        }
    }
    if (def.hp > 0) {
        critter->data.critter.hp = def.hp;
    }
    if (def.team == "hostile") {
        critter->data.critter.combat.team = NPCS_TEAM_HOSTILE;
    } else if (def.team == "friendly") {
        critter->data.critter.combat.team = obj_dude->data.critter.combat.team;
    } else if (!def.team.empty() && isdigit((unsigned char)def.team[0])) {
        // A side of its own (e.g. team = 70 for the Hub's soldiers, 71 for the Boneyard's): not the player's
        // enemy until attacked, and fighting with its own side.
        critter->data.critter.combat.team = atoi(def.team.c_str());
    }
    if (!def.items.empty()) {
        for (const std::string& entry : npcs_split(def.items, ',')) {
            int count;
            int pid = npcs_item(entry, &count);
            if (npcs_give_new(critter, pid, count) == NULL && !entry.empty()) {
                char text[160];
                snprintf(text, sizeof(text), "NPC: no item called \"%s\".", entry.c_str());
                npcs_say(text);
            }
        }
    }
    if (!def.weapon.empty()) {
        int count;
        Object* weapon = npcs_give_new(critter, npcs_item(def.weapon, &count), 1);
        if (weapon != NULL && inven_wield(critter, weapon, 1) == -1) {
            // Not every look has art for every weapon (a super mutant with a pistol): it stays in the inventory.
            char text[200];
            snprintf(text, sizeof(text), "This look can't hold \"%s\" -- it is in the inventory instead.", def.weapon.c_str());
            npcs_say(text);
        }
    }
    if (!def.armor.empty()) {
        int count;
        Object* armor = npcs_give_new(critter, npcs_item(def.armor, &count), 1);
        if (armor != NULL) {
            inven_wield(critter, armor, 0);
        }
    }
    if (def.caps > 0) {
        item_caps_adjust(critter, def.caps);
    }
}

// ---- The editor ----

static void npcs_tie(Object* critter, const char* file)
{
    npcs_ties_load();
    std::string pose;
    for (size_t index = 0; index < npcs_ties.size(); index++) {
        if (npcs_ties[index].id == critter->id) {
            pose = npcs_ties[index].pose;
            npcs_ties.erase(npcs_ties.begin() + index);
            break;
        }
    }
    // A pose of its own stays when the file changes (and needs a tie: "-" when there is no file).
    if (file == NULL && !pose.empty()) {
        file = "-";
    }
    if (file != NULL) {
        NpcTie tie;
        tie.id = critter->id;
        tie.file = file;
        tie.pose = pose;
        npcs_ties.push_back(tie);
    }
    npcs_ties_save();
}

const char* npcs_editor_pose(Object* critter)
{
    npcs_ties_load();
    NpcTie* found = NULL;
    for (NpcTie& tie : npcs_ties) {
        if (tie.id == critter->id) {
            found = &tie;
        }
    }
    if (found == NULL) {
        NpcTie tie;
        tie.id = critter->id;
        tie.file = "-";
        npcs_ties.push_back(tie);
        found = &(npcs_ties.back());
    }
    if (critter_is_dead(critter)) {
        return NULL; // a body stays one (ERASE it and place a new one)
    }
    found->pose = found->pose.empty() ? "lying" : "dead";
    std::string pose = found->pose;
    npcs_ties_save();
    npcs_apply_pose(critter, pose);
    static std::string result;
    result = pose;
    return result.c_str();
}

const char* npcs_editor_cycle(Object* critter)
{
    static std::string chosen;
    char** files;
    int count = db_get_file_list("EDITOR\\NPC\\*.TXT", &files, NULL, 0);
    std::vector<std::string> names;
    for (int index = 0; index < count; index++) {
        std::string name = files[index];
        size_t dot = name.find('.');
        names.push_back(dot == std::string::npos ? name : name.substr(0, dot));
    }
    if (count > 0) {
        db_free_file_list(&files, NULL);
    }

    const char* current = npcs_file_of(critter);
    size_t next = 0;
    if (current != NULL) {
        for (size_t index = 0; index < names.size(); index++) {
            if (compat_stricmp(names[index].c_str(), current) == 0) {
                next = index + 1;
            }
        }
    }
    if (next >= names.size()) {
        npcs_tie(critter, NULL);
        return NULL;
    }
    chosen = names[next];
    npcs_tie(critter, chosen.c_str());
    NpcDef def;
    if (npcs_read(chosen.c_str(), &def)) {
        npcs_apply(critter, def);
    }
    // Its pose at once (lying, a body).
    npcs_apply_poses(true);
    return chosen.c_str();
}

bool npcs_editor_set(Object* critter, const char* file)
{
    NpcDef def;
    if (critter == NULL || file == NULL || !npcs_read(file, &def)) {
        return false;
    }
    npcs_tie(critter, file);
    npcs_apply(critter, def);
    npcs_apply_poses(true);
    return true;
}

const char* npcs_editor_new(Object* critter)
{
    static char path[COMPAT_MAX_PATH];
    char name[16];
    int number = 1;
    for (; number < 100; number++) {
        snprintf(name, sizeof(name), "NPC%02d", number);
        snprintf(path, sizeof(path), "EDITOR\\NPC\\%s.TXT", name);
        DB_FILE* stream = db_fopen(path, "rb");
        if (stream == NULL) {
            break;
        }
        db_fclose(stream);
    }

    char* patches;
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patches)) {
        char dir[COMPAT_MAX_PATH];
        snprintf(dir, sizeof(dir), "%s\\EDITOR", patches);
        compat_mkdir(dir);
        snprintf(dir, sizeof(dir), "%s\\EDITOR\\NPC", patches);
        compat_mkdir(dir);
    }

    DB_FILE* stream = db_fopen(path, "wt");
    if (stream == NULL) {
        return NULL;
    }
    db_fputs("# A character of your own. Lines starting with # are notes. Save, then talk to it in the game.\n"
             "# look, weapon, armor and items take the names the game shows (the editor's tabs).\n"
             "name = Stranger\n"
             "# look = Super Mutant\n"
             "# hp = 30\n"
             "# team = hostile      (attacks on sight; friendly = on your side)\n"
             "# weapon = 10mm Pistol\n"
             "# armor = Leather Armor\n"
             "# items = Stimpak x2, Rock\n"
             "# caps = 50\n"
             "# pose = lying        (lying = sick or wounded on the ground; dead = a body to loot)\n"
             "# notice = 15         (a hostile one notices the player this many hexes away, even in the dark)\n"
             "# wander = 6          (scouts around where it was placed, this many hexes at most)\n"
             "# patrol = 20100 20110 19510   (walks these tiles in turn; the editor shows the tile under the mouse)\n"
             "\n"
             "# What it says. A [section] has its line(s), then numbered answers:\n"
             "#   1: answer text -> next section (or end) | what happens | ...\n"
             "# What can happen: give <item> [xN], take <item> [xN], caps <+/-number>, xp <number>, hostile,\n"
             "#   set <flag> <number>, add <flag> <number>, quest <id> <text> (in the Pip-Boy), done <id>\n"
             "# Flags are the character's memory (kept in your savegame, shared by all your characters). A quest's\n"
             "# own flag is 1 while it runs and 2 when done.\n"
             "# Only when something holds:  2 if <condition>: answer...     (an answer shows only then)\n"
             "#                             if <condition> -> section       (at the top of a section: go there)\n"
             "# Conditions: flag=1, flag>=2, flag!=0, flag, not flag, has Rock, has Stimpak x2, caps>=100; join with 'and'.\n"
             "[start]\n"
             "if rock=2 -> thanks\n"
             "Hello there. I haven't seen you around.\n"
             "1: Who are you? -> who\n"
             "2 if not rock: Need any help? -> job\n"
             "3 if rock=1 and has Rock: Here is your rock. -> thanks | take Rock | done rock | xp 50\n"
             "4: Goodbye. -> end\n"
             "\n"
             "[who]\n"
             "Just someone passing through, like you.\n"
             "1: Back. -> start\n"
             "\n"
             "[job]\n"
             "Bring me a rock. Any rock.\n"
             "1: I'll find one. -> end | quest rock Bring the stranger a rock\n"
             "\n"
             "[thanks]\n"
             "Thanks for the rock, friend.\n"
             "1: Goodbye. -> end\n",
        stream);
    db_fclose(stream);
    npcs_tie(critter, name);
    return path;
}

static std::string npcs_game_file(Object* critter);

const char* npcs_editor_game(Object* critter)
{
    static char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "EDITOR\\NPC\\%s.TXT", npcs_game_file(critter).c_str());
    DB_FILE* existing = db_fopen(path, "rb");
    if (existing != NULL) {
        db_fclose(existing);
        return path; // there already: edit it
    }
    char* patches;
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patches)) {
        char dir[COMPAT_MAX_PATH];
        snprintf(dir, sizeof(dir), "%s\\EDITOR", patches);
        compat_mkdir(dir);
        snprintf(dir, sizeof(dir), "%s\\EDITOR\\NPC", patches);
        compat_mkdir(dir);
        snprintf(dir, sizeof(dir), "%s\\EDITOR\\NPC\\GAME", patches);
        compat_mkdir(dir);
    }
    DB_FILE* stream = db_fopen(path, "wt");
    if (stream == NULL) {
        return NULL;
    }
    char mapName[16];
    map_get_name(mapName);
    db_fprintf(stream, "# Extra lines for a character of the game: %s (object %d, map %s).\n",
        critter_name(critter), critter->pid & 0xFFFFFF, mapName);
    db_fputs("# They come before its own conversation. An answer \"-> game\" goes on to the game's own conversation,\n"
             "# and \"if <condition> -> game\" at the top of [start] skips these lines (e.g. until a quest runs).\n"
             "# Everything your own characters can do works here too: quest, done, set, add, clue, give, take,\n"
             "# caps, xp, hostile (it attacks). Delete this file to give the character back its own conversation.\n"
             "\n"
             "# This example only shows while a quest \"waterwar\" runs (another character starts it with\n"
             "# \"quest waterwar ...\"); before that, the character talks as in the game.\n"
             "[start]\n"
             "if not waterwar -> game\n"
             "Yes? What is it?\n"
             "1: About the water in the canyon... -> topic\n"
             "2: [Something else] -> game\n"
             "\n"
             "[topic]\n"
             "I don't know what you are talking about.\n"
             "1: I think you do. -> end | clue Canyon: He was nervous when I asked about the water.\n"
             "2: [Back] -> game\n",
        stream);
    db_fclose(stream);
    return path;
}

// ---- Flags and quests (kept in the savegame: MOD.DAT, improve.cc) ----

typedef struct NpcQuest {
    std::string id;
    std::string place;
    std::string text;
} NpcQuest;

static std::vector<std::pair<std::string, int>> npcs_flags;
static std::vector<NpcQuest> npcs_quests;

static int* npcs_flag(const std::string& name, bool create)
{
    std::string key = npcs_lower(name);
    for (auto& flag : npcs_flags) {
        if (flag.first == key) {
            return &flag.second;
        }
    }
    if (!create) {
        return NULL;
    }
    npcs_flags.push_back(std::make_pair(key, 0));
    return &(npcs_flags.back().second);
}

static int npcs_flag_value(const std::string& name)
{
    int* value = npcs_flag(name, false);
    return value != NULL ? *value : 0;
}

int npcs_get_flag(const char* name)
{
    return npcs_flag_value(name);
}

void npcs_set_flag(const char* name, int value)
{
    *npcs_flag(name, true) = value;
}

void npcs_reset()
{
    npcs_flags.clear();
    npcs_quests.clear();
}

void npcs_save(FILE* file)
{
    for (const auto& flag : npcs_flags) {
        fprintf(file, "flag %s %d\n", flag.first.c_str(), flag.second);
    }
    for (const NpcQuest& quest : npcs_quests) {
        // The place may have spaces: '|' ends it.
        fprintf(file, "quest %s %s|%s\n", quest.id.c_str(), quest.place.c_str(), quest.text.c_str());
    }
}

bool npcs_load_word(const char* word, FILE* file)
{
    char name[64];
    if (strcmp(word, "flag") == 0) {
        int value;
        if (fscanf(file, "%63s %d", name, &value) == 2) {
            *npcs_flag(name, true) = value;
        }
        return true;
    }
    if (strcmp(word, "quest") == 0) {
        char line[512];
        if (fscanf(file, "%63s", name) == 1 && fgets(line, sizeof(line), file) != NULL) {
            std::string rest = npcs_trim(line);
            size_t bar = rest.find('|');
            NpcQuest quest;
            quest.id = npcs_lower(name);
            quest.place = bar != std::string::npos ? rest.substr(0, bar) : "";
            quest.text = bar != std::string::npos ? rest.substr(bar + 1) : rest;
            npcs_quests.push_back(quest);
        }
        return true;
    }
    return false;
}

// Where quests started here go in the Pip-Boy: the place's name on the world map, or the map's.
static std::string npcs_here()
{
    std::string base = npcs_map_base();
    places_load();
    for (int index = 0; index < places_count(); index++) {
        std::string map = places_map(index);
        if (compat_stricmp(map.substr(0, map.find('.')).c_str(), base.c_str()) == 0) {
            return places_name(index);
        }
    }
    return base;
}

static int npcs_count_carried(int pid)
{
    Object* item = inven_pid_is_carried_ptr(obj_dude, pid);
    return item != NULL ? item_count(obj_dude, item) : 0;
}

// One condition: "flag=1", "flag>=2", "flag!=0", "flag", "not flag", "has Stimpak x2", "caps>=100".
static bool npcs_test_one(const std::string& raw)
{
    std::string text = npcs_trim(raw);
    std::string lower = npcs_lower(text);
    if (lower.rfind("not ", 0) == 0) {
        return !npcs_test_one(text.substr(4));
    }
    if (lower.rfind("has ", 0) == 0) {
        int count;
        int pid = npcs_item(text.substr(4), &count);
        return pid != -1 && npcs_count_carried(pid) >= count;
    }
    static const char* const operators[] = { ">=", "<=", "!=", "=", ">", "<" };
    for (const char* op : operators) {
        size_t at = lower.find(op);
        if (at == std::string::npos) {
            continue;
        }
        std::string name = npcs_trim(lower.substr(0, at));
        int wanted = atoi(lower.c_str() + at + strlen(op));
        int value = name == "caps" ? item_caps_total(obj_dude) : npcs_flag_value(name);
        if (strcmp(op, ">=") == 0) return value >= wanted;
        if (strcmp(op, "<=") == 0) return value <= wanted;
        if (strcmp(op, "!=") == 0) return value != wanted;
        if (strcmp(op, "=") == 0) return value == wanted;
        if (strcmp(op, ">") == 0) return value > wanted;
        return value < wanted;
    }
    return npcs_flag_value(lower) != 0;
}

// Conditions joined with " and ".
static bool npcs_test(const std::string& condition)
{
    if (npcs_trim(condition).empty()) {
        return true;
    }
    std::string lower = npcs_lower(condition);
    size_t start = 0;
    while (true) {
        size_t at = lower.find(" and ", start);
        if (!npcs_test_one(condition.substr(start, at == std::string::npos ? std::string::npos : at - start))) {
            return false;
        }
        if (at == std::string::npos) {
            return true;
        }
        start = at + 5;
    }
}

int npcs_quest_place_count()
{
    std::vector<std::string> seen;
    for (const NpcQuest& quest : npcs_quests) {
        bool known = false;
        for (const std::string& place : seen) {
            known = known || place == quest.place;
        }
        if (!known) {
            seen.push_back(quest.place);
        }
    }
    return static_cast<int>(seen.size());
}

const char* npcs_quest_place(int index)
{
    std::vector<std::string> seen;
    for (const NpcQuest& quest : npcs_quests) {
        bool known = false;
        for (const std::string& place : seen) {
            known = known || place == quest.place;
        }
        if (!known) {
            if (static_cast<int>(seen.size()) == index) {
                return quest.place.c_str();
            }
            seen.push_back(quest.place);
        }
    }
    return "";
}

int npcs_quest_count(const char* place)
{
    int count = 0;
    for (const NpcQuest& quest : npcs_quests) {
        count += quest.place == place ? 1 : 0;
    }
    return count;
}

const char* npcs_quest_text(const char* place, int index, bool* done)
{
    for (const NpcQuest& quest : npcs_quests) {
        if (quest.place == place && index-- == 0) {
            *done = npcs_flag_value(quest.id) >= 2;
            return quest.text.c_str();
        }
    }
    *done = false;
    return "";
}

// ---- Talking ----

static NpcDef npcs_talk_def;
static Object* npcs_talk_target = NULL;
static int npcs_talk_section = -1;
// A game character's extra lines handed over to its own conversation ("-> game").
static bool npcs_talk_game = false;

static int npcs_find_section(const std::string& name)
{
    for (size_t index = 0; index < npcs_talk_def.sections.size(); index++) {
        if (npcs_talk_def.sections[index].name == name) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

// Puts section `index` up: the NPC's line and the numbered answers (proc = answer + 1).
static void npcs_show(int index)
{
    // A section's jumps ("if <condition> -> section") go first: that is how a character remembers.
    for (int hops = 0; hops < 10; hops++) {
        int next = -1;
        for (const NpcJump& jump : npcs_talk_def.sections[index].jumps) {
            if (npcs_test(jump.condition)) {
                if (jump.target == "game") {
                    // On to the game's own conversation: nothing put up, so this window closes.
                    npcs_talk_game = true;
                    npcs_talk_section = -1;
                    return;
                }
                next = npcs_find_section(jump.target);
                break;
            }
        }
        if (next == -1) {
            break;
        }
        index = next;
    }
    npcs_talk_section = index;
    const NpcSection& section = npcs_talk_def.sections[index];
    gDialogReplyStr(NULL, -4, section.say.empty() ? "..." : section.say.c_str());
    for (size_t answer = 0; answer < section.answers.size(); answer++) {
        if (npcs_test(section.answers[answer].condition)) {
            gDialogOptionProcStr(-4, section.answers[answer].text.c_str(), static_cast<int>(answer) + 1, 50);
        }
    }
}

static void npcs_action(const std::string& action, bool* hostile)
{
    std::string lower = npcs_lower(action);
    if (lower == "hostile") {
        *hostile = true;
    } else if (lower.rfind("set ", 0) == 0 || lower.rfind("add ", 0) == 0) {
        char name[64];
        int value = 0;
        if (sscanf(lower.c_str() + 4, "%63s %d", name, &value) >= 1) {
            int* flag = npcs_flag(name, true);
            *flag = lower[0] == 's' ? value : *flag + value;
        }
    } else if (lower.rfind("quest ", 0) == 0) {
        // quest <id> <text>: starts a quest (in the Pip-Boy, under this place); its flag <id> is 1 while it runs.
        std::string rest = npcs_trim(action.substr(6));
        size_t space = rest.find(' ');
        std::string id = npcs_lower(space == std::string::npos ? rest : rest.substr(0, space));
        bool known = false;
        for (const NpcQuest& quest : npcs_quests) {
            known = known || quest.id == id;
        }
        if (!known) {
            NpcQuest quest;
            quest.id = id;
            quest.place = npcs_here();
            quest.text = space == std::string::npos ? id : npcs_trim(rest.substr(space + 1));
            npcs_quests.push_back(quest);
            npcs_say("Quest added to your Pip-Boy.");
        }
        int* flag = npcs_flag(id, true);
        if (*flag < 1) {
            *flag = 1;
        }
    } else if (lower.rfind("clue ", 0) == 0) {
        // clue <topic>: <text> -- a note in the Pip-Boy's CLUES under that topic.
        std::string rest = npcs_trim(action.substr(5));
        size_t colon = rest.find(':');
        if (colon != std::string::npos) {
            clues_add(npcs_trim(rest.substr(0, colon)).c_str(), npcs_trim(rest.substr(colon + 1)).c_str());
            npcs_say("Clue added to your Pip-Boy.");
        }
    } else if (lower.rfind("done ", 0) == 0) {
        // done <id>: the quest is finished (crossed out in the Pip-Boy); its flag is 2.
        *npcs_flag(npcs_trim(lower.substr(5)), true) = 2;
        npcs_say("Quest completed.");
    } else if (lower.rfind("xp ", 0) == 0) {
        stat_pc_add_experience(atoi(lower.c_str() + 3));
    } else if (lower.rfind("caps ", 0) == 0) {
        int amount = atoi(lower.c_str() + 5);
        item_caps_adjust(obj_dude, amount);
        if (npcs_talk_target != NULL) {
            item_caps_adjust(npcs_talk_target, -amount);
        }
    } else if (lower.rfind("give ", 0) == 0 || lower.rfind("take ", 0) == 0) {
        bool give = lower[0] == 'g';
        int count;
        int pid = npcs_item(action.substr(5), &count);
        if (pid == -1) {
            return;
        }
        if (give) {
            npcs_give_new(obj_dude, pid, count);
        } else {
            Object* item = inven_pid_is_carried_ptr(obj_dude, pid);
            if (item != NULL) {
                int have = item_count(obj_dude, item);
                int amount = count < have ? count : have;
                if (item_remove_mult(obj_dude, item, amount) == 0 && npcs_talk_target != NULL) {
                    item_add_force(npcs_talk_target, item, amount);
                }
            }
        }
    }
}

static bool npcs_talk_hostile = false;

void npcs_answer(int proc)
{
    if (npcs_talk_section < 0 || proc < 1) {
        return;
    }
    const NpcSection& section = npcs_talk_def.sections[npcs_talk_section];
    if (proc > static_cast<int>(section.answers.size())) {
        return;
    }
    NpcAnswer answer = section.answers[proc - 1];
    debug_printf("\nNPC: answer %d in [%s] -> %s (%d action(s))\n", proc, section.name.c_str(), answer.target.c_str(), static_cast<int>(answer.actions.size()));
    for (const std::string& action : answer.actions) {
        npcs_action(action, &npcs_talk_hostile);
    }
    if (answer.target == "game") {
        npcs_talk_game = true;
    }
    int next = npcs_find_section(answer.target);
    if (next != -1 && !npcs_talk_hostile) {
        npcs_show(next);
    }
    // No section (end): no answers are put up, so the dialogue window closes.
}

static void npcs_run_talk(Object* critter, const char* file);

bool npcs_talk(Object* critter)
{
    const char* file = npcs_file_of(critter);
    npcs_talk_def = NpcDef();
    if (file == NULL || !npcs_read(file, &npcs_talk_def) || npcs_talk_def.sections.empty()) {
        return false;
    }
    npcs_run_talk(critter, file);
    return true;
}

// The file with extra lines for a character of the game: EDITOR\NPC\GAME\<its object number>.TXT.
static std::string npcs_game_file(Object* critter)
{
    char name[32];
    snprintf(name, sizeof(name), "GAME\\%d", critter->pid & 0xFFFFFF);
    return name;
}

int npcs_talk_extra(Object* critter)
{
    if (critter == NULL || FID_TYPE(critter->fid) != OBJ_TYPE_CRITTER || npcs_file_of(critter) != NULL) {
        return 0;
    }
    // Coop: lines you added to the game's characters only in a playthrough with MY MAPS on (or in the editor).
    if (!game_user_content()) {
        return 0;
    }
    std::string file = npcs_game_file(critter);
    npcs_talk_def = NpcDef();
    if (!npcs_read(file.c_str(), &npcs_talk_def) || npcs_talk_def.sections.empty()) {
        return 0;
    }
    // Where the start leads: its jumps may hand straight over to the game's conversation.
    int index = npcs_find_section("start");
    if (index == -1) {
        index = 0;
    }
    for (int hops = 0; hops < 10; hops++) {
        int next = -1;
        for (const NpcJump& jump : npcs_talk_def.sections[index].jumps) {
            if (npcs_test(jump.condition)) {
                if (jump.target == "game") {
                    return 2;
                }
                next = npcs_find_section(jump.target);
                break;
            }
        }
        if (next == -1) {
            break;
        }
        index = next;
    }
    npcs_talk_game = false;
    npcs_run_talk(critter, file.c_str());
    bool game = npcs_talk_game;
    npcs_talk_game = false;
    return game && !critter_is_dead(critter) && critter->data.critter.combat.team != NPCS_TEAM_HOSTILE ? 2 : 1;
}

static void npcs_run_talk(Object* critter, const char* file)
{
    int start = npcs_find_section("start");
    npcs_talk_target = critter;
    npcs_talk_hostile = false;

    debug_printf("\nNPC: %s talks (%d section(s))\n", file, static_cast<int>(npcs_talk_def.sections.size()));
    gdialog_set_background(-1);
    scr_dialogue_init(-1, 50);
    gDialogStart();
    npcs_show(start != -1 ? start : 0);
    gDialogGo();
    scr_dialogue_exit();
    npcs_talk_section = -1;

    if (npcs_talk_hostile) {
        critter->data.critter.combat.team = NPCS_TEAM_HOSTILE;
        STRUCT_664980 attack;
        memset(&attack, 0, sizeof(attack));
        attack.attacker = critter;
        attack.defender = obj_dude;
        scripts_request_combat(&attack);
    }
    npcs_talk_target = NULL;
}

// ---- Poses: "pose = lying" (alive, on the ground) and "pose = dead" (a body) ----

// The pose of each tied character on this map (file -> pose), read when the map is entered.
static std::map<std::string, std::string> npcs_poses;
// Their behaviour (notice, wander, patrol) by file, read with the poses.
static std::map<std::string, NpcDef> npcs_behaviour;

static void npcs_apply_pose(Object* critter, const std::string& pose)
{
    if (pose == "dead") {
        debug_printf("\nCoop-npc: pose dead for id %d (file %s, ties of map \"%s\")\n", critter->id,
            npcs_file_of(critter) != NULL ? npcs_file_of(critter) : "-", npcs_ties_map.c_str());
        if (!critter_is_dead(critter)) {
            critter_kill(critter, ANIM_FALL_BACK_BLOOD_SF, false);
        }
        return;
    }
    if (pose != "lying" || critter_is_dead(critter) || FID_ANIM_TYPE(critter->fid) == ANIM_FALL_BACK_SF) {
        return;
    }
    // Lying on its back, as after a knockdown -- and kept so (a fidget or a weapon change stands it up again).
    int fid = art_id(OBJ_TYPE_CRITTER, critter->fid & 0xFFF, ANIM_FALL_BACK_SF, (critter->fid & 0xF000) >> 12, critter->rotation + 1);
    if (!art_exists(fid)) {
        fid = art_id(OBJ_TYPE_CRITTER, critter->fid & 0xFFF, ANIM_FALL_BACK_SF, 0, critter->rotation + 1);
    }
    if (art_exists(fid)) {
        Rect rect;
        obj_change_fid(critter, fid, &rect);
        obj_set_frame(critter, 0, &rect);
        tile_refresh_rect(&rect, critter->elevation);
    }
}

static void npcs_apply_poses(bool readFiles)
{
    npcs_ties_load();
    if (readFiles) {
        npcs_poses.clear();
        npcs_behaviour.clear();
        for (const NpcTie& tie : npcs_ties) {
            if (npcs_poses.count(tie.file) == 0) {
                NpcDef def;
                npcs_poses[tie.file] = npcs_read(tie.file.c_str(), &def) ? def.pose : "";
                def.sections.clear();
                npcs_behaviour[tie.file] = def;
            }
        }
    }
    if (npcs_ties.empty()) {
        return;
    }
    // Found first, changed after: a kill changes the map's object lists under the search.
    std::vector<std::pair<Object*, std::string>> posed;
    for (int elevation = 0; elevation < ELEVATION_COUNT; elevation++) {
        for (Object* o = obj_find_first_at(elevation); o != NULL; o = obj_find_next_at()) {
            if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude) {
                continue;
            }
            const char* file = npcs_file_of(o);
            if (file == NULL) {
                continue;
            }
            std::string own;
            for (const NpcTie& tie : npcs_ties) {
                if (tie.id == o->id) {
                    own = tie.pose;
                }
            }
            if (!own.empty()) {
                posed.push_back(std::make_pair(o, own));
                continue;
            }
            auto pose = npcs_poses.find(file);
            if (pose != npcs_poses.end() && !pose->second.empty()) {
                posed.push_back(std::make_pair(o, pose->second));
            }
        }
    }
    for (const auto& entry : posed) {
        npcs_apply_pose(entry.first, entry.second);
    }
}

void npcs_map_entered()
{
    npcs_apply_poses(true);
}

// ---- Hostile ones attack on sight ----

// The map-building autotest places hostile characters without starting fights.
static bool npcs_paused = false;

void npcs_set_paused(bool paused)
{
    npcs_paused = paused;
}

// ---- Scouting and patrols: "wander = N", "patrol = <tile> <tile> ..." ----

typedef struct NpcWalker {
    int home = -1;         // where it stood when first seen on this map (wander's middle)
    int step = 0;          // the next patrol point
    unsigned int next = 0; // when to move again
    int tried = -1;        // the tile it was on when it last set off for the patrol point
    int stuck = 0;         // how many times in a row it got nowhere
} NpcWalker;

static std::map<int, NpcWalker> npcs_walkers; // by object id
static std::string npcs_walkers_map;

static void npcs_walk_to(Object* critter, int tile)
{
    debug_printf("\nCoop-npc: %s walks from %d to %d\n", npcs_file_of(critter), critter->tile, tile);
    register_begin(ANIMATION_REQUEST_RESERVED);
    register_object_move_to_tile(critter, tile, critter->elevation, -1, 0);
    register_end();
}

static void npcs_move(unsigned int now)
{
    if (npcs_walkers_map != npcs_ties_map) {
        npcs_walkers_map = npcs_ties_map;
        npcs_walkers.clear();
    }
    std::vector<std::pair<Object*, int>> walks;
    for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
        if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || critter_is_dead(o) || anim_busy(o)) {
            continue;
        }
        const char* file = npcs_file_of(o);
        if (file == NULL) {
            continue;
        }
        auto behaviour = npcs_behaviour.find(file);
        if (behaviour == npcs_behaviour.end() || (behaviour->second.wander <= 0 && behaviour->second.patrol.empty())
            || !behaviour->second.pose.empty()) {
            continue;
        }
        bool ownPose = false;
        for (const NpcTie& tie : npcs_ties) {
            if (tie.id == o->id && !tie.pose.empty()) {
                ownPose = true;
            }
        }
        if (ownPose) {
            continue;
        }
        NpcWalker& walker = npcs_walkers[o->id];
        if (walker.home == -1) {
            walker.home = o->tile;
        }
        if (now < walker.next) {
            continue;
        }
        const std::vector<int>& patrol = behaviour->second.patrol;
        if (!patrol.empty()) {
            // On to the next point once this one is reached (or nearly: someone may stand on it), with a look
            // around at each.
            int target = patrol[walker.step % patrol.size()];
            // A point it cannot reach (a wall, someone in the way, off the floor) is skipped after three tries.
            if (walker.tried == o->tile) {
                walker.stuck++;
            } else {
                walker.stuck = 0;
            }
            if (tile_dist(o->tile, target) <= 1 || walker.stuck >= 3) {
                walker.step = (walker.step + 1) % static_cast<int>(patrol.size());
                walker.next = now + 1500 + roll_random(0, 2500);
                walker.tried = -1;
                walker.stuck = 0;
            } else {
                walker.tried = o->tile;
                walks.push_back(std::make_pair(o, target));
                walker.next = now + 2000;
            }
            continue;
        }
        walker.next = now + 3000 + roll_random(0, 6000);
        int radius = behaviour->second.wander;
        for (int attempt = 0; attempt < 8; attempt++) {
            int tile = tile_num_in_direction(walker.home, roll_random(0, 5), roll_random(1, radius));
            if (tile != -1 && obj_blocking_at(o, tile, o->elevation) == NULL) {
                walks.push_back(std::make_pair(o, tile));
                break;
            }
        }
    }
    // Started after the search: an animation may change the object lists under it.
    for (const auto& walk : walks) {
        npcs_walk_to(walk.first, walk.second);
    }
}

void npcs_tick()
{
    static unsigned int last = 0;
    unsigned int now = get_time();
    if (now - last < 600 || npcs_paused || mapedit_is_on() || isInCombat() || obj_dude == NULL || critter_is_dead(obj_dude) || dialog_active()) {
        return;
    }
    last = now;
    // Finds on maps of your own (mapcfg.h): experience once the player is near.
    mapcfg_tick();
    // Lying ones stay down (a fidget stands a critter up again).
    npcs_apply_poses(false);
    if (npcs_ties.empty()) {
        return;
    }
    npcs_move(now);
    for (Object* o = obj_find_first_at(obj_dude->elevation); o != NULL; o = obj_find_next_at()) {
        if (FID_TYPE(o->fid) != OBJ_TYPE_CRITTER || o == obj_dude || critter_is_dead(o)
            || o->data.critter.combat.team != NPCS_TEAM_HOSTILE) {
            continue;
        }
        const char* file = npcs_file_of(o);
        if (file == NULL) {
            continue;
        }
        // "notice = N": within N hexes, seen or not. Otherwise what it sees within 12 -- and close by (6) even
        // in the dark (creatures of a dark cave see in it).
        auto behaviour = npcs_behaviour.find(file);
        int notice = behaviour != npcs_behaviour.end() ? behaviour->second.notice : 0;
        int distance = obj_dist(o, obj_dude);
        bool noticed = notice > 0 ? distance <= notice
                                  : distance <= 12 && (is_within_perception(o, obj_dude) || distance <= 6);
        if (!noticed) {
            continue;
        }
        STRUCT_664980 attack;
        memset(&attack, 0, sizeof(attack));
        attack.attacker = o;
        attack.defender = obj_dude;
        scripts_request_combat(&attack);
        return;
    }
}

// =====================================================================================================
// The map editor's CHARACTER and DIALOGUE windows: an NPC file made and changed with the mouse (or the
// keys in brackets) instead of in Notepad. They read and write the same TXT files (npcs_read above).
// =====================================================================================================

namespace {
struct NpcHot {
    int x;
    int y;
    int w;
    int h;
    int id;
};
} // namespace

#define NPCS_UI_HOT 0x40000 // + a hot spot's id: a left click on it (npcs_ui_input)

static std::vector<NpcHot> npcs_hots;
static int npcs_win_x = 0;
static int npcs_win_y = 0;

static int npcs_green() { return colorTable[992]; }
static int npcs_yellow() { return colorTable[32747]; }
static int npcs_grey() { return colorTable[10570]; }
static int npcs_white() { return colorTable[32767]; }

static void npcs_hot(int x, int y, int w, int h, int id)
{
    npcs_hots.push_back({ x, y, w, h, id });
}

// The next thing that happened: NPCS_UI_HOT + id for a left click on a hot spot, a key code, or -1.
static int npcs_ui_input()
{
    renderPresent(); // (the screen shows these windows only when presented)
    int key = get_input();
    if (key == -2) {
        if ((mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_UP) == 0) {
            return -1;
        }
        int mx;
        int my;
        mouse_get_position(&mx, &my);
        mx -= npcs_win_x;
        my -= npcs_win_y;
        for (auto it = npcs_hots.rbegin(); it != npcs_hots.rend(); ++it) {
            if (mx >= it->x && mx < it->x + it->w && my >= it->y && my < it->y + it->h) {
                return NPCS_UI_HOT + it->id;
            }
        }
        return -1;
    }
    return key;
}

// A modal window in the middle of the screen; its origin is kept for the hot spots.
static int npcs_ui_window(int width, int height)
{
    npcs_win_x = (screenGetWidth() - width) / 2;
    npcs_win_y = std::max(10, (screenGetHeight() - height) / 2 - 20);
    return win_add(npcs_win_x, npcs_win_y, width, height, colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
}

// Text cut into lines no wider than `width` pixels (at word ends where it can).
static std::vector<std::string> npcs_wrap(const std::string& text, int width)
{
    std::vector<std::string> lines;
    std::string line;
    std::string word;
    auto flushWord = [&]() {
        std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && text_width(candidate.c_str()) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = candidate;
        }
        // A single word wider than the line: cut it.
        while (text_width(line.c_str()) > width && line.size() > 1) {
            size_t cut = line.size() - 1;
            while (cut > 1 && text_width(line.substr(0, cut).c_str()) > width) {
                cut--;
            }
            lines.push_back(line.substr(0, cut));
            line = line.substr(cut);
        }
        word.clear();
    };
    for (char c : text) {
        if (c == ' ') {
            flushWord();
        } else {
            word += c;
        }
    }
    flushWord();
    if (!line.empty() || lines.empty()) {
        lines.push_back(line);
    }
    return lines;
}

static void npcs_text(unsigned char* buf, int pitch, int x, int y, const std::string& text, int width, int color)
{
    std::string shown = mod_text(text.c_str());
    while (!shown.empty() && text_width(shown.c_str()) > width) {
        shown.pop_back();
    }
    text_to_buf(buf + pitch * y + x, shown.c_str(), width, pitch, color);
}

// A button: its label in a box, and a hot spot. Returns where the next button in the row can start.
static int npcs_button(unsigned char* buf, int pitch, int x, int y, const char* label, int id)
{
    label = mod_text(label);
    int w = text_width(label) + 12;
    draw_box(buf, pitch, x, y, x + w - 1, y + 15, npcs_green());
    text_to_buf(buf + pitch * (y + 4) + x + 6, label, w, pitch, npcs_green());
    npcs_hot(x, y, w, 16, id);
    return x + w + 6;
}

// Windows clipboard text (UTF-8) in the game's letters (Russian ones as in the game's Russian fonts).
static std::string npcs_from_utf8(const char* text)
{
    std::string out;
    const unsigned char* s = reinterpret_cast<const unsigned char*>(text);
    while (*s != 0) {
        unsigned int code = *s;
        int extra = 0;
        if (code >= 0xF0) {
            code &= 0x07;
            extra = 3;
        } else if (code >= 0xE0) {
            code &= 0x0F;
            extra = 2;
        } else if (code >= 0xC0) {
            code &= 0x1F;
            extra = 1;
        }
        s++;
        for (int i = 0; i < extra && (*s & 0xC0) == 0x80; i++, s++) {
            code = (code << 6) | (*s & 0x3F);
        }
        if (code == '\r') {
            continue;
        }
        if (code == '\n' || code == '\t') {
            code = ' ';
        }
        if (code >= 32 && code < 127) {
            out += static_cast<char>(code);
        } else if (code >= 0x410 && code <= 0x44F) {
            out += static_cast<char>(0xC0 + (code - 0x410));
        } else if (code == 0x401) {
            out += static_cast<char>(0xA8);
        } else if (code == 0x451) {
            out += static_cast<char>(0xB8);
        } else if (code == 0x2014 || code == 0x2013) {
            out += '-';
        } else if (code == 0x2018 || code == 0x2019) {
            out += '\'';
        } else if (code == 0x201C || code == 0x201D || code == 0xAB || code == 0xBB) {
            out += '"';
        } else if (code == 0x2026) {
            out += "...";
        }
    }
    return out;
}

// A box to type in: Enter keeps the text, Escape leaves it as it was; Ctrl+V pastes the Windows clipboard.
static bool npcs_input(const char* prompt, std::string* text, bool tall = false)
{
    const int width = 560;
    const int height = tall ? 230 : 120;
    std::vector<NpcHot> savedHots = npcs_hots;
    int savedX = npcs_win_x;
    int savedY = npcs_win_y;
    int win = npcs_ui_window(width, height);
    if (win == -1) {
        return false;
    }
    std::string value = *text;
    // The Enter that closed the window before (still held, or repeated) must not close this one at once.
    unsigned int openedAt = get_time();
    bool done = false;
    bool keep = false;
    while (!done) {
        npcs_hots.clear();
        unsigned char* buf = win_get_buf(win);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, npcs_yellow());
        npcs_text(buf, width, 10, 8, prompt, width - 20, npcs_yellow());
        std::vector<std::string> lines = npcs_wrap(value + "_", width - 24);
        int maxLines = (height - 70) / 12;
        int first = std::max(0, (int)lines.size() - maxLines);
        for (int i = first; i < (int)lines.size(); i++) {
            npcs_text(buf, width, 12, 28 + (i - first) * 12, lines[i], width - 24, npcs_white());
        }
        npcs_text(buf, width, 10, height - 36, "Type.  Enter: OK.  Esc: cancel.  Ctrl+V: paste (write long lines in Notepad).  Ctrl+X: clear.",
            width - 20, npcs_grey());
        int bx = npcs_button(buf, width, 10, height - 22, "OK", 1);
        npcs_button(buf, width, bx, height - 22, "CANCEL", 2);
        win_draw(win);
        for (;;) {
            int key = npcs_ui_input();
            if (key == -1) {
                continue;
            }
            if (key == KEY_RETURN && elapsed_time(openedAt) < 250) {
                continue;
            }
            if (key == KEY_RETURN || key == NPCS_UI_HOT + 1) {
                keep = true;
                done = true;
            } else if (key == KEY_ESCAPE || key == NPCS_UI_HOT + 2) {
                done = true;
            } else if (key == KEY_BACKSPACE) {
                if (!value.empty()) {
                    value.pop_back();
                }
            } else if (key == KEY_CTRL_X) {
                value.clear();
            } else if (key == KEY_CTRL_V) {
                char* clip = SDL_GetClipboardText();
                if (clip != NULL) {
                    value += npcs_from_utf8(clip);
                    SDL_free(clip);
                }
            } else if ((key >= 32 && key < 127) || (key >= 0xA8 && key <= 0xFF)) {
                if (value.size() < 1000) {
                    value += static_cast<char>(key);
                }
            } else {
                continue;
            }
            break;
        }
    }
    win_delete(win);
    npcs_hots = savedHots;
    npcs_win_x = savedX;
    npcs_win_y = savedY;
    if (keep) {
        *text = npcs_trim(value);
    }
    return keep;
}

static bool npcs_input_number(const char* prompt, int* number)
{
    std::string text = std::to_string(*number);
    if (!npcs_input(prompt, &text)) {
        return false;
    }
    *number = atoi(text.c_str());
    return true;
}

// A list to pick from; typing narrows it. Returns an index into `names`, or -1 (cancelled).
static int npcs_pick(const char* title, const std::vector<std::string>& names)
{
    const int width = 380;
    const int rows = 22;
    const int height = 50 + rows * 13 + 30;
    std::vector<NpcHot> savedHots = npcs_hots;
    int savedX = npcs_win_x;
    int savedY = npcs_win_y;
    int win = npcs_ui_window(width, height);
    if (win == -1) {
        return -1;
    }
    std::string search;
    unsigned int openedAt = get_time(); // (see npcs_input)
    int first = 0;
    int result = -1;
    bool done = false;
    while (!done) {
        std::vector<std::string> words;
        {
            std::string word;
            for (char c : npcs_lower(search) + " ") {
                if (c == ' ') {
                    if (!word.empty()) {
                        words.push_back(word);
                    }
                    word.clear();
                } else {
                    word += c;
                }
            }
        }
        std::vector<int> shown;
        for (int i = 0; i < (int)names.size(); i++) {
            std::string lower = npcs_lower(names[i]);
            bool all = true;
            for (const std::string& word : words) {
                all = all && lower.find(word) != std::string::npos;
            }
            if (all) {
                shown.push_back(i);
            }
        }
        first = std::max(0, std::min(first, (int)shown.size() - 1));
        npcs_hots.clear();
        unsigned char* buf = win_get_buf(win);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, npcs_yellow());
        npcs_text(buf, width, 10, 8, title, width - 20, npcs_yellow());
        npcs_text(buf, width, 10, 24, search.empty() ? "Type to narrow the list.  Click one.  Esc: cancel." : ("FIND: " + search + "_"),
            width - 20, search.empty() ? npcs_grey() : npcs_yellow());
        for (int row = 0; row < rows && first + row < (int)shown.size(); row++) {
            int y = 42 + row * 13;
            npcs_text(buf, width, 14, y, names[shown[first + row]], width - 28, npcs_green());
            npcs_hot(8, y - 1, width - 16, 13, 100 + row);
        }
        char counter[48];
        snprintf(counter, sizeof(counter), "%d-%d of %d", shown.empty() ? 0 : first + 1,
            std::min(first + rows, (int)shown.size()), (int)shown.size());
        npcs_text(buf, width, (width - text_width(counter)) / 2, height - 18, counter, 120, npcs_grey());
        npcs_button(buf, width, 10, height - 22, "PREV", 1);
        npcs_button(buf, width, width - 60, height - 22, "NEXT", 2);
        win_draw(win);
        for (;;) {
            int key = npcs_ui_input();
            if (key == -1) {
                continue;
            }
            if (key == KEY_ESCAPE) {
                if (!search.empty()) {
                    search.clear();
                } else {
                    done = true;
                }
            } else if (key == NPCS_UI_HOT + 1 || key == KEY_PAGE_UP) {
                first = std::max(0, first - rows);
            } else if (key == NPCS_UI_HOT + 2 || key == KEY_PAGE_DOWN) {
                if (first + rows < (int)shown.size()) {
                    first += rows;
                }
            } else if (key >= NPCS_UI_HOT + 100 && key < NPCS_UI_HOT + 100 + rows) {
                int index = first + key - NPCS_UI_HOT - 100;
                if (index < (int)shown.size()) {
                    result = shown[index];
                    done = true;
                }
            } else if (key == KEY_RETURN && elapsed_time(openedAt) < 250) {
                continue;
            } else if (key == KEY_RETURN && !shown.empty()) {
                // The exact name typed, when there is one ("rock" -> Rock, not Explosive Rocket); else the first.
                result = shown[first];
                for (int index : shown) {
                    if (npcs_lower(names[index]) == npcs_lower(npcs_trim(search))) {
                        result = index;
                    }
                }
                done = true;
            } else if (key == KEY_BACKSPACE) {
                if (!search.empty()) {
                    search.pop_back();
                }
                first = 0;
            } else if ((key >= 32 && key < 127) || (key >= 0xA8 && key <= 0xFF)) {
                search += static_cast<char>(key);
                first = 0;
            } else {
                continue;
            }
            break;
        }
    }
    win_delete(win);
    npcs_hots = savedHots;
    npcs_win_x = savedX;
    npcs_win_y = savedY;
    return result;
}

// The names of one kind of object (items, critters), each once, A-Z.
static std::vector<std::string> npcs_kind_names(int type)
{
    std::vector<std::string> names;
    int count = proto_max_id(type);
    for (int index = 1; index <= count; index++) {
        char* name = proto_name((type << 24) | index);
        if (name != NULL && name[0] != '\0' && strcmp(name, "Error") != 0) {
            names.push_back(name);
        }
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

// Picks one name of a kind; "" for "(none)". False when cancelled.
static bool npcs_pick_name(const char* title, int type, std::string* value, bool allowNone = true)
{
    std::vector<std::string> names = npcs_kind_names(type);
    if (allowNone) {
        names.insert(names.begin(), "(none)");
    }
    int picked = npcs_pick(title, names);
    if (picked < 0) {
        return false;
    }
    *value = allowNone && picked == 0 ? "" : names[picked];
    return true;
}

static std::vector<std::string> npcs_file_names()
{
    std::vector<std::string> names;
    char** files;
    int count = db_get_file_list("EDITOR\\NPC\\*.TXT", &files, NULL, 0);
    for (int index = 0; index < count; index++) {
        std::string name = files[index];
        size_t dot = name.find('.');
        names.push_back(dot == std::string::npos ? name : name.substr(0, dot));
    }
    if (count > 0) {
        db_free_file_list(&files, NULL);
    }
    std::sort(names.begin(), names.end());
    return names;
}

// Writes an NPC file the way npcs_read reads it; the notes (# lines) at the top of the old file stay.
static bool npcs_write(const std::string& file, const NpcDef& def)
{
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "EDITOR\\NPC\\%s.TXT", file.c_str());
    std::vector<std::string> notes;
    DB_FILE* old = db_fopen(path, "rt");
    if (old != NULL) {
        char line[512];
        while (db_fgets(line, sizeof(line), old) != NULL) {
            std::string text = npcs_trim(line);
            if (text.empty() || text[0] != '#') {
                break;
            }
            notes.push_back(text);
        }
        db_fclose(old);
    }
    if (notes.empty()) {
        notes.push_back("# A character of your own, made in the map editor (NPC tool). Lines starting with # are notes.");
    }
    char* patches;
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patches)) {
        char dir[COMPAT_MAX_PATH];
        snprintf(dir, sizeof(dir), "%s\\EDITOR", patches);
        compat_mkdir(dir);
        snprintf(dir, sizeof(dir), "%s\\EDITOR\\NPC", patches);
        compat_mkdir(dir);
    }
    DB_FILE* stream = db_fopen(path, "wt");
    if (stream == NULL) {
        return false;
    }
    std::string out;
    for (const std::string& note : notes) {
        out += note + "\n";
    }
    auto setting = [&](const char* key, const std::string& value) {
        if (!value.empty()) {
            out += std::string(key) + " = " + value + "\n";
        }
    };
    setting("name", def.name);
    setting("look", def.look);
    setting("hp", def.hp > 0 ? std::to_string(def.hp) : "");
    setting("team", def.team);
    setting("weapon", def.weapon);
    setting("armor", def.armor);
    setting("items", def.items);
    setting("caps", def.caps > 0 ? std::to_string(def.caps) : "");
    setting("pose", def.pose);
    setting("notice", def.notice > 0 ? std::to_string(def.notice) : "");
    setting("wander", def.wander > 0 ? std::to_string(def.wander) : "");
    std::string patrol;
    for (int tile : def.patrol) {
        patrol += (patrol.empty() ? "" : " ") + std::to_string(tile);
    }
    setting("patrol", patrol);
    for (const NpcSection& section : def.sections) {
        out += "\n[" + section.name + "]\n";
        for (const NpcJump& jump : section.jumps) {
            out += "if " + jump.condition + " -> " + jump.target + "\n";
        }
        // Long lines in pieces (the reader joins them; it reads at most 511 characters a line).
        std::string say = section.say;
        while (say.size() > 300) {
            size_t cut = say.rfind(' ', 300);
            if (cut == std::string::npos || cut == 0) {
                cut = 300;
            }
            out += say.substr(0, cut) + "\n";
            say = npcs_trim(say.substr(cut));
        }
        if (!say.empty()) {
            out += say + "\n";
        }
        for (size_t index = 0; index < section.answers.size(); index++) {
            const NpcAnswer& answer = section.answers[index];
            out += std::to_string(index + 1);
            if (!answer.condition.empty()) {
                out += " if " + answer.condition;
            }
            out += ": " + answer.text + " -> " + (answer.target.empty() ? std::string("end") : answer.target);
            for (const std::string& action : answer.actions) {
                out += " | " + action;
            }
            out += "\n";
        }
    }
    db_fputs(out.c_str(), stream);
    db_fclose(stream);
    return true;
}

// A section name as files use it: small letters, digits and _ only.
static std::string npcs_section_name(const std::string& text)
{
    std::string name;
    for (char c : npcs_lower(text)) {
        if (isalnum(static_cast<unsigned char>(c)) || c == '_') {
            name += c;
        } else if (c == ' ' && !name.empty() && name.back() != '_') {
            name += '_';
        }
    }
    return name.substr(0, 24);
}

// The sections an answer or jump can lead to: the file's sections, then "end".
static std::string npcs_pick_target(NpcDef* def, const std::string& current)
{
    std::vector<std::string> names;
    for (const NpcSection& section : def->sections) {
        names.push_back(section.name);
    }
    names.push_back("end  (the talk is over)");
    names.push_back("(a new section...)");
    int picked = npcs_pick("WHERE DOES IT LEAD?", names);
    if (picked < 0) {
        return current;
    }
    if (picked == (int)def->sections.size()) {
        return "end";
    }
    if (picked == (int)def->sections.size() + 1) {
        std::string name;
        if (!npcs_input("Name of the new section (a word, e.g. job, thanks, about_water):", &name)) {
            return current;
        }
        name = npcs_section_name(name);
        if (name.empty() || name == "end") {
            return current;
        }
        bool exists = false;
        for (const NpcSection& section : def->sections) {
            exists = exists || section.name == name;
        }
        if (!exists) {
            NpcSection fresh;
            fresh.name = name;
            fresh.say = "...";
            NpcAnswer back;
            back.text = "Goodbye.";
            back.target = "end";
            fresh.answers.push_back(back);
            def->sections.push_back(fresh);
        }
        return name;
    }
    return names[picked];
}

// What an answer does, as a short line ("give Stimpak, xp 25").
static std::string npcs_join(const std::vector<std::string>& parts, const char* separator)
{
    std::string text;
    for (const std::string& part : parts) {
        text += (text.empty() ? "" : separator) + part;
    }
    return text;
}

// One answer: its text, where it leads, when it shows, what it does.
static bool npcs_answer_window(NpcDef* def, int sectionIndex, int answerIndex)
{
    const int width = 600;
    const int height = 300;
    int win = npcs_ui_window(width, height);
    if (win == -1) {
        return false;
    }
    bool changed = false;
    bool done = false;
    while (!done) {
        // (by number: adding a section may move the sections in memory)
        NpcSection* section = &(def->sections[sectionIndex]);
        if (answerIndex >= (int)section->answers.size()) {
            break;
        }
        NpcAnswer& answer = section->answers[answerIndex];
        npcs_hots.clear();
        unsigned char* buf = win_get_buf(win);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, npcs_green());
        char title[96];
        snprintf(title, sizeof(title), "ANSWER %d  in section [%s]", answerIndex + 1, section->name.c_str());
        npcs_text(buf, width, 10, 8, title, width - 20, npcs_yellow());

        int y = 30;
        npcs_text(buf, width, 10, y, "[T] TEXT:", 90, npcs_yellow());
        std::vector<std::string> lines = npcs_wrap(answer.text, width - 120);
        for (size_t i = 0; i < lines.size() && i < 3; i++) {
            npcs_text(buf, width, 104, y + (int)i * 12, lines[i], width - 120, npcs_white());
        }
        npcs_hot(6, y - 2, width - 12, 36, 10);
        y += 42;
        npcs_text(buf, width, 10, y, "[G] GOES TO:", 90, npcs_yellow());
        npcs_text(buf, width, 104, y, answer.target.empty() ? "end" : answer.target, width - 120, npcs_white());
        npcs_hot(6, y - 2, width - 12, 14, 11);
        y += 22;
        npcs_text(buf, width, 10, y, "[I] ONLY IF:", 90, npcs_yellow());
        npcs_text(buf, width, 104, y, answer.condition.empty() ? "(always shown)" : answer.condition, width - 120,
            answer.condition.empty() ? npcs_grey() : npcs_white());
        npcs_hot(6, y - 2, width - 12, 14, 12);
        y += 18;
        int bx = npcs_button(buf, width, 104, y, "[C] +CONDITION...", 50);
        npcs_button(buf, width, bx, y, "CLEAR", 24);
        y += 28;
        npcs_text(buf, width, 10, y, "[D] DOES:", 90, npcs_yellow());
        std::string does = npcs_join(answer.actions, " | ");
        npcs_text(buf, width, 104, y, does.empty() ? "(nothing)" : does, width - 120, does.empty() ? npcs_grey() : npcs_white());
        npcs_hot(6, y - 2, width - 12, 14, 13);
        y += 18;
        bx = npcs_button(buf, width, 104, y, "[A] +ADD...", 51);
        bx = npcs_button(buf, width, bx, y, "REMOVE LAST", 38);
        npcs_button(buf, width, bx, y, "CLEAR", 39);

        npcs_text(buf, width, 10, height - 58, "+CONDITION: when the answer shows (has an item, a quest's state).", width - 20, npcs_grey());
        npcs_text(buf, width, 10, height - 46, "+ADD: what choosing it does (items, caps, XP, quests, a note, a fight).", width - 20, npcs_grey());
        bx = npcs_button(buf, width, 10, height - 24, "BACK", 1);
        bx = npcs_button(buf, width, bx, height - 24, "MOVE UP", 2);
        npcs_button(buf, width, bx, height - 24, "DELETE ANSWER", 3);
        win_draw(win);

        int key;
        do {
            key = npcs_ui_input();
        } while (key == -1);
        // The two list buttons: the choice becomes what its own button used to be.
        if (key == NPCS_UI_HOT + 50 || key == 'c' || key == 'C') {
            std::vector<std::string> kinds = { "the player has an item", "a quest is running", "a quest is done",
                "a quest has not started yet" };
            int picked = npcs_pick("SHOW THIS ANSWER ONLY IF...", kinds);
            key = picked >= 0 ? NPCS_UI_HOT + 20 + picked : -1;
        } else if (key == NPCS_UI_HOT + 51 || key == '+' || key == 'a' || key == 'A') {
            std::vector<std::string> kinds = { "give the player an item", "take an item from the player", "caps (give, or take with a minus)",
                "experience points", "start a quest (in the Pip-Boy)", "finish a quest", "a note in the Pip-Boy",
                "the character attacks (hostile)" };
            int picked = npcs_pick("CHOOSING THIS ANSWER...", kinds);
            key = picked >= 0 ? NPCS_UI_HOT + 30 + picked : -1;
        }
        auto addCondition = [&](const std::string& part) {
            answer.condition = answer.condition.empty() ? part : answer.condition + " and " + part;
            changed = true;
        };
        std::string text;
        int number = 0;
        if (key == KEY_ESCAPE || key == NPCS_UI_HOT + 1) {
            done = true;
        } else if (key == NPCS_UI_HOT + 10 || key == 't' || key == 'T') {
            text = answer.text;
            if (npcs_input("What the player says:", &text, true)) {
                answer.text = text;
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 11 || key == 'g' || key == 'G') {
            std::string target = npcs_pick_target(def, answer.target);
            def->sections[sectionIndex].answers[answerIndex].target = target;
            changed = true;
        } else if (key == NPCS_UI_HOT + 12 || key == 'i' || key == 'I') {
            text = answer.condition;
            if (npcs_input("Shown only if (e.g. has Rock, caps>=100, rock=1, not rock; join with 'and'; empty = always):", &text)) {
                answer.condition = text;
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 20) {
            if (npcs_pick_name("SHOWN ONLY IF THE PLAYER HAS...", OBJ_TYPE_ITEM, &text, false)) {
                addCondition("has " + text);
            }
        } else if (key == NPCS_UI_HOT + 21 || key == NPCS_UI_HOT + 22 || key == NPCS_UI_HOT + 23) {
            if (npcs_input("The quest's short name (one word, as in +QUEST, e.g. rock):", &text) && !text.empty()) {
                text = npcs_section_name(text);
                addCondition(key == NPCS_UI_HOT + 21 ? text + "=1" : (key == NPCS_UI_HOT + 22 ? text + "=2" : "not " + text));
            }
        } else if (key == NPCS_UI_HOT + 24) {
            answer.condition.clear();
            changed = true;
        } else if (key == NPCS_UI_HOT + 13 || key == 'd' || key == 'D') {
            text = npcs_join(answer.actions, " | ");
            if (npcs_input("What happens (separate with |): give X, take X, caps N, xp N, quest id text, done id, clue text, hostile", &text)) {
                answer.actions.clear();
                for (const std::string& part : npcs_split(text, '|')) {
                    if (!part.empty()) {
                        answer.actions.push_back(part);
                    }
                }
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 30 || key == NPCS_UI_HOT + 31) {
            if (npcs_pick_name(key == NPCS_UI_HOT + 30 ? "GIVE THE PLAYER..." : "TAKE FROM THE PLAYER...", OBJ_TYPE_ITEM, &text, false)) {
                std::string count = "1";
                npcs_input("How many?", &count);
                int n = std::max(1, atoi(count.c_str()));
                answer.actions.push_back(std::string(key == NPCS_UI_HOT + 30 ? "give " : "take ") + text + (n > 1 ? " x" + std::to_string(n) : ""));
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 32) {
            if (npcs_input_number("Caps for the player (a minus takes caps, e.g. -50):", &number) && number != 0) {
                answer.actions.push_back("caps " + std::to_string(number));
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 33) {
            number = 50;
            if (npcs_input_number("Experience points for the player:", &number) && number > 0) {
                answer.actions.push_back("xp " + std::to_string(number));
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 34) {
            std::string id;
            if (npcs_input("The quest's short name (one word, e.g. rock):", &id) && !npcs_section_name(id).empty()) {
                id = npcs_section_name(id);
                if (npcs_input("What the Pip-Boy says about it (e.g. Bring the hermit a rock):", &text)) {
                    answer.actions.push_back("quest " + id + " " + text);
                    changed = true;
                }
            }
        } else if (key == NPCS_UI_HOT + 35) {
            if (npcs_input("Which quest is done now (its short name):", &text) && !npcs_section_name(text).empty()) {
                answer.actions.push_back("done " + npcs_section_name(text));
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 36) {
            if (npcs_input("The note for the Pip-Boy (e.g. Hermit: He lives alone out here.):", &text) && !text.empty()) {
                answer.actions.push_back("clue " + text);
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 37) {
            answer.actions.push_back("hostile");
            changed = true;
        } else if (key == NPCS_UI_HOT + 38) {
            if (!answer.actions.empty()) {
                answer.actions.pop_back();
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 39) {
            answer.actions.clear();
            changed = true;
        } else if (key == NPCS_UI_HOT + 2) {
            if (answerIndex > 0) {
                std::swap(section->answers[answerIndex], section->answers[answerIndex - 1]);
                answerIndex--;
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 3) {
            section->answers.erase(section->answers.begin() + answerIndex);
            changed = true;
            done = true;
        }
    }
    win_delete(win);
    return changed;
}

// The conversation: its sections on the left, the chosen one's line, jumps and answers on the right.
static bool npcs_dialogue_window(NpcDef* def)
{
    const int width = 640;
    const int height = 440;
    const int listWidth = 150;
    if (def->sections.empty()) {
        NpcSection start;
        start.name = "start";
        start.say = "Hello.";
        NpcAnswer bye;
        bye.text = "Goodbye.";
        bye.target = "end";
        start.answers.push_back(bye);
        def->sections.push_back(start);
    }
    int win = npcs_ui_window(width, height);
    if (win == -1) {
        return false;
    }
    int selected = 0;
    bool changed = false;
    bool done = false;
    while (!done) {
        selected = std::max(0, std::min(selected, (int)def->sections.size() - 1));
        NpcSection& section = def->sections[selected];
        npcs_hots.clear();
        unsigned char* buf = win_get_buf(win);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, npcs_green());
        npcs_text(buf, width, 10, 8, "DIALOGUE  -  it starts at [start]; each answer leads to a section, or ends the talk.", width - 20,
            npcs_yellow());

        // Sections.
        npcs_text(buf, width, 10, 28, "SECTIONS (Up/Down):", listWidth, npcs_yellow());
        int rows = 22;
        int first = std::max(0, selected - rows + 1);
        for (int row = 0; row < rows && first + row < (int)def->sections.size(); row++) {
            int index = first + row;
            int y = 44 + row * 13;
            npcs_text(buf, width, 14, y, (index == selected ? "> " : "  ") + def->sections[index].name, listWidth - 10,
                index == selected ? npcs_white() : npcs_green());
            npcs_hot(8, y - 1, listWidth - 6, 13, 200 + index);
        }
        int by = 44 + rows * 13 + 6;
        int bx = npcs_button(buf, width, 10, by, "NEW", 2);
        bx = npcs_button(buf, width, bx, by, "RENAME", 3);
        npcs_button(buf, width, bx, by, "DELETE", 4);

        // The chosen section.
        int x = listWidth + 14;
        int textWidth = width - x - 12;
        int y = 28;
        npcs_text(buf, width, x, y, "[" + section.name + "]", textWidth, npcs_white());
        y += 18;
        npcs_text(buf, width, x, y, "[S] THE CHARACTER SAYS:", textWidth, npcs_yellow());
        y += 13;
        std::vector<std::string> lines = npcs_wrap(section.say.empty() ? "(nothing: click to write it)" : section.say, textWidth - 8);
        int sayTop = y;
        for (size_t i = 0; i < lines.size() && i < 7; i++) {
            npcs_text(buf, width, x + 6, y, lines[i], textWidth - 8, section.say.empty() ? npcs_grey() : npcs_white());
            y += 12;
        }
        npcs_hot(x, sayTop - 14, textWidth, y - sayTop + 14, 10);
        y += 8;
        if (!section.jumps.empty()) {
            npcs_text(buf, width, x, y, "FIRST (when it comes up):", textWidth, npcs_yellow());
            y += 13;
            for (size_t i = 0; i < section.jumps.size() && i < 4; i++) {
                npcs_text(buf, width, x + 6, y, "if " + section.jumps[i].condition + "  ->  go to [" + section.jumps[i].target + "]",
                    textWidth - 8, npcs_white());
                npcs_hot(x, y - 1, textWidth, 13, 300 + (int)i);
                y += 13;
            }
            y += 4;
        }
        npcs_text(buf, width, x, y, "ANSWERS (click one, or its number):", textWidth, npcs_yellow());
        y += 14;
        for (size_t i = 0; i < section.answers.size() && i < 9; i++) {
            const NpcAnswer& answer = section.answers[i];
            char head[16];
            snprintf(head, sizeof(head), "%d. ", (int)i + 1);
            npcs_text(buf, width, x + 6, y, head + answer.text, textWidth - 8, npcs_green());
            std::string more = "-> " + (answer.target.empty() ? std::string("end") : answer.target);
            if (!answer.condition.empty()) {
                more += "    only if: " + answer.condition;
            }
            if (!answer.actions.empty()) {
                more += "    does: " + npcs_join(answer.actions, ", ");
            }
            npcs_text(buf, width, x + 22, y + 12, more, textWidth - 24, npcs_grey());
            npcs_hot(x, y - 1, textWidth, 26, 100 + (int)i);
            y += 28;
        }
        bx = npcs_button(buf, width, x, std::min(y + 2, height - 64), "[A] +ANSWER", 5);
        npcs_button(buf, width, bx, std::min(y + 2, height - 64), "+JUMP (go elsewhere if...)", 6);

        npcs_text(buf, width, 10, height - 40, "A jump sends the talk elsewhere before the line (e.g. once a quest is done).", width - 20,
            npcs_grey());
        npcs_button(buf, width, 10, height - 22, "BACK", 1);
        win_draw(win);

        int key;
        do {
            key = npcs_ui_input();
        } while (key == -1);
        std::string text;
        if (key == KEY_ESCAPE || key == NPCS_UI_HOT + 1) {
            done = true;
        } else if (key == KEY_ARROW_UP) {
            selected--;
        } else if (key == KEY_ARROW_DOWN) {
            selected++;
        } else if (key >= NPCS_UI_HOT + 200 && key < NPCS_UI_HOT + 200 + (int)def->sections.size()) {
            selected = key - NPCS_UI_HOT - 200;
        } else if (key == NPCS_UI_HOT + 10 || key == 's' || key == 'S') {
            text = section.say;
            if (npcs_input("What the character says here (Ctrl+V pastes from Notepad):", &text, true)) {
                section.say = text;
                changed = true;
            }
        } else if ((key >= NPCS_UI_HOT + 100 && key < NPCS_UI_HOT + 109) || (key >= '1' && key <= '9')) {
            int index = key >= NPCS_UI_HOT ? key - NPCS_UI_HOT - 100 : key - '1';
            if (index < (int)section.answers.size()) {
                changed = npcs_answer_window(def, selected, index) || changed;
            }
        } else if (key == NPCS_UI_HOT + 5 || key == '+' || key == 'a' || key == 'A') {
            NpcAnswer answer;
            answer.target = "end";
            if (npcs_input("What the player says (the new answer):", &answer.text, true) && !answer.text.empty()) {
                section.answers.push_back(answer);
                changed = true;
                npcs_answer_window(def, selected, (int)def->sections[selected].answers.size() - 1);
            }
        } else if (key == NPCS_UI_HOT + 6) {
            NpcJump jump;
            if (npcs_input("Go elsewhere first if (e.g. rock=2 when that quest is done, has Rock, not met):", &jump.condition)
                && !jump.condition.empty()) {
                jump.target = npcs_pick_target(def, "end");
                def->sections[selected].jumps.push_back(jump);
                changed = true;
            }
        } else if (key >= NPCS_UI_HOT + 300 && key < NPCS_UI_HOT + 304) {
            int index = key - NPCS_UI_HOT - 300;
            text = section.jumps[index].condition;
            if (npcs_input("Go elsewhere first if (empty: remove this jump):", &text)) {
                if (text.empty()) {
                    def->sections[selected].jumps.erase(def->sections[selected].jumps.begin() + index);
                } else {
                    def->sections[selected].jumps[index].condition = text;
                    std::string target = npcs_pick_target(def, def->sections[selected].jumps[index].target);
                    def->sections[selected].jumps[index].target = target;
                }
                changed = true;
            }
        } else if (key == NPCS_UI_HOT + 2 || key == 'n' || key == 'N') {
            if (npcs_input("Name of the new section (a word, e.g. job, thanks, about_water):", &text)) {
                std::string name = npcs_section_name(text);
                bool exists = name.empty() || name == "end";
                for (const NpcSection& other : def->sections) {
                    exists = exists || other.name == name;
                }
                if (!exists) {
                    NpcSection fresh;
                    fresh.name = name;
                    NpcAnswer back;
                    back.text = "Back.";
                    back.target = def->sections[selected].name;
                    fresh.answers.push_back(back);
                    def->sections.push_back(fresh);
                    selected = (int)def->sections.size() - 1;
                    changed = true;
                }
            }
        } else if (key == NPCS_UI_HOT + 3 || key == 'r' || key == 'R') {
            std::string old = section.name;
            text = old;
            if (old != "start" && npcs_input("New name of this section:", &text)) {
                std::string name = npcs_section_name(text);
                bool exists = name.empty() || name == "end";
                for (const NpcSection& other : def->sections) {
                    exists = exists || other.name == name;
                }
                if (!exists) {
                    for (NpcSection& other : def->sections) {
                        if (other.name == old) {
                            other.name = name;
                        }
                        for (NpcAnswer& answer : other.answers) {
                            if (answer.target == old) {
                                answer.target = name;
                            }
                        }
                        for (NpcJump& jump : other.jumps) {
                            if (jump.target == old) {
                                jump.target = name;
                            }
                        }
                    }
                    changed = true;
                }
            }
        } else if (key == NPCS_UI_HOT + 4 || key == KEY_DELETE) {
            if (section.name != "start") {
                std::string old = section.name;
                def->sections.erase(def->sections.begin() + selected);
                // Whatever led there ends the talk now.
                for (NpcSection& other : def->sections) {
                    for (NpcAnswer& answer : other.answers) {
                        if (answer.target == old) {
                            answer.target = "end";
                        }
                    }
                    for (NpcJump& jump : other.jumps) {
                        if (jump.target == old) {
                            jump.target = "end";
                        }
                    }
                }
                changed = true;
            }
        }
    }
    win_delete(win);
    return changed;
}

// A new NPC file's name: what the player typed (letters and digits, 8 at most), or NPC01, NPC02...
static std::string npcs_new_file_name(const std::string& typed)
{
    std::vector<std::string> existing = npcs_file_names();
    auto taken = [&](const std::string& name) {
        for (const std::string& other : existing) {
            if (compat_stricmp(other.c_str(), name.c_str()) == 0) {
                return true;
            }
        }
        return false;
    };
    std::string name;
    for (char c : typed) {
        if (isalnum(static_cast<unsigned char>(c))) {
            name += static_cast<char>(toupper(static_cast<unsigned char>(c)));
        }
    }
    name = name.substr(0, 8);
    if (!name.empty() && !taken(name)) {
        return name;
    }
    for (int number = 1; number < 100; number++) {
        char candidate[16];
        snprintf(candidate, sizeof(candidate), "NPC%02d", number);
        if (!taken(candidate)) {
            return candidate;
        }
    }
    return "";
}

static NpcDef npcs_new_def()
{
    NpcDef def;
    def.name = "Stranger";
    NpcSection start;
    start.name = "start";
    start.say = "Hello there. I haven't seen you around.";
    NpcAnswer bye;
    bye.text = "Goodbye.";
    bye.target = "end";
    start.answers.push_back(bye);
    def.sections.push_back(start);
    return def;
}

void npcs_editor_form(Object* critter, bool fresh)
{
    if (critter == NULL) {
        return;
    }
    std::string file;
    NpcDef def;
    const char* tied = npcs_file_of(critter);
    if (tied != NULL && strcmp(tied, "-") != 0 && !fresh) {
        file = tied;
        npcs_read(file.c_str(), &def);
    }
    bool changed = false;
    if (fresh || file.empty()) {
        // No file yet: one of the files there are, or a new one.
        std::vector<std::string> choices = npcs_file_names();
        choices.insert(choices.begin(), "(a new character)");
        int picked = fresh ? 0 : npcs_pick("THIS CHARACTER: A NEW ONE, OR ONE OF YOUR FILES?", choices);
        if (picked < 0) {
            return;
        }
        if (picked == 0) {
            std::string typed;
            npcs_input("A short file name for it (letters and digits, e.g. HERMIT; empty: NPC01, NPC02...):", &typed);
            file = npcs_new_file_name(typed);
            if (file.empty()) {
                return;
            }
            def = npcs_new_def();
            changed = true;
        } else {
            file = choices[picked];
            npcs_read(file.c_str(), &def);
            npcs_editor_set(critter, file.c_str());
        }
    }

    const int width = 520;
    const int height = 330;
    int win = npcs_ui_window(width, height);
    if (win == -1) {
        return;
    }
    static const char* const labels[] = { "NAME", "LOOK", "HIT POINTS", "TEAM", "WEAPON", "ARMOR", "ITEMS", "CAPS", "POSE",
        "NOTICES AT", "WANDERS", "PATROL" };
    static const char keysOf[] = { 'N', 'L', 'H', 'T', 'W', 'A', 'I', 'C', 'P', 'O', 'R', 'U' };
    const int rowCount = 12;
    // The first 8 rows are the everyday ones; pose and behaviour (noticing, wandering, patrol) behind MORE...
    const int basicRows = 8;
    bool showMore = !def.pose.empty() || def.notice > 0 || def.wander > 0 || !def.patrol.empty();
    bool done = false;
    bool save = false;
    while (!done) {
        int shownRows = showMore ? rowCount : basicRows;
        npcs_hots.clear();
        unsigned char* buf = win_get_buf(win);
        buf_fill(buf, width, height, width, colorTable[0]);
        draw_box(buf, width, 0, 0, width - 1, height - 1, npcs_green());
        std::string title = "CHARACTER  " + def.name + "  (EDITOR\\NPC\\" + file + ".TXT)" + (changed ? "  - not saved" : "");
        npcs_text(buf, width, 10, 8, title, width - 20, npcs_yellow());
        std::string values[rowCount];
        values[0] = def.name.empty() ? "(the game's name)" : def.name;
        values[1] = def.look.empty() ? "(as placed)" : def.look;
        values[2] = def.hp > 0 ? std::to_string(def.hp) : "(as the game says)";
        values[3] = def.team.empty() ? "(as the game says)"
                                     : (def.team == "friendly" ? "friendly - on your side"
                                                               : (def.team == "hostile" ? "hostile - attacks on sight" : "camp " + def.team));
        values[4] = def.weapon.empty() ? "(none)" : def.weapon;
        values[5] = def.armor.empty() ? "(none)" : def.armor;
        values[6] = def.items.empty() ? "(none)" : def.items;
        values[7] = std::to_string(def.caps);
        values[8] = def.pose.empty() ? "standing" : (def.pose == "lying" ? "lying - sick or wounded" : "dead - a body to loot");
        values[9] = def.notice > 0 ? std::to_string(def.notice) + " hexes, even in the dark" : "(what it can see)";
        values[10] = def.wander > 0 ? "around its place, " + std::to_string(def.wander) + " hexes at most" : "(stays)";
        std::string patrol;
        for (int tile : def.patrol) {
            patrol += (patrol.empty() ? "" : " ") + std::to_string(tile);
        }
        values[11] = patrol.empty() ? "(none) - hex numbers: Alt+click in the editor" : patrol;
        for (int row = 0; row < shownRows; row++) {
            int y = 30 + row * 18;
            char label[32];
            snprintf(label, sizeof(label), "[%c] %s:", keysOf[row], labels[row]);
            npcs_text(buf, width, 12, y, label, 120, npcs_yellow());
            npcs_text(buf, width, 136, y, values[row], width - 150, npcs_white());
            npcs_hot(6, y - 3, width - 12, 18, 10 + row);
        }
        int by = 30 + shownRows * 18 + 10;
        int sectionCount = (int)def.sections.size();
        char dialogueLabel[48];
        snprintf(dialogueLabel, sizeof(dialogueLabel), "[D] DIALOGUE (%d section%s)", sectionCount, sectionCount == 1 ? "" : "s");
        int bx = npcs_button(buf, width, 12, by, dialogueLabel, 2);
        bx = npcs_button(buf, width, bx, by, showMore ? "[M] LESS" : "[M] MORE...", 5);
        npcs_button(buf, width, bx, by, "ANOTHER FILE", 3);
        npcs_text(buf, width, 12, height - 40, "Click a line (or press its key).  SAVE (Ctrl+S) writes the file, dresses it.", width - 24,
            npcs_grey());
        bx = npcs_button(buf, width, 12, height - 22, "SAVE", 1);
        npcs_button(buf, width, bx, height - 22, "CANCEL", 4);
        win_draw(win);

        int key;
        do {
            key = npcs_ui_input();
        } while (key == -1);
        int row = -1;
        if (key >= NPCS_UI_HOT + 10 && key < NPCS_UI_HOT + 10 + shownRows) {
            row = key - NPCS_UI_HOT - 10;
        } else if (key > 0 && key < 128) {
            for (int i = 0; i < shownRows; i++) {
                if (toupper(key) == keysOf[i]) {
                    row = i;
                }
            }
        }
        if (key == NPCS_UI_HOT + 5 || key == 'm' || key == 'M') {
            showMore = !showMore;
            continue;
        }
        std::string text;
        int number;
        if (key == NPCS_UI_HOT + 1 || key == KEY_CTRL_S) {
            save = true;
            done = true;
        } else if (key == KEY_ESCAPE || key == NPCS_UI_HOT + 4) {
            done = true;
        } else if (key == NPCS_UI_HOT + 2 || key == 'd' || key == 'D') {
            changed = npcs_dialogue_window(&def) || changed;
        } else if (key == NPCS_UI_HOT + 3) {
            std::vector<std::string> choices = npcs_file_names();
            choices.push_back("(no file: an ordinary character again)");
            int picked = npcs_pick("ANOTHER FILE FOR THIS CHARACTER", choices);
            if (picked == (int)choices.size() - 1) {
                npcs_tie(critter, NULL);
                done = true;
            } else if (picked >= 0) {
                file = choices[picked];
                def = NpcDef();
                npcs_read(file.c_str(), &def);
                npcs_editor_set(critter, file.c_str());
                changed = false;
            }
        } else if (row == 0) {
            text = def.name;
            if (npcs_input("The character's name (empty: the game's own name for it):", &text)) {
                def.name = text;
                changed = true;
            }
        } else if (row == 1) {
            if (npcs_pick_name("LOOKS LIKE... (a kind of character)", OBJ_TYPE_CRITTER, &text)) {
                def.look = text;
                changed = true;
            }
        } else if (row == 2) {
            number = def.hp;
            if (npcs_input_number("Hit points (0: as the game says):", &number)) {
                def.hp = std::max(0, number);
                changed = true;
            }
        } else if (row == 3) {
            std::vector<std::string> teams = { "(as the game says)", "friendly - on your side", "hostile - attacks on sight",
                "a camp number - people of one camp fight together, e.g. 70" };
            int picked = npcs_pick("TEAM", teams);
            if (picked == 0) {
                def.team.clear();
            } else if (picked == 1) {
                def.team = "friendly";
            } else if (picked == 2) {
                def.team = "hostile";
            } else if (picked == 3) {
                number = atoi(def.team.c_str());
                if (npcs_input_number("Camp number (characters with the same number are one camp):", &number) && number > 0) {
                    def.team = std::to_string(number);
                }
            }
            changed = changed || picked >= 0;
        } else if (row == 4 || row == 5) {
            if (npcs_pick_name(row == 4 ? "WEAPON IN HAND" : "ARMOR WORN", OBJ_TYPE_ITEM, &text)) {
                (row == 4 ? def.weapon : def.armor) = text;
                changed = true;
            }
        } else if (row == 6) {
            text = def.items;
            std::string item;
            if (npcs_pick_name("ADD AN ITEM TO WHAT IT CARRIES  (Esc: type the whole list instead)", OBJ_TYPE_ITEM, &item, false)) {
                std::string count = "1";
                npcs_input("How many?", &count);
                int n = std::max(1, atoi(count.c_str()));
                def.items = (def.items.empty() ? "" : def.items + ", ") + item + (n > 1 ? " x" + std::to_string(n) : "");
                changed = true;
            } else if (npcs_input("What it carries (e.g. Stimpak x2, Rock; empty: nothing):", &text)) {
                def.items = text;
                changed = true;
            }
        } else if (row == 7) {
            number = def.caps;
            if (npcs_input_number("Caps it carries:", &number)) {
                def.caps = std::max(0, number);
                changed = true;
            }
        } else if (row == 8) {
            std::vector<std::string> poses = { "standing", "lying - sick or wounded, alive", "dead - a body to loot" };
            int picked = npcs_pick("POSE", poses);
            if (picked >= 0) {
                def.pose = picked == 0 ? "" : (picked == 1 ? "lying" : "dead");
                changed = true;
            }
        } else if (row == 9) {
            number = def.notice;
            if (npcs_input_number("A hostile one notices the player this many hexes away, even in the dark (0: what it sees):", &number)) {
                def.notice = std::max(0, number);
                changed = true;
            }
        } else if (row == 10) {
            number = def.wander;
            if (npcs_input_number("Scouts around where it was placed, this many hexes at most (0: stays):", &number)) {
                def.wander = std::max(0, number);
                changed = true;
            }
        } else if (row == 11) {
            text = patrol;
            if (npcs_input("Patrol: hex numbers walked in turn (Alt+click a hex in the editor shows its number):", &text)) {
                def.patrol.clear();
                for (const std::string& part : npcs_split(text, ' ')) {
                    if (!part.empty() && isdigit(static_cast<unsigned char>(part[0]))) {
                        def.patrol.push_back(atoi(part.c_str()));
                    }
                }
                changed = true;
            }
        }
    }
    win_delete(win);
    npcs_hots.clear();
    if (save) {
        char text[220];
        if (npcs_write(file, def) && npcs_editor_set(critter, file.c_str())) {
            achieve_unlock("npc_made");
            snprintf(text, sizeof(text), "Editor: character %s saved (EDITOR\\NPC\\%s.TXT) and dressed. PLAY to talk to it.",
                def.name.c_str(), file.c_str());
        } else {
            snprintf(text, sizeof(text), "Editor: could not save EDITOR\\NPC\\%s.TXT.", file.c_str());
        }
        npcs_say(text);
    }
    tile_refresh_display();
}

} // namespace fallout
