#include "server/bus_listener_seat.h"

#include <algorithm>

#include "server/driver_table.h"

namespace nexus::server {

namespace {

bool holdsElsewhere(sync::SessionId id, const std::vector<SeatDriver>& running) {
    return std::any_of(running.begin(), running.end(), [id](const SeatDriver& d) { return d.holds && d.id != id; });
}

} // namespace

bool takesListener(sync::SessionId id, sync::SessionId continuing, const std::vector<SeatDriver>& running) {
    return id != 0 && id == continuing && !holdsElsewhere(id, running);
}

std::vector<sync::SessionId> listenerRetires(sync::SessionId continuing, const std::vector<SeatDriver>& running,
                                             bool listens) {
    std::vector<sync::SessionId> out;
    if (!listens) return out;
    const bool anyHolds = std::any_of(running.begin(), running.end(), [](const SeatDriver& d) { return d.holds; });
    for (const SeatDriver& d : running) {
        if (!d.idle) continue;
        if ((d.holds && d.id != continuing) || (!d.holds && d.id == continuing && !anyHolds)) out.push_back(d.id);
    }
    return out;
}

std::size_t policyLauncherAt(const std::vector<std::string>& argv) {
    const auto absolute = [](const std::string& word) { return !word.empty() && word.front() == '/'; };
    std::size_t at = 0;
    while (at + 1 < argv.size() && absolute(argv[at]) && absolute(argv[at + 1])) ++at;
    if (!(at + 1 < argv.size() && argv[at + 1] == "-I")) return std::string::npos;
    if (argv.size() - at < 9 || !absolute(argv[at]) || argv[at + 2] != "-m" || argv[at + 3] != "nexus_policy" ||
            (argv[at + 4] != "ai-driver" && argv[at + 4] != kOldAIDriver) || !absolute(argv[at + 5]))
        return std::string::npos;
    return at;
}

std::vector<std::string> listenerArgv(std::vector<std::string> argv, bool holds) {
    if (holds) return argv;
    std::vector<std::string> out;
    out.reserve(argv.size() + 1);
    for (std::size_t i = 0; i < argv.size(); ++i) {
        if (i > 0 && argv[i] == "--bus-listener" && i + 1 < argv.size()) {
            ++i;    // and its grant
            continue;
        }
        out.push_back(std::move(argv[i]));
    }
    if (policyLauncherAt(out) != std::string::npos) out.push_back("--no-bus-listener");
    return out;
}

} // namespace nexus::server
