// Replay hook for tests/behaviour/v1-parity/notices (NEXUS_V2_NOTICES_REPLAY): reads one notes.jsonl case on stdin
// and drives app/bus FriendNotes through its steps (observe, ready, given, to_wake, returned, turned_off), printing
// {"results": [...]} for the fixture to compare. Taken from the compat reviewer's harness (compat-p-notices).
// Exit 3: a prompt.jsonl op with no seam here yet (turn prompt, wake message: engine work); 4: an unmapped field.
#include "app/broker/json.h"
#include "app/bus/presence.h"
#include <cstdio>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <string>
using namespace nexus::app::broker;
namespace bus = nexus::app::bus;

static std::uint64_t num(const JsonValue& o, const char* k) { const JsonValue* v = o.find(k); return v && v->is_number() ? (std::uint64_t)v->as_double() : 0; }
static std::string str(const JsonValue& o, const char* k) { std::string s; o.get_string(k, s); return s; }
static bool flag(const JsonValue& o, const char* k) { bool b = false; o.get_bool(k, b); return b; }
static bus::KindsOff bits(const JsonValue* arr) {
    bus::KindsOff off = 0;
    if (arr && arr->is_array()) for (const auto& v : arr->array_val) if (auto k = bus::kind_named(v.string_val)) off |= bus::bit(*k); else { std::fprintf(stderr, "unknown kind %s\n", v.string_val.c_str()); std::exit(4); }
    return off;
}
static std::vector<bus::Undelivered> undl(const JsonValue* arr) {
    std::vector<bus::Undelivered> out;
    if (arr && arr->is_array()) for (const auto& v : arr->array_val) out.push_back({str(v, "id"), str(v, "sender"), str(v, "recipient")});
    return out;
}
static JsonValue strs(const std::vector<std::string>& v) { JsonValue a = JsonValue::make_array(); for (auto& s : v) a.array_val.push_back(JsonValue::make_string(s)); return a; }

int main() {
    std::string in((std::istreambuf_iterator<char>(std::cin)), {});
    JsonValue c; std::string why;
    if (!parse_json(in, c, why)) { std::fprintf(stderr, "bad input: %s\n", why.c_str()); return 2; }
    const JsonValue* steps = c.find("steps");
    if (!steps) { std::fprintf(stderr, "op %s: the port has no turn-prompt / wake-message / rides-on seam (engine work, for Stella)\n", str(c, "op").c_str()); return 3; }
    std::set<std::string> known = {"name","state","model","harness","account","goal","restarts_today","least_left","offline","children","out_of_credits","context_resets","effort","off_duty","pips","reset_at","blocked"};
    bus::FriendNotes fn;
    JsonValue results = JsonValue::make_array();
    for (const auto& s : steps->array_val) {
        const std::string op = str(s, "op");
        if (op == "observe") {
            std::vector<bus::FriendStatus> ais;
            for (const auto& a : s.find("ais")->array_val) {
                for (const auto& kv : a.object_val) if (!known.count(kv.first)) { std::fprintf(stderr, "unmapped field %s\n", kv.first.c_str()); return 4; }
                bus::FriendStatus f;
                f.name = str(a, "name"); f.state = str(a, "state"); f.model = str(a, "model"); f.harness = str(a, "harness");
                f.account = str(a, "account"); f.goal = str(a, "goal"); f.effort = str(a, "effort"); f.offline = str(a, "offline");
                f.restarts_today = (unsigned)num(a, "restarts_today"); f.context_resets = (unsigned)num(a, "context_resets");
                if (a.find("least_left")) f.least_left = (unsigned)num(a, "least_left");
                f.out_of_credits = flag(a, "out_of_credits"); f.off_duty = flag(a, "off_duty"); f.blocked = flag(a, "blocked");
                f.reset_at = num(a, "reset_at");
                if (const JsonValue* ch = a.find("children")) for (const auto& x : ch->array_val) f.children.push_back(x.string_val);
                // pips: v2's FriendStatus has none (a pips-only change can tell nothing).
                ais.push_back(f);
            }
            std::map<std::string, bus::KindsOff> off;
            if (const JsonValue* o = s.find("off")) for (const auto& kv : o->object_val) off[kv.first] = bits(&kv.second);
            std::set<std::pair<std::string, std::string>> rel;
            if (const JsonValue* r = s.find("relies_on")) for (const auto& p : r->array_val) rel.insert({p.array_val[0].string_val, p.array_val[1].string_val});
            fn.observe(num(s, "now"), ais, undl(s.find("stuck")),
                       [&](const std::string& ai) { auto it = off.find(ai); return it == off.end() ? bus::KindsOff{0} : it->second; },
                       undl(s.find("landed")),
                       [&](const std::string& to, const std::string& about) { return rel.count({to, about}) > 0; });
        } else if (op == "ready") {
            results.array_val.push_back(strs(fn.ready(str(s, "to"), num(s, "now"))));
        } else if (op == "given") {
            fn.given(str(s, "to"), num(s, "now"));
        } else if (op == "to_wake") {
            std::set<std::string> w; for (const auto& x : s.find("working")->array_val) w.insert(x.string_val);
            results.array_val.push_back(strs(fn.to_wake([&](const std::string& ai) { return w.count(ai) > 0; })));
        } else if (op == "returned") {
            fn.returned(num(s, "now"), str(s, "sender"), str(s, "to"));
        } else if (op == "turned_off") {
            fn.turned_off(str(s, "to"), bits(s.find("off")));
        } else { std::fprintf(stderr, "unknown op %s\n", op.c_str()); return 4; }
        if (s.find("expect") && op != "ready" && op != "to_wake") { std::fprintf(stderr, "expect on %s\n", op.c_str()); return 4; }
    }
    JsonValue doc = JsonValue::make_object();
    doc.object_val.emplace_back("results", results);
    std::cout << dump_json(doc) << "\n";
    return 0;
}
