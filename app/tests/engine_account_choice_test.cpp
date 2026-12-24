// Which account a stored session runs on when nexus-config/ais.json and accounts.json change between two starts of the
// server (v1 Hub::settleOne, hub.cpp:3407-3556, and Drivers::resolve, drivers.cpp:687-760): its own while its AI has it,
// whatever the AI's first or preferred account is now; the AI's choice once it is taken away; the harness of the account's
// provider. The server starts in every case. Made-up names, no login, no process.
#include "app/engine/engine.h"
#include "app/outbound/tests/check.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <random>

namespace {

namespace fs = std::filesystem;
namespace drv = nexus::app::drivers;
using namespace nexus::app;

struct Server {
    fs::path base = fs::temp_directory_path() / ("nexus-account-choice-" + std::to_string(std::random_device{}()));
    drv::MockProcessHost host;
    std::unique_ptr<engine::UnifiedServerEngine> eng;

    Server() {
        fs::create_directories(base / "nexus-config");
        fs::create_directories(base / "bin");
        for (const char* p : {"claude", "codex"}) {
            put(std::string("bin/") + p, "#!/bin/sh\nexit 0\n");
            fs::permissions(base / "bin" / p, fs::perms::owner_all);
        }
        const auto at = [&](const char* p) { return "\"" + (base / "bin" / p).generic_string() + "\""; };
        put("nexus-config/driver-launch.json",
            "{\"version\":1,\"binaries\":{\"claude\":" + at("claude") + ",\"codex\":" + at("codex") + "}}");
    }
    ~Server() {
        if (eng) eng->close();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    void put(const std::string& rel, const std::string& text) { std::ofstream(base / rel) << text; }

    // Starts the server on this roster: the provider of a, b and c, and bo's accounts, in order.
    bool start(const std::string& providers, const std::string& bo, const std::string& more = {}) {
        if (eng) eng->close();
        std::string accounts;
        const char* names[] = {"a", "b", "c"};
        for (std::size_t i = 0; i < 3; ++i) {
            accounts += std::string(i ? "," : "") + "{\"name\":\"" + names[i] + "\",\"provider\":\"" +
                        (providers[i] == 'x' ? "codex" : "claude") + "\",\"billing\":\"subscription\"}";
        }
        put("nexus-config/accounts.json", "{\"version\":3,\"owner\":\"pat\",\"accounts\":[" + accounts + "]}");
        put("nexus-config/ais.json", "{\"version\":2,\"ais\":[{\"name\":\"bo\",\"accounts\":" + bo + ",\"admin\":true" + more + "}]}");
        engine::EngineConfig cfg;
        cfg.state_dir = base.string();
        cfg.driver_process_host_override = &host;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        const auto st = eng->open();
        CHECK_MSG(st.ok(), st.what);
        return st.ok();
    }
    // bo's one session.
    const drv::SessionConfig& session() {
        const auto ids = eng->drivers().session_ids();
        CHECK(ids.size() == 1);
        return eng->drivers().session(ids.front())->config;
    }
};

}  // namespace

int main() {
    Server s;
    if (!s.start("ccx", R"(["a","b"])")) return check::finish("engine_account_choice_test");
    CHECK(s.session().account == "a" && s.session().harness == drv::Harness::Claude);
    {
        auto cfg = s.session();
        cfg.model = "opus";
        CHECK(s.eng->drivers().create_or_update_session(cfg).is_ok());
    }
    // b is first now, or preferred: a is still bo's, and the session stays on it.
    CHECK(s.start("ccx", R"(["b","a"])") && s.session().account == "a");
    CHECK(s.start("ccx", R"(["a","b"])", R"(,"preferred":"b")") && s.session().account == "a");
    CHECK(s.session().model == "opus");
    // a is taken from bo: the session goes to the AI's choice, with what it had.
    CHECK(s.start("ccx", R"(["b"])") && s.session().account == "b" && s.session().model == "opus");
    CHECK(s.start("ccx", R"(["a","b"])") && s.session().account == "b");
    // Only the Codex account is left: another harness, its own program and home, and no model of the old one's.
    CHECK(s.start("ccx", R"(["c"])") && s.session().account == "c" && s.session().harness == drv::Harness::Codex);
    CHECK(s.session().model.empty());
    CHECK(fs::path(s.session().binary).filename() == "codex");
    CHECK(s.session().account_home.find("codex") != std::string::npos);
    // The account's own provider changed.
    CHECK(s.start("ccc", R"(["c"])") && s.session().account == "c" && s.session().harness == drv::Harness::Claude);
    CHECK(fs::path(s.session().binary).filename() == "claude");
    return check::finish("engine_account_choice_test");
}
