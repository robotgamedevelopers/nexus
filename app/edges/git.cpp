#include "edges/edges.h"
#include "edges/commit_identity.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <system_error>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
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

// A GIT_DIR the engine owns, in a fresh 0700 temp directory no AI's wall reaches: HEAD, refs/ and objects/ only, no
// config, so nothing in a workspace's .git can steer the commands run in it (url.*.insteadOf, pushInsteadOf,
// remote.<url>.*, includes, refs/replace, info/grafts, shallow). borrow() adds one alternate object store.
//
// push() borrows only a copy of the remote fetched fresh into the scratch, never the workspace: git does not re-hash the objects a walk
// or pack-objects reads, so a store the AI can write could show the guard one commit and the push another.
// fetch() borrows the workspace, which is safe there: it decides nothing, and writes only the caller's own refs.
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

    Status create(const std::string& head_sha) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path tmp = fs::temp_directory_path(ec);
        if (ec) return Status{Code::os, ec.value(), "git: no temp directory for scratch GIT_DIR"};
        std::random_device rd;
        for (int attempt = 0; attempt < 8 && path_.empty(); ++attempt) {
            std::ostringstream name;
            name << "nexus-git-push-" << std::hex << rd() << rd();
            const fs::path cand = tmp / name.str();
            if (fs::create_directory(cand, ec) && !ec) path_ = cand.lexically_normal().string();
        }
        if (path_.empty()) return Status{Code::os, ec.value(), "git: cannot create scratch GIT_DIR"};
        fs::permissions(path_, fs::perms::owner_all, fs::perm_options::replace, ec);
        fs::create_directories(path_ + "/objects/info", ec);
        if (!ec) fs::create_directories(path_ + "/objects/pack", ec);
        if (!ec) fs::create_directories(path_ + "/refs/heads", ec);
        if (ec) return Status{Code::os, ec.value(), "git: cannot populate scratch GIT_DIR"};
        std::ofstream head(path_ + "/HEAD", std::ios::binary | std::ios::trunc);
        head << (head_sha.empty() ? std::string("ref: refs/heads/nexus-push") : head_sha) << "\n";
        if (!head) return Status{Code::os, 0, "git: cannot write scratch HEAD"};
        return Status{};
    }

    Status borrow(const std::string& objects_dir) const {
        namespace fs = std::filesystem;
        if (!is_absolute_executable_path(objects_dir) || has_dotdot_component(objects_dir) ||
            objects_dir.find_first_of("\r\n") != std::string::npos) {
            return Status{Code::invalid, 0, "git: borrowed object store path is not clean and absolute"};
        }
        std::error_code ec;
        if (!fs::is_directory(objects_dir, ec)) {
            return Status{Code::not_found, 0, "git: borrowed object store missing: " + objects_dir};
        }
        std::ofstream alt(path_ + "/objects/info/alternates", std::ios::binary | std::ios::trunc);
        alt << objects_dir << "\n";
        if (!alt) return Status{Code::os, 0, "git: cannot write scratch alternates"};
        return Status{};
    }

    const std::string& path() const { return path_; }

    // Leading arguments for every git command run in the scratch GIT_DIR.
    std::vector<std::string> git_args() const {
        return {"--git-dir=" + path_, "-c", "protocol.ext.allow=never", "-c", "core.commitGraph=false",
                "-c", "pack.useBitmaps=false", "-c", "gc.auto=0", "-c", "maintenance.auto=false"};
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


bool is_forbidden_local_git_config_key(const std::string& section, const std::string& key) {
    if (section == "filter" || section == "include" || section == "includeif" ||
        section == "sendemail" || section == "alias" ||
        section == "difftool" || section == "mergetool" ||
        section == "browser" || section == "man") {
        return true;
    }
    if (section == "diff") {
        return key == "external" || key == "textconv" || key == "command";
    }
    if (section == "merge") {
        return key == "driver";
    }
    if (section == "core") {
        return key == "sshcommand" || key == "fsmonitor" || key == "hookspath" ||
               key == "pager" || key == "editor" || key == "askpass" ||
               key == "gitproxy" || key == "alternaterefscommand";
    }
    if (section == "gpg") {
        return key == "program";
    }
    if (section == "credential") {
        return key == "helper";
    }
    if (section == "sequence") {
        return key == "editor";
    }
    if (section == "remote") {
        return key == "uploadpack" || key == "receivepack";
    }
    if (section == "uploadpack" || section == "receive") {
        return key == "packobjectshook";
    }
    return false;
}

bool read_bounded_regular_file(const std::filesystem::path& path, std::size_t max_bytes,
                               std::string& out_bytes, std::string& out_reason) {
    namespace fs = std::filesystem;
    out_bytes.clear();
    std::error_code ec;
    const fs::file_status lst = fs::symlink_status(path, ec);
    if (ec) {
        out_reason = "cannot stat " + path.string();
        return false;
    }
    if (!fs::exists(lst)) {
        out_reason = "missing " + path.string();
        return false;
    }
    if (!fs::is_regular_file(lst)) {
        out_reason = "not a regular non-symlink file: " + path.string();
        return false;
    }
#if !defined(_WIN32)
    int flags = O_RDONLY | O_NOFOLLOW;
#if defined(O_CLOEXEC)
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        out_reason = "cannot open (O_NOFOLLOW) " + path.string();
        return false;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<std::uint64_t>(st.st_size) > static_cast<std::uint64_t>(max_bytes)) {
        ::close(fd);
        out_reason = "file too large or non-regular: " + path.string();
        return false;
    }
    char buf[8192];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            out_reason = "read error on " + path.string();
            return false;
        }
        if (n == 0) break;
        const std::size_t got = static_cast<std::size_t>(n);
        if (out_bytes.size() + got > max_bytes) {
            ::close(fd);
            out_reason = "file exceeds limit: " + path.string();
            return false;
        }
        out_bytes.append(buf, got);
    }
    ::close(fd);
#else
    const auto sz = fs::file_size(path, ec);
    if (ec || sz > max_bytes) {
        out_reason = "file too large or unreadable: " + path.string();
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        out_reason = "cannot open " + path.string();
        return false;
    }
    out_bytes.resize(static_cast<std::size_t>(sz));
    if (sz > 0) {
        in.read(&out_bytes[0], static_cast<std::streamsize>(sz));
        if (!in || in.gcount() != static_cast<std::streamsize>(sz)) {
            out_reason = "short read on " + path.string();
            return false;
        }
    }
#endif
    if (out_bytes.find('\0') != std::string::npos) {
        out_reason = "NUL byte in " + path.string();
        return false;
    }
    return true;
}

// Strict Git INI config parser (fail-closed): rejects any code-running key or syntax anomaly
// (including one-line `[core] fsmonitor = ...`, valueless keys, comments, quoted strings,
// line continuations, and deprecated `[section.subsection]` headers).
bool check_git_config_bytes(const std::string& bytes, std::string& out_reason) {
    if (bytes.find('\0') != std::string::npos) {
        out_reason = "NUL byte in local git config";
        return false;
    }
    std::size_t i = 0;
    const std::size_t n = bytes.size();
    if (n >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF) {
        i = 3;
    }

    std::string section;
    while (i < n) {
        while (i < n && (bytes[i] == ' ' || bytes[i] == '\t' || bytes[i] == '\r' || bytes[i] == '\n')) {
            ++i;
        }
        if (i >= n) break;

        if (bytes[i] == '#' || bytes[i] == ';') {
            while (i < n && bytes[i] != '\n') ++i;
            if (i < n) ++i;
            continue;
        }

        if (bytes[i] == '[') {
            ++i;
            std::string sec_raw;
            while (i < n) {
                const unsigned char uc = static_cast<unsigned char>(bytes[i]);
                if (std::isalnum(uc) || bytes[i] == '.' || bytes[i] == '-') {
                    sec_raw.push_back(static_cast<char>(std::tolower(uc)));
                    ++i;
                } else {
                    break;
                }
            }
            if (sec_raw.empty()) {
                out_reason = "malformed git config section header";
                return false;
            }
            while (i < n && (bytes[i] == ' ' || bytes[i] == '\t')) ++i;
            if (i < n && bytes[i] == '"') {
                ++i;
                bool closed = false;
                while (i < n) {
                    const char c = bytes[i++];
                    if (c == '\n' || c == '\r') {
                        out_reason = "unclosed subsection quote in git config";
                        return false;
                    }
                    if (c == '"') {
                        closed = true;
                        break;
                    }
                    if (c == '\\') {
                        if (i >= n || bytes[i] == '\n' || bytes[i] == '\r') {
                            out_reason = "invalid escape in git config subsection";
                            return false;
                        }
                        ++i;
                    }
                }
                if (!closed) {
                    out_reason = "unclosed subsection quote in git config";
                    return false;
                }
                while (i < n && (bytes[i] == ' ' || bytes[i] == '\t')) ++i;
                if (i >= n || bytes[i] != ']') {
                    out_reason = "malformed git config section header";
                    return false;
                }
                ++i;
                section = std::move(sec_raw);
            } else if (i < n && bytes[i] == ']') {
                ++i;
                const std::size_t dot = sec_raw.find('.');
                if (dot != std::string::npos) {
                    const std::string base = sec_raw.substr(0, dot);
                    const std::string sub = sec_raw.substr(dot + 1);
                    if (base.empty() || sub.empty()) {
                        out_reason = "malformed git config section header";
                        return false;
                    }
                    section = base;
                } else {
                    section = std::move(sec_raw);
                }
            } else {
                out_reason = "malformed git config section header";
                return false;
            }
            continue;
        }

        if (section.empty()) {
            out_reason = "git config key outside section";
            return false;
        }
        if (!std::isalpha(static_cast<unsigned char>(bytes[i]))) {
            out_reason = "invalid git config key";
            return false;
        }
        std::string key;
        while (i < n) {
            const unsigned char uc = static_cast<unsigned char>(bytes[i]);
            if (std::isalnum(uc) || bytes[i] == '-') {
                key.push_back(static_cast<char>(std::tolower(uc)));
                ++i;
            } else {
                break;
            }
        }
        if (is_forbidden_local_git_config_key(section, key)) {
            out_reason = "forbidden local git config key '" + section + "." + key + "'";
            return false;
        }

        while (i < n && (bytes[i] == ' ' || bytes[i] == '\t')) ++i;
        if (i < n && bytes[i] == '=') {
            ++i;
            bool in_quotes = false;
            while (i < n) {
                const char c = bytes[i];
                if (c == '\\') {
                    if (i + 1 < n && bytes[i + 1] == '\n') {
                        i += 2;
                        continue;
                    }
                    if (i + 2 < n && bytes[i + 1] == '\r' && bytes[i + 2] == '\n') {
                        i += 3;
                        continue;
                    }
                    if (i + 1 < n) {
                        i += 2;
                        continue;
                    }
                    out_reason = "trailing backslash in git config value";
                    return false;
                }
                if (c == '"') {
                    in_quotes = !in_quotes;
                    ++i;
                    continue;
                }
                if (!in_quotes && (c == '#' || c == ';')) {
                    while (i < n && bytes[i] != '\n') ++i;
                    if (i < n) ++i;
                    break;
                }
                if (c == '\n') {
                    if (in_quotes) {
                        out_reason = "unclosed quote in git config value";
                        return false;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            if (in_quotes) {
                out_reason = "unclosed quote in git config value";
                return false;
            }
        } else if (i < n && (bytes[i] == '#' || bytes[i] == ';')) {
            while (i < n && bytes[i] != '\n') ++i;
            if (i < n) ++i;
        } else if (i < n && bytes[i] == '\r') {
            ++i;
            if (i < n && bytes[i] == '\n') ++i;
        } else if (i < n && bytes[i] == '\n') {
            ++i;
        } else if (i >= n) {
            break;
        } else {
            out_reason = "unexpected token after git config key '" + key + "'";
            return false;
        }
    }
    return true;
}

std::string trim_ascii_ws(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    std::size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
    if (start > 0) s.erase(0, start);
    return s;
}

bool resolve_repo_git_dirs(const std::string& repo_dir, std::filesystem::path& out_git_dir,
                           std::filesystem::path& out_common_dir, std::string& out_reason) {
    namespace fs = std::filesystem;
    out_git_dir.clear();
    out_common_dir.clear();
    if (repo_dir.empty() || repo_dir.find('\0') != std::string::npos) {
        out_reason = "invalid repo_dir";
        return false;
    }
    std::error_code ec;
    const fs::path input_path(repo_dir);
    if (!fs::is_directory(input_path, ec) || ec) {
        out_reason = "repo_dir is not a directory";
        return false;
    }
    fs::path abs_repo = fs::weakly_canonical(input_path, ec);
    if (ec) {
        ec.clear();
        abs_repo = fs::absolute(input_path, ec).lexically_normal();
        if (ec) {
            out_reason = "cannot resolve repo_dir";
            return false;
        }
    }

    // Check bare repo at abs_repo first (when no .git entry exists).
    const fs::file_status dotgit_top = fs::symlink_status(abs_repo / ".git", ec);
    if (!ec && !fs::exists(dotgit_top)) {
        const fs::file_status head_st = fs::symlink_status(abs_repo / "HEAD", ec);
        const fs::file_status cfg_st = fs::symlink_status(abs_repo / "config", ec);
        if (!ec && fs::exists(head_st) && fs::exists(cfg_st)) {
            out_git_dir = abs_repo;
        }
    }

    if (out_git_dir.empty()) {
        fs::path cur = abs_repo;
        for (;;) {
            const fs::path dotgit = cur / ".git";
            const fs::file_status lst = fs::symlink_status(dotgit, ec);
            if (ec && ec != std::errc::no_such_file_or_directory) {
                out_reason = "cannot stat .git";
                return false;
            }
            if (fs::exists(lst)) {
                if (fs::is_directory(lst)) {
                    out_git_dir = dotgit;
                    break;
                }
                if (fs::is_regular_file(lst)) {
                    std::string bytes;
                    if (!read_bounded_regular_file(dotgit, 64u * 1024u, bytes, out_reason)) return false;
                    const std::string line = trim_ascii_ws(bytes);
                    const std::string pfx = "gitdir:";
                    if (line.size() <= pfx.size() || line.compare(0, pfx.size(), pfx) != 0) {
                        out_reason = "malformed .git gitdir file";
                        return false;
                    }
                    const std::string target = trim_ascii_ws(line.substr(pfx.size()));
                    if (target.empty()) {
                        out_reason = "empty gitdir target";
                        return false;
                    }
                    const fs::path tpath(target);
                    out_git_dir = tpath.is_absolute() ? tpath.lexically_normal() : (cur / tpath).lexically_normal();
                    const fs::file_status gdlst = fs::symlink_status(out_git_dir, ec);
                    if (ec || !fs::is_directory(gdlst)) {
                        out_reason = "gitdir target is not a non-symlink directory";
                        return false;
                    }
                    break;
                }
                out_reason = ".git is neither a non-symlink directory nor a regular gitdir file";
                return false;
            }
            const fs::path parent = cur.parent_path();
            if (parent.empty() || parent == cur) break;
            cur = parent;
        }
    }

    if (out_git_dir.empty()) {
        out_reason = "not a git repository";
        return false;
    }

    const fs::path commondir_file = out_git_dir / "commondir";
    const fs::file_status cdlst = fs::symlink_status(commondir_file, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        out_reason = "cannot stat commondir";
        return false;
    }
    if (fs::exists(cdlst)) {
        std::string bytes;
        if (!read_bounded_regular_file(commondir_file, 64u * 1024u, bytes, out_reason)) return false;
        const std::size_t nl = bytes.find('\n');
        const std::string target = trim_ascii_ws(nl == std::string::npos ? bytes : bytes.substr(0, nl));
        if (target.empty()) {
            out_reason = "empty commondir file";
            return false;
        }
        const fs::path tpath(target);
        out_common_dir = tpath.is_absolute() ? tpath.lexically_normal()
                                             : (out_git_dir / tpath).lexically_normal();
        const fs::file_status cmnlst = fs::symlink_status(out_common_dir, ec);
        if (ec || !fs::is_directory(cmnlst)) {
            out_reason = "commondir target is not a non-symlink directory";
            return false;
        }
    } else {
        out_common_dir = out_git_dir;
    }
    return true;
}

bool inspect_repo_local_git_configs(const std::string& repo_dir, std::string& out_reason) {
    namespace fs = std::filesystem;
    fs::path git_dir;
    fs::path common_dir;
    if (!resolve_repo_git_dirs(repo_dir, git_dir, common_dir, out_reason)) return false;

    const std::vector<fs::path> candidates = {
        (common_dir / "config").lexically_normal(),
        (git_dir / "config").lexically_normal(),
        (git_dir / "config.worktree").lexically_normal(),
        (common_dir / "config.worktree").lexically_normal(),
    };
    std::vector<fs::path> seen;
    for (const fs::path& cfg : candidates) {
        bool dup = false;
        std::error_code ec;
        for (const fs::path& prev : seen) {
            if (cfg == prev) {
                dup = true;
                break;
            }
            if (fs::exists(cfg, ec) && fs::exists(prev, ec) && fs::equivalent(cfg, prev, ec) && !ec) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        seen.push_back(cfg);

        const fs::file_status lst = fs::symlink_status(cfg, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            out_reason = "cannot stat local git config";
            return false;
        }
        if (!fs::exists(lst)) continue;

        std::string bytes;
        if (!read_bounded_regular_file(cfg, 4u * 1024u * 1024u, bytes, out_reason)) return false;
        if (!check_git_config_bytes(bytes, out_reason)) return false;
    }
    return true;
}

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
#if defined(_WIN32)
    out_env.push_back("GIT_CONFIG_GLOBAL=NUL");
#else
    out_env.push_back("GIT_CONFIG_GLOBAL=/dev/null");
#endif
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
    // security.md H10 / fable-whole.md H13: neutralize repo-controlled .git/config execution hooks
    // (core.fsmonitor, core.hooksPath, protocol.ext.allow, credential.helper, diff.external, pager)
    // on every GitEngine subprocess. When with_push_guard is true, prepare_env pins core.hooksPath
    // to the verified push-guard hooks directory via GIT_CONFIG_KEY_0.
    argv.emplace_back("-c");
    argv.emplace_back("protocol.ext.allow=never");
    argv.emplace_back("-c");
    argv.emplace_back("core.fsmonitor=false");
    argv.emplace_back("-c");
    argv.emplace_back("credential.helper=");
    argv.emplace_back("-c");
    argv.emplace_back("core.pager=cat");
    argv.emplace_back("-c");
    argv.emplace_back("diff.external=");
    argv.emplace_back("-c");
#if defined(_WIN32)
    argv.emplace_back("core.attributesFile=NUL");
#else
    argv.emplace_back("core.attributesFile=/dev/null");
#endif
    if (!with_push_guard) {
        argv.emplace_back("-c");
#if defined(_WIN32)
        argv.emplace_back("core.hooksPath=NUL");
#else
        argv.emplace_back("core.hooksPath=/dev/null");
#endif
    }
    for (const std::string& a : git_args) argv.push_back(a);

    Status rs = run_walled_command(jobs_, clock_, caller.principal, "git-" + op_name, caller.session_id,
                                   argv, work_dir, wall, env, policy_.default_deadline_seconds, redactor_, out);
    if (!rs.ok()) return rs;
    if (out.timed_out || out.signaled || out.exit_code != 0) {
        return Status{Code::os, out.exit_code, "git " + op_name + " failed: " + out.output};
    }
    return Status{};
}

// How the engine runs a git read whose output has no size bound: the same pinned git, wall and environment as run_git,
// but stdout goes to a file in the store (edges/commit_identity.h), never into the job's 64 KiB log ring.
Status GitEngine::identity_runner(const CallerIdentity& caller, const DomainDecision* decision,
                                  const std::string& remote_url, CommitIdentityRunner& out) const {
    out = CommitIdentityRunner{};
    if (!is_absolute_executable_path(policy_.pinned_git_path)) {
        return Status{Code::invalid, 0, "git: pinned_git_path must be an exact absolute path"};
    }
    std::vector<std::string> ro;
    Status es = prepare_env(caller, decision, remote_url, false, out.env, ro);
    if (!es.ok()) return es;
    out.jobs = &jobs_;
    out.clock = &clock_;
    out.principal = caller.principal;
    out.session_id = caller.session_id;
    out.git_path = policy_.pinned_git_path;
    out.wall = policy_.wall;
    for (const std::string& p : ro) out.wall.ro_paths.push_back(p);
    out.deadline_seconds = policy_.default_deadline_seconds;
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

Status GitEngine::verify_safe_repo_config(const CallerIdentity& caller, const std::string& repo_dir) const {
    std::string reason;
    if (!inspect_repo_local_git_configs(repo_dir, reason)) {
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:config", "refused", reason);
        return Status{Code::invalid, 0, "git: refusing repository with unsafe local config: " + reason};
    }
    return Status{};
}

Status GitEngine::workspace_objects_dir(const CallerIdentity& caller, const std::string& repo_dir,
                                        std::string& out_dir) {
    out_dir.clear();
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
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
    Status ss = scratch.create({});
    if (ss.ok()) ss = scratch.borrow(objects_dir);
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
    Status vcs = verify_safe_repo_config(caller, req.repo_dir);
    if (!vcs.ok()) return vcs;
    CommandResult ws_cr;
    return run_git(caller, "fetch-local", req.repo_dir, ws_args, {req.repo_dir}, {scratch.path()}, nullptr, {}, false,
                   ws_cr);
}

Status GitEngine::checkout_branch(const CallerIdentity& caller, const std::string& repo_dir,
                                  const std::string& branch, const std::string& start_point, bool create) {
    if (!is_safe_git_ref(branch) || (!start_point.empty() && !is_safe_git_ref(start_point))) {
        return Status{Code::invalid, 0, "git checkout: unsafe ref"};
    }
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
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
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
    std::vector<std::string> args = {"-C", repo_dir, "worktree", "add", "--quiet", "-B", branch, worktree_dir, base_ref};
    std::vector<std::string> ro;
    if (!ro_mirror.empty()) ro.push_back(ro_mirror);
    CommandResult cr;
    return run_git(caller, "worktree-add", {}, args, {repo_dir, worktree_dir}, ro, nullptr, {}, false, cr);
}

Status GitEngine::remove_worktree(const CallerIdentity& caller, const std::string& repo_dir,
                                  const std::string& worktree_dir) {
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
    {
        std::error_code ec;
        if (!worktree_dir.empty() && std::filesystem::exists(worktree_dir, ec) && !ec) {
            Status wcs = verify_safe_repo_config(caller, worktree_dir);
            if (!wcs.ok()) return wcs;
        }
    }
    CommandResult cr;
    return run_git(caller, "worktree-rm", {}, {"-C", repo_dir, "worktree", "remove", "--force", worktree_dir},
                   {repo_dir, worktree_dir}, {}, nullptr, {}, false, cr);
}

Status GitEngine::merge(const CallerIdentity& caller, const std::string& repo_dir, const std::string& source_ref,
                        bool ff_only) {
    if (!is_safe_git_ref(source_ref)) return Status{Code::invalid, 0, "git merge: unsafe source_ref"};
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
    std::vector<std::string> args = {"-C", repo_dir, "merge", "--quiet", "--no-edit"};
    if (ff_only) args.push_back("--ff-only");
    args.push_back(source_ref);
    CommandResult cr;
    return run_git(caller, "merge", repo_dir, args, {repo_dir}, {}, nullptr, {}, false, cr);
}

namespace {

// Parses "<40-hex><sep><refs/heads/...>\n" lines, every one of them: a line that is not exactly that refuses, so no head
// the remote or the copy has is silently left out of the guard's negatives or the push's leases.
Status parse_head_listing(const std::string& bytes, char sep, std::vector<std::pair<std::string, std::string>>& out) {
    out.clear();
    std::size_t at = 0;
    while (at < bytes.size()) {
        const std::size_t nl = bytes.find('\n', at);
        if (nl == std::string::npos) return Status{Code::invalid, 0, "git: head listing is not newline-terminated"};
        const std::string line = bytes.substr(at, nl - at);
        at = nl + 1;
        if (line.size() <= 41 || line[40] != sep || !is_hex40(line.substr(0, 40)) ||
            line.compare(41, 11, "refs/heads/") != 0 || line.find_first_of(std::string("\t \0", 3), 41) != std::string::npos) {
            return Status{Code::invalid, 0, "git: malformed head listing line"};
        }
        out.emplace_back(lower_ascii(line.substr(0, 40)), line.substr(41));
    }
    return Status{};
}

}  // namespace

Status GitEngine::list_remote_heads(const CallerIdentity& caller, const PushRequest& req,
                                    const DomainDecision& dec, const std::string& scratch_git_dir,
                                    std::vector<std::pair<std::string, std::string>>& out_sha_ref) {
    out_sha_ref.clear();
    // Ask the remote itself (never local refs/remotes/*), from the scratch GIT_DIR, so no workspace config can
    // rewrite the URL that is listed. The listing goes to a file: a remote with many branches is longer than 64 KiB.
    CommitIdentityRunner runner;
    Status rs = identity_runner(caller, &dec, req.remote_url, runner);
    if (!rs.ok()) return rs;
    std::string listing;
    Status st = run_git_capture(runner, scratch_git_dir, "push-guard-ls-remote",
                                {"-c", "protocol.ext.allow=never", "ls-remote", "--heads", "--", req.remote_url},
                                listing);
    if (!st.ok()) return Status{st.code, st.os_error, redactor_->redact(st.what)};
    return parse_head_listing(listing, '\t', out_sha_ref);
}

// The guard. It reads exactly the commits pack-objects will send: rev-list <pinned> --not <the remote heads the copy
// saw>, run in the scratch, whose stores are the verified ingest and the copy fetched from the remote (never the
// workspace). The atomic lease in push() makes the push's own negatives at least those heads, so the push sends a
// subset of this set (app/edges/models/AppEdgesPushGuard.tla, PushedSubsetChecked). Who each commit names comes from
// its object's own bytes (edges/commit_identity.h): plain rev-list into a file, count-checked, then cat-file --batch
// into a file, each object hashed back to its name and its header parsed as bytes, so neither an encoding header nor
// the job log ring's 64 KiB can hide an identity. Any commit that cannot be read that way refuses the push.
Status GitEngine::verify_push_guard_commits(const CallerIdentity& caller, const std::string& scratch_git_dir,
                                            const std::string& pinned_sha,
                                            const std::vector<std::pair<std::string, std::string>>& remote_heads,
                                            std::size_t& out_checked) {
    out_checked = 0;
    auto refuse = [&](const std::string& why) {
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push-guard", "refused", why);
        return Status{Code::invalid, 0, "push_guard: " + why};
    };
    // A shallow scratch would let the walk stop early; the ingest must never make one.
    std::error_code sec;
    if (std::filesystem::exists(scratch_git_dir + "/shallow", sec) || sec) {
        return refuse("the ingest left a shallow scratch");
    }
    std::vector<std::string> revs = {lower_ascii(pinned_sha)};
    if (!remote_heads.empty()) {
        revs.push_back("--not");
        for (const auto& sr : remote_heads) revs.push_back(lower_ascii(sr.first));
    }
    CommitIdentityRunner runner;
    Status rr = identity_runner(caller, nullptr, {}, runner);
    if (!rr.ok()) return rr;
    std::vector<CommitIdentity> ids;
    Status ls = list_commit_identities(runner, scratch_git_dir, revs, ids);
    // A commit the read cannot take whole (hidden behind .git/shallow, a non-UTF-8 encoding, a second author line, an
    // object that does not hash to its name) is a commit the guard did not check.
    if (!ls.ok()) return refuse("cannot read every commit the push would send: " + redactor_->redact(ls.what));

    // The rule is the module's (names_guarded_address, edges/commit_identity.h): both sides in identity_match_form
    // (ASCII lower case, every byte 0x00-0x20 and 0x7f removed); author and committer must not equal a guarded address,
    // and no Co-authored-by value (continuations joined as git's trailer parser joins them) may contain one anywhere,
    // well-formed or not; a GitHub noreply entry stands for its login in both of its forms.
    for (const CommitIdentity& id : ids) {
        std::string g;
        std::string role;
        if (names_guarded_address(id, policy_.push_guard.guarded_author_emails, g, role)) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push-guard:" + id.sha, "refused",
                                "guarded email " + g + " as " + role);
            return Status{Code::invalid, 0, "push_guard: refusing commit " + id.sha + ": " + role +
                                                " is a guarded address"};
        }
    }

    // .mailmap rewrites who git log, shortlog and blame say wrote a commit (log.mailmap is on by default since git
    // 2.29), for this commit and every earlier one: a mapping of the AI's address to a guarded one credits the guarded
    // person without any header saying so. No pushed commit may add, change or remove a file named .mailmap, at the
    // root or anywhere (any case; only the root one is read by git, but refusing all is simpler and safe). git reads
    // mailmap.file and mailmap.blob only from config, and no config is tracked in a repository, so the file is the
    // only way a push can carry a mailmap.
    if (!ids.empty()) {
        // diff-tree with --no-commit-id prints paths only, each NUL-terminated (-z), so no token is ever a commit
        // line, whatever a path looks like (a directory named like a SHA-1 or SHA-256) and whatever the hash length.
        // -c (combined): a merge lists a path only when it differs from every parent, so a merge that takes .mailmap
        // unchanged from one side (a human's, already on the remote) is not refused, while a merge that writes a
        // .mailmap of its own is; a commit with one parent (or none, --root) lists what it changes, as before. The
        // fleet commit guards count a merge the same way.
        const std::vector<std::string> diff = {"diff-tree", "--no-commit-id", "-r", "-c", "--root", "--no-renames",
                                               "--name-only", "-z"};
        auto mailmap_in = [](const std::string& changed) {
            static const std::string kMailmap = ".mailmap";
            std::size_t at = 0;
            while (at < changed.size()) {
                std::size_t end = changed.find('\0', at);
                if (end == std::string::npos) end = changed.size();
                const std::string path = changed.substr(at, end - at);
                at = end + 1;
                const std::string low = lower_ascii(path);
                if (low == kMailmap || (low.size() > kMailmap.size() &&
                                        low.compare(low.size() - kMailmap.size() - 1, std::string::npos,
                                                    "/" + kMailmap) == 0)) {
                    return path;
                }
            }
            return std::string{};
        };
        std::string list;
        for (const CommitIdentity& id : ids) list += id.sha + "\n";
        std::vector<std::string> all = diff;
        all.insert(all.begin() + 1, "--stdin");
        std::string changed;
        Status ds = run_git_capture(runner, scratch_git_dir, "push-guard-mailmap", all, changed, list);
        if (!ds.ok()) return refuse("cannot list the paths the push changes: " + redactor_->redact(ds.what));
        const std::string found = mailmap_in(changed);
        if (!found.empty()) {
            // Which commit: asked of each in turn, only now that the push is refused anyway.
            std::string commit = "(one of the pushed commits)";
            for (const CommitIdentity& id : ids) {
                std::vector<std::string> one = diff;
                one.push_back(id.sha);
                std::string paths;
                if (run_git_capture(runner, scratch_git_dir, "push-guard-mailmap-one", one, paths).ok() &&
                    !mailmap_in(paths).empty()) {
                    commit = id.sha;
                    break;
                }
            }
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push-guard:" + commit,
                                "refused", "changes " + found);
            return Status{Code::invalid, 0, "push_guard: refusing commit " + commit + ": it changes " + found +
                                                ", which rewrites who git log, shortlog and blame name as author"};
        }
    }
    out_checked = ids.size();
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

    // From here on, no object is read from a store the AI can write (app/edges/models/AppEdgesPushGuard.tla):
    //  1. a scratch GIT_DIR (engine-owned) holds a copy of the remote's branches, fetched fresh for this push;
    //  2. the new commits are copied out of the workspace once, through index-pack --strict, which names every
    //     object by its hash (a swapped or forged object no longer names what it claims, and the ingest fails);
    //  3. the guard reads rev-list <pinned> --not <the copy's heads> inside the scratch: exactly what pack-objects
    //     would send against those heads, whatever the workspace sent or hid (.git/shallow);
    //  4. the push runs from the scratch, atomically, leasing every head the copy saw, so a remote branch deleted
    //     or moved since the copy aborts the push instead of widening what pack-objects sends.
    ScratchGitDir scratch;
    Status ss = scratch.create(pinned_sha);
    if (!ss.ok()) return ss;

    std::vector<std::pair<std::string, std::string>> remote_heads;
    std::string copy_dir;
    if (!req.delete_branch) {
        if (!is_absolute_executable_path(req.repo_dir) || has_dotdot_component(req.repo_dir)) {
            return Status{Code::invalid, 0, "git push: repo_dir must be a clean absolute path"};
        }
        Status cs = fetch_remote_copy(caller, req, dec, scratch.path(), copy_dir, remote_heads);
        if (!cs.ok()) return cs;
        Status bs = scratch.borrow(copy_dir + "/objects");
        if (!bs.ok()) return bs;

        std::vector<std::string> ingest = scratch.git_args();
        for (const char* kv : {"protocol.allow=never", "protocol.file.allow=always", "fetch.fsckObjects=true",
                               "transfer.fsckObjects=true", "fetch.unpackLimit=1", "transfer.unpackLimit=1"}) {
            ingest.push_back("-c");
            ingest.push_back(kv);
        }
        for (const char* a : {"fetch", "--quiet", "--no-tags", "--no-write-fetch-head", "--"}) ingest.push_back(a);
        ingest.push_back(req.repo_dir);
        ingest.push_back(pinned_sha + ":refs/nexus/push");
        Status vcs = verify_safe_repo_config(caller, req.repo_dir);
        if (!vcs.ok()) return vcs;
        CommandResult ic;
        Status is = run_git(caller, "push-ingest", scratch.path(), ingest, {scratch.path()}, {req.repo_dir, copy_dir},
                            nullptr, {}, false, ic);
        if (!is.ok()) {
            (void)audit_.record(AuditKind::capability_refused, caller.principal, "git:push:" + canonical_branch,
                                "refused", "workspace objects failed verification on ingest");
            return Status{Code::invalid, 0, "push_guard: workspace objects failed verification on ingest: " + is.what};
        }
        if (policy_.push_guard.enabled) {
            std::size_t checked = 0;
            Status gs = verify_push_guard_commits(caller, scratch.path(), pinned_sha, remote_heads, checked);
            if (!gs.ok()) return gs;
        }
    } else if (req.force) {
        Status ls = list_remote_heads(caller, req, dec, scratch.path(), remote_heads);
        if (!ls.ok()) return ls;
    }

    const std::string dst_ref = "refs/heads/" + canonical_branch;
    std::string expected;
    bool dst_exists = false;
    for (const auto& sr : remote_heads) {
        if (sr.second == dst_ref) {
            expected = sr.first;
            dst_exists = true;
        }
    }
    std::vector<std::string> args = scratch.git_args();
    args.push_back("push");
    std::vector<std::string> refspecs;
    if (!req.delete_branch) {
        // A lease implies force for its ref, so a plain push must be a fast-forward of what the copy saw.
        if (!req.force && dst_exists) {
            CommandResult ac;
            Status as = run_git(caller, "push-ff-check", scratch.path(),
                                {"--git-dir=" + scratch.path(), "merge-base", "--is-ancestor", expected, pinned_sha},
                                {}, {scratch.path(), copy_dir}, nullptr, {}, false, ac);
            if (!as.ok()) {
                return Status{Code::invalid, 0, "git push: " + dst_ref + " is not a fast-forward of the remote's"};
            }
        }
        args.push_back("--atomic");
        for (const auto& sr : remote_heads) {
            if (sr.second == dst_ref) continue;
            // Leasing a head at the value the copy saw, and "pushing" it unchanged, sends nothing for it; but if the
            // remote no longer has it there, the lease fails and --atomic aborts the whole push before any pack.
            args.push_back("--force-with-lease=" + sr.second + ":" + sr.first);
            refspecs.push_back(sr.first + ":" + sr.second);
        }
        args.push_back("--force-with-lease=" + dst_ref + ":" + expected);
        refspecs.push_back(pinned_sha + ":" + dst_ref);
    } else {
        // A push to a URL has no remote-tracking ref, so a forced delete's lease names the SHA ls-remote reported.
        if (req.force) args.push_back("--force-with-lease=" + dst_ref + ":" + expected);
        refspecs.push_back(":" + dst_ref);
    }
    args.push_back("--");
    args.push_back(req.remote_url);
    for (std::string& r : refspecs) args.push_back(std::move(r));

    std::vector<std::string> push_ro = {scratch.path()};
    if (!copy_dir.empty()) push_ro.push_back(copy_dir);
    CommandResult cr;
    Status rs = run_git(caller, "push", scratch.path(), args, {}, push_ro, &dec, req.remote_url, true, cr);
    (void)audit_.record(AuditKind::job_spawn, caller.principal, "edge:git:push:" + repo.org + "/" + repo.name,
                  rs.ok() ? "ok" : "failed", "branch=" + canonical_branch);
    if (!rs.ok()) return rs;

    out.domain = std::move(dec);
    out.output = std::move(cr.output);
    out.head_sha = pinned_sha;
    return Status{};
}

// A copy of the remote's branches for one push, inside its scratch, fetched from the remote itself (index-pack hashes
// every object) and removed with the scratch. It is never reused: a kept copy would need an ownership check and a
// cross-process lock, and it holds objects of branches since deleted (the model shows the rev-list guard covers those,
// AppEdgesPushGuardReuse.cfg, but nothing calls push in production yet, so the cost of a full fetch is not paid today).
Status GitEngine::fetch_remote_copy(const CallerIdentity& caller, const PushRequest& req, const DomainDecision& dec,
                                    const std::string& scratch_git_dir, std::string& out_copy_dir,
                                    std::vector<std::pair<std::string, std::string>>& out_heads) {
    namespace fs = std::filesystem;
    out_heads.clear();
    out_copy_dir = scratch_git_dir + "/remote-copy.git";
    std::error_code ec;
    fs::create_directories(out_copy_dir + "/objects/info", ec);
    if (!ec) fs::create_directories(out_copy_dir + "/objects/pack", ec);
    if (!ec) fs::create_directories(out_copy_dir + "/refs/heads", ec);
    if (ec) return Status{Code::os, ec.value(), "git push: cannot create the remote copy"};
    {
        std::ofstream head(out_copy_dir + "/HEAD", std::ios::binary | std::ios::trunc);
        head << "ref: refs/heads/nexus-copy\n";
        if (!head) return Status{Code::os, 0, "git push: cannot write the remote copy's HEAD"};
    }
    const std::vector<std::string> copy = {"--git-dir=" + out_copy_dir, "-c", "protocol.ext.allow=never",
                                           "-c", "gc.auto=0", "-c", "maintenance.auto=false",
                                           "-c", "core.commitGraph=false"};
    std::vector<std::string> fa = copy;
    for (const char* a : {"fetch", "--quiet", "--no-tags", "--no-write-fetch-head", "--"}) fa.push_back(a);
    fa.push_back(req.remote_url);
    fa.push_back("+refs/heads/*:refs/heads/*");
    CommandResult fc;
    Status fs_st = run_git(caller, "push-copy-fetch", out_copy_dir, fa, {out_copy_dir}, {}, &dec, req.remote_url,
                           false, fc);
    if (!fs_st.ok()) return fs_st;

    // Every head the copy holds, read through a file: a remote with ~800+ branches lists more than the job log ring's
    // 64 KiB, and a head left out would be neither a negative of the guard's walk nor leased by the push.
    CommitIdentityRunner runner;
    Status ir = identity_runner(caller, nullptr, {}, runner);
    if (!ir.ok()) return ir;
    std::string listing;
    Status rs = run_git_capture(runner, out_copy_dir, "push-copy-heads",
                                {"-c", "gc.auto=0", "-c", "maintenance.auto=false", "for-each-ref",
                                 "--format=%(objectname) %(refname)", "refs/heads/"},
                                listing);
    if (!rs.ok()) return rs;
    return parse_head_listing(listing, ' ', out_heads);
}

Status GitEngine::head_sha(const CallerIdentity& caller, const std::string& repo_dir, std::string& out_sha40) {
    out_sha40.clear();
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
    CommandResult cr;
    // HEAD must name a commit itself: a detached HEAD at an annotated tag (or any non-commit) is refused, not peeled,
    // so the SHA the push pins, ingests, guards and sends is one object, and that object is a commit.
    Status rs = run_git(caller, "rev-parse", repo_dir,
                        {"-C", repo_dir, "rev-parse", "HEAD", "HEAD^{commit}"}, {}, {repo_dir},
                        nullptr, {}, false, cr);
    if (!rs.ok()) return rs;
    const auto lines = split_lines(cr.output);
    if (lines.size() != 2 || !is_hex40(lines[0]) || !is_hex40(lines[1])) {
        return Status{Code::invalid, 0, "git head_sha: expected 40-hex commit SHA"};
    }
    if (lower_ascii(lines[0]) != lower_ascii(lines[1])) {
        return Status{Code::invalid, 0, "git head_sha: HEAD is not a commit (" + lines[0] + ")"};
    }
    out_sha40 = lower_ascii(lines[0]);
    return Status{};
}

Status GitEngine::diff_names(const CallerIdentity& caller, const std::string& repo_dir, const std::string& base_ref,
                             const std::string& head_ref, std::vector<std::string>& out_files) {
    out_files.clear();
    if (!is_safe_git_ref(base_ref) || !is_safe_git_ref(head_ref)) {
        return Status{Code::invalid, 0, "git diff_names: unsafe ref"};
    }
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
    CommandResult cr;
    Status rs = run_git(caller, "diff-names", repo_dir,
                        {"-C", repo_dir, "diff", "--name-only", "--no-ext-diff", "--no-textconv",
                         base_ref + ".." + head_ref},
                        {}, {repo_dir}, nullptr, {}, false, cr);
    if (!rs.ok()) return rs;
    out_files = split_lines(cr.output);
    return Status{};
}

Status GitEngine::diff(const CallerIdentity& caller, const std::string& repo_dir, const std::string& base_ref,
                       const std::string& head_ref, std::string& out_patch) {
    out_patch.clear();
    if (!is_safe_git_ref(base_ref) || !is_safe_git_ref(head_ref)) {
        return Status{Code::invalid, 0, "git diff: unsafe ref"};
    }
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
    CommandResult cr;
    Status rs = run_git(caller, "diff", repo_dir,
                        {"-C", repo_dir, "diff", "--no-ext-diff", "--no-textconv", base_ref + ".." + head_ref},
                        {}, {repo_dir}, nullptr, {}, false, cr);
    if (!rs.ok()) return rs;
    out_patch = std::move(cr.output);
    return Status{};
}

Status GitEngine::dirty_files(const CallerIdentity& caller, const std::string& repo_dir,
                              std::vector<std::string>& out_files) {
    out_files.clear();
    Status vcs = verify_safe_repo_config(caller, repo_dir);
    if (!vcs.ok()) return vcs;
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
