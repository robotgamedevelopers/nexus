// A made-up v1.0.80 server directory whose AIs hold conversations in all five vendors' homes, for the tests of the vendor
// homes, memory and sessions kinds and the engine's first turn after them. Every name, id and text is invented; the
// "sign-ins" are the one canary below.
//
//   alder (admin)  no session
//   ash, aspen     Claude, both on acct-claude, one v1 home between them; cedar Codex; elm Grok; fir Antigravity; maple Muse
//   sessions 1..6  one each, open, in the AI's own home, v1's conversation resumable
//   memories       ash's in v1's directory (a file, one in a directory of it, a link); cedar's named by ais.json
#pragma once

#include "../importer_homes.h"
#include "importer_v1_fixture.h"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace nexus::app::migration::testing {

inline constexpr const char* kSignInCanary = "MADE-UP-SIGN-IN-NEVER-CARRIED";

struct HomeSeat {
    const char* ai;
    const char* provider;
    std::uint64_t session;
    const char* id;    // v1's vendor session id
    const char* said;  // what the conversation's file holds
};
inline constexpr std::array<HomeSeat, 6> kHomeSeats = {{
    {"ash", "claude", 1, "0a51aaaa-1111-4aaa-8aaa-000000000001", "ash planted beans"},
    {"aspen", "claude", 2, "0a52bbbb-2222-4bbb-8bbb-000000000002", "aspen planted peas"},
    {"cedar", "codex", 3, "019a53cc-3333-7ccc-8ccc-000000000003", "cedar planted chard"},
    {"elm", "grok", 4, "019a54dd-4444-7ddd-8ddd-000000000004", "elm planted kale"},
    {"fir", "antigravity", 5, "0a55eeee-5555-4eee-8eee-000000000005", "fir planted leeks"},
    {"maple", "muse", 6, "019a56ff-6666-7fff-8fff-000000000006", "maple planted beets"},
}};

inline std::string home_account(const HomeSeat& s) { return std::string("acct-") + s.provider; }
inline std::string home_of(const std::string& homes, const HomeSeat& s) { return homes + "/" + s.ai; }

// The conversation's file under a home, `dir` being where its harness runs, as v1.0.80 names or recorded it: Claude's
// drivers/claude/src/session-title.ts:160; Codex's and Muse's the "path" of drivers/rpc/fixtures/codex-0.167.2-steer-late.json
// and muse-1.4.25-steer-late.json; Grok's the goal plan's of fixtures/grok-1.0.92-goal-pause.json; Antigravity's the
// overflow file of drivers/rpc/test_project_tools.py:505. Claude's has .claude/ before it in v2's home (in v1's the home is the
// config directory itself).
inline std::string home_conversation(const HomeSeat& s, const std::string& dir) {
    const std::string p = s.provider, id = s.id;
    if (p == "claude") return "projects/" + claude_folder(dir) + "/" + id + ".jsonl";
    if (p == "codex") return ".codex/sessions/2026/12/01/rollout-2026-12-01T10-00-00-" + id + ".jsonl";
    if (p == "grok") return ".grok/sessions/" + grok_folder(dir) + "/" + id + "/goal/plan.md";
    if (p == "antigravity") return ".gemini/antigravity-cli/brain/" + id + "/.system_generated/steps/7/output.txt";
    return ".local/share/muse/sessions/2026/12/01/" + id + "/session.jsonl";
}

inline std::string home_sign_in(const HomeSeat& s) {
    const std::string p = s.provider;
    if (p == "claude") return ".credentials.json";
    if (p == "codex") return ".codex/auth.json";
    if (p == "grok") return ".grok/auth.json";
    if (p == "antigravity") return ".gemini/antigravity-cli/antigravity-oauth-token";
    return ".config/muse/auth.json";
}

// Claude and Codex ran in the AI's directory in v1; Grok, Antigravity and Muse in the account's own room
// (drivers/rpc/nexus_rpc/driver.py:1804).
//
// One session of `s`, working in `dir`, with v1's own conversation in the account's home, a sign-in beside it and a cache.
inline void put_home_session(const std::string& v1, const HomeSeat& s, const std::string& dir,
                             const std::string& instance, V1StoreState& st) {
    const std::string p = s.provider, home = v1 + "/harness/" + p + "/" + home_account(s) + "/";
    fixture_put(home + home_conversation(s, p == "claude" || p == "codex" ? dir : home + "room"), std::string(s.said) + "\n");
    fixture_put(home + home_sign_in(s), kSignInCanary);
    fixture_put(home + ".cache/big", "a cache");
    V1Session& v = st.sessions[s.session];
    v.id = s.session;
    v.info.ai_name = s.ai;
    v.info.harness = s.provider;
    v.info.account = home_account(s);
    v.info.instance = instance;  // v1 names the default one too, in every session of an AI that has instances (hub.cpp:3468)
    v.transcript.push_back(fixture_entry(0, "Plant something.", kT0 + 1000));
    v.transcript.push_back(fixture_entry(1, s.said, kT0 + 2000));
    v.driver.next_turn = 2;
    v.driver.session = s.id;
    v.driver.session_dir = dir;
    v.driver.session_account = home_account(s);
}

inline void put_v1_memory(const std::string& v1) {
    fixture_put(v1 + "/ais/ash/memory/MEMORY.md", "- beans by the wall\n");
    fixture_put(v1 + "/ais/ash/memory/more/beans.md", "Runner beans.\n");
    std::filesystem::create_symlink("MEMORY.md", v1 + "/ais/ash/memory/again.md");
}

// `homes`: a real path the AIs' homes are made in. `machine`: this machine's name, as ais.json gives it. `more`: further
// members of each AI's entry (old_homes for a test's stub).
inline V1StoreState make_v1_with_homes(const std::string& v1, const std::string& homes, const std::string& machine,
                                       const std::string& more = {}) {
    std::string accounts, ais;
    for (const HomeSeat& s : kHomeSeats) {
        if (accounts.find("\"" + home_account(s) + "\"") == std::string::npos) {
            accounts += std::string(accounts.empty() ? "" : ",") + "{\"name\":\"" + home_account(s) + "\",\"provider\":\"" +
                        s.provider + "\",\"billing\":\"subscription\"}";
        }
        ais += std::string(",{\"name\":\"") + s.ai + "\",\"accounts\":[\"" + home_account(s) + "\"]" +
               (std::string(s.ai) == "cedar" ? ",\"memory\":\"" + home_of(homes, s) + "/notes\"" : "") + more +
               ",\"instances\":[{\"name\":\"main\",\"machine\":\"" + machine + "\",\"dir\":\"" + home_of(homes, s) + "\"}]}";
        std::filesystem::create_directories(home_of(homes, s));
    }
    std::filesystem::create_directories(homes + "/cedar/notes");
    fixture_put(v1 + "/nexus-config/accounts.json",
                "{\"version\":3,\"owner\":\"casey\",\"accounts\":[" + accounts + "]}\n");
    fixture_put(v1 + "/nexus-config/ais.json",
                "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-claude\"],\"admin\":true}" + ais + "]}\n");

    V1StoreState st;
    st.next_session = 7;
    for (const HomeSeat& s : kHomeSeats) put_home_session(v1, s, home_of(homes, s), "main", st);
    put_v1_memory(v1);
    return st;
}

inline void put_v1_store(const std::string& v1, const V1StoreState& st) {
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(st));
    fixture_put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
    fixture_put(v1 + "/store/log", "");  // as a compaction leaves it
}

// The shape of a server in daily use: five AIs, the first admin, every one with instances in ais.json, on eleven accounts of
// the five vendors, twelve open tabs. All that is in it is made up, as above. The import's tests that need such a directory
// share this one: the tabs (app/engine/engine_import_tabs_test.cpp), the first turns, and the acceptance's counts.
//
//   alder  admin  Claude, on the second of its accounts, and two tabs more           sessions 1, 9, 10
//   ash           Claude, on alder's account too; two instances: the oldest tab on   2 (attic), 7 (main), 8 archived (main)
//                 the second one, so that its main tab is not its first
//   cedar         Codex, the first of three accounts of two vendors, and two tabs    3, 11, 12
//                 more, one on its other Codex account
//   elm           Grok, two tabs                                                     4, 13
//   fir           Antigravity, and a second tab on Muse                              5, 6
struct LiveTab {
    HomeSeat seat;
    const char* dir;       // under `homes`
    const char* instance;
};
inline constexpr std::array<LiveTab, 7> kLiveTabs = {{
    {{"alder", "claude", 1, "0b51aaaa-1111-4aaa-8aaa-000000000001", "alder planted oaks"}, "alder", "main"},
    {{"ash", "claude", 2, "0b52bbbb-2222-4bbb-8bbb-000000000002", "ash planted moss"}, "ash-attic", "attic"},
    {{"ash", "claude", 7, "0b57bbbb-7777-4bbb-8bbb-000000000007", "ash planted beans"}, "ash", "main"},
    {{"cedar", "codex", 3, "019b53cc-3333-7ccc-8ccc-000000000003", "cedar planted chard"}, "cedar", "main"},
    {{"elm", "grok", 4, "019b54dd-4444-7ddd-8ddd-000000000004", "elm planted kale"}, "elm", "main"},
    {{"fir", "antigravity", 5, "0b55eeee-5555-4eee-8eee-000000000005", "fir planted leeks"}, "fir", "main"},
    {{"fir", "muse", 6, "019b56ff-6666-7fff-8fff-000000000006", "fir planted beets"}, "fir", "main"},
}};

// The tabs with nothing of a vendor's in them, and every open tab in one list.
struct LiveRow {
    std::uint64_t id;
    std::string ai, harness, account;
    std::string instance;  // as v1 stores it: the name, or none in a session from before the AI had instances
    std::string dir;       // under `homes`
    bool starts = true;    // cedar's other Codex account has no login in cedar's one Codex home (app/engine/tab_start.h)
};
inline std::vector<LiveRow> live_plain_tabs() {
    return {{9, "alder", "claude", "acct-claude-2", "main", "alder"}, {10, "alder", "claude", "acct-claude", "", "alder"},
            {11, "cedar", "codex", "acct-codex", "main", "cedar"},
            {12, "cedar", "codex", "acct-codex-3", "main", "cedar", false}, {13, "elm", "grok", "acct-grok", "main", "elm"}};
}
inline std::vector<LiveRow> live_open_tabs() {
    std::vector<LiveRow> all = live_plain_tabs();
    for (const LiveTab& t : kLiveTabs) {
        all.push_back({t.seat.session, t.seat.ai, t.seat.provider, home_account(t.seat), t.instance, t.dir});
    }
    return all;
}

inline V1StoreState make_v1_live_shape(const std::string& v1, const std::string& homes, const std::string& machine,
                                       const std::string& more = {}) {
    std::string accounts;
    for (const auto& [name, provider] : std::array<std::array<const char*, 2>, 11>{{{"acct-claude", "claude"},
             {"acct-claude-2", "claude"}, {"acct-claude-3", "claude"}, {"acct-codex", "codex"}, {"acct-codex-2", "codex"},
             {"acct-codex-3", "codex"}, {"acct-grok", "grok"}, {"acct-grok-2", "grok"},
             {"acct-antigravity", "antigravity"}, {"acct-antigravity-2", "antigravity"}, {"acct-muse", "muse"}}}) {
        accounts += std::string(accounts.empty() ? "" : ",") + "{\"name\":\"" + name + "\",\"provider\":\"" + provider +
                    "\",\"billing\":\"subscription\"}";
    }
    fixture_put(v1 + "/nexus-config/accounts.json",
                "{\"version\":3,\"owner\":\"casey\",\"accounts\":[" + accounts + "]}\n");
    const auto place = [&](const char* name, const std::string& dir) {
        std::filesystem::create_directories(homes + "/" + dir);
        return std::string("{\"name\":\"") + name + "\",\"machine\":\"" + machine + "\",\"dir\":\"" + homes + "/" + dir + "\"}";
    };
    const auto ai = [&](const char* name, const char* on, bool admin, const std::string& places) {
        return std::string("{\"name\":\"") + name + "\",\"accounts\":[" + on + "]" + (admin ? ",\"admin\":true" : more) +
               ",\"instances\":[" + places + "]}";
    };
    fixture_put(v1 + "/nexus-config/ais.json",
                "{\"version\":2,\"ais\":[" + ai("alder", R"("acct-claude-2","acct-claude")", true, place("main", "alder")) + "," +
                    ai("ash", R"("acct-claude","acct-codex-2")", false, place("main", "ash") + "," + place("attic", "ash-attic")) +
                    "," + ai("cedar", R"("acct-codex","acct-codex-3","acct-claude-3")", false, place("main", "cedar")) + "," +
                    ai("elm", R"("acct-grok","acct-grok-2")", false, place("main", "elm")) + "," +
                    ai("fir", R"("acct-antigravity","acct-antigravity-2","acct-muse")", false, place("main", "fir")) + "]}\n");
    V1StoreState st;
    st.next_session = 14;
    for (const LiveTab& t : kLiveTabs) put_home_session(v1, t.seat, homes + "/" + t.dir, t.instance, st);
    for (const LiveRow& t : live_plain_tabs()) {
        V1Session& v = st.sessions[t.id];
        v.id = t.id;
        v.info.ai_name = t.ai;
        v.info.harness = t.harness;
        v.info.account = t.account;
        v.info.instance = t.instance;
        v.transcript.push_back(fixture_entry(0, "Hello from " + std::to_string(t.id), kT0));
        v.driver.next_turn = 2;
    }
    for (auto& [id, v] : st.sessions) v.info.model = "model-" + std::to_string(id);
    V1Session& old = st.sessions[8] = st.sessions[7];
    old.id = 8;
    old.driver = {};
    old.info.closed = old.info.archived = true;  // an archived session is a closed one (src/store/store.cpp:418)
    old.info.archived_ms = kT0;
    put_v1_memory(v1);
    return st;
}

}  // namespace nexus::app::migration::testing
