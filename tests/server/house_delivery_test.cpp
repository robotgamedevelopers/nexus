// What nexus's own messages (server/house.h) go through to reach an AI: sync::Hub::receiveHouse, as Server::housePass
// calls it. A tell's ID is "house-edge-re-<8 hex>", a round's "house-asked-<day>": names, never the bus's stream IDs
// ("<number>-<number>"), which sync::Hub::receiveBus takes only; the server logged "The message bus recipient or
// message ID is invalid." for every one of them, and no tell was ever delivered (2026-12-06). In memory: a disk in a
// MemFs, no real time, files, sockets or network.
//
//   house_delivery_test delivered | once | refused
#include "server/durable.h"
#include "server/house.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace nexus;
using namespace nexus::sync;
using server::DurableStore;

// The recipient's own inbox stream (bus:<name>), as BusInbox gives every message today: its receipt is (lane, id).
const nexus::sync::BusLane kInboxLane{"00000000000000000000000000000000", true};

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

class Driver final : public Responder {
public:
    SessionInfo defaults(const std::string& name) const override { return {name, "driver", {}, {}, {}}; }
    std::vector<SessionChange> prepareBus(SessionId, const std::string&, std::string&) override { return {}; }
    std::vector<SessionChange> send(SessionId, const std::string&) override { std::abort(); }
    std::vector<SessionChange> queue(SessionId, const std::string&) override { std::abort(); }
    std::vector<SessionChange> stop(SessionId) override { return {}; }
    void sent(SessionId, bool) override {}
    void configured(SessionId, const SessionInfo&) override {}
};

// A server on a disk in memory with the AI "ada"; a restart is the server dropped and opened again over the same disk.
struct Rig {
    store::MemFs fs;
    Driver driver;
    std::unique_ptr<DurableStore> store;
    std::unique_ptr<Hub> hub;
    void open() {
        std::string why;
        store = std::make_unique<DurableStore>();
        CHECK(store->open(fs, "store", &why));
        hub = std::make_unique<Hub>(*store, Limits{}, &driver);
        accounts::Registry registry;
        registry.ais.push_back({"ada", {}, {}, {}});
        hub->useAccounts(registry, nullptr);
    }
    void restart() {
        std::string why;
        CHECK(store->flush(&why));
        hub.reset();
        store.reset();
        open();
    }
    // How many Bus entries ada's transcript holds, and the first of them.
    std::size_t entries(std::string* first = nullptr) const {
        std::size_t n = 0;
        for (const auto id : store->ids()) {
            const auto* s = store->find(id);
            if (s->info.aiName != "ada") continue;
            for (const auto& e : s->transcript)
                if (e->kind == EntryKind::Bus && n++ == 0 && first) *first = e->text;
        }
        return n;
    }
};

// The ID as the server makes it: "house-edge-" + the edge's own ID (re-<8 hex>).
std::string tellId() {
    const std::string id = "house-edge-" + server::house::edgeId("did the thing", "it went wrong");
    CHECK(id.rfind("house-edge-re-", 0) == 0 && id.size() == 11 + 11);
    return id;
}

void delivered() {
    Rig r;
    r.open();
    std::string why;
    CHECK(r.hub->receiveHouse("ada", tellId(), server::house::kSender, "It is fixed.", "From nexus itself:\n\nIt is fixed.", &why));
    std::string first;
    CHECK(r.entries(&first) == 1);
    CHECK(first.find("nexus") != std::string::npos && first.find("It is fixed.") != std::string::npos);
    // A round's ID, a day and a counter.
    CHECK(r.hub->receiveHouse("ada", "house-asked-2026-12-05-2", server::house::kSender, "How is it?", "How is it?", &why));
    CHECK(r.entries() == 2);
}

void once() {
    Rig r;
    r.open();
    std::string why;
    const std::string id = tellId();
    // The pass retries what it has not recorded as delivered: the second and the third take no second entry.
    CHECK(r.hub->receiveHouse("ada", id, server::house::kSender, "It is fixed.", "It is fixed.", &why));
    CHECK(r.hub->receiveHouse("ada", id, server::house::kSender, "It is fixed.", "It is fixed.", &why));
    CHECK(r.entries() == 1);
    // A server ending between the delivery and its record: the same ID after the restart is still the one entry.
    r.restart();
    CHECK(r.hub->receiveHouse("ada", id, server::house::kSender, "It is fixed.", "It is fixed.", &why));
    CHECK(r.entries() == 1);
    // Another AI's tell with the same edge, and another edge for ada, are their own.
    CHECK(r.hub->receiveHouse("ada", "house-edge-re-00000000", server::house::kSender, "Another.", "Another.", &why));
    CHECK(r.entries() == 2);
    // A bus message of the same text under a bus ID is not taken for it, nor the house's ID for a bus ID.
    CHECK(r.hub->receiveBus("ada", kInboxLane, "5-1", "nexus", "It is fixed.", "It is fixed.", &why));
    CHECK(r.entries() == 3);
}

bool says(const std::string& why, const std::string& word) { return why.find(word) != std::string::npos; }

void refused() {
    Rig r;
    r.open();
    std::string why;
    const auto k = server::house::kSender;
    // The house's ID on the bus path (what Server::housePass did): the ID is named, never the recipient.
    CHECK(!r.hub->receiveBus("ada", kInboxLane, tellId(), k, "x", "x", &why));
    CHECK(says(why, "message ID") && !says(why, "recipient"));
    CHECK(!r.hub->receiveBus("Not A Name", kInboxLane, "5-1", k, "x", "x", &why));
    CHECK(says(why, "recipient") && !says(why, "ID"));
    // The house path: a malformed ID, a malformed recipient, an AI this server does not hold.
    CHECK(!r.hub->receiveHouse("ada", "house:edge", k, "x", "x", &why));
    CHECK(says(why, "message ID") && !says(why, "recipient"));
    CHECK(!r.hub->receiveHouse("ada", "", k, "x", "x", &why));
    CHECK(says(why, "message ID"));
    CHECK(!r.hub->receiveHouse("Not A Name", tellId(), k, "x", "x", &why));
    CHECK(says(why, "recipient") && !says(why, "ID"));
    CHECK(!r.hub->receiveHouse("nobody", tellId(), k, "x", "x", &why));
    CHECK(says(why, "no configured nexus AI"));
    CHECK(r.entries() == 0);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string c = argv[1];
    if (c == "delivered") delivered();
    else if (c == "once") once();
    else if (c == "refused") refused();
    else return 2;
    std::puts("ok");
    return 0;
}
