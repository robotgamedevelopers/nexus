// v1-parity acceptance, PORTS row 24 (v1.0.66, PR #1316, main e0d6d181b; behaviour as at main 01058c7a).
//
// v1: a timed message delivered at least a minute after it was due is marked
//   "OVERDUE: due <due> (<late> ago; set <posted>)"
// before its own envelope, a lone one included (no "[1 of 1]", its own one-message head), and every overdue line of a
// batch carries the set time too. A timer is never overdue; a note under a minute late comes as it always did.
//
// v2 home: app/bus (BusEngine::schedule, BusEngine::tick -> format_wake_prompt). Each case in
// tests/fixtures/v1-parity/row-24/<case>/ schedules its wake-N.env at 2026-12-01T18:00:00Z on a ManualClock, sets the
// clock to `now` (the server was down, nothing ticked between), ticks once, and reads the prompts the bus stored for
// the recipient's session. {idN} in a fixture is the id the bus gave wake N.
//   prompt.prefix   exact: the one timed prompt starts with it (up to the envelope's random mark)
//   prompt.contains each line must appear in some timed prompt
//   prompt.absent   no line may appear in any timed prompt
// Fixture text escapes: \n is a line break, \\ a backslash. No real time, sockets or network.
#include "bus.h"
#include "../common/v1_check.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

constexpr std::uint64_t kT0 = 1796148000000ull; // 2026-12-01T18:00:00Z, every fixture's `posted`

void check(bool ok, const std::string& what) { CHECK_V1(ok, what); }

bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream s;
    s << in.rdbuf();
    out = s.str();
    return true;
}

std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char c = s[++i];
            out += c == 'n' ? '\n' : c;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::vector<std::string> lines(const std::string& path) {
    std::string text;
    std::vector<std::string> out;
    if (!readFile(path, text)) return out;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);)
        if (!l.empty()) out.push_back(unescape(l));
    return out;
}

std::map<std::string, std::string> env(const std::string& path) {
    std::map<std::string, std::string> out;
    std::string text;
    readFile(path, text);
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);)
        if (const auto eq = l.find('='); eq != std::string::npos) out[l.substr(0, eq)] = l.substr(eq + 1);
    return out;
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    for (std::size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
    return s;
}

void runCase(const std::string& dir, const std::string& name) {
    MemoryStoreBackend store;
    ManualClock clock(kT0);
    BuiltinSecretScanner scanner;
    struct Sink final : WakeSink {
        WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                       "vt-" + std::to_string(req.expected_attempt), {}};
        }
        ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
            return ReconcileProbe::ConfirmedAccepted;
        }
    } sink;
    BusEngine bus(store, clock, scanner, sink);
    const std::string c = name + ": ";
    v1p::Case kase(name);
    SETUP(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, c + "init_home");
    SETUP(bus.add_ai("ada").ok, c + "add ada");
    std::uint64_t sid = 0;
    SETUP(bus.open_session("ada", sid, {}, "local", true).ok, c + "open ada's session");

    std::map<std::string, std::string> ids; // "{id1}" -> the bus's id
    for (int n = 1;; ++n) {
        const std::string path = dir + "/wake-" + std::to_string(n) + ".env";
        std::string probe;
        if (!readFile(path, probe)) break;
        auto w = env(path);
        SETUP(parse_utc(w["posted"]).value_or(0) == kT0, c + "fixture posted time is kT0");
        const ScheduleReceipt r =
            bus.schedule(ScheduleRequest{sid, w["from"], w["to"], w["subject"], w["body"], "", w["in"], w["every"], w["key"]});
        check(r.status.ok, c + "schedule wake " + std::to_string(n) + ": " + r.status.message);
        ids["{id" + std::to_string(n) + "}"] = r.id;
    }
    const auto nowLines = lines(dir + "/now");
    const auto now = nowLines.empty() ? std::nullopt : parse_utc(nowLines.front());
    SETUP(now.has_value(), c + "fixture `now` parses");
    clock.set(now.value_or(kT0));
    (void)bus.tick();

    std::vector<std::string> prompts;
    for (const BusMessage& m : bus.messages_for_session(sid))
        if (m.from_timer) prompts.push_back(m.prompt);
    check(!prompts.empty(), c + "the due wake was delivered to ada's session");
    const auto sub = [&](std::string s) {
        for (const auto& [k, v] : ids) s = replaceAll(s, k, v);
        return s;
    };
    const auto anyHas = [&](const std::string& needle) {
        for (const auto& p : prompts)
            if (p.find(needle) != std::string::npos) return true;
        return false;
    };

    std::string prefixText;
    if (readFile(dir + "/prompt.prefix", prefixText)) {
        while (!prefixText.empty() && prefixText.back() == '\n') prefixText.pop_back();
        const std::string want = sub(unescape(prefixText));
        check(prompts.size() == 1, c + "one overdue wake comes alone, one prompt");
        const bool ok = !prompts.empty() && prompts.front().compare(0, want.size(), want) == 0;
        check(ok, c + "prompt starts as v1's lone overdue prompt\n  want prefix: " + want + "\n  got:         " +
                      (prompts.empty() ? std::string("(none)") : prompts.front().substr(0, want.size() + 80)));
    }
    for (const auto& l : lines(dir + "/prompt.contains")) {
        const std::string needle = sub(l);
        check(anyHas(needle), c + "prompt has: " + needle);
    }
    for (const auto& l : lines(dir + "/prompt.absent")) {
        const std::string needle = sub(l);
        check(!anyHas(needle), c + "prompt lacks: " + needle);
    }
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row_24");
    // An overdue message does not say how late it is (row 2.7).
    v1p::expected_fail({
        {"01-lone-2h40m-late", "an overdue message does not say how late it is"},
        {"02-lone-seconds-dropped-1h30m45s", "an overdue message does not say how late it is"},
        {"03-lone-hours-and-seconds-2h0m5s", "an overdue message does not say how late it is"},
        {"04-lone-whole-days-2d", "an overdue message does not say how late it is"},
        {"05-lone-threshold-exactly-1m", "an overdue message does not say how late it is"},
        {"08-two-overdue-each-says-set", "an overdue message does not say how late it is"},
    });
    SETUP(argc == 2, std::string("usage: ") + argv[0] + " <tests/fixtures/v1-parity/row-24>");
    const std::string root = argv[1];
    std::vector<std::string> cases;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
        const std::string n = e.path().filename().string();
        if (e.is_directory() && !n.empty() && n[0] >= '0' && n[0] <= '9') cases.push_back(n);
    }
    std::sort(cases.begin(), cases.end());
    SETUP(!cases.empty(), "no cases under " + root);
    // Each case's bus and store live in runCase, so all are torn down before finish().
    for (const auto& name : cases) runCase(root + "/" + name, name);
    return v1p::finish();
}
