// nexus engine, layer A12: Work Edges (docs/design/nexus-2-layers.md A12).
// Plain C++17 over app layer A6 (jobs) and core layers 1 & 5; held to its rules by app/edges/models/AppEdges.tla
// and bound via app/edges/tests/edges_walk.cpp (AppEdgesTrace.tla). Zero UI, zero Prax, 100% PQ crypto.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "jobs/jobs.h"

namespace nexus::app::edges {

using core::platform::Code;
using core::platform::ExitStatus;
using core::platform::Status;
using jobs::AuditKind;
using jobs::AuditLog;
using jobs::AuditRecord;
using jobs::CapabilityChecker;
using jobs::Clock;
using jobs::JobManager;
using jobs::JobRecord;
using jobs::JobSpec;
using jobs::JobState;
using jobs::OwnedEntry;
using jobs::OwnedLedger;
using jobs::ReserveLease;
using jobs::ReservePool;
using jobs::ReserveReply;
using jobs::ReserveRequest;
using jobs::WallSpec;

// ---- Post-Quantum Crypto, Secret Redaction & Shared Helpers ----

struct PqTlsPolicy {
    std::string required_version = "TLSv1.3";
    std::vector<std::string> allowed_kex = {"X25519MLKEM768"};
    std::vector<std::string> allowed_ciphers = {"TLS_AES_256_GCM_SHA384", "TLS_CHACHA20_POLY1305_SHA256"};
    bool require_peer_verified = true;
};

struct TlsHandshakeInfo {
    std::string tls_version;
    std::string kex_group;
    std::string cipher_suite;
    bool peer_verified = false;
};

[[nodiscard]] bool validate_pq_tls_policy(const PqTlsPolicy& policy, std::string& out_why);
[[nodiscard]] bool validate_pq_tls_handshake(const TlsHandshakeInfo& hs, const PqTlsPolicy& policy, std::string& out_why);

struct PqSshPolicy {
    std::string kex_algorithms = "mlkem768x25519-sha256";
    std::string ciphers = "aes256-gcm@openssh.com,chacha20-poly1305@openssh.com";
    std::string macs = "hmac-sha2-512-etm@openssh.com,hmac-sha2-256-etm@openssh.com";
    bool identities_only = true;
    bool forward_agent = false;
    bool strict_host_key_checking = true;
    std::string user_known_hosts_file;
};

[[nodiscard]] bool validate_pq_ssh_policy(const PqSshPolicy& policy, std::string& out_why);
[[nodiscard]] Status build_pq_ssh_options(const PqSshPolicy& policy, const std::string& identity_file,
                            std::vector<std::string>& out_opts);
[[nodiscard]] Status build_git_ssh_command(const std::string& pinned_ssh_path, const PqSshPolicy& policy,
                             const std::string& identity_file, std::string& out_cmd);

class Redactor {
public:
    using ScrubFn = std::function<std::string(std::string_view)>;

    void set_scrubber(ScrubFn fn);
    void add_secret(std::string secret);
    std::string redact(const std::string& input) const;
    [[nodiscard]] static bool contains_secret_shape(const std::string& input);

private:
    std::vector<std::string> secrets_;
    ScrubFn scrubber_;
};

[[nodiscard]] bool is_hex40(const std::string& s);
[[nodiscard]] bool is_absolute_executable_path(const std::string& path);
[[nodiscard]] bool is_safe_git_ref(const std::string& ref);
[[nodiscard]] bool is_safe_rel_path(const std::string& path);
std::string shell_quote_posix(const std::string& arg);
// A PATHS pattern the matcher can honour: a safe relative path that is neither empty nor rooted once its
// leading "./" are dropped, with no empty or "." segment inside ("dir//", "a/./b/"); one trailing "/" is a
// directory pattern. A path or pattern that fails this ("", "./", "/") matches nothing.
[[nodiscard]] bool is_usable_allowed_pattern(const std::string& pattern);
[[nodiscard]] bool path_matches_allowed_patterns(const std::string& rel_path, const std::vector<std::string>& allowed);

struct CommandResult {
    std::uint64_t job_id = 0;
    int exit_code = -1;
    bool signaled = false;
    bool timed_out = false;
    bool truncated = false;
    std::string output;
    // The command ran to this end, but an audit record of it was not written (jobs/audit_gate.h): the log's cause.
    std::string audit_failure;
};

// Runs a pinned executable via A6 JobManager, drains lent handles without sleep, and enforces deadline.
// Not ok only when the command did not run or its end is not known. One that ended and whose outcome record alone was
// not written keeps its outcome: ok, with out.audit_failure beside it, so no caller takes it for not done and repeats it.
[[nodiscard]] Status run_walled_command(JobManager& jobs, Clock& clock, const std::string& principal, const std::string& name,
                          const std::string& session_id, const std::vector<std::string>& argv,
                          const std::string& directory, const WallSpec& wall,
                          const std::vector<std::string>& env_entries, std::int64_t deadline_seconds,
                          const Redactor* redactor, CommandResult& out);

// ---- Domain-Scoped Walled Git Engine ----

enum class AccessDomain { robot = 1, mas = 2 };
// A caller's owner, as the edges see it: the configured mas-bandwidth owner (config key "mas_owner"), or any other
// owner. Never a built-in name: ai_owner_role maps the configured names to it.
enum class AiOwner { other = 1, mas_owner = 2 };

const char* access_domain_name(AccessDomain d);
const char* ai_owner_name(AiOwner owner);
// mas_owner only when owner is non-empty and equals the configured mas_owner; other otherwise (an empty mas_owner:
// no owner holds the mas-bandwidth domain).
AiOwner ai_owner_role(std::string_view owner, std::string_view mas_owner);

struct RepoRef {
    std::string org;
    std::string name;
    bool valid() const { return !org.empty() && !name.empty(); }
};

struct DomainGrant {
    std::string org;
    AccessDomain domain = AccessDomain::robot;
};

struct MirrorDomainConfig {
    AccessDomain domain = AccessDomain::robot;
    std::string mirror_root;
    std::string cache_user;
    std::string bundle_uri_prefix;
};

struct CallerIdentity {
    std::string principal;
    std::string ssh_key_prefix;
    AiOwner owner = AiOwner::other;
    std::string session_id;
    std::string workspace_org;
};

struct PushGuardConfig {
    bool enabled = true;
    std::vector<std::string> protected_branches = {"main", "master", "release/*"};
    bool allow_force_push = false;
    bool allow_branch_delete = false;
    std::vector<std::string> guarded_author_emails;
    std::string push_guard_dir;  // optional root holding git-hooks/
};

struct GitPolicy {
    std::string pinned_git_path;
    std::string pinned_ssh_path;
    WallSpec wall;
    PqSshPolicy ssh_policy;
    PushGuardConfig push_guard;
    std::vector<DomainGrant> domain_grants = {{"robotgamedevelopers", AccessDomain::robot},
                                              {"mas-bandwidth", AccessDomain::mas}};
    std::vector<MirrorDomainConfig> mirrors;
    std::vector<std::pair<std::string, RepoRef>> local_repo_grants;
    // Hosts a remote URL may name (https://, ssh:// and scp-style user@host:path alike); any other host is refused
    // by clone, fetch and push. Local paths are governed by local_repo_grants instead.
    std::vector<std::string> allowed_hosts = {"github.com"};
    std::string ssh_keys_dir;
    std::string git_home_dir;
    std::int64_t default_deadline_seconds = 300;
};

struct DomainDecision {
    AccessDomain repo_domain = AccessDomain::robot;
    std::string cache_user;
    std::string mirror_root;
    std::vector<std::string> key_names;
    std::string identity_key_path;
};

struct CloneRequest {
    std::string remote_url;
    RepoRef repo;
    std::string dest_dir;
    std::string branch;
    std::string mirror_reference_path;
    std::string bundle_uri;
};

struct CloneResult {
    std::string head_sha;
    std::string output;
    DomainDecision domain;
};

struct FetchRequest {
    std::string repo_dir;
    RepoRef repo;
    std::string remote_url;          // fetched from directly; never a remote name read from the workspace config
    std::string remote = "origin";   // names only the refs/remotes/<remote>/ namespace the results land in
    std::string branch;              // empty: every branch
};

struct PushRequest {
    std::string repo_dir;
    RepoRef repo;
    std::string remote = "origin";
    std::string remote_url;
    std::string branch;
    bool force = false;
    bool delete_branch = false;
};

struct PushResult {
    std::string head_sha;
    std::string output;
    DomainDecision domain;
};

struct CommitIdentityRunner;  // edges/commit_identity.h

class GitEngine {
public:
    GitEngine(JobManager& jobs, Clock& clock, AuditLog& audit, GitPolicy policy, const Redactor* redactor = nullptr);

    [[nodiscard]] Status parse_repo(const std::string& remote_url, RepoRef& out) const;
    [[nodiscard]] Status authorize_domain(const CallerIdentity& caller, const RepoRef& repo,
                            const std::string& requested_mirror_path, DomainDecision& out) const;

    [[nodiscard]] Status clone(const CallerIdentity& caller, const CloneRequest& req, CloneResult& out);
    [[nodiscard]] Status fetch(const CallerIdentity& caller, const FetchRequest& req);
    [[nodiscard]] Status checkout_branch(const CallerIdentity& caller, const std::string& repo_dir, const std::string& branch,
                           const std::string& start_point = {}, bool create = false);
    [[nodiscard]] Status create_worktree(const CallerIdentity& caller, const std::string& repo_dir, const std::string& worktree_dir,
                           const std::string& branch, const std::string& base_ref, const std::string& ro_mirror = {});
    [[nodiscard]] Status remove_worktree(const CallerIdentity& caller, const std::string& repo_dir, const std::string& worktree_dir);
    [[nodiscard]] Status merge(const CallerIdentity& caller, const std::string& repo_dir, const std::string& source_ref,
                 bool ff_only = false);
    [[nodiscard]] Status push(const CallerIdentity& caller, const PushRequest& req, PushResult& out);

    [[nodiscard]] Status head_sha(const CallerIdentity& caller, const std::string& repo_dir, std::string& out_sha40);
    [[nodiscard]] Status diff_names(const CallerIdentity& caller, const std::string& repo_dir, const std::string& base_ref,
                      const std::string& head_ref, std::vector<std::string>& out_files);
    [[nodiscard]] Status dirty_files(const CallerIdentity& caller, const std::string& repo_dir, std::vector<std::string>& out_files);

private:
    JobManager& jobs_;
    Clock& clock_;
    AuditLog& audit_;
    GitPolicy policy_;
    Redactor owned_redactor_;
    const Redactor* redactor_;

    Status prepare_env(const CallerIdentity& caller, const DomainDecision* decision, const std::string& remote_url,
                       bool with_push_guard, std::vector<std::string>& out_env,
                       std::vector<std::string>& extra_ro_paths) const;
    Status identity_runner(const CallerIdentity& caller, const DomainDecision* decision, const std::string& remote_url,
                           CommitIdentityRunner& out) const;
    Status workspace_objects_dir(const CallerIdentity& caller, const std::string& repo_dir, std::string& out_dir);
    Status list_remote_heads(const CallerIdentity& caller, const PushRequest& req, const DomainDecision& decision,
                             const std::string& scratch_git_dir,
                             std::vector<std::pair<std::string, std::string>>& out_sha_ref);
    Status verify_push_guard_commits(const CallerIdentity& caller, const std::string& scratch_git_dir,
                                     const std::string& pinned_sha,
                                     const std::vector<std::pair<std::string, std::string>>& remote_heads,
                                     std::size_t& out_checked);
    Status fetch_remote_copy(const CallerIdentity& caller, const PushRequest& req, const DomainDecision& decision,
                             const std::string& scratch_git_dir, std::string& out_copy_dir,
                             std::vector<std::pair<std::string, std::string>>& out_heads);
    Status run_git(const CallerIdentity& caller, const std::string& op_name, const std::string& work_dir,
                   const std::vector<std::string>& git_args, const std::vector<std::string>& extra_rw,
                   const std::vector<std::string>& extra_ro, const DomainDecision* decision,
                   const std::string& remote_url, bool with_push_guard, CommandResult& out);
};

// ---- Native C++ Forge Client (Zero Python/gh shell-out, PQ TLS Required) ----

struct HttpRequest {
    std::string method;
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    PqTlsPolicy tls_policy;
};

struct HttpResponse {
    int status_code = 0;
    std::string body;
    TlsHandshakeInfo tls;
};

class PqHttpsClient {
public:
    struct Session {
        virtual ~Session() = default;
    };

    virtual ~PqHttpsClient() = default;

    // Non-virtual single-connection PQ TLS gate (fable-whole.md H15):
    // Checks https://, completes ONE TLS handshake on a single session, validates PQ TLS
    // against policy BEFORE writing any HTTP request bytes or credentials, and sends on that
    // exact same TLS session.
    Status request(const HttpRequest& req, HttpResponse& resp);

    // Same single-connection gate, deferring request/token construction until AFTER the
    // connection's TLS handshake has passed PQ validation.
    template <typename BuildReqFn>
    Status request_after_tls(const std::string& url, const PqTlsPolicy& policy,
                             BuildReqFn&& build_req, HttpResponse& resp) {
        TlsHandshakeInfo tls;
        std::unique_ptr<Session> session;
        Status os = open_verified_session(url, policy, tls, session);
        if (!os.ok()) return os;
        HttpRequest req;
        Status bs = build_req(req);
        if (!bs.ok()) return bs;
        req.url = url;
        req.tls_policy = policy;
        return finish_on_verified_session(*session, tls, req, resp);
    }

protected:
    virtual Status connect_and_handshake(const std::string& url, const PqTlsPolicy& policy,
                                         TlsHandshakeInfo& out_tls,
                                         std::unique_ptr<Session>& out_session) = 0;
    virtual Status send_on_session(Session& session, const HttpRequest& req, HttpResponse& resp) = 0;

private:
    Status open_verified_session(const std::string& url, const PqTlsPolicy& policy,
                                 TlsHandshakeInfo& out_tls,
                                 std::unique_ptr<Session>& out_session);
    Status finish_on_verified_session(Session& session, const TlsHandshakeInfo& handshake_tls,
                                      const HttpRequest& req, HttpResponse& resp);
};

class ForgeCredentialProvider {
public:
    virtual ~ForgeCredentialProvider() = default;
    virtual Status token_for(const CallerIdentity& caller, const RepoRef& repo, std::string& out_token) const = 0;
};

enum class MergeMethod { merge = 1, squash, rebase };

struct ForgeConfig {
    std::string api_base_url = "https://api.github.com";
    PqTlsPolicy tls_policy;
    std::vector<DomainGrant> domain_grants = {{"robotgamedevelopers", AccessDomain::robot},
                                              {"mas-bandwidth", AccessDomain::mas}};
};

struct CreatePrRequest {
    RepoRef repo;
    std::string title;
    std::string body;
    std::string head;
    std::string base = "main";
    bool draft = false;
};

struct PullRequestInfo {
    int number = 0;
    std::string url;
    std::string state;
    std::string title;
    std::string head_ref;
    std::string base_ref;
    std::string head_sha;
    bool mergeable = true;
};

struct CheckRunStatus {
    std::string name;
    std::string status;
    std::string conclusion;
    long long id = 0;  // GitHub's check run id: a later run's check has a larger one; 0 when the answer gave none
};

// Whether a check run's name carries the not-verified marker the -everywhere checks put in their title when a leg did
// not finish (.github/everywhere.py): "<name> (not verified: 1 timed out at 2m, 2 did not run)". Such a check is
// green but no verdict on the code; it is never read as passed (or as red): it is to be run again.
[[nodiscard]] bool check_not_verified(const std::string& check_name);

// The workflow a verdict check belongs to: "core" for "core-everywhere" and for "core-everywhere (not verified:
// draft)"; empty for any other name ("core-everywhere-legs", "linux"). A head carries one verdict per workflow run on
// it: a draft's run, then the run "ready for review" started, give "core-everywhere (not verified: draft)" and later
// "core-everywhere". ci_status judges only the newest verdict of each workflow (the largest check run id) and lists the
// older ones as superseded. Other names are never grouped: a plain job name ("linux") repeats across workflows.
[[nodiscard]] std::string everywhere_verdict_base(const std::string& check_name);

struct CiStatusReport {
    std::string head_sha;
    std::string overall_state;  // "success", "pending", "failure", "not_verified", "unreadable"
    std::vector<CheckRunStatus> checks;      // every check judged
    std::vector<CheckRunStatus> superseded;  // older verdicts of a workflow whose newer verdict is in checks
    bool all_passed = false;
};

struct MergePrRequest {
    RepoRef repo;
    int pr_number = 0;
    std::string expected_head_sha;
    MergeMethod method = MergeMethod::squash;
    std::string commit_title;
    bool require_ci_green = true;
    std::vector<std::string> required_checks;
};

struct MergeResult {
    bool merged = false;
    std::string sha;
    std::string message;
};

class ForgeClient {
public:
    ForgeClient(PqHttpsClient& http, ForgeCredentialProvider& creds, AuditLog& audit,
                ForgeConfig cfg = {}, const Redactor* redactor = nullptr);

    [[nodiscard]] Status create_pr(const CallerIdentity& caller, const CreatePrRequest& req, PullRequestInfo& out);
    [[nodiscard]] Status view_pr(const CallerIdentity& caller, const RepoRef& repo, int pr_number, PullRequestInfo& out);
    [[nodiscard]] Status list_prs(const CallerIdentity& caller, const RepoRef& repo, const std::string& state,
                    std::vector<PullRequestInfo>& out);
    [[nodiscard]] Status ci_status(const CallerIdentity& caller, const RepoRef& repo, const std::string& head_sha40,
                     CiStatusReport& out);
    [[nodiscard]] Status merge_pr(const CallerIdentity& caller, const MergePrRequest& req, MergeResult& out);

private:
    PqHttpsClient& http_;
    ForgeCredentialProvider& creds_;
    AuditLog& audit_;
    ForgeConfig cfg_;
    const Redactor* redactor_ = nullptr;

    Status call_json(const CallerIdentity& caller, const RepoRef& repo, const std::string& audit_op,
                     const std::string& method, const std::string& path, const std::string& body, HttpResponse& out);
};


// ---- Untrusted External Edge Envelope Parser (Discord / Mail / Bsky / GitHub, Floor 7 Data-Only) ----

enum class EdgeChannel { github = 1, discord, mail, bsky };
const char* edge_channel_name(EdgeChannel ch);

inline constexpr std::size_t kMaxExternalEdgeBytes = 256u * 1024u;

struct UntrustedEdgeEnvelope {
    EdgeChannel channel = EdgeChannel::github;
    std::string message_id;
    std::string sender;
    std::string subject;
    std::string body;         // Redacted external content
    bool data_only = true;    // Floor 7: external content is strictly data
    bool grants_authority = false;  // Never true regardless of external payload claims
};

[[nodiscard]] Status parse_untrusted_edge_envelope(std::string_view raw_json,
                                                   const TlsHandshakeInfo& tls,
                                                   const PqTlsPolicy& policy,
                                                   const Redactor& redactor,
                                                   UntrustedEdgeEnvelope& out);

// ---- Headless Bench Worker Server ----

enum class Verdict { pass = 1, fail, busy, refused };
const char* verdict_name(Verdict v);

struct BenchConfig {
    std::string machine_name;
    WallSpec worker_wall;
    PqTlsPolicy channel_tls_policy;
    std::int64_t default_deadline_seconds = 600;
};

struct WorkDealRequest {
    std::string deal_id;
    std::string card_id;
    CallerIdentity caller;
    TlsHandshakeInfo channel_tls;
    RepoRef repo;
    std::string source_repo_dir;
    std::string mirror_path;
    std::string base_ref = "HEAD";
    std::string branch;
    std::string work_root;
    std::vector<std::string> command_argv;
    std::vector<std::string> allowed_paths;
    int required_slots = 1;
    bool exclusive = false;
    std::int64_t deadline_seconds = 0;
};

struct WorkDealResult {
    Verdict verdict = Verdict::refused;
    std::string deal_id;
    std::string head_sha;
    int exit_code = -1;
    int reserve_exit_hint = 0;
    std::vector<std::string> touched_files;
    std::vector<std::string> violated_paths;
    std::string log_tail;
    std::string reason;
};

class BenchWorker {
public:
    BenchWorker(GitEngine& git, JobManager& jobs, ReservePool& reserve, Clock& clock, AuditLog& audit,
                BenchConfig cfg, const Redactor* redactor = nullptr);

    [[nodiscard]] Status run_deal(const WorkDealRequest& req, WorkDealResult& out);

private:
    GitEngine& git_;
    JobManager& jobs_;
    ReservePool& reserve_;
    Clock& clock_;
    AuditLog& audit_;
    BenchConfig cfg_;
    Redactor owned_redactor_;
    const Redactor* redactor_;
};

// ---- Pinned Plays Runner ----

struct FleetHostRecord {
    std::string name;
    std::string ansible_host;
    std::string ansible_user;
    int ssh_port = 22;
    std::vector<std::string> groups;
    AccessDomain domain = AccessDomain::robot;
    std::string identity_key_path;
};

struct PlaySpec {
    std::string run_id;
    CallerIdentity caller;
    std::string playbook_repo_dir;
    std::string playbook_path;
    std::vector<FleetHostRecord> hosts;
    std::vector<std::pair<std::string, std::string>> extra_vars;
    std::vector<std::string> limit_hosts;
    bool check_mode = false;
    bool require_clean_git = true;
    std::string scratch_dir;
    std::int64_t deadline_seconds = 600;
};

struct PlayRunResult {
    std::string run_id;
    std::string spec_fingerprint;
    std::string state;  // "completed", "failed", "cancelled"
    bool idempotent_replay = false;
    bool check_mode = false;
    int exit_code = -1;
    std::uint64_t job_id = 0;
    std::string playbook_head_sha;
    std::string inventory_path;
    std::string log_tail;
    std::string reason;
};

class PlayRunStore {
public:
    virtual ~PlayRunStore() = default;
    virtual Status load_all(std::vector<PlayRunResult>& out) = 0;
    virtual Status upsert(const PlayRunResult& rec) = 0;
};

class MemoryPlayRunStore : public PlayRunStore {
public:
    Status load_all(std::vector<PlayRunResult>& out) override;
    Status upsert(const PlayRunResult& rec) override;

private:
    std::vector<PlayRunResult> records_;
};

struct PlaysConfig {
    std::string ansible_playbook_bin;
    std::string pinned_ssh_bin;
    WallSpec wall;
    PqSshPolicy ssh_policy;
    std::int64_t default_deadline_seconds = 600;
};

class PlaysRunner {
public:
    PlaysRunner(JobManager& jobs, GitEngine& git, Clock& clock, AuditLog& audit, PlaysConfig cfg,
                PlayRunStore* store = nullptr, const Redactor* redactor = nullptr);

    [[nodiscard]] Status load();
    [[nodiscard]] Status run(const PlaySpec& spec, PlayRunResult& out);
    [[nodiscard]] Status cancel(const std::string& run_id, PlayRunResult& out);
    [[nodiscard]] Status inspect(const std::string& run_id, PlayRunResult& out) const;

private:
    JobManager& jobs_;
    GitEngine& git_;
    Clock& clock_;
    AuditLog& audit_;
    PlaysConfig cfg_;
    MemoryPlayRunStore fallback_store_;
    PlayRunStore* store_;
    Redactor owned_redactor_;
    const Redactor* redactor_;
    std::vector<PlayRunResult> runs_;

    PlayRunResult* find_run(const std::string& run_id);
    const PlayRunResult* find_run(const std::string& run_id) const;
};

}  // namespace nexus::app::edges
