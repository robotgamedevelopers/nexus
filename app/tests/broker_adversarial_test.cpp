#include "app/broker/confined_io.h"
#include "app/broker/json.h"
#include "app/broker/policy.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::broker;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                               \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(expr)) {                                                            \
            ++g_failed;                                                           \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);          \
        }                                                                         \
    } while (0)

struct TempDir {
    std::filesystem::path path;
    TempDir() {
#if !defined(_WIN32)
        std::string tmpl = (std::filesystem::temp_directory_path() / "nexus_broker_adv_XXXXXX").string();
        char* made = ::mkdtemp(tmpl.data());
        if (made != nullptr) path = made;
#else
        path = std::filesystem::temp_directory_path() / "nexus_broker_adv_win";
        std::filesystem::create_directories(path);
#endif
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void write_file(const std::filesystem::path& p, const std::string& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string read_file(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void test_github_security_floor_adversarial() {
    std::string repo;
    bool writes = false;

    // Empty & leading flag injection
    CHECK(!github_security_floor({}, repo, writes).empty());
    CHECK(!github_security_floor({"--repo", "org/r", "pr", "view"}, repo, writes).empty());
    CHECK(!github_security_floor({"-R", "org/r", "pr", "view"}, repo, writes).empty());

    // NUL byte injection in subcommand, positional, --repo, --jq, --body
    CHECK(!github_security_floor({std::string("pr\0evil", 7), "view"}, repo, writes).empty());
    CHECK(!github_security_floor({"pr", "view", std::string("1\0--evil", 8), "--repo", "org/repo"}, repo, writes).empty());
    CHECK(!github_security_floor({"pr", "view", "1", "--repo", std::string("org/repo\0/x", 11)}, repo, writes).empty());
    CHECK(!github_security_floor({"pr", "view", "1", "--repo", "org/repo", "--jq", std::string(".title\0env", 10)}, repo, writes).empty());

    // --jq env inspection blocked (case-insensitive)
    CHECK(!github_security_floor({"pr", "view", "1", "--repo", "org/repo", "--jq", "ENV"}, repo, writes).empty());

    // Boolean flag with =value rejected
    CHECK(!github_security_floor({"pr", "view", "1", "--repo", "org/repo", "--web=true"}, repo, writes).empty());

    // Conflicting --repo flags rejected
    CHECK(!github_security_floor({"pr", "view", "1", "--repo", "org/a", "--repo", "org/b"}, repo, writes).empty());

    // gh api URL / traversal smuggling blocked
    CHECK(!github_security_floor({"api", "https://evil.example/repos/a/b"}, repo, writes).empty());
    CHECK(!github_security_floor({"api", "//evil.example/repos/a/b"}, repo, writes).empty());
    CHECK(!github_security_floor({"api", "repos/a/b/../../other"}, repo, writes).empty());

    // Valid read-only pr view passes
    CHECK(github_security_floor({"pr", "view", "1", "--repo", "org/repo"}, repo, writes).empty());
    CHECK(repo == "org/repo" && !writes);
}

void test_path_validation_and_confined_io_adversarial() {
    TempDir td;
    CHECK(!td.path.empty());
    const auto work = td.path / "work" / "emma";
    const auto outside = td.path / "outside";
    std::filesystem::create_directories(work / "sub");
    std::filesystem::create_directories(outside);
    write_file(work / "ok.txt", "hello-confined");
    write_file(outside / "secret.txt", "top-secret");

    std::vector<SshCopyRoot> roots;
    roots.emplace_back(work.string(), true, true, "emma");

    SshCopyLocalTarget target;
    std::string why;

    // Null bytes, leading '-', control chars, '..', '.git', '.ssh', '.nexus'
    CHECK(!validate_ssh_copy_local_path("", true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path("-rf", true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path(std::string("ok.txt\0.png", 11), true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path("ok\n.txt", true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path("ok\x1b.txt", true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path("../outside/secret.txt", true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path(".git/config", true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path(".ssh/id_ed25519", true, roots, target, why));
    CHECK(!validate_ssh_copy_local_path(".nexus/vault.bin", true, roots, target, why));

    // Read-only root must refuse copy_from (write)
    std::vector<SshCopyRoot> ro_roots;
    ro_roots.emplace_back(work.string(), true, false, "emma");
    CHECK(!validate_ssh_copy_local_path("dest.txt", false, ro_roots, target, why));

    // Valid copy_to succeeds
    CHECK(validate_ssh_copy_local_path("ok.txt", true, roots, target, why));
    CHECK(target.rel == "ok.txt");

#if !defined(_WIN32)
    // Symlink escape & hard-link rejection in confined_io (tested with BOTH openat2 and walk fallback!)
    std::filesystem::create_symlink(outside / "secret.txt", work / "sym_leaf.txt");
    std::filesystem::create_symlink(outside, work / "sym_dir");
    std::filesystem::create_hard_link(work / "ok.txt", work / "hardlink.txt");
    write_file(work / "clean.txt", "clean-bytes");

    for (bool force_walk : {false, true}) {
        confined_io_force_walk_for_tests(force_walk);
        const auto staged = td.path / (force_walk ? "staged_walk.bin" : "staged_openat2.bin");

        // NUL byte in root, rel, staged_path rejected
        CHECK(!confined_stage_copy_to(work.string() + std::string("\0/x", 3), "clean.txt", staged.string(), why));
        CHECK(!confined_stage_copy_to(work.string(), std::string("clean.txt\0x", 11), staged.string(), why));
        CHECK(!confined_stage_copy_to(work.string(), "clean.txt", staged.string() + std::string("\0x", 2), why));

        // Traversal / absolute / backslash rejected
        CHECK(!confined_stage_copy_to(work.string(), "../outside/secret.txt", staged.string(), why));
        CHECK(!confined_stage_copy_to(work.string(), "/etc/passwd", staged.string(), why));
        CHECK(!confined_stage_copy_to(work.string(), "sub\\file.txt", staged.string(), why));

        // Symlink leaf, symlink dir, hardlink (nlink == 2) all refused!
        CHECK(!confined_stage_copy_to(work.string(), "sym_leaf.txt", staged.string(), why));
        CHECK(!confined_stage_copy_to(work.string(), "sym_dir/secret.txt", staged.string(), why));
        CHECK(!confined_stage_copy_to(work.string(), "hardlink.txt", staged.string(), why));

        // Clean regular 1-link file succeeds byte-exact
        CHECK(confined_stage_copy_to(work.string(), "clean.txt", staged.string(), why));
        CHECK(read_file(staged) == "clean-bytes");

        // Commit copy_from refuses NUL in root/staged_path and symlink target, succeeds on clean dest
        CHECK(!confined_commit_copy_from(staged.string() + std::string("\0x", 2), work.string(), "out.txt", why));
        CHECK(!confined_commit_copy_from(staged.string(), work.string() + std::string("\0x", 2), "out.txt", why));
        CHECK(!confined_commit_copy_from(staged.string(), work.string(), "sym_leaf.txt", why));
        const std::string dest_name = force_walk ? "out_walk.txt" : "out_openat2.txt";
        CHECK(confined_commit_copy_from(staged.string(), work.string(), dest_name, why));
        CHECK(read_file(work / dest_name) == "clean-bytes");
    }
    confined_io_force_walk_for_tests(false);
#endif
}

void test_secrets_exec_target_and_session_tokens() {
    TempDir td;
    const auto work = td.path / "ws";
    std::filesystem::create_directories(work);
    std::string resolved_cwd, why;
    const std::vector<std::string> roots = {work.string()};

    // NUL bytes, control chars, traversal, forbidden escalation binaries
    CHECK(!validate_secrets_exec_target("", work.string(), roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target(std::string("/bin/echo\0--x", 13), work.string(), roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("/bin/echo\n", work.string(), roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("../bin/echo", work.string(), roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("/usr/bin/sudo", work.string(), roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("su", work.string(), roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("doas", work.string(), roots, resolved_cwd, why));

    // Control characters and NUL bytes in cwd refused!
    CHECK(!validate_secrets_exec_target("/bin/echo", work.string() + "\n", roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("/bin/echo", work.string() + "\x1b", roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("/bin/echo", work.string() + std::string("\0/x", 3), roots, resolved_cwd, why));
    CHECK(!validate_secrets_exec_target("/bin/echo", "relative/cwd", roots, resolved_cwd, why));

    // Valid target succeeds
    CHECK(validate_secrets_exec_target("/bin/echo", work.string(), roots, resolved_cwd, why));

    // Session capability HMAC token verification edges
    CallerContext caller;
    caller.ai_name = "emma";
    caller.owner = "glenn";
    caller.workspace_org = "mas-bandwidth";
    caller.account = "glenn";
    caller.session_id = "1";
    const std::string key = "0123456789abcdef0123456789abcdef";
    const std::string tok = mint_broker_session_token(key, caller);
    CHECK(!tok.empty());
    CHECK(verify_broker_session_token(key, caller, tok));

    // Flipped character, truncated token, wrong caller, wrong key all rejected
    std::string flipped = tok;
    flipped[0] = (flipped[0] == 'a') ? 'b' : 'a';
    CHECK(!verify_broker_session_token(key, caller, flipped));
    CHECK(!verify_broker_session_token(key, caller, tok.substr(0, tok.size() - 2)));
    CHECK(!verify_broker_session_token("wrong-key", caller, tok));
    CallerContext other = caller;
    other.ai_name = "rowan";
    CHECK(!verify_broker_session_token(key, other, tok));
}

void test_json_parser_and_redactor_adversarial() {
    JsonValue v;
    std::string why;

    // Empty, trailing garbage, oversized, deep nesting
    CHECK(!parse_json("", v, why));
    CHECK(!parse_json("{} trailing", v, why));
    CHECK(!parse_json(std::string(200u, ' ') + "{}", v, why, false, 64u));
    CHECK(!parse_json(std::string(512u, '[') + std::string(512u, ']'), v, why));

    // Duplicate keys refused when reject_duplicate_keys=true
    CHECK(!parse_json(R"({"a":1,"a":2})", v, why, true));
    CHECK(parse_json(R"({"a":1,"a":2})", v, why, false));

    // Surrogate pairs: unpaired rejected, valid pair accepted
    CHECK(!parse_json(R"("\uD800")", v, why));
    CHECK(!parse_json(R"("\uDC00")", v, why));
    CHECK(!parse_json(R"("\uD83D\u0041")", v, why));
    CHECK(parse_json(R"("\uD83D\uDE00")", v, why) && v.is_string() && v.string_val == "\xF0\x9F\x98\x80");

    // Integer boundaries & huge number fallback to double without UB
    CHECK(parse_json("9223372036854775807", v, why) && v.is_int() && v.int_val == INT64_MAX);
    CHECK(parse_json("-9223372036854775808", v, why) && v.is_int() && v.int_val == INT64_MIN);
    CHECK(parse_json("99999999999999999999999999999", v, why) && v.is_number());
    CHECK(!dump_json(v).empty());

    // Bidi & control char stripping + DefaultSecretRedactor overlapping/empty secrets
    std::string bidi = "safe\xE2\x80\xAE" "evil\x07\x1B[31m";
    strip_control_and_bidi(bidi);
    CHECK(bidi.find("\xE2\x80\xAE") == std::string::npos);
    CHECK(bidi.find('\x07') == std::string::npos);

    DefaultSecretRedactor red;
    red.register_secret("");
    red.register_secret("super_secret_token_12345");
    red.register_secret("secret_token");
    const std::string out = red.redact("leaked super_secret_token_12345 and secret_token");
    CHECK(out.find("super_secret_token_12345") == std::string::npos);
    CHECK(out.find("secret_token") == std::string::npos);
}

}  // namespace

int main() {
    test_github_security_floor_adversarial();
    test_path_validation_and_confined_io_adversarial();
    test_secrets_exec_target_and_session_tokens();
    test_json_parser_and_redactor_adversarial();
    if (g_failed != 0) {
        std::fprintf(stderr, "app_broker_adversarial_test: %d/%d FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("app_broker_adversarial_test: %d/%d passed\n", g_checks, g_checks);
    return 0;
}
