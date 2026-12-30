// v1 parity acceptance, PORTS row 26 (v1.0.22, PR #1012): a cut turn's messages, returned or given again.
//
// Drives v2's bus (app/bus BusEngine: delivery_status is what the MCP op bus.status / nexus_bus_status delivery
// answers; take_ready_friend_notes is the friend-note block a turn gets) with the cases in
// tests/fixtures/v1-parity/row-26/cases.tsv, which hold v1's behaviour at main 01058c7a (see that README).
// A turn a restart cut is modelled as v2 has it: the messages dispatched to bo's driver and awaiting the vendor turn's
// confirmation (TakenPending), then a new BusEngine on the same store (the restart) and simulate_restart_recovery; the
// probe answers StillPending (nexus cannot tell whether bo read them, as in v1).
//
// Expected to FAIL on v2 today where v2 lacks v1's behaviour; every case prints PASS or FAIL with what v2 said.
// Usage: v1_parity_row26_test [fixture-dir]   (default: NEXUS_V1_PARITY_ROW26_FIXTURE)

#include "bus.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_V1_PARITY_ROW26_FIXTURE
#define NEXUS_V1_PARITY_ROW26_FIXTURE "tests/fixtures/v1-parity/row-26"
#endif

namespace {

using namespace nexus::app::bus;

struct Case {
    std::string id, scenario, check, expected;
};

std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'n') {
            out += '\n';
            ++i;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::vector<Case> load_cases(const std::string& dir) {
    std::vector<Case> out;
    std::ifstream in(dir + "/cases.tsv");
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        std::size_t at = 0;
        for (;;) {
            const auto tab = line.find('\t', at);
            cols.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
            if (tab == std::string::npos) break;
            at = tab + 1;
        }
        SETUP(cols.size() == 4, "bad fixture line: " + line);
        out.push_back(Case{cols[0], cols[1], cols[2], unescape(cols[3])});
    }
    return out;
}

class CutSink final : public WakeSink {
public:
    WakeDeliveryOutcome::Kind next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    ReconcileProbe probe_result = ReconcileProbe::StillPending;
    std::vector<WakeDeliveryRequest> delivered;

    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        delivered.push_back(req);
        if (next_kind == WakeDeliveryOutcome::Kind::DispatchedPendingConfirm)
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override { return probe_result; }
};

// One nexus: its store, clock and sink outlive each BusEngine (a restart is a new engine on the same store).
struct Nexus {
    MemoryStoreBackend store;
    ManualClock clock{1'796'000'000'000ull};
    BuiltinSecretScanner scanner;
    CutSink sink;
    std::unique_ptr<BusEngine> bus;
    std::uint64_t ada = 0, bo = 0, cy = 0;
    std::vector<std::string> ids;
    // The rig did not reach the cut turn: exit 2, never a counted check.
    static void fail_setup(const std::string& what) { SETUP(false, what); }

    // twoInACutTurn (notes_test.cpp 1305-1317): ada sends bo `count` messages, given to bo in one turn left open.
    explicit Nexus(int count = 2) {
        bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
        if (!bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4", "0000000000000001").ok) fail_setup("init_home");
        for (const char* ai : {"ada", "bo", "cy"})
            if (!bus->add_ai(ai).ok) fail_setup(std::string("add_ai ") + ai);
        if (!bus->open_session("ada", ada, {}, "local", true).ok) fail_setup("open ada");
        if (!bus->open_session("bo", bo, {}, "local", true).ok) fail_setup("open bo");
        if (!bus->open_session("cy", cy, {}, "local", true).ok) fail_setup("open cy");
        const char* subjects[] = {"One", "Two"};
        const char* bodies[] = {"the first to bo", "the second to bo"};
        for (int i = 0; i < count; ++i) {
            const SendReceipt r = bus->send(SendRequest{ada, {}, "bo", subjects[i], bodies[i], {}, {}});
            if (!r.status.ok || r.message_id.empty()) fail_setup("send " + std::string(subjects[i]));
            ids.push_back(r.message_id);
        }
        sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
        const DispatchReport d = bus->dispatch_session(bo);
        if (!d.status.ok) fail_setup("dispatch bo: " + d.status.message);
        for (const auto& id : ids)
            if (given_count(id) != 1) fail_setup("message not given to bo in the cut turn: " + id);
        sink.delivered.clear();
    }

    // nexus stops with bo's turn open and starts again; `before` runs on the new engine before recovery (ais.json as
    // read at the start: AIs removed while nexus was down).
    void restart(const std::function<void(BusEngine&)>& before = {}) {
        bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
        if (before) before(*bus);
        if (!bus->simulate_restart_recovery().ok) fail_setup("simulate_restart_recovery");
    }

    std::size_t given_count(const std::string& id) const {
        std::size_t n = 0;
        for (const auto& r : sink.delivered)
            for (const auto& m : r.message_ids) n += m == id;
        return n;
    }

    std::vector<std::string> note_lines(const std::string& ai) {
        std::vector<std::string> out;
        for (const auto& block : bus->take_ready_friend_notes(ai)) {
            std::istringstream in(block);
            std::string line;
            while (std::getline(in, line)) out.push_back(line.rfind("- ", 0) == 0 ? line.substr(2) : line);
        }
        return out;
    }
};

const auto remove_bo = [](BusEngine& b) { (void)b.remove_ai("bo"); };

void verdict(const Case& c, bool ok, const std::string& got) {
    v1p::Case kase(c.id);
    if (CHECK_V1(ok, "[" + c.scenario + "/" + c.check + "] v2 said: " + got))
        std::printf("PASS %s [%s/%s]\n", c.id.c_str(), c.scenario.c_str(), c.check.c_str());
}

std::string quoted(const std::vector<std::string>& v) {
    std::string s = "[";
    for (std::size_t i = 0; i < v.size(); ++i) s += (i ? " | " : "") + v[i];
    return s + "]";
}

// Status checks run against every id of the scenario; the case passes only if every id does.
void check_status(const Case& c, Nexus& n, const std::string& asker) {
    std::string bad;
    for (const auto& id : n.ids) {
        const std::string got = n.bus->delivery_status(asker, id);
        bool ok = false;
        if (c.check == "status_exact") ok = got == c.expected;
        else if (c.check == "status_prefix") ok = got.rfind(c.expected, 0) == 0;
        else if (c.check == "status_empty") ok = got.empty();
        else if (c.check == "status_contains") ok = got.find(c.expected) != std::string::npos;
        if (!ok && bad.empty()) bad = id + ": \"" + got + "\"";
    }
    verdict(c, bad.empty(), bad);
}

void run(const Case& c) {
    const std::string& s = c.scenario;
    std::unique_ptr<Nexus> n = std::make_unique<Nexus>(s == "removed_one" ? 1 : 2);
    std::string asker = "ada";

    if (s == "removed" || s == "removed_one") {
        n->restart(remove_bo);
    } else if (s == "removed_restart_again") {
        n->restart(remove_bo);
        (void)n->note_lines("ada");     // the first restart's notes, given at ada's turn
        n->restart();
    } else if (s == "other_conversation" || s == "other_conversation_bystander") {
        (void)n->bus->archive_session(n->ada);
        n->restart([&](BusEngine& b) {
            (void)b.remove_ai("bo");
            std::uint64_t ada2 = 0;
            if (!b.open_session("ada", ada2, {}, "local", true).ok || ada2 == n->ada) n->fail_setup("open ada's 2nd");
        });
        if (s == "other_conversation_bystander") asker = "cy";
    } else if (s == "recipient_closed") {
        n->restart(remove_bo);
        (void)n->bus->archive_session(n->bo);
    } else if (s == "sender_gone") {
        n->restart([](BusEngine& b) {
            (void)b.remove_ai("ada");
            (void)b.remove_ai("bo");
        });
    } else if (s == "kept" || s == "kept_then_done") {
        n->restart();
    } else {
        SETUP(false, c.id + ": unknown scenario " + s);
    }

    if (c.check.rfind("status_", 0) == 0) {
        check_status(c, *n, asker);
        return;
    }
    if (c.check == "note_line") {
        const auto lines = n->note_lines("ada");
        bool ok = false;
        for (const auto& l : lines) ok = ok || l == c.expected;
        verdict(c, ok, quoted(lines));
        return;
    }
    if (c.check == "note_none") {
        const auto lines = n->note_lines("ada");
        std::vector<std::string> about_bo;
        for (const auto& l : lines)
            if (l.find("bo ") != std::string::npos || l.find(" bo") != std::string::npos) about_bo.push_back(l);
        verdict(c, about_bo.empty(), quoted(about_bo));
        return;
    }
    if (c.check == "no_notice") {
        std::vector<std::string> notices;
        for (const auto& m : n->bus->snapshot().messages)
            if (m.from_ai == "nexus" && m.to_ai == "ada") notices.push_back(m.subject + ": " + m.body);
        verdict(c, notices.empty(), quoted(notices));
        return;
    }

    // Recipient kept: bo's next turn after the restart (v1: given again at the restart, before anything else).
    n->sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    (void)n->bus->dispatch_session(n->bo);
    std::map<std::string, std::size_t> at_once;
    for (const auto& id : n->ids) at_once[id] = n->given_count(id);
    // A second chance past v2's pending lease, so the suffix and once-only checks read what v2 gives at all.
    n->clock.advance(BusOptions{}.pending_lease_ms + 1000);
    (void)n->bus->dispatch_session(n->bo);

    if (c.check == "given_again_once") {
        std::string bad;
        for (const auto& id : n->ids)
            if (at_once[id] != 1 || n->given_count(id) != 1)
                bad += id + " given " + std::to_string(at_once[id]) + " at the restart, " +
                       std::to_string(n->given_count(id)) + " in all; ";
        verdict(c, bad.empty(), bad);
        return;
    }
    if (c.check == "prompt_suffix") {
        bool ok = false;
        std::string got = "(not given again)";
        for (const auto& r : n->sink.delivered) {
            got = r.prompt;
            ok = ok || r.prompt.find(c.expected) != std::string::npos;
        }
        verdict(c, ok, got);
        return;
    }
    if (c.check == "not_given_again") {
        const std::size_t before = n->sink.delivered.size();
        n->restart();
        (void)n->bus->dispatch_session(n->bo);
        n->clock.advance(BusOptions{}.pending_lease_ms + 1000);
        (void)n->bus->dispatch_session(n->bo);
        std::string bad;
        for (std::size_t i = before; i < n->sink.delivered.size(); ++i)
            for (const auto& m : n->sink.delivered[i].message_ids)
                for (const auto& id : n->ids)
                    if (m == id) bad += id + " given again after its replay turn ended; ";
        verdict(c, bad.empty(), bad);
        return;
    }
    SETUP(false, c.id + ": unknown check " + c.check);
}

// Not a case: what v2 says when the probe can confirm bo never accepted the turn (diagnostic for the porter).
void diagnostic_confirmed_not_accepted() {
    Nexus n;
    n.sink.probe_result = WakeSink::ReconcileProbe::ConfirmedNotAccepted;
    n.restart(remove_bo);
    for (const auto& id : n.ids)
        std::printf("note: probe ConfirmedNotAccepted, %s says \"%s\"\n", id.c_str(),
                    n.bus->delivery_status("ada", id).c_str());
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row26");
    // A cut turn's messages are not returned (row 2.10).
    v1p::expected_fail({
        {"R01", "a cut turn messages are not returned"},
        {"R02", "a cut turn messages are not returned"},
        {"R04", "a cut turn messages are not returned"},
        {"R06", "a cut turn messages are not returned"},
        {"R08", "a cut turn messages are not returned"},
        {"R09", "a cut turn messages are not returned"},
        {"R11", "a cut turn messages are not returned"},
        {"R12", "a cut turn messages are not returned"},
        {"R13", "a cut turn messages are not returned"},
        {"R14", "a cut turn messages are not returned"},
    });
    const std::string dir = argc > 1 ? argv[1] : NEXUS_V1_PARITY_ROW26_FIXTURE;
    const auto cases = load_cases(dir);
    SETUP(!cases.empty(), "no cases read from " + dir + "/cases.tsv");
    // Each case and the diagnostic build and tear down their own Nexus.
    for (const auto& c : cases) run(c);
    diagnostic_confirmed_not_accepted();
    std::printf("row 26: %zu cases\n", cases.size());
    return v1p::finish();
}
