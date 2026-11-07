#include "game/mapedit.h"
#include "game/mapcfg.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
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
static const char* const mapedit_view_labels[VIEW_COUNT] = { "FLOOR", "WALL", "SCEN", "ITEM", "CRIT", "MISC", "SETS", "FAVS" };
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
static int mapedit_brush = 1; // floor brush: 1, 3 or 5 squares across
static Object* mapedit_last = NULL;
static std::string mapedit_search;
static std::string mapedit_help;

// The floor kind paints roofs instead while this is on (the FLOOR tab clicked again).
static bool mapedit_roof = false;

// Undo: the objects placed most recently, newest last; removed ones become NULL.
#define MAPEDIT_UNDO_SIZE 256
static Object* mapedit_undo[MAPEDIT_UNDO_SIZE];
static int mapedit_undo_count = 0;

// SELECT: the objects in the box dragged last.
static std::vector<Object*> mapedit_selection;

static void mapedit_undo_push(Object* object)
{
    if (mapedit_undo_count == MAPEDIT_UNDO_SIZE) {
        memmove(mapedit_undo, mapedit_undo + 1, sizeof(mapedit_undo[0]) * (MAPEDIT_UNDO_SIZE - 1));
        mapedit_undo_count--;
    }
    mapedit_undo[mapedit_undo_count++] = object;
}

static void mapedit_undo_forget(Object* object)
{
    for (int index = 0; index < mapedit_undo_count; index++) {
        if (mapedit_undo[index] == object) {
            mapedit_undo[index] = NULL;
        }
    }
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
    int type = mapedit_view_types[mapedit_view];
    int count = mapedit_count_of(type);
    for (int index = 1; index <= count; index++) {
        if (!want.empty() && mapedit_lower(mapedit_name_of(type, index)).find(want) == std::string::npos) {
            continue;
        }
        MapeditEntry entry;
        entry.type = type;
        entry.index = index;
        mapedit_entries.push_back(entry);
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
#define MAPEDIT_FIND_Y 20
#define MAPEDIT_INFO_Y 38
#define MAPEDIT_GRID_Y 66
#define MAPEDIT_CELL_WIDTH 70
#define MAPEDIT_CELL_HEIGHT 58
#define MAPEDIT_CELL_GAP 2
#define MAPEDIT_CELL_COLUMNS 3
#define MAPEDIT_MAX_CELLS 48
#define MAPEDIT_BUTTON_HEIGHT 17
#define MAPEDIT_BUTTON_ROWS 4
#define MAPEDIT_BUTTON_COLUMNS 6

#define MAPEDIT_CELL_EVENT 0x6000
#define MAPEDIT_TAB_EVENT 0x6100
#define MAPEDIT_BUTTON_EVENT 0x6200
#define MAPEDIT_HOVER_EVENT 0x6300
#define MAPEDIT_FIND_EVENT 0x6400
#define MAPEDIT_PAGE_UP_EVENT 0x6401
#define MAPEDIT_PAGE_DOWN_EVENT 0x6402
#define MAPEDIT_BACK_EVENT 0x6403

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
    BUTTON_COUNT,
};

static const char* const mapedit_button_labels[BUTTON_COUNT] = {
    "PLACE", "ERASE", "MOVE", "TURN", "SELECT", "START",
    "EXIT", "ROPE", "FIND", "NPC", "FAV+", "SET+",
    "BRUSH", "FILL", "UNDO", "DEL", "LIGHT", "MUSIC",
    "MAPS", "NEW", "SAVE", "PLAY", "WORLD", "ROOF",
};

static const char* const mapedit_button_help[BUTTON_COUNT] = {
    "PLACE: a click puts the picked object on the map; dragging puts a row. Floors: paint (see BRUSH).",
    "ERASE: a click takes away the object under the mouse (a right click always does). Floors: clears.",
    "MOVE: drag an object to another spot.",
    "TURN: a click turns the object (not every picture has other directions).",
    "SELECT: drag a box over the map; then SET+ keeps those objects as a set, DEL removes them.",
    "START: a click sets where the player starts on this map.",
    "EXIT: a click on an exit grid (MISC tab) changes where it leads: the world map or one of your maps.",
    "ROPE: on a Hole: it needs ropes to climb down (click again: more). On a Rope (911): the way up.",
    "FIND: a click on an object: the player gets experience for finding it (click again: more).",
    "NPC: click a character: one of yours (next file of EDITOR\\NPC). Ctrl+click: new file. Shift+click: lying, then dead. Alt+click: hex number.",
    "FAV+: the picked object goes into the FAVS tab (again: out of it).",
    "SET+: the selection (SELECT) is kept as a set, named by the FIND text (e.g. TENT) - in the SETS tab.",
    "BRUSH: how many floor squares a click paints: 1, 3x3 or 5x5.",
    "FILL: the whole map gets the picked floor (or roof).",
    "UNDO: takes back the newest object placed (also Ctrl+Z).",
    "DEL: removes the selected objects (SELECT first).",
    "LIGHT: how dark this map is: 100, 60, 40, 25 (night), 12, 5 percent. Dark caves need flares.",
    "MUSIC: the next music track for this map.",
    "MAPS: open one of your maps, or one of the game's.",
    "NEW: a new empty map of your own.",
    "SAVE: saves the map (also Ctrl+S).",
    "PLAY: play-test the map (the world runs); the EDIT button brings the editor back.",
    "WORLD: put this map on the world map: travel there and click your party marker.",
    "ROOF: floors or roofs: the FLOOR tab's pictures paint the roof while this is on (yellow). Click again: floors.",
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

    // The tabs.
    int tabWidth = (MAPEDIT_PANEL_WIDTH - 4) / VIEW_COUNT;
    for (int view = 0; view < VIEW_COUNT; view++) {
        int tabX = 2 + view * tabWidth;
        bool picked = view == mapedit_view;
        if (picked) {
            draw_box(buf, pitch, tabX, MAPEDIT_TAB_Y, tabX + tabWidth - 2, MAPEDIT_TAB_Y + MAPEDIT_TAB_HEIGHT - 1, green);
        }
        std::string label = mapedit_fit(mapedit_view_labels[view], tabWidth - 3);
        text_to_buf(buf + pitch * (MAPEDIT_TAB_Y + 4) + tabX + (tabWidth - text_width(label.c_str())) / 2, label.c_str(), tabWidth, pitch,
            picked ? green : grey);
    }

    // FIND.
    draw_box(buf, pitch, 2, MAPEDIT_FIND_Y, MAPEDIT_PANEL_WIDTH - 3, MAPEDIT_FIND_Y + 15, grey);
    std::string find = "FIND: " + mapedit_search + "_";
    if (mapedit_search.empty()) {
        find = "FIND: type to search (tent, rock, combat...)";
    }
    text_to_buf(buf + pitch * (MAPEDIT_FIND_Y + 4) + 5, mapedit_fit(find, MAPEDIT_PANEL_WIDTH - 12).c_str(), MAPEDIT_PANEL_WIDTH - 10, pitch,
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
    text_to_buf(buf + pitch * (pageY + 2) + (MAPEDIT_PANEL_WIDTH - text_width(page)) / 2, page, MAPEDIT_PANEL_WIDTH, pitch, grey);
    draw_box(buf, pitch, 2, pageY, 40, pageY + 12, grey);
    text_to_buf(buf + pitch * (pageY + 2) + 10, "PREV", 30, pitch, green);
    draw_box(buf, pitch, MAPEDIT_PANEL_WIDTH - 41, pageY, MAPEDIT_PANEL_WIDTH - 3, pageY + 12, grey);
    text_to_buf(buf + pitch * (pageY + 2) + MAPEDIT_PANEL_WIDTH - 33, "NEXT", 30, pitch, green);

    // The buttons; the tool in use and the brush stand out.
    for (int button = 0; button < BUTTON_COUNT; button++) {
        int x;
        int y;
        int width;
        mapedit_button_rect(button, &x, &y, &width);
        bool active = (button <= BUTTON_NPC && button == mapedit_tool) || (button == BUTTON_ROOF && mapedit_roof);
        draw_box(buf, pitch, x, y, x + width - 1, y + MAPEDIT_BUTTON_HEIGHT - 1, active ? yellow : grey);
        std::string label = mapedit_button_labels[button];
        if (button == BUTTON_BRUSH) {
            char text[16];
            snprintf(text, sizeof(text), "BRUSH %d", mapedit_brush);
            label = text;
        }
        label = mapedit_fit(label, width - 2);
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
        win_register_button(mapedit_panel, x, y, MAPEDIT_CELL_WIDTH, MAPEDIT_CELL_HEIGHT, -1, -1, -1, MAPEDIT_CELL_EVENT + cell, NULL, NULL, NULL, 0);
    }
    int tabWidth = (MAPEDIT_PANEL_WIDTH - 4) / VIEW_COUNT;
    for (int view = 0; view < VIEW_COUNT; view++) {
        win_register_button(mapedit_panel, 2 + view * tabWidth, MAPEDIT_TAB_Y, tabWidth - 1, MAPEDIT_TAB_HEIGHT, -1, -1, -1, MAPEDIT_TAB_EVENT + view,
            NULL, NULL, NULL, 0);
    }
    win_register_button(mapedit_panel, 2, MAPEDIT_FIND_Y, MAPEDIT_PANEL_WIDTH - 4, 16, -1, -1, -1, MAPEDIT_FIND_EVENT, NULL, NULL, NULL, 0);
    int pageY = mapedit_buttons_y - 14;
    win_register_button(mapedit_panel, 2, pageY, 39, 13, -1, -1, -1, MAPEDIT_PAGE_UP_EVENT, NULL, NULL, NULL, 0);
    win_register_button(mapedit_panel, MAPEDIT_PANEL_WIDTH - 41, pageY, 39, 13, -1, -1, -1, MAPEDIT_PAGE_DOWN_EVENT, NULL, NULL, NULL, 0);
    for (int button = 0; button < BUTTON_COUNT; button++) {
        int x;
        int y;
        int width;
        mapedit_button_rect(button, &x, &y, &width);
        win_register_button(mapedit_panel, x, y, width, MAPEDIT_BUTTON_HEIGHT, MAPEDIT_HOVER_EVENT + button, MAPEDIT_HOVER_EVENT + BUTTON_COUNT, -1,
            MAPEDIT_BUTTON_EVENT + button, NULL, NULL, NULL, 0);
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
    text_to_buf(buf + 70 * 6 + (70 - text_width("EDIT MAP")) / 2, "EDIT MAP", 70, 70, colorTable[32747]);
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

// Floors (or roofs): the picked picture -- or the blank one (1) to clear -- on the squares under the mouse
// (a square is 2x2 hexes; the brush paints 1, 3x3 or 5x5 of them). A square's low 16 bits are its floor, the
// high 16 its roof.
static void mapedit_paint_floor(bool clear)
{
    int x;
    int y;
    mouse_get_position(&x, &y);
    int squareTile = mapedit_roof ? square_num_roof(x, y, map_elevation) : square_num(x, y, map_elevation);
    if (squareTile < 0 || squareTile >= SQUARE_GRID_SIZE) {
        return;
    }
    int picture = clear ? 1 : (mapedit_index[OBJ_TYPE_TILE] & 0xFFF);
    int half = mapedit_brush / 2;
    int column = squareTile % 100;
    int row = squareTile / 100;
    for (int dy = -half; dy <= half; dy++) {
        for (int dx = -half; dx <= half; dx++) {
            int c = column + dx;
            int r = row + dy;
            if (c < 0 || c >= 100 || r < 0 || r >= 100) {
                continue;
            }
            int* square = &(square_data[map_elevation].field_0[r * 100 + c]);
            if (mapedit_roof) {
                *square = (*square & ~(0xFFF << 16)) | (picture << 16);
            } else {
                *square = (*square & ~0xFFF) | picture;
            }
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
    int picture = mapedit_index[OBJ_TYPE_TILE] & 0xFFF;
    int* squares = square_data[map_elevation].field_0;
    for (int index = 0; index < SQUARE_GRID_SIZE; index++) {
        if (mapedit_roof) {
            squares[index] = (squares[index] & ~(0xFFF << 16)) | (picture << 16);
        } else {
            squares[index] = (squares[index] & ~0xFFF) | picture;
        }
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
    mapedit_undo_push(object);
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
    char text[120];
    snprintf(text, sizeof(text), "Editor: set %s placed (%d objects). UNDO takes them back one by one.", mapedit_set_picked.c_str(), placed);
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

static void mapedit_undo_last()
{
    while (mapedit_undo_count > 0) {
        Object* object = mapedit_undo[--mapedit_undo_count];
        if (object != NULL) {
            mapedit_erase(object);
            return;
        }
    }
    mapedit_say("Editor: nothing to undo (UNDO takes back placed objects, not floors).");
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
    obj_inc_rotation(object, &rect);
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
    mapedit_undo_count = 0;
    mapedit_selection.clear();
    mapedit_refreeze();
    char text[200];
    snprintf(text, sizeof(text), placed
            ? "Editor: %s is on the world map now (DATA\\EDITOR\\PLACES.TXT: rename it there). Exits set to the world map lead back to it."
            : "Editor: %s was not placed (the party marker was not clicked on an empty spot).",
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
    if (fresh) {
        const char* path = npcs_editor_new(critter);
        if (path == NULL) {
            mapedit_say("Editor: could not write a new NPC file.");
            return;
        }
        snprintf(text, sizeof(text), "Editor: new character DATA\\%s -- write its name, looks and lines there in Notepad, then click it again to dress it.", path);
    } else {
        const char* file = npcs_editor_cycle(critter);
        if (file == NULL) {
            snprintf(text, sizeof(text), "Editor: this character is an ordinary one again. Click again: the first of your NPC files.");
        } else {
            snprintf(text, sizeof(text), "Editor: this is your character %s now (DATA\\EDITOR\\NPC\\%s.TXT). Click again: the next file.", file, file);
        }
    }
    display_print(text);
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
    for (Object* o : gone) {
        if (obj_is_alive(o)) {
            mapedit_erase(o);
        }
    }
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
    snprintf(text, sizeof(text), rc == 0 ? "Editor: saved DATA\\%s" : "Editor: could not save DATA\\%s", path.c_str());
    display_print(text);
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
        snprintf(name, sizeof(name), "MYMAP%02d.MAP", number);
        DB_FILE* stream = db_fopen(mapedit_editor_file(name).c_str(), "rb");
        if (stream == NULL) {
            break;
        }
        db_fclose(stream);
    }
    if (number == 100) {
        mapedit_say("Editor: there are already 99 maps of your own.");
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
    mapedit_undo_count = 0;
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
    mapedit_undo_count = 0;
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
    mapedit_undo_count = 0;
    mapedit_selection.clear();
    mapedit_refreeze();
    char text[120];
    snprintf(text, sizeof(text), "Editor: game map %s (%s).", name, edited ? "your copy" : "original");
    display_print(text);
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
        mapedit_say("Editor: pick a tab and a picture, then click the map (the tool buttons say what a click does: hover them). Right click erases. Type to FIND.");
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
    mapedit_undo_count = 0;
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
    for (Object* o = obj_find_first_at(map_elevation); o != NULL; o = obj_find_next_at()) {
        if (o->tile < 0) {
            continue;
        }
        int type = FID_TYPE(o->fid);
        int number = o->pid & 0xFFFFFF;
        if (type == OBJ_TYPE_MISC && o->pid >= 0x5000010 && o->pid <= 0x5000017) {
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
                mapedit_place();
                mapedit_paint_tile = tile;
                break;
            case TOOL_ERASE:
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
            if (mapedit_tool == TOOL_PLACE && mapedit_type != -1) {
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
        if (mapedit_moving != NULL && tile != -1) {
            Rect rect;
            obj_move_to_tile(mapedit_moving, tile, map_elevation, &rect);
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
    case BUTTON_BRUSH:
        mapedit_brush = mapedit_brush == 1 ? 3 : (mapedit_brush == 3 ? 5 : 1);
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
        mapedit_put_on_world_map();
        break;
    case BUTTON_ROOF:
        mapedit_roof = !mapedit_roof;
        mapedit_say(mapedit_roof ? "Editor: ROOF: the floor pictures now paint the roof (ROOF again: floors)." : "Editor: floors again.");
        break;
    }
    mapedit_panel_draw();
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

    if (eventCode >= MAPEDIT_HOVER_EVENT && eventCode <= MAPEDIT_HOVER_EVENT + BUTTON_COUNT) {
        int button = eventCode - MAPEDIT_HOVER_EVENT;
        mapedit_help = button < BUTTON_COUNT ? mapedit_button_help[button] : "";
        mapedit_panel_draw();
        return true;
    }

    if (eventCode >= MAPEDIT_BUTTON_EVENT && eventCode < MAPEDIT_BUTTON_EVENT + BUTTON_COUNT) {
        mapedit_button(eventCode - MAPEDIT_BUTTON_EVENT);
        return true;
    }

    switch (eventCode) {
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
