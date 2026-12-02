#include "game/gdialog.h"
#include "game/coopworld.h"
#include "platform_compat.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "game/coopnet.h"
#include "game/loadsave.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/input.h"

namespace fallout {

#pragma pack(push, 1)
struct CoopWorldBegin {
    int32_t id;
    int32_t rawSize;
    int32_t packedSize;
    uint32_t checksum; // of the packed bytes
};
struct CoopWorldChunkHeader {
    int32_t id;
    int32_t offset;
};
struct CoopWorldEnd {
    int32_t id;
};
#pragma pack(pop)

static const int kWorldChunkData = 1900;
static const int kWorldChunksPerTick = 24;
static const unsigned int kWorldIntervalMs = 180000; // a fresh copy every three minutes of play
static const uint32_t kWorldPackMagic = 0x444C5743; // "CWLD"

static uint32_t coopworld_checksum(const std::vector<unsigned char>& data)
{
    uint32_t hash = 2166136261u;
    for (unsigned char byte : data) {
        hash = (hash ^ byte) * 16777619u;
    }
    return hash;
}

// --- Host ---------------------------------------------------------------------------------------------------

static std::vector<unsigned char> world_packed;
static int world_raw_size = 0;
static uint32_t world_checksum = 0;
static int world_id = 0;
static unsigned int world_last_ms = 0;
static bool world_requested = false;
static char world_last_map[16] = "";

// Per seat: the copy being sent (its id) and how far; -1 = sending nothing.
static int world_sent_id[COOP_MAX_FRIENDS];
static int world_offset[COOP_MAX_FRIENDS];
static bool world_slots_ready = false;

static void coopworld_slots_init()
{
    if (!world_slots_ready) {
        world_slots_ready = true;
        for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
            world_sent_id[slot] = 0;
            world_offset[slot] = -1;
        }
    }
}

// The files of the copy's folder in one block: magic, count, then name length, name, size, bytes for each.
static bool coopworld_pack_folder(const char* folder, std::vector<unsigned char>& out)
{
    out.clear();
    std::error_code error;
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(compat_native_path(folder), error)) {
        if (entry.is_regular_file(error)) {
            files.push_back(entry.path());
        }
    }
    if (error || files.empty()) {
        return false;
    }
    auto put32 = [&out](uint32_t value) {
        for (int i = 0; i < 4; i++) {
            out.push_back(static_cast<unsigned char>(value >> (8 * i)));
        }
    };
    put32(kWorldPackMagic);
    put32(static_cast<uint32_t>(files.size()));
    for (const auto& path : files) {
        std::string name = path.filename().string();
        FILE* stream = compat_fopen(path.string().c_str(), "rb");
        if (stream == NULL) {
            return false;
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
    }
    return true;
}

static bool coopworld_unpack_folder(const std::vector<unsigned char>& in, const char* folder)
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
    if (!get32(magic) || magic != kWorldPackMagic || !get32(count) || count > 4096) {
        return false;
    }
    // Into a fresh folder next to it first; the old copy is replaced only once the new one is whole.
    std::string target = compat_native_path(folder);
    std::string fresh = target + ".NEW";
    std::error_code error;
    std::filesystem::remove_all(fresh, error);
    std::filesystem::create_directories(fresh, error);
    for (uint32_t index = 0; index < count; index++) {
        uint32_t nameLength = 0;
        if (!get32(nameLength) || nameLength == 0 || nameLength > 64 || pos + nameLength > in.size()) {
            return false;
        }
        std::string name(reinterpret_cast<const char*>(&in[pos]), nameLength);
        pos += nameLength;
        if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos || name.find("..") != std::string::npos) {
            return false;
        }
        uint32_t size = 0;
        if (!get32(size) || pos + size > in.size()) {
            return false;
        }
        FILE* stream = compat_fopen((fresh + "\\" + name).c_str(), "wb");
        if (stream == NULL) {
            return false;
        }
        if (size > 0) {
            fwrite(&in[pos], 1, size, stream);
        }
        fclose(stream);
        pos += size;
    }
    std::filesystem::remove_all(target, error);
    std::filesystem::rename(fresh, target, error);
    return !error;
}

static bool coopworld_make_snapshot(const char* reason)
{
    unsigned int start = get_time();
    if (ls_world_save() != 1) {
        debug_printf("\nCoop-world: the copy could not be saved (%s)\n", reason);
        return false;
    }
    char folder[260];
    ls_world_folder(folder, sizeof(folder), false);
    std::vector<unsigned char> raw;
    if (!coopworld_pack_folder(folder, raw)) {
        debug_printf("\nCoop-world: the copy's folder %s could not be read\n", folder);
        return false;
    }
    std::vector<unsigned char> packed(raw.size() + raw.size() / 200 + 64);
    int packedSize = coopnet_lz_pack(raw.data(), static_cast<int>(raw.size()), packed.data(), static_cast<int>(packed.size()));
    if (packedSize <= 0) {
        debug_printf("\nCoop-world: the copy could not be packed\n");
        return false;
    }
    packed.resize(packedSize);
    world_packed.swap(packed);
    world_raw_size = static_cast<int>(raw.size());
    world_checksum = coopworld_checksum(world_packed);
    world_id++;
    world_last_ms = get_time();
    world_requested = false;
    debug_printf("\nCoop-world: copy %d made (%s): %d bytes, packed %d, %u ms\n", world_id, reason, world_raw_size, packedSize,
        get_time() - start);
    return true;
}

void coopworld_request(const char* reason)
{
    if (!world_requested) {
        debug_printf("\nCoop-world: a new copy is due (%s)\n", reason);
    }
    world_requested = true;
}

static bool coopworld_any_friend()
{
    for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
        if (coopnet_world_slot_ready(slot)) {
            return true;
        }
    }
    return false;
}

void coopworld_main_tick()
{
    if (coopnet_get_role() != CoopRole::Host || !coopworld_any_friend() || gdialog_background_active()) {
        return;
    }
    char map[16] = "";
    coopnet_world_map_name(map, sizeof(map));
    if (strcmp(map, world_last_map) != 0) {
        snprintf(world_last_map, sizeof(world_last_map), "%s", map);
        coopworld_request("a new map");
    }
    bool due = world_requested || world_id == 0 || get_time() - world_last_ms >= kWorldIntervalMs;
    if (!due || !coopnet_world_safe_moment()) {
        return;
    }
    if (!coopworld_make_snapshot(world_requested ? "requested" : (world_id == 0 ? "first" : "timer"))) {
        // Try again in a while rather than on every frame.
        world_requested = false;
        world_last_ms = get_time();
    }
}

// Sends what one seat still lacks; true when that seat has the whole copy.
static bool coopworld_send_some(int slot, int budget)
{
    if (world_offset[slot] < 0) {
        return world_sent_id[slot] == world_id;
    }
    if (world_offset[slot] == 0 && world_sent_id[slot] != -world_id) {
        CoopWorldBegin begin;
        begin.id = world_id;
        begin.rawSize = world_raw_size;
        begin.packedSize = static_cast<int32_t>(world_packed.size());
        begin.checksum = world_checksum;
        if (!coopnet_world_send(slot, COOP_MSG_WORLD_BEGIN, &begin, sizeof(begin))) {
            return false;
        }
        world_sent_id[slot] = -world_id; // begun
    }
    unsigned char message[sizeof(CoopWorldChunkHeader) + kWorldChunkData];
    while (budget-- > 0 && world_offset[slot] < static_cast<int>(world_packed.size())) {
        int length = std::min(kWorldChunkData, static_cast<int>(world_packed.size()) - world_offset[slot]);
        CoopWorldChunkHeader header;
        header.id = world_id;
        header.offset = world_offset[slot];
        memcpy(message, &header, sizeof(header));
        memcpy(message + sizeof(header), &world_packed[world_offset[slot]], length);
        if (!coopnet_world_send(slot, COOP_MSG_WORLD_CHUNK, message, static_cast<uint16_t>(sizeof(header) + length))) {
            return false; // the friend's line is full: the rest later
        }
        world_offset[slot] += length;
    }
    if (world_offset[slot] >= static_cast<int>(world_packed.size())) {
        CoopWorldEnd end;
        end.id = world_id;
        if (!coopnet_world_send(slot, COOP_MSG_WORLD_END, &end, sizeof(end))) {
            return false;
        }
        world_offset[slot] = -1;
        world_sent_id[slot] = world_id;
        debug_printf("\nCoop-world: copy %d sent to seat %d\n", world_id, slot + 1);
        return true;
    }
    return false;
}

void coopworld_host_tick()
{
    coopworld_slots_init();
    if (coopnet_get_role() != CoopRole::Host || world_id == 0) {
        return;
    }
    for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
        if (!coopnet_world_slot_ready(slot)) {
            world_offset[slot] = -1;
            world_sent_id[slot] = 0;
            continue;
        }
        // A friend without the newest copy (just joined, or a newer one was made): from the start.
        if (world_sent_id[slot] != world_id && world_sent_id[slot] != -world_id) {
            world_offset[slot] = 0;
        }
        coopworld_send_some(slot, kWorldChunksPerTick);
    }
}

bool coopworld_host_snapshot_and_flush(int timeoutMs)
{
    coopworld_slots_init();
    if (coopnet_get_role() != CoopRole::Host || !coopworld_make_snapshot("leaving")) {
        return false;
    }
    unsigned int start = get_time();
    for (;;) {
        bool all = true;
        for (int slot = 0; slot < COOP_MAX_FRIENDS; slot++) {
            if (!coopnet_world_slot_ready(slot)) {
                continue;
            }
            if (world_sent_id[slot] != world_id && world_sent_id[slot] != -world_id) {
                world_offset[slot] = 0;
            }
            if (!coopworld_send_some(slot, kWorldChunksPerTick)) {
                all = false;
            }
        }
        if (all) {
            return true;
        }
        if (static_cast<int>(get_time() - start) > timeoutMs) {
            debug_printf("\nCoop-world: not every friend got the last copy in time\n");
            return false;
        }
        coopnet_world_pump();
    }
}

// --- Client -------------------------------------------------------------------------------------------------

static std::vector<unsigned char> incoming;
static CoopWorldBegin incoming_begin;
static bool incoming_active = false;
static int incoming_got = 0;
static int client_world_id = 0;
static bool client_has_world = false;

void coopworld_client_message(uint8_t type, const unsigned char* payload, int payloadLen)
{
    if (type == COOP_MSG_WORLD_BEGIN && payloadLen == sizeof(CoopWorldBegin)) {
        memcpy(&incoming_begin, payload, sizeof(incoming_begin));
        if (incoming_begin.packedSize <= 0 || incoming_begin.packedSize > 64 * 1024 * 1024 || incoming_begin.rawSize <= 0
            || incoming_begin.rawSize > 256 * 1024 * 1024) {
            incoming_active = false;
            return;
        }
        incoming.assign(incoming_begin.packedSize, 0);
        incoming_got = 0;
        incoming_active = true;
    } else if (type == COOP_MSG_WORLD_CHUNK && payloadLen > static_cast<int>(sizeof(CoopWorldChunkHeader))) {
        CoopWorldChunkHeader header;
        memcpy(&header, payload, sizeof(header));
        int length = payloadLen - static_cast<int>(sizeof(header));
        if (!incoming_active || header.id != incoming_begin.id || header.offset < 0 || header.offset + length > incoming_begin.packedSize) {
            return;
        }
        memcpy(&incoming[header.offset], payload + sizeof(header), length);
        incoming_got += length;
    } else if (type == COOP_MSG_WORLD_END && payloadLen == sizeof(CoopWorldEnd)) {
        CoopWorldEnd end;
        memcpy(&end, payload, sizeof(end));
        if (!incoming_active || end.id != incoming_begin.id) {
            return;
        }
        incoming_active = false;
        if (incoming_got != incoming_begin.packedSize || coopworld_checksum(incoming) != incoming_begin.checksum) {
            debug_printf("\nCoop-world: copy %d arrived broken (%d of %d bytes)\n", end.id, incoming_got, incoming_begin.packedSize);
            return;
        }
        std::vector<unsigned char> raw(incoming_begin.rawSize);
        if (!coopnet_lz_unpack(incoming.data(), static_cast<int>(incoming.size()), raw.data(), static_cast<int>(raw.size()))) {
            debug_printf("\nCoop-world: copy %d could not be unpacked\n", end.id);
            return;
        }
        char folder[260];
        ls_world_folder(folder, sizeof(folder), true);
        if (!coopworld_unpack_folder(raw, folder)) {
            debug_printf("\nCoop-world: copy %d could not be written to %s\n", end.id, folder);
            return;
        }
        client_world_id = end.id;
        client_has_world = true;
        incoming.clear();
        incoming.shrink_to_fit();
        debug_printf("\nCoop-world: received copy %d (%d bytes) into %s\n", end.id, incoming_begin.rawSize, folder);
    }
}

bool coopworld_client_has_world()
{
    return client_has_world;
}

int coopworld_client_world_id()
{
    return client_world_id;
}

void coopworld_reset()
{
    world_slots_ready = false;
    coopworld_slots_init();
    world_requested = true; // the first moment of a session sends a copy
    world_last_map[0] = '\0';
    incoming_active = false;
    incoming.clear();
}

} // namespace fallout
