// Generates tests/fixtures/v1-parity/notices/notes.jsonl by running v1's own FriendNotes (release v1.0.80,
// src/sync/friend_notes.{h,cpp}) over synthetic scenarios: the expected outputs are what v1 says, never transcribed.
//
// Build against a v1 checkout (release v1.0.80, 6f6b54693; first run at main 01058c7a), from its root:
//   c++ -std=c++20 -I src -I . tests/fixtures/v1-parity/notices/gen_v1_notes_fixture.cpp src/sync/friend_notes.cpp \
//       -o /tmp/gen_v1_notes && /tmp/gen_v1_notes > notes.jsonl
// friend_notes.cpp needs only friend_notes.h and the inline busSentLine of src/sync/bus_peer.h.
//
// Every name, account, id and time here is invented. Each output line is one scenario:
//   {"id", "cites", "steps":[...]}; a step is one of
//   observe  {now, ais:[status], stuck:[msg], landed:[msg], off:{ai:[kind]}, relies_on:[[to, about]]}
//   ready    {to, now, expect:[note]}         FriendNotes::ready: what `to` would be given now
//   given    {to, now}                        FriendNotes::given: delivered with the turn it rode on
//   to_wake  {working:[ai], expect:[ai]}      FriendNotes::toWake: who a joining AI wakes
//   turned_off {to, off:[kind]}               FriendNotes::turnedOff: the kinds `to` now has off
//   returned {now, sender, to}                FriendNotes::returned: a message to a removed AI came back
#include "sync/friend_notes.h"

#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace nexus::sync;

namespace {

std::string q(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\t': o += "\\t"; break;
        case '\r': o += "\\r"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else o += static_cast<char>(c);
        }
    }
    return o + "\"";
}

std::string arr(const std::vector<std::string>& v) {
    std::string o = "[";
    for (std::size_t i = 0; i < v.size(); ++i) o += (i ? "," : "") + q(v[i]);
    return o + "]";
}

// The fields of a reading that FriendNotes reads; defaults left out.
std::string status(const FriendStatus& f) {
    std::string o = "{\"name\":" + q(f.name) + ",\"state\":" + q(f.state);
    if (f.pips) o += ",\"pips\":" + std::to_string(f.pips);
    if (!f.children.empty()) o += ",\"children\":" + arr(f.children);
    if (!f.goal.empty()) o += ",\"goal\":" + q(f.goal);
    if (!f.model.empty()) o += ",\"model\":" + q(f.model);
    if (!f.effort.empty()) o += ",\"effort\":" + q(f.effort);
    if (!f.harness.empty()) o += ",\"harness\":" + q(f.harness);
    if (!f.account.empty()) o += ",\"account\":" + q(f.account);
    if (f.outOfCredits) o += ",\"out_of_credits\":true";
    if (f.resetAt) o += ",\"reset_at\":" + std::to_string(f.resetAt);
    if (f.leastLeft) o += ",\"least_left\":" + std::to_string(*f.leastLeft);
    if (f.restartsToday) o += ",\"restarts_today\":" + std::to_string(f.restartsToday);
    if (f.contextResets) o += ",\"context_resets\":" + std::to_string(f.contextResets);
    if (!f.offline.empty()) o += ",\"offline\":" + q(f.offline);
    if (f.offDuty) o += ",\"off_duty\":true";
    if (f.blocked) o += ",\"blocked\":true";
    return o + "}";
}

std::string msgs(const std::vector<Undelivered>& v) {
    std::string o = "[";
    for (std::size_t i = 0; i < v.size(); ++i)
        o += std::string(i ? "," : "") + "{\"id\":" + q(v[i].id) + ",\"sender\":" + q(v[i].sender) +
             ",\"recipient\":" + q(v[i].recipient) + "}";
    return o + "]";
}

std::vector<std::string> kindsOf(KindsOff off) {
    std::vector<std::string> out;
    for (unsigned i = 0; i < static_cast<unsigned>(NoteKind::Count); ++i)
        if (off & bit(static_cast<NoteKind>(i))) out.push_back(kindName(static_cast<NoteKind>(i)));
    return out;
}

// One scenario: drives a FriendNotes and records each step with v1's answer.
struct Scenario {
    std::string id, cites;
    FriendNotes notes;
    std::map<std::string, KindsOff> off;
    std::set<std::pair<std::string, std::string>> relies;
    std::vector<std::string> steps;

    Scenario(std::string i, std::string c) : id(std::move(i)), cites(std::move(c)) {}

    void observe(std::uint64_t now, const std::vector<FriendStatus>& ais, const std::vector<Undelivered>& stuck = {},
                 const std::vector<Undelivered>& landed = {}) {
        std::string s = "{\"op\":\"observe\",\"now\":" + std::to_string(now) + ",\"ais\":[";
        for (std::size_t i = 0; i < ais.size(); ++i) s += (i ? "," : "") + status(ais[i]);
        s += "]";
        if (!stuck.empty()) s += ",\"stuck\":" + msgs(stuck);
        if (!landed.empty()) s += ",\"landed\":" + msgs(landed);
        std::string offs;
        for (const auto& [ai, k] : off)
            if (k) offs += std::string(offs.empty() ? "" : ",") + q(ai) + ":" + arr(kindsOf(k));
        if (!offs.empty()) s += ",\"off\":{" + offs + "}";
        if (!relies.empty()) {
            s += ",\"relies_on\":[";
            bool first = true;
            for (const auto& [to, about] : relies) s += std::string(first ? "" : ",") + arr({to, about}), first = false;
            s += "]";
        }
        steps.push_back(s + "}");
        const auto offOf = [this](const std::string& n) { auto it = off.find(n); return it == off.end() ? 0u : it->second; };
        const auto reliesOn = [this](const std::string& to, const std::string& about) { return relies.contains({to, about}); };
        notes.observe(now, ais, stuck, offOf, landed, reliesOn);
    }
    std::vector<std::string> ready(const std::string& to, std::uint64_t now) {
        auto got = notes.ready(to, now);
        steps.push_back("{\"op\":\"ready\",\"to\":" + q(to) + ",\"now\":" + std::to_string(now) + ",\"expect\":" + arr(got) + "}");
        return got;
    }
    void given(const std::string& to, std::uint64_t now) {
        steps.push_back("{\"op\":\"given\",\"to\":" + q(to) + ",\"now\":" + std::to_string(now) + "}");
        notes.given(to, now);
    }
    void toWake(const std::set<std::string>& working) {
        auto got = notes.toWake([&](const std::string& n) { return working.contains(n); });
        steps.push_back("{\"op\":\"to_wake\",\"working\":" + arr({working.begin(), working.end()}) + ",\"expect\":" + arr(got) + "}");
    }
    void turnedOff(const std::string& to, KindsOff k) {
        off[to] = k;
        steps.push_back("{\"op\":\"turned_off\",\"to\":" + q(to) + ",\"off\":" + arr(kindsOf(k)) + "}");
        notes.turnedOff(to, k);
    }
    void returned(std::uint64_t now, const std::string& sender, const std::string& to) {
        steps.push_back("{\"op\":\"returned\",\"now\":" + std::to_string(now) + ",\"sender\":" + q(sender) + ",\"to\":" + q(to) + "}");
        notes.returned(now, sender, to);
    }
    void emit() const {
        std::string s = "{\"id\":" + q(id) + ",\"cites\":" + q(cites) + ",\"steps\":[";
        for (std::size_t i = 0; i < steps.size(); ++i) s += (i ? "," : "") + steps[i];
        std::puts((s + "]}").c_str());
    }
};

FriendStatus ai(const std::string& name, const std::string& state) {
    FriendStatus f;
    f.name = name;
    f.state = state;
    f.model = "opus";
    f.harness = "claude";
    f.account = name + "@example.test";
    return f;
}

constexpr std::uint64_t T0 = 1'796'000'000'000;   // 2026-11-30T00:53:20Z
constexpr std::uint64_t W = kCoalesceMs;

} // namespace

int main() {
    std::vector<Scenario> all;
    const auto add = [&](const std::string& id, const std::string& cites, const std::function<void(Scenario&)>& body) {
        all.emplace_back(id, cites);
        body(all.back());
    };

    add("first-reading-tells-nothing", "friend_notes.cpp:286-293", [](Scenario& s) {
        auto ada = ai("ada", "working"), bo = ai("bo", "idle");
        ada.leastLeft = 3;
        s.observe(T0, {ada, bo});
        s.ready("bo", T0 + W);
    });
    add("working", "friend_notes.cpp:198-201,349-370", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.state = "working";
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);           // gathering: under kCoalesceMs since the first held
        s.ready("bo", T0 + 1000 + W - 1);
        s.ready("bo", T0 + 1000 + W);
        s.ready("ada", T0 + 1000 + W);      // never to the AI it is about
    });
    add("turn-ended", "friend_notes.cpp:202-205", [](Scenario& s) {
        auto ada = ai("ada", "working"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.state = "idle";
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("flips-collapse", "friend_notes.cpp:28-34,326-337", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        for (int i = 0; i < 5; ++i) {
            ada.state = i % 2 ? "idle" : "working";
            s.observe(T0 + 1000 * (i + 1), {ada, bo});
        }
        s.ready("bo", T0 + 1000 + W);
    });
    add("pips-and-children-tell-nothing", "friend_notes.cpp:195-197", [](Scenario& s) {
        auto ada = ai("ada", "working"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.pips = 4;
        ada.children = {"review", ""};
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("session-broke-driver-down", "friend_notes.cpp:135-144,206-210,99-102", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.state = "down";
        ada.offline = "driver down since 2026-11-30T00:53:21Z: its harness exited with status 1";
        ada.children = {"review"};
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);           // immediate: no coalescing wait
    });
    add("session-broke-down-no-cause", "friend_notes.cpp:142-144", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.state = "down";
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
    });
    add("session-broke-signed-out", "friend_notes.cpp:118-120,145-147", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.offline = "signed out of ada@example.test";
        ada.children = {"a", "b"};
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
    });
    add("off-duty", "friend_notes.cpp:151-153,211-215", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.offDuty = true;
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
        s.given("bo", T0 + 1000);
        ada.offDuty = false;
        s.observe(T0 + 2000, {ada, bo});
        s.ready("bo", T0 + 2000);
    });
    add("stopped-begins-and-ends", "friend_notes.cpp:188-194", [](Scenario& s) {
        auto ada = ai("ada", "working"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.state = "stopped";              // the person's stop: never a turn ending
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
        s.given("bo", T0 + 1000 + W);
        ada.state = "working";              // the person's prompt ends it and opens a turn
        s.observe(T0 + 2000 + W, {ada, bo});
        s.ready("bo", T0 + 2000 + 2 * W);
    });
    add("credits-out-with-reset", "friend_notes.cpp:36-39,135-141,217-223", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.outOfCredits = true;
        ada.resetAt = 1'796'010'000;        // 2026-11-30T03:40:00Z
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
    });
    add("credits-out-no-reset-no-account", "friend_notes.cpp:36-39,138-141", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        ada.account.clear();
        s.observe(T0, {ada, bo});
        ada.outOfCredits = true;
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
    });
    add("credits-zero-percent", "friend_notes.cpp:224-235", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        ada.leastLeft = 40;
        s.observe(T0, {ada, bo});
        ada.leastLeft = 0;
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
        s.given("bo", T0 + 1000);
        ada.outOfCredits = true;            // told 0% already: going out is not told again
        s.observe(T0 + 2000, {ada, bo});
        s.ready("bo", T0 + 2000);
    });
    add("credits-low-once-until-back-above", "friend_notes.cpp:244-250", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        ada.leastLeft = 50;
        s.observe(T0, {ada, bo});
        ada.leastLeft = 7;
        s.observe(T0 + 1000, {ada, bo});
        ada.leastLeft = 4;                  // still low: not again
        s.observe(T0 + 2000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
        s.given("bo", T0 + 1000 + W);
        ada.leastLeft = 60;
        s.observe(T0 + 2000 + W, {ada, bo});
        ada.leastLeft = 9;
        ada.account.clear();
        s.observe(T0 + 3000 + W, {ada, bo});
        s.ready("bo", T0 + 3000 + 2 * W);
    });
    add("online-after-down", "friend_notes.cpp:236-243", [](Scenario& s) {
        auto ada = ai("ada", "down"), bo = ai("bo", "idle");
        ada.offline = "driver down since 2026-11-30T00:50:00Z: its harness exited with status 1";
        s.observe(T0, {ada, bo});
        ada.state = "idle";
        ada.offline.clear();
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
    });
    add("online-credits-again", "friend_notes.cpp:236-243", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        ada.outOfCredits = true;
        s.observe(T0, {ada, bo});
        ada.outOfCredits = false;
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
    });
    add("online-not-when-stopped", "friend_notes.cpp:238-243", [](Scenario& s) {
        auto ada = ai("ada", "down"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.state = "stopped";
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("account", "friend_notes.cpp:251-252", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.account = "team@example.test";
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("model-and-effort", "friend_notes.cpp:253-259", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.model = "sonnet";
        s.observe(T0 + 1000, {ada, bo});
        ada.effort = "high";
        s.observe(T0 + 2000, {ada, bo});
        ada.model = "haiku";
        ada.effort = "low";
        s.observe(T0 + 3000, {ada, bo});
        ada.model.clear();
        s.observe(T0 + 4000, {ada, bo});
        ada.effort.clear();
        s.observe(T0 + 5000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("model-not-while-configured", "friend_notes.cpp:253,269", [](Scenario& s) {
        auto ada = ai("ada", "configured"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.model = "sonnet";
        ada.goal = "ship the parser";
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("goal-set-and-cleared", "friend_notes.cpp:269-270", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.goal = "port the parser to the new engine";
        s.observe(T0 + 1000, {ada, bo});
        ada.goal.clear();
        s.observe(T0 + 2000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("compaction", "friend_notes.cpp:271-272", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.contextResets = 1;
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("ai-added", "friend_notes.cpp:180-186,318-321,351-352,399-404", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "working");
        s.observe(T0, {ada, bo});
        auto cy = ai("cy", "configured");
        auto dee = ai("dee", "configured");
        dee.harness.clear();
        dee.model.clear();
        ada.state = "working";
        s.observe(T0 + 1000, {ada, bo, cy});
        s.toWake({"bo"});
        s.ready("bo", T0 + 1000);           // its own note, at once, before the held ones
        s.ready("bo", T0 + 1000 + W);
        s.observe(T0 + 2000 + W, {ada, bo, cy, dee});
        s.ready("cy", T0 + 2000 + W);
    });
    add("ai-removed", "friend_notes.cpp:276-277,307", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        s.observe(T0 + 1000, {bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("ai-removed-messages-returned", "friend_notes.cpp:382-397", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        s.returned(T0 + 1000, "bo", "cy");
        s.ready("bo", T0 + 1000 + W);
        s.returned(T0 + 2000, "bo", "cy");
        s.ready("bo", T0 + 1000 + W);
    });
    add("restart", "friend_notes.cpp:273-274", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.restartsToday = 1;
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);           // immediate? no: a restart alone waits the window
        s.ready("bo", T0 + 1000 + W);
    });
    add("restarts-collapse", "friend_notes.cpp:57-97 (restarts only)", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.restartsToday = 1;
        s.observe(T0 + 1000, {ada, bo});
        ada.restartsToday = 2;
        s.observe(T0 + 2000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("outages-collapse", "friend_notes.cpp:41-97,357-368", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        std::uint64_t now = T0;
        s.observe(now, {ada, bo});
        for (int i = 0; i < 3; ++i) {
            auto down = ada;
            down.state = "down";
            down.offline = "driver down since 2026-11-30T00:5" + std::to_string(4 + i) + ":00Z: " +
                           (i == 0 ? "its harness exited with status 1" : "the harness ended the turn early");
            s.observe(now += 60'000, {down, bo});
            ++ada.restartsToday;
            s.observe(now += 1'000, {ada, bo});
            if (i == 1) {
                ada.model = "sonnet";
                s.observe(now += 1'000, {ada, bo});
            }
        }
        s.ready("bo", now);
        auto down = ada;
        down.state = "down";
        down.offline = "driver down since 2026-11-30T01:00:00Z: starts held after 3 failed starts";
        s.observe(now += 60'000, {down, bo});
        s.ready("bo", now);
    });
    add("outage-once-told-as-it-came", "friend_notes.cpp:72", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        auto down = ada;
        down.state = "down";
        down.offline = "driver down since 2026-11-30T00:54:00Z: its harness exited with status 1";
        s.observe(T0 + 60'000, {down, bo});
        s.observe(T0 + 61'000, {ada, bo});
        s.ready("bo", T0 + 61'000);
    });
    add("blocked-and-past", "friend_notes.cpp:154-156,260-268", [](Scenario& s) {
        auto ada = ai("ada", "working"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.blocked = true;
        ada.children = {"x"};
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000);
        s.given("bo", T0 + 1000);
        ada.blocked = false;
        s.observe(T0 + 2000, {ada, bo});
        s.ready("bo", T0 + 2000);
    });
    add("delivery-stuck-then-landed", "friend_notes.cpp:294-305,310-311", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "working"), cy = ai("cy", "idle");
        s.observe(T0, {ada, bo, cy});
        const Undelivered m{"nx-7-0123456789abcdef0123456789abcdef", "ada", "bo"};
        s.observe(T0 + 1000, {ada, bo, cy}, {m});
        s.observe(T0 + 2000, {ada, bo, cy}, {m});        // once
        s.ready("ada", T0 + 1000 + W);
        s.ready("cy", T0 + 1000 + W);                     // only to its sender
        s.ready("bo", T0 + 1000 + W);
        s.given("ada", T0 + 1000 + W);
        const Undelivered never{"nx-8-fedcba9876543210fedcba9876543210", "ada", "bo"};
        s.observe(T0 + 2000 + W, {ada, bo, cy}, {}, {m, never});   // never told stuck: tells nothing landing
        s.ready("ada", T0 + 2000 + 2 * W);
    });
    add("wake-from-others-tells-nothing", "friend_notes.h:83-90; friend_notes.cpp:12-14", [](Scenario& s) {
        s.off["bo"] = bit(NoteKind::WakeFromOthers);
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.goal = "write the fixtures";
        s.observe(T0 + 1000, {ada, bo});
        s.ready("bo", T0 + 1000 + W);
    });
    add("muted-kind-dropped-before-held", "friend_notes.cpp:312-317", [](Scenario& s) {
        s.off["bo"] = bit(NoteKind::Working) | bit(NoteKind::Model);
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle"), cy = ai("cy", "idle");
        s.observe(T0, {ada, bo, cy});
        ada.state = "working";
        ada.model = "sonnet";
        s.observe(T0 + 1000, {ada, bo, cy});
        s.ready("bo", T0 + 1000 + W);
        s.ready("cy", T0 + 1000 + W);
    });
    add("relied-on-overrides-mute", "friend_notes.cpp:313-317", [](Scenario& s) {
        s.off["bo"] = bit(NoteKind::SessionBroke) | bit(NoteKind::Blocked);
        s.off["cy"] = bit(NoteKind::SessionBroke) | bit(NoteKind::Blocked);
        s.relies.insert({"bo", "ada"});
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle"), cy = ai("cy", "idle");
        s.observe(T0, {ada, bo, cy});
        ada.state = "down";
        s.observe(T0 + 1000, {ada, bo, cy});
        s.ready("bo", T0 + 1000);
        s.ready("cy", T0 + 1000);
    });
    add("turned-off-lets-held-go", "friend_notes.cpp:406-412", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.goal = "one";
        ada.contextResets = 1;
        s.observe(T0 + 1000, {ada, bo});
        s.turnedOff("bo", bit(NoteKind::Goal));
        s.ready("bo", T0 + 1000 + W);
        s.turnedOff("bo", bit(NoteKind::Goal) | bit(NoteKind::Compaction));
        s.ready("bo", T0 + 1000 + W);
    });
    add("given-only-once-ready", "friend_notes.cpp:376-380", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        ada.contextResets = 1;
        s.observe(T0 + 1000, {ada, bo});
        s.given("bo", T0 + 1000);           // before the window: kept
        s.ready("bo", T0 + 1000 + W);
        s.given("bo", T0 + 1000 + W);
        s.ready("bo", T0 + 1000 + W);
    });
    add("immediate-carries-the-held", "friend_notes.cpp:99-102", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle"), cy = ai("cy", "idle");
        s.observe(T0, {ada, bo, cy});
        cy.goal = "tidy the docs";
        s.observe(T0 + 1000, {ada, bo, cy});
        ada.offDuty = true;
        s.observe(T0 + 2000, {ada, bo, cy});
        s.ready("bo", T0 + 2000);
    });
    add("overflow-lets-earlier-go", "friend_notes.cpp:339-342,355", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle");
        s.observe(T0, {ada, bo});
        for (int i = 1; i <= 53; ++i) {
            ada.goal = "step " + std::to_string(i);
            s.observe(T0 + 1000 * i, {ada, bo});
        }
        s.ready("bo", T0 + 1000 + W);
    });
    add("several-friends-in-order", "friend_notes.cpp:171-279,349-372", [](Scenario& s) {
        auto ada = ai("ada", "idle"), bo = ai("bo", "idle"), cy = ai("cy", "idle");
        s.observe(T0, {ada, bo, cy});
        cy.model = "sonnet";
        ada.goal = "fix the build";
        s.observe(T0 + 1000, {ada, bo, cy});
        cy.contextResets = 2;
        s.observe(T0 + 2000, {ada, bo, cy});
        s.ready("bo", T0 + 1000 + W);
    });

    for (const auto& sc : all) sc.emit();
    return 0;
}
