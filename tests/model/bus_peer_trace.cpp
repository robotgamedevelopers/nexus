// Trace the server's real asynchronous roster classifier and its two durable admission paths: an AI's message into
// the store, and a filtered one into its retained envelope, which is its receipt (never a store record).
// Replies from the registry are released one by one so a lookup already in flight can finish late.
#include "server/bus_attachment.h"
#include "server/bus_grants.h"
#include "server/bus_listener.h"
#include "server/durable.h"

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include <array>
#include <string>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <ostream>
#include <stdexcept>
#include <thread>

using namespace nexus;
using namespace std::chrono_literals;

void writePeerTrace(std::ostream& out, sync::Hub& hub, const server::DurableStore& store, bool faultyCache) {
    std::array<std::promise<CommandResult>, 10> replies;
    std::atomic<std::size_t> next = 0;
    server::BusGrants grants([&](const Command&, int) {
        auto reply = replies.at(next++).get_future();
        if (reply.wait_for(3s) != std::future_status::ready) return CommandResult{};
        return reply.get();
    });
    server::DriverTable table;
    table.drivers["codex"] = {"/policy", "-I", "-m", "nexus_policy", "ai-driver", "/profile",
                              "{ai}", "{harness}", "/driver"};
    table.ais["ada"] = {"codex", "/work"};

    constexpr auto header = "nexus-bus-roster-v1\n";
    constexpr auto reader = "ada\tcodex\t127.0.0.1:6379\n";
    constexpr auto address = "127.0.0.1:6379";
    // ada's own inbox stream, as BusInbox reads it: a message is (lane, id) (sync::BusLane).
    const std::string stream = server::busInboxStream("ada", false);
    const auto lane = server::busLane(address, "ada", stream);
    const auto idOf = [](int number) { return std::to_string(number) + "-0"; };
    // The server's directory, where filtered envelopes are retained (bus-filtered/).
    const char* tmpRoot = std::getenv("TMPDIR"); // a runner's own short job temp; /tmp is unwritable in its sandbox
    std::string patternText = std::string(tmpRoot != nullptr && tmpRoot[0] == '/' ? tmpRoot : "/tmp") + "/nexus-bus-peer-XXXXXX";
    char* pattern = patternText.data();
    if (::mkdtemp(pattern) == nullptr) throw std::runtime_error("cannot make the server directory");
    struct Dir {
        std::string path;
        int fd;
        ~Dir() {
            ::close(fd);
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } dir{pattern, ::open(pattern, O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (dir.fd < 0) throw std::runtime_error("cannot open the server directory");
    const auto hasReceipt = [&](const std::string& id) {
        return hub.hasBusReceipt("ada", lane, id) || server::filteredBusRetained(dir.fd, address, "ada", stream, id);
    };
    const auto known = [&] {
        const auto owner = grants.knownSenders().find("ada");
        return owner != grants.knownSenders().end() && owner->second.contains("peer");
    };
    int active = 0;
    std::string decision = "none";
    sync::Sessions previous, client;
    auto writeSet = [&](auto contains) {
        out << "{";
        bool comma = false;
        for (int n : {1, 2}) {
            if (!contains(n)) continue;
            out << (comma ? ", " : "") << n;
            comma = true;
        }
        out << "}";
    };
    auto record = [&](const std::string& op, const std::string& answer = "", bool fresh = false) {
        if (op != "init") out << ",\n";
        out << "[op |-> \"" << op << "\", id |-> " << active << ", answer |-> \"" << answer
            << "\", fresh |-> " << (fresh ? "TRUE" : "FALSE") << ", decision |-> \"" << decision
            << "\", known |-> " << (known() ? "TRUE" : "FALSE") << ", receipts |-> ";
        writeSet([&](int n) { return hasReceipt(idOf(n)); });
        out << ", filtered |-> ";
        writeSet([&](int n) { return server::filteredBusRetained(dir.fd, address, "ada", stream, idOf(n)); });
        out << ", stored |-> ";
        writeSet([&](int n) {
            for (auto id : store.ids())
                for (const auto& e : store.find(id)->transcript)
                    if (e->kind == EntryKind::Bus && e->text == "peer\n" + idOf(n)) return true;
            return false;
        });
        out << ", shown |-> ";
        client.apply_string(hub.state().diff_from(previous));
        previous = hub.state();
        const auto* session = client.first("ada");
        writeSet([&](int n) {
            if (!session) return false;
            for (const auto& e : session->entries)
                if (e->kind == EntryKind::Bus && e->text == "peer\n" + idOf(n)) return true;
            return false;
        });
        out << "]";
    };
    auto offer = [&](int n) {
        active = n;
        if (!hasReceipt(idOf(n))) grants.sender("ada", idOf(n), "peer");
        decision = "none";
        record("offer");
    };
    auto decide = [&] {
        const auto id = idOf(active);
        if (hasReceipt(id)) decision = "replay";
        else {
            std::string why;
            auto peer = grants.sender("ada", id, "peer");
            // The fault: a sender the registry once named is taken as an AI while no read begun after the offer says so.
            if (faultyCache && peer == server::BusPeer::Pending && known()) peer = server::BusPeer::AI;
            switch (peer) {
            case server::BusPeer::Pending: decision = "wait"; break;
            case server::BusPeer::Other: {
                // BusInbox's path: the envelope retained and synced, and nothing written to the store.
                const server::BusMessage message{id, "peer", "", "subject", "body"};
                if (!server::retainFilteredBus(dir.fd, address, "ada", stream, message, why)) throw std::runtime_error(why);
                if (hub.hasIgnoredBusReceipt("ada", lane, id, address))
                    throw std::runtime_error("a filtered message wrote a receipt to the store");
                decision = "other";
                break;
            }
            case server::BusPeer::AI:
                if (!hub.receiveBus("ada", lane, id, "peer", id, id, &why)) throw std::runtime_error(why);
                decision = "ai";
                break;
            }
        }
        record("decide");
    };
    std::int64_t now = 0;
    std::size_t completed = 0;
    auto lookup = [&](std::string result, const char* answer, bool fresh, auto observed) {
        now += 31000;
        grants.refresh(table, now);
        replies.at(completed++).set_value({CommandResult::End::Exited, 0, std::move(result), {}});
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        do {
            grants.refresh(table, now);
            if (observed()) {
                hub.setBusSenders(grants.knownSenders());
                decision = "none";
                record("lookup", answer, fresh);
                return;
            }
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("timed out waiting for the simulated registry");
    };
    out << "---- MODULE BusPeerFilterData ----\nTrace == <<\n";
    record("init");
    lookup(std::string(header) + reader, "other", false, [&] { return grants.addresses().contains("ada"); });
    now += 31000;
    grants.refresh(table, now);                         // old snapshot already started
    offer(1);
    decide();
    lookup(std::string(header) + reader + "peer\tclaude\t\n", "ai", false, known);
    decide();                                          // historical membership cannot authorize this delivery
    lookup("", "unavailable", true, [&] { return !grants.problem().empty(); });
    decide();
    lookup(std::string(header) + reader, "other", true, [&] { return !known() && grants.problem().empty(); });
    decide();                                          // recipient granted, peer absent from complete roster
    offer(2);
    decide();
    lookup(std::string(header) + reader + "peer\tmuse\t\n", "ai", true, known);
    decide();                                          // newly registered peer, new message
    offer(1);
    decide();                                          // same peer, originally filtered ID
    lookup("", "unavailable", false, [&] { return !grants.problem().empty(); });
    lookup(header, "empty", false, [&] { return !known() && grants.problem().empty(); });
    lookup(std::string(header) + reader + "peer\tmuse\t\n", "ai", false, known);
    out << "\n>>\n====\n";
}
