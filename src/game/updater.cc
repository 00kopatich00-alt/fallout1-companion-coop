#include "game/updater.h"
#include "platform_compat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#endif

#include "plib/gnw/debug.h"

namespace fallout {

// Where the releases are published (the mod's own GitHub page).
static const wchar_t* const UPDATER_HOST = L"api.github.com";
static const wchar_t* const UPDATER_PATH = L"/repos/00kopatich00-alt/fallout1-companion-coop/releases/latest";
// The release file that holds the mod.
static const char* const UPDATER_ZIP_NAME = "FalloutCoopMod";

const char* updater_current_version()
{
    return COOP_MOD_VERSION;
}

int updater_compare(const char* a, const char* b)
{
    while (*a == 'v' || *a == 'V') {
        a++;
    }
    while (*b == 'v' || *b == 'V') {
        b++;
    }
    while (*a != '\0' || *b != '\0') {
        long na = strtol(a, (char**)&a, 10);
        long nb = strtol(b, (char**)&b, 10);
        if (na != nb) {
            return na > nb ? 1 : -1;
        }
        while (*a != '\0' && (*a < '0' || *a > '9')) {
            a++;
        }
        while (*b != '\0' && (*b < '0' || *b > '9')) {
            b++;
        }
    }
    return 0;
}

// A string value of the JSON text after "key": (the first one from `from`), unescaped.
static bool updater_json_string(const std::string& json, const char* key, std::string* out, size_t from = 0, size_t* at = NULL)
{
    std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle, from);
    if (pos == std::string::npos) {
        return false;
    }
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) {
        return false;
    }
    pos = json.find('"', pos);
    if (pos == std::string::npos) {
        return false;
    }
    std::string value;
    for (size_t i = pos + 1; i < json.size(); i++) {
        char c = json[i];
        if (c == '"') {
            if (at != NULL) {
                *at = i;
            }
            *out = value;
            return true;
        }
        if (c == '\\' && i + 1 < json.size()) {
            char e = json[++i];
            switch (e) {
            case 'n':
                value += '\n';
                break;
            case 'r':
                break;
            case 't':
                value += ' ';
                break;
            case 'u':
                // Non-ASCII letters (\uXXXX): left out, the notes are read in English.
                i += 4;
                break;
            default:
                value += e;
                break;
            }
        } else {
            value += c;
        }
    }
    return false;
}

#ifdef _WIN32
static std::wstring updater_wide(const std::string& text)
{
    std::wstring out;
    for (unsigned char c : text) {
        out += static_cast<wchar_t>(c);
    }
    return out;
}

// One HTTPS GET (redirects followed): the body into `body`, or into the file `path` when it is not empty.
static bool updater_get(const std::wstring& host, const std::wstring& path, std::string* body, const std::string& file, std::string* error)
{
    // A generic name for the client: no player details go out.
    HINTERNET session = WinHttpOpen(L"FalloutCoopMod-updater/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == NULL) {
        *error = "no internet access (WinHttpOpen)";
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 60000);
    bool ok = false;
    HINTERNET connect = WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET request = connect != NULL
        ? WinHttpOpenRequest(connect, L"GET", path.c_str(), NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
        : NULL;
    if (request == NULL) {
        *error = "could not reach the update server";
    } else if (!WinHttpSendRequest(request, L"Accept: application/vnd.github+json\r\n", (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
        || !WinHttpReceiveResponse(request, NULL)) {
        *error = "could not reach the update server (no internet?)";
    } else {
        DWORD status = 0;
        DWORD size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
        if (status != 200) {
            char text[64];
            snprintf(text, sizeof(text), "the update server answered %lu", (unsigned long)status);
            *error = text;
        } else {
            FILE* out = NULL;
            if (!file.empty()) {
                out = compat_fopen(file.c_str(), "wb");
                if (out == NULL) {
                    *error = "could not write " + file;
                }
            }
            if (file.empty() || out != NULL) {
                ok = true;
                for (;;) {
                    DWORD available = 0;
                    if (!WinHttpQueryDataAvailable(request, &available)) {
                        ok = false;
                        *error = "the download broke off";
                        break;
                    }
                    if (available == 0) {
                        break;
                    }
                    std::vector<char> chunk(available);
                    DWORD read = 0;
                    if (!WinHttpReadData(request, chunk.data(), available, &read)) {
                        ok = false;
                        *error = "the download broke off";
                        break;
                    }
                    if (out != NULL) {
                        fwrite(chunk.data(), 1, read, out);
                    } else {
                        body->append(chunk.data(), read);
                    }
                }
                if (out != NULL) {
                    fclose(out);
                }
            }
        }
    }
    if (request != NULL) {
        WinHttpCloseHandle(request);
    }
    if (connect != NULL) {
        WinHttpCloseHandle(connect);
    }
    WinHttpCloseHandle(session);
    return ok;
}
#endif

bool updater_fetch_latest(UpdaterRelease* release, std::string* error)
{
#ifdef _WIN32
    std::string json;
    if (!updater_get(UPDATER_HOST, UPDATER_PATH, &json, "", error)) {
        return false;
    }
    if (!updater_json_string(json, "tag_name", &release->tag)) {
        *error = "the update server's answer was not understood";
        return false;
    }
    updater_json_string(json, "name", &release->name);
    updater_json_string(json, "body", &release->notes);
    // The mod's zip among the release's files.
    size_t from = 0;
    std::string url;
    size_t at = 0;
    while (updater_json_string(json, "browser_download_url", &url, from, &at)) {
        // (the mod was renamed Fallout: Extreme in 1.0: its zip may carry either name)
        bool ours = url.find(UPDATER_ZIP_NAME) != std::string::npos || url.find("FalloutExtreme") != std::string::npos;
        if (ours && url.size() > 4 && url.compare(url.size() - 4, 4, ".zip") == 0) {
            release->zipUrl = url;
            break;
        }
        from = at + 1;
    }
    if (release->zipUrl.empty()) {
        *error = "the release has no " + std::string(UPDATER_ZIP_NAME) + ".zip";
        return false;
    }
    debug_printf("\nCoop-update: newest release %s (%s), this is %s\n", release->tag.c_str(), release->zipUrl.c_str(), COOP_MOD_VERSION);
    return true;
#else
    *error = "updates are for the Windows version";
    return false;
#endif
}

bool updater_download(const std::string& url, const std::string& path, std::string* error)
{
#ifdef _WIN32
    // https://host/path
    size_t start = url.find("://");
    if (start == std::string::npos) {
        *error = "bad download address";
        return false;
    }
    start += 3;
    size_t slash = url.find('/', start);
    std::string host = url.substr(start, slash - start);
    std::string rest = slash == std::string::npos ? "/" : url.substr(slash);
    return updater_get(updater_wide(host), updater_wide(rest), NULL, path, error);
#else
    *error = "updates are for the Windows version";
    return false;
#endif
}

bool updater_start_install(const std::string& zipPath, std::string* error)
{
#ifdef _WIN32
    char game[MAX_PATH];
    GetCurrentDirectoryA(sizeof(game), game);
    std::string script = std::string(game) + "\\UPDATE\\apply_update.ps1";
    FILE* out = compat_fopen(script.c_str(), "w");
    if (out == NULL) {
        *error = "could not write " + script;
        return false;
    }
    // Waits for the game to close, unpacks the update, copies it over the game folder -- never over saves,
    // settings, achievements, co-op characters or the player's own maps and characters -- and starts the game.
    // MYMAP50..79 are the mod's own locations (MAP_MOD_FIRST..MAP_MOD_LAST): those are updated like the rest.
    fputs("param([int]$GamePid, [string]$Game, [string]$Zip)\n"
          "$log = Join-Path $Game 'UPDATE\\update.log'\n"
          "\"update started $(Get-Date)\" | Out-File $log\n"
          "try { Wait-Process -Id $GamePid -Timeout 60 -ErrorAction SilentlyContinue } catch {}\n"
          "Start-Sleep 1\n"
          "$tmp = Join-Path $Game 'UPDATE\\unpacked'\n"
          "if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }\n"
          "Expand-Archive -Path $Zip -DestinationPath $tmp -Force\n"
          "$keep = @('*\\SAVEGAME\\*', '*\\SAVETEST\\*', '*\\COOPCHARS\\*', '*\\EDITOR\\MYMAP[0-4]*', '*\\EDITOR\\MYMAP[89]*', '*\\EDITOR\\NPC\\*', '*\\EDITOR\\PLACES.TXT', '*\\EDITOR\\FAVS.TXT')\n"
          "$keepNames = @('fallout.cfg', 'f1_res.ini', 'ACHIEVEMENTS.TXT')\n"
          "Get-ChildItem $tmp -Recurse -File | ForEach-Object {\n"
          "  $rel = $_.FullName.Substring($tmp.Length + 1)\n"
          "  $dest = Join-Path $Game $rel\n"
          "  $protected = ($keepNames -contains $_.Name) -or (@($keep | Where-Object { ('\\' + $rel) -like $_ }).Count -gt 0)\n"
          "  if ($protected -and (Test-Path $dest)) { \"kept $rel\" | Out-File $log -Append; return }\n"
          "  New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null\n"
          "  Copy-Item $_.FullName $dest -Force\n"
          "  \"updated $rel\" | Out-File $log -Append\n"
          "}\n"
          "Remove-Item $tmp -Recurse -Force\n"
          "\"update done $(Get-Date)\" | Out-File $log -Append\n"
          "Start-Process (Join-Path $Game 'fallout-ce.exe') -WorkingDirectory $Game\n",
        out);
    fclose(out);

    char command[2048];
    snprintf(command, sizeof(command),
        "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"%s\" -GamePid %lu -Game \"%s\" -Zip \"%s\"",
        script.c_str(), (unsigned long)GetCurrentProcessId(), game, zipPath.c_str());
    STARTUPINFOA startup;
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process;
    if (!CreateProcessA(NULL, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, game, &startup, &process)) {
        *error = "could not start the update script";
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    debug_printf("\nCoop-update: install script started (%s)\n", zipPath.c_str());
    return true;
#else
    *error = "updates are for the Windows version";
    return false;
#endif
}

} // namespace fallout
