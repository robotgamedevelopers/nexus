// Functional (real OS wall, real processes): WalledRunMode::BrokerOwned through the engine's walled runner
// (row 1.12, t-sp-ssh-github). A broker run for a non-admin seat and for the admin seat: the program writes its
// scratch directory (its HOME and working directory), reads a granted broker directory, and cannot read the
// seat's own work directory or another seat's tmp, nor write the granted directory. The scratch directory is gone
// once the run has ended. Every wait is bounded. POSIX only (registered so in CMake). Names and paths are made up.
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <sys/stat.h>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace cp = nexus::core::platform;

namespace {

#define CHECK_F(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "CHECK_F failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            std::abort();                                                                         \
        }                                                                                         \
    } while (0)

void write_text_file(const fs::path& p, const std::string& data, mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs << data;
    }
    CHECK_F(::chmod(p.c_str(), mode) == 0);
}

void setup_roster(const fs::path& state_dir) {
    (void)cp::remove_tree(state_dir.string());
    CHECK_F(cp::durable_make_directory(state_dir.string()).ok());
    CHECK_F(::chmod(state_dir.c_str(), 0700) == 0);
    const fs::path cfg = state_dir / "nexus-config";
    write_text_file(cfg / "accounts.json",
                    R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
                    R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_text_file(cfg / "ais.json",
                    R"({"version":2,"ais":[)"
                    R"({"name":"bo","accounts":["fixture"],"admin":false},)"
                    R"({"name":"ada","accounts":["fixture"],"admin":true}]})");
}

template <typename Pred>
bool pump_engine_until(engine::UnifiedServerEngine& eng, Pred&& pred, int max_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)eng.check_async_deadlines();
        (void)eng.drain_async_completions();
        if (pred()) return true;
        eng.wait_for_async_wakeup(15);
    }
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    return pred();
}

std::string line_value(const std::string& text, const std::string& key) {
    const std::size_t at = text.find(key + "=");
    if (at == std::string::npos) return {};
    const std::size_t end = text.find('\n', at);
    return text.substr(at + key.size() + 1, end == std::string::npos ? std::string::npos : end - at - key.size() - 1);
}

void run_suite() {
    const fs::path base = fs::current_path() / ("bro_" + std::to_string(cp::current_process_id()));
    (void)cp::remove_tree(base.string());
    std::error_code ec;
    fs::create_directories(base, ec);
    CHECK_F(::chmod(base.c_str(), 0700) == 0);
    struct Cleanup {
        fs::path p;
        ~Cleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};

    const fs::path state_dir = base / "state";
    setup_roster(state_dir);

    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.async_jobs_manual_executor = false;
    engine::UnifiedServerEngine eng(cfg);
    const cp::Status open_st = eng.open();
    if (!open_st.ok()) std::fprintf(stderr, "engine open failed: %s\n", open_st.what.c_str());
    CHECK_F(open_st.ok());
    CHECK_F(eng.walled_runner() != nullptr);

    // The broker's own directory (the engine made it, 0700) and a granted directory in it.
    const fs::path broker = state_dir / "broker";
    const fs::path granted = broker / "gh-fixture";
    fs::create_directories(granted, ec);
    CHECK_F(::chmod(granted.c_str(), 0700) == 0);
    write_text_file(granted / "config.txt", "GRANTED_READ_OK\n");
    // What a broker run must never reach: the seat's own work dir and another seat's tmp.
    const fs::path seat_work = state_dir / "work" / "bo";
    const fs::path other_tmp = state_dir / "tmp" / "other";
    write_text_file(seat_work / "secret.txt", "SEAT_WORK_SECRET\n");
    write_text_file(other_tmp / "secret.txt", "OTHER_TMP_SECRET\n");

    const engine::AsyncConnectionTag conn = eng.open_async_connection(301);
    const std::string script =
        "echo \"home=$HOME\"\n"
        "echo \"pwd=$(pwd)\"\n"
        "touch \"$HOME/w\" && echo SCRATCH_WRITE_OK\n"
        "cat \"$1\"\n"
        "if cat \"$2\" 2>/dev/null; then echo LEAK_SEAT_WORK; fi\n"
        "if cat \"$3\" 2>/dev/null; then echo LEAK_OTHER_TMP; fi\n"
        "if touch \"$4/new\" 2>/dev/null; then echo LEAK_GRANT_WRITE; fi\n"
        "exit 0\n";

    for (const char* ai : {"bo", "ada"}) {
        engine::WalledRunRequest req;
        req.caller_ai = ai;
        req.conn = conn;
        req.tool_name = "nexus_github";
        req.mode = engine::WalledRunMode::BrokerOwned;
        req.argv = {"/bin/sh", "-c", script, "_", (granted / "config.txt").string(), (seat_work / "secret.txt").string(),
                    (other_tmp / "secret.txt").string(), granted.string()};
        req.broker_grant.read_dirs = {granted.string()};
        req.timeout_ms = 10000;

        std::optional<engine::WalledRunResult> res;
        const cp::Status st = eng.walled_runner()->submit(std::move(req),
                                                          [&](engine::WalledRunResult r) { res = std::move(r); });
        if (!st.ok()) std::fprintf(stderr, "%s: submit refused: %s\n", ai, st.what.c_str());
        CHECK_F(st.ok());
        CHECK_F(pump_engine_until(eng, [&]() { return res.has_value(); }, 15000));
        if (!res->ok) {
            std::fprintf(stderr, "%s: run failed: exit=%d err=%s\nstdout:\n%s\nstderr:\n%s\n", ai, res->exit_code,
                         res->error.c_str(), res->stdout_text.c_str(), res->stderr_text.c_str());
        }
        CHECK_F(res->ok && res->exit_code == 0);
        const std::string& out = res->stdout_text;
        CHECK_F(out.find("SCRATCH_WRITE_OK") != std::string::npos);
        CHECK_F(out.find("GRANTED_READ_OK") != std::string::npos);
        CHECK_F(out.find("LEAK_") == std::string::npos);
        CHECK_F(out.find("SECRET") == std::string::npos);
        const std::string home = line_value(out, "home");
        CHECK_F(home.find("/broker/runs/" + std::string(ai) + "-") != std::string::npos);
        CHECK_F(line_value(out, "pwd") == home);
        CHECK_F(!fs::exists(fs::path(home), ec));
        CHECK_F(!fs::exists(granted / "new", ec));
    }
    eng.close();
}

}  // namespace

int main() {
    run_suite();
    std::printf("app_engine_broker_run_functional_test: ALL PASSED\n");
    return 0;
}
