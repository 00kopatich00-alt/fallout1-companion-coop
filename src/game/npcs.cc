#include "game/npcs.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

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
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"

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
    snprintf(path, sizeof(path), "EDITOR\\NPC\\%s.TXT", file);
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
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "EDITOR\\%s.NPC", base.c_str());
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

} // namespace fallout
