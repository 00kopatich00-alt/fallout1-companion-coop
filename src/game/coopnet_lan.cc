#include "game/coopnet_lan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <SDL.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <natupnp.h>
#include <oleauto.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "iphlpapi.lib")
typedef SOCKET LanSocket;
#define LAN_INVALID INVALID_SOCKET
#define lan_close closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int LanSocket;
#define LAN_INVALID (-1)
#define lan_close close
#endif

#include "plib/gnw/debug.h"

namespace fallout {

#define LAN_PORT 29998
#define LAN_MAGIC "FOCOOP1"

// Windows networking must be started before the first socket: the main menu's join screen listens for
// home-network games before any connection has started it.
static void lan_network_start()
{
#ifdef _WIN32
    static bool started = false;
    if (!started) {
        WSADATA data;
        started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
#endif
}

static void lan_nonblocking(LanSocket sock)
{
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(sock, FIONBIO, &on);
#else
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
#endif
}

// ---- Messages for the host's log (from the UPnP thread) ----
static std::mutex lan_mutex;
static std::vector<std::string> lan_messages;
static std::string lan_message_out;
static std::string lan_external;

static void lan_post(const std::string& text)
{
    std::lock_guard<std::mutex> lock(lan_mutex);
    lan_messages.push_back(text);
    debug_printf("\nCoop-lan: %s\n", text.c_str());
}

const char* coopnet_lan_take_message()
{
    std::lock_guard<std::mutex> lock(lan_mutex);
    if (lan_messages.empty()) {
        return NULL;
    }
    lan_message_out = lan_messages.front();
    lan_messages.erase(lan_messages.begin());
    return lan_message_out.c_str();
}

const char* coopnet_lan_external_ip()
{
    std::lock_guard<std::mutex> lock(lan_mutex);
    static std::string copy;
    copy = lan_external;
    return copy.c_str();
}

// ---- UPnP (Windows' own UPnP service: no library) ----
#ifdef _WIN32
// This PC's address on the home network (the router maps the port to it): 192.168.x, 10.x or 172.16-31.x.
static std::string lan_home_address()
{
    ULONG size = 15000;
    std::vector<unsigned char> buffer(size);
    IP_ADAPTER_ADDRESSES* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, list, &size) != NO_ERROR) {
        return "";
    }
    for (IP_ADAPTER_ADDRESSES* adapter = list; adapter != NULL; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
            continue;
        }
        for (IP_ADAPTER_UNICAST_ADDRESS* address = adapter->FirstUnicastAddress; address != NULL; address = address->Next) {
            sockaddr_in* in = reinterpret_cast<sockaddr_in*>(address->Address.lpSockaddr);
            unsigned char* b = reinterpret_cast<unsigned char*>(&in->sin_addr);
            bool home = b[0] == 192 && b[1] == 168;
            home = home || b[0] == 10;
            home = home || (b[0] == 172 && b[1] >= 16 && b[1] <= 31);
            if (home) {
                char text[32];
                snprintf(text, sizeof(text), "%d.%d.%d.%d", b[0], b[1], b[2], b[3]);
                return text;
            }
        }
    }
    return "";
}

static std::atomic<int> lan_upnp_port { 0 };
static std::atomic<int> lan_upnp_state { 0 }; // 0 asking (or not hosting), 1 the router opened the port, 2 it did not

int coopnet_lan_upnp_state()
{
    return lan_upnp_state;
}

static void lan_upnp_work(int port, bool open)
{
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IUPnPNAT* nat = NULL;
    IStaticPortMappingCollection* mappings = NULL;
    BSTR protocol = SysAllocString(L"TCP");
    if (SUCCEEDED(CoCreateInstance(__uuidof(UPnPNAT), NULL, CLSCTX_ALL, __uuidof(IUPnPNAT), reinterpret_cast<void**>(&nat))) && nat != NULL) {
        // (finding the router takes a few seconds; NULL when there is none that speaks UPnP)
        nat->get_StaticPortMappingCollection(&mappings);
    }
    if (mappings == NULL) {
        if (open) {
            lan_upnp_state = 2;
            lan_post("The router did not answer (UPnP off or not supported): friends outside your home network need Radmin, or port "
                + std::to_string(port) + " opened by hand.");
        }
    } else if (open) {
        std::string local = lan_home_address();
        wchar_t localWide[64];
        MultiByteToWideChar(CP_ACP, 0, local.c_str(), -1, localWide, 64);
        BSTR client = SysAllocString(localWide);
        BSTR description = SysAllocString(L"Fallout Co-op");
        IStaticPortMapping* mapping = NULL;
        // An old mapping from a previous game (another PC, or one not removed) is replaced.
        mappings->Remove(port, protocol);
        HRESULT rc = mappings->Add(port, protocol, port, client, VARIANT_TRUE, description, &mapping);
        if (SUCCEEDED(rc) && mapping != NULL) {
            lan_upnp_port = port;
            lan_upnp_state = 1;
            BSTR external = NULL;
            std::string externalText;
            if (SUCCEEDED(mapping->get_ExternalIPAddress(&external)) && external != NULL) {
                char text[64];
                WideCharToMultiByte(CP_ACP, 0, external, -1, text, sizeof(text), NULL, NULL);
                externalText = text;
                SysFreeString(external);
            }
            {
                std::lock_guard<std::mutex> lock(lan_mutex);
                lan_external = externalText;
            }
            lan_post("The router opened port " + std::to_string(port) + " for the game (UPnP).");
            if (!externalText.empty()) {
                lan_post("Friends over the internet type: " + externalText + "  (no Radmin needed)");
            }
            mapping->Release();
        } else {
            char hex[16];
            snprintf(hex, sizeof(hex), "%08lx", static_cast<unsigned long>(rc));
            lan_upnp_state = 2;
            lan_post(std::string("The router refused to open the port (UPnP error ") + hex + "): use Radmin, or open port "
                + std::to_string(port) + " by hand.");
        }
        SysFreeString(client);
        SysFreeString(description);
    } else {
        mappings->Remove(port, protocol);
        debug_printf("\nCoop-lan: router port %d closed again\n", port);
    }
    SysFreeString(protocol);
    if (mappings != NULL) {
        mappings->Release();
    }
    if (nat != NULL) {
        nat->Release();
    }
    CoUninitialize();
}
#endif

// ---- The host's LAN announcement ----
static LanSocket lan_beacon = LAN_INVALID;
static int lan_host_port = 0;
static unsigned int lan_last_beacon = 0;

void coopnet_lan_host_begin(int port)
{
    lan_host_port = port;
    {
        std::lock_guard<std::mutex> lock(lan_mutex);
        lan_external.clear();
    }
#ifdef _WIN32
    lan_upnp_state = 0;
    std::thread(lan_upnp_work, port, true).detach();
#endif
    lan_network_start();
    lan_beacon = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (lan_beacon != LAN_INVALID) {
        int on = 1;
        setsockopt(lan_beacon, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
        lan_nonblocking(lan_beacon);
    }
}

void coopnet_lan_host_end()
{
    if (lan_beacon != LAN_INVALID) {
        lan_close(lan_beacon);
        lan_beacon = LAN_INVALID;
    }
#ifdef _WIN32
    int port = lan_upnp_port.exchange(0);
    if (port != 0) {
        std::thread(lan_upnp_work, port, false).detach();
    }
#endif
}

void coopnet_lan_host_tick(const char* name, int freeSeats, int maxSeats)
{
    if (lan_beacon == LAN_INVALID) {
        return;
    }
    unsigned int now = SDL_GetTicks();
    if (now - lan_last_beacon < 2000) {
        return;
    }
    lan_last_beacon = now;
    char text[128];
    snprintf(text, sizeof(text), "%s|%d|%s|%d|%d", LAN_MAGIC, lan_host_port, name != NULL ? name : "Host", freeSeats, maxSeats);
    sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(LAN_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(lan_beacon, text, static_cast<int>(strlen(text)), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
}

// ---- The join page: games heard on the home network ----
typedef struct LanHeard {
    CoopLanGame game;
    unsigned int seenAt;
} LanHeard;

static LanSocket lan_listen = LAN_INVALID;
static std::vector<LanHeard> lan_heard;

void coopnet_lan_listen_tick()
{
    if (lan_listen == LAN_INVALID) {
        lan_network_start();
        lan_listen = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (lan_listen == LAN_INVALID) {
            return;
        }
        int on = 1;
        setsockopt(lan_listen, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
        sockaddr_in at;
        memset(&at, 0, sizeof(at));
        at.sin_family = AF_INET;
        at.sin_port = htons(LAN_PORT);
        at.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(lan_listen, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0) {
            lan_close(lan_listen);
            lan_listen = LAN_INVALID;
            return;
        }
        lan_nonblocking(lan_listen);
    }
    for (;;) {
        char text[160];
        sockaddr_in from;
#ifdef _WIN32
        int fromLength = sizeof(from);
#else
        socklen_t fromLength = sizeof(from);
#endif
        int length = recvfrom(lan_listen, text, sizeof(text) - 1, 0, reinterpret_cast<sockaddr*>(&from), &fromLength);
        if (length <= 0) {
            break;
        }
        text[length] = '\0';
        char magic[16];
        char name[32];
        int port;
        int freeSeats;
        int maxSeats;
        if (sscanf(text, "%15[^|]|%d|%31[^|]|%d|%d", magic, &port, name, &freeSeats, &maxSeats) != 5 || strcmp(magic, LAN_MAGIC) != 0) {
            continue;
        }
        char ip[64];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        // One entry per host (a PC with Radmin and a home network announces through both): the home
        // network's address is kept when both are heard.
        LanHeard* found = NULL;
        for (LanHeard& heard : lan_heard) {
            if (strcmp(heard.game.name, name) == 0 && heard.game.port == port) {
                found = &heard;
            }
        }
        bool homeAddress = strncmp(ip, "192.168.", 8) == 0 || strncmp(ip, "10.", 3) == 0 || strncmp(ip, "172.", 4) == 0;
        if (found != NULL && strcmp(found->game.ip, ip) != 0 && !homeAddress) {
            found->seenAt = SDL_GetTicks();
            continue;
        }
        if (found == NULL) {
            lan_heard.push_back(LanHeard());
            found = &lan_heard.back();
            debug_printf("\nCoop-lan: heard a game: %s at %s:%d\n", name, ip, port);
        }
        snprintf(found->game.ip, sizeof(found->game.ip), "%s", ip);
        snprintf(found->game.name, sizeof(found->game.name), "%s", name);
        found->game.port = port;
        found->game.freeSeats = freeSeats;
        found->game.maxSeats = maxSeats;
        found->seenAt = SDL_GetTicks();
    }
    // Not heard for 7 seconds: gone.
    unsigned int now = SDL_GetTicks();
    for (size_t index = 0; index < lan_heard.size();) {
        if (now - lan_heard[index].seenAt > 7000) {
            lan_heard.erase(lan_heard.begin() + index);
        } else {
            index++;
        }
    }
}

void coopnet_lan_listen_stop()
{
    if (lan_listen != LAN_INVALID) {
        lan_close(lan_listen);
        lan_listen = LAN_INVALID;
    }
    lan_heard.clear();
}

int coopnet_lan_games(CoopLanGame* out, int max)
{
    int count = 0;
    for (const LanHeard& heard : lan_heard) {
        if (count < max) {
            out[count++] = heard.game;
        }
    }
    return count;
}

} // namespace fallout

#ifndef _WIN32
namespace fallout {
// No UPnP outside Windows (yet): the router is never asked.
int coopnet_lan_upnp_state()
{
    return 2;
}
} // namespace fallout
#endif
