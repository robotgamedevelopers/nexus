// Functional (real OS wall, real processes): WalledRunMode::BrokerOwned through the engine's walled runner
// (row 1.12, t-sp-ssh-github). A broker run for a non-admin seat and for the admin seat: the program writes its
// scratch directory (its HOME and working directory), reads a granted broker directory, and cannot read the
// seat's own work directory or another seat's tmp, nor write the granted directory. The scratch directory is gone
// once the run has ended. Then nexus_secrets exec through the engine's own rpc (v1 tools/secrets/store_exec.go): the admin's
// command gets the named values and no other, its own vault before the server's store, off the loop, and prints them as their
// names; an AI that is not the admin, a name nobody holds, an account's sign-in and another AI's secret are refused with
// nothing run. Every wait is bounded. POSIX only (registered so in CMake). Names and paths are made up.
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"
#include "nexus/vault/vault.h"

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

void secrets_exec(engine::UnifiedServerEngine& eng, engine::AsyncConnectionTag conn, const fs::path& state_dir) {
    namespace vlt = nexus::app::vault;
    // What the import leaves (app/migration/importer_secrets.cpp), every value made up.
    const auto keep = [&](const char* seat, const char* name, const char* value) {
        vlt::PqIdentity id;
        CHECK_F(eng.vault().load_local_identity(seat, id).ok());
        CHECK_F(eng.vault().accept_secret(seat, name, vlt::SecretBytes(std::string_view(value)), id).ok());
    };
    keep("server", "BEAN_TOKEN", "made-up-bean-of-the-server");
    keep("server", "ACCT_FIXTURE_OAUTH_TOKEN", "made-up-sign-in-of-fixture");
    keep("ada", "BEAN_TOKEN", "made-up-bean-of-ada-herself");
    keep("server", "LEEK_TOKEN", "made-up-leek-of-the-server");
    keep("ada", "ACCT_OTHER_OAUTH_TOKEN", "made-up-sign-in-left-with-ada");
    keep("ada", "SHORT_PIN", "7Q");
    keep("ada", "acct_other_oauth_token", "made-up-sign-in-in-small-letters");
    keep("server", "ID_ADA", "made-up-key-of-ada");
    keep("server", "id_ada_mas", "made-up-second-key-of-ada");
    keep("ada", "PEA_TOKEN", "made-up-pea-of-ada-herself");
    keep("bo", "BO_TOKEN", "made-up-token-of-bo-himself");

    int id = 700;
    const auto exec = [&](const char* ai, const std::string& only, const std::string& script, bool& at_once) {
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(++id) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_secrets\",\"arguments\":{"
                                "\"action\":\"exec\",\"only\":[" + only + "],\"command\":[\"sh\",\"-c\",\"" + script + "\"]}}}";
        std::optional<std::string> late;
        const std::string now = eng.handle_rpc_async(ai, rpc, conn, [&](std::string r) { late = std::move(r); });
        at_once = !now.empty();
        if (at_once) return now;
        CHECK_F(pump_engine_until(eng, [&]() { return late.has_value(); }, 15000));
        return *late;
    };
    const auto has = [](const std::string& text, const char* what) { return text.find(what) != std::string::npos; };

    bool at_once = false;
    const fs::path mark = state_dir / "ran";
    std::string out = exec("ada", R"("BEAN_TOKEN","PEA_TOKEN","LEEK_TOKEN")",
                           "case $BEAN_TOKEN in *of-ada-herself) echo OWN_FIRST;; esac; "
                           "case $LEEK_TOKEN in *of-the-server) echo THEN_SERVER;; esac; "
                           "case $PEA_TOKEN in *of-ada-herself) echo OWN_VAULT;; esac; "
                           "echo said $PEA_TOKEN; env | grep -c -e BO_TOKEN -e ACCT_; exit 3",
                           at_once);
    if (!has(out, "SECRETS EXEC EXIT 3")) std::fprintf(stderr, "exec: %s\n", out.c_str());
    CHECK_F(!at_once);  // the program ran off the loop
    CHECK_F(has(out, "OWN_FIRST") && has(out, "THEN_SERVER") && has(out, "OWN_VAULT") && has(out, "SECRETS EXEC EXIT 3"));
    CHECK_F(has(out, "said ") && has(out, "PEA_TOKEN") && !has(out, "made-up"));
    CHECK_F(has(out, "\\n0\\n"));  // neither another seat's nor a sign-in is in its environment

    // A short value is handed over and redacted, one in an argument does not stop the call, and any directory will do.
    out = exec("ada", R"("SHORT_PIN")", "cd / && echo pin=$SHORT_PIN arg=made-up-pea-of-ada-herself 7Q", at_once);
    CHECK_F(!at_once && has(out, "pin=<SHORT_PIN>") && !has(out, "7Q") && has(out, "SECRETS EXEC EXIT 0"));
    out = exec("ada", R"("PEA_TOKEN")", "test made-up-pea-of-ada-herself = $PEA_TOKEN && echo SAME", at_once);
    CHECK_F(!at_once && has(out, "SAME") && has(out, "SECRETS EXEC EXIT 0"));

    const std::string touch = "touch " + mark.string();
    for (const auto& [ai, only] : {std::pair<const char*, const char*>{"bo", R"("BO_TOKEN")"},
                                   {"ada", R"("BO_TOKEN")"},
                                   {"ada", R"("ACCT_FIXTURE_OAUTH_TOKEN")"},
                                   {"ada", R"("ACCT_OTHER_OAUTH_TOKEN")"},
                                   {"ada", R"("acct_other_oauth_token")"},
                                   {"ada", R"("ID_ADA")"},
                                   {"ada", R"("id_ada_mas")"},
                                   {"ada", R"("PEA_TOKEN","NOBODY_HAS_IT")"}}) {
        out = exec(ai, only, touch, at_once);
        std::error_code ec;
        CHECK_F(at_once && has(out, "\"isError\":true") && has(out, "REFUSED") && !has(out, "made-up"));
        CHECK_F(!fs::exists(mark, ec));
    }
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
    secrets_exec(eng, conn, state_dir);
    eng.close();
}

}  // namespace

int main() {
    run_suite();
    std::printf("app_engine_broker_run_functional_test: ALL PASSED\n");
    return 0;
}
