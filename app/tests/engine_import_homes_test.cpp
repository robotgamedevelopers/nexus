// Functional test (Linux: the real wall and real processes): the first turn after an import goes on in v1's own
// conversation, for each of the five harnesses. A made-up v1 (app/migration/tests/importer_homes_fixture.h) is imported and
// released, the engine opens it, and each AI is prompted. Its harness is a stub, this binary under the wall: it takes the
// conversation's id by that harness's own means (Claude --resume; Codex thread/resume; Grok and Antigravity session/load;
// Muse session/resume, or session/start with the id), finds the conversation where that harness files it in the home it
// was given, and writes both, and the prompt, where its wall lets it: Claude and Codex in the AI's directory, which they
// work in; Grok, Antigravity and Muse, which work in a room they only read, in their home. An id with no file there is answered as the
// harness does, with an error, and fails the test, as does a summary before the prompt.
#include "app/engine/import_hold.h"
#include "claude_token_fixture.h"
#include "app/drivers/json.h"
#include "app/engine/engine.h"
#include "app/migration/importer.h"
#include "app/migration/homes_check.h"
#include "app/migration/importer_gate.h"
#include "app/migration/tests/importer_homes_fixture.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <unistd.h>

namespace fs = std::filesystem;
namespace mig = nexus::app::migration;
namespace fixture = nexus::app::migration::testing;
namespace drv = nexus::app::drivers;
namespace engine = nexus::app::engine;

namespace {

int g_fails = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        ++g_fails;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Where the stub writes, under its working directory (Claude, Codex) or its home (the others).
fs::path log_of(const std::string& provider, const fs::path& works_in, const fs::path& home) {
    return provider == "claude" || provider == "codex" ? works_in / "stub.log"
           : provider == "grok"                        ? home / ".grok/stub.log"
                                                       : home / "tmp/stub.log";
}

// ---- The stub harness ----

int stub(const std::string& provider, const std::string& resume) {
    const std::string cwd = fs::current_path().string();
    const char* base = std::getenv(provider == "claude" ? "CLAUDE_CONFIG_DIR" : "HOME");
    const fs::path home = base != nullptr ? base : "";
    std::ofstream log(log_of(provider, cwd, home), std::ios::app);
    // The harness's own lookup: by the id it was given, under this directory's name where it files by directory.
    const auto held = [&](const std::string& id) {
        const fixture::HomeSeat asked{"", provider.c_str(), 0, id.c_str(), ""};
        const std::string said = slurp(home / fixture::home_conversation(asked, cwd));
        log << "id=" << id << " said=" << said.substr(0, said.find('\n')) << std::endl;
        return !said.empty();
    };
    if (provider == "claude" && (resume.empty() || !held(resume))) return 4;
    for (std::string line; std::getline(std::cin, line);) {
        if (provider == "claude") {
            log << "in=" << line << std::endl;
            continue;
        }
        drv::JsonValue doc;
        if (!drv::parse_json(line, doc).is_ok()) continue;
        const std::string method = doc.get_str("method").value_or("");
        const auto id = doc.get_u64("id");
        if (method == "session/load" || method == "thread/resume" || method == "session/resume" ||
            method == "session/start") {
            const auto* p = doc.get("params");
            const std::string sid =
                p == nullptr ? "" : p->get_str(provider == "codex" ? "threadId" : "sessionId").value_or("");
            log << "method=" << method << std::endl;
            if (!held(sid)) {
                std::cout << R"({"jsonrpc":"2.0","id":)" << id.value_or(0)
                          << R"(,"error":{"code":-32002,"message":"session not found"}})" << std::endl;
                continue;
            }
            std::cout << R"({"jsonrpc":"2.0","id":)" << id.value_or(0) << R"(,"result":{"sessionId":")" << sid
                      << R"(","session":{"sessionId":")" << sid << R"("},"thread":{"id":")" << sid << R"("}}})" << std::endl;
        } else if (method == "account/read") {
            std::cout << R"({"jsonrpc":"2.0","id":)" << id.value_or(0)
                      << R"(,"result":{"account":{"type":"chatgpt","email":"made@up.test","planType":"plus"},"state":"accountLogin","credentialRequired":true}})"
                      << std::endl;
        } else if (method == "usage/refresh" || method == "_x.ai/billing") {
            std::cout << R"({"jsonrpc":"2.0","id":)" << id.value_or(0)
                      << R"(,"result":{"subscriptionActive":true,"tierName":"Fixture","subscription_tier":"SuperGrok"}})" << std::endl;
        } else if (method == "session/new" || method == "thread/start") {
            log << "method=" << method << std::endl;
        } else {
            log << "in=" << line << std::endl;
            if (id) {
                std::cout << R"({"jsonrpc":"2.0","id":)" << *id << R"(,"result":{"protocolVersion":1}})" << std::endl;
            }
        }
    }
    return 0;
}

// The harness this binary was started as, by its own command line (app/drivers/wall_spec.cpp build_launch_spec).
std::string started_as(int argc, char** argv, std::string& resume) {
    if (argc < 2) return {};
    const std::string_view verb = argv[1];
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--resume") resume = argv[i + 1];
    }
    return verb == "--print" ? "claude" : verb == "app-server" ? "codex" : verb == "agent" ? "grok"
           : verb == "acp" ? "antigravity" : verb == "serve" ? "muse" : "";
}

// ---- The test ----

mig::V1StoreState with_second_tab(const std::string& v1, const std::string& homes, const std::string& machine,
                                  const std::string& more, std::vector<fixture::LiveTab>& seats) {
    auto st = fixture::make_v1_with_homes(v1, homes, machine, more);
    for (const auto& s : fixture::kHomeSeats) seats.push_back({s, s.ai, "main"});
    // cedar has a second tab, with a conversation of its own; maple's session is on the second of its two accounts.
    fixture::HomeSeat tab = fixture::kHomeSeats[2];
    tab.session = 7;
    tab.id = "019a5377-7777-7ccc-8ccc-000000000077";
    tab.said = "cedar also planted dill";
    fixture::fixture_put(v1 + "/harness/codex/acct-codex/" + fixture::home_conversation(tab, homes + "/cedar"),
                         std::string(tab.said) + "\n");
    mig::V1Session& second = st.sessions[7] = st.sessions[3];
    second.id = 7;
    second.driver.session = tab.id;
    st.next_session = 8;
    for (const auto& [file, from, with] :
         {std::array<std::string, 3>{"accounts.json", R"({"name":"acct-muse",)",
                                     R"({"name":"acct-muse-new","provider":"muse","billing":"subscription"},{"name":"acct-muse",)"},
          std::array<std::string, 3>{"ais.json", R"(["acct-muse"])", R"(["acct-muse-new","acct-muse"])"}}) {
        std::string text = slurp(v1 + "/nexus-config/" + file);
        const std::size_t at = text.find(from);
        check(at != std::string::npos, "the fixture's " + file);
        if (at != std::string::npos) fixture::fixture_put(v1 + "/nexus-config/" + file, text.replace(at, from.size(), with));
    }
    fixture::fixture_put(v1 + "/harness/muse/acct-muse-new/.config/muse/auth.json", "the first account's");
    seats.push_back({tab, "cedar", "main"});
    return st;
}

// `live`: on the shape of a server in daily use (make_v1_live_shape), where every AI has instances.
void first_turns(const std::string& self, bool live) {
    std::error_code ec;
    const fs::path root = fs::current_path() / (live ? "import-live" : "import-homes");
    fs::remove_all(root, ec);
    fs::create_directories(root / "bin");
    fs::create_directories(root / "login");
    const std::string v1 = (root / "v1").string(), to = (root / "v2").string(), homes = (root / "homes").string();
    fs::copy_file(self, root / "bin/stub");
    fs::permissions(root / "bin/stub", fs::perms::owner_all);
    char host[256] = {};
    (void)::gethostname(host, sizeof host - 1);
    const std::string machine = engine::server_machine("", host);
    const std::string more = ",\"old_homes\":[\"" + (root / "bin").string() + "\"]";
    std::vector<fixture::LiveTab> seats;
    mig::V1StoreState st;
    if (live) {
        st = fixture::make_v1_live_shape(v1, homes, machine, more);
        seats.assign(fixture::kLiveTabs.begin(), fixture::kLiveTabs.end());
    } else {
        st = with_second_tab(v1, homes, machine, more, seats);
    }
    fixture::put_v1_store(v1, st);

    mig::ImportOptions o;
    o.from = v1;
    o.to = to;
    o.home_dir = (root / "login").string();
    mig::ImportReport rep;
    const auto imported = mig::run_import(o, rep);
    check(imported.ok(), "the import: " + imported.message);
    mig::GateOptions g;
    g.from = v1;
    g.to = to;
    mig::GateReport gate;
    const auto released = mig::release_v1_gate(g, gate);
    check(released.ok(), "the release: " + released.message);
    if (!imported.ok() || !released.ok()) return;
    fs::rename(v1, root / "v1-gone");  // nothing of v1's directory is used from here on

    std::string binaries;
    for (const char* p : {"claude", "codex", "grok", "antigravity", "muse"}) {
        binaries += std::string(binaries.empty() ? "" : ",") + "\"" + p + "\":\"" + (root / "bin/stub").string() + "\"";
    }
    std::ofstream(fs::path(to) / "nexus-config/driver-launch.json") << R"({"version":1,"binaries":{)" << binaries << "}}";
    nexus::app::test::store_claude_fixture_tokens(fs::path(to) / "nexus-config");

    engine::EngineConfig config;
    mig::HomesCheckReport homes_same;
    const auto same = mig::check_homes((root / "v1-gone").string(), to, homes_same);
    check(same.ok() && homes_same.trees != 0, "the conversations' directories are in v2 as in v1: " + same.message);
    std::ofstream(to + "/" + nexus::app::engine::kImportGoFile).flush();  // the person's word: the AIs may start
    config.state_dir = to;
    config.game_dir = NEXUS_TEST_REPO_ROOT;
    config.repo_root = NEXUS_TEST_REPO_ROOT;
    config.day1_bridge_nova_clis = false;
    config.login_home = (root / "login").string();
    engine::UnifiedServerEngine eng(config);
    const auto opened = eng.open();
    check(opened.ok(), "the engine opens the import: " + opened.what);
    if (!opened.ok()) return;

    std::uint64_t now = 1'800'000'000'000ull;
    if (live) {
        // Mail to ash goes to its main tab, the first on its default instance, and not to the older one in the attic.
        const auto bus = eng.bus().snapshot();
        for (const auto& at : bus.sessions) {
            if (at.id == 7) check(bus.continuing_sessions.at(at.ai_uid) == 7, "ash's main tab is session 7");
        }
        check(eng.drivers().session("2")->config.project_dir == homes + "/ash-attic", "the attic's tab works in the attic");
    }
    for (const fixture::LiveTab& t : seats) {
        const fixture::HomeSeat& s = t.seat;
        const std::string sid = std::to_string(s.session), name = std::string(s.ai) + " (session " + sid + ")";
        const fs::path home = fs::path(homes) / t.dir;
        const auto* snap = eng.drivers().session(sid);
        check(snap != nullptr && snap->config.project_dir == home.string(), name + " works in its own home");
        const std::string prompt = "Water what " + name + " planted.";
        const auto sent = eng.drivers().submit_prompt(sid, prompt, nullptr, false, ++now);
        check(sent.is_ok(), name + " takes the prompt: " + sent.message());
        // fir's Muse account is not the one it starts on, so it has a home of its own.
        const fs::path account_home = snap != nullptr ? snap->config.account_home : std::string();
        std::string log;
        for (int i = 0; i < 1000 && log.find(prompt) == std::string::npos; ++i) {  // bounded: at most 30 s
            (void)eng.drivers().poll_session(sid, 20, now += 20);
            log = slurp(log_of(s.provider, home, account_home));
            const auto* at = eng.drivers().session(sid);
            if (at != nullptr && !at->driver_alive && i > 50) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const std::string found = std::string("id=") + s.id + " said=" + s.said + "\n";
        const bool ok = log.find(found) != std::string::npos && log.find(prompt) != std::string::npos &&
                        log.find("session/new") == std::string::npos && log.find("thread/start") == std::string::npos &&
                        log.find("fresh harness session") == std::string::npos;
        check(ok, name + "'s first turn goes on in v1's conversation; the stub said:\n" + log);
        const auto* after = eng.drivers().session(sid);
        check(after != nullptr && after->vendor_session_id == s.id && after->config.account == fixture::home_account(s),
              name + " keeps v1's id and account");
    }
    check(live || slurp(to + "/harness/muse/maple/.config/muse/auth.json") == fixture::kSignInCanary,
          "maple's home has the login of the account its session is on");
    check(slurp(fs::path(homes) / "ash/working-memory/MEMORY.md") == "- beans by the wall\n",
          "ash's memory is in its home");
    check(eng.drivers().session(live ? "7" : "1")->config.memory_dir == homes + "/ash/working-memory", "and is the one it is given");
    eng.close();
    if (g_fails == 0) fs::remove_all(root, ec);
}

}  // namespace

int main(int argc, char** argv) {
    std::string resume;
    if (const std::string provider = started_as(argc, argv, resume); !provider.empty()) return stub(provider, resume);
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return 2;
    for (const bool live : {false, true}) first_turns(std::string(exe, static_cast<std::size_t>(n)), live);
    std::printf("app_engine_import_homes_test: %d failed\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}
#else
int main() {
    std::printf("app_engine_import_homes_test: Linux only, nothing run\n");
    return 0;
}
#endif
