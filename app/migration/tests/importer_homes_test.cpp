// The vendor homes and memory kinds, and the harness's own conversation in the sessions kind (kinds 5 and 6): v1's shared
// account homes into one home for each AI, with v1 stopped.
//
//   carried      each AI's own conversation, under the vendor's own layout, in its own home, and its account's settings;
//                another AI's on the same account, one no session names, caches and links are not; two imports agree
//   sign_ins     no file that is a sign-in lands anywhere under --to, whatever setting's directory it was in
//   resumed      each session's record has v1's vendor session id and the directory it was held in, and owes no summary;
//                or, by v1's rules (supervisor.cpp:2183-2212), has none and owes one: another account, no account
//                recorded, another directory, the files gone; a session with no turn owes nothing
//   held         what a resume reads must be there itself: the rest of a conversation without it is left, and the session
//                starts afresh; a file with a second name is left and counted, and stops nothing; one place gets one file
//   login        an AI whose session is on the second of its accounts gets that account's login, not the first's
//   renamed      a home reached through a link: Claude's and Grok's folder is named for the directory it is
//   memory       the one in v1's directory comes with the mark the engine moves it by; one ais.json names stays
//   added_after  a setting, a skill, a part of a conversation or a page of memory written after the import, or one taken
//                away, is not in v2 (or is, and is gone): the release refuses and names where; as it was, it releases
//   running      with v1 running nothing of them is carried, each kind says so, and every session owes its summary
//
// Made-up data only (importer_homes_fixture.h), under the test's own working directory.
#include "../importer.h"
#include "../importer_gate.h"
#include "homes_check.h"
#include "importer_homes_fixture.h"

#include "../../drivers/rooms.h"
#include "../../drivers/sessions.h"
#include "../../store/fs.h"
#include "../../store/store.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
using namespace nexus::app::migration::testing;
namespace drivers = nexus::app::drivers;
namespace store = nexus::app::store;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = (fs::current_path() / "homes-XXXXXX").string();
        if (char* made = ::mkdtemp(tmpl.data())) path = fs::canonical(made).string();
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string machine() {
    char name[256] = {};
    (void)::gethostname(name, sizeof name - 1);
    const std::string host = name;
    return host.substr(0, host.find('.'));
}

// Every plain file under `dir`, by its path there.
std::set<std::string> files_under(const std::string& dir) {
    std::set<std::string> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; ++it) {
        if (!it->is_directory()) out.insert(it->path().string().substr(dir.size() + 1));
    }
    return out;
}

struct Rig {
    TempDir t;
    std::string v1 = t.path + "/v1", homes = t.path + "/homes", to = t.path + "/v2";
    V1StoreState st = make_v1_with_homes(v1, homes, machine());
    ImportReport rep;

    bool run(bool with_roster = false) {
        put_v1_store(v1, st);
        // These kinds alone: the roster kind seeds one AI with each account's login (importer_roster.cpp), these never do.
        std::vector<std::unique_ptr<ImportKind>> kinds;
        if (with_roster) kinds.push_back(make_roster_kind());
        kinds.push_back(make_sessions_kind());
        kinds.push_back(make_vendor_homes_kind());
        kinds.push_back(make_memory_kind());
        ImportOptions o;
        o.from = v1;
        o.to = to;
        o.kinds = &kinds;
        rep = ImportReport{};
        const Status s = run_import(o, rep);
        check(s.ok(), "the import: " + s.message);
        return s.ok();
    }
    std::string home_v1(const HomeSeat& s) const { return v1 + "/harness/" + s.provider + "/" + home_account(s) + "/"; }
    std::string home_v2(const HomeSeat& s) const { return to + "/harness/" + s.provider + "/" + s.ai + "/"; }
    // Where v2 starts its harness (drivers::driver_working_dir): Claude and Codex in the AI's directory `at`, the others in a
    // room of their home.
    static bool in_a_room(const HomeSeat& s) { return std::string(s.provider) != "claude" && std::string(s.provider) != "codex"; }
    std::string runs_in(const HomeSeat& s, const std::string& at) const { return in_a_room(s) ? home_v2(s) + "room" : at; }
    static std::string prefix(const HomeSeat& s) { return std::string(s.provider) == "claude" ? ".claude/" : ""; }

    const KindTally* tally(const std::string& kind) const {
        for (const auto& [name, k] : rep.kinds) {
            if (name == kind) return &k;
        }
        return nullptr;
    }
    std::string notices(const std::string& kind) const {
        std::string out;
        for (const auto& [name, line] : rep.notices) {
            if (name == kind) out += line + "\n";
        }
        return out;
    }
    std::map<std::string, drivers::SessionSnapshot> sessions() const {
        std::map<std::string, drivers::SessionSnapshot> out;
        const auto os = store::make_os_fs();
        std::unique_ptr<store::Store> db;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        opts.read_only = true;
        check(store::Store::open(*os, to + "/store", opts, db).is_ok(), "the v2 store opens");
        if (!db) return out;
        for (const auto& r : db->list(std::string(drivers::DriverSessionManager::kSessionKind))) {
            check(drivers::decode_session_record(store::ByteSpan(r.value), out[r.key]).is_ok(), "session " + r.key);
        }
        return out;
    }
};

void carried() {
    Rig r;
    const HomeSeat& ash = kHomeSeats[0];
    const std::string claude = r.home_v1(ash), folder = claude_folder(home_of(r.homes, ash));
    // More of ash's conversation, and what is nobody's or made again.
    fixture_put(claude + "projects/" + folder + "/" + ash.id + "/subagents/agent-a1.jsonl", "a child\n");
    fixture_put(claude + "file-history/" + ash.id + "/abc@v1", "an old file\n");
    fixture_put(claude + "todos/" + ash.id + "-agent-" + ash.id + ".json", "[]");
    fixture_put(claude + "projects/" + folder + "/77777777-7777-4777-8777-777777777777.jsonl", "nobody's\n");
    fixture_put(claude + "projects/" + folder + "/" + ash.id + "0.jsonl", "a longer id is another's\n");
    fixture_put(claude + "settings.json", "{\"theme\":\"dark\"}");
    fixture_put(claude + "agents/helper.md", "a helper\n");
    fixture_put(claude + "statsig/x", "made again");
    fixture_put(claude + ".claude.json", "made again");
    fs::create_symlink("settings.json", claude + "keybindings.json");
    const HomeSeat& cedar = kHomeSeats[2];
    fixture_put(r.home_v1(cedar) + ".codex/config.toml", "model = \"made-up\"\n");
    fixture_put(r.home_v1(cedar) + ".codex/state_5.sqlite", "made again");
    const HomeSeat& fir = kHomeSeats[4];
    const std::string agy = ".gemini/antigravity-cli/";
    fixture_put(r.home_v1(fir) + agy + "anywhere/" + fir.id + ".made-up", "by its name\n");
    fixture_put(r.home_v1(fir) + agy + "log/" + fir.id + ".log", "made again");
    fixture_put(r.home_v1(fir) + agy + "brain/0a55ffff-5555-4eee-8eee-000000000099/x", "nobody's\n");
    // Claude's own, shorter, name for a long directory.
    const HomeSeat& aspen = kHomeSeats[1];
    fs::rename(claude + home_conversation(aspen, home_of(r.homes, aspen)).substr(0, 9 + claude_folder(home_of(r.homes, aspen)).size()),
               claude + "projects/shortened-by-claude");
    if (!r.run()) return;

    std::map<std::string, std::string> want;
    for (const HomeSeat& s : kHomeSeats) {
        want[std::string(s.provider) + "/" + s.ai + "/" + Rig::prefix(s) + home_conversation(s, r.runs_in(s, home_of(r.homes, s)))] =
            std::string(s.said) + "\n";
    }
    want.erase("claude/aspen/.claude/" + home_conversation(aspen, home_of(r.homes, aspen)));
    want[std::string("claude/aspen/.claude/projects/shortened-by-claude/") + aspen.id + ".jsonl"] = std::string(aspen.said) + "\n";
    want["antigravity/fir/" + agy + "anywhere/" + fir.id + ".made-up"] = "by its name\n";
    const std::string ash_v2 = "claude/ash/.claude/";
    want[ash_v2 + "projects/" + folder + "/" + ash.id + "/subagents/agent-a1.jsonl"] = "a child\n";
    want[ash_v2 + "file-history/" + ash.id + "/abc@v1"] = "an old file\n";
    want[ash_v2 + "todos/" + ash.id + "-agent-" + ash.id + ".json"] = "[]";
    for (const char* ai : {"alder", "ash", "aspen"}) {
        want[std::string("claude/") + ai + "/.claude/settings.json"] = "{\"theme\":\"dark\"}";
        want[std::string("claude/") + ai + "/.claude/agents/helper.md"] = "a helper\n";
    }
    want["codex/cedar/.codex/config.toml"] = "model = \"made-up\"\n";
    const std::set<std::string> got = files_under(r.to + "/harness");
    for (const auto& [path, bytes] : want) {
        check(got.count(path) == 1 && slurp(r.to + "/harness/" + path) == bytes, "carried: " + path);
    }
    for (const std::string& path : got) check(want.count(path) == 1, "not to be carried: " + path);
    const KindTally* t = r.tally("vendor_homes");
    check(t != nullptr && t->count == want.size() && t->sha256.size() == 64, "the count is the files'");
    const std::string said = r.notices("vendor_homes");
    check(said.find("2 conversations no session names") != std::string::npos, "what was left: " + said);
    check(said.find("1 links") != std::string::npos, "the link is named: " + said);

    const std::string first = t != nullptr ? t->sha256 : "";
    fs::remove_all(r.to);
    check(r.run() && r.tally("vendor_homes")->sha256 == first, "two imports agree");
}

void sign_ins() {
    Rig r;
    const auto plant = [&](const HomeSeat& s, const std::string& rel) {
        fixture_put(r.home_v1(s) + rel, kSignInCanary);
    };
    for (const char* rel : {"skills/mail/credentials.json", "hooks/token.txt", "plugins/p/.oauth", "agents/key.pem",
                            "commands/.nexus-enroll-1", "output-styles/id.key"}) {
        plant(kHomeSeats[0], rel);
    }
    for (const char* rel : {".codex/skills/x/auth.json", ".codex/rules/secrets.json", ".codex/prompts/access_token"}) {
        plant(kHomeSeats[2], rel);
    }
    for (const char* rel : {".grok/skills/auth.json.bak", ".grok/hooks/client_secret"}) plant(kHomeSeats[3], rel);
    for (const char* rel : {".gemini/config/oauth_creds.json", ".gemini/antigravity-cli/skills/refresh-token"}) {
        plant(kHomeSeats[4], rel);
    }
    for (const char* rel : {".config/muse/auth.json.old", ".config/muse/session.jwt", ".config/muse/cookies"}) {
        plant(kHomeSeats[5], rel);
    }
    // A person's own words about tokens are not one.
    fixture_put(r.home_v1(kHomeSeats[0]) + "skills/design-tokens.md", "colours\n");
    if (!r.run()) return;
    std::size_t read = 0;
    for (const std::string& f : files_under(r.to)) {
        ++read;
        check(slurp(r.to + "/" + f).find(kSignInCanary) == std::string::npos, "a sign-in was carried: " + f);
    }
    check(read > kHomeSeats.size(), "what was imported was looked through");
    check(fs::exists(r.to + "/harness/claude/ash/.claude/skills/design-tokens.md"), "a skill's text is carried");
}

void resumed() {
    Rig r;
    // Each of the first three in a way of its own; elm and maple as they were; fir begun, and nothing said yet.
    r.st.sessions[1].driver.session_account = "acct-other";
    r.st.sessions[2].driver.session_account.reset();
    r.st.sessions[3].driver.session_dir = r.homes + "/elsewhere";
    fs::remove_all(r.home_v1(kHomeSeats[4]) + ".gemini");
    V1Session& early = r.st.sessions[7];
    early = r.st.sessions[1];
    early.id = 7;
    early.transcript.clear();
    early.driver.next_turn = 1;
    V1Session& owed = r.st.sessions[8];
    owed = r.st.sessions[4];
    owed.id = 8;
    owed.driver.summary = true;
    r.st.next_session = 9;
    if (!r.run()) return;
    auto got = r.sessions();
    for (const char* id : {"1", "2", "3", "5"}) {
        check(got[id].vendor_session_id.empty() && got[id].summary_owed, std::string("afresh, with a summary: ") + id);
    }
    check(got["7"].vendor_session_id.empty() && !got["7"].summary_owed, "nothing said yet: no summary");
    for (const HomeSeat& s : {kHomeSeats[3], kHomeSeats[5]}) {
        const auto& g = got[std::to_string(s.session)];
        check(g.vendor_session_id == s.id && g.vendor_session_dir.empty() && !g.summary_owed,
              std::string("goes on: ") + s.ai);
    }
    check(got["8"].vendor_session_id == kHomeSeats[3].id && got["8"].summary_owed, "a summary v1 still owed is owed");
    const std::string said = r.notices("sessions");
    for (const char* why : {"another account", "did not record whose", "another directory", "not in its account's home"}) {
        check(said.find(why) != std::string::npos, std::string("named: ") + why + " in " + said);
    }
    check(!fs::exists(r.to + "/harness/codex/cedar/.codex/sessions"), "a conversation that is not gone on in is left");
}

void held() {
    Rig r;
    std::error_code ec;
    // ash: its transcript gone, its children's there. aspen: its transcript has a second name. cedar: whole, with a file of
    // its memory linked twice. fir: a file of the settings named for the conversation too.
    const std::string claude = r.home_v1(kHomeSeats[0]), projects = claude + "projects/";
    const auto folder = [&](std::size_t i) { return claude_folder(home_of(r.homes, kHomeSeats[i])) + "/"; };
    fs::remove(projects + folder(0) + kHomeSeats[0].id + ".jsonl", ec);
    fixture_put(projects + folder(0) + kHomeSeats[0].id + "/subagents/agent-a1.jsonl", "a child\n");
    fixture_put(claude + "file-history/" + kHomeSeats[0].id + "/abc@v1", "an old file\n");
    fs::create_hard_link(projects + folder(1) + kHomeSeats[1].id + ".jsonl", r.t.path + "/second-name", ec);
    fs::create_hard_link(r.v1 + "/ais/ash/memory/more/beans.md", r.v1 + "/ais/ash/memory/more/linked.md", ec);
    check(!ec, "the links are made");
    const std::string knowledge = ".gemini/antigravity-cli/knowledge/" + std::string(kHomeSeats[4].id);
    fixture_put(r.home_v1(kHomeSeats[4]) + knowledge, "known\n");
    // cedar's second tab, of an instance that is gone from ais.json, held where that was.
    V1Session& tab = r.st.sessions[7] = r.st.sessions[3];
    tab.id = 7;
    tab.info.instance = "gone";
    tab.driver.session_dir = r.homes + "/gone";
    r.st.next_session = 8;
    if (!r.run()) return;
    auto got = r.sessions();
    for (const char* id : {"1", "2", "7"}) {
        check(got[id].vendor_session_id.empty() && got[id].summary_owed, std::string("afresh, with a summary: ") + id);
    }
    for (const char* id : {"3", "4", "5", "6"}) check(!got[id].vendor_session_id.empty(), std::string("goes on: ") + id);
    check(files_under(r.to + "/harness/claude").empty(), "nothing of a conversation that does not go on");
    check(slurp(r.home_v2(kHomeSeats[4]) + knowledge) == "known\n", "one file, wanted twice, is carried once");
    check(r.notices("vendor_homes").find("1 links are not carried") != std::string::npos, "the second name is counted");
    check(r.notices("sessions").find("not in its account's home") != std::string::npos, "and the sessions are named");
    check(files_under(r.to + "/ais") == std::set<std::string>{"ash/memory/MEMORY.md", "ash/memory-from-v1"},
          "a memory's linked files are left, and the memory comes");
}

void login() {
    Rig r;
    const auto change = [&](const char* file, const std::string& from, const std::string& with) {
        std::string text = slurp(r.v1 + "/nexus-config/" + file);
        const std::size_t at = text.find(from);
        check(at != std::string::npos, "the fixture's " + from);
        if (at != std::string::npos) fixture_put(r.v1 + "/nexus-config/" + file, text.replace(at, from.size(), with));
    };
    change("accounts.json", R"({"name":"acct-codex",)",
           R"({"name":"acct-codex-first","provider":"codex","billing":"subscription"},{"name":"acct-codex",)");
    change("ais.json", R"(["acct-codex"])", R"(["acct-codex-first","acct-codex"])");
    fixture_put(r.v1 + "/harness/codex/acct-codex-first/.codex/auth.json", "the first account's");
    if (!r.run(true)) return;
    check(slurp(r.home_v2(kHomeSeats[2]) + ".codex/auth.json") == kSignInCanary, "the login of the session's own account");
    const auto s = r.sessions()["3"];
    check(s.config.account == "acct-codex" && s.vendor_session_id == kHomeSeats[2].id, "and the session is on it");
}

// cedar has two Codex accounts and a Muse one, aspen lists the second Codex one too: each account's login and conversation is in one
// home, cedar's own for that account, and no login is anywhere twice.
void further() {
    Rig r;
    const auto change = [&](const char* file, const std::string& from, const std::string& with) {
        std::string text = slurp(r.v1 + "/nexus-config/" + file);
        const std::size_t at = text.find(from);
        check(at != std::string::npos, "the fixture's " + from);
        if (at != std::string::npos) fixture_put(r.v1 + "/nexus-config/" + file, text.replace(at, from.size(), with));
    };
    change("accounts.json", R"({"name":"acct-codex",)",
           R"({"name":"acct-codex-2","provider":"codex","billing":"subscription"},{"name":"muse-2","provider":"muse","billing":"subscription"},{"name":"acct-codex",)");
    change("ais.json", R"(["acct-codex"])", R"(["acct-codex","acct-codex-2","muse-2"])");
    change("ais.json", R"({"name":"aspen","accounts":["acct-claude"])", R"({"name":"aspen","accounts":["acct-claude","acct-codex-2"])");
    const HomeSeat cedar = kHomeSeats[2];
    HomeSeat second = cedar;
    second.session = 7;
    second.id = "019a53cc-7777-7ccc-8ccc-000000000007";
    second.said = "cedar planted peas";
    const std::string home = r.v1 + "/harness/codex/acct-codex-2/";
    fixture_put(home + home_conversation(second, home_of(r.homes, cedar)), "cedar planted peas\n");
    fixture_put(home + ".codex/auth.json", "the second account's");
    fixture_put(home + ".codex/config.toml", "model = \"second\"\n");
    fixture_put(r.home_v1(cedar) + ".codex/config.toml", "model = \"first\"\n");
    fixture_put(r.v1 + "/harness/muse/muse-2/.config/muse/auth.json", "the muse account's");
    V1Session& tab = r.st.sessions[7] = r.st.sessions[3];
    tab.id = 7;
    tab.info.account = "acct-codex-2";
    tab.driver.session = second.id;
    tab.driver.session_account = "acct-codex-2";
    r.st.next_session = 8;
    if (!r.run(true)) return;
    const std::string first = r.home_v2(cedar), more = r.to + "/harness-accounts/codex/cedar/acct-codex-2/";
    check(more == drivers::harness_home(r.to, drivers::Harness::Codex, "cedar", "acct-codex-2") + "/" &&
              first == drivers::harness_home(r.to, drivers::Harness::Codex, "cedar") + "/",
          "the homes are where the drivers look for them");
    check(slurp(first + ".codex/auth.json") == kSignInCanary, "the first account's login is in the AI's first home");
    check(slurp(more + ".codex/auth.json") == "the second account's", "the second one's in a home of its own");
    check(slurp(r.to + "/harness-accounts/muse/cedar/muse-2/.config/muse/auth.json") == "the muse account's",
          "and that of an account of another provider");
    check(slurp(r.to + "/migration/login-seeded/acct-codex-2") == "cedar\n", "whose it is, is marked");
    check(slurp(first + ".codex/config.toml") == "model = \"first\"\n" && slurp(more + ".codex/config.toml") == "model = \"second\"\n",
          "each home has its account's settings");
    check(slurp(first + home_conversation(cedar, "")) == std::string(cedar.said) + "\n" && !fs::exists(first + home_conversation(second, "")),
          "the first account's conversation is in the first home alone");
    check(slurp(more + home_conversation(second, "")) == "cedar planted peas\n" && !fs::exists(more + home_conversation(cedar, "")),
          "the second account's is in its own alone");
    const auto s = r.sessions()["7"];
    check(s.config.account == "acct-codex-2" && s.vendor_session_id == second.id && !s.summary_owed, "and the session goes on in it");
    std::map<std::string, int> seen;
    for (const std::string& f : files_under(r.to)) {
        const std::string leaf = f.substr(f.rfind('/') + 1);
        if (leaf == "auth.json" || leaf == "antigravity-oauth-token") ++seen[slurp(r.to + "/" + f)];
    }
    check(seen["the second account's"] == 1 && seen["the muse account's"] == 1, "no login is copied twice");
    check(!fs::exists(r.to + "/harness-accounts/codex/aspen/acct-codex-2/.codex/auth.json"), "the other AI on the account has none");
    check(r.notices("roster").find("account acct-codex-2 (codex): its sign-in goes to cedar alone") != std::string::npos &&
              r.notices("roster").find("aspen signs in on v2") != std::string::npos,
          "and is named: " + r.notices("roster"));
}

void renamed() {
    Rig r;
    for (const std::size_t i : {std::size_t{0}, std::size_t{3}}) {
        const std::string dir = home_of(r.homes, kHomeSeats[i]);
        fs::remove_all(dir);
        fs::create_directories(dir + "-moved");
        fs::create_directory_symlink(dir + "-moved", dir);
    }
    if (!r.run()) return;
    auto got = r.sessions();
    for (const std::size_t i : {std::size_t{0}, std::size_t{3}}) {
        const HomeSeat& s = kHomeSeats[i];
        const std::string now = home_of(r.homes, s) + "-moved";
        const auto& g = got[std::to_string(s.session)];
        check(g.vendor_session_id == s.id && g.vendor_session_dir == (Rig::in_a_room(s) ? "" : now), std::string("goes on where it is: ") + s.ai);
        check(slurp(r.home_v2(s) + Rig::prefix(s) + home_conversation(s, r.runs_in(s, now))) == std::string(s.said) + "\n",
              std::string("filed under the directory's name: ") + s.ai);
    }
}

void memory() {
    Rig r;
    fixture_put(r.v1 + "/ais/cedar/memory/MEMORY.md", "an old one, not used\n");
    if (!r.run()) return;
    const std::set<std::string> want = {"ash/memory/MEMORY.md", "ash/memory/more/beans.md", "ash/memory-from-v1"};
    check(files_under(r.to + "/ais") == want, "ash's memory and its mark, and nothing else");
    check(slurp(r.to + "/ais/ash/memory/more/beans.md") == "Runner beans.\n", "the memory's bytes");
    check(slurp(r.to + "/ais/ash/memory-from-v1").empty(), "the mark names no place yet");
    const KindTally* t = r.tally("memory");
    check(t != nullptr && t->count == 1, "one memory");
    const std::string said = r.notices("memory");
    check(said.find("1 memory is used where v1 has it") != std::string::npos, "cedar's: " + said);
    check(said.find("1 link inside a memory") != std::string::npos, "the link: " + said);
    check(fs::exists(r.v1 + "/ais/ash/memory/MEMORY.md"), "v1's stays");
}

void memory_not_read() {
    if (::geteuid() == 0) return;  // nothing is shut to root
    Rig r;
    const std::string shut = r.v1 + "/ais/ash/memory/shut.md";
    fixture_put(shut, "not to be read\n");
    check(::chmod(shut.c_str(), 0) == 0, "the file is shut");
    const bool ran = r.run();
    (void)::chmod(shut.c_str(), 0600);
    if (!ran) return;
    check(slurp(r.to + "/ais/ash/memory/MEMORY.md") == "- beans by the wall\n" && !fs::exists(r.to + "/ais/ash/memory/shut.md"),
          "the rest of the memory comes");
    const std::string said = r.notices("memory");
    check(said.find(kCameWithout) != std::string::npos && said.find("shut.md") != std::string::npos, "and the file is named: " + said);
}

void added_after() {
    Rig r;
    const HomeSeat& ash = kHomeSeats[0];  // Claude's
    fixture_put(r.home_v1(ash) + "skills/dig/SKILL.md", "Dig.\n");
    put_v1_store(r.v1, r.st);
    ImportOptions o;
    o.from = r.v1;
    o.to = r.to;
    o.home_dir = r.t.path + "/home";
    o.client_dir = r.t.path + "/window";
    fs::create_directories(o.home_dir);
    fs::create_directories(o.client_dir);
    const Status s = run_import(o, r.rep);
    check(s.ok(), "the import: " + s.message);
    if (!s.ok()) return;
    GateOptions g;
    g.from = r.v1;
    g.to = r.to;
    const std::string account = "harness/claude/" + home_account(ash) + "/";
    const std::string conversation = home_conversation(ash, home_of(r.homes, ash));
    const std::string folder = account + conversation.substr(0, conversation.rfind('/'));
    const struct { std::string file, named; } added[] = {
        {account + "settings.local.json", account + "settings.local.json"},  // none there at the import
        {account + "agents/new.md", account + "agents"},                     // nor its directory
        {account + "skills/dig/notes.md", account + "skills/dig/"},          // beside one that was carried
        {account + "skills/plant/SKILL.md", account + "skills/"},
        {folder + "/" + std::string(ash.id) + "/tool-results/a.txt", folder + "/"},
        {"ais/ash/memory/new.md", "ais/ash/memory/"},
        {"ais/ash/memory/more/peas.md", "ais/ash/memory/more/"},
        {"ais/maple/memory/MEMORY.md", "ais/maple/memory/"},                 // an AI that had none
    };
    for (const auto& [file, named] : added) {
        fixture_put(r.v1 + "/" + file, "written since\n");
        GateReport rep;
        const Status st = release_v1_gate(g, rep);
        check(st.code == StatusCode::Refused && st.message.find(named) != std::string::npos,
              file + ", written since the import, refuses the release: " + st.message);
        fs::path at = r.v1 + "/" + file;
        fs::remove(at);
        for (at = at.parent_path(); fs::is_empty(at); at = at.parent_path()) fs::remove(at);
    }
    const std::string page = r.v1 + "/ais/ash/memory/more/beans.md";
    fs::rename(page, r.t.path + "/kept");
    GateReport rep;
    check(release_v1_gate(g, rep).code == StatusCode::Refused, "a page taken away since does too");
    fs::rename(r.t.path + "/kept", page);
    fixture_put(r.home_v1(ash) + ".cache/more", "a cache");  // what no kind looks at
    const Status st = release_v1_gate(g, rep);
    check(st.ok(), "with all as it was, it releases: " + st.message);
}

void running() {
    Rig r;
    put_v1_store(r.v1, r.st);
    const int lock = ::open((r.v1 + "/store").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    check(lock >= 0 && ::flock(lock, LOCK_EX | LOCK_NB) == 0, "the stand-in for v1 runs");
    if (r.run()) {
        check(files_under(r.to + "/harness").empty() && files_under(r.to + "/ais").empty(), "nothing of either");
        check(r.tally("vendor_homes")->count == 0 && r.tally("memory")->count == 0, "both count 0");
        check(r.notices("vendor_homes").find("v1 is running") != std::string::npos, "the homes kind says so");
        check(r.notices("memory").find("v1 is running") != std::string::npos, "the memory kind says so");
        for (const auto& [id, s] : r.sessions()) check(s.vendor_session_id.empty() && s.summary_owed, "afresh: " + id);
    }
    if (lock >= 0) ::close(lock);
}

// A conversation's directory is taken whole, whatever is in it, and compared all the way down before an AI may start.
void taken_whole() {
    Rig r;
    const HomeSeat& fir = kHomeSeats[4];
    const HomeSeat& elm = kHomeSeats[3];
    const std::string brain = ".gemini/antigravity-cli/brain/" + std::string(fir.id) + "/";
    const std::string deep = brain + ".system_generated/logs/9/output.txt";
    fixture_put(r.home_v1(fir) + deep, "a step\n");
    fixture_put(r.home_v1(fir) + brain + "auth.json", "the AI's own words\n");
    fixture_put(r.home_v1(fir) + brain + "run.sh", "#!/bin/sh\n");
    std::error_code ec;
    fs::permissions(r.home_v1(fir) + brain + "run.sh", fs::perms::owner_all, ec);
    fs::create_symlink("/made/up/elsewhere", r.home_v1(fir) + brain + "out", ec);
    // elm's conversation is filed under a second directory too, and comes into one.
    const std::string sessions = ".grok/sessions/";
    const auto other = [&](const char* where) { return r.home_v1(elm) + sessions + grok_folder(where) + "/" + elm.id + "/"; };
    fixture_put(other("/made/up/before") + "goal/older.md", "older\n");
    fixture_put(other("/made/up/before") + "goal/plan.md", "not the one that goes on\n");
    fixture_put(other("/made/up/before") + "goal/deep/oauth.md", "the AI's own words\n");
    fs::create_symlink("/made/up/elsewhere", other("/made/up/before") + "goal/out", ec);
    fixture_put(other("/made/up/first") + "goal/deep/first.md", "first\n");
    fixture_put(other("/made/up/first") + "updates/1/output.txt", "first\n");
    if (!r.run()) return;
    check(slurp(r.home_v2(fir) + deep) == "a step\n" && fs::exists(r.home_v2(fir) + brain + "auth.json"), "all of it is there");
    check((fs::status(r.home_v2(fir) + brain + "run.sh").permissions() & fs::perms::owner_exec) != fs::perms::none, "a program is one still");
    check(fs::is_symlink(r.home_v2(fir) + brain + "out") && fs::read_symlink(r.home_v2(fir) + brain + "out") == "/made/up/elsewhere",
          "a link in it stays a link, and nothing behind it is taken");
    const std::string grok = r.home_v2(elm) + sessions + grok_folder(r.runs_in(elm, "")) + "/" + elm.id + "/goal/";
    check(slurp(grok + "plan.md") == std::string(elm.said) + "\n" && slurp(grok + "older.md") == "older\n" && slurp(grok + "deep/first.md") == "first\n" &&
              slurp(grok + "deep/oauth.md") == "the AI's own words\n" && fs::is_symlink(grok + "out") &&
              slurp(grok + "../updates/1/output.txt") == "first\n",
          "three directories of one conversation are one, with all that is in them");

    const std::string list = r.to + "/" + kHomesToCheck;
    check(fs::exists(list), "the directories are to be compared");
    fixture_put(r.home_v2(fir) + deep, "a stop\n");
    HomesCheckReport seen;
    Status st = check_homes(r.v1, r.to, seen);
    check(!st.ok() && st.message.find(std::string(fir.id) + " (1)") != std::string::npos && fs::exists(list),
          "one that was written since, of the same size, is found, and stays to be compared: " + st.message);
    fs::last_write_time(r.home_v2(fir) + deep, fs::last_write_time(r.home_v1(fir) + deep), ec);
    fixture_put(r.home_v1(fir) + brain + ".system_generated/logs/10/output.txt", "one more\n");
    st = check_homes(r.v1, r.to, seen);
    check(!st.ok(), "one that v1 has more is found");
    fs::remove_all(r.home_v1(fir) + brain + ".system_generated/logs/10", ec);
    st = check_homes(r.v1, r.to, seen);
    check(st.ok() && seen.trees >= 2 && seen.entries >= 9 && !fs::exists(list), "all the same, and the list is gone: " + st.message);
    check(check_homes(r.v1, r.to, seen).ok() && seen.trees == 0, "a second look has nothing to do");
}

}  // namespace

int main() {
    carried();
    sign_ins();
    resumed();
    held();
    taken_whole();
    login();
    further();
    memory_not_read();
    renamed();
    memory();
    added_after();
    running();
    if (failures == 0) std::printf("importer_homes_test: all passed\n");
    return failures == 0 ? 0 : 1;
}
