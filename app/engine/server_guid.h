// The id a v2 server gives itself, once: a random version 4 GUID. The engine mints it at the first open of a state directory
// (resolve_server_guid), and the import for the one it makes (app/migration/importer_sessions.cpp), so that every session's
// record has it from the start.
#pragma once

#include "../../core/platform/platform.h"

#include <cstdint>
#include <string>

namespace nexus::app::engine {

inline core::platform::Status generate_server_guid(std::string& out) {
    std::uint8_t bytes[16];
    if (const core::platform::Status gs = core::platform::random_bytes(bytes, sizeof(bytes)); !gs.ok()) return gs;
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);
    static constexpr char kHex[] = "0123456789abcdef";
    out.clear();
    out.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out.push_back('-');
        out.push_back(kHex[bytes[i] >> 4]);
        out.push_back(kHex[bytes[i] & 0x0f]);
    }
    return {};
}

}  // namespace nexus::app::engine
