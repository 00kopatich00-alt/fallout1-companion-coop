#include "game/coopcontent.h"
#include "platform_compat.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "game/coopnet.h"
#include "game/gamemode.h"
#include "game/gconfig.h"
#include "plib/gnw/debug.h"

namespace fallout {

#pragma pack(push, 1)
struct CoopContentBegin {
    int32_t rawSize;
    int32_t packedSize;
    uint32_t checksum; // of the packed bytes
};
struct CoopContentChunkHeader {
    int32_t offset;
};
#pragma pack(pop)

static const int kContentChunkData = 1900;
static const int kContentChunksPerTick = 16;
static const uint32_t kContentPackMagic = 0x544E4F43; // "CONT"
static const size_t kContentMaxRaw = 32u * 1024 * 1024;

// A friend that received the host's content plays with it until the session ends.
static bool content_active = false;

static uint32_t coopcontent_checksum(const std::vector<unsigned char>& data)
{
    uint32_t hash = 2166136261u;
    for (unsigned char byte : data) {
        hash = (hash ^ byte) * 16777619u;
    }
    return hash;
}

// The real folder (DATA\EDITOR...) for a folder name the game reads through its database.
static std::string coopcontent_real_dir(const char* name)
{
    char* patches = NULL;
    std::string base = "DATA";
    if (config_get_string(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_MASTER_PATCHES_KEY, &patches) && patches != NULL) {
        base = patches;
    }
    return base + "\\" + name;
}

bool coopcontent_active()
{
    return content_active;
}

const char* coopcontent_editor_dir()
{
    return content_active ? "EDITOR_HOST" : "EDITOR";
}

// --- Host ---------------------------------------------------------------------------------------------------

static std::vector<unsigned char> host_packed;
static int host_raw_size = 0;
static uint32_t host_checksum = 0;
static bool host_packed_ready = false;
static int host_offset[COOP_MAX_FRIENDS]; // -1 nothing to send
static bool host_sent[COOP_MAX_FRIENDS];
static bool host_slots_ready = false;

// Every file under the folder (its subfolders too: NPC\, NPC\GAME\, SETS\): magic, count, then for each its
// path inside the folder, its size and its bytes.
static bool coopcontent_pack(const std::string& folder, std::vector<unsigned char>& out)
{
    out.clear();
    std::error_code error;
    std::vector<std::filesystem::path> files;
    const std::string nativeFolder = compat_native_path(folder);
    for (auto it = std::filesystem::recursive_directory_iterator(nativeFolder, error); !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
        if (it->is_regular_file(error) && it->path().filename().string().find(".bak") == std::string::npos) {
            files.push_back(it->path());
        }
    }
    if (files.empty()) {
        return false;
    }
    auto put32 = [&out](uint32_t value) {
        for (int i = 0; i < 4; i++) {
            out.push_back(static_cast<unsigned char>(value >> (8 * i)));
        }
    };
    put32(kContentPackMagic);
    put32(static_cast<uint32_t>(files.size()));
    for (const auto& path : files) {
        std::string name = std::filesystem::relative(path, nativeFolder, error).string();
        std::replace(name.begin(), name.end(), '/', '\\');
        FILE* stream = compat_fopen(path.string().c_str(), "rb");
        if (stream == NULL) {
            continue;
        }
        std::vector<unsigned char> bytes;
        unsigned char buffer[16384];
        size_t got;
        while ((got = fread(buffer, 1, sizeof(buffer), stream)) > 0) {
            bytes.insert(bytes.end(), buffer, buffer + got);
        }
        fclose(stream);
        put32(static_cast<uint32_t>(name.size()));
        out.insert(out.end(), name.begin(), name.end());
        put32(static_cast<uint32_t>(bytes.size()));
        out.insert(out.end(), bytes.begin(), bytes.end());
        if (out.size() > kContentMaxRaw) {
            return false;
        }
    }
    return true;
}

static bool coopcontent_make()
{
    std::vector<unsigned char> raw;
    std::string folder = coopcontent_real_dir(coopcontent_editor_dir());
    if (!coopcontent_pack(folder, raw)) {
        debug_printf("\nCoop-content: nothing to send from %s\n", folder.c_str());
        return false;
    }
    std::vector<unsigned char> packed(raw.size() + raw.size() / 200 + 64);
    int packedSize = coopnet_lz_pack(raw.data(), static_cast<int>(raw.size()), packed.data(), static_cast<int>(packed.size()));
    if (packedSize <= 0) {
        return false;
    }
    packed.resize(packedSize);
    host_packed.swap(packed);
    host_raw_size = static_cast<int>(raw.size());
    host_checksum = coopcontent_checksum(host_packed);
    debug_printf("\nCoop-content: %s packed for the friends: %d bytes, %d packed\n", folder.c_str(), host_raw_size, packedSize);
    return true;
}

void coopcontent_host_tick()
{
    if (!host_slots_ready) {
        host_slots_ready = true;
        for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
            host_offset[slot] = -1;
            host_sent[slot] = false;
        }
    }
    // Only a playthrough with MY MAPS on (or a friend that took over hosting with a host's content) shares it.
    if (coopnet_get_role() != CoopRole::Host || !(game_mode_my_maps() || content_active)) {
        return;
    }
    for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
        if (!coopnet_world_slot_ready(slot)) {
            host_offset[slot] = -1;
            host_sent[slot] = false;
            continue;
        }
        if (host_sent[slot]) {
            continue;
        }
        if (!host_packed_ready) {
            host_packed_ready = true;
            if (!coopcontent_make()) {
                host_packed.clear();
            }
        }
        if (host_packed.empty()) {
            host_sent[slot] = true;
            continue;
        }
        if (host_offset[slot] < 0) {
            CoopContentBegin begin;
            begin.rawSize = host_raw_size;
            begin.packedSize = static_cast<int32_t>(host_packed.size());
            begin.checksum = host_checksum;
            if (!coopnet_world_send(slot, COOP_MSG_CONTENT_BEGIN, &begin, sizeof(begin))) {
                continue;
            }
            host_offset[slot] = 0;
        }
        unsigned char message[sizeof(CoopContentChunkHeader) + kContentChunkData];
        int budget = kContentChunksPerTick;
        while (budget-- > 0 && host_offset[slot] < static_cast<int>(host_packed.size())) {
            int length = std::min(kContentChunkData, static_cast<int>(host_packed.size()) - host_offset[slot]);
            CoopContentChunkHeader header;
            header.offset = host_offset[slot];
            memcpy(message, &header, sizeof(header));
            memcpy(message + sizeof(header), &host_packed[host_offset[slot]], length);
            if (!coopnet_world_send(slot, COOP_MSG_CONTENT_CHUNK, message, static_cast<uint16_t>(sizeof(header) + length))) {
                break;
            }
            host_offset[slot] += length;
        }
        if (host_offset[slot] >= static_cast<int>(host_packed.size()) && coopnet_world_send(slot, COOP_MSG_CONTENT_END, NULL, 0)) {
            host_sent[slot] = true;
            debug_printf("\nCoop-content: sent to seat %d\n", slot + 1);
        }
    }
}

// --- Client -------------------------------------------------------------------------------------------------

static std::vector<unsigned char> incoming;
static CoopContentBegin incoming_begin;
static bool incoming_active = false;
static int incoming_got = 0;

static bool coopcontent_unpack(const std::vector<unsigned char>& in, const std::string& target)
{
    size_t pos = 0;
    auto get32 = [&in, &pos](uint32_t& value) {
        if (pos + 4 > in.size()) {
            return false;
        }
        value = in[pos] | (in[pos + 1] << 8) | (in[pos + 2] << 16) | (static_cast<uint32_t>(in[pos + 3]) << 24);
        pos += 4;
        return true;
    };
    uint32_t magic = 0;
    uint32_t count = 0;
    if (!get32(magic) || magic != kContentPackMagic || !get32(count) || count > 4096) {
        return false;
    }
    const std::string nativeTarget = compat_native_path(target);
    std::string fresh = nativeTarget + ".NEW";
    std::error_code error;
    std::filesystem::remove_all(fresh, error);
    std::filesystem::create_directories(fresh, error);
    for (uint32_t index = 0; index < count; index++) {
        uint32_t nameLength = 0;
        if (!get32(nameLength) || nameLength == 0 || nameLength > 120 || pos + nameLength > in.size()) {
            return false;
        }
        std::string name(reinterpret_cast<const char*>(&in[pos]), nameLength);
        pos += nameLength;
        // Only plain paths inside the folder.
        if (name.find("..") != std::string::npos || name.find(':') != std::string::npos || name[0] == '\\' || name[0] == '/') {
            return false;
        }
        uint32_t size = 0;
        if (!get32(size) || pos + size > in.size()) {
            return false;
        }
#ifndef _WIN32
        std::replace(name.begin(), name.end(), '\\', '/');
#endif
        std::filesystem::path path = std::filesystem::path(fresh) / name;
        std::filesystem::create_directories(path.parent_path(), error);
        FILE* stream = compat_fopen(path.string().c_str(), "wb");
        if (stream == NULL) {
            return false;
        }
        if (size > 0) {
            fwrite(&in[pos], 1, size, stream);
        }
        fclose(stream);
        pos += size;
    }
    std::filesystem::remove_all(nativeTarget, error);
    std::filesystem::rename(fresh, nativeTarget, error);
    return !error;
}

void coopcontent_client_message(uint8_t type, const unsigned char* payload, int payloadLen)
{
    if (type == COOP_MSG_CONTENT_BEGIN && payloadLen == sizeof(CoopContentBegin)) {
        memcpy(&incoming_begin, payload, sizeof(incoming_begin));
        if (incoming_begin.packedSize <= 0 || incoming_begin.packedSize > 16 * 1024 * 1024 || incoming_begin.rawSize <= 0
            || incoming_begin.rawSize > static_cast<int>(kContentMaxRaw)) {
            incoming_active = false;
            return;
        }
        incoming.assign(incoming_begin.packedSize, 0);
        incoming_got = 0;
        incoming_active = true;
    } else if (type == COOP_MSG_CONTENT_CHUNK && payloadLen > static_cast<int>(sizeof(CoopContentChunkHeader))) {
        CoopContentChunkHeader header;
        memcpy(&header, payload, sizeof(header));
        int length = payloadLen - static_cast<int>(sizeof(header));
        if (!incoming_active || header.offset < 0 || header.offset + length > incoming_begin.packedSize) {
            return;
        }
        memcpy(&incoming[header.offset], payload + sizeof(header), length);
        incoming_got += length;
    } else if (type == COOP_MSG_CONTENT_END) {
        if (!incoming_active) {
            return;
        }
        incoming_active = false;
        if (incoming_got != incoming_begin.packedSize || coopcontent_checksum(incoming) != incoming_begin.checksum) {
            debug_printf("\nCoop-content: the host's content arrived broken (%d of %d bytes)\n", incoming_got, incoming_begin.packedSize);
            return;
        }
        std::vector<unsigned char> raw(incoming_begin.rawSize);
        if (!coopnet_lz_unpack(incoming.data(), static_cast<int>(incoming.size()), raw.data(), static_cast<int>(raw.size()))) {
            debug_printf("\nCoop-content: the host's content could not be unpacked\n");
            return;
        }
        std::string target = coopcontent_real_dir("EDITOR_HOST");
        if (!coopcontent_unpack(raw, target)) {
            debug_printf("\nCoop-content: the host's content could not be written to %s\n", target.c_str());
            return;
        }
        incoming.clear();
        incoming.shrink_to_fit();
        content_active = true;
        debug_printf("\nCoop-content: playing with the host's content (%d bytes in %s)\n", incoming_begin.rawSize, target.c_str());
    }
}

void coopcontent_reset()
{
    content_active = false;
    incoming_active = false;
    incoming.clear();
    host_slots_ready = false;
    host_packed_ready = false;
    host_packed.clear();
}

} // namespace fallout
