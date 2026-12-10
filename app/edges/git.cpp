#include "edges/edges.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <system_error>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::edges {

const char* access_domain_name(AccessDomain d) {
    return d == AccessDomain::mas ? "mas" : "robot";
}

const char* ai_owner_name(AiOwner owner) {
    return owner == AiOwner::glenn ? "glenn" : "patrick";
}

namespace {

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim_dot_git(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".git") == 0) {
        s.erase(s.size() - 4);
    }
    return s;
}

bool starts_with_path_dir(const std::string& path, const std::string& root) {
    if (root.empty() || !is_absolute_executable_path(path) || !is_absolute_executable_path(root)) return false;
    std::string base = root;
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    if (path == base) return true;
    return path.size() > base.size() && path.compare(0, base.size(), base) == 0 && path[base.size()] == '/';
}

bool has_dotdot_component(const std::string& p) {
    std::size_t i = 0;
    while (i <= p.size()) {
        std::size_t slash = p.find('/', i);
        if (slash == std::string::npos) slash = p.size();
        if (p.substr(i, slash - i) == "..") return true;
        if (slash == p.size()) break;
        i = slash + 1;
    }
    return false;
}

bool lookup_domain_grant(const std::vector<DomainGrant>& grants, const std::string& org, AccessDomain& out) {
    const std::string want = lower_ascii(org);
    for (const DomainGrant& g : grants) {
        if (lower_ascii(g.org) == want) {
            out = g.domain;
            return true;
        }
    }
    return false;
}

std::string strip_refs_heads(std::string branch) {
    const std::string pfx = "refs/heads/";
    if (branch.compare(0, pfx.size(), pfx) == 0) branch.erase(0, pfx.size());
    return branch;
}

bool canonicalize_push_branch(const std::string& raw, std::string& out_branch, std::string& why) {
    out_branch.clear();
    if (raw.empty()) {
        why = "empty branch name";
        return false;
    }
    if (raw[0] == '+' || raw[0] == '-' || raw[0] == '/' || raw.back() == '/') {
        why = "push refspec prefix or leading/trailing slash forbidden";
        return false;
    }
    if (raw.find(':') != std::string::npos || raw.find("..") != std::string::npos ||
        raw.find("@{") != std::string::npos || raw.find("//") != std::string::npos) {
        why = "invalid refspec syntax in branch name";
        return false;
    }
    std::string norm = strip_refs_heads(raw);
    if (norm.empty() || !is_safe_git_ref(norm) || norm == "HEAD") {
        why = "unsafe or empty branch name";
        return false;
    }
    for (const char* bad_pfx : {"refs/", "heads/", "tags/", "remotes/"}) {
        const std::string p(bad_pfx);
        if (norm.compare(0, p.size(), p) == 0) {
            why = "non-canonical ref namespace '" + norm + "' forbidden";
            return false;
        }
    }
    out_branch = std::move(norm);
    return true;
}

bool branch_is_protected(const std::string& raw_branch, const std::vector<std::string>& patterns) {
    const std::string branch = strip_refs_heads(raw_branch);
    for (const std::string& raw_pat : patterns) {
        const std::string pat = strip_refs_heads(raw_pat);
        if (pat == branch) return true;
        if (!pat.empty() && pat.back() == '*') {
            const std::string pfx = pat.substr(0, pat.size() - 1);
            if (branch.compare(0, pfx.size(), pfx) == 0) return true;
        }
    }
    return false;
}

bool is_safe_remote_url(const std::string& url) {
    if (url.empty() || url[0] == '-') return false;
    for (char ch : url) {
        const auto c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == 0x7f) return false;
    }
    if (url.find("::") != std::string::npos) return false;
    if (url.compare(0, 8, "https://") == 0) return url.size() > 8;
    if (url.compare(0, 6, "ssh://") == 0) return url.size() > 6;
    if (url.compare(0, 7, "file://") == 0) return url.size() > 7;
    if (url[0] == '/') return url.size() > 1;
    if (url.find("://") != std::string::npos) return false;
    // SCP-style SSH URL: [user@]host:path (no leading '-', no '/', no '::').
    const std::size_t colon = url.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= url.size()) return false;
    const std::size_t slash = url.find('/');
    if (slash != std::string::npos && slash < colon) return false;
    return true;
}

bool is_ssh_remote_url(const std::string& url) {
    if (url.empty()) return false;
    if (url.compare(0, 6, "ssh://") == 0) return true;
    if (url.compare(0, 7, "http://") == 0 || url.compare(0, 8, "https://") == 0 ||
        url.compare(0, 7, "file://") == 0 || url[0] == '/') {
        return false;
    }
    // SCP-style git@host:org/repo.git
    return url.find(':') != std::string::npos;
}

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> lines;
    std::istringstream iss(s);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(std::move(line));
    }
    return lines;
}

bool valid_host_name(const std::string& h) {
    if (h.empty() || h.size() > 253 || h.front() == '.' || h.back() == '.' || h.front() == '-') return false;
    for (char ch : h) {
        const auto c = static_cast<unsigned char>(ch);
        if (!(std::islower(c) || std::isdigit(c) || c == '.' || c == '-')) return false;
    }
    return h.find("..") == std::string::npos;
}

// Splits https://[user@]host[:port]/path, ssh://[user@]host[:port]/path and scp-style [user@]host:path into a
// lower-cased host and the path after it. The host is what follows the last '@' of the authority, so
// https://github.com@evil.example/... names evil.example, as git and ssh read it.
bool split_remote_url(const std::string& url, std::string& host, std::string& path) {
    host.clear();
    path.clear();
    std::string authority;
    if (url.compare(0, 8, "https://") == 0 || url.compare(0, 6, "ssh://") == 0) {
        const std::size_t scheme_end = url.find("://") + 3;
        const std::size_t slash = url.find('/', scheme_end);
        if (slash == std::string::npos) return false;
        authority = url.substr(scheme_end, slash - scheme_end);
        path = url.substr(slash + 1);
        const std::size_t at = authority.rfind('@');
        if (at != std::string::npos) authority.erase(0, at + 1);
        const std::size_t colon = authority.find(':');
        if (colon != std::string::npos) {
            const std::string port = authority.substr(colon + 1);
            if (port.empty() || port.size() > 5 ||
                !std::all_of(port.begin(), port.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
                return false;
            }
            authority.erase(colon);
        }
    } else {
        if (url.empty() || url[0] == '/' || url.find("://") != std::string::npos) return false;
        const std::size_t colon = url.find(':');
        if (colon == std::string::npos) return false;
        authority = url.substr(0, colon);
        if (authority.find('/') != std::string::npos) return false;
        path = url.substr(colon + 1);
        const std::size_t at = authority.rfind('@');
        if (at != std::string::npos) authority.erase(0, at + 1);
    }
    host = lower_ascii(authority);
    return valid_host_name(host);
}

bool same_repo(const RepoRef& a, const RepoRef& b) {
    return lower_ascii(a.org) == lower_ascii(b.org) && lower_ascii(a.name) == lower_ascii(b.name);
}

// A per-push GIT_DIR the engine owns: HEAD, refs/ and objects/ only, borrowing the workspace's object store through
// objects/info/alternates. Every command that decides or performs a push runs here, so nothing else in the
// workspace's .git can steer it: not config (url.*.insteadOf, url.*.pushInsteadOf, remote.<url>.*, includes),
// not refs/replace, info/grafts or shallow. Objects are content-addressed, so borrowing them cannot change what a
// SHA names. HEAD is the pinned commit, so a guard hook that reads HEAD sees what is pushed.
class ScratchGitDir {
public:
    ScratchGitDir() = default;
    ScratchGitDir(const ScratchGitDir&) = delete;
    ScratchGitDir& operator=(const ScratchGitDir&) = delete;
    ~ScratchGitDir() {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    Status create(const std::string& borrowed_objects_dir, const std::string& head_sha) {
        namespace fs = std::filesystem;
        if (!is_absolute_executable_path(borrowed_objects_dir) || has_dotdot_component(borrowed_objects_dir) ||
            borrowed_objects_dir.find_first_of("\r\n") != std::string::npos) {
            return Status{Code::invalid, 0, "git push: workspace object store path is not clean and absolute"};
        }
        std::error_code ec;
        if (!fs::is_directory(borrowed_objects_dir, ec)) {
            return Status{Code::not_found, 0, "git push: workspace object store missing: " + borrowed_objects_dir};
        }
        const fs::path tmp = fs::temp_directory_path(ec);
        if (ec) return Status{Code::os, ec.value(), "git push: no temp directory for scratch GIT_DIR"};
        std::random_device rd;
        for (int attempt = 0; attempt < 8 && path_.empty(); ++attempt) {
            std::ostringstream name;
            name << "nexus-git-push-" << std::hex << rd() << rd();
            const fs::path cand = tmp / name.str();
            if (fs::create_directory(cand, ec) && !ec) path_ = cand.lexically_normal().string();
        }
        if (path_.empty()) return Status{Code::os, ec.value(), "git push: cannot create scratch GIT_DIR"};
        fs::permissions(path_, fs::perms::owner_all, fs::perm_options::replace, ec);
        fs::create_directories(path_ + "/objects/info", ec);
        if (!ec) fs::create_directories(path_ + "/refs/heads", ec);
        if (ec) return Status{Code::os, ec.value(), "git push: cannot populate scratch GIT_DIR"};
        {
            std::ofstream head(path_ + "/HEAD", std::ios::binary | std::ios::trunc);
            head << (head_sha.empty() ? std::string("ref: refs/heads/nexus-push") : head_sha) << "\n";
            if (!head) return Status{Code::os, 0, "git push: cannot write scratch HEAD"};
        }
        {
            std::ofstream alt(path_ + "/objects/info/alternates", std::ios::binary | std::ios::trunc);
            alt << borrowed_objects_dir << "\n";
            if (!alt) return Status{Code::os, 0, "git push: cannot write scratch alternates"};
        }
        return Status{};
    }

    const std::string& path() const { return path_; }

    // Leading arguments for every git command run in the scratch GIT_DIR. Commit-graphs and bitmaps in the borrowed
    // object store are workspace-written caches, so walks re-read the commits themselves.
    std::vector<std::string> git_args() const {
        return {"--git-dir=" + path_, "-c", "protocol.ext.allow=never", "-c", "core.commitGraph=false",
                "-c", "pack.useBitmaps=false"};
    }

private:
    std::string path_;
};

#if !defined(_WIN32)
Status check_push_guard_dir(const std::string& guard_dir, std::string& out_hooks_dir) {
    if (!is_absolute_executable_path(guard_dir) || has_dotdot_component(guard_dir)) {
        return Status{Code::invalid, 0, "push_guard: guard dir must be a clean absolute path"};
    }
    const std::string hooks = guard_dir + "/git-hooks";
    const uid_t me = ::getuid();
    for (const std::string& p : {guard_dir, hooks}) {
        struct stat st {};
        if (::stat(p.c_str(), &st) != 0) {
            return Status{Code::not_found, errno, "push_guard: missing " + p};
        }
        if (!S_ISDIR(st.st_mode) || st.st_uid != me || (st.st_mode & 0022) != 0) {
            return Status{Code::invalid, 0, "push_guard: " + p + " must be a user-owned dir not writable by group/other"};
        }
    }
    out_hooks_dir = hooks;
    return Status{};
}
#else
Status check_push_guard_dir(const std::string& guard_dir, std::string& out_hooks_dir) {
    out_hooks_dir = guard_dir + "/git-hooks";
    return Status{};
}
#endif

}  // namespace

GitEngine::GitEngine(JobManager& jobs, Clock& clock, AuditLog& audit, GitPolicy policy, const Redactor* redactor)
    : jobs_(jobs), clock_(clock), audit_(audit), policy_(std::move(policy)),
      redactor_(redactor != nullptr ? redactor : &owned_redactor_) {}

Status GitEngine::parse_repo(const std::string& remote_url, RepoRef& out) const {
    out = RepoRef{};
    if (remote_url.empty()) return Status{Code::invalid, 0, "git parse_repo: empty URL"};
    for (const auto& entry : policy_.local_repo_grants) {
        if (entry.first == remote_url && entry.second.valid()) {
            out = entry.second;
            return Status{};
        }
    }
    std::string host;
    std::string path_part;
    if (!split_remote_url(remote_url, host, path_part)) {
        return Status{Code::invalid, 0, "git parse_repo: ungranted or unrecognized repository URL"};
    }
    bool host_allowed = false;
    for (const std::string& allowed : policy_.allowed_hosts) {
        if (lower_ascii(allowed) == host) host_allowed = true;
    }
    if (!host_allowed) {
        return Status{Code::invalid, 0, "git parse_repo: host '" + host + "' is not in allowed_hosts"};
    }
    path_part = trim_dot_git(path_part);
    const std::size_t sep = path_part.find('/');
    if (sep == std::string::npos || path_part.find('/', sep + 1) != std::string::npos) {
        return Status{Code::invalid, 0, "git parse_repo: expected <org>/<repo>"};
    }
    out.org = path_part.substr(0, sep);
    out.name = path_part.substr(sep + 1);
    if (!out.valid() || has_dotdot_component(out.org) || has_dotdot_component(out.name)) {
        out = RepoRef{};
        return Status{Code::invalid, 0, "git parse_repo: invalid <org>/<repo>"};
    }
    return Status{};
}

namespace {

// The repository remote_url names (a parsed URL, or a local path granted in local_repo_grants) is the one whose
// domain is authorised, because it is where the bytes go. A caller-supplied repo must name that same repository.
Status resolve_target_repo(const GitEngine& engine, AuditLog& audit, const std::string& principal,
                           const std::string& op, const std::string& remote_url, const RepoRef& claimed,
                           RepoRef& out) {
    out = RepoRef{};
    RepoRef url_repo;
    Status ps = engine.parse_repo(remote_url, url_repo);
    if (!ps.ok()) {
        (void)audit.record(AuditKind::capability_refused, principal, "git:" + op + ":remote_url", "refused",
                           "remote_url names no granted <org>/<repo>");
        return Status{Code::invalid, 0, "git " + op + ": remote_url names no granted <org>/<repo>: " + ps.what};
    }
    if (claimed.valid() && !same_repo(claimed, url_repo)) {
        (void)audit.record(AuditKind::capability_refused, principal, "git:" + op + ":remote_url", "refused",
                           "repo " + claimed.org + "/" + claimed.name + " != remote_url repo " + url_repo.org + "/" +
                               url_repo.name);
        return Status{Code::invalid, 0,
                      "git " + op + ": repo " + claimed.org + "/" + claimed.name +
                          " does not match remote_url repo " + url_repo.org + "/" + url_repo.name};
    }
    out = std::move(url_repo);
    return Status{};
}

}  // namespace

Status GitEngine::authorize_domain(const CallerIdentity& caller, const RepoRef& repo,
                                   const std::string& requested_mirror_path, DomainDecision& out) const {
    out = DomainDecision{};
    if (caller.principal.empty()) {
        return Status{Code::invalid, 0, "git domain: caller principal is required"};
    }
    AccessDomain repo_dom = AccessDomain::robot;
    if (!lookup_domain_grant(policy_.domain_grants, repo.org, repo_dom)) {
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:domain:" + repo.org, "refused",
                      "ungranted org");
        return Status{Code::invalid, 0, "git domain: org '" + repo.org + "' is not granted"};
    }
    if (repo_dom == AccessDomain::mas) {
        if (caller.owner != AiOwner::glenn) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:domain:" + repo.org, "refused",
                          "non-glenn owner denied mas access");
            return Status{Code::invalid, 0, "git domain: robot/patrick owner cannot read mas-bandwidth"};
        }
        if (!caller.workspace_org.empty()) {
            AccessDomain ws_dom = AccessDomain::robot;
            if (!lookup_domain_grant(policy_.domain_grants, caller.workspace_org, ws_dom) ||
                ws_dom != AccessDomain::mas) {
                (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:domain:" + repo.org, "refused",
                              "robot/unknown workspace denied mas access");
                return Status{Code::invalid, 0, "git domain: robot workspace cannot cross into mas-bandwidth"};
            }
        }
    }

    const MirrorDomainConfig* domain_mirror = nullptr;
    for (const MirrorDomainConfig& mc : policy_.mirrors) {
        if (mc.domain == repo_dom) {
            domain_mirror = &mc;
            break;
        }
    }

    if (!requested_mirror_path.empty()) {
        if (has_dotdot_component(requested_mirror_path) || !is_absolute_executable_path(requested_mirror_path)) {
            return Status{Code::invalid, 0, "git mirror: requested mirror path must be clean and absolute"};
        }
        for (const MirrorDomainConfig& mc : policy_.mirrors) {
            if (mc.domain != repo_dom && starts_with_path_dir(requested_mirror_path, mc.mirror_root)) {
                (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:mirror", "refused",
                              "cross-domain mirror " + std::string(access_domain_name(mc.domain)));
                return Status{Code::invalid, 0, "git mirror: cross-domain mirror cache refused"};
            }
        }
        if (domain_mirror != nullptr && !domain_mirror->mirror_root.empty() &&
            !starts_with_path_dir(requested_mirror_path, domain_mirror->mirror_root)) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:mirror", "refused",
                          "mirror outside domain root");
            return Status{Code::invalid, 0, "git mirror: cache path outside authorized domain mirror root"};
        }
    }

    out.repo_domain = repo_dom;
    if (domain_mirror != nullptr) {
        out.cache_user = domain_mirror->cache_user;
        out.mirror_root = domain_mirror->mirror_root;
    }

    std::string prefix = caller.ssh_key_prefix.empty() ? caller.principal : caller.ssh_key_prefix;
    for (char& c : prefix) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const std::string key_name =
        repo_dom == AccessDomain::mas ? ("ID_" + prefix + "_MAS") : ("ID_" + prefix);
    out.key_names.push_back(key_name);
    if (!policy_.ssh_keys_dir.empty()) {
        out.identity_key_path = policy_.ssh_keys_dir + "/" + key_name;
    }
    return Status{};
}

Status GitEngine::prepare_env(const CallerIdentity& caller, const DomainDecision* decision,
                              const std::string& remote_url, bool with_push_guard,
                              std::vector<std::string>& out_env,
                              std::vector<std::string>& extra_ro_paths) const {
    out_env.clear();
    out_env.push_back("PATH=/usr/bin:/bin");
    out_env.push_back("GIT_TERMINAL_PROMPT=0");
    out_env.push_back("GIT_CONFIG_NOSYSTEM=1");
    if (!policy_.git_home_dir.empty()) {
        out_env.push_back("HOME=" + policy_.git_home_dir);
    }

    if (is_ssh_remote_url(remote_url)) {
        const std::string key_path = decision != nullptr ? decision->identity_key_path : std::string{};
        std::string ssh_cmd;
        Status ss = build_git_ssh_command(policy_.pinned_ssh_path, policy_.ssh_policy, key_path, ssh_cmd);
        if (!ss.ok()) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:pq-ssh", "refused", ss.what);
            return ss;
        }
        out_env.push_back("GIT_SSH_COMMAND=" + ssh_cmd);
    }

    if (with_push_guard && policy_.push_guard.enabled && !policy_.push_guard.push_guard_dir.empty()) {
        std::string hooks;
        Status gs = check_push_guard_dir(policy_.push_guard.push_guard_dir, hooks);
        if (!gs.ok()) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push-guard", "refused", gs.what);
            return gs;
        }
        out_env.push_back("GIT_CONFIG_COUNT=1");
        out_env.push_back("GIT_CONFIG_KEY_0=core.hooksPath");
        out_env.push_back("GIT_CONFIG_VALUE_0=" + hooks);
        extra_ro_paths.push_back(policy_.push_guard.push_guard_dir);
    }
    return Status{};
}

Status GitEngine::run_git(const CallerIdentity& caller, const std::string& op_name, const std::string& work_dir,
                          const std::vector<std::string>& git_args, const std::vector<std::string>& extra_rw,
                          const std::vector<std::string>& extra_ro, const DomainDecision* decision,
                          const std::string& remote_url, bool with_push_guard, CommandResult& out) {
    if (!is_absolute_executable_path(policy_.pinned_git_path)) {
        return Status{Code::invalid, 0, "git: pinned_git_path must be an exact absolute path"};
    }
    WallSpec wall = policy_.wall;
    for (const std::string& p : extra_rw) wall.rw_paths.push_back(p);
    std::vector<std::string> ro_with_guard = extra_ro;
    std::vector<std::string> env;
    Status es = prepare_env(caller, decision, remote_url, with_push_guard, env, ro_with_guard);
    if (!es.ok()) return es;
    for (const std::string& p : ro_with_guard) wall.ro_paths.push_back(p);

    std::vector<std::string> argv;
    argv.push_back(policy_.pinned_git_path);
    for (const std::string& a : git_args) argv.push_back(a);

    Status rs = run_walled_command(jobs_, clock_, caller.principal, "git-" + op_name, caller.session_id,
                                   argv, work_dir, wall, env, policy_.default_deadline_seconds, redactor_, out);
    if (!rs.ok()) return rs;
    if (out.timed_out || out.signaled || out.exit_code != 0) {
        return Status{Code::os, out.exit_code, "git " + op_name + " failed: " + out.output};
    }
    return Status{};
}

Status GitEngine::clone(const CallerIdentity& caller, const CloneRequest& req, CloneResult& out) {
    out = CloneResult{};
    if (!is_absolute_executable_path(req.dest_dir) || !is_safe_remote_url(req.remote_url)) {
        return Status{Code::invalid, 0, "git clone: valid remote_url and absolute dest_dir are required"};
    }
    RepoRef repo;
    Status rr = resolve_target_repo(*this, audit_, caller.principal, "clone", req.remote_url, req.repo, repo);
    if (!rr.ok()) return rr;
    DomainDecision dec;
    Status ds = authorize_domain(caller, repo, req.mirror_reference_path, dec);
    if (!ds.ok()) return ds;

    std::vector<std::string> args = {"clone", "--quiet"};
    std::vector<std::string> ro;
    if (!req.mirror_reference_path.empty()) {
        args.push_back("--reference-if-able");
        args.push_back(req.mirror_reference_path);
        ro.push_back(req.mirror_reference_path);
    }
    if (!req.bundle_uri.empty()) {
        args.push_back("--bundle-uri=" + req.bundle_uri);
    }
    if (!req.branch.empty()) {
        if (!is_safe_git_ref(req.branch)) return Status{Code::invalid, 0, "git clone: unsafe branch"};
        args.push_back("--branch");
        args.push_back(req.branch);
    }
    args.push_back("--");
    args.push_back(req.remote_url);
    args.push_back(req.dest_dir);

    CommandResult cr;
    Status rs = run_git(caller, "clone", {}, args, {req.dest_dir}, ro, &dec, req.remote_url, false, cr);
    (void)audit_.record(AuditKind::job_spawn, caller.principal, "edge:git:clone:" + repo.org + "/" + repo.name,
                  rs.ok() ? "ok" : "failed",
                  "domain=" + std::string(access_domain_name(dec.repo_domain)) +
                  ",owner=" + ai_owner_name(caller.owner) +
                  ",keys=" + (dec.key_names.empty() ? "none" : dec.key_names[0]) +
                  (dec.cache_user.empty() ? "" : ",cache_user=" + dec.cache_user));
    if (!rs.ok()) return rs;

    out.domain = std::move(dec);
    out.output = std::move(cr.output);
    return head_sha(caller, req.dest_dir, out.head_sha);
}

Status GitEngine::workspace_objects_dir(const CallerIdentity& caller, const std::string& repo_dir,
                                        std::string& out_dir) {
    out_dir.clear();
    CommandResult cr;
    Status cs = run_git(caller, "objects-dir", repo_dir,
                        {"-C", repo_dir, "rev-parse", "--path-format=absolute", "--git-common-dir"}, {}, {repo_dir},
                        nullptr, {}, false, cr);
    if (!cs.ok()) return cs;
    const auto lines = split_lines(cr.output);
    if (lines.empty()) return Status{Code::invalid, 0, "git: cannot locate the workspace's git dir"};
    out_dir = lines.back() + "/objects";
    return Status{};
}

Status GitEngine::fetch(const CallerIdentity& caller, const FetchRequest& req) {
    if (req.remote.empty() || !is_safe_git_ref(req.remote) || req.remote.find_first_of("/*?[\\") != std::string::npos) {
        return Status{Code::invalid, 0, "git fetch: unsafe remote name"};
    }
    std::string branch;
    if (!req.branch.empty()) {
        std::string why;
        if (!canonicalize_push_branch(req.branch, branch, why) ||
            branch.find_first_of("*?[\\") != std::string::npos) {
            return Status{Code::invalid, 0, "git fetch: unsafe branch: " + (why.empty() ? req.branch : why)};
        }
    }
    if (!is_safe_remote_url(req.remote_url)) return Status{Code::invalid, 0, "git fetch: invalid or missing remote_url"};
    RepoRef repo;
    Status rr = resolve_target_repo(*this, audit_, caller.principal, "fetch", req.remote_url, req.repo, repo);
    if (!rr.ok()) return rr;
    DomainDecision dec;
    Status ds = authorize_domain(caller, repo, {}, dec);
    if (!ds.ok()) return ds;

    // 1. The network fetch runs in a scratch GIT_DIR (see ScratchGitDir) against the explicit URL, so no workspace
    //    config (remote.<name>.url, url.*.insteadOf, uploadpack) can redirect it. New objects land in the scratch.
    std::string objects_dir;
    Status os = workspace_objects_dir(caller, req.repo_dir, objects_dir);
    if (!os.ok()) return os;
    ScratchGitDir scratch;
    Status ss = scratch.create(objects_dir, {});
    if (!ss.ok()) return ss;
    const std::string track = "refs/remotes/" + req.remote + "/";
    const std::string net_spec =
        branch.empty() ? ("+refs/heads/*:" + track + "*") : ("+refs/heads/" + branch + ":" + track + branch);
    std::vector<std::string> net_args = scratch.git_args();
    for (const char* a : {"fetch", "--quiet", "--no-tags", "--no-write-fetch-head", "--"}) net_args.push_back(a);
    net_args.push_back(req.remote_url);
    net_args.push_back(net_spec);
    CommandResult net_cr;
    Status ns = run_git(caller, "fetch", scratch.path(), net_args, {scratch.path()}, {req.repo_dir}, &dec,
                        req.remote_url, false, net_cr);
    (void)audit_.record(AuditKind::job_spawn, caller.principal, "edge:git:fetch:" + repo.org + "/" + repo.name,
                        ns.ok() ? "ok" : "failed", "remote=" + req.remote + (branch.empty() ? "" : ",branch=" + branch));
    if (!ns.ok()) return ns;

    // 2. The workspace takes the result from the scratch by path: local transport only, no domain key, no SSH.
    const std::string local_spec = branch.empty() ? ("+" + track + "*:" + track + "*") : ("+" + track + branch + ":" + track + branch);
    std::vector<std::string> ws_args = {"-C", req.repo_dir};
    for (const char* proto : {"protocol.allow=never", "protocol.file.allow=always", "protocol.ext.allow=never",
                              "protocol.ssh.allow=never", "protocol.git.allow=never", "protocol.http.allow=never",
                              "protocol.https.allow=never"}) {
        ws_args.push_back("-c");
        ws_args.push_back(proto);
    }
    for (const char* a : {"fetch", "--quiet", "--no-tags", "--no-prune", "--"}) ws_args.push_back(a);
    ws_args.push_back(scratch.path());
    ws_args.push_back(local_spec);
    CommandResult ws_cr;
    return run_git(caller, "fetch-local", req.repo_dir, ws_args, {req.repo_dir}, {scratch.path()}, nullptr, {}, false,
                   ws_cr);
}

Status GitEngine::checkout_branch(const CallerIdentity& caller, const std::string& repo_dir,
                                  const std::string& branch, const std::string& start_point, bool create) {
    if (!is_safe_git_ref(branch) || (!start_point.empty() && !is_safe_git_ref(start_point))) {
        return Status{Code::invalid, 0, "git checkout: unsafe ref"};
    }
    std::vector<std::string> args = {"-C", repo_dir, "checkout", "--quiet"};
    if (create) args.push_back("-B");
    args.push_back(branch);
    if (!start_point.empty()) args.push_back(start_point);
    CommandResult cr;
    return run_git(caller, "checkout", repo_dir, args, {repo_dir}, {}, nullptr, {}, false, cr);
}

Status GitEngine::create_worktree(const CallerIdentity& caller, const std::string& repo_dir,
                                  const std::string& worktree_dir, const std::string& branch,
                                  const std::string& base_ref, const std::string& ro_mirror) {
    if (!is_absolute_executable_path(worktree_dir) || !is_safe_git_ref(branch) || !is_safe_git_ref(base_ref)) {
        return Status{Code::invalid, 0, "git worktree add: invalid worktree_dir or ref"};
    }
    std::vector<std::string> args = {"-C", repo_dir, "worktree", "add", "--quiet", "-B", branch, worktree_dir, base_ref};
    std::vector<std::string> ro;
    if (!ro_mirror.empty()) ro.push_back(ro_mirror);
    CommandResult cr;
    return run_git(caller, "worktree-add", {}, args, {repo_dir, worktree_dir}, ro, nullptr, {}, false, cr);
}

Status GitEngine::remove_worktree(const CallerIdentity& caller, const std::string& repo_dir,
                                  const std::string& worktree_dir) {
    CommandResult cr;
    return run_git(caller, "worktree-rm", {}, {"-C", repo_dir, "worktree", "remove", "--force", worktree_dir},
                   {repo_dir, worktree_dir}, {}, nullptr, {}, false, cr);
}

Status GitEngine::merge(const CallerIdentity& caller, const std::string& repo_dir, const std::string& source_ref,
                        bool ff_only) {
    if (!is_safe_git_ref(source_ref)) return Status{Code::invalid, 0, "git merge: unsafe source_ref"};
    std::vector<std::string> args = {"-C", repo_dir, "merge", "--quiet", "--no-edit"};
    if (ff_only) args.push_back("--ff-only");
    args.push_back(source_ref);
    CommandResult cr;
    return run_git(caller, "merge", repo_dir, args, {repo_dir}, {}, nullptr, {}, false, cr);
}

Status GitEngine::list_remote_heads(const CallerIdentity& caller, const PushRequest& req,
                                    const DomainDecision& dec, const std::string& scratch_git_dir,
                                    std::vector<std::pair<std::string, std::string>>& out_sha_ref) {
    out_sha_ref.clear();
    // Ask the remote itself (never local refs/remotes/*), from the scratch GIT_DIR, so no workspace config can
    // rewrite the URL that is listed.
    std::vector<std::string> args = {"--git-dir=" + scratch_git_dir, "-c", "protocol.ext.allow=never",
                                     "ls-remote", "--heads", "--", req.remote_url};
    CommandResult cr;
    Status st = run_git(caller, "push-guard-ls-remote", scratch_git_dir, args, {}, {scratch_git_dir}, &dec,
                        req.remote_url, false, cr);
    if (!st.ok()) return st;
    for (const std::string& line : split_lines(cr.output)) {
        const std::size_t sep = line.find_first_of("\t ");
        if (sep == std::string::npos) continue;
        const std::string sha = line.substr(0, sep);
        std::string ref = line.substr(sep + 1);
        while (!ref.empty() && (ref[0] == '\t' || ref[0] == ' ')) ref.erase(0, 1);
        if (is_hex40(sha) && !ref.empty()) out_sha_ref.emplace_back(sha, std::move(ref));
    }
    return Status{};
}

Status GitEngine::verify_push_guard_commits(const CallerIdentity& caller, const std::string& scratch_git_dir,
                                            const std::string& pinned_sha,
                                            const std::vector<std::pair<std::string, std::string>>& remote_heads) {
    if (policy_.push_guard.guarded_author_emails.empty()) return Status{};
    const std::vector<std::string> scratch = {"--git-dir=" + scratch_git_dir, "-c", "core.commitGraph=false"};
    const std::vector<std::string> ro = {scratch_git_dir};

    std::vector<std::string> local_remote_shas;
    if (!remote_heads.empty()) {
        std::vector<std::string> rv_args = scratch;
        for (const char* a : {"rev-list", "--no-walk", "--ignore-missing"}) rv_args.push_back(a);
        for (const auto& sr : remote_heads) rv_args.push_back(sr.first);
        CommandResult rv_cr;
        Status rv_st = run_git(caller, "push-guard-filter-remote", scratch_git_dir, rv_args, {}, ro, nullptr, {},
                               false, rv_cr);
        if (!rv_st.ok()) return rv_st;
        for (const std::string& line : split_lines(rv_cr.output)) {
            if (is_hex40(line)) local_remote_shas.push_back(line);
        }
    }

    std::vector<std::string> args = scratch;
    for (const char* a : {"log", "--format=%H|%ae|%ce"}) args.push_back(a);
    args.push_back(pinned_sha);
    if (!local_remote_shas.empty()) {
        args.push_back("--not");
        for (const std::string& sha : local_remote_shas) args.push_back(sha);
    }
    CommandResult cr;
    Status rs = run_git(caller, "push-guard-inspect", scratch_git_dir, args, {}, ro, nullptr, {}, false, cr);
    if (!rs.ok()) return rs;

    for (const std::string& line : split_lines(cr.output)) {
        const std::size_t p1 = line.find('|');
        const std::size_t p2 = p1 == std::string::npos ? std::string::npos : line.find('|', p1 + 1);
        if (p1 == std::string::npos || p2 == std::string::npos) continue;
        const std::string sha = line.substr(0, p1);
        const std::string ae = lower_ascii(line.substr(p1 + 1, p2 - p1 - 1));
        const std::string ce = lower_ascii(line.substr(p2 + 1));
        for (const std::string& guarded_raw : policy_.push_guard.guarded_author_emails) {
            const std::string guarded = lower_ascii(guarded_raw);
            if (ae == guarded || ce == guarded) {
                (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push-guard:" + sha, "refused",
                              "guarded email " + guarded);
                return Status{Code::invalid, 0,
                              "push_guard: refusing commit " + sha + " authored/committed as guarded address"};
            }
        }
    }
    return Status{};
}

Status GitEngine::push(const CallerIdentity& caller, const PushRequest& req, PushResult& out) {
    out = PushResult{};
    if (!req.remote.empty() && (!is_safe_git_ref(req.remote) || req.remote[0] == '-')) {
        return Status{Code::invalid, 0, "git push: invalid remote"};
    }
    if (!is_safe_remote_url(req.remote_url)) {
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push:remote_url", "refused",
                            "invalid or missing remote_url");
        return Status{Code::invalid, 0, "git push: invalid or missing remote_url"};
    }
    std::string canonical_branch;
    std::string branch_why;
    if (!canonicalize_push_branch(req.branch, canonical_branch, branch_why)) {
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push:" + req.branch, "refused",
                            branch_why);
        return Status{Code::invalid, 0, "push_guard: " + branch_why};
    }

    // The domain is authorised on the repository remote_url names, which is where the push goes; a caller-supplied
    // repo must be that same repository.
    RepoRef repo;
    Status rr = resolve_target_repo(*this, audit_, caller.principal, "push", req.remote_url, req.repo, repo);
    if (!rr.ok()) return rr;
    DomainDecision dec;
    Status ds = authorize_domain(caller, repo, {}, dec);
    if (!ds.ok()) return ds;

    // Resolve HEAD to an immutable 40-hex commit SHA BEFORE inspection so a concurrent ref move
    // cannot swap the pushed commit between verify_push_guard_commits() and git push (no TOCTOU).
    std::string pinned_sha;
    if (!req.delete_branch) {
        Status hs = head_sha(caller, req.repo_dir, pinned_sha);
        if (!hs.ok()) return hs;
    }

    if (policy_.push_guard.enabled) {
        if (req.delete_branch && !policy_.push_guard.allow_branch_delete) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push:" + canonical_branch,
                                "refused", "branch delete forbidden");
            return Status{Code::invalid, 0, "push_guard: branch deletion is forbidden"};
        }
        if (req.force && !policy_.push_guard.allow_force_push) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push:" + canonical_branch,
                                "refused", "force push forbidden");
            return Status{Code::invalid, 0, "push_guard: force push is forbidden"};
        }
        if (branch_is_protected(canonical_branch, policy_.push_guard.protected_branches)) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push:" + canonical_branch,
                                "refused", "protected branch");
            return Status{Code::invalid, 0,
                          "push_guard: direct push to protected branch '" + canonical_branch + "' refused"};
        }
    }

    // Everything from here runs in a scratch GIT_DIR that borrows only the workspace's objects (see ScratchGitDir).
    std::string objects_dir;
    Status od = workspace_objects_dir(caller, req.repo_dir, objects_dir);
    if (!od.ok()) return od;
    ScratchGitDir scratch;
    Status ss = scratch.create(objects_dir, pinned_sha);
    if (!ss.ok()) return ss;

    const bool guard_commits = policy_.push_guard.enabled && !req.delete_branch &&
                               !policy_.push_guard.guarded_author_emails.empty();
    std::vector<std::pair<std::string, std::string>> remote_heads;
    if (guard_commits || req.force) {
        Status ls = list_remote_heads(caller, req, dec, scratch.path(), remote_heads);
        if (!ls.ok()) return ls;
    }
    if (guard_commits) {
        Status cs = verify_push_guard_commits(caller, scratch.path(), pinned_sha, remote_heads);
        if (!cs.ok()) return cs;
    }

    const std::string dst_ref = "refs/heads/" + canonical_branch;
    std::vector<std::string> args = scratch.git_args();
    args.push_back("push");
    if (req.force) {
        // A push to a URL has no remote-tracking ref, so the lease must be explicit: the branch must still be at the
        // SHA ls-remote reported (the state the guard checked), or absent if it was absent.
        std::string expected;
        for (const auto& sr : remote_heads) {
            if (sr.second == dst_ref) expected = sr.first;
        }
        args.push_back("--force-with-lease=" + dst_ref + ":" + expected);
    }
    args.push_back("--");
    args.push_back(req.remote_url);
    args.push_back(req.delete_branch ? (":" + dst_ref) : (pinned_sha + ":" + dst_ref));

    CommandResult cr;
    Status rs = run_git(caller, "push", scratch.path(), args, {}, {scratch.path(), req.repo_dir}, &dec,
                        req.remote_url, true, cr);
    (void)audit_.record(AuditKind::job_spawn, caller.principal, "edge:git:push:" + repo.org + "/" + repo.name,
                  rs.ok() ? "ok" : "failed", "branch=" + canonical_branch);
    if (!rs.ok()) return rs;

    out.domain = std::move(dec);
    out.output = std::move(cr.output);
    out.head_sha = pinned_sha;
    return Status{};
}

Status GitEngine::head_sha(const CallerIdentity& caller, const std::string& repo_dir, std::string& out_sha40) {
    out_sha40.clear();
    CommandResult cr;
    Status rs = run_git(caller, "rev-parse", repo_dir, {"-C", repo_dir, "rev-parse", "HEAD"}, {}, {repo_dir}, nullptr,
                        {}, false, cr);
    if (!rs.ok()) return rs;
    const auto lines = split_lines(cr.output);
    if (lines.empty() || !is_hex40(lines.back())) {
        return Status{Code::invalid, 0, "git head_sha: expected 40-hex commit SHA"};
    }
    out_sha40 = lines.back();
    return Status{};
}

Status GitEngine::diff_names(const CallerIdentity& caller, const std::string& repo_dir, const std::string& base_ref,
                             const std::string& head_ref, std::vector<std::string>& out_files) {
    out_files.clear();
    if (!is_safe_git_ref(base_ref) || !is_safe_git_ref(head_ref)) {
        return Status{Code::invalid, 0, "git diff_names: unsafe ref"};
    }
    CommandResult cr;
    Status rs = run_git(caller, "diff-names", repo_dir,
                        {"-C", repo_dir, "diff", "--name-only", base_ref + ".." + head_ref}, {}, {repo_dir}, nullptr,
                        {}, false, cr);
    if (!rs.ok()) return rs;
    out_files = split_lines(cr.output);
    return Status{};
}

Status GitEngine::dirty_files(const CallerIdentity& caller, const std::string& repo_dir,
                              std::vector<std::string>& out_files) {
    out_files.clear();
    CommandResult cr;
    Status rs = run_git(caller, "status-porcelain", repo_dir,
                        {"-C", repo_dir, "status", "--porcelain", "--untracked-files=all"}, {}, {repo_dir}, nullptr,
                        {}, false, cr);
    if (!rs.ok()) return rs;
    for (const std::string& line : split_lines(cr.output)) {
        if (line.size() > 3) {
            std::string p = line.substr(3);
            const std::size_t arrow = p.find(" -> ");
            if (arrow != std::string::npos) p = p.substr(arrow + 4);
            if (!p.empty()) out_files.push_back(std::move(p));
        }
    }
    return Status{};
}

}  // namespace nexus::app::edges
