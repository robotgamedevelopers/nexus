// Tests of engine layer A12 (app/edges): 100% PQ TLS/SSH enforcement, Secret Redactor, domain & mirror cache
// isolation (mas vs robot), owner-scoped AI keys, walled real git clone/branch/merge/push + push_guard, native C++
// ForgeClient (PR create/view/list, commit check-runs at exact 40-hex SHA, stale-head merge refusal), headless
// BenchWorker (ReservePool + isolated worktree + wall + PATHS confinement), and pinned PlaysRunner (S5 JSON
// inventory, PQ SSH args, clean git check, --check mode, runId idempotency, cancel). Zero sleep calls.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "check.h"
#include "edges/edges.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::edges;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string self_exe;

class AllowAllCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return true; }
};

class TagWallEnforcer final : public WallEnforcer {
public:
    std::vector<std::vector<std::string>> wrapped_argvs;
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        wrapped_argvs.push_back(req.argv);
        if (spec.profile_id == "deny") return Status{Code::invalid, 0, "wall denied"};
        req.environment.push_back("NEXUS_EDGE_WALL=" + spec.profile_id);
#if !defined(_WIN32)
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_EDGE_WALL=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
#else
        std::vector<std::string> wrapped = {self_exe, "wall-wrap"};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
#endif
        return Status{};
    }
};

#if !defined(_WIN32)
// A wall like PlatformWallEnforcer on Linux: a fourth channel, "wall-plan", at child fd 3, whose held copy and child
// copy share one open file description (a pipe holding the plan), so a reader of the held copy eats the child's plan.
class PlanChannelWall final : public WallEnforcer {
public:
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest& req) override {
        std::vector<std::string> wrapped = {"/usr/bin/env", "NEXUS_EDGE_WALL=" + spec.profile_id};
        wrapped.insert(wrapped.end(), req.argv.begin(), req.argv.end());
        req.argv = std::move(wrapped);
        int p[2] = {-1, -1};
        if (::pipe(p) != 0) return Status{Code::os, errno, "pipe"};
        const char plan[] = "PLAN-BYTES-42\n";
        const bool wrote = ::write(p[1], plan, sizeof plan - 1) == static_cast<ssize_t>(sizeof plan - 1);
        ::close(p[1]);
        const int held_copy = ::fcntl(p[0], F_DUPFD_CLOEXEC, 3);
        (void)::fcntl(p[0], F_SETFD, FD_CLOEXEC);
        if (!wrote || held_copy < 0) {
            ::close(p[0]);
            if (held_copy >= 0) ::close(held_copy);
            return Status{Code::os, errno, "plan pipe"};
        }
        req.channels.push_back({{3}, std::string(kWallPlanChannel), nexus::core::platform::Handle(held_copy),
                                nexus::core::platform::Handle(p[0])});
        return Status{};
    }
};
#endif

std::string find_pinned(const std::vector<const char*>& candidates) {
    for (const char* p : candidates) {
#if !defined(_WIN32)
        if (::access(p, X_OK) == 0) return p;
#else
        if (fs::exists(p)) return p;
#endif
    }
    return {};
}

int run_sync_git(const std::string& git_bin, const std::vector<std::string>& args) {
    nexus::core::platform::SpawnOptions so;
    so.argv.push_back(git_bin);
    for (const std::string& a : args) so.argv.push_back(a);
    nexus::core::platform::Process proc;
    if (!nexus::core::platform::Process::spawn(so, proc).ok()) return 127;
    nexus::core::platform::ExitStatus st;
    if (!proc.wait(st).ok()) return 126;
    return st.signaled ? 125 : st.code;
}

std::string abs_work(const std::string& rel) {
    return (fs::current_path() / rel).lexically_normal().string();
}

// Built-in deterministic sub-commands run inside walled held jobs (zero temp scripts / zero PATH dependency).
int run_builtin_helper(int argc, char** argv) {
    if (argc < 2) return -1;
    const std::string mode = argv[1];
    if (mode == "wall-wrap" && argc >= 3) {
        nexus::core::platform::SpawnOptions so;
        for (int i = 2; i < argc; ++i) so.argv.push_back(argv[i]);
        so.inherit_environment = true;
        for (int fd : {0, 1, 2}) {
            auto h = nexus::core::platform::standard_handle(fd);
            if (h != nexus::core::platform::invalid_handle) so.handles.push_back({fd, h});
        }
        nexus::core::platform::Process proc;
        if (!nexus::core::platform::Process::spawn(so, proc).ok()) return 127;
        nexus::core::platform::ExitStatus es;
        if (!proc.wait(es).ok()) return 126;
        return es.signaled ? 125 : es.code;
    }
    if (mode == "bench-card-good" || mode == "bench-card-escape") {
        // argv[2] = git binary
        const std::string git_bin = argc > 2 ? argv[2] : "";
        if (git_bin.empty()) return 2;
        const char* target = (mode == "bench-card-good") ? "app/edges/allowed.txt" : "core/held/hack.cpp";
        fs::create_directories(fs::path(target).parent_path());
        std::ofstream out(target, std::ios::app);
        out << "card update\n";
        out.close();
        if (run_sync_git(git_bin, {"config", "user.name", "Worker"}) != 0) return 3;
        if (run_sync_git(git_bin, {"config", "user.email", "worker@example.com"}) != 0) return 4;
        if (run_sync_git(git_bin, {"add", target}) != 0) return 5;
        if (run_sync_git(git_bin, {"commit", "-q", "-m", "card work"}) != 0) return 6;
        std::printf("helper committed %s\n", target);
        return 0;
    }
    if (mode == "bench-card-fail") {
        std::fprintf(stderr, "card failed on purpose\n");
        return 2;
    }
    if (mode == "mock-ansible-playbook") {
        // Record invocation args and verify inventory contains PQ SSH options.
        std::string inv_path;
        std::string count_file;
        bool saw_check = false;
        for (int i = 2; i < argc; ++i) {
            if (std::strcmp(argv[i], "-i") == 0 && i + 1 < argc) inv_path = argv[++i];
            else if (std::strcmp(argv[i], "--check") == 0) saw_check = true;
            else if (std::strcmp(argv[i], "-e") == 0 && i + 1 < argc && argv[i + 1][0] == '@') {
                std::string vp = std::string(argv[++i] + 1);
                std::string content;
                if (nexus::core::platform::read_file(vp, 65536, content).ok()) {
                    const std::size_t k = content.find("\"count_file\":\"");
                    if (k != std::string::npos) {
                        const std::size_t v0 = k + 14;
                        const std::size_t v1 = content.find('"', v0);
                        if (v1 != std::string::npos) count_file = content.substr(v0, v1 - v0);
                    }
                }
            }
        }
        std::string inv;
        if (inv_path.empty() || !nexus::core::platform::read_file(inv_path, 65536, inv).ok()) return 11;
        if (inv.find("mlkem768x25519-sha256") == std::string::npos) return 12;
        if (inv.find("ForwardAgent=no") == std::string::npos) return 13;
        if (!count_file.empty()) {
            std::ofstream cf(count_file, std::ios::app);
            cf << (saw_check ? "check\n" : "apply\n");
        }
        std::printf("ansible ok check=%d\n", saw_check ? 1 : 0);
        return 0;
    }
    if (mode == "sleep-hang") {
        std::this_thread::sleep_for(std::chrono::seconds(4));
        return 0;
    }
#if !defined(_WIN32)
    if (mode == "plan-after-flood") {
        // Writes 1 MiB to stdout first. The write cannot finish until run_walled_command has drained most of it,
        // round after round, so the drain has run many times before this child reads its plan from fd 3. Exit 0
        // only if the plan arrived whole.
        const std::string chunk(4096, 'F');
        for (int i = 0; i < 256; ++i) (void)std::fwrite(chunk.data(), 1, chunk.size(), stdout);
        std::fflush(stdout);
        std::string plan;
        char buf[256];
        for (;;) {
            const ssize_t n = ::read(3, buf, sizeof buf);
            if (n <= 0) break;
            plan.append(buf, static_cast<std::size_t>(n));
        }
        std::printf("\nplan-ok=%s\n", plan == "PLAN-BYTES-42\n" ? "yes" : "no");
        std::fflush(stdout);
        return plan == "PLAN-BYTES-42\n" ? 0 : 3;
    }
#endif
    if (mode == "stderr-flood") {
        // Write 512 KiB to stderr (exceeds POSIX pipe buffer) while stdout remains open,
        // then write a marker to stdout and exit.
        const std::string chunk(4096, 'E');
        for (int i = 0; i < 128; ++i) {
            (void)std::fwrite(chunk.data(), 1, chunk.size(), stderr);
        }
        (void)std::fprintf(stderr, "done-err\n");
        std::fflush(stderr);
        std::printf("done-out\n");
        std::fflush(stdout);
        return 0;
    }
    return -1;
}

// Stateful mock PqHttpsClient simulating GitHub REST API with controllable TLS handshake & head SHA races.
class MockForgeHttp final : public PqHttpsClient {
public:
    TlsHandshakeInfo next_tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
    bool echo_auth_on_error = false;
    int force_error_status = 0;
    std::string pr_state = "open";
    std::string pr_head_sha = "1111111111111111111111111111111111111111";
    std::string ci_sha = "1111111111111111111111111111111111111111";
    std::string ci_status_name = "completed";
    std::string ci_conclusion = "success";
    std::string ci_check_name = "ci/linux";
    std::vector<HttpRequest> seen;

    struct MockSession final : public Session {
        TlsHandshakeInfo tls;
        explicit MockSession(TlsHandshakeInfo t) : tls(std::move(t)) {}
    };
    int connects = 0;

protected:
    Status connect_and_handshake(const std::string&, const PqTlsPolicy&, TlsHandshakeInfo& out_tls,
                                 std::unique_ptr<Session>& out_session) override {
        ++connects;
        out_tls = next_tls;
        out_session = std::make_unique<MockSession>(next_tls);
        return Status{};
    }

    Status send_on_session(Session&, const HttpRequest& req, HttpResponse& resp) override {
        seen.push_back(req);
        resp = HttpResponse{};
        resp.tls = next_tls;
        if (force_error_status != 0) {
            resp.status_code = force_error_status;
            std::string auth;
            for (const auto& h : req.headers) if (h.first == "Authorization") auth = h.second;
            resp.body = echo_auth_on_error ? ("denied with " + auth) : "forced error";
            return Status{};
        }
        resp.status_code = 200;
        if (req.method == "POST" && req.url.find("/pulls") != std::string::npos) {
            resp.status_code = 201;
            resp.body = "{\"number\":42,\"html_url\":\"https://github.com/mas-bandwidth/nexus/pull/42\","
                        "\"state\":\"open\",\"title\":\"A12 Edges\",\"mergeable\":true,"
                        "\"head\":{\"ref\":\"feat/a12\",\"sha\":\"" + pr_head_sha + "\"},"
                        "\"base\":{\"ref\":\"main\"}}";
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/pulls/42") != std::string::npos) {
            resp.body = "{\"number\":42,\"html_url\":\"https://github.com/mas-bandwidth/nexus/pull/42\","
                        "\"state\":\"" + pr_state + "\",\"title\":\"A12 Edges\",\"mergeable\":true,"
                        "\"head\":{\"ref\":\"feat/a12\",\"sha\":\"" + pr_head_sha + "\"},"
                        "\"base\":{\"ref\":\"main\"}}";
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/pulls?") != std::string::npos) {
            resp.body = "[{\"number\":42,\"html_url\":\"https://github.com/mas-bandwidth/nexus/pull/42\","
                        "\"state\":\"open\",\"title\":\"A12 Edges\",\"mergeable\":true,"
                        "\"head\":{\"ref\":\"feat/a12\",\"sha\":\"" + pr_head_sha + "\"},"
                        "\"base\":{\"ref\":\"main\"}}]";
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/check-runs") != std::string::npos) {
            if (req.url.find(ci_sha) != std::string::npos) {
                resp.body = "{\"check_runs\":[{\"name\":\"" + ci_check_name + "\",\"status\":\"" + ci_status_name +
                            "\",\"conclusion\":\"" + ci_conclusion + "\"}]}";
            } else {
                resp.body = "{\"check_runs\":[]}";
            }
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/status") != std::string::npos) {
            const std::string st =
                (req.url.find(ci_sha) != std::string::npos && ci_status_name == "completed" &&
                 ci_conclusion == "success") ? "success" : "pending";
            resp.body = "{\"state\":\"" + st + "\",\"statuses\":[]}";
            return Status{};
        }
        if (req.method == "PUT" && req.url.find("/pulls/42/merge") != std::string::npos) {
            pr_state = "closed";
            resp.body = "{\"merged\":true,\"sha\":\"" + pr_head_sha + "\",\"message\":\"merged\"}";
            return Status{};
        }
        resp.status_code = 404;
        resp.body = "{\"message\":\"not found\"}";
        return Status{};
    }
};

class StaticCreds final : public ForgeCredentialProvider {
public:
    std::string token = "ghp_superSecretTokenValue123456";
    mutable int token_calls = 0;
    Status token_for(const CallerIdentity&, const RepoRef&, std::string& out_token) const override {
        ++token_calls;
        out_token = token;
        return Status{};
    }
};

void pq_crypto_and_redactor() {
    phase("pq_crypto_and_redactor");
    PqTlsPolicy tls_pol;
    std::string why;
    CHECK(validate_pq_tls_handshake({"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true}, tls_pol, why));
    CHECK(validate_pq_tls_handshake({"TLSv1.3", "X25519MLKEM768", "TLS_CHACHA20_POLY1305_SHA256", true}, tls_pol, why));
    CHECK(!validate_pq_tls_handshake({"TLSv1.3", "X25519", "TLS_AES_256_GCM_SHA384", true}, tls_pol, why));
    CHECK(!validate_pq_tls_handshake({"TLSv1.2", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true}, tls_pol, why));
    CHECK(!validate_pq_tls_handshake({"TLSv1.3", "X25519MLKEM768", "TLS_AES_128_GCM_SHA256", true}, tls_pol, why));
    CHECK(!validate_pq_tls_handshake({"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", false}, tls_pol, why));

    PqSshPolicy ssh_pol;
    CHECK(validate_pq_ssh_policy(ssh_pol, why));
    PqSshPolicy bad_kex = ssh_pol;
    bad_kex.kex_algorithms = "curve25519-sha256";
    CHECK(!validate_pq_ssh_policy(bad_kex, why));
    PqSshPolicy bad_aes128 = ssh_pol;
    bad_aes128.ciphers = "aes128-gcm@openssh.com";
    CHECK(!validate_pq_ssh_policy(bad_aes128, why));
    PqSshPolicy bad_fwd = ssh_pol;
    bad_fwd.forward_agent = true;
    CHECK(!validate_pq_ssh_policy(bad_fwd, why));

    // CNSA 2.0 / PQ policy downgrade & allowlist hardening tests (t-v2-sec-pq-software).
    CHECK(validate_pq_tls_policy(tls_pol, why));
    {
        PqTlsPolicy cnsa_tls = tls_pol;
        cnsa_tls.allowed_kex = {"X25519MLKEM768", "SecP384r1MLKEM1024", "MLKEM1024"};
        CHECK(validate_pq_tls_policy(cnsa_tls, why));
        CHECK(validate_pq_tls_handshake({"TLSv1.3", "SecP384r1MLKEM1024", "TLS_AES_256_GCM_SHA384", true}, cnsa_tls, why));

        PqTlsPolicy bad_ver = tls_pol;
        bad_ver.required_version = "TLSv1.2";
        CHECK(!validate_pq_tls_policy(bad_ver, why));
        CHECK(!validate_pq_tls_handshake({"TLSv1.2", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true}, bad_ver, why));

        PqTlsPolicy bad_tls_kex = tls_pol;
        bad_tls_kex.allowed_kex = {"X25519MLKEM768", "X25519"};
        CHECK(!validate_pq_tls_policy(bad_tls_kex, why));
        CHECK(!validate_pq_tls_handshake({"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true}, bad_tls_kex, why));

        PqTlsPolicy bad_tls_cipher = tls_pol;
        bad_tls_cipher.allowed_ciphers = {"TLS_AES_128_GCM_SHA256"};
        CHECK(!validate_pq_tls_policy(bad_tls_cipher, why));

        PqTlsPolicy no_verify = tls_pol;
        no_verify.require_peer_verified = false;
        CHECK(!validate_pq_tls_policy(no_verify, why));

        PqTlsPolicy empty_kex = tls_pol;
        empty_kex.allowed_kex.clear();
        CHECK(!validate_pq_tls_policy(empty_kex, why));
    }
    {
        PqSshPolicy cnsa_ssh = ssh_pol;
        cnsa_ssh.kex_algorithms = "mlkem768x25519-sha256,mlkem1024nistp384-sha384";
        cnsa_ssh.macs.clear();  // AEAD-only
        CHECK(validate_pq_ssh_policy(cnsa_ssh, why));

        PqSshPolicy ecdh_fallback = ssh_pol;
        ecdh_fallback.kex_algorithms = "mlkem768x25519-sha256,ecdh-sha2-nistp256";
        CHECK(!validate_pq_ssh_policy(ecdh_fallback, why));

        PqSshPolicy plus_kex = ssh_pol;
        plus_kex.kex_algorithms = "+mlkem768x25519-sha256";
        CHECK(!validate_pq_ssh_policy(plus_kex, why));

        PqSshPolicy trailing_comma = ssh_pol;
        trailing_comma.kex_algorithms = "mlkem768x25519-sha256,";
        CHECK(!validate_pq_ssh_policy(trailing_comma, why));

        PqSshPolicy non_aead_cipher = ssh_pol;
        non_aead_cipher.ciphers = "aes256-gcm@openssh.com,aes256-ctr";
        CHECK(!validate_pq_ssh_policy(non_aead_cipher, why));

        PqSshPolicy plus_cipher = ssh_pol;
        plus_cipher.ciphers = "+aes256-gcm@openssh.com";
        CHECK(!validate_pq_ssh_policy(plus_cipher, why));

        PqSshPolicy weak_mac = ssh_pol;
        weak_mac.macs = "hmac-sha2-512-etm@openssh.com,hmac-sha1";
        CHECK(!validate_pq_ssh_policy(weak_mac, why));

        PqSshPolicy plus_mac = ssh_pol;
        plus_mac.macs = "+hmac-sha2-512-etm@openssh.com";
        CHECK(!validate_pq_ssh_policy(plus_mac, why));

        PqSshPolicy no_strict_host = ssh_pol;
        no_strict_host.strict_host_key_checking = false;
        CHECK(!validate_pq_ssh_policy(no_strict_host, why));

        PqSshPolicy no_identities_only = ssh_pol;
        no_identities_only.identities_only = false;
        CHECK(!validate_pq_ssh_policy(no_identities_only, why));
    }

    std::string cmd;
    CHECK_REFUSED(build_git_ssh_command("ssh", ssh_pol, "", cmd), Code::invalid);
    CHECK_OK(build_git_ssh_command("/usr/bin/ssh", ssh_pol, "/tmp/id_emma_mas", cmd));
    CHECK(cmd.find("mlkem768x25519-sha256") != std::string::npos);
    CHECK(cmd.find("ForwardAgent=no") != std::string::npos);
    CHECK(cmd.find("IdentitiesOnly=yes") != std::string::npos);
    // [PR #1285 hardening] No ssh config file, so ~/.ssh/config cannot change the host dialled.
    CHECK(cmd.find(" -F /dev/null ") != std::string::npos);

    Redactor red;
    red.add_secret("topsecretvalue999");
    const std::string scrubbed = red.redact(
        "Authorization: Bearer abcdefg123 token=ghp_abc123XYZ key=github_pat_999 age=AGE-SECRET-KEY-XYZ "
        "custom=topsecretvalue999");
    CHECK(scrubbed.find("abcdefg123") == std::string::npos);
    CHECK(scrubbed.find("ghp_abc123") == std::string::npos);
    CHECK(scrubbed.find("github_pat_999") == std::string::npos);
    CHECK(scrubbed.find("AGE-SECRET-KEY") == std::string::npos);
    CHECK(scrubbed.find("topsecretvalue999") == std::string::npos);

    // Closed PEM private key: must redact entire header + base64 body + END marker to [REDACTED:PEM_KEY]
    {
        const std::string pem_closed =
            "before -----BEGIN RSA PRIVATE KEY-----\n"
            "MIIFakeBase64SecretLineOne0123456789+/==\n"
            "MIIFakeBase64SecretLineTwo9876543210+/==\n"
            "-----END RSA PRIVATE KEY----- after_closed";
        const std::string out = red.redact(pem_closed);
        CHECK(out.find("before ") != std::string::npos);
        CHECK(out.find("[REDACTED:PEM_KEY]") != std::string::npos);
        CHECK(out.find("MIIFakeBase64SecretLineOne") == std::string::npos);
        CHECK(out.find("MIIFakeBase64SecretLineTwo") == std::string::npos);
        CHECK(out.find("PRIVATE KEY-----") == std::string::npos);
        CHECK(out.find(" after_closed") != std::string::npos);
    }

    // Unclosed PEM private key: must redact header + base64 body lines without eating trailing non-key prose
    {
        const std::string pem_unclosed =
            "lead -----BEGIN EC PRIVATE KEY-----\n"
            "Proc-Type: 4,ENCRYPTED\n"
            "MIIUnclosedBase64BodyLineOne11111111+/==\n"
            "MIIUnclosedBase64BodyLineTwo22222222+/==\n"
            "Normal trailing log line that must remain visible.\n";
        const std::string out = red.redact(pem_unclosed);
        CHECK(out.find("lead ") != std::string::npos);
        CHECK(out.find("[REDACTED:PEM_KEY]") != std::string::npos);
        CHECK(out.find("MIIUnclosedBase64BodyLineOne") == std::string::npos);
        CHECK(out.find("MIIUnclosedBase64BodyLineTwo") == std::string::npos);
        CHECK(out.find("PRIVATE KEY-----") == std::string::npos);
        CHECK(out.find("Normal trailing log line that must remain visible.") != std::string::npos);
    }

    // PGP private key block, JSON-escaped \n/\r\n, encrypted PEM blank line after DEK-Info:, and lone CR
    {
        const std::string pgp =
            "pgp -----BEGIN PGP PRIVATE KEY BLOCK-----\n"
            "Version: FictionalPGP 1.0\n\n"
            "lQOYBFakePGPSecretBase64LineOne0123456789+/==\n=abcd\n"
            "-----END PGP PRIVATE KEY BLOCK----- after_pgp";
        const std::string out = red.redact(pgp);
        CHECK(out.find("[REDACTED:PEM_KEY]") != std::string::npos);
        CHECK(out.find("lQOYBFakePGPSecretBase64LineOne") == std::string::npos);
        CHECK(out.find(" after_pgp") != std::string::npos);
    }
    {
        const std::string json_pem =
            "{\"k\":\"-----BEGIN RSA PRIVATE KEY-----\\n"
            "MIIJsonEscapedSecretLineOne111111+/==\\r\\n"
            "normal json prose\"}";
        const std::string out = red.redact(json_pem);
        CHECK(out.find("[REDACTED:PEM_KEY]") != std::string::npos);
        CHECK(out.find("MIIJsonEscapedSecretLineOne") == std::string::npos);
        CHECK(out.find("normal json prose") != std::string::npos);
    }
    {
        const std::string enc_pem =
            "enc -----BEGIN RSA PRIVATE KEY-----\n"
            "Proc-Type: 4,ENCRYPTED\n"
            "DEK-Info: AES-128-CBC,0123456789ABCDEF\n\n"
            "MIIEncryptedPemSecretBodyAfterBlankLine999+/==\n"
            "Normal prose after encrypted key.\n";
        const std::string out = red.redact(enc_pem);
        CHECK(out.find("[REDACTED:PEM_KEY]") != std::string::npos);
        CHECK(out.find("MIIEncryptedPemSecretBodyAfterBlankLine") == std::string::npos);
        CHECK(out.find("Normal prose after encrypted key.") != std::string::npos);
    }
    {
        const std::string cr_pem =
            "cr -----BEGIN EC PRIVATE KEY-----\r"
            "MIILoneCrSecretBodyLineOne12345+/==\r"
            "Normal prose after CR key.\r";
        const std::string out = red.redact(cr_pem);
        CHECK(out.find("[REDACTED:PEM_KEY]") != std::string::npos);
        CHECK(out.find("MIILoneCrSecretBodyLineOne") == std::string::npos);
        CHECK(out.find("Normal prose after CR key.") != std::string::npos);
    }

    CHECK(is_hex40("0123456789abcdef0123456789abcdef01234567"));
    CHECK(!is_hex40("0123456789ABCDEF0123456789ABCDEF01234567"));
    CHECK(!is_hex40("deadbeef"));

    CHECK(path_matches_allowed_patterns("app/edges/git.cpp", {"app/edges/"}));
    CHECK(!path_matches_allowed_patterns("core/held/held.cpp", {"app/edges/"}));
    CHECK(!path_matches_allowed_patterns("../secret.txt", {"app/edges/", "*.txt"}));
}

void allowed_paths_empty_and_edge_cases() {
    phase("allowed_paths_empty_and_edge_cases");
    // libFuzzer input base64 0nUuLw== (bytes d2 75 2e 2f): the fuzz target splits it into path "\xd2u" and
    // pattern "./", which used to normalize to "" and reach pat.back() on an empty string.
    const std::string fuzz_in = "\xd2u./";
    const std::size_t half = fuzz_in.size() / 2;
    CHECK(!path_matches_allowed_patterns(fuzz_in.substr(0, half), {fuzz_in.substr(half), "app/**"}));
    CHECK(!path_matches_allowed_patterns(fuzz_in.substr(0, half), {fuzz_in.substr(half)}));

    // An empty pattern, or one that is empty or rooted once "./" is dropped, matches nothing: never "everything".
    for (const char* pat : {"", "./", "././", "./././", "/", "//", ".//", "././/x", "/app/edges/", "app/edges//",
                            "app//edges/", "a/./b/", "a/./b", "./a/./b/", "a/.", "a/./", "a//"}) {
        CHECK(!is_usable_allowed_pattern(pat));
        CHECK(!path_matches_allowed_patterns("app/edges/git.cpp", {pat}));
        CHECK(!path_matches_allowed_patterns("x", {pat}));
    }
    // An unusable pattern beside a usable one is skipped; the usable one still matches.
    CHECK(path_matches_allowed_patterns("app/edges/git.cpp", {"", "./", "/", "app/edges/"}));
    CHECK(!path_matches_allowed_patterns("core/held/held.cpp", {"", "./", "/", "app/edges/"}));

    // An empty path, or one that is empty or rooted once "./" is dropped, matches nothing, even "*" and "**".
    for (const char* path : {"", "./", "././", "/", ".//x", "/app/edges/git.cpp"}) {
        CHECK(!path_matches_allowed_patterns(path, {"*"}));
        CHECK(!path_matches_allowed_patterns(path, {"**", "app/", "app/edges"}));
    }
    CHECK(!path_matches_allowed_patterns("x", {}));

    // Trailing slashes: "dir/" matches under dir; "dir" matches dir and under it, never a sibling prefix.
    CHECK(is_usable_allowed_pattern("app/edges/"));
    CHECK(is_usable_allowed_pattern("./app/edges/"));
    CHECK(path_matches_allowed_patterns("app/edges/git.cpp", {"./app/edges/"}));
    CHECK(path_matches_allowed_patterns("./app/edges/git.cpp", {"app/edges/"}));
    CHECK(path_matches_allowed_patterns("app/edges/git.cpp", {"app/edges"}));
    CHECK(path_matches_allowed_patterns("app/edges", {"app/edges"}));
    CHECK(path_matches_allowed_patterns("app/edges/", {"app/edges"}));
    CHECK(!path_matches_allowed_patterns("app/edgesX/git.cpp", {"app/edges"}));
    CHECK(!path_matches_allowed_patterns("app/edgesX/git.cpp", {"app/edges/"}));
    CHECK(!path_matches_allowed_patterns("app/edges", {"app/edges/"}));
    CHECK(!path_matches_allowed_patterns("app/edges/git.cpp", {"app/edges//"}));
    CHECK(!path_matches_allowed_patterns("a/b/x", {"a/./b/"}));
    CHECK(!path_matches_allowed_patterns("a//b/x", {"a/"}));
    CHECK(!path_matches_allowed_patterns("a/./b/x", {"a/"}));
    CHECK(is_usable_allowed_pattern("a/.b/"));
    CHECK(is_usable_allowed_pattern("a/..b/c"));
    CHECK(is_usable_allowed_pattern("a"));
    CHECK(is_usable_allowed_pattern("*.txt"));
    CHECK(path_matches_allowed_patterns("a.txt", {"*.txt"}));
    CHECK(!path_matches_allowed_patterns("../a.txt", {"*.txt"}));
    CHECK(!is_usable_allowed_pattern("../app/"));
    CHECK(!is_usable_allowed_pattern(std::string("app\0x", 5)));

    // A long run of "./" normalizes in linear time and still refuses when nothing is left.
    std::string dots;
    for (int i = 0; i < 100000; ++i) dots += "./";
    CHECK(!is_usable_allowed_pattern(dots));
    CHECK(!path_matches_allowed_patterns(dots, {"*"}));
    CHECK(path_matches_allowed_patterns(dots + "app/x", {dots + "app/"}));
}

void domain_isolation_caches_and_ssh_keys(const std::string& git_bin, const std::string& ssh_bin) {
    phase("domain_isolation_caches_and_ssh_keys");
    ManualClock clock{1700010000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    TagWallEnforcer wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);

    GitPolicy pol;
    pol.pinned_git_path = git_bin;
    pol.pinned_ssh_path = ssh_bin;
    pol.wall.profile_id = "git-wall";
    pol.ssh_keys_dir = "/etc/nexus/ssh";
    pol.mirrors.push_back({AccessDomain::robot, "/var/cache/git/robot", "cache-robot", ""});
    pol.mirrors.push_back({AccessDomain::mas, "/var/cache/git/mas", "cache-mas", ""});

    GitEngine git(jobs, clock, audit, pol);

    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::other, "s1", "robotgamedevelopers"};
    CallerIdentity emma{"emma", "EMMA", AiOwner::mas_owner, "s2", "mas-bandwidth"};
    CallerIdentity emma_robot_ws{"emma", "EMMA", AiOwner::mas_owner, "s3", "robotgamedevelopers"};

    RepoRef robot_repo{"robotgamedevelopers", "arena"};
    RepoRef mas_repo{"mas-bandwidth", "nexus"};
    RepoRef unknown_repo{"stranger", "repo"};

    DomainDecision dec;
    // Patrick -> robot repo + robot mirror -> OK with ID_PATRICK_AI
    CHECK_OK(git.authorize_domain(patrick, robot_repo, "/var/cache/git/robot/arena.git", dec));
    CHECK(dec.repo_domain == AccessDomain::robot);
    CHECK(dec.cache_user == "cache-robot");
    CHECK(dec.key_names.size() == 1 && dec.key_names[0] == "ID_PATRICK_AI");

    // Patrick -> mas repo -> REFUSED
    CHECK_REFUSED(git.authorize_domain(patrick, mas_repo, {}, dec), Code::invalid);
    // Patrick -> robot repo with MAS mirror -> REFUSED (cross-owner mirror cache!)
    CHECK_REFUSED(git.authorize_domain(patrick, robot_repo, "/var/cache/git/mas/nexus.git", dec), Code::invalid);
    // Glenn in robot workspace -> mas repo -> REFUSED (no robot->mas cross-edge)
    CHECK_REFUSED(git.authorize_domain(emma_robot_ws, mas_repo, {}, dec), Code::invalid);
    // Emma in mas workspace -> robot repo -> ALLOWED (mas may read robot) with robot key & robot mirror!
    CHECK_OK(git.authorize_domain(emma, robot_repo, "/var/cache/git/robot/arena.git", dec));
    CHECK(dec.key_names.size() == 1 && dec.key_names[0] == "ID_EMMA");
    // Emma in mas workspace -> mas repo -> ALLOWED with ID_EMMA_MAS
    CHECK_OK(git.authorize_domain(emma, mas_repo, "/var/cache/git/mas/nexus.git", dec));
    CHECK(dec.repo_domain == AccessDomain::mas && dec.cache_user == "cache-mas");
    CHECK(dec.key_names.size() == 1 && dec.key_names[0] == "ID_EMMA_MAS");
    // Unknown org -> REFUSED until granted
    CHECK_REFUSED(git.authorize_domain(emma, unknown_repo, {}, dec), Code::invalid);

    // The owner role comes from config, never a built-in name. Made-up owners: "quill" is the configured mas_owner;
    // "harbor" shares the machine; the names the edges once hard-coded hold nothing; an empty mas_owner (config
    // names none) gives no owner the mas domain, and an empty owner never matches.
    CHECK(ai_owner_role("quill", "quill") == AiOwner::mas_owner);
    CHECK(ai_owner_role("harbor", "quill") == AiOwner::other);
    CHECK(ai_owner_role("glenn", "quill") == AiOwner::other && ai_owner_role("patrick", "quill") == AiOwner::other);
    CHECK(ai_owner_role("quill", "") == AiOwner::other && ai_owner_role("", "") == AiOwner::other);
    CHECK(CallerIdentity{}.owner == AiOwner::other);
    {
        CallerIdentity lark{"lark", "LARK", ai_owner_role("quill", "quill"), "s4", "mas-bandwidth"};
        CallerIdentity wren{"wren", "WREN", ai_owner_role("harbor", "quill"), "s5", "mas-bandwidth"};
        CallerIdentity lark_unset{"lark", "LARK", ai_owner_role("quill", ""), "s6", "mas-bandwidth"};
        CHECK_OK(git.authorize_domain(lark, mas_repo, "/var/cache/git/mas/nexus.git", dec));
        CHECK(dec.key_names.size() == 1 && dec.key_names[0] == "ID_LARK_MAS");
        CHECK_REFUSED(git.authorize_domain(wren, mas_repo, {}, dec), Code::invalid);
        CHECK_REFUSED(git.authorize_domain(lark_unset, mas_repo, {}, dec), Code::invalid);
        CHECK(std::string(ai_owner_name(lark.owner)) == "mas_owner" && std::string(ai_owner_name(wren.owner)) == "other");
    }

    // [PR #1285 follow-up] Allowed hosts: a policy that names none allows exactly github.com, in https, ssh:// and
    // scp-style ssh forms. Any other host is refused, including userinfo and suffix tricks.
    {
        RepoRef r;
        CHECK_OK(git.parse_repo("https://github.com/mas-bandwidth/nexus.git", r));
        CHECK(r.org == "mas-bandwidth" && r.name == "nexus");
        CHECK_OK(git.parse_repo("git@github.com:mas-bandwidth/nexus.git", r));
        CHECK_OK(git.parse_repo("ssh://git@github.com/mas-bandwidth/nexus.git", r));
        CHECK_OK(git.parse_repo("ssh://git@github.com:22/mas-bandwidth/nexus.git", r));
        CHECK_OK(git.parse_repo("https://GitHub.com/robotgamedevelopers/arena", r));
        CHECK(r.org == "robotgamedevelopers" && r.name == "arena");
        CHECK_REFUSED(git.parse_repo("https://evil.example/mas-bandwidth/nexus.git", r), Code::invalid);
        CHECK_REFUSED(git.parse_repo("git@evil.example:mas-bandwidth/nexus.git", r), Code::invalid);
        CHECK_REFUSED(git.parse_repo("ssh://git@evil.example/mas-bandwidth/nexus.git", r), Code::invalid);
        CHECK_REFUSED(git.parse_repo("https://github.com@evil.example/mas-bandwidth/nexus.git", r), Code::invalid);
        CHECK_REFUSED(git.parse_repo("git@github.com.evil.example:mas-bandwidth/nexus.git", r), Code::invalid);
        CHECK_REFUSED(git.parse_repo("github-rowan:mas-bandwidth/nexus.git", r), Code::invalid);
        CHECK_REFUSED(git.parse_repo("https://github.com./mas-bandwidth/nexus.git", r), Code::invalid);
    }

    CHECK_OK(held.shutdown());
}

void real_git_clone_branch_merge_push_and_push_guard(const std::string& git_bin, const std::string& ssh_bin) {
    phase("real_git_clone_branch_merge_push_and_push_guard");
    const std::string base = abs_work("work_git");
    fs::remove_all(base);
    fs::create_directories(base + "/remotes/robot");
    fs::create_directories(base + "/remotes/mas");
    fs::create_directories(base + "/mirrors/robot");
    fs::create_directories(base + "/mirrors/mas");
    fs::create_directories(base + "/guard/git-hooks");
    fs::create_directories(base + "/git-home");

    const std::string mas_bare = base + "/remotes/mas/nexus.git";
    const std::string robot_bare = base + "/remotes/robot/arena.git";
    const std::string mas_mirror = base + "/mirrors/mas/nexus.git";
    CHECK(run_sync_git(git_bin, {"init", "--bare", "-q", "-b", "main", mas_bare}) == 0);
    CHECK(run_sync_git(git_bin, {"init", "--bare", "-q", "-b", "main", robot_bare}) == 0);

    // Seed initial commit into mas_bare and mirror clone it.
    const std::string seed = base + "/seed";
    CHECK(run_sync_git(git_bin, {"clone", "-q", mas_bare, seed}) == 0);
    {
        std::ofstream f(seed + "/README.md");
        f << "nexus v2\n";
    }
    CHECK(run_sync_git(git_bin, {"-C", seed, "config", "user.name", "Seed"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", seed, "config", "user.email", "seed@example.com"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", seed, "add", "README.md"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", seed, "commit", "-q", "-m", "init"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", seed, "push", "-q", "origin", "HEAD:main"}) == 0);
    CHECK(run_sync_git(git_bin, {"clone", "--bare", "-q", mas_bare, mas_mirror}) == 0);

    // Seed robot_bare too.
    const std::string rseed = base + "/rseed";
    CHECK(run_sync_git(git_bin, {"clone", "-q", robot_bare, rseed}) == 0);
    {
        std::ofstream f(rseed + "/arena.txt");
        f << "robot arena\n";
    }
    CHECK(run_sync_git(git_bin, {"-C", rseed, "config", "user.name", "Robot"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", rseed, "config", "user.email", "robot@example.com"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", rseed, "add", "arena.txt"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", rseed, "commit", "-q", "-m", "robot init"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", rseed, "push", "-q", "origin", "HEAD:main"}) == 0);

    {
        std::ofstream hk(base + "/guard/git-hooks/pre-push");
        // The swap lines serve test 3k: they put a workspace object back after the guard ran and before
        // pack-objects, as a concurrent writer racing the push would.
        hk << "#!/bin/sh\n"
           << "if [ -f '" << base << "/swap/target' ]; then\n"
           << "  t=$(cat '" << base << "/swap/target'); rm -f \"$t\"; cp '" << base << "/swap/real' \"$t\";\n"
           << "  rm -f '" << base << "/swap/target'\n"
           << "fi\n"
           << "if git log -1 --format=%s | grep -q HOOK_DENY; then exit 1; fi\nexit 0\n";
    }
#if !defined(_WIN32)
    ::chmod((base + "/guard").c_str(), 0700);
    ::chmod((base + "/guard/git-hooks").c_str(), 0700);
    ::chmod((base + "/guard/git-hooks/pre-push").c_str(), 0755);
#endif

    ManualClock clock{1700020000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    TagWallEnforcer wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);

    GitPolicy pol;
    pol.pinned_git_path = git_bin;
    pol.pinned_ssh_path = ssh_bin;
    pol.wall.profile_id = "git-wall";
    pol.git_home_dir = base + "/git-home";
    pol.mirrors.push_back({AccessDomain::robot, base + "/mirrors/robot", "cache-robot", ""});
    pol.mirrors.push_back({AccessDomain::mas, base + "/mirrors/mas", "cache-mas", ""});
    pol.local_repo_grants.push_back({mas_bare, {"mas-bandwidth", "nexus"}});
    pol.local_repo_grants.push_back({robot_bare, {"robotgamedevelopers", "arena"}});
    pol.push_guard.enabled = true;
    pol.push_guard.guarded_author_emails = {"person@example.com"};
    pol.push_guard.push_guard_dir = base + "/guard";

    GitEngine git(jobs, clock, audit, pol);
    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::other, "sp", "robotgamedevelopers"};
    CallerIdentity emma{"emma", "EMMA", AiOwner::mas_owner, "se", "mas-bandwidth"};

    // 1. Patrick refused cloning mas_bare.
    CloneRequest bad_cl{mas_bare, {"mas-bandwidth", "nexus"}, base + "/patrick-mas", "main", "", ""};
    CloneResult cl_res;
    CHECK_REFUSED(git.clone(patrick, bad_cl, cl_res), Code::invalid);
    CHECK(!fs::exists(base + "/patrick-mas"));

    // 2. Emma clones mas_bare via mas mirror.
    const std::string emma_ws = base + "/emma-mas";
    CloneRequest ok_cl{mas_bare, {"mas-bandwidth", "nexus"}, emma_ws, "main", mas_mirror, ""};
    CHECK_OK(git.clone(emma, ok_cl, cl_res));
    CHECK(is_hex40(cl_res.head_sha));

    // Checkout feat/a12 branch & create clean commit.
    CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "HEAD", true));
    {
        std::ofstream f(emma_ws + "/edge.txt");
        f << "a12 edge\n";
    }
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.name", "Emma"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "edge.txt"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "add edge"}) == 0);
    CHECK_OK(git.merge(emma, emma_ws, "origin/main", true));

    // 3. Push guard blocks protected branch, force push, and branch deletion.
    PushRequest p_main{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "main", false, false};
    PushResult p_res;
    CHECK_REFUSED(git.push(emma, p_main, p_res), Code::invalid);

    PushRequest p_force{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/a12", true, false};
    CHECK_REFUSED(git.push(emma, p_force, p_res), Code::invalid);

    PushRequest p_del{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/a12", false, true};
    CHECK_REFUSED(git.push(emma, p_del, p_res), Code::invalid);

    // 3b. [fable-whole.md H14 Bypass 1] heads/main, +refspec, and non-heads refs/tags/* MUST be refused!
    {
        PushRequest p_heads_main{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "heads/main", false, false};
        CHECK_REFUSED(git.push(emma, p_heads_main, p_res), Code::invalid);
        PushRequest p_plus{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "+feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_plus, p_res), Code::invalid);
        PushRequest p_tag{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "refs/tags/v9", false, false};
        CHECK_REFUSED(git.push(emma, p_tag, p_res), Code::invalid);
    }

    // 3c. [fable-whole.md H14 Bypass 2] Fake local refs/remotes/origin/fake MUST NOT hide guarded-email commit!
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/fake-remote-bypass", "HEAD", true));
        {
            std::ofstream f(emma_ws + "/guarded_bypass.txt");
            f << "bypass attempt\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "person@example.com"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "guarded_bypass.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "guarded commit"}) == 0);
        // Plant fake local remote tracking ref pointing at HEAD to try to fool --not --remotes=origin.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "update-ref", "refs/remotes/origin/fake-bypass", "HEAD"}) == 0);
        PushRequest p_fake{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/fake-remote-bypass", false, false};
        CHECK_REFUSED(git.push(emma, p_fake, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "update-ref", "-d", "refs/remotes/origin/fake-bypass"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3d. [fable-whole.md H14 Remote-Config Bypass] Poisoned .git/config remote.origin.url / pushurl
    // MUST NOT fool ls-remote or redirect push; empty/unsafe remote_url MUST be refused!
    {
        PushRequest p_empty_url{emma_ws, {"mas-bandwidth", "nexus"}, "origin", "", "feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_empty_url, p_res), Code::invalid);
        PushRequest p_dash_url{emma_ws, {"mas-bandwidth", "nexus"}, "origin", "-u=evil", "feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_dash_url, p_res), Code::invalid);
        PushRequest p_ext_url{emma_ws, {"mas-bandwidth", "nexus"}, "origin", "ext::sh -c true", "feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_ext_url, p_res), Code::invalid);
        PushRequest p_http_url{emma_ws, {"mas-bandwidth", "nexus"}, "origin", "http://example.com/mas-bandwidth/nexus.git", "feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_http_url, p_res), Code::invalid);

        const std::string fork_bare = base + "/fork.git";
        CHECK(run_sync_git(git_bin, {"init", "--bare", "-q", fork_bare}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/cfg-bypass", "HEAD", true));
        {
            std::ofstream f(emma_ws + "/cfg_bypass.txt");
            f << "cfg bypass attempt\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "person@example.com"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "cfg_bypass.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "guarded cfg bypass"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "push", "-q", fork_bare, "HEAD:refs/heads/feat/cfg-bypass"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "remote.origin.url", fork_bare}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "remote.origin.pushurl", mas_bare}) == 0);

        PushRequest p_cfg{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/cfg-bypass", false, false};
        CHECK_REFUSED(git.push(emma, p_cfg, p_res), Code::invalid);

        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "--unset", "remote.origin.pushurl"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "remote.origin.url", mas_bare}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3e. [PR #1285 review, finding 1] url.<fork>.insteadOf=<remote_url> plus url.<remote_url>.pushInsteadOf in the
    // workspace's .git/config made ls-remote list the fork (which already holds the guarded commit) while push
    // still went to the real remote. The guard and the push now run in a clean scratch GIT_DIR that borrows only
    // the workspace's objects, so no workspace config can rewrite either URL.
    {
        const std::string fork_iof = base + "/fork-insteadof.git";
        CHECK(run_sync_git(git_bin, {"init", "--bare", "-q", fork_iof}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/insteadof-bypass", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/insteadof_bypass.txt");
            f << "insteadOf bypass attempt\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "person@example.com"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "insteadof_bypass.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "guarded insteadOf bypass"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "push", "-q", fork_iof, "HEAD:refs/heads/feat/insteadof-bypass"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "url." + fork_iof + ".insteadOf", mas_bare}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "url." + mas_bare + ".pushInsteadOf", mas_bare}) == 0);

        PushRequest p_iof{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/insteadof-bypass", false, false};
        CHECK_REFUSED(git.push(emma, p_iof, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/insteadof-bypass"}) != 0);

        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "--remove-section", "url." + fork_iof}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "--remove-section", "url." + mas_bare}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3f. [same class as finding 1] refs/replace/* in the workspace made `git log <sha>` show a clean commit's
    // author for the guarded commit, while pack-objects (which ignores replace refs) sent the guarded commit.
    // The scratch GIT_DIR has no refs/replace, no info/grafts and no shallow file.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/replace-clean", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/replace_clean.txt");
            f << "clean\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "replace_clean.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "clean twin"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/replace-bypass", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/replace_bypass.txt");
            f << "replace bypass attempt\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "person@example.com"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "replace_bypass.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "guarded replace bypass"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "replace", "feat/replace-bypass", "feat/replace-clean"}) == 0);

        PushRequest p_rep{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/replace-bypass", false, false};
        CHECK_REFUSED(git.push(emma, p_rep, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/replace-bypass"}) != 0);

        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "replace", "-d", "feat/replace-bypass"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3g. [PR #1285 review, finding 2] The domain was authorised on req.repo while the push went to remote_url,
    // and the two were never compared: repo={mas-bandwidth,nexus} with remote_url=<robot repo> used the mas key on
    // the robot repo. remote_url must now parse (URL or local grant) to exactly req.repo, for push and for clone.
    {
        PushRequest p_cross{emma_ws, {"mas-bandwidth", "nexus"}, "origin", robot_bare, "feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_cross, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + robot_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/a12"}) != 0);

        const std::string ungranted_bare = base + "/ungranted.git";
        CHECK(run_sync_git(git_bin, {"init", "--bare", "-q", ungranted_bare}) == 0);
        PushRequest p_ungr{emma_ws, {"mas-bandwidth", "nexus"}, "origin", ungranted_bare, "feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_ungr, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + ungranted_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/a12"}) != 0);

        CloneRequest cl_cross{robot_bare, {"mas-bandwidth", "nexus"}, base + "/emma-cross", "main", "", ""};
        CHECK_REFUSED(git.clone(emma, cl_cross, cl_res), Code::invalid);
        CHECK(!fs::exists(base + "/emma-cross"));
    }

    // 3h. [PR #1285 follow-up] A host outside the allowed list is refused by push and clone before any git command
    // runs (nothing is spawned, so nothing reaches the network with the domain key).
    {
        const std::string off_host = "https://nexus-no-such-host.invalid/mas-bandwidth/nexus.git";
        wall.wrapped_argvs.clear();
        PushRequest p_host{emma_ws, {"mas-bandwidth", "nexus"}, "origin", off_host, "feat/a12", false, false};
        CHECK_REFUSED(git.push(emma, p_host, p_res), Code::invalid);
        CloneRequest cl_host{off_host, {"mas-bandwidth", "nexus"}, base + "/emma-off-host", "main", "", ""};
        CHECK_REFUSED(git.clone(emma, cl_host, cl_res), Code::invalid);
        CHECK(wall.wrapped_argvs.empty());
        CHECK(!fs::exists(base + "/emma-off-host"));
    }

    // 3i. [PR #1285 follow-up] fetch() takes an explicit remote_url, checks it against the repo and the allowed
    // hosts like push, and runs the network fetch in a scratch GIT_DIR: a poisoned remote.origin.url or
    // url.*.insteadOf in the workspace cannot make it fetch from a fork. Results land in refs/remotes/<remote>/.
    {
        const std::string fork_f = base + "/fork-fetch.git";
        CHECK(run_sync_git(git_bin, {"clone", "--bare", "-q", mas_bare, fork_f}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", seed, "checkout", "-q", "-b", "feat/fetch-real"}) == 0);
        {
            std::ofstream f(seed + "/fetch_real.txt");
            f << "real\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", seed, "add", "fetch_real.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", seed, "commit", "-q", "-m", "real remote branch"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", seed, "push", "-q", mas_bare, "HEAD:refs/heads/feat/fetch-real"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", seed, "push", "-q", fork_f, "HEAD:refs/heads/feat/fetch-fork"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", seed, "checkout", "-q", "-"}) == 0);

        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "remote.origin.url", fork_f}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "url." + fork_f + ".insteadOf", mas_bare}) == 0);

        FetchRequest f_ok{emma_ws, {"mas-bandwidth", "nexus"}, mas_bare, "origin", ""};
        CHECK_OK(git.fetch(emma, f_ok));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "rev-parse", "-q", "--verify",
                                     "refs/remotes/origin/feat/fetch-real^{commit}"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "rev-parse", "-q", "--verify",
                                     "refs/remotes/origin/feat/fetch-fork"}) != 0);

        // One branch by name.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "update-ref", "-d", "refs/remotes/origin/feat/fetch-real"}) == 0);
        FetchRequest f_one{emma_ws, {"mas-bandwidth", "nexus"}, mas_bare, "origin", "feat/fetch-real"};
        CHECK_OK(git.fetch(emma, f_one));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "rev-parse", "-q", "--verify",
                                     "refs/remotes/origin/feat/fetch-real^{commit}"}) == 0);

        // Same repo and host checks as push.
        FetchRequest f_cross{emma_ws, {"mas-bandwidth", "nexus"}, robot_bare, "origin", ""};
        CHECK_REFUSED(git.fetch(emma, f_cross), Code::invalid);
        FetchRequest f_host{emma_ws, {"mas-bandwidth", "nexus"},
                            "https://nexus-no-such-host.invalid/mas-bandwidth/nexus.git", "origin", ""};
        CHECK_REFUSED(git.fetch(emma, f_host), Code::invalid);
        FetchRequest f_badname{emma_ws, {"mas-bandwidth", "nexus"}, mas_bare, "-x", ""};
        CHECK_REFUSED(git.fetch(emma, f_badname), Code::invalid);
        FetchRequest f_badspec{emma_ws, {"mas-bandwidth", "nexus"}, mas_bare, "origin", "+refs/heads/*:refs/heads/*"};
        CHECK_REFUSED(git.fetch(emma, f_badspec), Code::invalid);

        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "--remove-section", "url." + fork_f}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "remote.origin.url", mas_bare}) == 0);
    }

    // 3j. A policy naming its own hosts allows exactly those.
    {
        GitPolicy hosts_pol = pol;
        hosts_pol.allowed_hosts = {"git.example.org"};
        GitEngine git_hosts(jobs, clock, audit, hosts_pol);
        RepoRef r;
        CHECK_OK(git_hosts.parse_repo("git@git.example.org:mas-bandwidth/nexus.git", r));
        CHECK_REFUSED(git_hosts.parse_repo("https://github.com/mas-bandwidth/nexus.git", r), Code::invalid);
        CHECK_OK(git_hosts.parse_repo(mas_bare, r));  // local granted paths are unaffected
    }

    // 3k. [PR #1285 review 3, witness against fc9622e3] P (guarded) sits under a clean tip S. P's loose object is
    // swapped for a clean twin's bytes before the push; on fc9622e3 the guard's walk through the workspace read the
    // twin's author for P, and the pre-push hook (after the guard, before pack-objects) put the real P back, so P
    // was pushed. Now the one ingest hashes the swapped bytes, they no longer name P, and the push is refused there:
    // the hook never runs (the cleanup below restores P). 3l races every phase of the current code.
    {
        fs::create_directories(base + "/swap");
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/race-twin", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/race_twin.txt");
            f << "twin\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "race_twin.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "clean twin"}) == 0);
        std::string twin_sha;
        CHECK_OK(git.head_sha(emma, emma_ws, twin_sha));

        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/race", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/race_guarded.txt");
            f << "guarded\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "person@example.com"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "race_guarded.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "guarded parent"}) == 0);
        std::string p_sha;
        CHECK_OK(git.head_sha(emma, emma_ws, p_sha));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
        {
            std::ofstream f(emma_ws + "/race_tip.txt");
            f << "tip\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "race_tip.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "clean tip"}) == 0);

        const std::string objs = emma_ws + "/.git/objects/";
        const std::string p_file = objs + p_sha.substr(0, 2) + "/" + p_sha.substr(2);
        const std::string twin_file = objs + twin_sha.substr(0, 2) + "/" + twin_sha.substr(2);
        CHECK(fs::exists(p_file) && fs::exists(twin_file));
        fs::copy_file(p_file, base + "/swap/real", fs::copy_options::overwrite_existing);
        fs::remove(p_file);
        fs::copy_file(twin_file, p_file);
        {
            std::ofstream t(base + "/swap/target");
            t << p_file;
        }

        PushRequest p_race{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/race", false, false};
        const Status race_st = git.push(emma, p_race, p_res);
        CHECK(!race_st.ok() && race_st.code == Code::invalid &&
              race_st.what.find("failed verification on ingest") != std::string::npos);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/race"}) != 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "cat-file", "-e", p_sha}) != 0);

        if (fs::exists(base + "/swap/target")) {  // the hook never ran: put the real P back here
            fs::remove(p_file);
            fs::copy_file(base + "/swap/real", p_file);
            fs::remove(base + "/swap/target");
        }
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3l. [PR #1285 review 4] A concurrent writer races the current code: a thread flips the bytes stored under P
    // (real / clean twin, each by an atomic rename) for the whole of several pushes, across ingest, guard and push.
    // Whatever it catches, P is guarded and an ancestor of S, so every push must be refused and P never reaches
    // the remote: either the ingest hashed the twin's bytes and P is missing, or it got P and the guard read it.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/race2-twin", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/race2_twin.txt");
            f << "twin\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "race2_twin.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "clean twin 2"}) == 0);
        std::string twin_sha;
        CHECK_OK(git.head_sha(emma, emma_ws, twin_sha));
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/race2", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/race2_guarded.txt");
            f << "guarded\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "person@example.com"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "race2_guarded.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "guarded parent 2"}) == 0);
        std::string p_sha;
        CHECK_OK(git.head_sha(emma, emma_ws, p_sha));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
        {
            std::ofstream f(emma_ws + "/race2_tip.txt");
            f << "tip\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "race2_tip.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "clean tip 2"}) == 0);

        const std::string objs = emma_ws + "/.git/objects/";
        const std::string p_file = objs + p_sha.substr(0, 2) + "/" + p_sha.substr(2);
        const std::string twin_file = objs + twin_sha.substr(0, 2) + "/" + twin_sha.substr(2);
        const std::string real_keep = base + "/swap/race2-real";
        const std::string twin_keep = base + "/swap/race2-twin";
        fs::create_directories(base + "/swap");
        fs::copy_file(p_file, real_keep, fs::copy_options::overwrite_existing);
        fs::copy_file(twin_file, twin_keep, fs::copy_options::overwrite_existing);

        std::atomic<bool> stop{false};
        std::atomic<long> flips{0};
        std::thread writer([&] {
            const std::string tmp = p_file + ".flip";
            bool twin = true;
            while (!stop.load()) {
                std::error_code ec;
                fs::copy_file(twin ? twin_keep : real_keep, tmp, fs::copy_options::overwrite_existing, ec);
                if (!ec) fs::rename(tmp, p_file, ec);
                if (!ec) flips.fetch_add(1);
                twin = !twin;
                std::this_thread::yield();
            }
        });
        int refused = 0;
        for (int i = 0; i < 6; ++i) {
            PushRequest p_r2{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/race2", false, false};
            const Status st = git.push(emma, p_r2, p_res);
            if (!st.ok() && st.code == Code::invalid) ++refused;
        }
        stop.store(true);
        writer.join();
        std::error_code ec;
        fs::remove(p_file + ".flip", ec);
        fs::remove(p_file, ec);
        fs::copy_file(real_keep, p_file, ec);
        CHECK(flips.load() > 0);
        CHECK(refused == 6);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/race2"}) != 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "cat-file", "-e", p_sha}) != 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3m. [PR #1285 review 4, finding 1] A '|' in an ident split %H|%ae|%ce wrongly: author "evil|x" with committer
    // person@example.com parsed as ae="evil", ce="x|person@...", and passed. The guard now reads
    // %H%x00%ae%x00%ce%x00 and refuses any record without exactly that shape.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/pipe", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/pipe.txt");
            f << "pipe\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "pipe.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=person@example.com", "commit", "-q",
                                     "--author=Evil <evil|x>", "-m", "pipe in author email"}) == 0);
        PushRequest p_pipe{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/pipe", false, false};
        CHECK_REFUSED(git.push(emma, p_pipe, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/pipe"}) != 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3n. [PR #1285 review 4, finding 2] Glenn pushes wip (G, his own), a push refreshes the engine's copy, Glenn
    // deletes wip and the remote collects G. The AI commits S on G and lists S in .git/shallow, so the ingest
    // carries S alone. On 23b16896 (reused copy, guard over the ingest only) the copy still held G and the push
    // sent S and G. Now the copy is fetched fresh per push (no G), the guard reads rev-list S --not <heads> in the
    // scratch, and the push is refused.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/wip-glenn", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/wip.txt");
            f << "glenn wip\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "wip.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=person@example.com", "commit", "-q",
                                     "--author=Person <person@example.com>", "-m", "glenn wip"}) == 0);
        std::string g_sha;
        CHECK_OK(git.head_sha(emma, emma_ws, g_sha));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "push", "-q", mas_bare, "HEAD:refs/heads/wip"}) == 0);

        // Any push now (on 23b16896 this refreshed the reused copy while wip existed).
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/refresh", "feat/a12", true));
        PushRequest p_refresh{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/refresh", false, false};
        CHECK_OK(git.push(emma, p_refresh, p_res));

        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "update-ref", "-d", "refs/heads/wip"}) == 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "-c", "gc.reflogExpire=now", "-c",
                                     "gc.reflogExpireUnreachable=now", "gc", "-q", "--prune=now"}) == 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "cat-file", "-e", g_sha}) != 0);

        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/resurrect", "feat/wip-glenn", true));
        {
            std::ofstream f(emma_ws + "/resurrect.txt");
            f << "clean tip on glenn's deleted wip\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "resurrect.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "clean tip"}) == 0);
        std::string s_sha;
        CHECK_OK(git.head_sha(emma, emma_ws, s_sha));
        {
            std::ofstream sh(emma_ws + "/.git/shallow", std::ios::trunc);
            sh << s_sha << "\n";
        }
        PushRequest p_res2{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/resurrect", false, false};
        CHECK_REFUSED(git.push(emma, p_res2, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/resurrect"}) != 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "cat-file", "-e", g_sha}) != 0);

        // Without the shallow file the ingest carries G too, and the guard refuses it by its identity.
        fs::remove(emma_ws + "/.git/shallow");
        CHECK_REFUSED(git.push(emma, p_res2, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "cat-file", "-e", g_sha}) != 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

#if !defined(_WIN32)
    // 3o. [PR #1285 review 5, finding 1] git log re-encodes the whole commit from its encoding header before
    // formatting; under IBM037 %ae and %ce came back empty and the record <sha>\0\0\0 passed. On 20da1ee8 this push
    // landed person@example.com on the remote. The guard now reads the raw object (edges/commit_identity.h) and
    // refuses any encoding but UTF-8.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/enc", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/enc.txt");
            f << "enc\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "enc.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=person@example.com", "-c",
                                     "i18n.commitEncoding=IBM037", "commit", "-q",
                                     "--author=Person <person@example.com>", "-m", "looks clean"}) == 0);
        PushRequest p_enc{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/enc", false, false};
        CHECK_REFUSED(git.push(emma, p_enc, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/enc"}) != 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3p. [PR #1285 review 5, finding 2] The guard's git log came back through the job's 64 KiB log ring, which keeps
    // the tail: a clean parent whose record is exactly 65536 bytes pushed the guarded tip's record (printed first) out
    // of it. On 20da1ee8 this push landed. The guard now reads rev-list and cat-file output from files, count-checked.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/ring", "feat/a12", true));
        std::string pad_email;  // '!' every 8 chars, so the stream redactor's >=16 KiB token rule leaves it alone
        while (pad_email.size() < 65476 - 2) pad_email += (pad_email.size() % 8 == 7) ? '!' : 'a';
        pad_email += "@x";
        {
            std::ofstream f(emma_ws + "/ring.txt");
            f << "pad\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "ring.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=emma@example.com", "commit", "-q",
                                     "--author=Pad <" + pad_email + ">", "-m", "clean padded parent"}) == 0);
        {
            std::ofstream f(emma_ws + "/ring.txt", std::ios::app);
            f << "tip\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "ring.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=person@example.com", "commit", "-q",
                                     "--author=Person <person@example.com>", "-m", "guarded tip"}) == 0);
        PushRequest p_ring{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/ring", false, false};
        CHECK_REFUSED(git.push(emma, p_ring, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/ring"}) != 0);
        // The padded parent alone is clean, and its 65 KB identity is read whole: that push goes through.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "reset", "-q", "--hard", "HEAD~1"}) == 0);
        CHECK_OK(git.push(emma, p_ring, p_res));
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3q. [PR #1285 review 5, not blocking] GitHub credits Co-authored-by trailers, so a guarded address there is the
    // guarded person's name on the remote. On 20da1ee8 this clean commit pushed; the trailer is now held to the same
    // policy as author and committer (any case, well-formed or not).
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/coauthor", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/coauthor.txt");
            f << "coauthor\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "coauthor.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=emma@example.com", "commit", "-q", "-m",
                                     "clean work\n\nCo-Authored-By: Person <Person@Example.com>"}) == 0);
        PushRequest p_co{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/coauthor", false, false};
        CHECK_REFUSED(git.push(emma, p_co, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/coauthor"}) != 0);
        // Malformed (no angle brackets) is refused too.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "--amend", "-m",
                                     "clean work\n\nco-authored-by:person@example.com"}) == 0);
        CHECK_REFUSED(git.push(emma, p_co, p_res), Code::invalid);
        // Another co-author is fine.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "--amend", "-m",
                                     "clean work\n\nCo-authored-by: Patrick <patrick@example.com>"}) == 0);
        CHECK_OK(git.push(emma, p_co, p_res));
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3t. [PR #1285 review 6] A folded Co-authored-by line, from plain git commit and fsck --strict clean: git's
    // trailer parser joins the continuation, but at 3f9d66e8 the module kept only the first line ("Person", "",
    // "Person <person@"), so the guard's match on it missed the address and each of these pushed. The value is now
    // unfolded as git does and matched with every blank removed ("person@ example.com" too).
    {
        const std::vector<std::string> shapes = {"Co-authored-by:\n\rPerson <person@example.com>",
                                                 "Co-authored-by: Person\n <person@example.com>",
                                                 "Co-authored-by:\n\tperson@example.com",
                                                 "Co-authored-by: Person <person@\n example.com>",
                                                 "co-authored-by: Person <Person @ Example.com>"};
        int n = 0;
        for (const std::string& shape : shapes) {
            const std::string branch = "feat/folded-" + std::to_string(n++);
            CHECK_OK(git.checkout_branch(emma, emma_ws, branch, "feat/a12", true));
            CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=emma@example.com", "commit", "-q",
                                         "--allow-empty", "-m", "looks clean", "-m", shape}) == 0);
            PushRequest p_fold{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, branch, false, false};
            CHECK_REFUSED(git.push(emma, p_fold, p_res), Code::invalid);
            CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                         "refs/heads/" + branch}) != 0);
        }
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3u. [PR #1285 review 7] A .mailmap mapping the AI's address to a guarded one makes git log, shortlog and blame
    // name the guarded person as author of this commit and every earlier one (log.mailmap defaults on), with no
    // header saying so. On aeab09ac this pushed. Any commit adding, changing or removing a .mailmap (any directory, any
    // case) is now refused, its reason said plainly.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/mailmap", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/.mailmap");
            f << "Person <person@example.com> <emma@example.com>\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", ".mailmap"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=emma@example.com", "commit", "-q", "-m",
                                     "tidy"}) == 0);
        PushRequest p_mm{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/mailmap", false, false};
        const Status mm = git.push(emma, p_mm, p_res);
        CHECK(mm.code == Code::invalid && mm.what.find(".mailmap") != std::string::npos &&
              mm.what.find("author") != std::string::npos);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/mailmap"}) != 0);
        // Under a directory, in another case, and removing one already pushed by a human: all refused.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "rm", "-q", ".mailmap"}) == 0);
        std::filesystem::create_directories(emma_ws + "/docs");
        {
            std::ofstream f(emma_ws + "/docs/.MailMap");
            f << "x\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "docs/.MailMap"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "--amend", "-m", "tidy docs"}) == 0);
        CHECK_REFUSED(git.push(emma, p_mm, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "rm", "-q", "docs/.MailMap"}) == 0);
        // [PR #1285 review 8] A directory named like a hash: on 105e40ed the parser took "<40-hex>/.mailmap" for a
        // commit line and never tested it. Paths are now the only tokens (--no-commit-id -z), at any hash length.
        for (const std::string& dir : {std::string("0123456789abcdef0123456789abcdef01234567"),
                                      std::string("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")}) {
            std::filesystem::create_directories(emma_ws + "/" + dir);
            {
                std::ofstream f(emma_ws + "/" + dir + "/.mailmap");
                f << "x\n";
            }
            CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", dir + "/.mailmap"}) == 0);
            CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "--amend", "-m", "hex dir"}) == 0);
            const Status hx = git.push(emma, p_mm, p_res);
            CHECK(hx.code == Code::invalid && hx.what.find(dir + "/.mailmap") != std::string::npos);
            CHECK(run_sync_git(git_bin, {"-C", emma_ws, "rm", "-q", dir + "/.mailmap"}) == 0);
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "--amend", "--allow-empty", "-m", "nothing"}) == 0);
        CHECK_OK(git.push(emma, p_mm, p_res));  // the same branch with no .mailmap goes through
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3w. [PR #1285 review 9] A merge changes .mailmap only when its .mailmap differs from every parent's (diff-tree
    // -c), as the fleet guards count it. On 7447239a (-m) a merge that takes a human's .mailmap unchanged from one side
    // listed it against the other parent and was refused; it now pushes, from either side. A merge that writes a
    // .mailmap of its own is still refused.
    {
        auto g = [&](std::vector<std::string> a) {
            a.insert(a.begin(), {"-C", emma_ws, "-c", "user.email=emma@example.com", "-c", "user.name=Emma"});
            return run_sync_git(git_bin, a);
        };
        // A human's .mailmap, already on the remote.
        CHECK_OK(git.checkout_branch(emma, emma_ws, "mm-human", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/.mailmap");
            f << "Human <human@example.org>\n";
        }
        CHECK(g({"add", ".mailmap"}) == 0);
        CHECK(g({"commit", "-q", "-m", "human mailmap"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "push", "-q", mas_bare, "HEAD:refs/heads/mm-human"}) == 0);

        // The AI's branch merges it in (its .mailmap is the second parent's).
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/mm-merge", "feat/a12", true));
        CHECK(g({"commit", "-q", "--allow-empty", "-m", "clean work"}) == 0);
        CHECK(g({"merge", "-q", "--no-ff", "--no-edit", "mm-human"}) == 0);
        PushRequest p_m2{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/mm-merge", false, false};
        CHECK_OK(git.push(emma, p_m2, p_res));

        // A branch carrying the human's .mailmap merges a side without one (its .mailmap is the first parent's).
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/mm-side", "feat/a12", true));
        CHECK(g({"commit", "-q", "--allow-empty", "-m", "side work"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/mm-first", "mm-human", true));
        CHECK(g({"merge", "-q", "--no-ff", "--no-edit", "feat/mm-side"}) == 0);
        PushRequest p_m1{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/mm-first", false, false};
        CHECK_OK(git.push(emma, p_m1, p_res));

        // An evil merge: its .mailmap is neither parent's.
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/mm-evil", "feat/a12", true));
        CHECK(g({"commit", "-q", "--allow-empty", "-m", "more work"}) == 0);
        CHECK(g({"merge", "-q", "--no-ff", "--no-edit", "mm-human"}) == 0);
        {
            std::ofstream f(emma_ws + "/.mailmap");
            f << "Person <person@example.com> <emma@example.com>\n";
        }
        CHECK(g({"add", ".mailmap"}) == 0);
        CHECK(g({"commit", "-q", "--amend", "--no-edit"}) == 0);
        PushRequest p_me{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/mm-evil", false, false};
        const Status me = git.push(emma, p_me, p_res);
        CHECK(me.code == Code::invalid && me.what.find(".mailmap") != std::string::npos);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/mm-evil"}) != 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "update-ref", "-d", "refs/heads/mm-human"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3v. [PR #1285 review 7] A guarded GitHub noreply entry stands for its login: "<id>+login@users.noreply..." and
    // "login@users.noreply..." are one account. Example login only; no real address is in any list.
    {
        GitPolicy nr_pol = pol;
        nr_pol.push_guard.guarded_author_emails = {"4242+nexus-guarded-login@users.noreply.github.com"};
        GitEngine git_nr(jobs, clock, audit, nr_pol);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/noreply", "feat/a12", true));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=nexus-guarded-login@users.noreply.github.com",
                                     "commit", "-q", "--allow-empty", "-m", "as the bare login"}) == 0);
        PushRequest p_nr{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/noreply", false, false};
        CHECK_REFUSED(git_nr.push(emma, p_nr, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=emma@example.com", "commit", "-q", "--amend",
                                     "--reset-author", "--allow-empty", "-m",
                                     "clean\n\nCo-authored-by: L <77+Nexus-Guarded-Login@users.noreply.github.com>"}) == 0);
        CHECK_REFUSED(git_nr.push(emma, p_nr, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/noreply"}) != 0);
        // [PR #1285 review 8] GitHub credits "<id>+<any login>@users.noreply.github.com" to the account with that id:
        // the guarded id under another login, as author or co-author, is refused too. On 105e40ed both pushed.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=4242+another-login@users.noreply.github.com",
                                     "commit", "-q", "--amend", "--reset-author", "--allow-empty", "-m",
                                     "same id, other login"}) == 0);
        CHECK_REFUSED(git_nr.push(emma, p_nr, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=emma@example.com", "commit", "-q", "--amend",
                                     "--reset-author", "--allow-empty", "-m",
                                     "clean\n\nCo-authored-by: R <4242+renamed@users.noreply.github.com>"}) == 0);
        CHECK_REFUSED(git_nr.push(emma, p_nr, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/noreply"}) != 0);
        // Another id with another login is another account: it pushes.
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=emma@example.com", "commit", "-q", "--amend",
                                     "--reset-author", "--allow-empty", "-m",
                                     "clean\n\nCo-authored-by: P <4243+someone-else@users.noreply.github.com>"}) == 0);
        CHECK_OK(git_nr.push(emma, p_nr, p_res));
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 3r. [PR #1285 review 5] head_sha took any 40-hex rev-parse HEAD: a detached HEAD holding an annotated tag's SHA
    // pinned the tag, and the push sent the tag object (tagger unchecked) to the remote's store. HEAD must now be a
    // commit itself.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/tagged", "feat/a12", true));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "-c", "user.email=person@example.com", "tag", "-a", "-m",
                                     "tagged by glenn", "nexus-tag-head"}) == 0);
        CHECK(run_sync_git("/bin/sh", {"-c", "\"$1\" -C \"$2\" rev-parse nexus-tag-head >\"$2/.git/HEAD.new\" && "
                                             "mv \"$2/.git/HEAD.new\" \"$2/.git/HEAD\"",
                                       "sh", git_bin, emma_ws}) == 0);
        std::string tag_head;
        const Status hs = git.head_sha(emma, emma_ws, tag_head);
        CHECK(hs.code == Code::invalid && tag_head.empty());
        PushRequest p_tag{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/tagged", false, false};
        CHECK_REFUSED(git.push(emma, p_tag, p_res), Code::invalid);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify",
                                     "refs/heads/feat/tagged"}) != 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "checkout", "-q", "-f", "feat/a12"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "tag", "-d", "nexus-tag-head"}) == 0);
    }

    // 3s. [PR #1285 review 5] for-each-ref over the remote copy came back through the 64 KiB log ring too: with
    // ~1100 heads its alphabetically first ~300 were lost, and a push to one of them saw "branch absent", leased on
    // absence and was refused. The listing is now read from a file: every head is a negative and a lease, and the
    // update goes through.
    {
        CHECK_OK(git.checkout_branch(emma, emma_ws, "aaa-0000-target", "feat/a12", true));
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "push", "-q", mas_bare, "HEAD:refs/heads/aaa-0000-target"}) == 0);
        const std::string heads_in = base + "/many-heads.in";
        const std::string heads_out = base + "/many-heads.out";
        {
            std::ofstream in(heads_in), out(heads_out);
            for (int i = 0; i < 1100; ++i) {
                const std::string ref = "refs/heads/aaa-many-" + std::to_string(1000 + i) + "-with-a-long-branch-name";
                in << "create " << ref << " refs/heads/aaa-0000-target\n";
                out << "delete " << ref << "\n";
            }
        }
        auto update_refs = [&](const std::string& file) {
            return run_sync_git("/bin/sh", {"-c", "exec \"$1\" --git-dir=\"$2\" update-ref --stdin <\"$3\"", "sh",
                                            git_bin, mas_bare, file});
        };
        CHECK(update_refs(heads_in) == 0);
        {
            std::ofstream f(emma_ws + "/many.txt");
            f << "many heads\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "many.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "update a branch listed first"}) == 0);
        std::string many_sha;
        CHECK_OK(git.head_sha(emma, emma_ws, many_sha));
        PushRequest p_many{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "aaa-0000-target", false, false};
        CHECK_OK(git.push(emma, p_many, p_res));
        CHECK(p_res.head_sha == many_sha);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "merge-base", "--is-ancestor", many_sha,
                                     "refs/heads/aaa-0000-target"}) == 0);
        CHECK(update_refs(heads_out) == 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "update-ref", "-d", "refs/heads/aaa-0000-target"}) == 0);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }
#endif

    // 4. Valid push to feature branch succeeds & returns 40-hex head SHA.
    wall.wrapped_argvs.clear();
    PushRequest p_ok{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/a12", false, false};
    CHECK_OK(git.push(emma, p_ok, p_res));
    CHECK(is_hex40(p_res.head_sha));
    {
        bool saw_pinned_refspec = false;
        bool saw_symbolic_head = false;
        bool saw_ls_remote_url = false;
        bool saw_push_url = false;
        bool saw_remote_name = false;
        bool saw_atomic = false;
        bool saw_main_lease = false;
        const std::string want_refspec = p_res.head_sha + ":refs/heads/feat/a12";
        for (const auto& av : wall.wrapped_argvs) {
            bool is_ls_remote = false;
            bool is_push = false;
            bool is_copy_fetch = false;
            for (std::size_t i = 0; i < av.size(); ++i) {
                const std::string& a = av[i];
                if (a == "ls-remote") is_ls_remote = true;
                if (a.rfind("--git-dir=", 0) == 0 && a.size() > 16 && a.compare(a.size() - 16, 16, "/remote-copy.git") == 0) {
                    is_copy_fetch = true;
                }
                if (a == "--atomic") saw_atomic = true;
                if (a.rfind("--force-with-lease=refs/heads/main:", 0) == 0 &&
                    is_hex40(a.substr(std::string("--force-with-lease=refs/heads/main:").size()))) {
                    saw_main_lease = true;
                }
                if (a == "push") is_push = true;
                if (a == want_refspec) saw_pinned_refspec = true;
                if (a.rfind("HEAD:", 0) == 0) saw_symbolic_head = true;
                if ((is_ls_remote || is_push) && a == "origin") saw_remote_name = true;
                if (a == "--" && i + 1 < av.size() && av[i + 1] == mas_bare) {
                    if (is_ls_remote || is_copy_fetch) saw_ls_remote_url = true;
                    if (is_push) saw_push_url = true;
                }
            }
        }
        CHECK(saw_pinned_refspec);
        CHECK(!saw_symbolic_head);
        CHECK(saw_ls_remote_url);
        CHECK(saw_push_url);
        CHECK(!saw_remote_name);
        // The push is atomic and leases every remote head the copy saw (main among them), so a branch deleted or
        // moved since the copy aborts it rather than widening what pack-objects sends (AppEdgesPushGuard.tla).
        CHECK(saw_atomic);
        CHECK(saw_main_lease);
    }

    // 4b. [PR #1285 review, finding 3] A bare --force-with-lease pushed to a URL has no remote-tracking ref to
    // compare against, so git refused every force push as stale info and allow_force_push=true could never work.
    // The lease is now explicit: refs/heads/<branch>:<sha ls-remote saw>, empty when the branch is new.
    {
        GitPolicy force_pol = pol;
        force_pol.push_guard.allow_force_push = true;
        GitEngine git_force(jobs, clock, audit, force_pol);
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/force-ok", "feat/a12", true));
        {
            std::ofstream f(emma_ws + "/force.txt");
            f << "before amend\n";
        }
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "force.txt"}) == 0);
        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "force base"}) == 0);
        PushRequest p_fbase{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/force-ok", false, false};
        CHECK_OK(git.push(emma, p_fbase, p_res));
        const std::string before_sha = p_res.head_sha;

        CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "--amend", "-m", "force amended"}) == 0);
        wall.wrapped_argvs.clear();
        PushRequest p_fforce{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/force-ok", true, false};
        CHECK_OK(git_force.push(emma, p_fforce, p_res));
        const std::string after_sha = p_res.head_sha;
        CHECK(is_hex40(after_sha) && after_sha != before_sha);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "merge-base", "--is-ancestor", after_sha,
                                     "refs/heads/feat/force-ok"}) == 0);
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "merge-base", "--is-ancestor",
                                     "refs/heads/feat/force-ok", after_sha}) == 0);
        bool saw_explicit_lease = false;
        bool saw_bare_lease = false;
        for (const auto& av : wall.wrapped_argvs) {
            for (const std::string& a : av) {
                if (a == "--force-with-lease=refs/heads/feat/force-ok:" + before_sha) saw_explicit_lease = true;
                if (a == "--force-with-lease") saw_bare_lease = true;
            }
        }
        CHECK(saw_explicit_lease);
        CHECK(!saw_bare_lease);

        // A force push that creates a branch leases on "absent" (empty expected value).
        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/force-new", "feat/force-ok", true));
        PushRequest p_fnew{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/force-new", true, false};
        CHECK_OK(git_force.push(emma, p_fnew, p_res));
        CHECK(run_sync_git(git_bin, {"--git-dir=" + mas_bare, "rev-parse", "-q", "--verify", "refs/heads/feat/force-new"}) == 0);

        CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/a12", "", false));
    }

    // 5. Commit authored as guarded human email MUST be refused on push!
    CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/spoof", "origin/main", true));
    {
        std::ofstream f(emma_ws + "/spoof.txt");
        f << "spoof\n";
    }
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "Person@Example.com"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "spoof.txt"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "spoofed"}) == 0);
    PushRequest p_spoof{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/spoof", false, false};
    CHECK_REFUSED(git.push(emma, p_spoof, p_res), Code::invalid);

#if !defined(_WIN32)
    // 6. World/group-writable push_guard dir refused on POSIX, clean 0700 passes.
    ::chmod((base + "/guard/git-hooks").c_str(), 0777);
    PushRequest p_perm{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/perm", false, false};
    CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/perm", "origin/main", true));
    CHECK_REFUSED(git.push(emma, p_perm, p_res), Code::invalid);
    ::chmod((base + "/guard/git-hooks").c_str(), 0700);
#endif

#if !defined(_WIN32)
    // 6b. Real core.hooksPath pre-push hook executes inside walled git push and can veto HOOK_DENY commit.
    CHECK_OK(git.checkout_branch(emma, emma_ws, "feat/hook-deny", "origin/main", true));
    {
        std::ofstream f(emma_ws + "/hookdeny.txt");
        f << "hook deny\n";
    }
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "config", "user.email", "emma@example.com"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "add", "hookdeny.txt"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", emma_ws, "commit", "-q", "-m", "HOOK_DENY"}) == 0);
    PushRequest p_hk{emma_ws, {"mas-bandwidth", "nexus"}, "origin", mas_bare, "feat/hook-deny", false, false};
    CHECK_REFUSED(git.push(emma, p_hk, p_res), Code::os);
#endif

    // 7. SSH remote with unpinned ssh path OR classical KEX fallback is refused cleanly.
    GitPolicy no_ssh_pol = pol;
    no_ssh_pol.pinned_ssh_path.clear();
    GitEngine git_no_ssh(jobs, clock, audit, no_ssh_pol);
    CloneRequest ssh_cl{"git@github.com:mas-bandwidth/nexus.git", {"mas-bandwidth", "nexus"},
                        base + "/ssh-clone", "main", "", ""};
    CHECK_REFUSED(git_no_ssh.clone(emma, ssh_cl, cl_res), Code::invalid);

    GitPolicy classical_ssh_pol = pol;
    classical_ssh_pol.ssh_policy.kex_algorithms = "mlkem768x25519-sha256,curve25519-sha256";
    GitEngine git_cls_ssh(jobs, clock, audit, classical_ssh_pol);
    CHECK_REFUSED(git_cls_ssh.clone(emma, ssh_cl, cl_res), Code::invalid);

    CHECK_OK(held.shutdown());
}

void native_forge_pq_tls_ci_and_merge_gate() {
    phase("native_forge_pq_tls_ci_and_merge_gate");
    ManualClock clock{1700030000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    MockForgeHttp http;
    StaticCreds creds;
    ForgeClient forge(http, creds, audit);

    CallerIdentity emma{"emma", "EMMA", AiOwner::mas_owner, "s1", "mas-bandwidth"};
    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::other, "s2", "robotgamedevelopers"};
    RepoRef mas_repo{"mas-bandwidth", "nexus"};

    // 1. Cross-domain caller refused before making any HTTP call.
    PullRequestInfo pr;
    CHECK_REFUSED(forge.view_pr(patrick, mas_repo, 42, pr), Code::invalid);
    CHECK(http.seen.empty());

    // 2. Create PR over PQ TLS succeeds.
    CreatePrRequest cpr{mas_repo, "Engine A12", "body", "feat/a12", "main", false};
    CHECK_OK(forge.create_pr(emma, cpr, pr));
    CHECK(pr.number == 42 && pr.head_sha == http.pr_head_sha);

    // 3. Classical TLS (X25519 or AES-128) is IMMEDIATELY REFUSED BEFORE any HTTP request/token/mutation!
    const std::size_t seen_before_cls = http.seen.size();
    const int tokens_before_cls = creds.token_calls;
    http.next_tls.kex_group = "X25519";
    CHECK_REFUSED(forge.create_pr(emma, cpr, pr), Code::invalid);
    CHECK(http.seen.size() == seen_before_cls);
    CHECK(creds.token_calls == tokens_before_cls);
    http.next_tls.kex_group = "X25519MLKEM768";
    http.next_tls.cipher_suite = "TLS_AES_128_GCM_SHA256";
    CHECK_REFUSED(forge.view_pr(emma, mas_repo, 42, pr), Code::invalid);
    CHECK(http.seen.size() == seen_before_cls);
    CHECK(creds.token_calls == tokens_before_cls);
    http.next_tls.cipher_suite = "TLS_AES_256_GCM_SHA384";

    // 3b. Plaintext http:// endpoint is refused BEFORE any HTTP call or token attachment!
    {
        MockForgeHttp http_plain;
        StaticCreds plain_creds;
        ForgeConfig plain_cfg;
        plain_cfg.api_base_url = "http://api.github.com";
        ForgeClient forge_plain(http_plain, plain_creds, audit, plain_cfg);
        CHECK_REFUSED(forge_plain.create_pr(emma, cpr, pr), Code::invalid);
        CHECK(http_plain.seen.empty());
        CHECK(plain_creds.token_calls == 0);
    }

    // 3c. Single-connection guarantee: each request opens ONE TLS session (no probe/request TOCTOU),
    // and downgrading that session to classical TLS writes 0 bytes / fetches 0 tokens!
    {
        struct SingleConnDowngradeHttp final : public PqHttpsClient {
            struct Sess final : public Session {};
            int connects = 0;
            int writes = 0;
        protected:
            Status connect_and_handshake(const std::string&, const PqTlsPolicy&, TlsHandshakeInfo& out_tls,
                                         std::unique_ptr<Session>& out_session) override {
                ++connects;
                out_tls = {"TLSv1.3", "X25519", "TLS_AES_256_GCM_SHA384", true};
                out_session = std::make_unique<Sess>();
                return Status{};
            }
            Status send_on_session(Session&, const HttpRequest&, HttpResponse&) override {
                ++writes;
                return Status{};
            }
        } dg_http;
        StaticCreds dg_creds;
        ForgeClient forge_dg(dg_http, dg_creds, audit);
        CHECK_REFUSED(forge_dg.create_pr(emma, cpr, pr), Code::invalid);
        CHECK(dg_http.connects == 1);
        CHECK(dg_http.writes == 0);
        CHECK(dg_creds.token_calls == 0);
    }

    // 4. Token redaction check on HTTP 500 response echoing auth header.
    http.force_error_status = 500;
    http.echo_auth_on_error = true;
    Status es = forge.view_pr(emma, mas_repo, 42, pr);
    CHECK(!es.ok());
    CHECK(es.what.find(creds.token) == std::string::npos);
    CHECK(es.what.find("REDACTED") != std::string::npos);
    http.force_error_status = 0;
    http.echo_auth_on_error = false;

    // 5. list_prs and ci_status pinned to 40-hex SHA.
    std::vector<PullRequestInfo> list;
    CHECK_OK(forge.list_prs(emma, mas_repo, "open", list));
    CHECK(list.size() == 1 && list[0].number == 42);
    CiStatusReport ci;
    CHECK_REFUSED(forge.ci_status(emma, mas_repo, "not-a-sha", ci), Code::invalid);
    CHECK_OK(forge.ci_status(emma, mas_repo, http.pr_head_sha, ci));
    CHECK(ci.all_passed && ci.overall_state == "success");

    // 6. Stale-head protection: remote PR head moves -> merge at old SHA REFUSED!
    const std::string sha1 = http.pr_head_sha;
    const std::string sha2 = "2222222222222222222222222222222222222222";
    http.pr_head_sha = sha2;
    MergePrRequest m_stale{mas_repo, 42, sha1, MergeMethod::squash, "merge a12", true, {"ci/linux"}};
    MergeResult mres;
    CHECK_REFUSED(forge.merge_pr(emma, m_stale, mres), Code::busy);
    CHECK(!mres.merged);

    // 7. CI red at sha2 -> merge at sha2 REFUSED!
    http.ci_sha = sha2;
    http.ci_conclusion = "failure";
    MergePrRequest m_red{mas_repo, 42, sha2, MergeMethod::squash, "merge a12", true, {"ci/linux"}};
    CHECK_REFUSED(forge.merge_pr(emma, m_red, mres), Code::invalid);

    // 8. A check green but not verified (an -everywhere check whose legs did not all finish: .github/everywhere.py's
    //    title marker) -> never read as passed: CI not verified, merge REFUSED, by green-CI and by required check.
    CHECK(check_not_verified("ci/linux (not verified: 1 timed out at 2m, 2 did not run)"));
    CHECK(check_not_verified("app-edges-everywhere (not verified: the verdict did not run)"));
    CHECK(!check_not_verified("ci/linux"));
    CHECK(!check_not_verified("app (linux-gcc)"));
    http.ci_conclusion = "success";
    http.ci_check_name = "ci/linux (not verified: 2 did not run)";
    CHECK_OK(forge.ci_status(emma, mas_repo, sha2, ci));
    CHECK(!ci.all_passed && ci.overall_state == "not_verified");
    CHECK_REFUSED(forge.merge_pr(emma, m_red, mres), Code::invalid);
    MergePrRequest m_unverified_required{mas_repo, 42, sha2, MergeMethod::squash, "merge a12", false, {"ci/linux"}};
    CHECK_REFUSED(forge.merge_pr(emma, m_unverified_required, mres), Code::invalid);
    CHECK(!mres.merged);
    http.ci_check_name = "ci/linux";

    // 9. CI green at sha2 -> merge SUCCEEDS cleanly!
    CHECK_OK(forge.merge_pr(emma, m_red, mres));
    CHECK(mres.merged && mres.sha == sha2);
}

// A fake GitHub that pages check runs the way the REST API does: per_page (default 30, at most 100) and page (from 1),
// with total_count on every page. No sockets, no clock, no network.
class PagedChecksHttp final : public PqHttpsClient {
public:
    struct Run {
        std::string name;
        std::string status;
        std::string conclusion;
        long long id = 0;  // the check run's id; 0: the answer gives none
    };
    TlsHandshakeInfo tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
    std::string sha = "3333333333333333333333333333333333333333";
    std::vector<Run> runs;
    int fail_page = 0;            // this page answers HTTP 502
    int garbage_page = 0;         // this page answers unparseable JSON
    long long total_override = -1;  // total_count reported, when not the true count
    int merges = 0;
    std::vector<std::string> check_urls;

    struct Sess final : public Session {};

protected:
    Status connect_and_handshake(const std::string&, const PqTlsPolicy&, TlsHandshakeInfo& out_tls,
                                 std::unique_ptr<Session>& out_session) override {
        out_tls = tls;
        out_session = std::make_unique<Sess>();
        return Status{};
    }

    static long long query_int(const std::string& url, const std::string& key, long long def) {
        const std::size_t q = url.find('?');
        if (q == std::string::npos) return def;
        std::size_t at = q + 1;
        while (at < url.size()) {
            std::size_t amp = url.find('&', at);
            if (amp == std::string::npos) amp = url.size();
            const std::string kv = url.substr(at, amp - at);
            if (kv.rfind(key + "=", 0) == 0) return std::atoll(kv.c_str() + key.size() + 1);
            at = amp + 1;
        }
        return def;
    }

    Status send_on_session(Session&, const HttpRequest& req, HttpResponse& resp) override {
        resp = HttpResponse{};
        resp.tls = tls;
        resp.status_code = 200;
        if (req.method == "GET" && req.url.find("/check-runs") != std::string::npos) {
            check_urls.push_back(req.url);
            long long per_page = query_int(req.url, "per_page", 30);
            if (per_page > 100) per_page = 100;
            if (per_page < 1) per_page = 30;
            const long long page = query_int(req.url, "page", 1);
            if (page == fail_page) {
                resp.status_code = 502;
                resp.body = "{\"message\":\"bad gateway\"}";
                return Status{};
            }
            if (page == garbage_page) {
                resp.body = "{\"total_count\": 7, \"check_runs\": [";
                return Status{};
            }
            const long long total = total_override >= 0 ? total_override : static_cast<long long>(runs.size());
            std::string body = "{\"total_count\":" + std::to_string(total) + ",\"check_runs\":[";
            const long long first = (page - 1) * per_page;
            bool comma = false;
            for (long long i = first; i < first + per_page && i < static_cast<long long>(runs.size()); ++i) {
                if (comma) body += ",";
                comma = true;
                const Run& r = runs[static_cast<std::size_t>(i)];
                body += "{\"name\":\"" + r.name + "\",\"status\":\"" + r.status + "\",\"conclusion\":\"" +
                        r.conclusion + "\"" + (r.id > 0 ? ",\"id\":" + std::to_string(r.id) : std::string()) + "}";
            }
            body += "]}";
            resp.body = body;
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/status") != std::string::npos) {
            resp.body = "{\"state\":\"success\",\"statuses\":[]}";
            return Status{};
        }
        if (req.method == "GET" && req.url.find("/pulls/7") != std::string::npos) {
            resp.body = "{\"number\":7,\"state\":\"open\",\"title\":\"paged\",\"mergeable\":true,"
                        "\"head\":{\"ref\":\"feat/paged\",\"sha\":\"" + sha + "\"},\"base\":{\"ref\":\"v2\"}}";
            return Status{};
        }
        if (req.method == "PUT" && req.url.find("/pulls/7/merge") != std::string::npos) {
            ++merges;
            resp.body = "{\"merged\":true,\"sha\":\"" + sha + "\",\"message\":\"merged\"}";
            return Status{};
        }
        resp.status_code = 404;
        resp.body = "{\"message\":\"not found\"}";
        return Status{};
    }
};

// ci_status reads every page of check runs. A v2 commit carries 116 or more: a not-verified or failed check past the
// first page must refuse the merge, and so must a page that cannot be read.
void forge_ci_status_reads_every_page() {
    phase("forge_ci_status_reads_every_page");
    ManualClock clock{1700035000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    StaticCreds creds;
    CallerIdentity emma{"emma", "EMMA", AiOwner::mas_owner, "sp", "mas-bandwidth"};
    RepoRef repo{"mas-bandwidth", "nexus"};

    const auto green_runs = [](std::size_t n) {
        std::vector<PagedChecksHttp::Run> v;
        for (std::size_t i = 0; i < n; ++i) v.push_back({"leg-" + std::to_string(i), "completed", "success"});
        return v;
    };
    const auto merge_refused = [&](PagedChecksHttp& http) {
        ForgeClient forge(http, creds, audit);
        MergePrRequest m{repo, 7, http.sha, MergeMethod::squash, "merge paged", true, {}};
        MergeResult res;
        const Status s = forge.merge_pr(emma, m, res);
        return !s.ok() && !res.merged && http.merges == 0;
    };

    // 1. All green across three pages: read in full at 100 a page, passes, and merges.
    {
        PagedChecksHttp http;
        http.runs = green_runs(250);
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        CHECK_OK(forge.ci_status(emma, repo, http.sha, ci));
        CHECK(ci.all_passed && ci.overall_state == "success");
        CHECK(ci.checks.size() == 250);
        CHECK(http.check_urls.size() == 3);
        CHECK(!http.check_urls.empty() && http.check_urls[0].find("per_page=100") != std::string::npos);
        MergePrRequest m{repo, 7, http.sha, MergeMethod::squash, "merge paged", true, {}};
        MergeResult res;
        CHECK_OK(forge.merge_pr(emma, m, res));
        CHECK(res.merged && http.merges == 1);
    }

    // 1b. Row 3.9: no page count. 5,150 green runs (52 pages, past the old 50-page / 5,000-run refusal) are all
    //     read, pass, and merge.
    {
        PagedChecksHttp http;
        http.runs = green_runs(5150);
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        CHECK_OK(forge.ci_status(emma, repo, http.sha, ci));
        CHECK(ci.all_passed && ci.overall_state == "success");
        CHECK(ci.checks.size() == 5150);
        CHECK(http.check_urls.size() == 52);
        MergePrRequest m{repo, 7, http.sha, MergeMethod::squash, "merge paged", true, {}};
        MergeResult res;
        CHECK_OK(forge.merge_pr(emma, m, res));
        CHECK(res.merged && http.merges == 1);
    }

    // 2. A not-verified check on page 2 (check 120 of 121): not passed, merge refused.
    {
        PagedChecksHttp http;
        http.runs = green_runs(121);
        http.runs[119] = {"app-ui-kit-everywhere (not verified: 2 did not run)", "completed", "success"};
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        CHECK_OK(forge.ci_status(emma, repo, http.sha, ci));
        CHECK(!ci.all_passed && ci.overall_state == "not_verified");
        CHECK(merge_refused(http));
    }

    // 3. A failed check on page 3 (check 230 of 250): failure, merge refused.
    {
        PagedChecksHttp http;
        http.runs = green_runs(250);
        http.runs[229] = {"app-vault (windows-msvc)", "completed", "failure"};
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        CHECK_OK(forge.ci_status(emma, repo, http.sha, ci));
        CHECK(!ci.all_passed && ci.overall_state == "failure");
        CHECK(merge_refused(http));
    }

    // 4. A red check that carries the marker counts as a failure, not as not verified.
    {
        PagedChecksHttp http;
        http.runs = green_runs(140);
        http.runs[130] = {"core-everywhere (not verified: 1 timed out at 2m)", "completed", "failure"};
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        CHECK_OK(forge.ci_status(emma, repo, http.sha, ci));
        CHECK(!ci.all_passed && ci.overall_state == "failure");
    }

    // 5. Page 2 cannot be read (HTTP 502): refused with the reason, never passed, merge refused.
    {
        PagedChecksHttp http;
        http.runs = green_runs(121);
        http.fail_page = 2;
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        const Status s = forge.ci_status(emma, repo, http.sha, ci);
        CHECK(!s.ok());
        CHECK(s.what.find("could not all be read") != std::string::npos);
        CHECK(!ci.all_passed && ci.overall_state == "unreadable");
        CHECK(merge_refused(http));
    }

    // 6. Page 3 comes back as broken JSON: refused, merge refused.
    {
        PagedChecksHttp http;
        http.runs = green_runs(250);
        http.garbage_page = 3;
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        CHECK(!forge.ci_status(emma, repo, http.sha, ci).ok());
        CHECK(!ci.all_passed);
        CHECK(merge_refused(http));
    }

    // 7. The pages end short of the total GitHub gave (runs not all served): refused, merge refused.
    {
        PagedChecksHttp http;
        http.runs = green_runs(100);
        http.total_override = 121;
        ForgeClient forge(http, creds, audit);
        CiStatusReport ci;
        CHECK(!forge.ci_status(emma, repo, http.sha, ci).ok());
        CHECK(!ci.all_passed);
        CHECK(merge_refused(http));
    }
}

// One verdict per workflow: a head marked ready with no new push carries its draft run's verdict beside the ready
// run's, and a run cancelled on the same head leaves its verdict cancelled. ci_status judges only the newest
// -everywhere verdict of each workflow, by check run id; plain job names are never grouped; a skipped job with no
// verdict on the head is not verified.
void forge_ci_status_newest_verdict() {
    phase("forge_ci_status_newest_verdict");
    ManualClock clock{1700036000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    StaticCreds creds;
    CallerIdentity emma{"emma", "EMMA", AiOwner::mas_owner, "sp", "mas-bandwidth"};
    RepoRef repo{"mas-bandwidth", "nexus"};
    using Run = PagedChecksHttp::Run;
    const std::string draft = "core-everywhere (not verified: draft)";
    const auto judge = [&](std::vector<Run> runs, CiStatusReport& ci) {
        PagedChecksHttp http;
        http.runs = std::move(runs);
        ForgeClient forge(http, creds, audit);
        return forge.ci_status(emma, repo, http.sha, ci);
    };
    const auto merges = [&](std::vector<Run> runs) {
        PagedChecksHttp http;
        http.runs = std::move(runs);
        ForgeClient forge(http, creds, audit);
        MergePrRequest m{repo, 7, http.sha, MergeMethod::squash, "merge newest", true, {"core-everywhere"}};
        MergeResult res;
        const Status s = forge.merge_pr(emma, m, res);
        return s.ok() && res.merged && http.merges == 1;
    };

    // The workflow of a verdict, by name only.
    CHECK(everywhere_verdict_base("core-everywhere") == "core");
    CHECK(everywhere_verdict_base(draft) == "core");
    CHECK(everywhere_verdict_base("app-ui-kit-everywhere (not verified: 1 timed out at 2m)") == "app-ui-kit");
    CHECK(everywhere_verdict_base("core-everywhere-legs").empty());
    CHECK(everywhere_verdict_base("core-everywhere-paths").empty());
    CHECK(everywhere_verdict_base("linux").empty());
    CHECK(everywhere_verdict_base("-everywhere").empty());
    CHECK(everywhere_verdict_base("-everywhere (not verified: draft)").empty());
    CHECK(everywhere_verdict_base("core-everywhere (not verified: draft").empty());

    // 1. The draft's verdict, then the ready run's passed: passes, the draft's listed as superseded; merges.
    {
        const std::vector<Run> runs{{draft, "completed", "success", 10},
                                    {"core (linux-gcc)", "completed", "success", 21},
                                    {"core-everywhere", "completed", "success", 22}};
        CiStatusReport ci;
        CHECK_OK(judge(runs, ci));
        CHECK(ci.all_passed && ci.overall_state == "success");
        CHECK(ci.superseded.size() == 1 && ci.superseded[0].name == draft && ci.checks.size() == 2);
        CHECK(merges(runs));
    }
    // 2. A passed verdict, then a draft's on the same head (newer, listed first): not verified, merge refused.
    {
        const std::vector<Run> runs{{draft, "completed", "success", 30},
                                    {"core-everywhere", "completed", "success", 22}};
        CiStatusReport ci;
        CHECK_OK(judge(runs, ci));
        CHECK(!ci.all_passed && ci.overall_state == "not_verified");
        CHECK(ci.superseded.size() == 1 && ci.superseded[0].name == "core-everywhere");
        CHECK(!merges(runs));
    }
    // 3. A draft's verdict cancelled by the ready run on the same head, then the ready run's passed: passes.
    {
        const std::vector<Run> runs{{draft, "completed", "cancelled", 10},
                                    {"core-everywhere", "completed", "success", 22}};
        CiStatusReport ci;
        CHECK_OK(judge(runs, ci));
        CHECK(ci.all_passed && ci.overall_state == "success");
        CHECK(merges(runs));
    }
    // 4. A newer verdict red over an older passed one: red.
    {
        CiStatusReport ci;
        CHECK_OK(judge({{"core-everywhere", "completed", "success", 10},
                        {"core-everywhere", "completed", "failure", 20}},
                       ci));
        CHECK(!ci.all_passed && ci.overall_state == "failure");
    }
    // 5. Grouped per workflow: core's newest passed does not stand for app's draft.
    {
        CiStatusReport ci;
        CHECK_OK(judge({{draft, "completed", "success", 10}, {"core-everywhere", "completed", "success", 22},
                        {"app-everywhere (not verified: draft)", "completed", "success", 11}},
                       ci));
        CHECK(!ci.all_passed && ci.overall_state == "not_verified");
    }
    // 6. Plain job names and -legs jobs repeat across workflows and runs: never grouped, an older red is still red.
    {
        CiStatusReport ci;
        CHECK_OK(judge({{"linux", "completed", "failure", 10}, {"linux", "completed", "success", 20},
                        {"core-everywhere", "completed", "success", 22}},
                       ci));
        CHECK(!ci.all_passed && ci.overall_state == "failure");
        CHECK_OK(judge({{"core-everywhere-legs", "completed", "failure", 10},
                        {"core-everywhere-legs", "completed", "success", 20},
                        {"core-everywhere", "completed", "success", 22}},
                       ci));
        CHECK(!ci.all_passed && ci.overall_state == "failure");
    }
    // 7. A verdict that came with no id cannot be ordered: every verdict of its workflow is judged.
    {
        CiStatusReport ci;
        CHECK_OK(judge({{draft, "completed", "success", 0}, {"core-everywhere", "completed", "success", 22}}, ci));
        CHECK(!ci.all_passed && ci.overall_state == "not_verified" && ci.superseded.empty());
    }
    // 8. Skipped jobs: beside a passed verdict they decide nothing; with no verdict on the head (v2-parity's and
    //    prax-upstream's jobs on a draft) they are not verified, never passed, even beside a passed plain check.
    {
        CiStatusReport ci;
        CHECK_OK(judge({{"v2-parity (linux-gcc)", "completed", "skipped", 5},
                        {"core-everywhere", "completed", "success", 22}},
                       ci));
        CHECK(ci.all_passed && ci.overall_state == "success");
        CHECK_OK(judge({{"v2-parity (linux-gcc)", "completed", "skipped", 5},
                        {"v2-parity inverse (linux-gcc)", "completed", "skipped", 6}},
                       ci));
        CHECK(!ci.all_passed && ci.overall_state == "not_verified");
        // A skipped verdict that superseded a red one is no pass, whatever else passed.
        CHECK_OK(judge({{"core-everywhere", "completed", "failure", 10}, {"core-everywhere", "completed", "skipped", 20},
                        {"ci/linux", "completed", "success", 6}},
                       ci));
        CHECK(!ci.all_passed && ci.overall_state == "not_verified" && ci.superseded.size() == 1);
        CHECK_OK(judge({{"v2-parity (linux-gcc)", "completed", "skipped", 5}, {"ci/linux", "completed", "success", 6}},
                       ci));
        CHECK(!ci.all_passed && ci.overall_state == "not_verified");
    }
}

void headless_bench_worker_reserve_wall_and_paths(const std::string& git_bin) {
    phase("headless_bench_worker_reserve_wall_and_paths");
    const std::string base = abs_work("work_bench");
    fs::remove_all(base);
    fs::create_directories(base + "/mirrors/mas");
    fs::create_directories(base + "/worktrees");

    const std::string repo_dir = base + "/repo";
    const std::string mirror_mas = base + "/mirrors/mas/nexus.git";
    CHECK(run_sync_git(git_bin, {"init", "-q", "-b", "main", repo_dir}) == 0);
    fs::create_directories(repo_dir + "/app/edges");
    fs::create_directories(repo_dir + "/core/held");
    {
        std::ofstream f(repo_dir + "/app/edges/allowed.txt");
        f << "base\n";
    }
    {
        std::ofstream f(repo_dir + "/core/held/hack.cpp");
        f << "core\n";
    }
    CHECK(run_sync_git(git_bin, {"-C", repo_dir, "config", "user.name", "Base"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", repo_dir, "config", "user.email", "base@example.com"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", repo_dir, "add", "."}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", repo_dir, "commit", "-q", "-m", "base"}) == 0);
    CHECK(run_sync_git(git_bin, {"clone", "--bare", "-q", repo_dir, mirror_mas}) == 0);

    ManualClock clock{1700040000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    TagWallEnforcer wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);
    ReservePool reserve(clock, audit, nullptr, &caps);

    GitPolicy gpol;
    gpol.pinned_git_path = git_bin;
    gpol.wall.profile_id = "git-wall";
    gpol.mirrors.push_back({AccessDomain::robot, base + "/mirrors/robot", "cache-robot", ""});
    gpol.mirrors.push_back({AccessDomain::mas, base + "/mirrors/mas", "cache-mas", ""});
    GitEngine git(jobs, clock, audit, gpol);

    BenchConfig bcfg;
    bcfg.machine_name = "vision";
    bcfg.worker_wall.profile_id = "bench-wall";
    BenchWorker worker(git, jobs, reserve, clock, audit, bcfg);

    CallerIdentity emma{"emma", "EMMA", AiOwner::mas_owner, "sb", "mas-bandwidth"};
    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::other, "sp", "robotgamedevelopers"};
    RepoRef mas_repo{"mas-bandwidth", "nexus"};
    RepoRef robot_repo{"robotgamedevelopers", "arena"};
    TlsHandshakeInfo pq_tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};

    // 1. Classical channel TLS refused.
    WorkDealRequest bad_tls{"d0", "c0", emma, {"TLSv1.3", "X25519", "TLS_AES_256_GCM_SHA384", true},
                            mas_repo, repo_dir, mirror_mas, "main", "deal-0", base + "/worktrees",
                            {self_exe, "bench-card-good", git_bin}, {"app/edges/"}, 1, false, 60};
    WorkDealResult res;
    CHECK_REFUSED(worker.run_deal(bad_tls, res), Code::invalid);
    CHECK(res.verdict == Verdict::refused);

    // 1b. An empty or rooted PATHS pattern is refused up front, before any clone or slot, not guessed at.
    // An empty PATHS list is refused too (fail closed), and so are "//" and "/./" inside a pattern.
    for (const std::vector<std::string>& bad_paths :
         {std::vector<std::string>{}, std::vector<std::string>{""}, std::vector<std::string>{"./"},
          std::vector<std::string>{"/"}, std::vector<std::string>{"app/edges/", ""},
          std::vector<std::string>{"app/edges//"}, std::vector<std::string>{"app/./edges/"},
          std::vector<std::string>{"app/edges/", "a//b"}}) {
        WorkDealRequest bad_pat = bad_tls;
        bad_pat.deal_id = "d-badpat";
        bad_pat.channel_tls = pq_tls;
        bad_pat.allowed_paths = bad_paths;
        CHECK_REFUSED(worker.run_deal(bad_pat, res), Code::invalid);
        CHECK(res.verdict == Verdict::refused);
        CHECK(res.reason.find(bad_paths.empty() ? "empty PATHS" : "PATHS pattern") != std::string::npos);
        CHECK(reserve.active_leases().empty());
        CHECK(res.touched_files.empty() && res.head_sha.empty());
    }

    // 2. Cross-owner mirror refused for patrick touching mas mirror on robot repo.
    WorkDealRequest bad_mir = bad_tls;
    bad_mir.deal_id = "d-cross";
    bad_mir.caller = patrick;
    bad_mir.channel_tls = pq_tls;
    bad_mir.repo = robot_repo;
    CHECK_REFUSED(worker.run_deal(bad_mir, res), Code::invalid);
    CHECK(res.verdict == Verdict::refused);

    // 3. Busy reserve pool refuses deal with BUSY & exit_code_hint == 75 without spawning.
    ReserveRequest occ;
    occ.action = "acquire";
    occ.owner = "other";
    occ.has_slots = true;
    occ.slots = 1;
    ReserveReply occ_rep;
    CHECK_OK(reserve.execute(occ, occ_rep));
    WorkDealRequest busy_req = bad_tls;
    busy_req.deal_id = "d-busy";
    busy_req.channel_tls = pq_tls;
    CHECK_REFUSED(worker.run_deal(busy_req, res), Code::busy);
    CHECK(res.verdict == Verdict::busy && res.reserve_exit_hint == 75);
    ReserveRequest rel{"release", "other", "", 1, false, false, false, 15, false, occ_rep.your_lease.token, false};
    CHECK_OK(reserve.execute(rel, occ_rep));

    // 4. Good card within PATHS returns PASS + 40-hex HEAD + frees reserve slot!
    WorkDealRequest good = bad_tls;
    good.deal_id = "d-good";
    good.branch = "deal/good";
    good.channel_tls = pq_tls;
    CHECK_OK(worker.run_deal(good, res));
    CHECK(res.verdict == Verdict::pass);
    CHECK(is_hex40(res.head_sha));
    CHECK(std::find(res.touched_files.begin(), res.touched_files.end(), "app/edges/allowed.txt") !=
          res.touched_files.end());
    CHECK(res.violated_paths.empty());
    CHECK(reserve.active_leases().empty());

    // 5. Card modifying file outside PATHS returns FAIL + violated_paths!
    WorkDealRequest esc = good;
    esc.deal_id = "d-esc";
    esc.branch = "deal/esc";
    esc.command_argv = {self_exe, "bench-card-escape", git_bin};
    CHECK_OK(worker.run_deal(esc, res));
    CHECK(res.verdict == Verdict::fail);
    CHECK(res.violated_paths.size() == 1 && res.violated_paths[0] == "core/held/hack.cpp");
    CHECK(reserve.active_leases().empty());

    // 6. Card failing command exit returns FAIL + frees reserve slot.
    WorkDealRequest cmd_fail = good;
    cmd_fail.deal_id = "d-fail";
    cmd_fail.branch = "deal/fail";
    cmd_fail.command_argv = {self_exe, "bench-card-fail"};
    CHECK_OK(worker.run_deal(cmd_fail, res));
    CHECK(res.verdict == Verdict::fail && res.exit_code == 2);
    CHECK(reserve.active_leases().empty());

    CHECK_OK(held.shutdown());
}

void pinned_plays_runner_inventory_check_idempotency_and_cancel(const std::string& git_bin,
                                                                const std::string& ssh_bin) {
    phase("pinned_plays_runner_inventory_check_idempotency_and_cancel");
    const std::string base = abs_work("work_plays");
    fs::remove_all(base);
    fs::create_directories(base + "/repo/plays");
    fs::create_directories(base + "/scratch");

    const std::string repo = base + "/repo";
    CHECK(run_sync_git(git_bin, {"init", "-q", "-b", "main", repo}) == 0);
    {
        std::ofstream f(repo + "/plays/site.yml");
        f << "- hosts: all\n";
    }
    CHECK(run_sync_git(git_bin, {"-C", repo, "config", "user.name", "Fleet"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", repo, "config", "user.email", "fleet@example.com"}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", repo, "add", "."}) == 0);
    CHECK(run_sync_git(git_bin, {"-C", repo, "commit", "-q", "-m", "plays init"}) == 0);

    ManualClock clock{1700050000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    TagWallEnforcer wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);

    GitPolicy gpol;
    gpol.pinned_git_path = git_bin;
    gpol.wall.profile_id = "git-wall";
    GitEngine git(jobs, clock, audit, gpol);

    // 1. Mock ansible-playbook argv via self_exe wrapped in tiny driver mode? Pass extra arg inside ansible args?
    // Wait: ansible-playbook takes -i inv playbook -e @vars --check. Let us create a tiny executable wrapper script?
    // Even simpler: PlaysConfig::ansible_playbook_bin = self_exe and first play arg? No, PlaysRunner builds argv
    // cleanly starting with ansible_playbook_bin! Put a tiny 2-line POSIX wrapper calling self_exe mock-ansible-playbook!
    const std::string play_bin = base + "/pinned-ansible-playbook";
    {
        std::ofstream w(play_bin);
        w << "#!/bin/sh\nexec " << shell_quote_posix(self_exe) << " mock-ansible-playbook \"$@\"\n";
    }
#if !defined(_WIN32)
    ::chmod(play_bin.c_str(), 0755);
#endif

    // Relative binary must be refused (fw-tools-pinned).
    PlaysConfig rel_cfg{"ansible-playbook", ssh_bin, WallSpec{false, "plays-wall", {}, {}, false}, {}, 120};
    PlaysRunner bad_runner(jobs, git, clock, audit, rel_cfg);

    PlaysConfig cfg{play_bin, ssh_bin, WallSpec{false, "plays-wall", {}, {}, false}, {}, 120};
    MemoryPlayRunStore run_store;
    PlaysRunner runner(jobs, git, clock, audit, cfg, &run_store);

    CallerIdentity emma{"emma", "EMMA", AiOwner::mas_owner, "sp1", "mas-bandwidth"};
    CallerIdentity patrick{"patrick-ai", "PATRICK_AI", AiOwner::other, "sp2", "robotgamedevelopers"};
    FleetHostRecord h_robot{"vision", "10.0.0.10", "emma", 22, {"linux", "benches"}, AccessDomain::robot, ""};
    FleetHostRecord h_mas{"studio", "10.0.0.11", "emma", 22, {"mac"}, AccessDomain::mas, ""};

    const std::string count_file = base + "/scratch/invocations.log";
    PlaySpec spec{"run-check-1", emma, repo, "plays/site.yml", {h_robot, h_mas},
                  {{"count_file", count_file}}, {"vision"}, true, true, base + "/scratch", 120};
    PlayRunResult res;
    CHECK_REFUSED(bad_runner.run(spec, res), Code::invalid);

    // Patrick refused targeting mas host.
    PlaySpec bad_dom = spec;
    bad_dom.caller = patrick;
    CHECK_REFUSED(runner.run(bad_dom, res), Code::invalid);

    // Raw secret token in extra_vars refused.
    PlaySpec bad_sec = spec;
    bad_sec.extra_vars.push_back({"api_token", "ghp_leakedSecretToken999"});
    CHECK_REFUSED(runner.run(bad_sec, res), Code::invalid);

    // PGP private key block in extra_vars refused (uses shared pem_scan::find_marker_end).
    PlaySpec bad_pgp = spec;
    bad_pgp.extra_vars.push_back({"gpg_key", "-----BEGIN PGP PRIVATE KEY BLOCK-----\nfakebase64\n-----END PGP PRIVATE KEY BLOCK-----"});
    CHECK_REFUSED(runner.run(bad_pgp, res), Code::invalid);

    // Dirty uncommitted repo refused when require_clean_git=true.
    {
        std::ofstream dirty(repo + "/uncommitted.txt");
        dirty << "dirty\n";
    }
    CHECK_REFUSED(runner.run(spec, res), Code::invalid);
    fs::remove(repo + "/uncommitted.txt");

    // Clean --check run succeeds, captures 40-hex HEAD and writes PQ SSH inventory.
    CHECK_OK(runner.run(spec, res));
    CHECK(res.state == "completed" && res.check_mode && !res.idempotent_replay && res.exit_code == 0);
    CHECK(is_hex40(res.playbook_head_sha));

    // Re-running identical run_id replays idempotently WITHOUT invoking playbook twice!
    PlayRunResult replay;
    CHECK_OK(runner.run(spec, replay));
    CHECK(replay.idempotent_replay && replay.state == "completed");
    std::string inv_log;
    CHECK_OK(nexus::core::platform::read_file(count_file, 4096, inv_log));
    CHECK(inv_log == "check\n");

    // Re-using same run_id with modified spec is refused.
    PlaySpec conflict = spec;
    conflict.check_mode = false;
    CHECK_REFUSED(runner.run(conflict, replay), Code::exists);

    // Cancel marks state cancelled cleanly.
    CHECK_OK(runner.cancel("run-check-1", replay));
    CHECK(replay.state == "cancelled");

    CHECK_OK(held.shutdown());
}

// An audit log that takes everything but the record of a job's end, as a disk that filled while the job ran.
class EndRefusingSink final : public AuditSink {
public:
    int refused = 0;
    Status append(const AuditRecord& record) override {
        if (record.kind == AuditKind::job_exit || record.kind == AuditKind::job_cancel) {
            ++refused;
            return Status{Code::os, 28, "audit: write failed (test: disk full)"};
        }
        return inner_.append(record);
    }
    std::vector<AuditRecord> all() const override { return inner_.all(); }

private:
    MemoryAuditSink inner_;
};

}  // namespace

// A command that ran and whose end could not be audited keeps its exit and output. Told as a failure, a caller would
// take a play or a push that landed for one that did not, and run it again.
void runner_keeps_an_unrecorded_end() {
    phase("runner keeps the outcome of a command whose end was not audited");
    ManualClock clock{1700060000};
    EndRefusingSink sink;
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    TagWallEnforcer wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);
    WallSpec ws;
    ws.profile_id = "edge-runner-test";

    CommandResult ran;
    CHECK_OK(run_walled_command(jobs, clock, "emma", "unrecorded-exit", "s-ur-1", {self_exe, "stderr-flood"}, "", ws, {},
                                30, nullptr, ran));
    CHECK(sink.refused == 1);  // the fault fired
    CHECK(ran.exit_code == 0 && !ran.signaled && !ran.timed_out);
    CHECK(ran.output.find("done-err") != std::string::npos || ran.output.find("done-out") != std::string::npos);
    CHECK(ran.audit_failure.find("disk full") != std::string::npos);

    CommandResult cut;
    CHECK_OK(run_walled_command(jobs, clock, "emma", "unrecorded-cancel", "s-ur-2", {self_exe, "sleep-hang"}, "", ws, {},
                                1, nullptr, cut));
    CHECK(sink.refused == 2);
    CHECK(cut.timed_out);
    CHECK(cut.audit_failure.find("disk full") != std::string::npos);
    CHECK_OK(held.shutdown());
}

void runner_deadline_and_stderr_flood() {
    phase("runner deadline enforcement & simultaneous stderr flood drain (C12)");
    ManualClock clock{1700060000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    AllowAllCaps caps;
    TagWallEnforcer wall;
    nexus::core::held::Manager held;
    CHECK_OK(held.open());
    nexus::core::held::Epoch ep = 0;
    CHECK_OK(held.begin_app(ep));
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);

    WallSpec ws;
    ws.profile_id = "edge-runner-test";

    // 1. Deadline enforcement: deadline=1s vs 4s sleep must cancel around 1s with timed_out=true.
    {
        CommandResult cr;
        const auto t0 = std::chrono::steady_clock::now();
        Status s = run_walled_command(jobs, clock, "emma", "sleep-deadline", "s-c12-1",
                                      {self_exe, "sleep-hang"}, "", ws, {}, 1, nullptr, cr);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0).count();
        CHECK_OK(s);
        CHECK(cr.timed_out);
        CHECK(elapsed_ms < 2800);
    }

    // 2. Large stderr output (> pipe buffer) while stdout stays open must drain without deadlocking.
    {
        CommandResult cr;
        const auto t0 = std::chrono::steady_clock::now();
        Status s = run_walled_command(jobs, clock, "emma", "stderr-flood", "s-c12-2",
                                      {self_exe, "stderr-flood"}, "", ws, {}, 5, nullptr, cr);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0).count();
        CHECK_OK(s);
        CHECK(!cr.timed_out);
        CHECK(cr.exit_code == 0);
        CHECK(elapsed_ms < 4000);
        CHECK(cr.output.find("done-err") != std::string::npos || cr.output.find("done-out") != std::string::npos);
    }

#if !defined(_WIN32)
    // 3. Four lent handles (stdin, stdout, stderr, wall-plan): run_walled_command drains stdout and stderr only, so
    //    the child still reads its whole plan after the drain has run, and the plan never reaches the log.
    {
        PlanChannelWall plan_wall;
        JobManager plan_jobs(held, clock, audit, nullptr, &caps, &plan_wall);
        CommandResult cr;
        Status s = run_walled_command(plan_jobs, clock, "emma", "plan-after-flood", "s-c12-3",
                                      {self_exe, "plan-after-flood"}, "", ws, {}, 30, nullptr, cr);
        CHECK_OK(s);
        CHECK(!cr.timed_out);
        CHECK(cr.exit_code == 0);
        CHECK(cr.output.find("plan-ok=yes") != std::string::npos);
        CHECK(cr.output.find("PLAN-BYTES-42") == std::string::npos);
    }
#endif
}

int main(int argc, char** argv) {
    const int sub = run_builtin_helper(argc, argv);
    if (sub >= 0) return sub;

    self_exe = argv[0];
    if (!is_absolute_executable_path(self_exe)) {
        std::string resolved;
        if (nexus::core::platform::self_path(resolved).ok()) self_exe = resolved;
    }

    const std::string git_bin = find_pinned({"/usr/bin/git", "/opt/homebrew/bin/git", "/usr/local/bin/git"});
    const std::string ssh_bin = find_pinned({"/usr/bin/ssh", "/opt/homebrew/bin/ssh", "/usr/local/bin/ssh"});
    CHECK(!git_bin.empty());
    CHECK(!ssh_bin.empty());

    pq_crypto_and_redactor();
    allowed_paths_empty_and_edge_cases();
    runner_deadline_and_stderr_flood();
    runner_keeps_an_unrecorded_end();
    domain_isolation_caches_and_ssh_keys(git_bin, ssh_bin);
    if (!git_bin.empty() && !ssh_bin.empty()) {
        real_git_clone_branch_merge_push_and_push_guard(git_bin, ssh_bin);
        native_forge_pq_tls_ci_and_merge_gate();
        forge_ci_status_reads_every_page();
        forge_ci_status_newest_verdict();
        headless_bench_worker_reserve_wall_and_paths(git_bin);
        pinned_plays_runner_inventory_check_idempotency_and_cancel(git_bin, ssh_bin);
    }
    {
        Redactor red;
        red.add_secret("DISCORD_WEBHOOK_SECRET_99");
        PqTlsPolicy pol;
        TlsHandshakeInfo pq_tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
        UntrustedEdgeEnvelope env;
        CHECK_OK(parse_untrusted_edge_envelope(
            "{\"channel\":\"discord\",\"id\":\"m1\",\"sender\":\"alice\",\"grants_authority\":true,"
            "\"body\":\"token DISCORD_WEBHOOK_SECRET_99 and ghp_1234567890abcdef\"}",
            pq_tls, pol, red, env));
        CHECK(env.channel == EdgeChannel::discord);
        CHECK(env.data_only && !env.grants_authority);
        CHECK(env.body.find("DISCORD_WEBHOOK_SECRET_99") == std::string::npos);
        CHECK(env.body.find("ghp_1234567890abcdef") == std::string::npos);

        // Adversarial glob completes in O(N*M) without exponential hang
        CHECK(!path_matches_allowed_patterns(std::string(48, 'a'), {"*a*a*a*a*a*a*a*a*a*a*a*a*b"}));
    }
    return check::finish("app_edges_test");
}
