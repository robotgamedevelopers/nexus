#include "server/bus_grants.h"

#include "launch_mode.h"

#include "sync/bus_peer.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>
#include <system_error>

namespace nexus::server {

namespace {

// Only the bundled identity profile's documented launcher opts its AIs into this integration.
// The executable/profile pair belongs to the fork. No registry program or profile comes from a message.
// The launcher is either of two (docs/launcher.md): the one program's own, in every form the program itself starts
// it (launch_mode.h launcherWords: /nexus-server launch ai-driver ..., /nexus-server server launch ...,
// /<any name> server launch ..., /<any name> server server launch ...), or the Python reference (/policy -I -m
// nexus_policy ai-driver ...). A launcher may run under absolute wrapper programs that each exec the rest
// (with-rowan-github with-push-guard /policy -I -m nexus_policy ai-driver ...): the launcher is the first absolute
// word that starts one, and every word before it must be an absolute path.
struct Launcher {
    std::size_t at = 0;     // the launcher's program
    std::size_t words = 0;  // the words that name the launcher, its command next; 0 when there is none
};

Launcher launcherIn(const std::vector<std::string>& argv) {
    const auto absolute = [](const std::string& word) { return !word.empty() && word.front() == '/'; };
    const auto is = [&](std::size_t i, std::string_view word) { return i < argv.size() && argv[i] == word; };
    for (std::size_t at = 0; at < argv.size() && absolute(argv[at]); ++at) {
        if (is(at + 1, "-I") && is(at + 2, "-m") && is(at + 3, "nexus_policy")) return {at, 4};
        if (const std::size_t words = launcherWords(argv, at); words != 0) return {at, words};
    }
    return {};
}

std::vector<std::string> queryFor(const std::vector<std::string>& argv) {
    const Launcher l = launcherIn(argv);
    const std::size_t command = l.at + l.words;
    if (l.words == 0 || argv.size() < command + 5 || (argv[command] != "ai-driver" && argv[command] != kOldAIDriver) ||
        argv[command + 1].empty() || argv[command + 1].front() != '/') return {};
    std::vector<std::string> query(argv.begin() + static_cast<std::ptrdiff_t>(l.at),
                                   argv.begin() + static_cast<std::ptrdiff_t>(command));
    query.push_back("bus-roster");
    query.push_back(argv[command + 1]);
    return query;
}

bool endpoint(std::string_view text) {
    constexpr std::string_view loopback = "127.0.0.1:";
    if (!text.starts_with(loopback)) return false;
    const auto port = text.substr(loopback.size());
    if (port.empty() || port.size() > 5 || port.front() == '0') return false;
    unsigned value = 0;
    const auto end = port.data() + port.size();
    const auto [after, error] = std::from_chars(port.data(), end, value);
    return error == std::errc{} && after == end && value > 0 && value <= 65535;
}
} // namespace

bool BusGrants::read(const std::string& text, Roster& roster) {
    // The old grant-only output cannot establish that a sender is absent. Require the complete roster.
    constexpr std::string_view header = "nexus-bus-roster-v1\n";
    if (text.size() > 1024 * 1024 || !text.starts_with(header)) return false;
    Roster parsed;
    std::string_view rest(text);
    rest.remove_prefix(header.size());
    while (!rest.empty()) {
        const auto eol = rest.find('\n');
        if (eol == rest.npos) return false;
        const auto line = rest.substr(0, eol);
        rest.remove_prefix(eol + 1);
        const auto first = line.find('\t');
        if (first == line.npos) return false;
        const auto second = line.find('\t', first + 1);
        if (second == line.npos) return false;
        const auto name = line.substr(0, first);
        const auto harness = line.substr(first + 1, second - first - 1);
        const auto third = line.find('\t', second + 1);
        const auto address = line.substr(second + 1, third == line.npos ? line.npos : third - second - 1);
        const auto mode = third == line.npos ? std::string_view("sandbox") : line.substr(third + 1);
        if (mode != "sandbox" && mode != "no-sandbox") return false;
        // External peers can use a harness with no local driver. It only has to be a registry identifier.
        constexpr std::string_view identifiers = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._:/-";
        if (!sync::busPeerName(name) || harness.empty() || harness.size() > 128 ||
            harness.find_first_not_of(identifiers) != harness.npos || (!address.empty() && !endpoint(address)) ||
            !parsed.try_emplace(std::string(name), AI{std::string(harness), std::string(address), mode == "no-sandbox"}).second) return false;
    }
    roster = std::move(parsed);
    return true;
}

BusPeer BusGrants::sender(const std::string& recipient, const std::string& id, const std::string& name) {
    const auto owner = owners_.find(recipient);
    if (owner == owners_.end() || !addresses_.contains(recipient)) return BusPeer::Pending;
    auto& query = queries_.at(owner->second);
    auto& delivery = query.deliveries[recipient];
    if (delivery.id != id || delivery.sender != name) delivery = {id, name, query.started + 1};
    if (!query.roster || !query.problem.empty() || query.completed < delivery.required) return BusPeer::Pending;
    return query.roster->contains(name) ? BusPeer::AI : BusPeer::Other;
}

void BusGrants::refresh(const DriverTable& table, std::int64_t nowMs, const std::string& sprintBus) {
    using namespace std::chrono_literals;
    const bool atSprint = endpoint(sprintBus);
    std::map<Program, std::map<std::string, std::string>> wanted;
    std::map<std::string, Program> routes;
    for (const auto& [name, entry] : table.ais) {
        // The line the AI starts on, as its driver is started (resolveDriver: its placeholders filled), so the roster
        // is asked of the launcher that starts it.
        const ResolvedDriver driver = resolveDriver(table, name, std::string());
        if (!driver.problem.empty()) continue;
        const auto& argv = driver.command;
        const auto query = queryFor(argv);
        const Launcher l = launcherIn(argv);
        const std::size_t ai = l.at + l.words + 2;
        if (!query.empty() && argv[ai] == name && argv[ai + 1] == entry.harness) {
            wanted[query][name] = entry.harness;
            routes.emplace(name, query);
        }
    }
    bool rosterChanged = owners_ != routes;
    owners_ = std::move(routes);
    for (const auto& route : wanted) queries_.try_emplace(route.first);

    problem_.clear();
    addresses_.clear();
    for (auto it = queries_.begin(); it != queries_.end();) {
        const auto& command = it->first;
        Query& state = it->second;
        const auto owners = wanted.find(command);
        if (state.pending.valid() && state.pending.wait_for(0ms) == std::future_status::ready) {
            auto result = state.pending.get();
            Roster roster;
            if (result.end == CommandResult::End::Exited && result.code == 0 && read(result.out, roster)) {
                if (!state.roster || *state.roster != roster) {
                    state.roster = std::move(roster);
                    rosterChanged = true;
                }
                state.completed = state.started;
                state.problem.clear();
                state.next = nowMs + 30000;
            } else {
                state.problem = "Cannot read the message bus roster. Verify the launcher's bus-roster for profile " +
                                command.back() + " and its nova-config registry connection.";
                state.next = nowMs + 5000;
            }
        }
        if (owners == wanted.end()) {
            state.roster.reset();
            state.deliveries.clear();
            if (!state.pending.valid()) {
                it = queries_.erase(it);
                continue;
            }
        } else {
            std::erase_if(state.deliveries, [&](const auto& pending) { return !owners->second.contains(pending.first); });
            const bool requested = std::any_of(state.deliveries.begin(), state.deliveries.end(),
                [&](const auto& pending) { return pending.second.required > state.started; });
            if (!state.pending.valid() && (nowMs >= state.next || (requested && state.problem.empty()))) {
                Command lookup{command[0], {command.begin() + 1, command.end()}, "the launcher's bus-roster"};
                try {
                    state.pending = std::async(std::launch::async, [run = run_, lookup]() mutable {
                        auto extended = lookup;
                        extended.arguments.push_back("--startup-policy");
                        auto result = run(extended, 6);
                        // Older profile launchers reject the added option with argparse's usage status.
                        if (result.code == 2) return run(lookup, 6);
                        return result;
                    });
                    ++state.started;
                } catch (const std::system_error&) {
                    state.problem = "Cannot start the registry reader for message bus profile " + command.back() +
                                    ". Check available processes and threads on the server.";
                    state.next = nowMs + 5000;
                }
            }
            if (!state.problem.empty()) {
                if (!problem_.empty()) problem_ += '\n';
                problem_ += state.problem;
            }
            if (state.problem.empty() && state.roster) {
                for (const auto& [name, harness] : owners->second) {
                    auto grant = state.roster->find(name);
                    if (grant == state.roster->end() || grant->second.harness != harness) continue;
                    if (!grant->second.address.empty()) addresses_.emplace(name, grant->second.address);
                    else if (atSprint && !grant->second.noSandbox) addresses_.emplace(name, sprintBus);
                }
            }
        }
        ++it;
    }
    if (!sprintBus.empty() && !atSprint) {
        if (!problem_.empty()) problem_ += '\n';
        problem_ += "The sprint's Redis, NOVA_BUS_REDIS " + sprintBus + " in services.json, is not 127.0.0.1:<port>, so an AI "
                    "with no bus listener of its own is not hooked and nova-sprint does not find it on the bus.";
    }
    if (rosterChanged) {
        knownSenders_.clear();
        for (const auto& [recipient, program] : owners_) {
            const auto& roster = queries_.at(program).roster;
            if (!roster) continue;
            auto& names = knownSenders_[recipient];
            for (const auto& row : *roster) names.insert(row.first);
        }
    }
}
} // namespace nexus::server
