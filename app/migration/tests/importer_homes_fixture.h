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

// Where v1 ran a seat's harness: Claude and Codex in the AI's home; Grok, Antigravity and Muse in the account's own room
// (drivers/rpc/nexus_rpc/driver.py:1804).
inline std::string v1_ran_in(const std::string& v1, const std::string& homes, const HomeSeat& s) {
    const std::string p = s.provider;
    return p == "claude" || p == "codex" ? home_of(homes, s) : v1 + "/harness/" + p + "/" + home_account(s) + "/room";
}

inline std::string home_sign_in(const HomeSeat& s) {
    const std::string p = s.provider;
    if (p == "claude") return ".credentials.json";
    if (p == "codex") return ".codex/auth.json";
    if (p == "grok") return ".grok/auth.json";
    if (p == "antigravity") return ".gemini/antigravity-cli/antigravity-oauth-token";
    return ".config/muse/auth.json";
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
    for (const HomeSeat& s : kHomeSeats) {
        const std::string home = v1 + "/harness/" + s.provider + "/" + home_account(s) + "/";
        fixture_put(home + home_conversation(s, v1_ran_in(v1, homes, s)), std::string(s.said) + "\n");
        fixture_put(home + home_sign_in(s), kSignInCanary);
        fixture_put(home + ".cache/big", "a cache");
        V1Session& v = st.sessions[s.session];
        v.id = s.session;
        v.info.ai_name = s.ai;
        v.info.harness = s.provider;
        v.info.account = home_account(s);
        v.info.instance = "main";  // v1 names the default one in every session of an AI that has instances (hub.cpp:3468)
        v.transcript.push_back(fixture_entry(0, "Plant something.", kT0 + 1000));
        v.transcript.push_back(fixture_entry(1, s.said, kT0 + 2000));
        v.driver.next_turn = 2;
        v.driver.session = s.id;
        v.driver.session_dir = home_of(homes, s);
        v.driver.session_account = home_account(s);
    }
    fixture_put(v1 + "/ais/ash/memory/MEMORY.md", "- beans by the wall\n");
    fixture_put(v1 + "/ais/ash/memory/more/beans.md", "Runner beans.\n");
    std::filesystem::create_symlink("MEMORY.md", v1 + "/ais/ash/memory/again.md");
    return st;
}

inline void put_v1_store(const std::string& v1, const V1StoreState& st) {
    const auto snap = encode_v1_snapshot_file(1, encode_v1_snapshot_payload(st));
    fixture_put(v1 + "/store/snapshot", std::string(snap.begin(), snap.end()));
}

}  // namespace nexus::app::migration::testing
