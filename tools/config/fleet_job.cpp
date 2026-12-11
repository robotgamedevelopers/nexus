#include "config.hpp"
#include "capabilities.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace nexus::config {
namespace {

struct JobProfile {
    std::string release_sha256;
    std::map<std::string, std::string> approved_hosts;
    std::vector<std::string> steps;
    std::string play;
    int minutes = 0;

    bool bootstrap() const { return play == "up" && steps.empty(); }
    std::vector<std::string> plays() const {
        if (bootstrap()) return {"nexus-bootstrap"};
        if (play == "up") return steps;
        return {play};
    }
    std::string missing(const std::string& dir, const std::string& actor, const std::string& name) const {
        const size_t sl = dir.rfind('/');
        const std::string root = (sl == std::string::npos) ? "." : (sl == 0 ? "/" : dir.substr(0, sl));
        const std::string g0 = "fleet." + play + "." + name;
        if (!capabilities_granted(root, actor, g0)) return g0;
        if (bootstrap()) return "";
        for (const auto& pl : plays()) {
            const std::string gp = "fleet." + pl + "." + name;
            if (!capabilities_granted(root, actor, gp)) return gp;
        }
        return "";
    }
};

bool is_host_digest(std::string_view s) {
    if (s.size() != 64) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string parent_dir(const std::string& p) {
    const size_t sl = p.rfind('/');
    if (sl == std::string::npos) return ".";
    if (sl == 0) return "/";
    return p.substr(0, sl);
}

std::string self_executable() {
#ifdef __APPLE__
    uint32_t sz = 0;
    (void)::_NSGetExecutablePath(nullptr, &sz);
    std::string raw(sz + 1, '\0');
    if (::_NSGetExecutablePath(&raw[0], &sz) == 0) {
        char resolved[PATH_MAX];
        if (::realpath(raw.c_str(), resolved) != nullptr) return resolved;
        return std::string(raw.c_str());
    }
    return "";
#else
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        return std::string(buf);
    }
    return "";
#endif
}

bool owner_path(const std::string& path, bool directory, bool& not_exist, std::string& err) {
    not_exist = false;
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) {
        if (errno == ENOENT) not_exist = true;
        err = std::strerror(errno);
        return false;
    }
    const bool is_dir = S_ISDIR(st.st_mode);
    const bool is_reg = S_ISREG(st.st_mode);
    if (is_dir != directory || (!directory && !is_reg) || (st.st_mode & 0022) != 0 ||
        st.st_uid != ::geteuid()) {
        err = "unsafe fleet configuration";
        return false;
    }
    return true;
}

bool mkdir_p(const std::string& path, mode_t mode) {
    if (path.empty()) return false;
    std::string cur;
    size_t pos = 0;
    if (path[0] == '/') {
        cur = "/";
        pos = 1;
    }
    while (pos <= path.size()) {
        size_t sl = path.find('/', pos);
        if (sl == std::string::npos) sl = path.size();
        const std::string comp = path.substr(pos, sl - pos);
        if (!comp.empty()) {
            if (!cur.empty() && cur.back() != '/') cur.push_back('/');
            cur += comp;
            if (::mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) return false;
        }
        if (sl == path.size()) break;
        pos = sl + 1;
    }
    return true;
}

void remove_all_dir(const std::string& path) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        ::unlink(path.c_str());
        return;
    }
    DIR* d = ::opendir(path.c_str());
    if (d == nullptr) return;
    std::vector<std::string> children;
    while (struct dirent* ent = ::readdir(d)) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        children.push_back(path + "/" + ent->d_name);
    }
    ::closedir(d);
    for (const auto& ch : children) remove_all_dir(ch);
    ::rmdir(path.c_str());
}

bool read_file_bounded(const std::string& path, size_t limit, std::string& out, bool& not_exist, std::string& err) {
    not_exist = false;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) not_exist = true;
        err = std::strerror(errno);
        return false;
    }
    out.clear();
    char buf[4096];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            err = std::strerror(errno);
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() > limit) {
            ::close(fd);
            err = "file too large";
            return false;
        }
    }
    ::close(fd);
    return true;
}

bool write_file_mode(const std::string& path, std::string_view data, mode_t mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::write(fd, data.data() + sent, data.size() - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return ::close(fd) == 0;
}

Status load_profile(const std::string& dir, const std::string& name, JobProfile& out, std::string& out_base) {
    if (!is_job_name(name)) return Status::Error("invalid profile");
    const std::string base = dir + "/profiles/" + name;
    bool ne = false;
    std::string err;
    for (const auto& part : {dir, parent_dir(base), base}) {
        if (!owner_path(part, true, ne, err)) return Status::Error("profile unavailable");
    }
    const std::string file = base + "/profile.json";
    if (!owner_path(file, false, ne, err)) return Status::Error("profile unavailable");
    std::string raw;
    if (!read_file_bounded(file, 4096, raw, ne, err)) return Status::Error("invalid fleet profile");
    Json j;
    if (!json_parse(raw, j, err) || j.kind != JsonKind::Object) {
        return Status::Error("invalid fleet profile");
    }
    JobProfile p;
    if (const Json* v = j.find_ci("ReleaseSHA256")) {
        if (v->kind == JsonKind::String) p.release_sha256 = v->str;
        else if (v->kind != JsonKind::Null) return Status::Error("invalid fleet profile");
    }
    if (const Json* v = j.find_ci("Play")) {
        if (v->kind == JsonKind::String) p.play = v->str;
        else if (v->kind != JsonKind::Null) return Status::Error("invalid fleet profile");
    }
    if (const Json* v = j.find_ci("Minutes")) {
        if (v->kind == JsonKind::Int) p.minutes = static_cast<int>(v->int_val);
        else if (v->kind != JsonKind::Null) return Status::Error("invalid fleet profile");
    }
    if (const Json* v = j.find_ci("Steps")) {
        if (v->kind == JsonKind::Array) {
            for (const auto& el : v->arr) {
                if (el.kind != JsonKind::String) return Status::Error("invalid fleet profile");
                p.steps.push_back(el.str);
            }
        } else if (v->kind != JsonKind::Null) {
            return Status::Error("invalid fleet profile");
        }
    }
    if (const Json* v = j.find_ci("ApprovedHosts")) {
        if (v->kind == JsonKind::Object) {
            for (const auto& kv : v->obj) {
                if (kv.second.kind != JsonKind::String) return Status::Error("invalid fleet profile");
                p.approved_hosts[kv.first] = kv.second.str;
            }
        } else if (v->kind != JsonKind::Null) {
            return Status::Error("invalid fleet profile");
        }
    }
    if (!is_job_name(p.play) || p.minutes < 1 || p.minutes > 120) {
        return Status::Error("invalid fleet profile");
    }
    if (p.steps.size() > 32 || (p.play != "up" && !p.steps.empty())) {
        return Status::Error("invalid fleet sequence");
    }
    if (p.bootstrap()) {
        if (!is_host_digest(p.release_sha256)) {
            return Status::Error("nexus bootstrap needs a pinned release SHA-256");
        }
        for (const char* rf : {"release.tar.gz", "release.evidence"}) {
            if (!owner_path(base + "/" + rf, false, ne, err)) {
                return Status::Error("install the target release and its test evidence in the profile");
            }
        }
    } else if (!p.release_sha256.empty()) {
        return Status::Error("releaseSHA256 belongs to a nexus bootstrap");
    }
    for (const auto& step : p.plays()) {
        if (!is_job_name(step) || step == "up" || step == "requirements" ||
            (step == "nexus-bootstrap" && !p.bootstrap())) {
            return Status::Error("invalid fleet play");
        }
    }
    if (!p.approved_hosts.empty()) {
        if (p.approved_hosts.size() > 1024) return Status::Error("inventory too large");
        struct stat inv_st {};
        if (::lstat((base + "/inventory.yml").c_str(), &inv_st) == 0 || errno != ENOENT) {
            return Status::Error("select one inventory source");
        }
        for (const auto& kv : p.approved_hosts) {
            if (!is_name_pattern(kv.first) || !is_host_digest(kv.second)) {
                return Status::Error("invalid inventory approval");
            }
        }
    } else if (!owner_path(base + "/inventory.yml", false, ne, err)) {
        return Status::Error("profile inventory unavailable");
    }
    out = std::move(p);
    out_base = base;
    return Status::Ok();
}

std::string encode_receipt(const std::string& state, bool has_exit, int exit_code) {
    std::vector<std::pair<std::string, Json>> fields = {{"state", Json::make_string(state)}};
    if (has_exit) fields.emplace_back("exit", Json::make_int(exit_code));
    return json_dump(Json::make_object(std::move(fields)), false, false) + "\n";
}

bool set_receipt(const std::string& dir, const std::string& state, bool has_exit, int exit_code) {
    std::string tmpl = dir + "/.receipt-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    const int fd = ::mkstemp(buf.data());
    if (fd < 0) return false;
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    const std::string tmp_path(buf.data());
    const std::string body = encode_receipt(state, has_exit, exit_code);
    size_t sent = 0;
    bool ok = true;
    while (sent < body.size()) {
        const ssize_t n = ::write(fd, body.data() + sent, body.size() - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        sent += static_cast<size_t>(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (!ok || ::rename(tmp_path.c_str(), (dir + "/status").c_str()) != 0) {
        ::unlink(tmp_path.c_str());
        return false;
    }
    return true;
}

Status approved_snapshot(const std::string& dir, const std::string& actor, const std::string& tmp,
                         const std::map<std::string, std::string>& approved, std::string& out_script) {
    std::string raw;
    Status s = mcp_call({"mcp-call", dir, actor}, R"({"action":"inventory"})", raw);
    if (!s.ok()) return s;
    Json j;
    std::string err;
    if (!json_parse(raw, j, err) || j.kind != JsonKind::Object) {
        return Status::Error("invalid inventory json");
    }
    const Json* meta = j.find("_meta");
    const Json* hv_obj = (meta != nullptr) ? meta->find("hostvars") : nullptr;
    if (hv_obj == nullptr || hv_obj->kind != JsonKind::Object) {
        return Status::Error("invalid inventory hostvars");
    }
    Inventory inv;
    for (const auto& kv : hv_obj->obj) inv.hostvars[kv.first] = kv.second;
    auto read_group = [&](const char* gn, std::vector<std::string>& dst) {
        const Json* g = j.find(gn);
        const Json* hosts = (g != nullptr) ? g->find("hosts") : nullptr;
        if (hosts != nullptr && hosts->kind == JsonKind::Array) {
            for (const auto& h : hosts->arr) {
                if (h.kind == JsonKind::String) dst.push_back(h.str);
            }
        }
    };
    read_group("all", inv.all);
    read_group("bench", inv.bench);
    read_group("runner", inv.runner);
    read_group("services", inv.services);
    read_group("windows", inv.windows);

    std::map<std::string, std::string> hashes;
    s = host_hashes(inv, hashes);
    if (!s.ok()) return s;
    for (const auto& kv : approved) {
        auto it = hashes.find(kv.first);
        if (it == hashes.end() || it->second != kv.second) {
            return Status::Error("approved inventory no longer matches the catalog");
        }
    }
    for (auto it = inv.hostvars.begin(); it != inv.hostvars.end();) {
        if (approved.find(it->first) == approved.end()) it = inv.hostvars.erase(it);
        else ++it;
    }
    for (auto* g : {&inv.all, &inv.bench, &inv.runner, &inv.services, &inv.windows}) {
        g->erase(std::remove_if(g->begin(), g->end(),
                                [&](const std::string& h) { return approved.find(h) == approved.end(); }),
                 g->end());
    }
    const std::string catalog = json_dump(inv.to_json(), true, false);
    if (!write_file_mode(tmp + "/catalog.json", catalog, 0600)) {
        return Status::Error("failed to write catalog.json");
    }
    out_script = tmp + "/inventory";
    static constexpr const char* kReader =
        "#!/bin/sh\ncase \"$1\" in\n--list) exec /bin/cat \"$(/usr/bin/dirname \"$0\")/catalog.json\";;\n--host) echo '{}';;\n*) exit 2;;\nesac\n";
    if (!write_file_mode(out_script, kReader, 0700)) {
        return Status::Error("failed to write inventory script");
    }
    return Status::Ok();
}

bool run_capture_timeout(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                         const std::vector<std::string>& env,
                         std::chrono::steady_clock::time_point deadline, std::string& out) {
    int pipefd[2] = {-1, -1};
#ifdef __linux__
    if (::pipe2(pipefd, O_CLOEXEC) != 0) return false;
#else
    if (::pipe(pipefd) != 0) return false;
    (void)::fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
#endif
    const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    const pid_t pid = ::fork();
    if (pid < 0) {
        if (devnull >= 0) ::close(devnull);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        (void)::setpgid(0, 0);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) _exit(127);
        (void)::dup2(pipefd[1], STDOUT_FILENO);
        if (devnull >= 0) {
            (void)::dup2(devnull, STDIN_FILENO);
            (void)::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        std::vector<char*> c_args;
        c_args.push_back(const_cast<char*>(exe.c_str()));
        for (const auto& a : args) c_args.push_back(const_cast<char*>(a.c_str()));
        c_args.push_back(nullptr);
        std::vector<char*> c_env;
        for (const auto& e : env) c_env.push_back(const_cast<char*>(e.c_str()));
        c_env.push_back(nullptr);
        ::execve(exe.c_str(), c_args.data(), c_env.data());
        _exit(127);
    }
    if (devnull >= 0) ::close(devnull);
    ::close(pipefd[1]);
    (void)::fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
    out.clear();
    bool timed_out = false;
    bool eof = false;
    while (!eof) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timed_out = true;
            break;
        }
        const int rem_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        struct pollfd pfd {
            pipefd[0], POLLIN, 0
        };
        const int prc = ::poll(&pfd, 1, rem_ms > 0 ? rem_ms : 1);
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (prc == 0) {
            timed_out = true;
            break;
        }
        char buf[4096];
        while (true) {
            const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                eof = true;
                break;
            }
            if (n == 0) {
                eof = true;
                break;
            }
            out.append(buf, static_cast<size_t>(n));
        }
    }
    ::close(pipefd[0]);
    if (timed_out) (void)::kill(-pid, SIGKILL);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return !timed_out && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool file_exists(const std::string& p) {
    struct stat st {};
    return ::stat(p.c_str(), &st) == 0;
}

}  // namespace

bool targeted_playbooks(std::string_view output, const std::vector<std::string>& plays) {
    size_t seen = 0;
    bool matched = false;
    size_t pos = 0;
    while (pos <= output.size()) {
        size_t nl = output.find('\n', pos);
        if (nl == std::string_view::npos) nl = output.size();
        const std::string_view line = output.substr(pos, nl - pos);
        constexpr std::string_view hdr = "playbook: ";
        if (line.size() >= hdr.size() && line.substr(0, hdr.size()) == hdr) {
            const std::string_view path = line.substr(hdr.size());
            if (seen == plays.size() || path != plays[seen] || (seen > 0 && !matched)) return false;
            ++seen;
            matched = false;
        } else if (seen > 0) {
            constexpr std::string_view pfx = "    hosts (";
            if (line.size() > pfx.size() + 2 && line.substr(0, pfx.size()) == pfx &&
                line.substr(line.size() - 2) == "):") {
                const std::string_view num = line.substr(pfx.size(), line.size() - pfx.size() - 2);
                if (!num.empty() && num[0] >= '1' && num[0] <= '9') {
                    bool all_d = true;
                    for (char c : num) {
                        if (c < '0' || c > '9') { all_d = false; break; }
                    }
                    if (all_d) matched = true;
                }
            }
        }
        if (nl == output.size()) break;
        pos = nl + 1;
    }
    return seen == plays.size() && matched;
}

Status fleet_job(const std::string& dir, const std::string& actor, const std::string& scope, const McpRequest& q,
                 std::string& out) {
    if (!is_job_scope(scope) || !is_job_id(actor) || !is_job_name(q.name) || !is_job_id(q.run_id)) {
        return Status::Error("supply a profile name and a unique runId");
    }
    const std::string root = dir + "/runs";
    const std::string run_dir = root + "/" + actor + "/" + scope + "/" + q.name + "/" + q.run_id;
    if (q.action == "fleet apply") {
        JobProfile p;
        std::string base;
        Status ps = load_profile(dir, q.name, p, base);
        if (!ps.ok()) return ps;
        const std::string grant = p.missing(dir, actor, q.name);
        if (!grant.empty()) {
            return Status::Error(capabilities_refusal(parent_dir(dir), actor, grant));
        }
        if (!mkdir_p(run_dir, 0700)) return Status::Error("failed to create run directory");
    } else {
        struct stat st {};
        if (::stat(run_dir.c_str(), &st) != 0) return Status::Error("unknown fleet run");
    }
    const int lock_fd = ::open((run_dir + "/lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_fd < 0) return Status::Error(std::strerror(errno));

    int flock_rc = 0;
    while ((flock_rc = ::flock(lock_fd, LOCK_EX | LOCK_NB)) != 0 && errno == EINTR) {}
    const bool active = (flock_rc != 0 && errno == EWOULDBLOCK);
    if (flock_rc != 0 && !active) {
        const int saved = errno;
        ::close(lock_fd);
        return Status::Error(std::strerror(saved));
    }

    if (q.action == "fleet cancel" && active) {
        if (!write_file_mode(run_dir + "/cancel", "", 0600)) {
            ::close(lock_fd);
            return Status::Error("failed to write cancel marker");
        }
    }

    bool ne = false;
    std::string raw_status, rerr;
    if (read_file_bounded(run_dir + "/status", 65536, raw_status, ne, rerr)) {
        ::close(lock_fd);
        Json rj;
        if (!json_parse(raw_status, rj, rerr) || rj.kind != JsonKind::Object) {
            return Status::Error("invalid fleet status");
        }
        std::string st_str;
        bool has_exit = false;
        int exit_code = 0;
        if (const Json* v = rj.find_ci("state")) {
            if (v->kind == JsonKind::String) st_str = v->str;
        }
        if (const Json* v = rj.find_ci("exit")) {
            if (v->kind == JsonKind::Int) {
                has_exit = true;
                exit_code = static_cast<int>(v->int_val);
            }
        }
        if (!active && (st_str == "starting" || st_str == "running")) st_str = "interrupted";
        out = encode_receipt(st_str, has_exit, exit_code);
        return Status::Ok();
    }
    if (!ne) {
        ::close(lock_fd);
        return Status::Error(rerr);
    }
    if (active) {
        ::close(lock_fd);
        out = encode_receipt("starting", false, 0);
        return Status::Ok();
    }
    if (q.action != "fleet apply") {
        ::close(lock_fd);
        return Status::Error("unknown fleet run");
    }

    const int global_fd = ::open((root + "/fleet.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (global_fd < 0) {
        const int saved = errno;
        ::close(lock_fd);
        return Status::Error(std::strerror(saved));
    }
    while ((flock_rc = ::flock(global_fd, LOCK_EX | LOCK_NB)) != 0 && errno == EINTR) {}
    if (flock_rc != 0) {
        const int saved = errno;
        ::close(global_fd);
        ::close(lock_fd);
        if (saved == EWOULDBLOCK) {
            out = encode_receipt("busy", false, 0);
            return Status::Ok();
        }
        return Status::Error(std::strerror(saved));
    }

    if (!set_receipt(run_dir, "starting", false, 0)) {
        ::close(global_fd);
        ::close(lock_fd);
        return Status::Error("failed to write starting receipt");
    }
    const std::string exe = self_executable();
    if (exe.empty()) {
        ::close(global_fd);
        ::close(lock_fd);
        return Status::Error("cannot locate executable");
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        (void)set_receipt(run_dir, "failed", false, 0);
        ::close(global_fd);
        ::close(lock_fd);
        return Status::Error(std::strerror(errno));
    }
    if (pid == 0) {
        (void)::setsid();
        if (::chdir(run_dir.c_str()) != 0) _exit(127);
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)::dup2(devnull, STDIN_FILENO);
            (void)::dup2(devnull, STDOUT_FILENO);
            (void)::dup2(devnull, STDERR_FILENO);
            if (devnull > 4) ::close(devnull);
        }
        // Place lock_fd on fd 3 and global_fd on fd 4, clearing FD_CLOEXEC.
        if (lock_fd == 4 && global_fd == 3) {
            const int tmp = ::dup(lock_fd);
            ::dup2(global_fd, 4);
            ::dup2(tmp, 3);
            ::close(tmp);
        } else {
            if (lock_fd != 3) ::dup2(lock_fd, 3);
            if (global_fd != 4) ::dup2(global_fd, 4);
        }
        if (lock_fd > 4) ::close(lock_fd);
        if (global_fd > 4) ::close(global_fd);
        (void)::fcntl(3, F_SETFD, 0);
        (void)::fcntl(4, F_SETFD, 0);

        std::string worker = "fleet-worker";
        char* const c_args[] = {
            const_cast<char*>(exe.c_str()),
            const_cast<char*>(worker.c_str()),
            const_cast<char*>(dir.c_str()),
            const_cast<char*>(actor.c_str()),
            const_cast<char*>(scope.c_str()),
            const_cast<char*>(q.name.c_str()),
            const_cast<char*>(q.run_id.c_str()),
            nullptr,
        };
        char* const c_env[] = {const_cast<char*>("PATH=/usr/bin:/bin"), nullptr};
        ::execve(exe.c_str(), c_args, c_env);
        _exit(127);
    }

    ::close(global_fd);
    ::close(lock_fd);
    out = encode_receipt("starting", false, 0);
    return Status::Ok();
}

int work_fleet(const std::string& dir, const std::string& actor, const std::string& scope, const std::string& name,
               const std::string& id) {
    if (!is_job_scope(scope) || !is_job_id(actor) || !is_job_name(name) || !is_job_id(id)) {
        return 1;
    }
    struct stat st3 {}, st4 {};
    if (::fstat(3, &st3) != 0 || ::fstat(4, &st4) != 0) return 1;
    (void)::fcntl(3, F_SETFD, FD_CLOEXEC);
    (void)::fcntl(4, F_SETFD, FD_CLOEXEC);

    const std::string run_dir = dir + "/runs/" + actor + "/" + scope + "/" + name + "/" + id;
    std::string state = "failed";
    bool has_exit = false;
    int exit_code = 0;

    struct Guard {
        const std::string* run_dir;
        std::string* state;
        bool* has_exit;
        int* exit_code;
        std::string tmp_dir;
        ~Guard() {
            if (!tmp_dir.empty()) remove_all_dir(tmp_dir);
            (void)set_receipt(*run_dir, *state, *has_exit, *exit_code);
            ::close(3);
            ::close(4);
        }
    } guard{&run_dir, &state, &has_exit, &exit_code, ""};

    JobProfile p;
    std::string base;
    if (!load_profile(dir, name, p, base).ok()) return 1;

    auto allowed = [&]() { return p.missing(dir, actor, name).empty(); };
    if (!allowed()) {
        state = "revoked";
        return 0;
    }
    const std::string exe = self_executable();
    if (exe.empty()) return 1;
    const std::string bundle = parent_dir(parent_dir(exe)) + "/drivers/fleet";
    const auto plays_list = p.plays();
    std::vector<std::string> play_paths;
    for (const auto& pn : plays_list) {
        const std::string play = bundle + "/plays/" + pn + ".yml";
        if (!file_exists(play)) return 1;
        play_paths.push_back(play);
    }

    std::string tmpl = run_dir + "/work-XXXXXX";
    std::vector<char> tmp_buf(tmpl.begin(), tmpl.end());
    tmp_buf.push_back('\0');
    char* mk = ::mkdtemp(tmp_buf.data());
    if (mk == nullptr) return 1;
    const std::string tmp(mk);
    guard.tmp_dir = tmp;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(p.minutes);
    std::string inventory_file = base + "/inventory.yml";
    if (!p.approved_hosts.empty()) {
        if (!approved_snapshot(dir, actor, tmp, p.approved_hosts, inventory_file).ok()) {
            state = "inventory_changed";
            return 1;
        }
    }

    std::vector<std::string> base_args = {"-IB", "-m", "ansible.cli.playbook", "-i", inventory_file};
    const std::string vars = base + "/vars.json";
    bool vars_ne = false;
    std::string vars_err;
    if (owner_path(vars, false, vars_ne, vars_err)) {
        base_args.push_back("--extra-vars");
        base_args.push_back("@" + vars);
    } else if (!vars_ne) {
        return 1;
    }
    if (p.bootstrap()) {
        Json binding = Json::make_object({
            {"nexus_bootstrap_archive", Json::make_string(base + "/release.tar.gz")},
            {"nexus_bootstrap_digest", Json::make_string(p.release_sha256)},
            {"nexus_bootstrap_evidence", Json::make_string(base + "/release.evidence")},
        });
        base_args.push_back("--extra-vars");
        base_args.push_back(json_dump(binding, false, false));
    }

    const std::string py_exe = bundle + "/python/bin/python3.13";
    const std::vector<std::string> cmd_env = {
        "HOME=" + tmp,
        "TMPDIR=" + tmp,
        "PATH=/usr/bin:/bin",
        "LANG=C.UTF-8",
        "ANSIBLE_CONFIG=" + bundle + "/ansible.cfg",
        "ANSIBLE_COLLECTIONS_PATH=" + bundle + "/collections",
        "ANSIBLE_HOST_PATTERN_MISMATCH=error",
        "ANSIBLE_LOCALHOST_WARNING=False",
    };

    std::vector<std::string> list_args = base_args;
    list_args.push_back("--list-hosts");
    list_args.insert(list_args.end(), play_paths.begin(), play_paths.end());
    std::string hosts_out;
    if (!run_capture_timeout(py_exe, list_args, tmp, cmd_env, deadline, hosts_out) ||
        !targeted_playbooks(hosts_out, play_paths)) {
        state = "unmatched";
        return 1;
    }
    if (!allowed()) {
        state = "revoked";
        return 0;
    }
    if (file_exists(run_dir + "/cancel")) {
        state = "cancelled";
        return 0;
    }
    if (!set_receipt(run_dir, "running", false, 0)) return 1;

    std::vector<std::string> run_args = base_args;
    run_args.insert(run_args.end(), play_paths.begin(), play_paths.end());

    const pid_t pid = ::fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        (void)::setpgid(0, 0);
        if (::chdir(tmp.c_str()) != 0) _exit(127);
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)::dup2(devnull, STDIN_FILENO);
            (void)::dup2(devnull, STDOUT_FILENO);
            (void)::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        std::vector<char*> c_args;
        c_args.push_back(const_cast<char*>(py_exe.c_str()));
        for (const auto& a : run_args) c_args.push_back(const_cast<char*>(a.c_str()));
        c_args.push_back(nullptr);
        std::vector<char*> c_env;
        for (const auto& e : cmd_env) c_env.push_back(const_cast<char*>(e.c_str()));
        c_env.push_back(nullptr);
        ::execve(py_exe.c_str(), c_args.data(), c_env.data());
        _exit(127);
    }

    while (true) {
        int wst = 0;
        const pid_t w = ::waitpid(pid, &wst, WNOHANG);
        if (w == pid) {
            if (WIFEXITED(wst)) {
                has_exit = true;
                exit_code = WEXITSTATUS(wst);
                if (exit_code == 0 && state == "failed") state = "finished";
            } else if (WIFSIGNALED(wst)) {
                has_exit = true;
                exit_code = -1;
            }
            return (has_exit && exit_code == 0 && state == "finished") ? 0 : 1;
        }
        if (w < 0 && errno != EINTR) return 1;

        if (state != "cancelled" && state != "revoked") {
            if (std::chrono::steady_clock::now() >= deadline) {
                state = "timed_out";
                (void)::kill(-pid, SIGKILL);
            } else if (file_exists(run_dir + "/cancel")) {
                state = "cancelled";
                (void)::kill(-pid, SIGKILL);
            } else if (!allowed()) {
                state = "revoked";
                (void)::kill(-pid, SIGKILL);
            }
        }
        ::usleep(400000);
    }
}

}  // namespace nexus::config
