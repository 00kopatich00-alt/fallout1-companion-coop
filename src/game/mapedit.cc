#include "game/achieve.h"
#include "game/mapedit.h"
#include "game/modtext.h"
#include "game/mainmenu.h"
#include "game/mapcfg.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <climits>
#include <string>
#include <vector>

#include "game/anim.h"
#include "game/art.h"
#include "game/combat.h"
#include "game/critter.h"
#include "game/coopnet.h"
#include "game/display.h"
#include "game/gconfig.h"
#include "game/intface.h"
#include "game/loadsave.h"
#include "game/map.h"
#include "game/object.h"
#include "game/npcs.h"
#include "game/places.h"
#include "game/proto.h"
#include "game/scripts.h"
#include "game/tile.h"
#include "game/worldmap.h"
#include "plib/color/color.h"
#include "plib/db/db.h"
#include "plib/gnw/button.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/kb.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"
#include "platform_compat.h"

namespace fallout {

// The map editor (main menu, MAP EDITOR). Everything is on its panel on the right, worked with the mouse:
//   - tabs: FLOOR WALL SCEN ITEM CRIT MISC, SETS (groups of objects saved together: a tent...), FAVS (favourites);
//   - FIND: type a few letters (tent, rock, combat...) and only those objects are shown;
//   - the pictures, with their names; a click picks one;
//   - the tool buttons: what a left click on the map does (PLACE, ERASE, MOVE, TURN, SELECT, START, EXIT, ROPE,
//     FIND XP, NPC) and the map's buttons (MAPS, NEW, SAVE, PLAY, WORLD, LIGHT, MUSIC...). Hovering a button says
//     what it does. A right click on the map always erases.
// While editing, the map shows what is otherwise invisible: exits and where they lead, blockers, rope holes,
// ropes up, finds, your characters' files, the start.

// Kinds of map objects (item .. misc; the rest of the object types are interface art).
#define MAPEDIT_TYPES (OBJ_TYPE_MISC + 1)

// The panel's tabs.
enum {
    VIEW_FLOOR,
    VIEW_WALL,
    VIEW_SCENERY,
    VIEW_ITEM,
    VIEW_CRITTER,
    VIEW_MISC,
    VIEW_SETS,
    VIEW_FAVS,
    VIEW_COUNT,
};
static const char* const mapedit_view_labels[VIEW_COUNT] = { "GROUND", "WALLS", "THINGS", "ITEMS", "PEOPLE", "EXITS", "KITS", "FAVS" };
// The tabs: two rows of four.
#define MAPEDIT_TAB_COLUMNS 4
static const int mapedit_view_types[VIEW_COUNT] = { OBJ_TYPE_TILE, OBJ_TYPE_WALL, OBJ_TYPE_SCENERY, OBJ_TYPE_ITEM, OBJ_TYPE_CRITTER,
    OBJ_TYPE_MISC, -1, -1 };

// What a left click on the map does.
enum {
    TOOL_PLACE,
    TOOL_ERASE,
    TOOL_MOVE,
    TOOL_TURN,
    TOOL_SELECT,
    TOOL_START,
    TOOL_EXIT,
    TOOL_ROPE,
    TOOL_FIND,
    TOOL_NPC,
    TOOL_COUNT,
};

// The editor's state: its session, on/off, the kind and object picked.
static bool mapedit_session = false;
static bool mapedit_on = false;
static int mapedit_view = VIEW_SCENERY;
static int mapedit_type = OBJ_TYPE_SCENERY;
static int mapedit_index[MAPEDIT_TYPES] = { 1, 1, 1, 1, 1, 1 };
static std::string mapedit_set_picked;
static int mapedit_tool = TOOL_PLACE;
static int mapedit_brush = 1; // floor brush: 1, 3, 5 or 9 squares across
// MIX: the brush paints random pictures of the picked floor's family (brick01..brick11...) for a natural look.
static bool mapedit_brush_mix = false;
// Shift+drag with a floor: the square the box started on (-1: none) -- the whole box is painted on release.
static int mapedit_floor_box_start = -1;
static int mapedit_floor_box_x = 0; // where on the screen the box started
static int mapedit_floor_box_y = 0;
static Object* mapedit_last = NULL;
static std::string mapedit_search;
static std::string mapedit_help;

// The floor kind paints roofs instead while this is on (the FLOOR tab clicked again).
static bool mapedit_roof = false;

// Undo / redo: whole actions (one click, one drag, one paste, one delete of a selection...), newest last.
// An action is a list of steps; a step names its object by the object's id (which stays the same for the
// object's life -- an object brought back by undo gets a new id, and every step is pointed at it).
enum {
    UNDO_PLACED, // the object was put down (undo takes it away)
    UNDO_REMOVED, // the object was taken away (undo puts it back)
    UNDO_MOVED, // from `fromTile` to `tile`
    UNDO_TURNED, // from rotation `fromRotation` to `rotation`
};
struct MapeditUndoStep {
    int kind;
    int objectId;
    int pid;
    int tile;
    int rotation;
    int fromTile;
    int fromRotation;
};
typedef std::vector<MapeditUndoStep> MapeditUndoAction;
#define MAPEDIT_UNDO_SIZE 200
static std::vector<MapeditUndoAction> mapedit_undo_actions;
static std::vector<MapeditUndoAction> mapedit_redo_actions;
// Inside a group (mapedit_undo_begin .. end) every step joins one action.
static int mapedit_undo_depth = 0;
static bool mapedit_undo_group_open = false;
// While undo / redo runs, its own changes are not recorded again.
static bool mapedit_undoing = false;
// A PLACE / ERASE drag in progress keeps its undo group open until the button is released.
static bool mapedit_drag_group = false;

// Ctrl+C / Ctrl+X: the copied objects, relative to the selection's top-left hex (like a set, in memory).
struct MapeditClip {
    int dx;
    int dy;
    int pid;
    int rotation;
};
static std::vector<MapeditClip> mapedit_clipboard;
static int mapedit_clipboard_parity = 0;

// SELECT: the objects in the box dragged last.
static std::vector<Object*> mapedit_selection;

static void mapedit_undo_clear()
{
    mapedit_undo_actions.clear();
    mapedit_redo_actions.clear();
    mapedit_undo_depth = 0;
    mapedit_undo_group_open = false;
}

static void mapedit_undo_begin()
{
    mapedit_undo_depth++;
}

static void mapedit_undo_end()
{
    if (mapedit_undo_depth > 0 && --mapedit_undo_depth == 0) {
        mapedit_undo_group_open = false;
    }
}

static void mapedit_undo_record(const MapeditUndoStep& step)
{
    if (mapedit_undoing) {
        return;
    }
    mapedit_redo_actions.clear();
    if (mapedit_undo_depth > 0 && mapedit_undo_group_open && !mapedit_undo_actions.empty()) {
        mapedit_undo_actions.back().push_back(step);
        return;
    }
    if (mapedit_undo_actions.size() >= MAPEDIT_UNDO_SIZE) {
        mapedit_undo_actions.erase(mapedit_undo_actions.begin());
    }
    mapedit_undo_actions.push_back(MapeditUndoAction(1, step));
    mapedit_undo_group_open = mapedit_undo_depth > 0;
}

static void mapedit_undo_record_object(int kind, Object* object, int fromTile = -1, int fromRotation = 0)
{
    MapeditUndoStep step;
    step.kind = kind;
    step.objectId = object->id;
    step.pid = object->pid;
    step.tile = object->tile;
    step.rotation = object->rotation;
    step.fromTile = fromTile;
    step.fromRotation = fromRotation;
    mapedit_undo_record(step);
}

static void mapedit_undo_forget(Object* object)
{
    mapedit_selection.erase(std::remove(mapedit_selection.begin(), mapedit_selection.end(), object), mapedit_selection.end());
}

bool mapedit_is_on()
{
    return mapedit_on;
}

bool mapedit_in_session()
{
    return mapedit_session;
}

// display_print edits the text it is given (word wrap), so fixed text goes through a writable copy.
static void mapedit_say(const char* text)
{
    char copy[300];
    snprintf(copy, sizeof(copy), "%s", text);
    display_print(copy);
    debug_printf("\nMapEdit: %s\n", text);
}

static std::string mapedit_lower(const std::string& text)
{
    std::string out = text;
    for (char& c : out) {
        c = (char)tolower((unsigned char)c);
    }
    return out;
}

static std::string mapedit_editor_file(const char* name)
{
    return std::string("EDITOR\\") + name;
}

// ---- What the panel lists ----

// How many there are of a kind: its protos, or for floors the tile pictures (1 is the blank one).
static int mapedit_count_of(int type)
{
    return type == OBJ_TYPE_TILE ? art_total(OBJ_TYPE_TILE) - 1 : proto_max_id(type);
}

// The picture of number `index` of a kind.
static int mapedit_fid_of(int type, int index)
{
    if (type == OBJ_TYPE_TILE) {
        return art_id(OBJ_TYPE_TILE, index, 0, 0, 0);
    }
    Proto* proto;
    if (proto_ptr((type << 24) | index, &proto) == -1 || proto == NULL) {
        return -1;
    }
    return proto->fid;
}

// Its name: an object's own name, a floor's picture file.
static std::string mapedit_name_of(int type, int index)
{
    if (type == OBJ_TYPE_TILE) {
        char* name = art_get_name(art_id(OBJ_TYPE_TILE, index, 0, 0, 0));
        std::string text = name != NULL ? name : "floor";
        size_t slash = text.find_last_of('\\');
        if (slash != std::string::npos) {
            text = text.substr(slash + 1);
        }
        size_t dot = text.find('.');
        return dot != std::string::npos ? text.substr(0, dot) : text;
    }
    const char* name = proto_name((type << 24) | index);
    return name != NULL ? name : "?";
}

typedef struct MapeditEntry {
    int type;          // -1: a set
    int index;
    std::string set;   // a set's name
} MapeditEntry;

static std::vector<MapeditEntry> mapedit_entries;
static int mapedit_first = 0; // the first entry shown

// Favourites: DATA\EDITOR\FAVS.TXT, one "type index" a line.
static std::vector<std::pair<int, int>> mapedit_favs;
static bool mapedit_favs_loaded = false;

static void mapedit_favs_load()
{
    mapedit_favs_loaded = true;
    mapedit_favs.clear();
    DB_FILE* stream = db_fopen("EDITOR\\FAVS.TXT", "rt");
    if (stream == NULL) {
        return;
    }
    char line[64];
    while (db_fgets(line, sizeof(line), stream) != NULL) {
        int type;
        int index;
        if (sscanf(line, "%d %d", &type, &index) == 2 && type >= 0 && type < MAPEDIT_TYPES) {
            mapedit_favs.push_back(std::make_pair(type, index));
        }
    }
    db_fclose(stream);
}

static void mapedit_favs_save()
{
    DB_FILE* stream = db_fopen("EDITOR\\FAVS.TXT", "wt");
    if (stream == NULL) {
        return;
    }
    for (const auto& fav : mapedit_favs) {
        db_fprintf(stream, "%d %d\n", fav.first, fav.second);
    }
    db_fclose(stream);
}

// Sets: DATA\EDITOR\SETS\<NAME>.SET -- the objects of a selection, as "dx dy pid rotation" from its corner.
static std::vector<std::string> mapedit_set_names()
{
    std::vector<std::string> names;
    char** files;
    int count = db_get_file_list("EDITOR\\SETS\\*.SET", &files, NULL, 0);
    for (int index = 0; index < count; index++) {
        std::string name = files[index];
        size_t slash = name.find_last_of('\\');
        if (slash != std::string::npos) {
            name = name.substr(slash + 1);
        }
        size_t dot = name.find('.');
        if (dot != std::string::npos) {
            name = name.substr(0, dot);
        }
        names.push_back(name);
    }
    if (count > 0) {
        db_free_file_list(&files, NULL);
    }
    std::sort(names.begin(), names.end());
    return names;
}

// ---- SHOW: things and items by kind (no hunting through a thousand pictures) ----
// A kind is a list of word parts its names contain, English and Russian (the game's names follow its language).
typedef struct MapeditCategory {
    const char* name;
    const char* words; // English and Russian (UTF-8) word parts, separated by '|'
} MapeditCategory;

static const MapeditCategory mapedit_categories[] = {
    { "ALL", "" },
    { "TENTS & CAMP", "tent|yurt|camp|bedroll|sleeping|\xEF\xE0\xEB\xE0\xF2|\xFE\xF0\xF2|\xEB\xE0\xE3\xE5\xF0|\xF1\xEF\xE0\xEB\xFC\xED" },
    { "ROCKS & CAVES", "rock|stone|boulder|stalag|cave|cliff|crag|mound|\xEA\xE0\xEC\xE5\xED|\xEA\xE0\xEC\xED|\xE2\xE0\xEB\xF3\xED|\xF1\xF2\xE0\xEB\xE0\xE3|\xF1\xF2\xE0\xEB\xE0\xEA|\xEF\xE5\xF9\xE5\xF0|\xF1\xEA\xE0\xEB|\xF3\xF2\xE5\xF1|\xF5\xEE\xEB\xEC" },
    { "PLANTS", "tree|bush|cactus|plant|grass|weed|shrub|stump|\xE4\xE5\xF0\xE5\xE2|\xEA\xF3\xF1\xF2|\xEA\xE0\xEA\xF2\xF3\xF1|\xF0\xE0\xF1\xF2\xE5\xED|\xF2\xF0\xE0\xE2|\xEF\xE5\xED\xFC|\xF1\xEE\xF0\xED\xFF\xEA" },
    { "FURNITURE", "table|chair|bed|desk|shelf|couch|stool|bench|cabinet|dresser|sofa|\xF1\xF2\xEE\xEB|\xF1\xF2\xF3\xEB|\xEA\xF0\xEE\xE2\xE0\xF2|\xEF\xEE\xEB\xEA|\xE4\xE8\xE2\xE0\xED|\xF2\xE0\xE1\xF3\xF0\xE5\xF2|\xF1\xEA\xE0\xEC\xFC|\xF8\xEA\xE0\xF4|\xEA\xEE\xEC\xEE\xE4" },
    { "CONTAINERS", "box|crate|chest|locker|bag|safe|bookcase|refrigerator|fridge|\xFF\xF9\xE8\xEA|\xF1\xF3\xED\xE4\xF3\xEA|\xF1\xF3\xEC\xEA|\xF1\xE5\xE9\xF4|\xF5\xEE\xEB\xEE\xE4\xE8\xEB\xFC\xED|\xEA\xEE\xED\xF2\xE5\xE9\xED\xE5\xF0" },
    { "BARRELS & JUNK", "barrel|junk|scrap|tire|debris|trash|can|garbage|pipe|\xE1\xEE\xF7\xEA|\xE1\xEE\xF7\xEE\xED|\xF5\xEB\xE0\xEC|\xEC\xF3\xF1\xEE\xF0|\xEF\xEE\xEA\xF0\xFB\xF8|\xF8\xE8\xED|\xEE\xE1\xEB\xEE\xEC\xEA|\xF2\xF0\xF3\xE1" },
    { "LIGHTS & FIRE", "light|lamp|fire|torch|flare|candle|lantern|\xEB\xE0\xEC\xEF|\xF1\xE2\xE5\xF2|\xEE\xE3\xEE\xED|\xEE\xE3\xED|\xF4\xE0\xEA\xE5\xEB|\xF1\xE2\xE5\xF7|\xF4\xEE\xED\xE0\xF0|\xEA\xEE\xF1\xF2\xE5\xF0|\xEA\xEE\xF1\xF2\xB8\xF0" },
    { "DOORS & GATES", "door|gate|hatch|\xE4\xE2\xE5\xF0|\xE2\xEE\xF0\xEE\xF2|\xEB\xFE\xEA" },
    { "MACHINES", "computer|terminal|machine|console|generator|pump|robot|panel|reactor|\xEA\xEE\xEC\xEF\xFC\xFE\xF2|\xF2\xE5\xF0\xEC\xE8\xED\xE0\xEB|\xEC\xE0\xF8\xE8\xED|\xEA\xEE\xED\xF1\xEE\xEB|\xE3\xE5\xED\xE5\xF0\xE0\xF2\xEE\xF0|\xED\xE0\xF1\xEE\xF1|\xF0\xEE\xE1\xEE\xF2|\xEF\xE0\xED\xE5\xEB|\xF0\xE5\xE0\xEA\xF2\xEE\xF0" },
    { "VEHICLES & WRECKS", "car|truck|bus|wreck|vehicle|motorcycle|\xE0\xE2\xF2\xEE\xEC\xEE\xE1|\xE3\xF0\xF3\xE7\xEE\xE2|\xE0\xE2\xF2\xEE\xE1\xF3\xF1|\xEE\xE1\xEB\xEE\xEC\xEA\xE8 \xEC\xE0\xF8|\xEC\xEE\xF2\xEE\xF6\xE8\xEA\xEB|\xEC\xE0\xF8\xE8\xED" },
    { "BONES & BODIES", "bone|skull|skeleton|body|corpse|\xEA\xEE\xF1\xF2|\xF7\xE5\xF0\xE5\xEF|\xF1\xEA\xE5\xEB\xE5\xF2|\xF2\xF0\xF3\xEF|\xF2\xE5\xEB\xEE" },
};
static const int mapedit_category_count = sizeof(mapedit_categories) / sizeof(mapedit_categories[0]);
static int mapedit_category = 0;

// The keywords above are already in the game's letters (the Russian ones as cp1251 byte codes: the compiler
// reads this file in the Windows codepage, so UTF-8 Russian in the source came out garbled).
static std::string mapedit_game_letters(const char* text)
{
    return text;
}

// Small letters, Russian ones too (cp1251: capitals 0xC0-0xDF, then 0xE0-0xFF; 0xA8 / 0xB8).
static std::string mapedit_lower_all(const std::string& text)
{
    std::string out = text;
    for (char& ch : out) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') {
            ch = static_cast<char>(c + 32);
        } else if (c >= 0xC0 && c <= 0xDF) {
            ch = static_cast<char>(c + 32);
        } else if (c == 0xA8) {
            ch = static_cast<char>(0xB8);
        }
    }
    return out;
}

static bool mapedit_category_applies()
{
    return mapedit_view == VIEW_SCENERY || mapedit_view == VIEW_ITEM;
}

static bool mapedit_in_category(const std::string& name)
{
    if (mapedit_category <= 0 || mapedit_category >= mapedit_category_count) {
        return true;
    }
    static std::vector<std::vector<std::string>> words;
    if (words.empty()) {
        for (int index = 0; index < mapedit_category_count; index++) {
            std::vector<std::string> parts;
            std::string all = mapedit_game_letters(mapedit_categories[index].words);
            size_t start = 0;
            while (start <= all.size()) {
                size_t bar = all.find('|', start);
                std::string part = all.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
                if (!part.empty()) {
                    parts.push_back(part);
                }
                if (bar == std::string::npos) {
                    break;
                }
                start = bar + 1;
            }
            words.push_back(parts);
        }
    }
    std::string lower = mapedit_lower_all(name);
    for (const std::string& word : words[mapedit_category]) {
        if (lower.find(word) != std::string::npos) {
            return true;
        }
    }
    return false;
}

static void mapedit_build_entries()
{
    mapedit_entries.clear();
    std::string want = mapedit_lower(mapedit_search);
    if (mapedit_view == VIEW_SETS) {
        for (const std::string& name : mapedit_set_names()) {
            if (want.empty() || mapedit_lower(name).find(want) != std::string::npos) {
                MapeditEntry entry;
                entry.type = -1;
                entry.index = 0;
                entry.set = name;
                mapedit_entries.push_back(entry);
            }
        }
        return;
    }
    if (mapedit_view == VIEW_FAVS) {
        if (!mapedit_favs_loaded) {
            mapedit_favs_load();
        }
        for (const auto& fav : mapedit_favs) {
            if (want.empty() || mapedit_lower(mapedit_name_of(fav.first, fav.second)).find(want) != std::string::npos) {
                MapeditEntry entry;
                entry.type = fav.first;
                entry.index = fav.second;
                mapedit_entries.push_back(entry);
            }
        }
        return;
    }
    // FIND: every word typed must be in the name, in any order ("metal barrel"); a number finds that picture
    // number. The tab's own kind comes first, then what matches among the other kinds (pick it straight away).
    std::vector<std::string> words;
    {
        std::string word;
        for (char c : want + " ") {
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
    auto matches = [&](int type, int index) {
        if (words.empty()) {
            return true;
        }
        std::string name = mapedit_lower(mapedit_name_of(type, index));
        for (const std::string& word : words) {
            bool number = !word.empty() && std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; });
            if (number ? atoi(word.c_str()) != index : name.find(word) == std::string::npos) {
                return false;
            }
        }
        return true;
    };
    int type = mapedit_view_types[mapedit_view];
    int count = mapedit_count_of(type);
    for (int index = 1; index <= count; index++) {
        if (matches(type, index) && (!mapedit_category_applies() || mapedit_in_category(mapedit_name_of(type, index)))) {
            MapeditEntry entry;
            entry.type = type;
            entry.index = index;
            mapedit_entries.push_back(entry);
        }
    }
    if (!words.empty()) {
        static const int others[] = { OBJ_TYPE_SCENERY, OBJ_TYPE_WALL, OBJ_TYPE_ITEM, OBJ_TYPE_CRITTER, OBJ_TYPE_MISC, OBJ_TYPE_TILE };
        for (int other : others) {
            if (other == type) {
                continue;
            }
            int otherCount = mapedit_count_of(other);
            for (int index = 1; index <= otherCount && mapedit_entries.size() < 600; index++) {
                if (matches(other, index)) {
                    MapeditEntry entry;
                    entry.type = other;
                    entry.index = index;
                    mapedit_entries.push_back(entry);
                }
            }
        }
    }
}

static bool mapedit_entry_picked(const MapeditEntry& entry)
{
    if (entry.type == -1) {
        return mapedit_type == -1 && entry.set == mapedit_set_picked;
    }
    return entry.type == mapedit_type && mapedit_index[entry.type] == entry.index;
}

static std::string mapedit_picked_name()
{
    if (mapedit_type == -1) {
        return "set " + mapedit_set_picked;
    }
    char text[32];
    snprintf(text, sizeof(text), "%d: ", mapedit_index[mapedit_type]);
    std::string name = text + mapedit_name_of(mapedit_type, mapedit_index[mapedit_type]);
    if (mapedit_type == OBJ_TYPE_TILE && mapedit_roof) {
        name = "roof " + name;
    }
    return name;
}

// ---- The panel ----

#define MAPEDIT_PANEL_WIDTH 220
// Kept off the screen's right edge, which a window bigger than the desktop cuts off.
#define MAPEDIT_PANEL_MARGIN 16
#define MAPEDIT_TAB_Y 2
#define MAPEDIT_TAB_HEIGHT 15
#define MAPEDIT_FIND_Y 36
// The SHOW: line (things and items by kind) under FIND.
#define MAPEDIT_CATEGORY_Y 54
#define MAPEDIT_INFO_Y 72
#define MAPEDIT_GRID_Y 98
#define MAPEDIT_CELL_WIDTH 70
#define MAPEDIT_CELL_HEIGHT 58
#define MAPEDIT_CELL_GAP 2
#define MAPEDIT_CELL_COLUMNS 3
#define MAPEDIT_MAX_CELLS 48
#define MAPEDIT_BUTTON_HEIGHT 17
#define MAPEDIT_BUTTON_ROWS 5
#define MAPEDIT_BUTTON_COLUMNS 3

#define MAPEDIT_CELL_EVENT 0x6000
#define MAPEDIT_TAB_EVENT 0x6100
#define MAPEDIT_BUTTON_EVENT 0x6200
#define MAPEDIT_HOVER_EVENT 0x6300
#define MAPEDIT_FIND_EVENT 0x6400
#define MAPEDIT_PAGE_UP_EVENT 0x6401
#define MAPEDIT_PAGE_DOWN_EVENT 0x6402
#define MAPEDIT_BACK_EVENT 0x6403
// The mouse over a picture: its full name in the info line (0x6780: the mouse left it).
#define MAPEDIT_CELL_HOVER_EVENT 0x6700
// The SHOW: line clicked: the next kind of things / items.
#define MAPEDIT_CATEGORY_EVENT 0x6404

enum {
    BUTTON_PLACE,
    BUTTON_ERASE,
    BUTTON_MOVE,
    BUTTON_TURN,
    BUTTON_SELECT,
    BUTTON_START,
    BUTTON_EXIT,
    BUTTON_ROPE,
    BUTTON_FIND,
    BUTTON_NPC,
    BUTTON_FAV,
    BUTTON_SET,
    BUTTON_BRUSH,
    BUTTON_FILL,
    BUTTON_UNDO,
    BUTTON_DELETE,
    BUTTON_LIGHT,
    BUTTON_MUSIC,
    BUTTON_MAPS,
    BUTTON_NEW,
    BUTTON_SAVE,
    BUTTON_PLAY,
    BUTTON_WORLD,
    BUTTON_ROOF,
    BUTTON_HELP,
    BUTTON_COUNT,
};

static const char* const mapedit_button_labels[BUTTON_COUNT] = {
    "PLACE", "ERASE", "MOVE", "TURN", "SELECT", "START",
    "EXIT", "ROPE", "FIND", "NPC", "FAV+", "SET+",
    "BRUSH", "FILL", "UNDO", "DEL", "LIGHT", "MUSIC",
    "MAPS", "NEW", "SAVE", "PLAY", "WORLD", "ROOF",
    "HELP",
};

// Two pages of buttons (3 wide columns, labels in full): the everyday tools, and MORE... for the rest.
// BUTTON_COUNT in a slot = the MORE... / BACK button that turns the page; -1 = an empty slot.
#define MAPEDIT_BUTTON_SLOTS (MAPEDIT_BUTTON_ROWS * MAPEDIT_BUTTON_COLUMNS)
#define BUTTON_PAGE BUTTON_COUNT
static const int mapedit_button_pages[2][MAPEDIT_BUTTON_SLOTS] = {
    // The everyday ones.
    { BUTTON_PLACE, BUTTON_ERASE, BUTTON_MOVE,
        BUTTON_TURN, BUTTON_SELECT, BUTTON_NPC,
        BUTTON_BRUSH, BUTTON_FILL, BUTTON_UNDO,
        BUTTON_SAVE, BUTTON_PLAY, BUTTON_MAPS,
        BUTTON_NEW, BUTTON_HELP, BUTTON_PAGE },
    // MORE... (ROPE and FIND are gone from the panel: too rarely needed to cost a button)
    { BUTTON_START, BUTTON_EXIT, BUTTON_WORLD,
        BUTTON_ROOF, BUTTON_LIGHT, BUTTON_MUSIC,
        BUTTON_DELETE, BUTTON_FAV, BUTTON_SET,
        -1, -1, -1,
        BUTTON_HELP, -1, BUTTON_PAGE },
};
static int mapedit_button_page = 0;

static const char* const mapedit_button_help[BUTTON_COUNT] = {
    "PLACE: a click puts the picked object on the map; dragging puts a row. Floors: paint (see BRUSH).",
    "ERASE: a click takes away the object under the mouse (a right click always does). Floors: clears.",
    "MOVE: drag an object to another spot.",
    "TURN: a click turns the object (not every picture has other directions).",
    "SELECT: drag a box. Then Ctrl+C copy, Ctrl+X cut, Ctrl+V paste at the mouse, Ctrl+R turn, DEL remove, SET+ keep as a set.",
    "START: a click sets where the player starts on this map.",
    "EXIT: a click on an exit grid (MISC tab) changes where it leads: the world map or one of your maps.",
    "ROPE: on a Hole: it needs ropes to climb down (click again: more). On a Rope (911): the way up.",
    "FIND: a click on an object: the player gets experience for finding it (click again: more).",
    "NPC: click a character: its CHARACTER window (name, looks, team, gear, DIALOGUE). Ctrl+click: a new one. Shift+click: lying, then dead.",
    "FAV+: the picked object goes into the FAVS tab (again: out of it).",
    "SET+: the selection (SELECT) is kept as a set, named by the FIND text (e.g. TENT) - in the SETS tab.",
    "BRUSH: how many floor squares a click paints: 1, 3x3, 5x5 or 9x9. Shift+click: MIX (random pictures of the same floor). Shift+drag on the map: a whole box.",
    "FILL: the whole map gets the picked floor (or roof).",
    "UNDO: takes back the last action - a click, a drag, a paste, a delete, a move, a turn (Ctrl+Z). Ctrl+Y: redo.",
    "DEL: removes the selected objects (SELECT first).",
    "LIGHT: how dark this map is: 100, 60, 40, 25 (night), 12, 5 percent. Dark caves need flares.",
    "MUSIC: the next music track for this map.",
    "MAPS: open one of your maps, or one of the game's.",
    "NEW: a new empty map of your own.",
    "SAVE: saves the map (also Ctrl+S).",
    "PLAY: play-test the map (the world runs); the EDIT button brings the editor back.",
    "WORLD: put this map on the world map (again: it moves there). Ctrl+WORLD: take it off. On a game map: ORIGINAL - throw your copy away.",
    "ROOF: floors or roofs: the FLOOR tab's pictures paint the roof while this is on (yellow). Click again: floors.",
    "HELP: how to use the editor, step by step (also F1).",
};

static int mapedit_panel = -1;
static int mapedit_panel_height = 0;
static int mapedit_panel_cells = 0;
static int mapedit_buttons_y = 0;
static int mapedit_back_window = -1;

static void mapedit_cell_position(int cell, int* x, int* y)
{
    *x = MAPEDIT_CELL_GAP + (cell % MAPEDIT_CELL_COLUMNS) * (MAPEDIT_CELL_WIDTH + MAPEDIT_CELL_GAP);
    *y = MAPEDIT_GRID_Y + (cell / MAPEDIT_CELL_COLUMNS) * (MAPEDIT_CELL_HEIGHT + MAPEDIT_CELL_GAP);
}

static void mapedit_button_rect(int button, int* x, int* y, int* width)
{
    int columnWidth = (MAPEDIT_PANEL_WIDTH - 4) / MAPEDIT_BUTTON_COLUMNS;
    *x = 2 + (button % MAPEDIT_BUTTON_COLUMNS) * columnWidth;
    *y = mapedit_buttons_y + (button / MAPEDIT_BUTTON_COLUMNS) * (MAPEDIT_BUTTON_HEIGHT + 2);
    *width = columnWidth - 2;
}

// The object's own picture, shrunk to fit the room when it is bigger.
static void mapedit_draw_picture(unsigned char* buf, int pitch, int x, int y, int roomWidth, int roomHeight, int fid)
{
    if (fid == -1) {
        return;
    }
    CacheEntry* handle;
    Art* art = art_ptr_lock(fid, &handle);
    if (art == NULL) {
        return;
    }
    int width;
    int height;
    unsigned char* data = art_frame_data(art, 0, 0);
    if (data != NULL && art_frame_width_length(art, 0, 0, &width, &height) == 0 && width > 0 && height > 0) {
        int drawWidth = width;
        int drawHeight = height;
        if (drawWidth > roomWidth || drawHeight > roomHeight) {
            if (drawWidth * roomHeight > drawHeight * roomWidth) {
                drawHeight = drawHeight * roomWidth / drawWidth;
                drawWidth = roomWidth;
            } else {
                drawWidth = drawWidth * roomHeight / drawHeight;
                drawHeight = roomHeight;
            }
            drawWidth = std::max(drawWidth, 1);
            drawHeight = std::max(drawHeight, 1);
        }
        unsigned char* dest = buf + pitch * (y + (roomHeight - drawHeight) / 2) + x + (roomWidth - drawWidth) / 2;
        if (drawWidth != width || drawHeight != height) {
            trans_cscale(data, width, height, width, dest, drawWidth, drawHeight, pitch);
        } else {
            trans_buf_to_buf(data, width, height, width, dest, pitch);
        }
    }
    art_ptr_unlock(handle);
}

// A set's picture: its first object.
static int mapedit_set_fid(const std::string& name)
{
    DB_FILE* stream = db_fopen((mapedit_editor_file("SETS\\") + name + ".SET").c_str(), "rt");
    if (stream == NULL) {
        return -1;
    }
    char line[96];
    int fid = -1;
    while (fid == -1 && db_fgets(line, sizeof(line), stream) != NULL) {
        int dx;
        int dy;
        int pid;
        int rotation;
        if (line[0] != '#' && sscanf(line, "%d %d %d %d", &dx, &dy, &pid, &rotation) == 4) {
            Proto* proto;
            if (proto_ptr(pid, &proto) != -1 && proto != NULL) {
                fid = proto->fid;
            }
        }
    }
    db_fclose(stream);
    return fid;
}

// Text cut to fit `width` pixels.
static std::string mapedit_fit(const std::string& text, int width)
{
    std::string out = text;
    while (!out.empty() && text_width(out.c_str()) > width) {
        out.pop_back();
    }
    return out;
}

static void mapedit_panel_draw()
{
    if (mapedit_panel == -1) {
        return;
    }
    unsigned char* buf = win_get_buf(mapedit_panel);
    int pitch = MAPEDIT_PANEL_WIDTH;
    int green = colorTable[992];
    int grey = colorTable[10570];
    int yellow = colorTable[32747];
    buf_fill(buf, MAPEDIT_PANEL_WIDTH, mapedit_panel_height, pitch, colorTable[0]);
    draw_box(buf, pitch, 0, 0, MAPEDIT_PANEL_WIDTH - 1, mapedit_panel_height - 1, green);

    int oldFont = text_curr();
    text_font(101);

    // The tabs: two rows of four, full words.
    int tabWidth = (MAPEDIT_PANEL_WIDTH - 4) / MAPEDIT_TAB_COLUMNS;
    for (int view = 0; view < VIEW_COUNT; view++) {
        int tabX = 2 + (view % MAPEDIT_TAB_COLUMNS) * tabWidth;
        int tabY = MAPEDIT_TAB_Y + (view / MAPEDIT_TAB_COLUMNS) * (MAPEDIT_TAB_HEIGHT + 1);
        bool picked = view == mapedit_view;
        draw_box(buf, pitch, tabX, tabY, tabX + tabWidth - 2, tabY + MAPEDIT_TAB_HEIGHT - 1, picked ? green : grey);
        std::string label = mapedit_fit(mod_text(mapedit_view_labels[view]), tabWidth - 3);
        text_to_buf(buf + pitch * (tabY + 4) + tabX + (tabWidth - text_width(label.c_str())) / 2, label.c_str(), tabWidth, pitch,
            picked ? green : grey);
    }

    // SHOW: (things and items) one kind at a time -- click to go through them.
    if (mapedit_category_applies()) {
        std::string show = std::string("SHOW: ") + mapedit_categories[mapedit_category].name + "   (click: next kind)";
        draw_box(buf, pitch, 2, MAPEDIT_CATEGORY_Y, MAPEDIT_PANEL_WIDTH - 3, MAPEDIT_CATEGORY_Y + 14, mapedit_category != 0 ? yellow : grey);
        text_to_buf(buf + pitch * (MAPEDIT_CATEGORY_Y + 3) + 5, mapedit_fit(show, MAPEDIT_PANEL_WIDTH - 12).c_str(), MAPEDIT_PANEL_WIDTH - 10,
            pitch, mapedit_category != 0 ? yellow : grey);
    }

    // FIND.
    draw_box(buf, pitch, 2, MAPEDIT_FIND_Y, MAPEDIT_PANEL_WIDTH - 3, MAPEDIT_FIND_Y + 15, grey);
    std::string find = "FIND: " + mapedit_search + "_";
    if (mapedit_search.empty()) {
        find = "FIND: type to search (tent, rock, combat...)";
    }
    text_to_buf(buf + pitch * (MAPEDIT_FIND_Y + 4) + 5, mapedit_fit(mod_text(find.c_str()), MAPEDIT_PANEL_WIDTH - 12).c_str(), MAPEDIT_PANEL_WIDTH - 10, pitch,
        mapedit_search.empty() ? grey : yellow);

    // The picked object (or the hovered button's help) on two lines.
    std::string info = !mapedit_help.empty() ? mapedit_help : mapedit_picked_name();
    int infoWidth = MAPEDIT_PANEL_WIDTH - 10;
    std::string first = info;
    std::string second;
    if (text_width(first.c_str()) > infoWidth) {
        size_t cut = first.size();
        while (cut > 0 && text_width(first.substr(0, cut).c_str()) > infoWidth) {
            cut = first.rfind(' ', cut - 1);
            if (cut == std::string::npos) {
                cut = 0;
            }
        }
        if (cut == 0) {
            cut = first.size() / 2;
        }
        second = first.substr(cut);
        first = first.substr(0, cut);
        if (!second.empty() && second[0] == ' ') {
            second = second.substr(1);
        }
    }
    int infoColor = !mapedit_help.empty() ? yellow : green;
    text_to_buf(buf + pitch * MAPEDIT_INFO_Y + 5, first.c_str(), infoWidth, pitch, infoColor);
    text_to_buf(buf + pitch * (MAPEDIT_INFO_Y + 11) + 5, mapedit_fit(second, infoWidth).c_str(), infoWidth, pitch, infoColor);

    // The pictures, with their names.
    for (int cell = 0; cell < mapedit_panel_cells; cell++) {
        size_t entryIndex = mapedit_first + cell;
        if (entryIndex >= mapedit_entries.size()) {
            break;
        }
        const MapeditEntry& entry = mapedit_entries[entryIndex];
        int x;
        int y;
        mapedit_cell_position(cell, &x, &y);
        int fid = entry.type == -1 ? mapedit_set_fid(entry.set) : mapedit_fid_of(entry.type, entry.index);
        mapedit_draw_picture(buf, pitch, x + 2, y + 2, MAPEDIT_CELL_WIDTH - 4, MAPEDIT_CELL_HEIGHT - 14, fid);
        std::string name = entry.type == -1 ? entry.set : mapedit_name_of(entry.type, entry.index);
        name = mapedit_fit(name, MAPEDIT_CELL_WIDTH - 4);
        text_to_buf(buf + pitch * (y + MAPEDIT_CELL_HEIGHT - 10) + x + 2, name.c_str(), MAPEDIT_CELL_WIDTH - 4, pitch,
            mapedit_entry_picked(entry) ? yellow : grey);
        draw_box(buf, pitch, x, y, x + MAPEDIT_CELL_WIDTH - 1, y + MAPEDIT_CELL_HEIGHT - 1, mapedit_entry_picked(entry) ? yellow : grey);
    }

    // Page line.
    int pageY = mapedit_buttons_y - 14;
    char page[64];
    int last = std::min((int)mapedit_entries.size(), mapedit_first + mapedit_panel_cells);
    snprintf(page, sizeof(page), "%d-%d of %d", mapedit_entries.empty() ? 0 : mapedit_first + 1, last, (int)mapedit_entries.size());
    const char* pageText = mod_text(page);
    text_to_buf(buf + pitch * (pageY + 2) + (MAPEDIT_PANEL_WIDTH - text_width(pageText)) / 2, pageText, MAPEDIT_PANEL_WIDTH, pitch, grey);
    draw_box(buf, pitch, 2, pageY, 40, pageY + 12, grey);
    text_to_buf(buf + pitch * (pageY + 2) + 10, mod_text("PREV"), 30, pitch, green);
    draw_box(buf, pitch, MAPEDIT_PANEL_WIDTH - 41, pageY, MAPEDIT_PANEL_WIDTH - 3, pageY + 12, grey);
    text_to_buf(buf + pitch * (pageY + 2) + MAPEDIT_PANEL_WIDTH - 33, mod_text("NEXT"), 30, pitch, green);

    // The buttons; the tool in use and the brush stand out.
    for (int slot = 0; slot < MAPEDIT_BUTTON_SLOTS; slot++) {
        int button = mapedit_button_pages[mapedit_button_page][slot];
        if (button == -1) {
            continue;
        }
        int x;
        int y;
        int width;
        mapedit_button_rect(slot, &x, &y, &width);
        bool active = (button <= BUTTON_NPC && button == mapedit_tool) || (button == BUTTON_ROOF && mapedit_roof);
        draw_box(buf, pitch, x, y, x + width - 1, y + MAPEDIT_BUTTON_HEIGHT - 1, active ? yellow : grey);
        std::string label = button == BUTTON_PAGE ? (mapedit_button_page == 0 ? "MORE..." : "BACK") : mapedit_button_labels[button];
        if (button == BUTTON_BRUSH) {
            char text[16];
            snprintf(text, sizeof(text), mapedit_brush_mix ? "BRUSH %d MIX" : "BRUSH %d", mapedit_brush);
            label = text;
        }
        // On a game map WORLD has nothing to do (only maps of your own go on the world map): it turns into
        // ORIGINAL, which throws your copy of the map away.
        if (button == BUTTON_WORLD && !map_is_own()) {
            label = "ORIGINAL";
        }
        label = mapedit_fit(mod_text(label.c_str()), width - 2);
        text_to_buf(buf + pitch * (y + 4) + x + (width - text_width(label.c_str())) / 2, label.c_str(), width, pitch, active ? yellow : green);
    }

    text_font(oldFont);
    win_draw(mapedit_panel);
}

static void mapedit_refresh_list(bool keepPage)
{
    mapedit_build_entries();
    if (!keepPage) {
        mapedit_first = 0;
        // The page with the picked object on it.
        for (size_t index = 0; index < mapedit_entries.size(); index++) {
            if (mapedit_entry_picked(mapedit_entries[index]) && mapedit_panel_cells > 0) {
                mapedit_first = (int)(index / mapedit_panel_cells) * mapedit_panel_cells;
                break;
            }
        }
    }
    if (mapedit_first >= (int)mapedit_entries.size()) {
        mapedit_first = 0;
    }
    mapedit_panel_draw();
}

static void mapedit_panel_open()
{
    if (mapedit_panel != -1) {
        return;
    }
    mapedit_panel_height = screenGetHeight() - INTERFACE_BAR_HEIGHT;
    mapedit_panel = win_add(screenGetWidth() - MAPEDIT_PANEL_WIDTH - MAPEDIT_PANEL_MARGIN, 0, MAPEDIT_PANEL_WIDTH, mapedit_panel_height,
        colorTable[0], WINDOW_MOVE_ON_TOP);
    if (mapedit_panel == -1) {
        return;
    }
    mapedit_buttons_y = mapedit_panel_height - MAPEDIT_BUTTON_ROWS * (MAPEDIT_BUTTON_HEIGHT + 2) - 4;
    int rows = (mapedit_buttons_y - 18 - MAPEDIT_GRID_Y) / (MAPEDIT_CELL_HEIGHT + MAPEDIT_CELL_GAP);
    mapedit_panel_cells = std::max(0, std::min(rows * MAPEDIT_CELL_COLUMNS, MAPEDIT_MAX_CELLS));
    for (int cell = 0; cell < mapedit_panel_cells; cell++) {
        int x;
        int y;
        mapedit_cell_position(cell, &x, &y);
        win_register_button(mapedit_panel, x, y, MAPEDIT_CELL_WIDTH, MAPEDIT_CELL_HEIGHT, MAPEDIT_CELL_HOVER_EVENT + cell,
            MAPEDIT_CELL_HOVER_EVENT + 0x80, -1, MAPEDIT_CELL_EVENT + cell, NULL, NULL, NULL, 0);
    }
    int tabWidth = (MAPEDIT_PANEL_WIDTH - 4) / MAPEDIT_TAB_COLUMNS;
    win_register_button(mapedit_panel, 2, MAPEDIT_CATEGORY_Y, MAPEDIT_PANEL_WIDTH - 4, 15, -1, -1, -1, MAPEDIT_CATEGORY_EVENT, NULL, NULL, NULL, 0);
    for (int view = 0; view < VIEW_COUNT; view++) {
        win_register_button(mapedit_panel, 2 + (view % MAPEDIT_TAB_COLUMNS) * tabWidth,
            MAPEDIT_TAB_Y + (view / MAPEDIT_TAB_COLUMNS) * (MAPEDIT_TAB_HEIGHT + 1), tabWidth - 1, MAPEDIT_TAB_HEIGHT, -1, -1, -1,
            MAPEDIT_TAB_EVENT + view, NULL, NULL, NULL, 0);
    }
    win_register_button(mapedit_panel, 2, MAPEDIT_FIND_Y, MAPEDIT_PANEL_WIDTH - 4, 16, -1, -1, -1, MAPEDIT_FIND_EVENT, NULL, NULL, NULL, 0);
    int pageY = mapedit_buttons_y - 14;
    win_register_button(mapedit_panel, 2, pageY, 39, 13, -1, -1, -1, MAPEDIT_PAGE_UP_EVENT, NULL, NULL, NULL, 0);
    win_register_button(mapedit_panel, MAPEDIT_PANEL_WIDTH - 41, pageY, 39, 13, -1, -1, -1, MAPEDIT_PAGE_DOWN_EVENT, NULL, NULL, NULL, 0);
    // Each slot of the page in view; its events carry the button's own number (PAGE: BUTTON_COUNT), so
    // they mean the same on either page. The mouse leaving a button: MAPEDIT_HOVER_EVENT + BUTTON_COUNT + 1.
    for (int slot = 0; slot < MAPEDIT_BUTTON_SLOTS; slot++) {
        int button = mapedit_button_pages[mapedit_button_page][slot];
        if (button == -1) {
            continue;
        }
        int x;
        int y;
        int width;
        mapedit_button_rect(slot, &x, &y, &width);
        win_register_button(mapedit_panel, x, y, width, MAPEDIT_BUTTON_HEIGHT, MAPEDIT_HOVER_EVENT + button,
            MAPEDIT_HOVER_EVENT + BUTTON_COUNT + 1, -1, MAPEDIT_BUTTON_EVENT + button, NULL, NULL, NULL, 0);
    }
    mapedit_refresh_list(false);
}

static void mapedit_panel_close()
{
    if (mapedit_panel != -1) {
        win_delete(mapedit_panel);
        mapedit_panel = -1;
    }
}

// While play-testing: a small EDIT button (top left) brings the editor back.
static void mapedit_back_open()
{
    if (mapedit_back_window != -1) {
        return;
    }
    mapedit_back_window = win_add(8, 8, 70, 20, colorTable[0], WINDOW_MOVE_ON_TOP);
    if (mapedit_back_window == -1) {
        return;
    }
    unsigned char* buf = win_get_buf(mapedit_back_window);
    draw_box(buf, 70, 0, 0, 69, 19, colorTable[992]);
    int oldFont = text_curr();
    text_font(101);
    text_to_buf(buf + 70 * 6 + (70 - text_width(mod_text("EDIT MAP"))) / 2, mod_text("EDIT MAP"), 70, 70, colorTable[32747]);
    text_font(oldFont);
    win_register_button(mapedit_back_window, 0, 0, 70, 20, -1, -1, -1, MAPEDIT_BACK_EVENT, NULL, NULL, NULL, 0);
    win_draw(mapedit_back_window);
}

static void mapedit_back_close()
{
    if (mapedit_back_window != -1) {
        win_delete(mapedit_back_window);
        mapedit_back_window = -1;
    }
}

static void mapedit_show_brush()
{
    mapedit_help.clear();
    mapedit_panel_draw();
}

// ---- Working on the map ----

static int mapedit_mouse_tile()
{
    int x;
    int y;
    mouse_get_position(&x, &y);
    return tile_num(x, y, map_elevation);
}

// The pictures of the picked floor's family: same name without its number (brick01..brick11 -> "brick").
static const std::vector<int>& mapedit_floor_family(int picture)
{
    static int familyOf = -1;
    static std::vector<int> family;
    if (familyOf == picture) {
        return family;
    }
    familyOf = picture;
    family.clear();
    auto stem = [](std::string name) {
        while (!name.empty() && isdigit(static_cast<unsigned char>(name.back()))) {
            name.pop_back();
        }
        for (char& c : name) {
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        }
        return name;
    };
    std::string mine = stem(mapedit_name_of(OBJ_TYPE_TILE, picture));
    int count = mapedit_count_of(OBJ_TYPE_TILE);
    for (int index = 2; index <= count && !mine.empty(); index++) {
        if (stem(mapedit_name_of(OBJ_TYPE_TILE, index)) == mine) {
            family.push_back(index);
        }
    }
    if (family.empty()) {
        family.push_back(picture);
    }
    return family;
}

// The picture a square gets: the picked one, or with MIX one of its family at random.
static int mapedit_floor_picture(bool clear)
{
    if (clear) {
        return 1;
    }
    int picture = mapedit_index[OBJ_TYPE_TILE] & 0xFFF;
    if (!mapedit_brush_mix) {
        return picture;
    }
    const std::vector<int>& family = mapedit_floor_family(picture);
    return family[rand() % family.size()];
}

static void mapedit_set_square(int column, int row, int picture)
{
    if (column < 0 || column >= 100 || row < 0 || row >= 100) {
        return;
    }
    int* square = &(square_data[map_elevation].field_0[row * 100 + column]);
    if (mapedit_roof) {
        *square = (*square & ~(0xFFF << 16)) | (picture << 16);
    } else {
        *square = (*square & ~0xFFF) | picture;
    }
}

// Shift+drag with a floor: every square whose middle is inside the box dragged on the screen (from where the
// drag started to the mouse) -- the box the player sees, not one along the diagonal square grid.
static void mapedit_paint_floor_box(int fromX, int fromY, bool clear)
{
    int x;
    int y;
    mouse_get_position(&x, &y);
    int left = std::min(fromX, x);
    int right = std::max(fromX, x);
    int top = std::min(fromY, y);
    int bottom = std::max(fromY, y);
    int painted = 0;
    for (int index = 0; index < SQUARE_GRID_SIZE; index++) {
        int sx;
        int sy;
        if (mapedit_roof) {
            square_coord_roof(index, &sx, &sy, map_elevation);
        } else {
            square_coord(index, &sx, &sy, map_elevation);
        }
        // A floor picture is 80 x 36: its middle.
        int cx = sx + 40;
        int cy = sy + 18;
        if (cx >= left && cx <= right && cy >= top && cy <= bottom) {
            mapedit_set_square(index % 100, index / 100, mapedit_floor_picture(clear));
            painted++;
        }
    }
    tile_refresh_display();
    char text[120];
    snprintf(text, sizeof(text), mapedit_brush_mix ? "Editor: %d floor squares painted in the box, mixed." : "Editor: %d floor squares painted in the box.", painted);
    mapedit_say(text);
}

// Floors (or roofs): the picked picture -- or the blank one (1) to clear -- on the squares under the mouse
// (a square is 2x2 hexes; the brush paints 1, 3x3, 5x5 or 9x9 of them). A square's low 16 bits are its floor,
// the high 16 its roof.
static void mapedit_paint_floor(bool clear)
{
    int x;
    int y;
    mouse_get_position(&x, &y);
    int squareTile = mapedit_roof ? square_num_roof(x, y, map_elevation) : square_num(x, y, map_elevation);
    if (squareTile < 0 || squareTile >= SQUARE_GRID_SIZE) {
        return;
    }
    int half = mapedit_brush / 2;
    int column = squareTile % 100;
    int row = squareTile / 100;
    for (int dy = -half; dy <= half; dy++) {
        for (int dx = -half; dx <= half; dx++) {
            mapedit_set_square(column + dx, row + dy, mapedit_floor_picture(clear));
        }
    }
    if (mapedit_roof) {
        tile_refresh_display();
    } else {
        // Only around the mouse: redrawing the whole screen for each square made dragging slow.
        int reach = 48 + 40 * mapedit_brush;
        Rect rect = { x - reach * 2, y - reach, x + reach * 2, y + reach };
        tile_refresh_rect(&rect, map_elevation);
    }
}

// FILL: the whole map (this level) gets the picked floor -- or roof -- at once.
static void mapedit_fill_floor()
{
    if (mapedit_type != OBJ_TYPE_TILE) {
        mapedit_say("Editor: FILL paints the picked floor everywhere - pick a floor (FLOOR tab) first.");
        return;
    }
    for (int index = 0; index < SQUARE_GRID_SIZE; index++) {
        mapedit_set_square(index % 100, index / 100, mapedit_floor_picture(false));
    }
    tile_refresh_display();
}

static Object* mapedit_place_object(int pid, int tile, int rotation)
{
    Object* object = NULL;
    if (tile < 0 || tile >= HEX_GRID_SIZE || obj_pid_new(&object, pid) == -1 || object == NULL) {
        return NULL;
    }
    Rect rect;
    obj_move_to_tile(object, tile, map_elevation, &rect);
    if (rotation > 0) {
        obj_set_rotation(object, rotation, &rect);
    }
    tile_refresh_rect(&rect, map_elevation);
    mapedit_undo_record_object(UNDO_PLACED, object);
    return object;
}

// A set: its objects, from the mouse's hex. Hex columns alternate (odd ones sit half a hex lower), so the set
// lands on a column of the same kind as the one it was taken from.
static void mapedit_place_set(int tile)
{
    DB_FILE* stream = db_fopen((mapedit_editor_file("SETS\\") + mapedit_set_picked + ".SET").c_str(), "rt");
    if (stream == NULL || tile < 0) {
        if (stream != NULL) {
            db_fclose(stream);
        }
        mapedit_say("Editor: could not read that set.");
        return;
    }
    int anchorX = tile % 200;
    int anchorY = tile / 200;
    char line[96];
    int parity = 0;
    int placed = 0;
    mapedit_undo_begin(); // the whole set is one action
    while (db_fgets(line, sizeof(line), stream) != NULL) {
        int value;
        if (sscanf(line, "# parity %d", &value) == 1) {
            parity = value & 1;
            if ((anchorX & 1) != parity) {
                anchorX += 1;
            }
            continue;
        }
        int dx;
        int dy;
        int pid;
        int rotation;
        if (line[0] == '#' || sscanf(line, "%d %d %d %d", &dx, &dy, &pid, &rotation) != 4) {
            continue;
        }
        int x = anchorX + dx;
        int y = anchorY + dy;
        if (x < 0 || x >= 200 || y < 0 || y >= 200) {
            continue;
        }
        if (mapedit_place_object(pid, y * 200 + x, rotation) != NULL) {
            placed++;
        }
    }
    db_fclose(stream);
    mapedit_undo_end();
    char text[120];
    snprintf(text, sizeof(text), "Editor: set %s placed (%d objects). Ctrl+Z takes the whole set back.", mapedit_set_picked.c_str(), placed);
    mapedit_say(text);
}

static void mapedit_place()
{
    if (mapedit_type == OBJ_TYPE_TILE) {
        mapedit_paint_floor(false);
        return;
    }
    int tile = mapedit_mouse_tile();
    if (mapedit_type == -1) {
        mapedit_place_set(tile);
        return;
    }
    Object* object = mapedit_place_object((mapedit_type << 24) | mapedit_index[mapedit_type], tile, 0);
    if (object == NULL) {
        mapedit_say("Editor: could not place that here.");
        return;
    }
    mapedit_last = object;
}

// Removes an object as a script's destroy_object does: out of combat and with its animations stopped first.
static void mapedit_erase(Object* object)
{
    if (object == mapedit_last) {
        mapedit_last = NULL;
    }
    mapedit_undo_record_object(UNDO_REMOVED, object);
    mapedit_undo_forget(object);
    if (PID_TYPE(object->pid) == OBJ_TYPE_CRITTER) {
        combat_delete_critter(object);
    }
    // Its script goes with it (left behind with no object, it hangs the game when the map is left).
    if (object->sid != -1) {
        scr_remove(object->sid);
        object->sid = -1;
    }
    register_clear(object);
    Rect rect;
    obj_erase_object(object, &rect);
    tile_refresh_rect(&rect, map_elevation);
}

// The object with this id on the current floor, or NULL.
static Object* mapedit_object_by_id(int id)
{
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        if (o->id == id) {
            return o;
        }
    }
    return NULL;
}

// An object came back under a new id: every recorded step follows it.
static void mapedit_undo_renamed(int oldId, int newId)
{
    for (std::vector<MapeditUndoAction>* list : { &mapedit_undo_actions, &mapedit_redo_actions }) {
        for (MapeditUndoAction& action : *list) {
            for (MapeditUndoStep& step : action) {
                if (step.objectId == oldId) {
                    step.objectId = newId;
                }
            }
        }
    }
}

// Applies one step backwards (undo) or forwards (redo). Returns false when its object is gone.
static bool mapedit_undo_apply(MapeditUndoStep& step, bool backwards)
{
    // Placed + undo, or removed + redo: the object goes away.
    bool takeAway = (step.kind == UNDO_PLACED && backwards) || (step.kind == UNDO_REMOVED && !backwards);
    bool bringBack = (step.kind == UNDO_PLACED && !backwards) || (step.kind == UNDO_REMOVED && backwards);
    Rect rect;
    if (takeAway) {
        Object* object = mapedit_object_by_id(step.objectId);
        if (object == NULL) {
            return false;
        }
        step.tile = object->tile;
        step.rotation = object->rotation;
        mapedit_erase(object);
        return true;
    }
    if (bringBack) {
        Object* object = mapedit_place_object(step.pid, step.tile, step.rotation);
        if (object == NULL) {
            return false;
        }
        mapedit_undo_renamed(step.objectId, object->id);
        return true;
    }
    Object* object = mapedit_object_by_id(step.objectId);
    if (object == NULL) {
        return false;
    }
    if (step.kind == UNDO_MOVED) {
        obj_move_to_tile(object, backwards ? step.fromTile : step.tile, map_elevation, &rect);
    } else {
        obj_set_rotation(object, backwards ? step.fromRotation : step.rotation, &rect);
    }
    tile_refresh_rect(&rect, map_elevation);
    return true;
}

static void mapedit_undo_last(bool redo = false)
{
    std::vector<MapeditUndoAction>& from = redo ? mapedit_redo_actions : mapedit_undo_actions;
    std::vector<MapeditUndoAction>& to = redo ? mapedit_undo_actions : mapedit_redo_actions;
    if (from.empty()) {
        mapedit_say(redo ? "Editor: nothing to redo." : "Editor: nothing to undo (floor painting is not undone).");
        return;
    }
    MapeditUndoAction action = from.back();
    from.pop_back();
    mapedit_selection.clear();
    mapedit_undoing = true;
    int done = 0;
    if (redo) {
        for (MapeditUndoStep& step : action) {
            done += mapedit_undo_apply(step, false) ? 1 : 0;
        }
    } else {
        for (auto it = action.rbegin(); it != action.rend(); ++it) {
            done += mapedit_undo_apply(*it, true) ? 1 : 0;
        }
    }
    mapedit_undoing = false;
    to.push_back(action);
    tile_refresh_display();
    char text[120];
    snprintf(text, sizeof(text), mod_text("Editor: %s (objects: %d). %s"), mod_text(redo ? "redone" : "undone"), done,
        mod_text(redo ? "Ctrl+Z undoes it again." : "Ctrl+Y redoes it."));
    mapedit_say(text);
}

// The topmost editable object on the tile under the mouse, or NULL.
static Object* mapedit_object_at(int tile)
{
    Object* found = NULL;
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        // Not the player, nor floor tiles and interface art.
        if (o->tile == tile && o != obj_dude && !coopnet_is_friend_character(o)
            && FID_TYPE(o->fid) != OBJ_TYPE_TILE && FID_TYPE(o->fid) != OBJ_TYPE_INTERFACE) {
            found = o; // the last one is drawn on top
        }
    }
    return found;
}

static Object* mapedit_object_under_mouse()
{
    return mapedit_object_at(mapedit_mouse_tile());
}

static void mapedit_turn()
{
    Object* object = mapedit_object_under_mouse();
    if (object == NULL) {
        mapedit_say("Editor: TURN: click on the object to turn.");
        return;
    }
    // Art drawn in one direction only keeps the same picture for every rotation.
    CacheEntry* handle;
    Art* art = art_ptr_lock(object->fid, &handle);
    bool oneDirection = art == NULL || art->dataOffsets[0] == art->dataOffsets[1];
    if (art != NULL) {
        art_ptr_unlock(handle);
    }
    if (oneDirection) {
        mapedit_say("Editor: this object has only one direction.");
        return;
    }
    Rect rect;
    int fromRotation = object->rotation;
    obj_inc_rotation(object, &rect);
    mapedit_undo_record_object(UNDO_TURNED, object, -1, fromRotation);
    tile_refresh_rect(&rect, map_elevation);
}

static void mapedit_remove()
{
    if (mapedit_type == OBJ_TYPE_TILE) {
        mapedit_paint_floor(true);
        return;
    }
    Object* found = mapedit_object_under_mouse();
    if (found == NULL) {
        return;
    }
    mapedit_erase(found);
}

// EXIT: where the exit grid under the mouse leads, in turn: the world map, then each of your own maps (you
// arrive where that map starts).
static void mapedit_set_exit()
{
    Object* grid = NULL;
    int tile = mapedit_mouse_tile();
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        if (o->tile == tile && FID_TYPE(o->fid) == OBJ_TYPE_MISC && o->pid >= 0x5000010 && o->pid <= 0x5000017) {
            grid = o;
        }
    }
    if (grid == NULL) {
        mapedit_say("Editor: EXIT: click on an exit grid (MISC tab, search \"exit\").");
        return;
    }
    // -2 the world map (straight to it; -1 would show the last town's map first), then MAP_OWN_BASE + n.
    int destinations[101];
    int count = 0;
    destinations[count++] = -2;
    int numbers[100];
    int ownCount = mapcfg_own_maps(numbers, 100);
    for (int index = 0; index < ownCount && count < 101; index++) {
        destinations[count++] = MAP_OWN_BASE + numbers[index];
    }
    int next = 0;
    for (int index = 0; index < count; index++) {
        if (destinations[index] == grid->data.misc.map) {
            next = (index + 1) % count;
            break;
        }
    }
    grid->data.misc.map = destinations[next];
    grid->data.misc.tile = -1;
    grid->data.misc.elevation = 0;
    grid->data.misc.rotation = 0;
    tile_refresh_display();
}

static void mapedit_refreeze();
static void mapedit_save();
static bool mapedit_load_copy(const char* name);

// ORIGINAL (WORLD on a game map): throws your copy of this game map away (kept as <MAP>.MAP.bak in the editor's
// folder) and opens the game's own map again. Asks for a second click first.
static void mapedit_revert_to_original()
{
    static unsigned int armedAt = 0;
    static char armedMap[16] = "";
    char name[16];
    snprintf(name, sizeof(name), "%s", map_data.name);
    std::string copy = mapedit_editor_file(name);
    DB_FILE* probe = db_fopen(copy.c_str(), "rb");
    if (probe == NULL) {
        mapedit_say("Editor: this is the game's own map - there is no copy of yours to throw away.");
        return;
    }
    db_fclose(probe);
    if (strcmp(armedMap, name) != 0 || get_time() - armedAt > 6000) {
        snprintf(armedMap, sizeof(armedMap), "%s", name);
        armedAt = get_time();
        char text[200];
        snprintf(text, sizeof(text), "Editor: click ORIGINAL again to throw away your changes to %s and go back to the game's map (your copy is kept as %s.bak).", name, name);
        mapedit_say(text);
        return;
    }
    armedMap[0] = '\0';
    char* patches = NULL;
    std::string base = "DATA";
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patches) && patches != NULL) {
        base = patches;
    }
    std::string real = base + "\\" + copy;
    remove((real + ".bak").c_str());
    if (rename(real.c_str(), (real + ".bak").c_str()) != 0) {
        mapedit_say("Editor: your copy could not be put aside.");
        return;
    }
    map_load(name);
    mapedit_last = NULL;
    mapedit_undo_clear();
    mapedit_selection.clear();
    mapedit_refreeze();
    char text[200];
    snprintf(text, sizeof(text), "Editor: %s is the game's own map again (your copy: %s.bak in the editor's folder).", name, name);
    mapedit_say(text);
}

// WORLD: puts the map of your own that is open on the world map. It is saved, the world map opens: travel to the
// spot and click your party marker there; then the map opens again here.
static void mapedit_put_on_world_map()
{
    if (!map_is_own()) {
        mapedit_say("Editor: only a map of your own goes on the world map (NEW makes one, MAPS opens one).");
        return;
    }
    char name[16];
    snprintf(name, sizeof(name), "%s", map_data.name);
    mapedit_save();

    places_pick_begin(name);
    WorldMapContext ctx;
    ctx.state = 0;
    ctx.town = our_town;
    ctx.section = 0;
    world_map(ctx);
    KillWorldWin();
    bool placed = !places_pick_active();
    places_pick_cancel();

    mapedit_load_copy(name);
    mapedit_last = NULL;
    mapedit_undo_clear();
    mapedit_selection.clear();
    mapedit_refreeze();
    char text[200];
    snprintf(text, sizeof(text), placed
            ? "Editor: %s is on the world map now (DATA\\EDITOR\\PLACES.TXT: rename it there). Exits set to the world map lead back to it."
            : "Editor: %s was not placed (click an empty spot on the world map - not a town - to place it).",
        name);
    display_print(text);
}

// NPC: the character clicked becomes one of your own -- tied to the next NPC file in DATA\EDITOR\NPC (in turn;
// none after the last) and dressed as the file says. With Ctrl: a new NPC file from the template.
static void mapedit_npc(bool fresh)
{
    Object* critter = mapedit_object_under_mouse();
    if (critter == NULL || FID_TYPE(critter->fid) != OBJ_TYPE_CRITTER) {
        mapedit_say("Editor: NPC: click on a character (CRIT tab).");
        return;
    }
    char text[220];
    if (fresh && !map_is_own()) {
        // A character of the game: extra lines before (or instead of) its own conversation.
        const char* path = npcs_editor_game(critter);
        if (path == NULL) {
            mapedit_say("Editor: could not write the character's file.");
            return;
        }
        snprintf(text, sizeof(text), "Editor: extra lines for %s: DATA\\%s -- open it in Notepad (an example is inside).", critter_name(critter), path);
        display_print(text);
        return;
    }
    // The CHARACTER window: its settings and its dialogue (Ctrl: a new character file straight away).
    npcs_editor_form(critter, fresh);
    tile_refresh_display();
}

// NPC tool with Shift: the character under the mouse lies down, then becomes a body (no NPC file needed).
static void mapedit_npc_pose()
{
    Object* critter = mapedit_object_under_mouse();
    if (critter == NULL || FID_TYPE(critter->fid) != OBJ_TYPE_CRITTER) {
        mapedit_say("Editor: NPC + Shift: click on a character: lying, then dead (a body to loot).");
        return;
    }
    const char* pose = npcs_editor_pose(critter);
    if (pose == NULL) {
        mapedit_say("Editor: that is a body already (ERASE it and place a new one to stand it up).");
    } else if (strcmp(pose, "lying") == 0) {
        mapedit_say("Editor: lying on the ground now (sick, wounded). Shift+click again: dead.");
    } else {
        mapedit_say("Editor: a body now, to loot (its gear: give it a file with items, or leave it as it is).");
    }
    tile_refresh_display();
}

// START: the player stands on the hex clicked; saving a map of your own makes that its start.
static void mapedit_set_start()
{
    int tile = mapedit_mouse_tile();
    if (tile < 0) {
        return;
    }
    Rect rect;
    obj_move_to_tile(obj_dude, tile, map_elevation, &rect);
    tile_refresh_display();
    mapedit_say("Editor: the player starts here once you SAVE.");
}

// SELECT: the objects standing in the screen rectangle between where the button went down and where it came up
// (a click without dragging: the object under the mouse).
static void mapedit_select_box(int fromX, int fromY, int toX, int toY)
{
    mapedit_selection.clear();
    int x0 = std::min(fromX, toX) - 8;
    int x1 = std::max(fromX, toX) + 8;
    int y0 = std::min(fromY, toY) - 8;
    int y1 = std::max(fromY, toY) + 8;
    debug_printf("\nMapEdit: select box %d,%d - %d,%d\n", x0, y0, x1, y1);
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        if (o->tile < 0 || o == obj_dude || coopnet_is_friend_character(o) || FID_TYPE(o->fid) == OBJ_TYPE_TILE
            || FID_TYPE(o->fid) == OBJ_TYPE_INTERFACE) {
            continue;
        }
        int x;
        int y;
        if (tile_coord(o->tile, &x, &y, map_elevation) != 0) {
            continue;
        }
        // The hex's middle.
        x += 16;
        y += 8;
        if (x >= x0 && x <= x1 && y >= y0 && y <= y1) {
            mapedit_selection.push_back(o);
        }
    }
    std::sort(mapedit_selection.begin(), mapedit_selection.end());
    mapedit_selection.erase(std::unique(mapedit_selection.begin(), mapedit_selection.end()), mapedit_selection.end());
    char text[160];
    snprintf(text, sizeof(text), "Editor: %d objects selected. SET+ keeps them as a set (type its name in FIND first), DEL removes them.",
        (int)mapedit_selection.size());
    mapedit_say(text);
    tile_refresh_display();
}

static void mapedit_delete_selection()
{
    if (mapedit_selection.empty()) {
        mapedit_say("Editor: DEL removes the selected objects: drag a box with SELECT first.");
        return;
    }
    std::vector<Object*> gone = mapedit_selection;
    mapedit_selection.clear();
    mapedit_undo_begin(); // one action: Ctrl+Z brings them all back
    for (Object* o : gone) {
        if (obj_is_alive(o)) {
            mapedit_erase(o);
        }
    }
    mapedit_undo_end();
    tile_refresh_display();
}

// Ctrl+C: the selection into the clipboard (Ctrl+X: and away from the map). Ctrl+V puts it down at the mouse.
static void mapedit_copy_selection(bool cut)
{
    if (mapedit_selection.empty()) {
        mapedit_say("Editor: Ctrl+C / Ctrl+X copy the selected objects: drag a box with SELECT first.");
        return;
    }
    int x0 = 200;
    int y0 = 200;
    for (Object* o : mapedit_selection) {
        if (obj_is_alive(o) && o->tile >= 0) {
            x0 = std::min(x0, o->tile % 200);
            y0 = std::min(y0, o->tile / 200);
        }
    }
    mapedit_clipboard.clear();
    mapedit_clipboard_parity = x0 & 1;
    for (Object* o : mapedit_selection) {
        if (!obj_is_alive(o) || o->tile < 0) {
            continue;
        }
        MapeditClip clip;
        clip.dx = o->tile % 200 - x0;
        clip.dy = o->tile / 200 - y0;
        clip.pid = o->pid;
        clip.rotation = o->rotation;
        mapedit_clipboard.push_back(clip);
    }
    char text[160];
    snprintf(text, sizeof(text), "Editor: %d objects %s. Ctrl+V puts them down at the mouse (as often as you like).",
        (int)mapedit_clipboard.size(), cut ? "cut" : "copied");
    if (cut) {
        mapedit_delete_selection();
    }
    mapedit_say(text);
}

static void mapedit_paste()
{
    int tile = mapedit_mouse_tile();
    if (mapedit_clipboard.empty() || tile < 0) {
        mapedit_say(mapedit_clipboard.empty() ? "Editor: the clipboard is empty: select objects and press Ctrl+C first."
                                              : "Editor: point at the map where the copy goes, then Ctrl+V.");
        return;
    }
    int anchorX = tile % 200;
    int anchorY = tile / 200;
    // Hex columns alternate: keep the copy on the same kind of column as the original.
    if ((anchorX & 1) != mapedit_clipboard_parity) {
        anchorX += 1;
    }
    mapedit_selection.clear();
    mapedit_undo_begin();
    for (const MapeditClip& clip : mapedit_clipboard) {
        int x = anchorX + clip.dx;
        int y = anchorY + clip.dy;
        if (x < 0 || x >= 200 || y < 0 || y >= 200) {
            continue;
        }
        Object* object = mapedit_place_object(clip.pid, y * 200 + x, clip.rotation);
        if (object != NULL) {
            mapedit_selection.push_back(object);
        }
    }
    mapedit_undo_end();
    tile_refresh_display();
    char text[160];
    snprintf(text, sizeof(text), "Editor: %d objects pasted (they are selected now: Ctrl+R turns them, DEL removes them, Ctrl+Z undoes).",
        (int)mapedit_selection.size());
    mapedit_say(text);
}

// Ctrl+R: every selected object turns one step (objects drawn in one direction only stay as they are).
static void mapedit_turn_selection()
{
    if (mapedit_selection.empty()) {
        mapedit_say("Editor: Ctrl+R turns the selected objects: drag a box with SELECT first (TURN turns one).");
        return;
    }
    mapedit_undo_begin();
    for (Object* o : mapedit_selection) {
        if (!obj_is_alive(o)) {
            continue;
        }
        Rect rect;
        int fromRotation = o->rotation;
        obj_inc_rotation(o, &rect);
        mapedit_undo_record_object(UNDO_TURNED, o, -1, fromRotation);
    }
    mapedit_undo_end();
    tile_refresh_display();
}

static void mapedit_save_set()
{
    if (mapedit_selection.empty()) {
        mapedit_say("Editor: SET+: first drag a box over some objects with SELECT.");
        return;
    }
    std::string name;
    for (char c : mapedit_search) {
        if (isalnum((unsigned char)c)) {
            name += (char)toupper((unsigned char)c);
        }
    }
    if (name.size() > 8) {
        name = name.substr(0, 8);
    }
    if (name.empty()) {
        // SET01, SET02...
        std::vector<std::string> names = mapedit_set_names();
        for (int number = 1; number < 100; number++) {
            char candidate[16];
            snprintf(candidate, sizeof(candidate), "SET%02d", number);
            if (std::find(names.begin(), names.end(), candidate) == names.end()) {
                name = candidate;
                break;
            }
        }
    }
    char* patchesPath;
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patchesPath)) {
        char dir[COMPAT_MAX_PATH];
        snprintf(dir, sizeof(dir), "%s\\EDITOR", patchesPath);
        compat_mkdir(dir);
        snprintf(dir, sizeof(dir), "%s\\EDITOR\\SETS", patchesPath);
        compat_mkdir(dir);
    }
    int x0 = 200;
    int y0 = 200;
    for (Object* o : mapedit_selection) {
        x0 = std::min(x0, o->tile % 200);
        y0 = std::min(y0, o->tile / 200);
    }
    DB_FILE* stream = db_fopen((mapedit_editor_file("SETS\\") + name + ".SET").c_str(), "wt");
    if (stream == NULL) {
        mapedit_say("Editor: could not write the set.");
        return;
    }
    db_fprintf(stream, "# set %s: dx dy pid rotation (from its corner)\n", name.c_str());
    db_fprintf(stream, "# parity %d\n", x0 & 1);
    for (Object* o : mapedit_selection) {
        db_fprintf(stream, "%d %d %d %d\n", o->tile % 200 - x0, o->tile / 200 - y0, o->pid, o->rotation);
    }
    db_fclose(stream);
    char text[160];
    snprintf(text, sizeof(text), "Editor: set %s kept (%d objects): SETS tab.", name.c_str(), (int)mapedit_selection.size());
    mapedit_say(text);
    if (mapedit_view == VIEW_SETS) {
        mapedit_refresh_list(true);
    }
}

static void mapedit_toggle_fav()
{
    if (mapedit_type < 0) {
        mapedit_say("Editor: FAV+ works on objects and floors (sets are in SETS already).");
        return;
    }
    if (!mapedit_favs_loaded) {
        mapedit_favs_load();
    }
    std::pair<int, int> fav = std::make_pair(mapedit_type, mapedit_index[mapedit_type]);
    auto found = std::find(mapedit_favs.begin(), mapedit_favs.end(), fav);
    char text[160];
    if (found != mapedit_favs.end()) {
        mapedit_favs.erase(found);
        snprintf(text, sizeof(text), "Editor: %s is out of the favourites.", mapedit_name_of(fav.first, fav.second).c_str());
    } else {
        mapedit_favs.push_back(fav);
        snprintf(text, sizeof(text), "Editor: %s is in the favourites (FAVS tab).", mapedit_name_of(fav.first, fav.second).c_str());
    }
    mapedit_favs_save();
    mapedit_say(text);
    if (mapedit_view == VIEW_FAVS) {
        mapedit_refresh_list(true);
    }
}

// ---- Maps ----

// Loading and saving a map turn the scripts back on (map_load_file, map_save_file): freeze again.
static void mapedit_refreeze()
{
    if (mapedit_on) {
        scr_disable();
        anim_stop();
    }
}

static void mapedit_save()
{
    char* patchesPath;
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patchesPath)) {
        char dir[COMPAT_MAX_PATH];
        snprintf(dir, sizeof(dir), "%s\\EDITOR", patchesPath);
        compat_mkdir(dir);
    }

    // A map of your own starts where the player stands when it is saved (START moves the player).
    if (strncmp(map_data.name, "MYMAP", 5) == 0) {
        map_data.enteringTile = obj_dude->tile;
        map_data.enteringElevation = obj_dude->elevation;
        map_data.enteringRotation = obj_dude->rotation;
    }

    std::string path = mapedit_editor_file(map_data.name);
    int rc = -1;
    DB_FILE* stream = db_fopen(path.c_str(), "wb");
    if (stream != NULL) {
        rc = map_save_file(stream);
        db_fclose(stream);
    }
    mapedit_refreeze();

    char text[200];
    if (rc == 0 && !map_is_own()) {
        // A game map: your copy, apart from the game's own; it plays only in a playthrough with MY MAPS on.
        snprintf(text, sizeof(text), "Editor: saved your copy (DATA\\%s). The game plays it only with MY MAPS on (new game); ORIGINAL undoes it.", path.c_str());
    } else {
        snprintf(text, sizeof(text), rc == 0 ? "Editor: saved DATA\\%s" : "Editor: could not save DATA\\%s", path.c_str());
    }
    display_print(text);
    if (rc == 0 && map_is_own()) {
        achieve_unlock("editor_map");
    }
    debug_printf("\nMapEdit: save %s rc=%d\n", path.c_str(), rc);
}

// Loads DATA\EDITOR\<name> when it is there.
static bool mapedit_load_copy(const char* name)
{
    std::string path = mapedit_editor_file(name);
    bool loaded = false;
    DB_FILE* stream = db_fopen(path.c_str(), "rb");
    if (stream != NULL) {
        MapLoadingOwnScope ownScope(map_is_own_name(name));
        loaded = map_load_file(stream) == 0;
        db_fclose(stream);
        if (loaded) {
            snprintf(map_data.name, sizeof(map_data.name), "%s", name);
            // As a map entered in the game: its characters' poses, its light (dark caves) and its music.
            npcs_map_entered();
            mapcfg_map_entered();
            PlayCityMapMusic();
        }
    }
    mapedit_selection.clear();
    return loaded;
}

// NEW: an empty map of your own (blank floor, nothing on it), named MYMAP01.MAP, MYMAP02.MAP...
static void mapedit_new_map()
{
    char name[16];
    int number;
    for (number = 1; number < 100; number++) {
        // MYMAP50..79 belong to the mod's own locations (the updater replaces them): a new map never takes one.
        if (number >= MAP_MOD_FIRST && number <= MAP_MOD_LAST) {
            continue;
        }
        snprintf(name, sizeof(name), "MYMAP%02d.MAP", number);
        DB_FILE* stream = db_fopen(mapedit_editor_file(name).c_str(), "rb");
        if (stream == NULL) {
            break;
        }
        db_fclose(stream);
    }
    if (number == 100) {
        mapedit_say("Editor: there are already 69 maps of your own.");
        return;
    }
    // Settings or characters left behind by an earlier map of this number (deleted, or never saved) would come
    // back on the new map: take them away.
    char* patchesPath;
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patchesPath)) {
        char path[COMPAT_MAX_PATH];
        snprintf(path, sizeof(path), "%s\\EDITOR\\MYMAP%02d.CFG", patchesPath, number);
        compat_remove(path);
        snprintf(path, sizeof(path), "%s\\EDITOR\\MYMAP%02d.NPC", patchesPath, number);
        compat_remove(path);
    }
    map_new_map();
    snprintf(map_data.name, sizeof(map_data.name), "%s", name);
    mapcfg_map_entered();
    mapedit_last = NULL;
    mapedit_undo_clear();
    mapedit_selection.clear();
    mapedit_refreeze();
    mapedit_view = VIEW_FLOOR;
    mapedit_type = OBJ_TYPE_TILE;
    mapedit_refresh_list(false);

    char text[200];
    snprintf(text, sizeof(text), "Editor: new map %s. Paint the floor (FLOOR tab, BRUSH, FILL), then SAVE.", name);
    display_print(text);
}

static bool mapedit_open_own(const char* name)
{
    if (!mapedit_load_copy(name)) {
        mapedit_say("Editor: could not open that map.");
        return false;
    }
    mapedit_last = NULL;
    mapedit_undo_clear();
    mapedit_refreeze();
    char text[120];
    snprintf(text, sizeof(text), "Editor: your map %s.", name);
    display_print(text);
    return true;
}

// The first of your own maps (at the start of a session).
static bool mapedit_open_next_own_map()
{
    int numbers[100];
    int count = mapcfg_own_maps(numbers, 100);
    if (count <= 0) {
        return false;
    }
    char name[16];
    snprintf(name, sizeof(name), "MYMAP%02d.MAP", numbers[0]);
    return mapedit_open_own(name);
}

// Opens map number `index` of the game: the editor's copy when there is one, else the game's original.
static void mapedit_open_map(int index)
{
    char name[16];
    if (map_get_name_idx(name, index) == -1 || name[0] == '\0') {
        return;
    }
    bool edited = mapedit_load_copy(name);
    if (!edited) {
        map_load(name);
    }
    mapedit_last = NULL;
    mapedit_undo_clear();
    mapedit_selection.clear();
    mapedit_refreeze();
    char text[120];
    snprintf(text, sizeof(text), "Editor: game map %s (%s).", name, edited ? "your copy" : "original");
    display_print(text);
}

// The overview's colour for a floor picture: its average colour (worked out once per picture).
static int mapedit_floor_color(int picture)
{
    static std::vector<int> cache(4096, -1);
    if (picture <= 1 || picture >= 4096) {
        return -1; // empty
    }
    if (cache[picture] != -1) {
        return cache[picture];
    }
    int color = colorTable[10570];
    CacheEntry* handle;
    Art* art = art_ptr_lock(art_id(OBJ_TYPE_TILE, picture, 0, 0, 0), &handle);
    if (art != NULL) {
        unsigned char* data = art_frame_data(art, 0, 0);
        int count = art_frame_width(art, 0, 0) * art_frame_length(art, 0, 0);
        unsigned char* palette = getSystemPalette();
        long r = 0;
        long g = 0;
        long b = 0;
        long n = 0;
        for (int i = 0; data != NULL && i < count; i += 3) {
            if (data[i] != 0) {
                r += palette[data[i] * 3];
                g += palette[data[i] * 3 + 1];
                b += palette[data[i] * 3 + 2];
                n++;
            }
        }
        if (n > 0) {
            // 6-bit palette values -> the 5-bit colour table.
            color = colorTable[((r / n) >> 1 << 10) | ((g / n) >> 1 << 5) | ((b / n) >> 1)];
        }
        art_ptr_unlock(handle);
    }
    cache[picture] = color;
    return color;
}

// Tab: the whole map from above (as the game shows it, shrunk): floors in their colours, walls grey, scenery
// brown, items yellow, characters red, exit grids blue, the player white, the screen's view a yellow frame.
// A click jumps there; 1 / 2 / 3 show another floor of the map; Tab or Escape closes it.
static void mapedit_overview()
{
    const int width = std::min(screenGetWidth() - 20, 760);
    const int height = std::min(screenGetHeight() - 40, 560);
    const int top = 26;
    const int areaW = width - 16;
    const int areaH = height - top - 26;
    int win = win_add((screenGetWidth() - width) / 2, 20, width, height, colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return;
    }
    win_register_button(win, 8, top, areaW, areaH, -1, -1, -1, 0x6600, NULL, NULL, NULL, 0);
    int oldFont = text_curr();
    text_font(101);

    bool redraw = true;
    int minX = 0;
    int minY = 0;
    double scale = 1.0;
    for (;;) {
        if (redraw) {
            // The map's extent in screen terms: its four corner hexes.
            int corners[4] = { 0, 199, 39800, 39999 };
            int maxX = INT_MIN;
            int maxY = INT_MIN;
            minX = INT_MAX;
            minY = INT_MAX;
            for (int corner : corners) {
                int x;
                int y;
                tile_coord(corner, &x, &y, map_elevation);
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x + 32);
                maxY = std::max(maxY, y + 16);
            }
            scale = std::min((double)areaW / std::max(1, maxX - minX), (double)areaH / std::max(1, maxY - minY));

            unsigned char* buf = win_get_buf(win);
            buf_fill(buf, width, height, width, colorTable[0]);
            draw_box(buf, width, 0, 0, width - 1, height - 1, colorTable[992]);
            unsigned char* area = buf + width * top + 8;
            auto patchAt = [&](int sx, int sy, int w, int h, int color) {
                int px = (int)((sx - minX) * scale);
                int py = (int)((sy - minY) * scale);
                for (int dy = 0; dy < h; dy++) {
                    for (int dx = 0; dx < w; dx++) {
                        int x = px + dx;
                        int y = py + dy;
                        if (x >= 0 && x < areaW && y >= 0 && y < areaH) {
                            area[y * width + x] = (unsigned char)color;
                        }
                    }
                }
            };
            auto dot = [&](int sx, int sy, int size, int color) {
                int px = (int)((sx - minX) * scale);
                int py = (int)((sy - minY) * scale);
                for (int dy = 0; dy < size; dy++) {
                    for (int dx = 0; dx < size; dx++) {
                        int x = px + dx;
                        int y = py + dy;
                        if (x >= 0 && x < areaW && y >= 0 && y < areaH) {
                            area[y * width + x] = (unsigned char)color;
                        }
                    }
                }
            };
            // Floors: one patch per square (a square is about 80 x 36 screen pixels).
            int patchW = std::max(1, (int)(80 * scale + 1));
            int patchH = std::max(1, (int)(36 * scale + 1));
            for (int square = 0; square < SQUARE_GRID_SIZE; square++) {
                int color = mapedit_floor_color(square_data[map_elevation].field_0[square] & 0xFFF);
                if (color == -1) {
                    continue;
                }
                int x;
                int y;
                if (square_coord(square, &x, &y, map_elevation) == 0) {
                    patchAt(x, y, patchW, patchH, color);
                }
            }
            // Objects on top.
            for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
                if (o->tile < 0 || (o->flags & OBJECT_HIDDEN) != 0) {
                    continue;
                }
                int x;
                int y;
                tile_coord(o->tile, &x, &y, map_elevation);
                int type = FID_TYPE(o->fid);
                if (o == obj_dude) {
                    continue;
                } else if (type == OBJ_TYPE_WALL) {
                    dot(x + 16, y + 8, 2, colorTable[0x5294]);
                } else if (type == OBJ_TYPE_SCENERY) {
                    dot(x + 16, y + 8, 2, colorTable[0x4A00]);
                } else if (type == OBJ_TYPE_ITEM) {
                    dot(x + 16, y + 8, 2, colorTable[0x7FE0]);
                } else if (type == OBJ_TYPE_CRITTER) {
                    dot(x + 16, y + 8, 3, colorTable[0x7C00]);
                } else if (type == OBJ_TYPE_MISC && o->pid >= 0x5000010 && o->pid <= 0x5000017) {
                    dot(x + 16, y + 8, 2, colorTable[0x001F]); // exit grid
                }
            }
            if (obj_dude != NULL && obj_dude->elevation == map_elevation && obj_dude->tile >= 0) {
                int x;
                int y;
                tile_coord(obj_dude->tile, &x, &y, map_elevation);
                dot(x + 14, y + 6, 4, colorTable[32767]);
            }
            // The screen's view: screen coordinates (0,0)-(screen size), shrunk.
            int vx0 = (int)((0 - minX) * scale);
            int vy0 = (int)((0 - minY) * scale);
            int vx1 = (int)((screenGetWidth() - minX) * scale);
            int vy1 = (int)((screenGetHeight() - minY) * scale);
            vx0 = std::max(0, std::min(areaW - 1, vx0));
            vx1 = std::max(0, std::min(areaW - 1, vx1));
            vy0 = std::max(0, std::min(areaH - 1, vy0));
            vy1 = std::max(0, std::min(areaH - 1, vy1));
            draw_box(area, width, vx0, vy0, vx1, vy1, colorTable[0x7FE0]);

            char title[160];
            snprintf(title, sizeof(title), "MAP OVERVIEW - floor %d of 3.  Click: go there.  1 / 2 / 3: floor.  Tab / Esc: close.",
                map_elevation + 1);
            text_to_buf(buf + width * 8 + 8, mapedit_fit(title, width - 16).c_str(), width - 16, width, colorTable[992]);
            text_to_buf(buf + width * (height - 18) + 8,
                "grey walls, brown scenery, yellow items, red characters, blue exits, white you, yellow frame: the screen",
                width - 16, width, colorTable[10570]);
            win_draw(win);
            redraw = false;
        }
        int key = get_input();
        renderPresent(); // (the screen shows the window only when presented)
        // A left click arrives as a plain mouse event (-2) here, not always as the area's button.
        if (key == -2 && (mouse_get_buttons() & MOUSE_EVENT_LEFT_BUTTON_UP) != 0) {
            int mx;
            int my;
            mouse_get_position(&mx, &my);
            int winX = (screenGetWidth() - width) / 2;
            if (mx >= winX + 8 && mx < winX + 8 + areaW && my >= 20 + top && my < 20 + top + areaH) {
                key = 0x6600;
            }
        }
        if (key == KEY_ESCAPE || key == KEY_TAB) {
            break;
        }
        if (key >= '1' && key <= '3' && key - '1' != map_elevation) {
            map_set_elevation(key - '1');
            mapedit_selection.clear();
            redraw = true;
        } else if (key == 0x6600) {
            int mx;
            int my;
            mouse_get_position(&mx, &my);
            int winX = (screenGetWidth() - width) / 2;
            int sx = (int)((mx - winX - 8) / scale) + minX;
            int sy = (int)((my - 20 - top) / scale) + minY;
            int tile = tile_num(sx, sy, map_elevation, true);
            if (tile >= 0 && tile < HEX_GRID_SIZE) {
                // Near the map's edge the view can't centre there: as close as it goes.
                tile = tile_clamp_to_border(tile);
                if (tile_set_center(tile, TILE_SET_CENTER_REFRESH_WINDOW | TILE_SET_CENTER_FLAG_IGNORE_SCROLL_RESTRICTIONS) != 0) {
                    debug_printf("\nMapEdit: overview could not centre on %d\n", tile);
                }
            }
            break;
        }
    }
    text_font(oldFont);
    win_delete(win);
    tile_refresh_display();
}

// MAPS: a list -- your maps first, then the game's -- a click opens one.
static void mapedit_maps_window()
{
    struct Choice {
        std::string label;
        std::string own; // MYMAPnn.MAP, or "" for a game map
        int gameIndex;
    };
    std::vector<Choice> choices;
    int numbers[100];
    int ownCount = mapcfg_own_maps(numbers, 100);
    for (int index = 0; index < ownCount; index++) {
        char name[16];
        snprintf(name, sizeof(name), "MYMAP%02d.MAP", numbers[index]);
        std::string label = name;
        const char* place = NULL;
        for (int p = 0; p < places_count(); p++) {
            if (compat_stricmp(places_map(p), name) == 0) {
                place = places_name(p);
            }
        }
        if (place != NULL) {
            label += std::string("  (") + place + ")";
        }
        choices.push_back({ label, name, -1 });
    }
    for (int index = 0; index < MAP_COUNT; index++) {
        char name[16];
        if (map_get_name_idx(name, index) == 0 && name[0] != '\0') {
            choices.push_back({ std::string("game: ") + name, "", index });
        }
    }

    const int width = 300;
    const int rows = 20;
    const int rowHeight = 14;
    const int height = 40 + rows * rowHeight + 24;
    int win = win_add((screenGetWidth() - width) / 2, 30, width, height, colorTable[0], WINDOW_MODAL | WINDOW_MOVE_ON_TOP);
    if (win == -1) {
        return;
    }
    int first = 0;
    int picked = -1;
    for (int row = 0; row < rows; row++) {
        win_register_button(win, 6, 30 + row * rowHeight, width - 12, rowHeight, -1, -1, -1, 0x6500 + row, NULL, NULL, NULL, 0);
    }
    win_register_button(win, 6, height - 20, 60, 16, -1, -1, -1, 0x6580, NULL, NULL, NULL, 0);
    win_register_button(win, width - 66, height - 20, 60, 16, -1, -1, -1, 0x6581, NULL, NULL, NULL, 0);
    win_register_button(win, (width - 60) / 2, height - 20, 60, 16, -1, -1, -1, 0x6582, NULL, NULL, NULL, 0);
    int oldFont = text_curr();
    text_font(101);
    bool redraw = true;
    while (picked == -1) {
        if (redraw) {
            unsigned char* buf = win_get_buf(win);
            buf_fill(buf, width, height, width, colorTable[0]);
            draw_box(buf, width, 0, 0, width - 1, height - 1, colorTable[992]);
            text_to_buf(buf + width * 8 + 8, "OPEN A MAP  (your maps first, then the game's)", width - 16, width, colorTable[32747]);
            for (int row = 0; row < rows && first + row < (int)choices.size(); row++) {
                const Choice& choice = choices[first + row];
                text_to_buf(buf + width * (32 + row * rowHeight) + 10, mapedit_fit(choice.label, width - 20).c_str(), width - 20, width,
                    choice.own.empty() ? colorTable[10570] : colorTable[992]);
            }
            text_to_buf(buf + width * (height - 16) + 16, "PREV", 50, width, colorTable[992]);
            text_to_buf(buf + width * (height - 16) + width - 52, "NEXT", 50, width, colorTable[992]);
            text_to_buf(buf + width * (height - 16) + (width - text_width("CLOSE")) / 2, "CLOSE", 60, width, colorTable[992]);
            win_draw(win);
            redraw = false;
        }
        int key = get_input();
        if (key == KEY_ESCAPE || key == 0x6582) {
            break;
        }
        if (key == 0x6580 || key == KEY_PAGE_UP) {
            first = std::max(0, first - rows);
            redraw = true;
        } else if (key == 0x6581 || key == KEY_PAGE_DOWN) {
            if (first + rows < (int)choices.size()) {
                first += rows;
            }
            redraw = true;
        } else if (key >= 0x6500 && key < 0x6500 + rows && first + key - 0x6500 < (int)choices.size()) {
            picked = first + key - 0x6500;
        }
        renderPresent();
    }
    text_font(oldFont);
    win_delete(win);
    if (picked != -1) {
        if (!choices[picked].own.empty()) {
            mapedit_open_own(choices[picked].own.c_str());
        } else {
            mapedit_open_map(choices[picked].gameIndex);
        }
    }
    tile_refresh_display();
}

// ---- On and off ----

// Editing freezes the world: no scripts (critters' AI, combat checks, timed events) and no animations.
// Off = the map plays as in the game, for testing (PLAY); the EDIT MAP button comes back.
static void mapedit_set_on(bool on)
{
    mapedit_on = on;
    if (on) {
        mapedit_back_close();
        mapedit_refreeze();
        mapedit_panel_open();
        mapedit_say("Editor: pick a tab and a picture, then click the map (the tool buttons say what a click does: hover them). Right click erases. Type to FIND. F1: help.");
        mapedit_show_brush();
    } else {
        mapedit_panel_close();
        mapedit_selection.clear();
        scr_enable();
        mapedit_back_open();
        mapedit_say("Play-test: the world runs. The EDIT MAP button (top left) brings the editor back.");
    }
    tile_refresh_display();
}

void mapedit_begin_session(int start)
{
    mapedit_session = true;
    mapedit_set_on(true);
    if (start == 2) {
        mapedit_open_map(map_get_index_number());
    } else if (start == 0 || !mapedit_open_next_own_map()) {
        // An empty map, the player in its middle, floors ready to paint.
        mapedit_new_map();
    }
    mapedit_show_brush();
}

void mapedit_end_session()
{
    mapedit_session = false;
    mapedit_on = false;
    mapedit_last = NULL;
    mapedit_undo_clear();
    mapedit_selection.clear();
    mapedit_panel_close();
    mapedit_back_close();
    // The maps' play-test state (MAPS\*.SAV) must not reach the next real game.
    MapDirErase("MAPS\\", "SAV");
}

// ---- What the editor shows on the map ----

// A label, clipped to the part of the screen being redrawn: shadow first, then the text.
static void mapedit_label(unsigned char* buf, int pitch, Rect* rect, int x, int y, const char* text, int color)
{
    int width = text_width(text) + 2;
    int height = text_height() + 2;
    if (width <= 2 || x + width < rect->ulx || x > rect->lrx || y + height < rect->uly || y > rect->lry) {
        return;
    }
    std::vector<unsigned char> temp(width * height, 0);
    text_to_buf(temp.data() + width + 1, text, width, width, colorTable[1]);
    for (unsigned char& p : temp) {
        p = p != 0 ? 1 : 0;
    }
    std::vector<unsigned char> shape(width * height, 0);
    text_to_buf(shape.data(), text, width, width, color);
    for (int row = 0; row < height; row++) {
        int sy = y + row;
        if (sy < rect->uly || sy > rect->lry) {
            continue;
        }
        for (int column = 0; column < width; column++) {
            int sx = x + column;
            if (sx < rect->ulx || sx > rect->lrx) {
                continue;
            }
            unsigned char p = shape[row * width + column];
            if (p != 0) {
                buf[pitch * sy + sx] = p;
            } else if (temp[row * width + column] != 0) {
                buf[pitch * sy + sx] = colorTable[0];
            }
        }
    }
}

static void mapedit_mark_tile(unsigned char* buf, int pitch, Rect* rect, int tile, const char* text, int color)
{
    int x;
    int y;
    if (tile < 0 || tile_coord(tile, &x, &y, map_elevation) != 0) {
        return;
    }
    mapedit_label(buf, pitch, rect, x + 16 - text_width(text) / 2, y + 2, text, color);
}

void mapedit_draw_markers(unsigned char* buf, int pitch, Rect* rect)
{
    if (!mapedit_on) {
        return;
    }
    int oldFont = text_curr();
    text_font(101);
    int green = colorTable[992];
    int red = colorTable[31744];
    int yellow = colorTable[32747];
    int cyan = colorTable[1023];
    // One label per run of exit hexes going to the same place (a map edge has dozens of them).
    std::vector<std::pair<int, int>> labelledExits; // tile, destination
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        if (o->tile < 0) {
            continue;
        }
        int type = FID_TYPE(o->fid);
        int number = o->pid & 0xFFFFFF;
        if (type == OBJ_TYPE_MISC && o->pid >= 0x5000010 && o->pid <= 0x5000017) {
            bool nearLabel = false;
            for (const auto& labelled : labelledExits) {
                if (labelled.second == o->data.misc.map && tile_dist(labelled.first, o->tile) <= 10) {
                    nearLabel = true;
                    break;
                }
            }
            if (nearLabel) {
                continue;
            }
            labelledExits.push_back(std::make_pair(o->tile, o->data.misc.map));
            char text[40];
            if (o->data.misc.map == -2 || o->data.misc.map == -1) {
                snprintf(text, sizeof(text), "EXIT>WORLD");
            } else if (o->data.misc.map > MAP_OWN_BASE && o->data.misc.map < MAP_OWN_BASE + 100) {
                snprintf(text, sizeof(text), "EXIT>MYMAP%02d", o->data.misc.map - MAP_OWN_BASE);
            } else {
                snprintf(text, sizeof(text), "EXIT>%d", o->data.misc.map);
            }
            mapedit_mark_tile(buf, pitch, rect, o->tile, text, green);
        } else if ((type == OBJ_TYPE_WALL && (number == 621 || number == 622)) || (type == OBJ_TYPE_SCENERY && (number == 67 || number == 344))) {
            mapedit_mark_tile(buf, pitch, rect, o->tile, "x", red);
        } else if (type == OBJ_TYPE_CRITTER && o != obj_dude) {
            const char* file = npcs_file_of(o);
            if (file != NULL) {
                mapedit_mark_tile(buf, pitch, rect, o->tile, strcmp(file, "-") == 0 ? (critter_is_dead(o) ? "body" : "lying") : file, yellow);
            }
        }
    }
    MapcfgMarker markers[64];
    int count = mapcfg_markers(markers, 64);
    for (int index = 0; index < count; index++) {
        if (markers[index].elevation == map_elevation) {
            mapedit_mark_tile(buf, pitch, rect, markers[index].tile, markers[index].label, cyan);
        }
    }
    for (Object* o : mapedit_selection) {
        if (obj_is_alive(o) && o->tile >= 0) {
            mapedit_mark_tile(buf, pitch, rect, o->tile, "+", yellow);
        }
    }
    if (map_is_own() && obj_dude != NULL) {
        mapedit_mark_tile(buf, pitch, rect, obj_dude->tile, "START", yellow);
    }
    text_font(oldFont);
}

// ---- The mouse on the map ----

// A left click does what the tool says; dragging with PLACE puts a row (one per hex) or paints floors, with MOVE
// carries an object, with SELECT draws the box. A right click erases. Clicks on the panel and the interface bar
// are left to them; plain moves to the game (the hex cursor).
static int mapedit_paint_tile = -1;
static int mapedit_box_start = -1;
static int mapedit_box_x = 0;
static int mapedit_box_y = 0;
static Object* mapedit_moving = NULL;

static bool mapedit_handle_mouse()
{
    int x;
    int y;
    mouse_get_position(&x, &y);
    int buttons = mouse_get_buttons();

    // The editor keeps its own "pressed": the press itself often does not reach it (the game's input takes it),
    // only the held button or the release does. Whichever comes first starts the click; a quick click arrives
    // as a release alone. (This was why clicking felt slow: a click only counted when the button was held.)
    static bool leftPressed = false;
    static bool rightPressed = false;
    // Held = DOWN (the press, and again every repeat time) or REPEAT (every frame while held).
    bool leftDown = (buttons & (MOUSE_EVENT_LEFT_BUTTON_DOWN | MOUSE_EVENT_LEFT_BUTTON_REPEAT)) != 0;
    bool leftUp = (buttons & MOUSE_EVENT_LEFT_BUTTON_UP) != 0;
    // The release is only there for one frame and can be missed too: a button no longer held ends the drag.
    if (leftPressed && !leftDown) {
        leftUp = true;
    }
    if (win_get_top_win(x, y) != display_win && !(leftPressed && leftUp)) {
        return false;
    }
    int tile = tile_num(x, y, map_elevation);
    bool ctrl = keys[SDL_SCANCODE_LCTRL] != KEY_STATE_UP || keys[SDL_SCANCODE_RCTRL] != KEY_STATE_UP;
    bool rightDown = (buttons & MOUSE_EVENT_RIGHT_BUTTON_DOWN) != 0;
    bool rightUp = (buttons & MOUSE_EVENT_RIGHT_BUTTON_UP) != 0;

    if (rightDown || rightUp) {
        if (!rightPressed) {
            mapedit_remove();
        }
        rightPressed = rightDown;
        return true;
    }

    bool alt = keys[SDL_SCANCODE_LALT] != KEY_STATE_UP || keys[SDL_SCANCODE_RALT] != KEY_STATE_UP;
    bool shift = keys[SDL_SCANCODE_LSHIFT] != KEY_STATE_UP || keys[SDL_SCANCODE_RSHIFT] != KEY_STATE_UP;
    if (leftDown || (leftUp && !leftPressed)) {
        bool first = !leftPressed;
        leftPressed = true;
        if (first && alt) {
            // Alt+click: the hex's number (for a character's "patrol = ..." route).
            char text[120];
            snprintf(text, sizeof(text), "Editor: hex %d (for patrol = ... in a character's file).", tile);
            mapedit_say(text);
        } else if (first && shift && mapedit_tool == TOOL_NPC) {
            mapedit_npc_pose();
        } else if (first) {
            switch (mapedit_tool) {
            case TOOL_PLACE:
                if (shift && mapedit_type == OBJ_TYPE_TILE) {
                    // Shift+drag a floor: a box, painted whole when the button comes up.
                    mapedit_floor_box_start = 1;
                    mapedit_floor_box_x = x;
                    mapedit_floor_box_y = y;
                    mapedit_say("Editor: drag the box and let go - the whole box gets the floor.");
                    break;
                }
                mapedit_undo_begin(); // the whole drag is one action (ended on release)
                mapedit_drag_group = true;
                mapedit_place();
                mapedit_paint_tile = tile;
                break;
            case TOOL_ERASE:
                mapedit_undo_begin();
                mapedit_drag_group = true;
                mapedit_remove();
                mapedit_paint_tile = tile;
                break;
            case TOOL_MOVE:
                mapedit_moving = mapedit_object_under_mouse();
                break;
            case TOOL_TURN:
                mapedit_turn();
                break;
            case TOOL_SELECT:
                mapedit_box_start = tile;
                mapedit_box_x = x;
                mapedit_box_y = y;
                break;
            case TOOL_START:
                mapedit_set_start();
                break;
            case TOOL_EXIT:
                mapedit_set_exit();
                break;
            case TOOL_ROPE:
                mapcfg_editor_rope(mapedit_object_under_mouse());
                tile_refresh_display();
                break;
            case TOOL_FIND:
                mapcfg_editor_discover(mapedit_object_under_mouse());
                tile_refresh_display();
                break;
            case TOOL_NPC:
                mapedit_npc(ctrl);
                break;
            }
        } else if (tile != -1 && tile != mapedit_paint_tile && mapedit_paint_tile != -1) {
            // Dragging: a row of objects (not sets), floor painting, erasing along.
            if (mapedit_tool == TOOL_PLACE && mapedit_type != -1 && mapedit_floor_box_start < 0) {
                mapedit_place();
                mapedit_paint_tile = tile;
            } else if (mapedit_tool == TOOL_ERASE) {
                mapedit_remove();
                mapedit_paint_tile = tile;
            }
        }
        if (!leftUp) {
            return true;
        }
    }
    if (leftUp) {
        leftPressed = false;
        if (mapedit_floor_box_start >= 0) {
            mapedit_paint_floor_box(mapedit_floor_box_x, mapedit_floor_box_y, false);
            mapedit_floor_box_start = -1;
        }
        if (mapedit_drag_group) {
            mapedit_drag_group = false;
            mapedit_undo_end();
        }
        if (mapedit_moving != NULL && tile != -1 && tile != mapedit_moving->tile) {
            Rect rect;
            int fromTile = mapedit_moving->tile;
            obj_move_to_tile(mapedit_moving, tile, map_elevation, &rect);
            mapedit_undo_record_object(UNDO_MOVED, mapedit_moving, fromTile);
            tile_refresh_display();
            mapedit_last = mapedit_moving;
        }
        if (mapedit_tool == TOOL_SELECT && mapedit_box_start != -1) {
            mapedit_select_box(mapedit_box_x, mapedit_box_y, x, y);
        }
        mapedit_moving = NULL;
        mapedit_paint_tile = -1;
        mapedit_box_start = -1;
        return true;
    }
    return false;
}

static void mapedit_pick_view(int view)
{
    mapedit_view = view;
    if (mapedit_view_types[view] != -1) {
        mapedit_type = mapedit_view_types[view];
    }
    mapedit_refresh_list(false);
}

static void mapedit_button(int button)
{
    if (button <= BUTTON_NPC) {
        mapedit_tool = button;
        mapedit_say(mapedit_button_help[button]);
        mapedit_panel_draw();
        return;
    }
    switch (button) {
    case BUTTON_FAV:
        mapedit_toggle_fav();
        break;
    case BUTTON_SET:
        mapedit_save_set();
        break;
    case BUTTON_HELP:
        main_menu_help_open(7);
        tile_refresh_display();
        break;
    case BUTTON_BRUSH:
        if (keys[SDL_SCANCODE_LSHIFT] != KEY_STATE_UP || keys[SDL_SCANCODE_RSHIFT] != KEY_STATE_UP) {
            mapedit_brush_mix = !mapedit_brush_mix;
            mapedit_say(mapedit_brush_mix ? "Editor: MIX on - the brush paints random pictures of the picked floor's family."
                                          : "Editor: MIX off - the brush paints the picked picture.");
        } else {
            mapedit_brush = mapedit_brush == 1 ? 3 : (mapedit_brush == 3 ? 5 : (mapedit_brush == 5 ? 9 : 1));
        }
        break;
    case BUTTON_FILL:
        mapedit_fill_floor();
        break;
    case BUTTON_UNDO:
        mapedit_undo_last();
        break;
    case BUTTON_DELETE:
        mapedit_delete_selection();
        break;
    case BUTTON_LIGHT:
        mapcfg_editor_light();
        break;
    case BUTTON_MUSIC:
        if (mapcfg_editor_music_next() != NULL || map_is_own()) {
            PlayCityMapMusic();
        }
        break;
    case BUTTON_MAPS:
        mapedit_maps_window();
        break;
    case BUTTON_NEW:
        mapedit_new_map();
        break;
    case BUTTON_SAVE:
        mapedit_save();
        break;
    case BUTTON_PLAY:
        mapedit_set_on(false);
        return;
    case BUTTON_WORLD:
        if (!map_is_own()) {
            mapedit_revert_to_original();
            break;
        }
        // Ctrl+WORLD: off the world map again.
        if (keys[SDL_SCANCODE_LCTRL] != KEY_STATE_UP || keys[SDL_SCANCODE_RCTRL] != KEY_STATE_UP) {
            if (!map_is_own()) {
                mapedit_say("Editor: only maps of your own are on the world map.");
            } else if (places_remove(map_data.name)) {
                mapedit_say("Editor: this map is off the world map now (WORLD puts it back).");
            } else {
                mapedit_say("Editor: this map is not on the world map.");
            }
        } else {
            mapedit_put_on_world_map();
        }
        break;
    case BUTTON_ROOF:
        mapedit_roof = !mapedit_roof;
        mapedit_say(mapedit_roof ? "Editor: ROOF: the floor pictures now paint the roof (ROOF again: floors)." : "Editor: floors again.");
        break;
    }
    mapedit_panel_draw();
}

void mapedit_test_pick_floor(int index, bool mix)
{
    mapedit_type = OBJ_TYPE_TILE;
    mapedit_index[OBJ_TYPE_TILE] = index;
    mapedit_tool = TOOL_PLACE;
    mapedit_brush_mix = mix;
    mapedit_show_brush();
}

bool mapedit_handle_key(int eventCode)
{
    if (eventCode == KEY_CTRL_E || eventCode == MAPEDIT_BACK_EVENT) {
        // Only in the editor's own session (main menu, MAP EDITOR); off there = play-test the map.
        if (!mapedit_session) {
            mapedit_say("The map editor opens from the main menu (MAP EDITOR).");
            return true;
        }
        mapedit_set_on(!mapedit_on);
        return true;
    }
    if (!mapedit_on) {
        return false;
    }

    // F1: the editor's help (HELP > MAP EDITOR).
    if (eventCode == KEY_F1) {
        main_menu_help_open(7);
        tile_refresh_display();
        return true;
    }

    // The mouse wheel over the panel turns its pages (1620 floor pictures were 135 clicks on NEXT).
    if ((mouse_get_buttons() & MOUSE_EVENT_WHEEL) != 0) {
        int wheelX;
        int wheelY;
        mouseGetWheel(&wheelX, &wheelY);
        int mx;
        int my;
        mouse_get_position(&mx, &my);
        if (wheelY != 0 && win_get_top_win(mx, my) != display_win) {
            int page = std::max(mapedit_panel_cells, 1);
            if (wheelY > 0) {
                mapedit_first = std::max(0, mapedit_first - page);
            } else if (mapedit_first + page < (int)mapedit_entries.size()) {
                mapedit_first += page;
            }
            mapedit_panel_draw();
            return true;
        }
    }

    // -1 (nothing happened) too: a drag whose release was missed still has to end.
    if (eventCode == -2 || eventCode == -1) {
        return mapedit_handle_mouse();
    }

    if (eventCode >= MAPEDIT_TAB_EVENT && eventCode < MAPEDIT_TAB_EVENT + VIEW_COUNT) {
        mapedit_pick_view(eventCode - MAPEDIT_TAB_EVENT);
        return true;
    }

    if (eventCode >= MAPEDIT_CELL_EVENT && eventCode < MAPEDIT_CELL_EVENT + mapedit_panel_cells) {
        size_t index = mapedit_first + eventCode - MAPEDIT_CELL_EVENT;
        if (index < mapedit_entries.size()) {
            const MapeditEntry& entry = mapedit_entries[index];
            if (entry.type == -1) {
                mapedit_type = -1;
                mapedit_set_picked = entry.set;
            } else {
                mapedit_type = entry.type;
                mapedit_index[entry.type] = entry.index;
            }
            // Picking something to put down: the PLACE tool.
            mapedit_tool = TOOL_PLACE;
            mapedit_show_brush();
        }
        return true;
    }

    if (eventCode >= MAPEDIT_CELL_HOVER_EVENT && eventCode <= MAPEDIT_CELL_HOVER_EVENT + 0x80) {
        size_t index = mapedit_first + eventCode - MAPEDIT_CELL_HOVER_EVENT;
        mapedit_help.clear();
        if (eventCode != MAPEDIT_CELL_HOVER_EVENT + 0x80 && index < mapedit_entries.size()) {
            const MapeditEntry& entry = mapedit_entries[index];
            static const char* const kinds[] = { "item", "critter", "scenery", "wall", "floor", "misc" };
            if (entry.type == -1) {
                mapedit_help = "set " + entry.set;
            } else {
                char number[48];
                snprintf(number, sizeof(number), "%s %d: ", entry.type >= 0 && entry.type < 6 ? kinds[entry.type] : "", entry.index);
                mapedit_help = number + mapedit_name_of(entry.type, entry.index);
            }
        }
        mapedit_panel_draw();
        return true;
    }

    if (eventCode >= MAPEDIT_HOVER_EVENT && eventCode <= MAPEDIT_HOVER_EVENT + BUTTON_COUNT + 1) {
        int button = eventCode - MAPEDIT_HOVER_EVENT;
        if (button < BUTTON_COUNT) {
            mapedit_help = mapedit_button_help[button];
        } else if (button == BUTTON_PAGE) {
            mapedit_help = mapedit_button_page == 0
                ? "MORE: the other tools - start point, exits, ropes, finds, favourites, sets, delete, light, music, roofs."
                : "BACK: the everyday tools.";
        } else {
            mapedit_help = "";
        }
        mapedit_panel_draw();
        return true;
    }

    if (eventCode == MAPEDIT_BUTTON_EVENT + BUTTON_PAGE) {
        // The other page of buttons: registered anew.
        mapedit_button_page = 1 - mapedit_button_page;
        mapedit_help.clear();
        mapedit_panel_close();
        mapedit_panel_open();
        return true;
    }

    if (eventCode >= MAPEDIT_BUTTON_EVENT && eventCode < MAPEDIT_BUTTON_EVENT + BUTTON_COUNT) {
        mapedit_button(eventCode - MAPEDIT_BUTTON_EVENT);
        return true;
    }

    switch (eventCode) {
    case MAPEDIT_CATEGORY_EVENT:
        if (mapedit_category_applies()) {
            mapedit_category = (mapedit_category + 1) % mapedit_category_count;
            mapedit_refresh_list(false);
        }
        return true;
    case MAPEDIT_FIND_EVENT:
        mapedit_search.clear();
        mapedit_refresh_list(false);
        return true;
    case MAPEDIT_PAGE_UP_EVENT:
    case KEY_PAGE_UP:
        mapedit_first = std::max(0, mapedit_first - std::max(mapedit_panel_cells, 1));
        mapedit_panel_draw();
        return true;
    case MAPEDIT_PAGE_DOWN_EVENT:
    case KEY_PAGE_DOWN:
        if (mapedit_first + mapedit_panel_cells < (int)mapedit_entries.size()) {
            mapedit_first += mapedit_panel_cells;
        }
        mapedit_panel_draw();
        return true;
    case KEY_BACKSPACE:
        if (!mapedit_search.empty()) {
            mapedit_search.pop_back();
            mapedit_refresh_list(false);
        }
        return true;
    case KEY_ESCAPE:
        if (!mapedit_search.empty()) {
            mapedit_search.clear();
            mapedit_refresh_list(false);
            return true;
        }
        if (!mapedit_selection.empty()) {
            mapedit_selection.clear();
            tile_refresh_display();
            return true;
        }
        return false;
    case KEY_CTRL_Z:
        mapedit_undo_last();
        return true;
    case KEY_CTRL_Y:
        mapedit_undo_last(true);
        return true;
    case KEY_TAB:
        mapedit_overview();
        return true;
    case KEY_CTRL_C:
        mapedit_copy_selection(false);
        return true;
    case KEY_CTRL_X:
        mapedit_copy_selection(true);
        return true;
    case KEY_CTRL_V:
        mapedit_paste();
        return true;
    case KEY_CTRL_R:
        mapedit_turn_selection();
        return true;
    case KEY_DELETE:
        if (!mapedit_selection.empty()) {
            mapedit_delete_selection();
        } else {
            mapedit_remove();
        }
        return true;
    case KEY_CTRL_S:
        mapedit_save();
        return true;
    }

    // Letters and digits: FIND.
    if (eventCode >= 32 && eventCode < 127 && mapedit_search.size() < 24) {
        mapedit_search += (char)eventCode;
        mapedit_refresh_list(false);
        return true;
    }
    return false;
}

// For build scripts (autotest): the walls and scenery whose hexes lie in the box become the set `name`; a set is
// placed with its corner on `tile`.
int mapedit_set_from_box(const char* name, int x0, int y0, int x1, int y1)
{
    mapedit_selection.clear();
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        int type = FID_TYPE(o->fid);
        if (o->tile < 0 || (type != OBJ_TYPE_WALL && type != OBJ_TYPE_SCENERY)) {
            continue;
        }
        int x = o->tile % 200;
        int y = o->tile / 200;
        if (x >= x0 && x <= x1 && y >= y0 && y <= y1) {
            mapedit_selection.push_back(o);
        }
    }
    std::sort(mapedit_selection.begin(), mapedit_selection.end());
    mapedit_selection.erase(std::unique(mapedit_selection.begin(), mapedit_selection.end()), mapedit_selection.end());
    mapedit_search = name;
    mapedit_save_set();
    mapedit_search.clear();
    int count = (int)mapedit_selection.size();
    mapedit_selection.clear();
    return count;
}

void mapedit_place_set_at(const char* name, int tile)
{
    mapedit_set_picked = name;
    mapedit_place_set(tile);
}

} // namespace fallout
