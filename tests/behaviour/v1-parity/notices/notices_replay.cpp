// The replay seam of notices_parity_test.cpp over v2's own objects: one scenario (a line of notes.jsonl or
// prompt.jsonl) on stdin, {"results":[...]} on stdout, one entry per step that carries "expect". notes.jsonl drives
// bus::FriendNotes; prompt.jsonl opens turns with the real DriverSessionManager over a scripted driver
// (app/tests/friends_rig.h) and reads what was written to it and what the conversation keeps. An op v2 has no answer
// for gets what v2 does, never v1's words.
#include "app/tests/friends_rig.h"

#include "app/broker/json.h"

#include <algorithm>
#include <iostream>
#include <iterator>
#include <set>

namespace {

using namespace nexus::app;
using broker::JsonValue;

std::string str(const JsonValue& v, const char* key) {
    std::string out;
    v.get_string(key, out);
    return out;
}
std::uint64_t num(const JsonValue& v, const char* key) {
    const auto* n = v.find(key);
    return n != nullptr && n->is_number() ? static_cast<std::uint64_t>(n->as_double()) : 0;
}
bool flag(const JsonValue& v, const char* key) {
    bool out = false;
    v.get_bool(key, out);
    return out;
}
std::vector<std::string> strings(const JsonValue* v) {
    std::vector<std::string> out;
    if (v != nullptr) {
        for (const auto& s : v->array_val) out.push_back(s.string_val);
    }
    return out;
}
JsonValue list(const std::vector<std::string>& items) {
    JsonValue out;
    out.kind = broker::JsonKind::array_v;
    for (const auto& s : items) out.array_val.push_back(JsonValue::make_string(s));
    return out;
}

bus::FriendStatus status(const JsonValue& v) {
    bus::FriendStatus f;
    f.name = str(v, "name");
    f.state = str(v, "state");
    f.children = strings(v.find("children"));
    f.goal = str(v, "goal");
    f.model = str(v, "model");
    f.effort = str(v, "effort");
    f.harness = str(v, "harness");
    f.account = str(v, "account");
    f.out_of_credits = flag(v, "out_of_credits");
    f.reset_at = num(v, "reset_at");
    if (v.find("least_left") != nullptr) f.least_left = static_cast<unsigned>(num(v, "least_left"));
    f.restarts_today = static_cast<unsigned>(num(v, "restarts_today"));
    f.context_resets = static_cast<unsigned>(num(v, "context_resets"));
    f.pips = static_cast<std::uint32_t>(num(v, "pips"));
    f.offline = str(v, "offline");
    f.off_duty = flag(v, "off_duty");
    f.blocked = flag(v, "blocked");
    return f;
}

std::vector<bus::Undelivered> messages(const JsonValue* v) {
    std::vector<bus::Undelivered> out;
    if (v != nullptr) {
        for (const auto& m : v->array_val) out.push_back({str(m, "id"), str(m, "sender"), str(m, "recipient")});
    }
    return out;
}

bus::KindsOff kinds(const JsonValue* v) {
    bus::KindsOff off = 0;
    for (const auto& name : strings(v)) {
        if (const auto kind = bus::kind_named(name)) off |= bus::bit(*kind);
    }
    return off;
}

std::vector<JsonValue> replay_notes(const JsonValue& steps) {
    std::vector<JsonValue> results;
    bus::FriendNotes notes;
    for (const auto& s : steps.array_val) {
        const std::string op = str(s, "op");
        if (op == "observe") {
            std::vector<bus::FriendStatus> ais;
            for (const auto& a : s.find("ais")->array_val) ais.push_back(status(a));
            std::set<std::pair<std::string, std::string>> relies;
            if (const auto* pairs = s.find("relies_on"); pairs != nullptr) {
                for (const auto& p : pairs->array_val) relies.emplace(p.array_val[0].string_val, p.array_val[1].string_val);
            }
            const auto* off = s.find("off");
            notes.observe(num(s, "now"), ais, messages(s.find("stuck")),
                          [&](const std::string& ai) { return off == nullptr ? 0 : kinds(off->find(ai)); },
                          messages(s.find("landed")),
                          [&](const std::string& to, const std::string& about) { return relies.count({to, about}) != 0; });
        } else if (op == "ready") {
            results.push_back(list(notes.ready(str(s, "to"), num(s, "now"))));
        } else if (op == "given") {
            notes.given(str(s, "to"), num(s, "now"));
        } else if (op == "to_wake") {
            const auto working = strings(s.find("working"));
            results.push_back(list(notes.to_wake([&](const std::string& ai) {
                return std::find(working.begin(), working.end(), ai) != working.end();
            })));
        } else if (op == "turned_off") {
            notes.turned_off(str(s, "to"), kinds(s.find("off")));
        } else if (op == "returned") {
            notes.returned(num(s, "now"), str(s, "sender"), str(s, "to"));
        }
    }
    return results;
}

JsonValue replay_prompt(const JsonValue& c) {
    const std::string op = str(c, "op"), text = str(c, "text");
    auto notes = strings(c.find("notes"));
    if (op == "wake_message") {
        JsonValue out;
        out.kind = broker::JsonKind::object_v;
        const std::string shown = bus::friend_wake_shown(notes);
        const auto line = shown.find('\n');
        out.set("sender", JsonValue::make_string(shown.substr(0, line)));
        out.set("display_body", JsonValue::make_string(shown.substr(line + 1)));
        out.set("body", JsonValue::make_string(bus::friend_wake_prompt(notes)));
        return out;
    }
    if (op == "rides_on" && notes.empty()) notes = {"Your friends since your last turn:\n- ada started working."};
    friends_rig::Rig rig;
    rig.add("bo");
    bool taken = false;
    if (flag(c, "turn_running") || num(c, "queued") != 0) (void)rig.person("bo", "earlier");
    for (std::uint64_t i = 0; i < num(c, "queued"); ++i) (void)rig.person("bo", "queued");
    rig.sessions->set_turn_rider([&](const std::string&, const std::string&) {
        return drivers::TurnRider{bus::friend_notes_block(notes), [&] { taken = true; }};
    });
    rig.log("bo").refuse_writes = flag(c, "commit_refused");
    const auto st = rig.sessions->submit_prompt(rig.id("bo"), text, nullptr, str(c, "kind") == "bus-message",
                                                rig.clock.now_ms());
    if (op == "rides_on") {
        if (!st.is_ok() && !taken) return JsonValue::make_string("kept");
        return JsonValue::make_bool(taken);
    }
    if (op == "conversation_entry") {
        const auto& items = rig.snap("bo").transcript;
        return JsonValue::make_string(items.empty() ? std::string() : items.back().text);
    }
    drivers::proto::ServerMessage sent;
    if (rig.log("bo").written.empty() || !drivers::proto::decode_server_message(rig.log("bo").written.back(), sent).is_ok())
        return JsonValue::make_string("nothing was sent");
    const auto* send = std::get_if<drivers::proto::Send>(&sent);
    return JsonValue::make_string(send == nullptr ? std::string("no prompt was sent") : send->prompt);
}

}  // namespace

int main() {
    const std::string line((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    JsonValue scenario;
    std::string why;
    if (!broker::parse_json(line, scenario, why, true, 16u * 1024u * 1024u)) {
        std::cerr << "notices_replay: " << why << "\n";
        return 2;
    }
    JsonValue results;
    results.kind = broker::JsonKind::array_v;
    if (const auto* steps = scenario.find("steps"); steps != nullptr) results.array_val = replay_notes(*steps);
    else results.array_val.push_back(replay_prompt(scenario));
    JsonValue out;
    out.kind = broker::JsonKind::object_v;
    out.set("results", results);
    std::cout << broker::dump_json(out) << "\n";
    return 0;
}
