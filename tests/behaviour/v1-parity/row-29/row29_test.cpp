// v1 parity acceptance test, PORTS row 29 (v1.0.21, PR #968): with several sessions of one AI,
//   1. a wake the AI set for itself comes back to the session it was set in while that is open, else the continuing
//      one; a wake from another AI goes to the continuing session (wake-routing.tsv);
//   2. `scheduled` marks the AI's own wakes set in another of its sessions (scheduled-marks.tsv);
//   3. a notification's click shows the session it is about (notification-click.tsv).
// Drives v2's A9 bus (app/bus BusEngine: schedule, tick, scheduled), the layer the broker's nexus_bus_send and
// nexus_bus_status scheduled call. Expected on v2 at 2542e007f: (1) fails for self-wakes set in a non-continuing
// session (BusEngine::tick sends a bare self-wake to the continuing session, ignoring author_session); (2) passes;
// (3) fails: v2 has no notification-click surface. Fixture: tests/fixtures/v1-parity/row-29/README.md.
#include "bus.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

void result(const std::string& file, const std::string& name, bool ok, const std::string& detail) {
    v1p::Case c(file + "/" + name);
    if (CHECK_V1(ok, detail)) std::printf("PASS %s/%s\n", file.c_str(), name.c_str());
}

using Row = std::map<std::string, std::string>;

std::vector<Row> load(const std::string& path) {
    std::ifstream in(path);
    std::vector<Row> rows;
    std::vector<std::string> head;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cells;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) cells.push_back(cell);
        if (head.empty()) {
            head = cells;
            continue;
        }
        Row r;
        for (std::size_t i = 0; i < head.size() && i < cells.size(); ++i) r[head[i]] = cells[i];
        rows.push_back(r);
    }
    SETUP(!rows.empty(), "fixture " + path + ": no cases (missing?)");
    return rows;
}

std::string dash(const std::string& s) { return s == "-" ? std::string() : s; }

std::uint64_t minutes(const std::string& s) {
    return s.size() > 1 && s.back() == 'm' ? std::stoull(s.substr(0, s.size() - 1)) : 0;
}

class Sink final : public WakeSink {
public:
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest&) override {
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt", {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

// One nexus: ada with two sessions (A1 continuing, opened first; A2), bo with one (B1).
struct Nexus {
    MemoryStoreBackend store;
    ManualClock clock{1'796'000'000'000ull};
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus{store, clock, scanner, sink};
    std::map<std::string, std::uint64_t> sid;
    bool ok = true;

    Nexus() {
        ok = bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus.add_ai("ada").ok && bus.add_ai("bo").ok;
        std::uint64_t a1 = 0, a2 = 0, b1 = 0;
        ok = ok && bus.open_session("ada", a1, "first", "local", true).ok &&
             bus.open_session("ada", a2, "second", "local", true).ok &&
             bus.open_session("bo", b1, "only", "local", true).ok;
        sid = {{"A1", a1}, {"A2", a2}, {"B1", b1}, {"0", 0}};
    }
    std::string label(std::uint64_t id) const {
        for (const auto& [k, v] : sid)
            if (v == id && k != "0") return k;
        return "session " + std::to_string(id);
    }
};

void wakeRouting(const std::string& dir) {
    for (const Row& r : load(dir + "/wake-routing.tsv")) {
        const std::string name = r.at("case");
        Nexus n;
        SETUP(n.ok, "wake-routing " + name + ": rig setup refused");
        const ScheduleReceipt rc = n.bus.schedule(ScheduleRequest{n.sid.at(r.at("set_in")), r.at("author"), r.at("to"),
                                                                  name, "row 29 " + name, "", r.at("in"),
                                                                  dash(r.at("every")), dash(r.at("key"))});
        if (!rc.status.ok) {
            result("wake-routing", name, false, "schedule refused: " + rc.status.message);
            continue;
        }
        if (const std::string c = dash(r.at("close_before_due")); !c.empty())
            SETUP(n.bus.archive_session(n.sid.at(c)).ok, "wake-routing " + name + ": close of " + c + " refused");
        n.clock.advance((minutes(r.at("in")) + 1) * 60'000ull);
        n.bus.tick();
        std::vector<std::string> landed;
        for (const char* s : {"A1", "A2", "B1"})
            for (const BusMessage& m : n.bus.messages_for_session(n.sid.at(s)))
                if (m.subject == name) landed.push_back(n.label(m.to_session));
        const std::string want = r.at("expect");
        const bool ok = landed.size() == 1 && landed[0] == want;
        std::string got;
        for (const auto& l : landed) got += (got.empty() ? "" : ",") + l;
        result("wake-routing", name, ok, ok ? std::string() : "want " + want + ", got " + (got.empty() ? "none" : got));
    }
}

void scheduledMarks(const std::string& dir) {
    for (const Row& r : load(dir + "/scheduled-marks.tsv")) {
        const std::string name = r.at("case");
        Nexus n;
        SETUP(n.ok, "scheduled-marks " + name + ": rig setup refused");
        const ScheduleReceipt rc = n.bus.schedule(
            ScheduleRequest{n.sid.at(r.at("set_in")), r.at("author"), r.at("to"), name, "b", "", "10m", "", ""});
        if (!rc.status.ok) {
            result("scheduled-marks", name, false, "schedule refused: " + rc.status.message);
            continue;
        }
        const std::string text = n.bus.scheduled("ada", n.sid.at(r.at("asked_from")));
        const auto at = text.find(rc.id);
        if (at == std::string::npos) {
            result("scheduled-marks", name, false, "wake " + rc.id + " not listed for ada");
            continue;
        }
        const std::string line = text.substr(at, text.find('\n', at) - at);
        const bool marked = line.find("set in another session") != std::string::npos;
        const bool want = r.at("marked") == "yes";
        result("scheduled-marks", name, marked == want, marked == want ? std::string() : "line: " + line);
    }
}

void notificationClick(const std::string& dir) {
    // v2 at 2542e007f has no window notification-click surface (no FrameHost::showSession counterpart, no attention
    // marks or notices in app/window or app/application). Each case fails until A11 carries one; this is where the
    // driver of that surface goes (see the fixture's columns for what to assert).
    for (const Row& r : load(dir + "/notification-click.tsv"))
        result("notification-click", r.at("case"), false, "MISSING in v2: no notification-click surface (A11)");
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row_29");
    // Per-session wakes and the notification click are not v1s (rows 2.7, 4.4).
    v1p::expected_fail({
        {"notification-click/click-other-session", "per-session wakes and the notification click are not v1s"},
        {"notification-click/click-unknown-session", "per-session wakes and the notification click are not v1s"},
    });
    const std::string dir = argc > 1 ? argv[1] : "tests/fixtures/v1-parity/row-29";
    wakeRouting(dir);
    scheduledMarks(dir);
    notificationClick(dir);
    return v1p::finish();
}
