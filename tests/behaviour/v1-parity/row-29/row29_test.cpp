// v1 parity acceptance test, PORTS row 29 (v1.0.21, PR #968): with several sessions of one AI,
//   1. a wake the AI set for itself comes back to the session it was set in while that is open, else the continuing
//      one; a wake from another AI goes to the continuing session (wake-routing.tsv);
//   2. `scheduled` marks the AI's own wakes set in another of its sessions (scheduled-marks.tsv);
//   3. a notification's click shows the session it is about (notification-click.tsv).
// Drives BusEngine scheduling and the WindowShell notification callback.
#include "bus.h"
#include "window_shell.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_pass = 0;
int g_fail = 0;

void result(const std::string& file, const std::string& name, bool ok, const std::string& detail) {
    (ok ? g_pass : g_fail)++;
    std::printf("%s %s/%s%s%s\n", ok ? "PASS" : "FAIL", file.c_str(), name.c_str(), detail.empty() ? "" : ": ",
                detail.c_str());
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
    if (rows.empty()) std::fprintf(stderr, "fixture %s: no cases (missing?)\n", path.c_str());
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
    const auto cases = load(dir + "/wake-routing.tsv");
    if (cases.empty()) result("wake-routing", "fixture", false, "no cases");
    for (const Row& r : cases) {
        const std::string name = r.at("case");
        Nexus n;
        if (!n.ok) {
            result("wake-routing", name, false, "rig setup refused");
            continue;
        }
        const ScheduleReceipt rc = n.bus.schedule(ScheduleRequest{n.sid.at(r.at("set_in")), r.at("author"), r.at("to"),
                                                                  name, "row 29 " + name, "", r.at("in"),
                                                                  dash(r.at("every")), dash(r.at("key"))});
        if (!rc.status.ok) {
            result("wake-routing", name, false, "schedule refused: " + rc.status.message);
            continue;
        }
        if (const std::string c = dash(r.at("close_before_due")); !c.empty() && !n.bus.archive_session(n.sid.at(c)).ok) {
            result("wake-routing", name, false, "close of " + c + " refused");
            continue;
        }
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
    const auto cases = load(dir + "/scheduled-marks.tsv");
    if (cases.empty()) result("scheduled-marks", "fixture", false, "no cases");
    for (const Row& r : cases) {
        const std::string name = r.at("case");
        Nexus n;
        const ScheduleReceipt rc = n.bus.schedule(
            ScheduleRequest{n.sid.at(r.at("set_in")), r.at("author"), r.at("to"), name, "b", "", "10m", "", ""});
        if (!n.ok || !rc.status.ok) {
            result("scheduled-marks", name, false, "setup refused");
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
    namespace window = nexus::app::window;
    const std::map<std::string, std::uint64_t> ids{{"A1", 11}, {"A2", 12}, {"B1", 21}, {"S99", 99}};
    const auto cases = load(dir + "/notification-click.tsv");
    if (cases.empty()) result("notification-click", "fixture", false, "no cases");
    for (const Row& r : cases) {
        window::WindowShell shell({}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
        window::TabState ada;
        ada.tab_id = 1;
        ada.title = "ada";
        ada.session_id = ids.at("A1");
        window::TabState bo;
        bo.tab_id = 2;
        bo.title = "bo";
        bo.session_id = ids.at("B1");
        if (!shell.open_tab(ada).is_ok() || !shell.open_tab(bo).is_ok() ||
            !shell.set_tab_sessions(1, {ids.at("A1"), ids.at("A2")}).is_ok() ||
            !shell.set_tab_sessions(2, {ids.at("B1")}).is_ok() || !shell.select_tab(2, 1.0).is_ok() ||
            shell.attention_view(true, true) != bo.session_id) {
            result("notification-click", r.at("case"), false, "window setup refused");
            continue;
        }
        // Inject the session payload at the native callback boundary, including stale clicks.
        const auto posted = ids.at(r.at("posted_for"));
        const auto clicked = ids.at(r.at("click"));
        const bool landed = shell.show_notification_session(clicked, 2.0);
        const auto* active = shell.tab_strip().active_tab();
        const auto* shown = shell.tab_strip().find_tab(ada.tab_id);
        const auto view = shell.attention_view(true, true);
        const bool expected = r.at("lands") == "yes";
        const bool ok = landed == expected && active && shown &&
            active->title == (r.at("active_tab") == "-" ? bo.title : r.at("active_tab")) &&
            shown->session_id == (r.at("ada_tab_shows") == "-" ? ada.session_id : ids.at(r.at("ada_tab_shows"))) &&
            view == (r.at("view") == "-" ? bo.session_id : ids.at(r.at("view"))) &&
            (!expected || view == posted) &&
            shell.attention_view(false, true) == 0 && shell.attention_view(true, false) == 0;
        result("notification-click", r.at("case"), ok, ok ? "" :
               std::string(landed ? "landed" : "rejected") + ", active=" + (active ? active->title : "none") +
               ", ada=" + std::to_string(shown ? shown->session_id : 0) + ", view=" + std::to_string(view));
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "tests/fixtures/v1-parity/row-29";
    wakeRouting(dir);
    scheduledMarks(dir);
    notificationClick(dir);
    std::printf("row 29: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 && g_pass > 0 ? 0 : 1;
}
