#pragma once

#include "server/client_template.h"

namespace nexus {

using ClientSettings = std::map<std::string, std::string>;

// A server keeps the last revision to touch each leaf, even if the leaf disappeared.
// A first connection adopts the present fields only. An absent field on that first
// connection was never inherited here and must not erase a local choice.
inline ClientSettings withTemplate(const ClientSettings& local, const server::ClientTemplate& offer,
                                   std::uint64_t seen) {
    ClientSettings result = local;
    if (offer.revision <= seen) return result;
    for (const auto& [key, revision] : offer.revisions) {
        if (revision <= seen) continue;
        const auto value = offer.leaves.find(key);
        if (value != offer.leaves.end()) result[key] = value->second;
        else if (seen != 0) result.erase(key);
    }
    return result;
}

} // namespace nexus
