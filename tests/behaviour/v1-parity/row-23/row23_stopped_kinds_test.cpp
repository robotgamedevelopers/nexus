// v1 parity, PORTS row 23 (v1.0.69): "stopped" is the person's stop; the old kind splits into turn-ended,
// session-broke and off-duty; the human kind is removed; notify refuses unknown names with the kind list.
//
// Drives v2's homes for the row with the v1 fixture in tests/fixtures/v1-parity/row-23 (see its README for the v1
// source lines of each case):
//   - app/bus/presence.{h,cpp}: kind_name / kind_named (the notify kinds and their order), FriendNotes::changes
//     (what a friend's change tells) and FriendNotes::observe / ready (what a recipient holds, after its kinds off);
//   - app/broker/mcp_server.cpp: build_broker_tool_registry, the MCP surface's nexus_bus_status, whose action must
//     offer notify (v1's notify, notify on <kinds>, notify off <kinds>).
// Kinds are named by string, never by v2's NoteKind enumerators, so the test builds on v2 as it is and fails per case
// where v2 lacks the behaviour. Expected on v2 today: FAIL (see the report, row-23.md).
//
// No real time, sockets or network: times are plain numbers handed to FriendNotes.
#include "app/broker/mcp_server.h"
#include "app/bus/presence.h"

#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifndef ROW23_FIXTURE_DIR
#error "ROW23_FIXTURE_DIR must name tests/fixtures/v1-parity/row-23"
#endif

namespace {

namespace bus = nexus::app::bus;

int g_cases = 0;
int g_failed = 0;

void report(const std::string& id, bool ok, const std::string& want = {}, const std::string& got = {}) {
    ++g_cases;
    if (ok) {
        std::printf("PASS %s\n", id.c_str());
        return;
    }
    ++g_failed;
    std::printf("FAIL %s\n  want: %s\n  got:  %s\n", id.c_str(), want.c_str(), got.c_str());
}

std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            if (s[i + 1] == 'n') { out += '\n'; ++i; continue; }
            if (s[i + 1] == 't') { out += '\t'; ++i; continue; }
        }
        out += s[i];
    }
    return out;
}

std::string shown(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(' ');
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(' ') - b + 1);
}

// Data rows of a fixture file: lines that are not empty and not comments, split on tabs.
std::vector<std::vector<std::string>> rows(const std::string& file) {
    std::ifstream in(std::string(ROW23_FIXTURE_DIR) + "/" + file);
    std::vector<std::vector<std::string>> out;
    if (!in) {
        report("open " + file, false, "the fixture file", "missing");
        return out;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        out.push_back(split(line, '\t'));
    }
    return out;
}

std::vector<std::string> lines(const std::string& file) {
    std::vector<std::string> out;
    for (const auto& r : rows(file)) out.push_back(r[0]);
    return out;
}

// A reading of friend `name` from `state|offline|off_duty|children` (the fixture README's format), with the v1 test's
// model and account.
bus::FriendStatus reading(const std::string& name, const std::string& spec) {
    const auto f = split(spec, '|');
    bus::FriendStatus s;
    s.name = name;
    s.state = f.size() > 0 ? f[0] : "idle";
    s.offline = f.size() > 1 ? f[1] : "";
    s.off_duty = f.size() > 2 && f[2] == "1";
    if (f.size() > 3 && !f[3].empty()) s.children = split(f[3], ',');
    s.model = "opus";
    s.account = "a@example.com";
    return s;
}

std::string v2_kind_list() {
    std::string out;
    for (std::size_t i = 0; i < static_cast<std::size_t>(bus::NoteKind::Count); ++i)
        out += std::string(i ? ", " : "") + bus::kind_name(static_cast<bus::NoteKind>(i));
    return out;
}

// The kinds off a comma list names, or the first name v2 has no kind for.
std::optional<bus::KindsOff> kinds_off(const std::string& list, std::string* unknown) {
    bus::KindsOff off = 0;
    if (list == "-" || list.empty()) return off;
    for (const auto& raw : split(list, ',')) {
        const std::string name = trim(raw);
        const auto k = bus::kind_named(name);
        if (!k) {
            *unknown = name;
            return std::nullopt;
        }
        off |= bus::bit(*k);
    }
    return off;
}

// kinds.txt and removed-kinds.txt: v2's kinds, by name and in order, are v1's; human is no kind.
void test_kinds() {
    const auto want = lines("kinds.txt");
    std::string want_list;
    for (std::size_t i = 0; i < want.size(); ++i) want_list += std::string(i ? ", " : "") + want[i];
    report("K01 kind list and order", v2_kind_list() == want_list, want_list, v2_kind_list());
    for (const auto& name : want) {
        const auto k = bus::kind_named(name);
        report("K02 kind_named(" + name + ")", k && std::string(bus::kind_name(*k)) == name, name,
               k ? bus::kind_name(*k) : "no such kind");
    }
    for (const auto& name : lines("removed-kinds.txt"))
        report("K03 no kind " + name, !bus::kind_named(name), "no such kind",
               bus::kind_named(name) ? "still a kind" : "no such kind");
}

// changes.tsv: what one change of ada's tells, as `kind: line`.
void test_changes() {
    for (const auto& r : rows("changes.tsv")) {
        if (r.size() < 4) { report(r[0], false, "4 columns", std::to_string(r.size())); continue; }
        bus::FriendNotes notes;
        std::string got;
        for (const auto& e : notes.changes({reading("ada", r[1])}, {reading("ada", r[2])}))
            got += std::string(got.empty() ? "" : "\n") + bus::kind_name(e.kind) + ": " + e.line;
        const std::string want = r[3] == "-" ? std::string() : unescape(r[3]);
        report(r[0] + " changes " + r[1] + " -> " + r[2], got == want, shown(want), shown(got));
    }
}

// observe.tsv: what a recipient holds after observe, given the kinds it turned off and whether it relies on ada.
void test_observe() {
    for (const auto& r : rows("observe.tsv")) {
        if (r.size() < 7) { report(r[0], false, "7 columns", std::to_string(r.size())); continue; }
        const std::string& to = r[1];
        std::string unknown;
        const auto off = kinds_off(r[2], &unknown);
        if (!off) {
            report(r[0] + " observe", false, "kinds off " + r[2], "v2 has no kind named \"" + unknown + "\"");
            continue;
        }
        const bool relies = r[3] == "1";
        const auto friends = [&](const std::string& ada) {
            return std::vector<bus::FriendStatus>{reading("ada", ada), reading("bo", "idle|||"),
                                                  reading("cy", "idle|||")};
        };
        const auto offFn = [&](const std::string& who) { return who == to ? *off : bus::KindsOff{0}; };
        const auto reliesFn = [&](const std::string& who, const std::string& about) {
            return relies && who == to && about == "ada";
        };
        bus::FriendNotes notes;
        const std::uint64_t t0 = 1'000'000;
        notes.observe(t0, friends(r[4]), {}, offFn, {}, reliesFn);
        notes.observe(t0 + 1'000, friends(r[5]), {}, offFn, {}, reliesFn);
        std::string got;
        for (const auto& n : notes.ready(to, t0 + 1'000 + bus::kCoalesceMs))
            got += std::string(got.empty() ? "" : "\n") + n;
        const std::string want = r[6] == "-" ? std::string() : unescape(r[6]);
        report(r[0] + " observe " + to + " (" + r[2] + ") " + r[4] + " -> " + r[5], got == want, shown(want),
               shown(got));
    }
}

// notify.tsv: v2's MCP surface offers notify on nexus_bus_status, and every kind each reply names is a v2 kind; the
// refusal lists exactly v2's kinds. (v2 has no notify reply of its own yet to compare whole: see row-23.md.)
void test_notify() {
    bool offered = false;
    std::string actions;
    for (const auto& tool : nexus::app::broker::build_broker_tool_registry(true)) {
        if (tool.name != "nexus_bus_status") continue;
        const auto* props = tool.input_schema.find("properties");
        const auto* action = props ? props->find("action") : nullptr;
        const auto* en = action ? action->find("enum") : nullptr;
        if (en && en->is_array()) {
            for (const auto& v : en->array_val) {
                actions += std::string(actions.empty() ? "" : ",") + v.string_val;
                if (v.string_val == "notify") offered = true;
            }
        } else if (action) {
            // a free-form action string: the bridge decides; not counted as offered
            actions = "free-form";
        }
    }
    report("N00 nexus_bus_status offers notify", offered, "an action enum with notify", actions);

    const std::string kinds = v2_kind_list();
    for (const auto& r : rows("notify.tsv")) {
        if (r.size() < 4) { report(r[0], false, "4 columns", std::to_string(r.size())); continue; }
        const std::string want = unescape(r[3]);
        const std::string refusal = "No kind named \"";
        if (want.compare(0, refusal.size(), refusal) == 0) {
            const auto end = want.find('"', refusal.size());
            const std::string name = want.substr(refusal.size(), end - refusal.size());
            const std::string got = bus::kind_named(name)
                ? "\"" + name + "\" is a kind in v2"
                : "No kind named \"" + name + "\". The kinds: " + kinds + ".";
            report(r[0] + " " + r[2], got == want, shown(want), shown(got));
            continue;
        }
        // A reply: every kind it names is a v2 kind (the reply's lists are kind names, comma separated).
        std::string unknown;
        bool ok = true;
        for (const auto& part : split(want, '\n')) {
            const auto colon = part.find(": ");
            if (colon == std::string::npos) continue;
            std::string list = part.substr(colon + 2);
            if (!list.empty() && list.back() == '.') list.pop_back();
            if (list == "none") continue;
            if (!kinds_off(list, &unknown)) { ok = false; break; }
        }
        report(r[0] + " " + r[2] + " (kinds named)", ok, shown(want), ok ? "every kind known" :
               "v2 has no kind named \"" + unknown + "\"");
    }
}

}  // namespace

#include "../common/parity_line.h"
int main() {
    test_kinds();
    test_changes();
    test_observe();
    test_notify();
    std::printf("row 23: %d of %d cases failed\n", g_failed, g_cases);
    parity_line("v1_parity_row23_test", g_cases - g_failed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
