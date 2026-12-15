// Server-owned message-bus grants and AI identities from each fork's registry.
// Registry reads run off the serving loop and never reach a driver or client.
#pragma once

#include "command.h"
#include "server/driver_table.h"

#include <cstdint>
#include <future>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::server {

enum class BusPeer { Pending, AI, Other };

class BusGrants {
public:
    explicit BusGrants(CommandRunner run = runCommand) : run_(std::move(run)) {}
    // sprintBus is the Redis of the sprint this server runs when its AIs go by prefixed names, "" with bare names
    // (Server::wait): an AI its roster lists with no bus listener of its own, and that runs in the sandbox, is then
    // given that address, so that the server hooks it as nexus/<name> and nova-sprint finds it on the bus. With bare
    // names an AI's inbox is only its listener's: its bare name may be held by its own hook elsewhere.
    void refresh(const DriverTable& table, std::int64_t nowMs, const std::string& sprintBus = {});
    const std::map<std::string, std::string>& addresses() const { return addresses_; }
    const std::map<std::string, std::string>& lookupProblems() const { return lookupProblems_; }
    const std::string& problem() const { return problem_; }
    // Each new delivery waits for its own profile's next successful registry query. AIs may have
    // been added or disabled since a previous delivery, including when a refresh is already in flight.
    BusPeer sender(const std::string& recipient, const std::string& id, const std::string& name);
    // Only for projecting history: keep each recipient's most recent complete roster during outages.
    const std::map<std::string, std::set<std::string>>& knownSenders() const { return knownSenders_; }


private:
    struct AI {
        std::string harness, address;
        bool noSandbox;
        bool operator==(const AI&) const = default;
    };
    using Program = std::vector<std::string>;
    using Roster = std::map<std::string, AI>; // enabled name to harness and optional endpoint
    struct Delivery {
        std::string id, sender;
        std::uint64_t required = 0;
    };
    struct Query {
        std::future<CommandResult> pending;
        std::optional<Roster> roster;
        std::map<std::string, Delivery> deliveries;
        std::uint64_t started = 0, completed = 0;
        std::string problem;
        std::int64_t next = 0;
    };

    static bool read(const std::string& text, Roster& roster);

    CommandRunner run_;
    std::map<Program, Query> queries_;
    std::map<std::string, Program> owners_;
    std::map<std::string, std::string> addresses_;
    std::map<std::string, std::string> lookupProblems_;
    std::map<std::string, std::set<std::string>> knownSenders_;
    std::string problem_;
};
} // namespace nexus::server
