#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::server {

// The validated command of one service owned by this server. argv contains the
// complete invocation, including the seat's nova-secrets wrapper when needed.
struct ManagedService {
    std::string name;
    std::vector<std::string> argv;
    std::map<std::string, std::string> env;
    std::string cwd;
    std::string log;
    std::uint32_t everySeconds = 0;  // zero keeps the service running
    bool operator==(const ManagedService&) const = default;
};

// No partial replacement on error. A missing file is an empty manifest.
bool parseServiceManifest(std::string_view text, std::vector<ManagedService>& out, std::string& why);
bool readServiceManifest(const std::string& path, std::vector<ManagedService>& out, std::string& why);

// The Redis of the sprint this server runs: the NOVA_BUS_REDIS of the first service whose command runs `nova-sprint run`
// (an absolute path ending in /nova-sprint, then run), as tools/sprint finds the service it runs nova-sprint as; "" when
// no service runs it or it names none. With prefixed names the server hooks there the AIs that have no bus listener of
// their own, so that nova-sprint finds them on the bus (BusGrants::refresh, docs/accounts.md).
std::string sprintBusAddress(const std::vector<ManagedService>& services);

} // namespace nexus::server
