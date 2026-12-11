#include "secrets_cli.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"

namespace fs = std::filesystem;
namespace sec = nexus::tools::secrets;
namespace vault = nexus::app::vault;

namespace {

int g_checks = 0;
int g_fails = 0;

void check_impl(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_fails;
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

struct RunRes {
    int rc = 0;
    std::string out;
    std::string err;
};

RunRes run_with(const std::vector<std::string>& args,
                const std::string& stdin_text = {},
                const std::map<std::string, std::string>& env = {},
                sec::ExecRunner runner = nullptr) {
    std::istringstream in(stdin_text);
    std::ostringstream out, err;
    sec::CliContext ctx;
    ctx.in = &in;
    ctx.out = &out;
    ctx.err = &err;
    ctx.env = env;
    ctx.exec_runner = std::move(runner);
    RunRes r;
    r.rc = sec::run_cli(args, ctx);
    r.out = out.str();
    r.err = err.str();
    return r;
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "nexus_tools_secrets_cpp_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    const std::string store_dir = (root / "store").string();
    const std::string pins_dir = (root / "pins").string();

    // 1. Help & per-verb -h
    {
        const RunRes r = run_with({"help"});
        CHECK(r.rc == sec::kExitOk);
        CHECK(r.out.find("nexus-secrets init") != std::string::npos);
        CHECK(r.out.find("nexus-secrets exec") != std::string::npos);

        const RunRes eh = run_with({"exec", "-h"});
        CHECK(eh.rc == sec::kExitOk);
        CHECK(eh.out.find("nexus-secrets exec") != std::string::npos);
        CHECK(eh.out.find("nexus-secrets init") == std::string::npos);
    }

    // 2. Init refuses path traversal and classical age1... recovery keys; accepts PQ recovery key + writes pin
    vault::PqIdentity rec_id;
    CHECK(vault::generate_pq_identity(rec_id).ok());
    {
        const RunRes trav = run_with({"init", "--store", store_dir + "/../escape"});
        CHECK(trav.rc == sec::kExitRefused);
        CHECK(trav.err.find("SECRETS INIT REFUSED reason=no-store") != std::string::npos);

        const RunRes classic = run_with({
            "init", "--store", store_dir,
            "--recovery", "age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p",
        });
        CHECK(classic.rc == sec::kExitRefused);
        CHECK(classic.err.find("SECRETS INIT REFUSED reason=recovery-key") != std::string::npos);

        // Clean partial empty dir if load created it before recovery refusal
        fs::remove_all(store_dir, ec);
        const RunRes ok = run_with({
            "init", "--store", store_dir,
            "--recovery", rec_id.pub.bech32,
            "--pins", pins_dir,
        });
        CHECK(ok.rc == sec::kExitOk);
        CHECK(ok.out.find("SECRETS INIT OK store=") != std::string::npos);
        CHECK(fs::exists(fs::path(pins_dir) / "recovery.pub"));

        // Re-init on non-empty store is refused
        const RunRes dup = run_with({"init", "--store", store_dir});
        CHECK(dup.rc == sec::kExitRefused);
    }

    // 3. Seat add (refuses "recovery" and invalid names; generates PQ identity) + seat list
    {
        const RunRes bad_rec = run_with({"seat", "add", "recovery", "--store", store_dir});
        CHECK(bad_rec.rc == sec::kExitRefused);

        const RunRes add_emma = run_with({"seat", "add", "emma", "--store", store_dir, "--admin"});
        CHECK(add_emma.rc == sec::kExitOk);
        CHECK(add_emma.out.find("SECRETS SEAT ADD OK seat=emma recipient=nxpq1") != std::string::npos);

        const RunRes list = run_with({"seat", "list", "--store", store_dir});
        CHECK(list.rc == sec::kExitOk);
        CHECK(list.out.find("emma ai=emma admin=yes recipient=nxpq1") != std::string::npos);
    }

    // 4. Set & names: never echoes secret value; refuses identityEnv names & invalid names
    const std::string secret_a = "ghp_SUPER_SECRET_TOKEN_ALPHA_9876543210";
    const std::string secret_b = "sk_ant_SECOND_SECRET_BETA_1234567890";
    {
        const RunRes blocked = run_with({"set", "NOVA_SECRETS_KEY", "--store", store_dir, "--as", "emma"}, "x\n");
        CHECK(blocked.rc == sec::kExitRefused);
        CHECK(blocked.err.find("SECRETS SET REFUSED reason=no-name") != std::string::npos);

        const RunRes set1 = run_with({"set", "GH_TOKEN", "--store", store_dir, "--as", "emma"}, secret_a + "\n");
        CHECK(set1.rc == sec::kExitOk);
        CHECK(set1.out.find("SECRETS SET OK as=emma name=GH_TOKEN") != std::string::npos);
        CHECK(set1.out.find(secret_a) == std::string::npos);
        CHECK(set1.err.find(secret_a) == std::string::npos);

        const RunRes set2 = run_with({"set", "API_KEY", "--store", store_dir, "--as", "emma"}, secret_b + "\r\n");
        CHECK(set2.rc == sec::kExitOk);
        CHECK(set2.out.find(secret_b) == std::string::npos);

        const RunRes names = run_with({"names", "--store", store_dir, "--as", "emma"});
        CHECK(names.rc == sec::kExitOk);
        CHECK(names.out.find("GH_TOKEN\n") != std::string::npos);
        CHECK(names.out.find("API_KEY\n") != std::string::npos);
        CHECK(names.out.find(secret_a) == std::string::npos);
        CHECK(names.out.find(secret_b) == std::string::npos);
    }

    // 5. Exec: injects ONLY --only secrets, strips ALL identityEnv vars, propagates child exit code, returns 125 on refusal
    {
        sec::ExecInvocation seen;
        auto mock_runner = [&](const sec::ExecInvocation& inv) {
            seen = inv;
            return sec::ExecOutcome{42, {}, {}};
        };
        std::map<std::string, std::string> ambient = {
            {"PATH", "/usr/bin:/bin"},
            {"NOVA_SECRETS_KEY", store_dir + "/keys/emma.nxkey"},
            {"NOVA_SECRETS_STORE", "/should/be/stripped"},
            {"NOVA_SECRETS_SEAT", "emma"},
            {"SOPS_AGE_KEY", "AGE-SECRET-KEY-SHOULD-BE-STRIPPED"},
            {"SOPS_AGE_KEY_FILE", "/should/be/stripped"},
            {"SOPS_KEYSERVICE", "unix:///should/be/stripped"},
        };
        const RunRes ex = run_with(
            {"exec", "--only", "GH_TOKEN", "--store", store_dir, "--as", "emma", "--", "/usr/bin/env", "arg1"},
            {}, ambient, mock_runner);
        CHECK(ex.rc == 42);
        CHECK(ex.err.find("SECRETS EXEC STARTING as=emma keys=1 cmd=env") != std::string::npos);
        CHECK(ex.out.find(secret_a) == std::string::npos);
        CHECK(ex.err.find(secret_a) == std::string::npos);
        CHECK(seen.argv.size() == 2u && seen.argv[0] == "/usr/bin/env" && seen.argv[1] == "arg1");
        CHECK(seen.child_env["GH_TOKEN"] == secret_a);
        CHECK(seen.child_env.count("API_KEY") == 0u);  // NOT in --only!
        CHECK(seen.child_env["PATH"] == "/usr/bin:/bin");
        for (const auto& blocked : sec::identity_env_blocklist()) {
            CHECK(seen.child_env.count(blocked) == 0u);
        }

        // Refusal cases return exit 125 and never invoke runner
        bool called = false;
        auto fail_runner = [&](const sec::ExecInvocation&) {
            called = true;
            return sec::ExecOutcome{0, {}, {}};
        };
        const RunRes miss = run_with(
            {"exec", "--only", "NONEXISTENT", "--store", store_dir, "--as", "emma", "--", "/bin/true"},
            {}, ambient, fail_runner);
        CHECK(miss.rc == sec::kExitExecRefused);
        CHECK(miss.err.find("SECRETS EXEC REFUSED reason=no-name") != std::string::npos);
        CHECK(!called);

        const RunRes dup = run_with(
            {"exec", "--only", "GH_TOKEN,GH_TOKEN", "--store", store_dir, "--as", "emma", "--", "/bin/true"},
            {}, ambient, fail_runner);
        CHECK(dup.rc == sec::kExitExecRefused);
        CHECK(dup.err.find("SECRETS EXEC REFUSED reason=duplicate-name") != std::string::npos);
        CHECK(!called);

        const RunRes nocmd = run_with(
            {"exec", "--only", "GH_TOKEN", "--store", store_dir, "--as", "emma"},
            {}, ambient, fail_runner);
        CHECK(nocmd.rc == sec::kExitExecRefused);
        CHECK(nocmd.err.find("SECRETS EXEC REFUSED reason=no-command") != std::string::npos);
        CHECK(!called);
    }

    // 6. mcp-call: names, seat_list, and exec with Redactor scrubbing echoed secrets from stdout/stderr
    {
        const RunRes mn = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"action":"names"})");
        CHECK(mn.rc == sec::kExitOk);
        CHECK(mn.out.find("\"ok\":true") != std::string::npos);
        CHECK(mn.out.find("\"GH_TOKEN\"") != std::string::npos);
        CHECK(mn.out.find(secret_a) == std::string::npos);

        const RunRes ms = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"action":"seat_list"})");
        CHECK(ms.rc == sec::kExitOk);
        CHECK(ms.out.find("\"emma\"") != std::string::npos);

        auto leaky_runner = [&](const sec::ExecInvocation&) {
            return sec::ExecOutcome{0, "leaked=" + secret_a, "err=" + secret_a};
        };
        const RunRes me = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"action":"exec","only":["GH_TOKEN"],"command":["/bin/echo","hi"]})",
            {}, leaky_runner);
        CHECK(me.rc == sec::kExitOk);
        CHECK(me.out.find("\"ok\":true") != std::string::npos);
        CHECK(me.out.find(secret_a) == std::string::npos);  // scrubbed by Redactor!
        CHECK(me.out.find("<GH_TOKEN>") != std::string::npos);
    }

    // 7. Rekey: re-seals seat to new PQ recipient and refuses classical key
    {
        vault::PqIdentity new_id;
        CHECK(vault::generate_pq_identity(new_id).ok());

        const RunRes bad_rk = run_with({
            "rekey", "--store", store_dir, "--as", "emma",
            "--new-pub", "age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p",
        });
        CHECK(bad_rk.rc == sec::kExitRefused);

        const RunRes ok_rk = run_with({
            "rekey", "--store", store_dir, "--as", "emma",
            "--new-pub", new_id.pub.bech32,
        });
        CHECK(ok_rk.rc == sec::kExitOk);
        CHECK(ok_rk.out.find("SECRETS REKEY OK seat=emma") != std::string::npos);

        // Save new private identity to a key file and verify unwrap with --key succeeds
        const std::string new_key_path = (root / "emma_new.nxkey").string();
        const std::string enc = vault::encode_private_identity(new_id);
        CHECK(vault::fs::durable_replace(new_key_path, enc.data(), enc.size()).ok());

        const RunRes names_after = run_with({
            "names", "--store", store_dir, "--as", "emma", "--key", new_key_path,
        });
        CHECK(names_after.rc == sec::kExitOk);
        CHECK(names_after.out.find("GH_TOKEN\n") != std::string::npos);
    }

    fs::remove_all(root, ec);
    std::printf("nexus_secrets_cli_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
