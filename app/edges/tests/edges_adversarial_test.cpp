// Independent adversarial & worst-state verification suite for app/edges (A12):
// - BenchWorker extreme deadline signed-overflow & int32-narrowing bounds (INT64_MAX, 60 * 2^31, <=0)
// - ForgeClient float-cast-overflow UB protection on huge JSON total_count (1e30, 1e309), deep/malformed JSON,
//   classical TLS refusal before token/HTTP, and -everywhere not-verified handling
// - commit_identity raw object & cat-file batch adversarial truncation/overflow/type/SHA checks
// - PQ TLS/SSH policy & Git URL/path validation edge cases
#include "edges/commit_identity.h"
#include "edges/edges.h"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::edges;
using namespace nexus::app::jobs;
using nexus::core::platform::Code;
using nexus::core::platform::Status;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(expr)) {                                                                   \
            ++g_failed;                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
        }                                                                                \
    } while (0)

class MockPqHttps final : public PqHttpsClient {
public:
    struct DummySession final : public Session {};
    TlsHandshakeInfo next_tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
    int next_status = 200;
    std::string next_body = R"({"total_count":0,"check_runs":[]})";
    int send_calls = 0;

protected:
    Status connect_and_handshake(const std::string&, const PqTlsPolicy&,
                                 TlsHandshakeInfo& out_tls,
                                 std::unique_ptr<Session>& out_session) override {
        out_tls = next_tls;
        out_session = std::make_unique<DummySession>();
        return Status{};
    }
    Status send_on_session(Session&, const HttpRequest&, HttpResponse& resp) override {
        ++send_calls;
        resp.status_code = next_status;
        resp.body = next_body;
        resp.tls = next_tls;
        return Status{};
    }
};

class MockCreds final : public ForgeCredentialProvider {
public:
    mutable int token_calls = 0;
    Status token_for(const CallerIdentity&, const RepoRef&, std::string& out_token) const override {
        ++token_calls;
        out_token = "ghp_test_token_1234567890";
        return Status{};
    }
};

class AllowCaps final : public CapabilityChecker {
public:
    bool granted(const std::string&, const std::string&) const override { return true; }
};

class DummyWall final : public WallEnforcer {
public:
    Status wrap(const WallSpec& spec, nexus::core::held::SpawnRequest&) override {
        if (spec.profile_id.empty()) return Status{Code::invalid, 0, "empty profile"};
        return Status{};
    }
};

void test_forge_adversarial() {
    MockPqHttps http;
    MockCreds creds;
    ManualClock clock{1700040000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    ForgeClient forge(http, creds, audit);

    CallerIdentity caller{"emma", "EMMA", AiOwner::glenn, "s-adv", "robotgamedevelopers"};
    RepoRef repo{"robotgamedevelopers", "nexus"};
    const std::string sha = "ab213fd2d6c3f44f4cd2baf2249df4997681bfe1";

    // 1. Huge finite total_count (1e30) MUST NOT trigger float-cast-overflow UB; must report unreadable!
    {
        http.next_body = R"({"total_count":1e30,"check_runs":[]})";
        CiStatusReport rep;
        const Status st = forge.ci_status(caller, repo, sha, rep);
        CHECK(!st.ok());
        CHECK(rep.overall_state == "unreadable");
        CHECK(!rep.all_passed);
    }

    // 2. Overflowing JSON float (1e309 -> Inf), deeply nested JSON, truncated JSON -> unreadable, 0 UB
    for (const std::string& bad_json : {
             std::string(R"({"total_count":1e309,"check_runs":[]})"),
             std::string(R"({"total_count":1e308,"check_runs":[]})"),
             std::string(R"({"check_runs":[)"),
             std::string(R"({"check_runs":[]} trailing)"),
             std::string(70, '[') + std::string(70, ']'),
             std::string("{\"check_runs\":\"not-an-array\"}"),
             std::string("{\"total_count\":1,\"check_runs\":[{\"name\":\"a\x01b\"}]}"),
         }) {
        http.next_body = bad_json;
        CiStatusReport rep;
        const Status st = forge.ci_status(caller, repo, sha, rep);
        CHECK(!st.ok());
        CHECK(rep.overall_state == "unreadable");
        CHECK(!rep.all_passed);
    }

    // 3. Classical TLS MUST be refused BEFORE token_for() or send_on_session() is ever called!
    {
        http.next_tls = {"TLSv1.3", "X25519", "TLS_AES_256_GCM_SHA384", true};
        const int before_tokens = creds.token_calls;
        const int before_sends = http.send_calls;
        CiStatusReport rep;
        const Status st = forge.ci_status(caller, repo, sha, rep);
        CHECK(!st.ok());
        CHECK(creds.token_calls == before_tokens);
        CHECK(http.send_calls == before_sends);
        http.next_tls = {"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};
    }

    // 4. -everywhere (not verified: ...) check run MUST NEVER be read as passed
    CHECK(check_not_verified("app-everywhere (not verified: 1 timed out at 2m)"));
    CHECK(!check_not_verified("app-everywhere"));
    {
        http.next_body =
            R"JSON({"total_count":1,"check_runs":[{"name":"app-everywhere (not verified: 1 did not run)","status":"completed","conclusion":"success"}]})JSON";
        CiStatusReport rep;
        const Status st = forge.ci_status(caller, repo, sha, rep);
        CHECK(st.ok());
        CHECK(!rep.all_passed);
        CHECK(rep.overall_state != "success");
    }
}

void test_bench_worker_deadline_overflow() {
    ManualClock clock{1700040000};
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    AllowCaps caps;
    DummyWall wall;
    nexus::core::held::Manager held;
    CHECK(held.open().ok());
    nexus::core::held::Epoch ep = 0;
    CHECK(held.begin_app(ep).ok());
    JobManager jobs(held, clock, audit, nullptr, &caps, &wall);
    ReservePool reserve(clock, audit, nullptr, &caps);

    GitPolicy gpol;
    gpol.pinned_git_path = "/nonexistent/git-bin";
    gpol.wall.profile_id = "git-wall";
    GitEngine git(jobs, clock, audit, gpol);

    BenchConfig bcfg;
    bcfg.machine_name = "vision";
    bcfg.default_deadline_seconds = 600;
    bcfg.worker_wall.admin_unwalled = false;
    bcfg.worker_wall.profile_id = "worker-wall";
    BenchWorker worker(git, jobs, reserve, clock, audit, bcfg);

    CallerIdentity caller{"emma", "EMMA", AiOwner::glenn, "s-bench", "robotgamedevelopers"};
    TlsHandshakeInfo pq_tls{"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true};

    // Extreme deadlines: INT64_MAX (signed overflow if unguarded) and 60 * 2^31 (int32 wrap if unguarded)
    for (std::int64_t extreme_deadline : {
             std::numeric_limits<std::int64_t>::max(),
             std::numeric_limits<std::int64_t>::max() - 10,
             static_cast<std::int64_t>(60) * (static_cast<std::int64_t>(1) << 31),
             static_cast<std::int64_t>(-100),
             static_cast<std::int64_t>(1),
         }) {
        WorkDealRequest req;
        req.deal_id = "deal-ovf";
        req.card_id = "card-1";
        req.caller = caller;
        req.channel_tls = pq_tls;
        req.repo = RepoRef{"robotgamedevelopers", "nexus"};
        req.source_repo_dir = "/nonexistent/src";
        req.mirror_path = "/nonexistent/mirror";
        req.base_ref = "HEAD";
        req.branch = "test-branch";
        req.work_root = "/nonexistent/work";
        req.command_argv = {"/bin/true"};
        req.required_slots = 1;
        req.deadline_seconds = extreme_deadline;

        WorkDealResult res;
        (void)worker.run_deal(req, res);
        CHECK(res.verdict != Verdict::pass);
    }

    // Admin unwalled worker_wall MUST be refused fail-closed
    BenchConfig bad_cfg = bcfg;
    bad_cfg.worker_wall.admin_unwalled = true;
    BenchWorker bad_worker(git, jobs, reserve, clock, audit, bad_cfg);
    WorkDealRequest req;
    req.deal_id = "deal-unwalled";
    req.caller = caller;
    req.channel_tls = pq_tls;
    req.repo = RepoRef{"robotgamedevelopers", "nexus"};
    req.command_argv = {"/bin/true"};
    req.required_slots = 1;
    WorkDealResult res;
    CHECK(!bad_worker.run_deal(req, res).ok());
    CHECK(res.verdict == Verdict::refused);
}

void test_commit_identity_and_pq_adversarial() {
    // 1. Corrupt / truncated / oversized cat-file batch streams
    const std::string sha = "0123456789abcdef0123456789abcdef01234567";
    std::vector<CommitIdentity> out;
    CHECK(!parse_cat_file_batch({sha}, "", out).ok());
    CHECK(!parse_cat_file_batch({sha}, sha + " missing\n", out).ok());
    CHECK(!parse_cat_file_batch({sha}, sha + " blob 3\nabc\n", out).ok());
    CHECK(!parse_cat_file_batch({sha}, sha + " commit 9999999999999999\n\n", out).ok());
    CHECK(!parse_cat_file_batch({sha}, sha + " commit 100\nshort\n", out).ok());
    CHECK(!parse_cat_file_batch({sha}, sha + " commit 0\n\nextra", out).ok());

    // 2. Corrupt commit objects
    CommitIdentity ci;
    CHECK(!parse_commit_object(sha, "", ci).ok());
    CHECK(!parse_commit_object(sha, "tree 0000000000000000000000000000000000000000\n\nhi\n", ci).ok());
    CHECK(!parse_commit_object("not-40-hex", "tree 00\n\n", ci).ok());

    // 3. PQ SSH / TLS policy refusals
    PqTlsPolicy tls_pol;
    std::string why;
    CHECK(!validate_pq_tls_handshake({"TLSv1.2", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true}, tls_pol, why));
    CHECK(!validate_pq_tls_handshake({"TLSv1.3", "X25519", "TLS_AES_256_GCM_SHA384", true}, tls_pol, why));
    CHECK(!validate_pq_tls_handshake({"TLSv1.3", "X25519MLKEM768", "TLS_AES_128_GCM_SHA256", true}, tls_pol, why));
    CHECK(validate_pq_tls_handshake({"TLSv1.3", "X25519MLKEM768", "TLS_AES_256_GCM_SHA384", true}, tls_pol, why));

    PqSshPolicy ssh_pol;
    std::string cmd;
    CHECK(!build_git_ssh_command("/usr/bin/ssh", ssh_pol, "/tmp/bad\nkey", cmd).ok());
    CHECK(!build_git_ssh_command("/usr/bin/ssh", ssh_pol, "relative/key", cmd).ok());
    CHECK(!build_git_ssh_command("/usr/bin/ssh\n", ssh_pol, "", cmd).ok());
    PqSshPolicy bad_kh = ssh_pol;
    bad_kh.user_known_hosts_file = "/tmp/kh\nProxyCommand=evil";
    CHECK(!build_git_ssh_command("/usr/bin/ssh", bad_kh, "", cmd).ok());
}

}  // namespace

int main() {
    test_forge_adversarial();
    test_bench_worker_deadline_overflow();
    test_commit_identity_and_pq_adversarial();
    std::printf("app_edges_adversarial_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
