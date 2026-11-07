#include "game/clues.h"

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "game/game.h"
#include "game/game_vars.h"
#include "game/gconfig.h"
#include "game/pipboy.h"
#include "platform_compat.h"
#include "plib/db/db.h"
#include "plib/gnw/debug.h"

namespace fallout {

typedef struct ClueTopic {
    std::string title;
    std::vector<std::string> lines;
} ClueTopic;

static std::vector<ClueTopic> clue_topics;

static std::string clues_trim(const std::string& text)
{
    size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

void clues_add(const char* topic, const char* text)
{
    std::string title = clues_trim(topic);
    std::string line = clues_trim(text);
    if (title.empty() || line.empty()) {
        return;
    }
    // '|' separates the saved fields.
    for (char& ch : title) {
        ch = ch == '|' ? '/' : ch;
    }
    for (char& ch : line) {
        ch = ch == '|' ? '/' : (ch == '\n' || ch == '\r' ? ' ' : ch);
    }
    for (ClueTopic& existing : clue_topics) {
        if (existing.title == title) {
            for (const std::string& known : existing.lines) {
                if (known == line) {
                    return;
                }
            }
            existing.lines.push_back(line);
            return;
        }
    }
    ClueTopic fresh;
    fresh.title = title;
    fresh.lines.push_back(line);
    clue_topics.push_back(fresh);
}

// "<when>": "quest <location> <n> [>= value]" (a quest line of the Pip-Boy's STATUS: holds once it shows there, or
// once its variable reaches the value), "disk <n>" (holodisk number n is known), "gvar <number> >= <value>".
static bool clues_compare(int current, const char* op, int value)
{
    if (strcmp(op, ">=") == 0) return current >= value;
    if (strcmp(op, "<=") == 0) return current <= value;
    if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0) return current == value;
    if (strcmp(op, ">") == 0) return current > value;
    if (strcmp(op, "<") == 0) return current < value;
    if (strcmp(op, "!=") == 0) return current != value;
    return false;
}

static bool clues_holds(const std::string& when)
{
    char kind[16];
    char op[4];
    int a;
    int b;
    int value;
    if (sscanf(when.c_str(), "%15s", kind) != 1) {
        return false;
    }
    if (strcmp(kind, "disk") == 0) {
        return sscanf(when.c_str(), "%*s %d", &a) == 1 && pipboy_holodisk_known(a);
    }
    if (strcmp(kind, "quest") == 0) {
        int read = sscanf(when.c_str(), "%*s %d %d %3s %d", &a, &b, op, &value);
        int gvar = read >= 2 ? pipboy_quest_gvar(a, b) : 0;
        if (gvar <= 0) {
            return false;
        }
        // As STATUS shows it: the water chip quest is there from the start, whatever its variable says.
        int current = game_get_global_var(gvar);
        if (gvar == GVAR_FIND_WATER_CHIP && current <= 0) {
            current = 1;
        }
        return read == 4 ? clues_compare(current, op, value) : current > 0;
    }
    if (strcmp(kind, "gvar") == 0) {
        int read = sscanf(when.c_str(), "%*s %d %3s %d", &a, op, &value);
        if (read < 1) {
            return false;
        }
        return read == 3 ? clues_compare(game_get_global_var(a), op, value) : game_get_global_var(a) > 0;
    }
    return false;
}

void clues_update()
{
    char* language;
    if (!config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language)) {
        return;
    }
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "TEXT\\%s\\GAME\\CLUES.TXT", language);
    DB_FILE* stream = db_fopen(path, "rt");
    if (stream == NULL) {
        return;
    }
    char line[1024];
    while (db_fgets(line, sizeof(line), stream) != NULL) {
        std::string text = clues_trim(line);
        if (text.empty() || text[0] == '#') {
            continue;
        }
        size_t bar1 = text.find('|');
        size_t bar2 = bar1 == std::string::npos ? std::string::npos : text.find('|', bar1 + 1);
        if (bar2 == std::string::npos) {
            continue;
        }
        if (clues_holds(clues_trim(text.substr(0, bar1)))) {
            clues_add(text.substr(bar1 + 1, bar2 - bar1 - 1).c_str(), text.substr(bar2 + 1).c_str());
        }
    }
    db_fclose(stream);
}

int clues_topic_count()
{
    return static_cast<int>(clue_topics.size());
}

const char* clues_topic(int index)
{
    return index >= 0 && index < clues_topic_count() ? clue_topics[index].title.c_str() : "";
}

int clues_line_count(int topic)
{
    return topic >= 0 && topic < clues_topic_count() ? static_cast<int>(clue_topics[topic].lines.size()) : 0;
}

const char* clues_line(int topic, int index)
{
    if (index < 0 || index >= clues_line_count(topic)) {
        return "";
    }
    return clue_topics[topic].lines[index].c_str();
}

void clues_reset()
{
    clue_topics.clear();
}

void clues_save(FILE* file)
{
    for (const ClueTopic& topic : clue_topics) {
        for (const std::string& line : topic.lines) {
            fprintf(file, "clue %s|%s\n", topic.title.c_str(), line.c_str());
        }
    }
}

bool clues_load_word(const char* word, FILE* file)
{
    if (strcmp(word, "clue") != 0) {
        return false;
    }
    char line[1200];
    if (fgets(line, sizeof(line), file) != NULL) {
        std::string text = clues_trim(line);
        size_t bar = text.find('|');
        if (bar != std::string::npos) {
            clues_add(text.substr(0, bar).c_str(), text.substr(bar + 1).c_str());
        }
    }
    return true;
}

} // namespace fallout
