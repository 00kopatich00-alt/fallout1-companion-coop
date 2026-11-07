#include "game/modtext.h"

#include <stdio.h>
#include <string.h>

#include <string>
#include <unordered_map>
#include <vector>

#include "game/gconfig.h"
#include "platform_compat.h"

namespace fallout {

typedef struct ModTextPattern {
    std::string english;
    std::string russian;
} ModTextPattern;

static bool mod_text_loaded = false;
static std::unordered_map<std::string, std::string> mod_text_exact;
static std::vector<ModTextPattern> mod_text_patterns;

// UTF-8 -> Windows-1251 (the game's Russian fonts); characters it has no letter for become '?'.
static std::string mod_text_cp1251(const std::string& utf8)
{
    std::string out;
    for (size_t index = 0; index < utf8.size();) {
        unsigned char c = static_cast<unsigned char>(utf8[index]);
        unsigned int code;
        int length;
        if (c < 0x80) {
            code = c;
            length = 1;
        } else if ((c & 0xE0) == 0xC0 && index + 1 < utf8.size()) {
            code = ((c & 0x1F) << 6) | (utf8[index + 1] & 0x3F);
            length = 2;
        } else if ((c & 0xF0) == 0xE0 && index + 2 < utf8.size()) {
            code = ((c & 0x0F) << 12) | ((utf8[index + 1] & 0x3F) << 6) | (utf8[index + 2] & 0x3F);
            length = 3;
        } else {
            code = '?';
            length = 1;
        }
        index += length;
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code >= 0x410 && code <= 0x44F) {
            out += static_cast<char>(0xC0 + (code - 0x410));
        } else if (code == 0x401) {
            out += static_cast<char>(0xA8); // Ё
        } else if (code == 0x451) {
            out += static_cast<char>(0xB8); // ё
        } else if (code == 0x2014 || code == 0x2013) {
            out += '-';
        } else if (code == 0xAB || code == 0xBB || code == 0x201C || code == 0x201D) {
            out += '"';
        } else if (code == 0x2116) {
            out += static_cast<char>(0xB9); // №
        } else {
            out += '?';
        }
    }
    return out;
}

static std::string mod_text_unescape(const std::string& text)
{
    std::string out;
    for (size_t index = 0; index < text.size(); index++) {
        if (text[index] == '\\' && index + 1 < text.size() && text[index + 1] == 'n') {
            out += '\n';
            index++;
        } else {
            out += text[index];
        }
    }
    return out;
}

static void mod_text_load()
{
    mod_text_loaded = true;
    FILE* stream = compat_fopen("MODTEXT_RU.TXT", "rb");
    if (stream == NULL) {
        return;
    }
    std::string line;
    int c;
    bool first = true;
    while (true) {
        c = fgetc(stream);
        if (c != EOF && c != '\n') {
            line += static_cast<char>(c);
            continue;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (first && line.size() >= 3 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) {
            line.erase(0, 3);
        }
        first = false;
        size_t tab = line.find('\t');
        if (!line.empty() && line[0] != '#' && tab != std::string::npos) {
            std::string english = mod_text_unescape(line.substr(0, tab));
            std::string russian = mod_text_cp1251(mod_text_unescape(line.substr(line.find_first_not_of('\t', tab))));
            if (english.find('%') != std::string::npos) {
                ModTextPattern pattern;
                pattern.english = english;
                pattern.russian = russian;
                mod_text_patterns.push_back(pattern);
            } else {
                mod_text_exact[english] = russian;
            }
        }
        line.clear();
        if (c == EOF) {
            break;
        }
    }
    fclose(stream);
}

// Does text match the English pattern (%d = a number, %s = any text, other % forms as %d/%s by their letter)?
// The pieces it stood for are collected in values.
static bool mod_text_match(const char* pattern, const char* text, std::vector<std::string>& values)
{
    while (*pattern != '\0') {
        if (*pattern == '%' && pattern[1] == '%') {
            if (*text != '%') {
                return false;
            }
            pattern += 2;
            text++;
            continue;
        }
        if (*pattern == '%') {
            const char* spec = pattern + 1;
            while (*spec != '\0' && strchr("0123456789.-+ l", *spec) != NULL) {
                spec++;
            }
            if (*spec == '\0') {
                return false;
            }
            const char* rest = spec + 1;
            bool number = strchr("diuxX", *spec) != NULL;
            // Shortest piece first: what comes after it decides where it ends.
            for (const char* end = text + (number ? 1 : 0); ; end++) {
                if (number) {
                    bool ok = end > text;
                    for (const char* p = text; p < end; p++) {
                        if (!((*p >= '0' && *p <= '9') || (p == text && *p == '-') || ((*spec == 'x' || *spec == 'X') && strchr("abcdefABCDEF", *p) != NULL))) {
                            ok = false;
                            break;
                        }
                    }
                    if (!ok) {
                        return false;
                    }
                }
                values.push_back(std::string(text, end - text));
                if (mod_text_match(rest, end, values)) {
                    return true;
                }
                values.pop_back();
                if (*end == '\0') {
                    return false;
                }
            }
        }
        if (*pattern != *text) {
            return false;
        }
        pattern++;
        text++;
    }
    return *text == '\0';
}

static bool mod_text_russian()
{
    char* language;
    return config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_LANGUAGE_KEY, &language)
        && compat_stricmp(language, "russian") == 0;
}

const char* mod_text(const char* english)
{
    if (english == NULL || english[0] == '\0' || !mod_text_russian()) {
        return english;
    }
    if (!mod_text_loaded) {
        mod_text_load();
    }

    auto exact = mod_text_exact.find(english);
    if (exact != mod_text_exact.end()) {
        return exact->second.c_str();
    }

    // Text already in Russian, or with no English letters, is left alone.
    bool letters = false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(english); *p != '\0'; p++) {
        if (*p >= 0xC0) {
            return english;
        }
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) {
            letters = true;
        }
    }
    if (!letters) {
        return english;
    }

    static std::string result[4];
    static int slot = 0;
    std::vector<std::string> values;
    for (const ModTextPattern& pattern : mod_text_patterns) {
        values.clear();
        if (!mod_text_match(pattern.english.c_str(), english, values)) {
            continue;
        }
        // The Russian has the same placeholders in the same order; each takes its piece of the English.
        std::string& out = result[slot];
        slot = (slot + 1) % 4;
        out.clear();
        size_t next = 0;
        const char* p = pattern.russian.c_str();
        while (*p != '\0') {
            if (*p == '%' && p[1] == '%') {
                out += '%';
                p += 2;
            } else if (*p == '%') {
                const char* spec = p + 1;
                while (*spec != '\0' && strchr("0123456789.-+ l", *spec) != NULL) {
                    spec++;
                }
                if (next < values.size()) {
                    // A piece that is itself one of the mod's words ("ON", "RUSSIAN") is translated too.
                    auto piece = mod_text_exact.find(values[next]);
                    out += piece != mod_text_exact.end() ? piece->second : values[next];
                    next++;
                }
                p = *spec != '\0' ? spec + 1 : spec;
            } else {
                out += *p++;
            }
        }
        return out.c_str();
    }
    return english;
}

} // namespace fallout
