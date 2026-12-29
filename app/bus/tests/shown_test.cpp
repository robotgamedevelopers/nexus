// What the person sees of a message given to an AI (port piece D1; v1 src/sync/hub.cpp deliverBus and
// src/server/drivers.cpp serveWakes): an entry for each message, its sender on the first line, never the envelope the
// AI is given. The clock is a ManualClock; no real time, sockets or network.
#include "bus.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check_eq(const std::string& got, const std::string& want, const char* what) {
    ++g_checks;
    if (got == want) return;
    ++g_failed;
    std::fprintf(stderr, "CHECK FAILED: %s\n got: %s\nwant: %s\n", what, got.c_str(), want.c_str());
}
void check(bool ok, const char* what) { check_eq(ok ? "ok" : "not ok", "ok", what); }

class RecordingSink final : public WakeSink {
public:
    std::vector<WakeDeliveryRequest> delivered;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        delivered.push_back(req);
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

struct World {
    MemoryStoreBackend store;
    ManualClock clock{1'796'000'000'000ull};
    BuiltinSecretScanner scanner;
    RecordingSink sink;
    BusEngine bus{store, clock, scanner, sink};
    std::uint64_t emma = 0, rowan = 0;
    World() {
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "home");
        check(bus.add_ai("emma").ok && bus.add_ai("rowan").ok, "roster");
        check(bus.open_session("emma", emma).ok && bus.open_session("rowan", rowan).ok, "sessions");
    }
    // What the next delivery to rowan showed.
    std::vector<std::string> give() {
        sink.delivered.clear();
        (void)bus.tick();
        (void)bus.dispatch_all();
        if (sink.delivered.empty()) (void)bus.dispatch_session(rowan);
        check(sink.delivered.size() == 1, "one delivery");
        return sink.delivered.empty() ? std::vector<std::string>{} : sink.delivered[0].bus_shown;
    }
};

void test_messages_of_one_delivery_each_have_an_entry() {
    World w;
    const std::string to = "rowan." + std::to_string(w.rowan);
    check(w.bus.send(SendRequest{w.emma, {}, to, "first", "one\ntwo", {}, {}}).status.ok, "sent");
    check(w.bus.send(SendRequest{w.emma, {}, to, "second", "three", {}, {}}).status.ok, "sent");
    const auto shown = w.give();
    check(shown.size() == 2, "two entries");
    if (shown.size() != 2) return;
    check_eq(shown[0], "nexus/emma\nfirst\n\none\ntwo", "the first message");
    check_eq(shown[1], "nexus/emma\nsecond\n\nthree", "the second message");
    check(w.sink.delivered[0].prompt.find("Nexus message from emma") != std::string::npos, "the AI has the envelope");
}

void test_outside_sender_goes_by_its_bare_name() {
    World w;
    BridgeReceiveRequest r;
    r.stream_name = "nexus/rowan";
    r.upstream_id = "1796000000000-0";
    r.sender_name = "stella-code";
    r.subject = "hello";
    r.body = "from outside";
    check(w.bus.receive_bridge(r).status.ok, "received");
    const auto shown = w.give();
    check(shown.size() == 1, "one entry");
    if (shown.size() == 1) check_eq(shown[0], "stella-code\nfrom outside", "v1 shows an outside message's text alone");
    // An outside session of its own name (a broadcast come back) is not shown.
    r.upstream_id = "1796000000001-0";
    r.sender_name = "Rowan";
    check(w.bus.receive_bridge(r).status.ok, "received its own");
    check(w.give().empty(), "its own broadcast has no entry");
}

// The mark that fences a message, as v1's tests/sync/bus_envelope_test.cpp has it: from the source it is given, drawn again
// while the message holds it.
void test_the_mark_is_drawn() {
    std::uint64_t next = 0;
    const auto counting = [&next] { return ++next; };
    const std::string first = "--- 00000000000000010000000000000002 ---", second = "--- 00000000000000030000000000000004 ---";
    const auto times = [](const std::string& text, const std::string& part) {
        int n = 0;
        for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
        return n;
    };
    const std::string plain = format_bus_prompt("head", "emma", {}, "subject", "text", {}, counting);
    check(times(plain, first) == 3, "the mark is the source's");
    next = 0;
    const std::string held = format_bus_prompt("head", "emma", {}, "subject", "text\n" + first, {}, counting);
    check(times(held, second) == 3 && times(held, first) == 1, "a mark the message holds is drawn again");
}

// The system's own source: two servers' first messages, alike in all but their ids, have different marks; and a stored
// message keeps the one it has.
void test_the_mark_is_not_of_the_message() {
    const auto mark = [](World& w) {
        check(w.bus.send(SendRequest{w.emma, {}, "rowan", "subject", "text", {}, {}}).status.ok, "sent");
        const std::string stored = w.bus.messages_for_session(w.rowan).front().prompt;
        (void)w.give();
        const std::string given = w.sink.delivered.empty() ? std::string() : w.sink.delivered[0].prompt;
        check(!stored.empty() && given.find(stored) != std::string::npos, "given as it was stored");
        const auto at = given.find("--- ");
        return at == std::string::npos ? std::string() : given.substr(at, 40);
    };
    World one, two;
    const std::string first = mark(one), second = mark(two);
    check(first.size() == 40 && second.size() == 40 && first != second, "marks that differ");
}

void test_timed_messages() {
    World w;
    ScheduleRequest note;
    note.from_session = w.rowan;
    note.to = "rowan";
    note.subject = "check";
    note.body = "the build";
    note.in = "10m";
    check(w.bus.schedule(note).status.ok, "note set");
    w.clock.set(1'796'000'000'000ull + 10 * 60'000);
    auto shown = w.give();
    check(shown.size() == 1, "one entry");
    if (shown.size() == 1)
        check_eq(shown[0], "nexus/rowan\nNote, set for " + utc_time(1'796'000'000'000ull + 600'000) + "\n\ncheck\n\nthe build",
                 "a note on time");

    // Two that came due while it was away come together, marked, in one entry.
    note.in = "5m";
    note.subject = "a";
    const auto first = w.bus.schedule(note);
    note.in = "6m";
    note.subject = "b";
    const auto second = w.bus.schedule(note);
    check(first.status.ok && second.status.ok, "notes set");
    const std::uint64_t posted = 1'796'000'000'000ull + 600'000;
    w.clock.set(posted + 65 * 60'000);
    shown = w.give();
    check(shown.size() == 1, "one entry for the overdue");
    if (shown.size() != 1) return;
    const std::string line_a = "[1 of 2] OVERDUE: due " + utc_time(posted + 300'000) + " (1h ago; set " + utc_time(posted) +
                               "), from rowan (id " + first.id + ")\n\na\n\nthe build";
    check(shown[0].rfind("nexus/rowan\n2 timed messages came due while you were away or busy.", 0) == 0, "the head");
    check(shown[0].find(line_a) != std::string::npos, "the first of them");
    check(shown[0].find("[2 of 2] OVERDUE") != std::string::npos, "the second of them");
}

}  // namespace

int main() {
    test_messages_of_one_delivery_each_have_an_entry();
    test_outside_sender_goes_by_its_bare_name();
    test_the_mark_is_drawn();
    test_the_mark_is_not_of_the_message();
    test_timed_messages();
    std::printf("shown: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
