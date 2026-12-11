// nexus core, layer 5: held processes. held.h says what each call promises; CoreHeld.tla names each step.
#include "held/held.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#if !defined(_WIN32)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#endif

namespace nexus::core::held {

const char* const held_env_name = "NEXUS_CORE_HELD";

const char* state_name(State state) {
    switch (state) {
        case State::running: return "running"; case State::exited: return "exited";
        case State::retired: return "retired"; case State::lost: return "lost";
    }
    return "unknown";
}

bool env_buffer_has_held_token(const char* buf, std::size_t len, const std::string& token) {
    if (buf == nullptr || len == 0 || token.empty()) return false;
    const std::string needle = std::string(held_env_name) + "=" + token;
    std::size_t pos = 0;
    while (pos < len) {
        std::size_t end = pos;
        while (end < len && buf[end] != '\0') ++end;
        if (end - pos == needle.size() && std::memcmp(buf + pos, needle.data(), needle.size()) == 0) {
            return true;
        }
        pos = end + 1;
    }
    return false;
}

namespace {

Status refuse(Code code, const std::string& what) { return Status{code, 0, what}; }
bool has_nul(const std::string& s) { return s.find('\0') != std::string::npos; }
char ascii_up(char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c; }

std::string env_key(const std::string& entry) {
    std::size_t eq = entry.find('=');
    return eq == std::string::npos ? std::string() : entry.substr(0, eq);
}

bool starts_with_ci(const std::string& key, const char* pfx, std::size_t n, bool exact) {
    if (exact ? key.size() != n : key.size() < n) return false;
    for (std::size_t i = 0; i < n; ++i) if (ascii_up(key[i]) != pfx[i]) return false;
    return true;
}
bool is_held_key(const std::string& key) { return starts_with_ci(key, "NEXUS_CORE_HELD", 15, true); }
bool is_core_env_key(const std::string& key) { return starts_with_ci(key, "NEXUS_CORE_", 11, false); }

Status build_environment(bool inherit, const std::vector<std::string>& overrides, const std::string& token,
                         std::vector<std::string>& out) {
    out.clear();
    if (inherit) {
        for (const std::string& e : platform::environment_entries()) {
            const std::string key = env_key(e);
            if (!key.empty() && !is_held_key(key)) out.push_back(e);
        }
    }
    for (const std::string& e : overrides) {
        std::size_t eq = e.find('=');
        if (has_nul(e) || eq == std::string::npos || eq == 0) return refuse(Code::invalid, "spawn held: an environment entry is not NAME=value");
        const std::string key = e.substr(0, eq);
        if (is_held_key(key)) continue;
        auto eq_env = [](const std::string& a, const std::string& b) {
#if defined(_WIN32)
            if (a.size() != b.size()) return false;
            for (std::size_t i = 0; i < a.size(); ++i) if (ascii_up(a[i]) != ascii_up(b[i])) return false;
            return true;
#else
            return a == b;
#endif
        };
        bool replaced = false;
        for (std::string& cur : out) if (eq_env(env_key(cur), key) && (replaced = true)) { cur = e; break; }
        if (!replaced) out.push_back(e);
    }
    out.push_back(std::string(held_env_name) + "=" + token);
    return Status{};
}

#if defined(__linux__) || defined(__APPLE__)
void wait_pgrp_exit(pid_t p, int term_timeout_ms) {
    const int budget = std::max(0, term_timeout_ms);
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        if (::kill(-p, 0) != 0 && errno == ESRCH) return;
        const auto el = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
        if (el >= budget) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
#endif

#if defined(__linux__)
struct FdGuard {
    int fd = -1;
    FdGuard() = default;
    explicit FdGuard(int f) : fd(f) {}
    ~FdGuard() { if (fd >= 0) ::close(fd); }
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
    FdGuard(FdGuard&& o) noexcept : fd(o.fd) { o.fd = -1; }
    FdGuard& operator=(FdGuard&& o) noexcept {
        if (this != &o) {
            if (fd >= 0) ::close(fd);
            fd = o.fd;
            o.fd = -1;
        }
        return *this;
    }
};

struct ProcStatInfo {
    pid_t pgrp = 0;
    std::uint64_t starttime = 0;
};

bool read_proc_stat_info(pid_t target, ProcStatInfo& out) {
    const std::string path = "/proc/" + std::to_string(target) + "/stat";
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[4096];
    std::size_t total = 0;
    while (total + 1 < sizeof(buf)) {
        const ssize_t n = ::read(fd, buf + total, sizeof(buf) - 1 - total);
        if (n > 0) {
            total += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    ::close(fd);
    buf[total] = '\0';
    const std::string text(buf, total);
    const std::size_t rp = text.rfind(')');
    if (rp == std::string::npos || rp + 2 >= text.size()) return false;
    const char* cur = text.c_str() + rp + 1;
    while (*cur == ' ') ++cur;
    // After ')', field 0 is state, field 1 is ppid, field 2 is pgrp, field 19 is starttime.
    int idx = 0;
    bool got_pgrp = false, got_start = false;
    while (*cur != '\0') {
        const char* tok = cur;
        while (*cur != '\0' && *cur != ' ' && *cur != '\n') ++cur;
        if (idx == 2) {
            char* end = nullptr;
            const long v = std::strtol(tok, &end, 10);
            if (end != cur || v <= 0) return false;
            out.pgrp = static_cast<pid_t>(v);
            got_pgrp = true;
        } else if (idx == 19) {
            char* end = nullptr;
            const unsigned long long v = std::strtoull(tok, &end, 10);
            if (end != cur) return false;
            out.starttime = static_cast<std::uint64_t>(v);
            got_start = true;
            break;
        }
        while (*cur == ' ') ++cur;
        ++idx;
    }
    return got_pgrp && got_start;
}

bool read_proc_environ_has_token(pid_t target, const std::string& token) {
    const std::string env_path = "/proc/" + std::to_string(target) + "/environ";
    const int fd = ::open(env_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    std::string env_buf;
    static constexpr std::size_t kMaxEnvBytes = 256u * 1024u;
    char tmp[4096];
    while (env_buf.size() < kMaxEnvBytes) {
        const ssize_t n = ::read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            const std::size_t room = kMaxEnvBytes - env_buf.size();
            env_buf.append(tmp, std::min<std::size_t>(static_cast<std::size_t>(n), room));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    ::close(fd);
    return env_buffer_has_held_token(env_buf.data(), env_buf.size(), token);
}

bool open_and_verify_linux_target(pid_t target_pid, pid_t expected_pgrp, const std::string& token,
                                  bool require_token, bool& out_has_token, int& out_pidfd, bool& out_enosys) {
    out_has_token = false;
    out_pidfd = -1;
    out_enosys = false;
    // Open pidfd BEFORE reading /proc/<pid>/stat start time to close the PID-reuse race window.
#ifdef SYS_pidfd_open
    const int pfd = static_cast<int>(::syscall(SYS_pidfd_open, target_pid, 0));
    if (pfd < 0) {
        if (errno == ENOSYS) {
            out_enosys = true;
        } else {
            return false;
        }
    } else {
        (void)::fcntl(pfd, F_SETFD, FD_CLOEXEC);
        out_pidfd = pfd;
    }
#else
    out_enosys = true;
#endif
    FdGuard guard(out_pidfd);
    ProcStatInfo st1{};
    if (!read_proc_stat_info(target_pid, st1) || st1.pgrp != expected_pgrp) return false;
    out_has_token = read_proc_environ_has_token(target_pid, token);
    if (require_token && !out_has_token) return false;
    ProcStatInfo st2{};
    if (!read_proc_stat_info(target_pid, st2) || st2.starttime != st1.starttime || st2.pgrp != expected_pgrp) return false;
    out_pidfd = guard.fd;
    guard.fd = -1;
    return true;
}

std::vector<pid_t> collect_pgrp_members_linux(pid_t target_pgrp, pid_t exclude_pid, pid_t own_pid) {
    std::vector<pid_t> out;
    DIR* dir = ::opendir("/proc");
    if (dir == nullptr) return out;
    while (struct dirent* ent = ::readdir(dir)) {
        const char* s = ent->d_name;
        if (*s < '1' || *s > '9') continue;
        char* end = nullptr;
        const long v = std::strtol(s, &end, 10);
        if (end == s || *end != '\0' || v <= 1) continue;
        const pid_t cand = static_cast<pid_t>(v);
        if (cand == exclude_pid || cand == own_pid) continue;
        ProcStatInfo st{};
        if (read_proc_stat_info(cand, st) && st.pgrp == target_pgrp) out.push_back(cand);
    }
    ::closedir(dir);
    return out;
}

void terminate_pidfds_linux(const std::vector<FdGuard>& fds, pid_t pgrp, int term_timeout_ms) {
    if (fds.empty()) return;
    bool send_enosys = false;
    auto send_sig = [&](int fd, int sig) {
#ifdef SYS_pidfd_send_signal
        if (::syscall(SYS_pidfd_send_signal, fd, sig, nullptr, 0) < 0 && errno == ENOSYS) send_enosys = true;
#else
        (void)fd;
        (void)sig;
        send_enosys = true;
#endif
    };
    for (const FdGuard& g : fds) send_sig(g.fd, SIGTERM);
    if (send_enosys) {
        (void)::kill(-pgrp, SIGTERM);
        wait_pgrp_exit(pgrp, term_timeout_ms);
        (void)::kill(-pgrp, SIGKILL);
        return;
    }
    auto all_exited = [](const std::vector<FdGuard>& v) -> bool {
        for (const FdGuard& g : v) {
            struct pollfd pf{g.fd, POLLIN, 0};
            const int r = ::poll(&pf, 1, 0);
            if (r == 0) return false;
            if (r < 0 && errno != EINTR) return false;
            if (r > 0 && (pf.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) == 0) return false;
        }
        return true;
    };
    const int budget = std::max(0, term_timeout_ms);
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        if (all_exited(fds)) return;
        const auto el = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
        if (el >= budget) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (const FdGuard& g : fds) send_sig(g.fd, SIGKILL);
}
#elif defined(__APPLE__)
bool read_apple_proc_has_token(pid_t target, const std::string& token) {
    static constexpr std::size_t kMaxEnvBytes = 256u * 1024u;
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<int>(target)};
    std::size_t sz = 0;
    if (::sysctl(mib, 3, nullptr, &sz, nullptr, 0) != 0 || sz == 0 || sz > kMaxEnvBytes) return false;
    std::string env_buf(sz, '\0');
    if (::sysctl(mib, 3, env_buf.data(), &sz, nullptr, 0) != 0) return false;
    env_buf.resize(sz);
    return env_buffer_has_held_token(env_buf.data(), env_buf.size(), token);
}
#endif

void terminate_verified_orphan(std::int64_t pid, const std::string& token, int term_timeout_ms) {
#if defined(__linux__) || defined(__APPLE__)
    if (pid <= 1 || token.empty()) return;
    const pid_t p = static_cast<pid_t>(pid);
    if (static_cast<std::int64_t>(p) != pid) return;
    const pid_t own_pid = ::getpid();
    const pid_t own_pgid = ::getpgrp();
    const pid_t own_sid = ::getsid(0);
    // Never signal our own process, process group, or session.
    if (p == own_pid || p == own_pgid || (own_sid > 0 && p == own_sid)) return;

    const pid_t pg = ::getpgid(p);
    if (pg >= 0 && pg != p) return;  // Alive PID belongs to another process group; never signal.
    if (pg < 0 && errno != ESRCH) return;
    const bool leader_alive = (pg == p);

#if defined(__linux__)
    if (leader_alive) {
        bool has_token = false;
        int leader_fd = -1;
        bool leader_enosys = false;
        if (open_and_verify_linux_target(p, p, token, true, has_token, leader_fd, leader_enosys)) {
            FdGuard leader_guard(leader_fd);
            if (leader_enosys) {
                (void)::kill(-p, SIGTERM);
                wait_pgrp_exit(p, term_timeout_ms);
                (void)::kill(-p, SIGKILL);
                return;
            }
            std::vector<FdGuard> group_fds;
            group_fds.push_back(std::move(leader_guard));
            for (pid_t m : collect_pgrp_members_linux(p, p, own_pid)) {
                bool m_tok = false;
                int mfd = -1;
                bool m_enosys = false;
                if (open_and_verify_linux_target(m, p, token, false, m_tok, mfd, m_enosys) && mfd >= 0) {
                    group_fds.push_back(FdGuard(mfd));
                } else if (mfd >= 0) {
                    ::close(mfd);
                }
            }
            terminate_pidfds_linux(group_fds, p, term_timeout_ms);
            return;
        }
        if (leader_fd >= 0) ::close(leader_fd);
        // If leader is still alive (e.g. token mismatch), never touch it; only fall through if it just died.
        if (::getpgid(p) >= 0 || errno != ESRCH) return;
    }

    // Leader p already died (ESRCH): verify surviving members of PGID p so they don't escape.
    const std::vector<pid_t> members = collect_pgrp_members_linux(p, 0, own_pid);
    if (members.empty()) return;
    bool any_token_verified = false;
    bool any_enosys = false;
    std::vector<FdGuard> group_fds;
    for (pid_t m : members) {
        bool m_tok = false;
        int mfd = -1;
        bool m_enosys = false;
        if (open_and_verify_linux_target(m, p, token, false, m_tok, mfd, m_enosys)) {
            if (m_tok) any_token_verified = true;
            if (m_enosys) {
                any_enosys = true;
            } else if (mfd >= 0) {
                group_fds.push_back(FdGuard(mfd));
            }
        } else if (mfd >= 0) {
            ::close(mfd);
        }
    }
    if (!any_token_verified) return;
    if (any_enosys) {
        (void)::kill(-p, SIGTERM);
        wait_pgrp_exit(p, term_timeout_ms);
        (void)::kill(-p, SIGKILL);
        return;
    }
    terminate_pidfds_linux(group_fds, p, term_timeout_ms);
#elif defined(__APPLE__)
    bool verified = false;
    if (leader_alive) {
        verified = read_apple_proc_has_token(p, token);
    } else {
        int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PGRP, static_cast<int>(p)};
        std::size_t bytes = 0;
        if (::sysctl(mib, 4, nullptr, &bytes, nullptr, 0) == 0 && bytes > 0) {
            std::vector<kinfo_proc> procs(bytes / sizeof(kinfo_proc) + 4);
            bytes = procs.size() * sizeof(kinfo_proc);
            if (::sysctl(mib, 4, procs.data(), &bytes, nullptr, 0) == 0) {
                const std::size_t count = bytes / sizeof(kinfo_proc);
                for (std::size_t i = 0; i < count; ++i) {
                    const pid_t m = procs[i].kp_proc.p_pid;
                    if (m > 1 && m != own_pid && read_apple_proc_has_token(m, token)) {
                        verified = true;
                        break;
                    }
                }
            }
        }
    }
    if (!verified) return;

    (void)::kill(-p, SIGTERM);
    wait_pgrp_exit(p, term_timeout_ms);
    (void)::kill(-p, SIGKILL);
#endif
#else
    (void)pid; (void)token; (void)term_timeout_ms;
#endif
}
}  // namespace

Manager::~Manager() { (void)shutdown(); }

Manager::Entry* Manager::find(HeldId id) {
    for (Entry& e : entries_) if (e.record.id == id) return &e;
    return nullptr;
}
const Manager::Entry* Manager::find(HeldId id) const {
    for (const Entry& e : entries_) if (e.record.id == id) return &e;
    return nullptr;
}

Status Manager::lookup(const char* op, HeldId id, Entry*& out) {
    if ((out = find(id)) != nullptr) return Status{};
    for (const auto& rm : retired_meta_) if (rm.id == id) return refuse(Code::closed, std::string(op) + " held " + std::to_string(id) + ": retired");
    return refuse(Code::not_found, std::string(op) + " held " + std::to_string(id) + ": not found");
}

HeldInfo Manager::info_of(const Entry& e) {
    HeldInfo info{e.record, e.lent_epoch, e.exit_delivered, {}};
    info.channels.reserve(e.channels.size());
    for (const Channel& c : e.channels) info.channels.push_back({c.target_fds, c.name});
    return info;
}

void Manager::notify(Step step, HeldId id, const Entry* e) const {
    if (observer_ == nullptr) return;
    if (e == nullptr) { observer_->seen(step, id, nullptr); return; }
    HeldInfo info = info_of(*e);
    observer_->seen(step, id, &info);
}

Status Manager::persist_record(const HeldRecord& r) { return table_ == nullptr ? Status{} : table_->upsert(r); }

Status Manager::next_token(std::string& out) {
    out.clear();
    unsigned char rnd[24] = {};
    if (csprng_fail_test_) return refuse(Code::os, "spawn held: CSPRNG failed minting adopt_token");
    if (Status s = platform::random_bytes(rnd, sizeof rnd); !s.ok())
        return refuse(s.code == Code::ok ? Code::os : s.code, "spawn held: CSPRNG failed minting adopt_token");
    static const char hex[] = "0123456789abcdef";
    out.reserve(sizeof rnd * 2);
    for (unsigned char b : rnd) { out.push_back(hex[(b >> 4) & 0xfu]); out.push_back(hex[b & 0xfu]); }
    return Status{};
}

Status Manager::open(HeldTable* table, Observer* observer) {
    if (Status s = shutdown(); !s.ok() && s.code != Code::busy) return s;
    entries_.clear(); retired_meta_.clear(); table_ = table; observer_ = observer;
    app_epoch_ = 0; app_connected_ = false;
    if (table_ == nullptr) { core_epoch_ = 1; next_id_ = 1; notify(Step::open, 0, nullptr); return Status{}; }
    HeldSnapshot snap;
    Status s = table_->load(snap); if (!s.ok()) return s;
    core_epoch_ = snap.last_core_epoch + 1;
    HeldId max_id = 0;
    for (const HeldRecord& r : snap.records) {
        if (r.id == 0) return refuse(Code::invalid, "held open: persisted record id 0 is invalid");
        if (r.id > max_id) max_id = r.id;
    }
    next_id_ = snap.next_id > max_id ? snap.next_id : max_id + 1;
    if (next_id_ == 0) next_id_ = 1;
    if (!(s = table_->save_meta(next_id_, core_epoch_)).ok()) return s;
    for (const HeldRecord& r : snap.records) {
        Entry e; e.record = r; e.from_prior_core = true;
        entries_.push_back(std::move(e));
    }
    notify(Step::open, 0, nullptr);
    for (Entry& e : entries_) {
        if (e.record.state != State::running) continue;
        // Terminate any still-alive orphaned process group from the crashed core after token verification (core.md M6).
        terminate_verified_orphan(e.record.pid, e.record.token, term_timeout_ms_);
        HeldRecord next = e.record; next.state = State::lost; next.has_exit_status = false;
        if (!(s = persist_record(next)).ok()) return s;
        e.record = std::move(next);
        notify(Step::reconcile, e.record.id, &e);
    }
    return Status{};
}

Status Manager::terminate_and_wait(Entry& e, ExitStatus* out_st) {
    if (e.reaped_pending) { if (out_st) *out_st = e.pending_exit; return Status{}; }
    auto poll_bounded = [&](int budget_ms, ExitStatus& st) -> bool {
        if (e.record.id != 0 && e.record.id == unreapable_id_test_) {
            if (budget_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(std::min(budget_ms, 5)));
            return false;
        }
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            bool ended = false;
            if (!e.process.running()) return false;
            if (e.process.poll(ended, st).ok() && ended) return true;
            const auto el = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            if (el >= budget_ms) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    ExitStatus st{};
    if (poll_bounded(0, st)) { e.reaped_pending = true; e.pending_exit = st; if (out_st) *out_st = st; return Status{}; }
    (void)e.process.soft_terminate();
    if (poll_bounded(std::max(0, term_timeout_ms_), st)) { e.reaped_pending = true; e.pending_exit = st; if (out_st) *out_st = st; return Status{}; }
    Status ks = e.process.kill_group();
    if (poll_bounded(std::max(0, kill_timeout_ms_), st)) { e.reaped_pending = true; e.pending_exit = st; if (out_st) *out_st = st; return Status{}; }
    e.process.abandon_unreaped();
    e.channels.clear(); e.lent_epoch = 0; e.exit_delivered = false; e.reaped_pending = false;
    e.record.state = State::lost; e.record.has_exit_status = false;
    (void)persist_record(e.record);
    return !ks.ok() ? ks : refuse(Code::busy, "stop held: child unreaped after SIGKILL deadline");
}

Status Manager::shutdown() {
    Status first_err;
    for (Entry& e : entries_) {
        if ((e.record.state == State::running && e.process.running()) || e.reaped_pending) {
            ExitStatus st{};
            Status ts = terminate_and_wait(e, &st);
            if (ts.ok()) {
                HeldRecord next = e.record; next.state = State::exited; next.has_exit_status = true; next.exit_status = st;
                Status ps = persist_record(next);
                if (ps.ok()) { e.record = std::move(next); e.reaped_pending = false; }
                else if (first_err.ok()) first_err = ps;
            } else if (first_err.ok()) first_err = ts;
        }
        e.channels.clear(); e.lent_epoch = 0; e.exit_delivered = false;
    }
    app_connected_ = false;
    return first_err;
}

Status Manager::begin_app(Epoch& out_app_epoch) {
    app_connected_ = true; out_app_epoch = ++app_epoch_;
    for (Entry& e : entries_) { e.lent_epoch = 0; e.exit_delivered = false; }
    notify(Step::app_begin, out_app_epoch, nullptr);
    return Status{};
}

Status Manager::disconnect_app() {
    if (!app_connected_) return refuse(Code::closed, "disconnect_app: no active application epoch");
    app_connected_ = false;
    for (Entry& e : entries_) { e.lent_epoch = 0; e.exit_delivered = false; }
    notify(Step::app_disconnect, app_epoch_, nullptr);
    return Status{};
}

Status Manager::spawn(SpawnRequest& request, HeldInfo& out) {
    if (!app_connected_) return refuse(Code::closed, "spawn held: no active application server");
    if (request.argv.empty() || request.argv[0].empty()) return refuse(Code::invalid, "spawn held: no program");
    std::vector<int> seen_fds;
    for (const ChannelSpec& c : request.channels) {
        if (c.target_fds.empty() || c.held_handle.valid() != c.child_handle.valid())
            return refuse(Code::invalid, "spawn held: invalid channel specification");
        if (c.held_handle.valid() && (!platform::handle_open(c.held_handle.get()) || !platform::handle_open(c.child_handle.get())))
            return refuse(Code::invalid, "spawn held: closed caller handle");
        for (int fd : c.target_fds) {
            if (fd < 0) return refuse(Code::invalid, "spawn held: negative descriptor");
            for (int p : seen_fds) if (p == fd) return refuse(Code::invalid, "spawn held: duplicate descriptor");
            seen_fds.push_back(fd);
        }
    }
    std::string token;
    Status s = next_token(token); if (!s.ok()) return s;
    platform::SpawnOptions opts{request.argv, false, {}, request.directory, {}, {}};
    if (!(s = build_environment(request.inherit_environment, request.environment, token, opts.environment)).ok()) return s;

    std::vector<Handle> fresh_held(request.channels.size()), fresh_child(request.channels.size());
    for (std::size_t i = 0; i < request.channels.size(); ++i) {
        const ChannelSpec& spec = request.channels[i];
        platform::native_handle ch_raw = spec.child_handle.get();
        if (!spec.held_handle.valid()) {
            if (!(s = platform::local_pair(fresh_held[i], fresh_child[i])).ok()) return s;
            ch_raw = fresh_child[i].get();
        }
        for (int fd : spec.target_fds) opts.handles.push_back({fd, ch_raw});
    }
    const HeldId id = next_id_;
    if (table_ != nullptr && !(s = table_->save_meta(id + 1, core_epoch_)).ok()) return s;

    platform::Process process;
    s = platform::Process::spawn(opts, process);
    fresh_child.clear();
    if (!s.ok()) { if (table_ != nullptr) (void)table_->save_meta(id, core_epoch_); return s; }

    Entry entry;
    entry.record = {id, core_epoch_, token, process.pid(), request.kind, request.argv, State::running, false, {}};
    entry.process = std::move(process);
    if (!(s = persist_record(entry.record)).ok()) {
        (void)terminate_and_wait(entry, nullptr);
        if (table_ != nullptr) (void)table_->save_meta(id, core_epoch_);
        return s;
    }
    ++next_id_;
    for (std::size_t i = 0; i < request.channels.size(); ++i) {
        ChannelSpec& spec = request.channels[i];
        Handle h = spec.held_handle.valid() ? std::move(spec.held_handle) : std::move(fresh_held[i]);
        spec.child_handle.reset();
        entry.channels.push_back({spec.target_fds, spec.name, std::move(h)});
    }
    entries_.push_back(std::move(entry));
    out = info_of(entries_.back());
    notify(Step::spawn, id, &entries_.back());
    return Status{};
}

Status Manager::poll_entry(Entry& e) {
    if (e.record.state != State::running) return Status{};
    if (!e.reaped_pending) {
        bool ended = false; ExitStatus st{};
        Status s = e.process.poll(ended, st);
        if (!s.ok() || !ended) return s;
        e.reaped_pending = true; e.pending_exit = st;
    }
    HeldRecord next = e.record; next.state = State::exited; next.has_exit_status = true; next.exit_status = e.pending_exit;
    if (Status ps = persist_record(next); !ps.ok()) return ps;
    e.record = std::move(next); e.reaped_pending = false;
    return Status{};
}

Status Manager::poll(HeldId id, HeldInfo& out) {
    Entry* e = nullptr;
    Status s = lookup("poll", id, e); if (!s.ok()) return s;
    if (e->record.state == State::running) {
        if (!(s = poll_entry(*e)).ok()) return s;
        notify(e->record.state == State::exited ? Step::poll_exited : Step::poll_alive, id, e);
    } else if (e->record.state == State::retired || e->record.state == State::lost) {
        return refuse(Code::closed, "poll held " + std::to_string(id) + ": " + state_name(e->record.state));
    }
    out = info_of(*e);
    return Status{};
}

Status Manager::poll_all() {
    for (Entry& e : entries_) {
        if (e.record.state != State::running) continue;
        if (Status s = poll_entry(e); !s.ok()) return s;
        notify(e.record.state == State::exited ? Step::poll_exited : Step::poll_alive, e.record.id, &e);
    }
    return Status{};
}

Status Manager::adopt(const AdoptRequest& req, HeldInfo& out) {
    if (!app_connected_) return refuse(Code::closed, "adopt held: no active application server");
    Entry* e = find(req.id);
    if (e == nullptr) { notify(Step::adopt_refused, req.id, nullptr); return refuse(Code::not_found, "adopt held: not found"); }
    if (e->record.state == State::lost || e->record.state == State::retired || e->from_prior_core || e->record.core_epoch != core_epoch_) {
        notify(Step::adopt_refused, req.id, e);
        return refuse(Code::closed, "adopt held: stale or finalized held record");
    }
    auto ct_eq = [](const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        unsigned char diff = 0;
        for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
        return diff == 0;
    };
    if (req.token.empty() || !ct_eq(req.token, e->record.token)) { notify(Step::adopt_refused, req.id, e); return refuse(Code::invalid, "adopt held: identity token mismatch"); }
    if (req.expected_pid > 0 && req.expected_pid != e->record.pid) { notify(Step::adopt_refused, req.id, e); return refuse(Code::invalid, "adopt held: process id mismatch"); }
    if (Status s = poll_entry(*e); !s.ok()) return s;
    out = info_of(*e); notify(Step::adopt_ok, req.id, e);
    return Status{};
}

Status Manager::reclaim(HeldId id) {
    if (!app_connected_) return refuse(Code::closed, "reclaim held: no active application server");
    Entry* e = nullptr;
    if (Status s = lookup("reclaim", id, e); !s.ok()) return s;
    if (e->record.state == State::retired || e->record.state == State::lost || e->lent_epoch != app_epoch_)
        return refuse(Code::closed, "reclaim held: not lent to active application epoch");
    e->lent_epoch = 0; e->exit_delivered = false;
    notify(Step::reclaim, id, e);
    return Status{};
}

Status Manager::lend(HeldId id, const Handle& connection, LendResult& out) {
    out = LendResult{};
    if (!app_connected_) return refuse(Code::closed, "lend held: no active application server");
    if (!connection.valid() || !platform::handle_open(connection.get())) return refuse(Code::invalid, "lend held: invalid connection handle");
    return lend_via(id, [&](std::size_t, platform::native_handle h) { return platform::send_handle(connection, h); }, out);
}

Status Manager::lend_via(HeldId id, const HandleSender& send_one, LendResult& out, const ExitNotifier& notify_exit) {
    out = LendResult{};
    if (!app_connected_) return refuse(Code::closed, "lend held: no active application server");
    if (!send_one) return refuse(Code::invalid, "lend held: invalid handle sender");
    Entry* e = nullptr;
    Status s = lookup("lend", id, e); if (!s.ok()) return s;
    out.info = info_of(*e);
    if (e->record.state == State::retired || e->record.state == State::lost || e->from_prior_core) {
        notify(Step::lend_refused, id, e);
        return refuse(Code::closed, "lend held: no descriptors available");
    }
    if (e->lent_epoch == app_epoch_) {
        notify(Step::lend_refused, id, e);
        return refuse(Code::busy, "lend held: already lent to active application epoch");
    }
    for (const Channel& ch : e->channels) {
        if (!ch.handle.valid() || !platform::handle_open(ch.handle.get())) {
            notify(Step::lend_refused, id, e);
            return refuse(Code::closed, "lend held: channel descriptor closed");
        }
    }
    if (!(s = poll_entry(*e)).ok()) return s;
    std::size_t sent = 0;
    for (const Channel& ch : e->channels) {
        if (!(s = (fail_lend_at_test_ >= 0 && static_cast<int>(sent) == fail_lend_at_test_ ? refuse(Code::os, "lend fault") : send_one(sent, ch.handle.get()))).ok()) {
            if (sent > 0) { e->lent_epoch = app_epoch_; out.handles_sent = sent; out.info = info_of(*e); notify(Step::lend_refused, id, e); }
            return s;
        }
        ++sent;
    }
    bool exit_sent = e->exit_delivered;
    if (e->record.state == State::exited && !e->exit_delivered) {
        if (notify_exit) {
            if (!(s = notify_exit(info_of(*e))).ok()) {
                e->lent_epoch = app_epoch_;
                e->exit_delivered = false;
                out.handles_sent = sent;
                out.info = info_of(*e);
                out.exit_delivered = false;
                notify(Step::lend_refused, id, e);
                return s;
            }
        }
        exit_sent = true;
    }
    e->lent_epoch = app_epoch_;
    e->exit_delivered = exit_sent;
    out.info = info_of(*e); out.handles_sent = sent; out.exit_delivered = e->exit_delivered;
    notify(Step::lend, id, e);
    return Status{};
}

Status Manager::mark_exit_delivered(HeldId id) {
    if (!app_connected_) return refuse(Code::closed, "mark_exit_delivered: no active application server");
    Entry* e = nullptr;
    Status s = lookup("mark_exit_delivered", id, e);
    if (!s.ok()) return s;
    if (e->record.state != State::exited) {
        return refuse(Code::invalid, "mark_exit_delivered: held process has not exited");
    }
    e->exit_delivered = true;
    return Status{};
}

Status Manager::stop(HeldId id, ExitStatus& out) {
    Entry* e = nullptr;
    if (Status s = lookup("stop", id, e); !s.ok()) return s;
    if (e->record.state != State::running) {
        if (e->record.has_exit_status) out = e->record.exit_status;
        notify(Step::stop_refused, id, e);
        return refuse(Code::closed, "stop held: already " + std::string(state_name(e->record.state)));
    }
    if (!e->reaped_pending) {
        if (Status ts = terminate_and_wait(*e, &out); !ts.ok()) return ts;
    } else out = e->pending_exit;
    HeldRecord next = e->record; next.state = State::exited; next.has_exit_status = true; next.exit_status = out;
    if (Status ps = persist_record(next); !ps.ok()) return ps;
    e->record = std::move(next); e->reaped_pending = false;
    notify(Step::stop, id, e);
    return Status{};
}

Status Manager::retire(HeldId id) {
    for (const auto& rm : retired_meta_) if (rm.id == id) return refuse(Code::closed, "retire held: already retired");
    Entry* e = nullptr;
    Status s = lookup("retire", id, e); if (!s.ok()) return s;
    if (e->record.state == State::running) return refuse(Code::busy, "retire held: child still running");
    if (e->record.state == State::retired) return refuse(Code::closed, "retire held: already retired");
    if (table_ != nullptr && !(s = table_->remove(id)).ok()) return s;
    e->channels.clear(); e->lent_epoch = 0; e->exit_delivered = false; e->record.state = State::retired;
    e->record.token.clear(); e->record.kind.clear(); e->record.argv.clear();
    notify(Step::retire, id, e);
    HeldRecord meta = e->record;
    for (auto it = entries_.begin(); it != entries_.end(); ++it) if (&(*it) == e) { entries_.erase(it); break; }
    retired_meta_.push_back(std::move(meta));
    while (retired_meta_.size() > kMaxRetiredMeta) retired_meta_.pop_front();
    return Status{};
}

Status Manager::prune_lost() {
    std::vector<HeldId> lost_ids;
    for (const Entry& e : entries_) {
        if (e.record.state == State::lost) lost_ids.push_back(e.record.id);
    }
    Status first_err;
    for (HeldId id : lost_ids) {
        Status rs = retire(id);
        if (!rs.ok() && first_err.ok()) first_err = rs;
    }
    return first_err;
}

Status Manager::get(HeldId id, HeldInfo& out) const {
    if (const Entry* e = find(id)) { out = info_of(*e); return Status{}; }
    for (const auto& rm : retired_meta_) if (rm.id == id) { out = HeldInfo{rm, 0, false, {}}; return Status{}; }
    return refuse(Code::not_found, "held " + std::to_string(id) + ": not found");
}

std::vector<HeldInfo> Manager::list() const {
    std::vector<HeldInfo> out; out.reserve(entries_.size());
    for (const Entry& e : entries_) out.push_back(info_of(e));
    return out;
}

Status check_install_origin(const std::string& marker, std::int64_t caller_pgid, const HeldSnapshot* snapshot,
                            bool core_live, const std::vector<std::int64_t>& ancestors, std::int64_t core_pid,
                            bool ancestry_verified, std::int64_t caller_sid, bool has_core_fd) {
    if (!marker.empty()) return refuse(Code::invalid, "NEXUS_CORE_* marker set: core install refused inside nexus process tree");
    if (!ancestry_verified) return refuse(Code::invalid, "process ancestry unverified: core install refused fail-closed");
    if (has_core_fd) return refuse(Code::invalid, "caller holds open core descriptor: core install refused");
    if (core_live && core_pid < 0) return refuse(Code::busy, "live core lock holder pid unverified: core install refused");
    if (core_live && core_pid > 0) {
        if (caller_pgid == core_pid || (caller_sid > 0 && caller_sid == core_pid))
            return refuse(Code::invalid, "caller shares process group or session with live core: core install refused");
        for (std::int64_t ap : ancestors)
            if (ap == core_pid) return refuse(Code::invalid, "caller descends from live nexus core process: core install refused");
    }
    if (core_live && snapshot != nullptr) {
        for (const HeldRecord& rec : snapshot->records) {
            if (rec.core_epoch != snapshot->last_core_epoch || rec.state != State::running || rec.pid <= 0) continue;
            if ((caller_pgid > 0 && rec.pid == caller_pgid) || (caller_sid > 0 && rec.pid == caller_sid))
                return refuse(Code::invalid, "process group or session matches live held nexus child: core install refused");
            const std::int64_t rsid = caller_sid > 0 ? platform::process_session_id(rec.pid) : 0;
            if (caller_sid > 0 && rsid > 0 && rsid == rec.pid && caller_sid == rsid)
                return refuse(Code::invalid, "controlling session matches live held nexus child: core install refused");
            for (std::int64_t ap : ancestors)
                if (ap == rec.pid) return refuse(Code::invalid, "caller descends from live held nexus child: core install refused");
        }
    }
    return Status{};
}

Status check_live_install_origin(const std::string& root, HeldTable* table, Observer* held_observer) {
    auto deny = [&](const Status& s) { if (held_observer) held_observer->seen(Step::install_refused, 0, nullptr); return s; };
    static const char* const kSessionEnvs[] = {
        held_env_name, "NEXUS_SESSION", "NEXUS_SESSION_ID", "NEXUS_CONNECTION",
        "NEXUS_WORK_SOCKET", "NEXUS_WORK_ROUTES", "NEXUS_GIT_GRANT", "NEXUS_BUS_AI", "NEXUS_AI", "NEXUS_AGENT", "NEXUS_PARENT", "NEXUS_CHILD"};
    std::string marker, val;
    for (const char* name : kSessionEnvs) {
        if (platform::environment_value(name, val) && !val.empty()) { marker = name; break; }
    }
    if (marker.empty()) {
        for (const std::string& e : platform::environment_entries()) {
            const std::string k = env_key(e);
            if (!k.empty() && is_core_env_key(k) && !starts_with_ci(k, "NEXUS_CORE_HOME", 15, true) && !starts_with_ci(k, "NEXUS_CORE_HEADLESS", 19, true) && e.size() > k.size() + 1) { marker = e; break; }
        }
    }
    bool any_live = false;
    std::vector<std::int64_t> live_pids;
    for (const char* lk : {"/boot.lock", "/service.lock", "/supervisor.lock"}) {
        bool h = false; std::int64_t p = 0;
        Status ls = platform::read_lock_holder_pid(root + lk, h, p);
        if (!ls.ok()) return deny(refuse(Code::busy, "install origin check failed closed reading lock: " + ls.what));
        if (h) { any_live = true; live_pids.push_back(p > 0 ? p : -1); }
    }
    HeldSnapshot snap; bool has_snap = false;
    if (any_live && table != nullptr) {
        if (Status ts = table->load(snap); !ts.ok()) return deny(refuse(Code::busy, "install origin check failed closed while core live: " + ts.what));
        has_snap = true;
    }
    std::vector<std::int64_t> ancestors;
    const Status as = platform::ancestor_pids(ancestors);
    const bool anc_ok = as.ok();
    ancestors.insert(ancestors.begin(), platform::current_process_id());
    const std::int64_t pgid = platform::process_group_id(), sid = platform::process_session_id(0);
    const bool open_fd = platform::has_open_path_under(root);
    if (live_pids.empty()) live_pids.push_back(0);
    for (std::int64_t cpid : live_pids) {
        Status origin = check_install_origin(marker, pgid, has_snap ? &snap : nullptr, any_live, ancestors, cpid, anc_ok, sid, open_fd);
        if (!origin.ok()) return deny(origin);
    }
    if (held_observer) held_observer->seen(Step::install_allowed, 0, nullptr);
    return Status{};
}

Status install(const std::string& root, const std::string& executable, std::string& id, HeldTable* table,
               boot::Observer* boot_observer, Observer* held_observer) {
    if (Status s = check_live_install_origin(root, table, held_observer); !s.ok()) return s;
    return boot::install(root, executable, id, boot_observer);
}

}  // namespace nexus::core::held
