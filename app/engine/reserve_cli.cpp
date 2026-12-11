#include "app/engine/reserve_cli.h"

#include "app/engine/jobs_store.h"
#include "app/store/store.h"

#include <cstdlib>
#include <filesystem>
#if !defined(_WIN32)
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace nexus::app::engine {

namespace {

bool parse_strict_int(const std::string& s, int& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') return false;
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) return false;
    out = static_cast<int>(v);
    return true;
}

const char* kReserveUsage =
    "usage: nexus-engine reserve <status|acquire|renew|release|set> --state-dir <dir> [options]\n"
    "  status [--owner <name>]\n"
    "  acquire --owner <name> [--slots <n>] [--exclusive] [--minutes <m>] [--job]\n"
    "  renew   --owner <name> --lease <token> [--minutes <m>]\n"
    "  release --owner <name> --lease <token>\n"
    "  set     --slots <n> [--principal <name>]\n";

}  // namespace

namespace {

bool ensure_state_dir_0700(const std::string& state_dir, std::string& out_err) {
#if !defined(_WIN32)
    std::string clean = state_dir;
    while (clean.size() > 1 && clean.back() == '/') clean.pop_back();
    const std::filesystem::path leaf(clean);
    const std::filesystem::path parent = leaf.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            out_err = "nexus-engine reserve: failed to create parent state dir: " + ec.message() + "\n";
            return false;
        }
    }
    if (::mkdir(clean.c_str(), 0700) != 0 && errno != EEXIST) {
        out_err = "nexus-engine reserve: failed to create state dir: " + std::string(std::strerror(errno)) + "\n";
        return false;
    }
    return true;
#else
    std::error_code ec;
    std::filesystem::create_directories(state_dir, ec);
    if (ec) {
        out_err = "nexus-engine reserve: failed to create state dir: " + ec.message() + "\n";
        return false;
    }
    return true;
#endif
}

}  // namespace

namespace {

#if !defined(_WIN32)
struct ScopedFd {
    int fd = -1;
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ~ScopedFd() {
        if (fd >= 0) ::close(fd);
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
};

bool is_owner_0700_dir_fd(int fd, struct stat* out_st = nullptr) noexcept {
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return false;
    if (::geteuid() != st.st_uid) return false;
    if ((st.st_mode & 0077) != 0) return false;
    if (out_st != nullptr) *out_st = st;
    return true;
}
#endif

}  // namespace

bool StateDirOwnerReserveCaps::granted(const std::string& principal, const std::string& capability) const {
    if (principal.empty() || capability != "reserve.set" || locked_store_fd_ < 0) return false;
#if !defined(_WIN32)
    if (!is_owner_0700_dir_fd(locked_store_fd_)) return false;
    ScopedFd parent_fd(::openat(locked_store_fd_, "..", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    return is_owner_0700_dir_fd(parent_fd.fd);
#else
    // Fail closed on Windows until ACL-based owner-only verification is implemented.
    return false;
#endif
}

int run_reserve_cli(const std::vector<std::string>& args, const std::string& state_dir_arg,
                    jobs::Clock& clock, std::string& out_stdout, std::string& out_stderr,
                    jobs::CapabilityChecker* caps, bool allow_state_dir_owner_caps) {
    out_stdout.clear();
    out_stderr.clear();

    if (args.empty()) {
        out_stderr = kReserveUsage;
        return 2;
    }

    const std::string verb = args[0];
    if (verb == "-h" || verb == "--help" || verb == "help") {
        out_stdout = kReserveUsage;
        return 0;
    }
    if (verb != "status" && verb != "acquire" && verb != "renew" && verb != "release" && verb != "set") {
        out_stderr = "nexus-engine reserve: unknown subcommand '" + verb + "'\n" + kReserveUsage;
        return 2;
    }

    std::string state_dir = state_dir_arg;
    jobs::ReserveRequest req;
    req.action = verb;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto need_val = [&](const char* flag, std::string& dst) -> bool {
            if (i + 1 >= args.size()) {
                out_stderr = std::string("nexus-engine reserve: ") + flag + " requires a value\n";
                return false;
            }
            dst = args[++i];
            return true;
        };
        if (a == "--state-dir") {
            if (!need_val("--state-dir", state_dir)) return 2;
        } else if (a == "--owner") {
            if (!need_val("--owner", req.owner)) return 2;
        } else if (a == "--principal") {
            if (!need_val("--principal", req.principal)) return 2;
        } else if (a == "--lease") {
            if (!need_val("--lease", req.lease)) return 2;
        } else if (a == "--slots") {
            std::string raw;
            if (!need_val("--slots", raw)) return 2;
            int v = 0;
            if (!parse_strict_int(raw, v) || v < 1 || v > jobs::kMaxReserveCapacity) {
                out_stderr = "nexus-engine reserve: --slots must be 1.." + std::to_string(jobs::kMaxReserveCapacity) + "\n";
                return 2;
            }
            req.slots = v;
            req.has_slots = true;
        } else if (a == "--minutes") {
            std::string raw;
            if (!need_val("--minutes", raw)) return 2;
            int v = 0;
            if (!parse_strict_int(raw, v) || v < jobs::kMinReserveMinutes || v > jobs::kMaxReserveMinutes) {
                out_stderr = "nexus-engine reserve: --minutes must be " + std::to_string(jobs::kMinReserveMinutes) +
                             ".." + std::to_string(jobs::kMaxReserveMinutes) + "\n";
                return 2;
            }
            req.minutes = v;
            req.has_minutes = true;
        } else if (a == "--exclusive") {
            req.exclusive = true;
            req.has_exclusive = true;
        } else if (a == "--job") {
            req.job = true;
        } else {
            out_stderr = "nexus-engine reserve: unknown flag '" + a + "'\n";
            return 2;
        }
    }

    if (state_dir.empty()) {
        out_stderr = "nexus-engine reserve: --state-dir is required\n";
        return 2;
    }
    if ((verb == "acquire" || verb == "renew" || verb == "release") && req.owner.empty()) {
        out_stderr = "nexus-engine reserve " + verb + ": --owner is required\n";
        return 2;
    }
    if ((verb == "renew" || verb == "release") && req.lease.empty()) {
        out_stderr = "nexus-engine reserve " + verb + ": --lease is required\n";
        return 2;
    }
    if (verb == "set" && !req.has_slots) {
        out_stderr = "nexus-engine reserve set: --slots is required\n";
        return 2;
    }

    if (!ensure_state_dir_0700(state_dir, out_stderr)) {
        return 1;
    }

    auto fs = store::make_os_fs();
    std::unique_ptr<store::Store> st;
    store::OpenOptions store_opts;
    store_opts.create_if_missing = true;

#if !defined(_WIN32)
    ScopedFd verified_dir_fd;
    ScopedFd verified_store_fd;
    struct stat verified_dir_st{};
    struct stat verified_store_st{};
    const bool enforce_owner_fd = (verb == "set" && caps == nullptr && allow_state_dir_owner_caps);
    if (enforce_owner_fd) {
        std::string clean = state_dir;
        while (clean.size() > 1 && clean.back() == '/') clean.pop_back();
        verified_dir_fd.fd = ::open(clean.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (!is_owner_0700_dir_fd(verified_dir_fd.fd, &verified_dir_st)) {
            out_stderr =
                "nexus-engine reserve set: refused (state dir must be a non-symlink directory owned by effective uid with mode 0700)\n";
            return 1;
        }
        if (::mkdirat(verified_dir_fd.fd, "store", 0700) != 0 && errno != EEXIST) {
            out_stderr = "nexus-engine reserve set: failed to create store dir: " +
                         std::string(std::strerror(errno)) + "\n";
            return 1;
        }
        verified_store_fd.fd = ::openat(verified_dir_fd.fd, "store", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (!is_owner_0700_dir_fd(verified_store_fd.fd, &verified_store_st)) {
            out_stderr =
                "nexus-engine reserve set: refused (store dir must be a non-symlink directory owned by effective uid with mode 0700)\n";
            return 1;
        }
        store_opts.adopt_lock_fd = verified_store_fd.fd;
    }
#else
    if (verb == "set" && caps == nullptr && allow_state_dir_owner_caps) {
        out_stderr = "nexus-engine reserve set: refused (Windows owner capability check not implemented)\n";
        return 1;
    }
#endif

    const store::Status st_open = store::Store::open(*fs, state_dir + "/store", store_opts, st);
    if (!st_open.is_ok()) {
        out_stderr = "nexus-engine reserve: A2 Store::open failed: " + st_open.message() + "\n";
        return 1;
    }

#if !defined(_WIN32)
    if (enforce_owner_fd) {
        // Re-verify the exact descriptor Store locked matches the verified store + parent inodes (zero path re-resolution).
        struct stat locked_st{};
        struct stat locked_parent_st{};
        const int lock_fd = st->lock_descriptor();
        ScopedFd locked_parent_fd(lock_fd >= 0 ? ::openat(lock_fd, "..", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
                                               : -1);
        if (!is_owner_0700_dir_fd(lock_fd, &locked_st) ||
            !is_owner_0700_dir_fd(locked_parent_fd.fd, &locked_parent_st) ||
            locked_st.st_dev != verified_store_st.st_dev || locked_st.st_ino != verified_store_st.st_ino ||
            locked_parent_st.st_dev != verified_dir_st.st_dev || locked_parent_st.st_ino != verified_dir_st.st_ino) {
            out_stderr = "nexus-engine reserve set: refused (locked store descriptor mismatch)\n";
            return 1;
        }
    }
#endif

    // Never persist raw lease tokens to reserve-audit.jsonl.
    class RedactingReserveAuditSink final : public jobs::AuditSink {
    public:
        explicit RedactingReserveAuditSink(jobs::AuditSink& inner) : inner_(inner) {}
        jobs::Status append(const jobs::AuditRecord& record) override {
            jobs::AuditRecord scrubbed = record;
            if (scrubbed.kind == jobs::AuditKind::reserve_acquire ||
                scrubbed.kind == jobs::AuditKind::reserve_renew ||
                scrubbed.kind == jobs::AuditKind::reserve_release) {
                scrubbed.subject = "[redacted-lease]";
            }
            return inner_.append(scrubbed);
        }
        std::vector<jobs::AuditRecord> all() const override { return inner_.all(); }
    private:
        jobs::AuditSink& inner_;
    };

#if !defined(_WIN32)
    class FdAuditSink final : public jobs::AuditSink {
    public:
        explicit FdAuditSink(int fd) : fd_(fd) {}
        jobs::Status append(const jobs::AuditRecord& record) override {
            if (!cache_.empty() && record.seq <= cache_.back().seq) {
                return jobs::Status{jobs::Code::invalid, 0, "audit: non-monotonic sequence"};
            }
            auto sanitize = [](const std::string& in) {
                std::string out;
                out.reserve(in.size());
                for (char c : in) out.push_back((c == '\t' || c == '\n' || c == '\r') ? ' ' : c);
                return out;
            };
            const std::string line =
                std::to_string(record.seq) + "\t" + std::to_string(record.timestamp) + "\t" +
                jobs::audit_kind_name(record.kind) + "\t" + sanitize(record.actor) + "\t" +
                sanitize(record.subject) + "\t" + sanitize(record.outcome) + "\t" +
                sanitize(record.detail) + "\n";
            std::size_t written = 0;
            while (written < line.size()) {
                const ssize_t n = ::write(fd_, line.data() + written, line.size() - written);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    return jobs::Status{jobs::Code::os, errno, "audit: write failed"};
                }
                written += static_cast<std::size_t>(n);
            }
            (void)::fsync(fd_);
            cache_.push_back(record);
            return jobs::Status{};
        }
        std::vector<jobs::AuditRecord> all() const override { return cache_; }

    private:
        int fd_ = -1;
        std::vector<jobs::AuditRecord> cache_;
    };

    ScopedFd fallback_audit_dir_fd;
    int audit_dir_fd = verified_dir_fd.fd;
    if (audit_dir_fd < 0) {
        const int lock_fd = st->lock_descriptor();
        fallback_audit_dir_fd.fd =
            lock_fd >= 0 ? ::openat(lock_fd, "..", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
        audit_dir_fd = fallback_audit_dir_fd.fd;
    }
    ScopedFd audit_fd(audit_dir_fd >= 0
                          ? ::openat(audit_dir_fd, "reserve-audit.jsonl",
                                     O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600)
                          : -1);
    struct stat audit_st{};
    if (audit_fd.fd < 0 || ::fstat(audit_fd.fd, &audit_st) != 0 || !S_ISREG(audit_st.st_mode) ||
        audit_st.st_uid != ::geteuid() || (audit_st.st_mode & 0077) != 0) {
        out_stderr =
            "nexus-engine reserve: refused (reserve-audit.jsonl must be a non-symlink regular file owned by effective uid with mode 0600)\n";
        return 1;
    }
    FdAuditSink raw_audit_sink(audit_fd.fd);
#else
    jobs::FileAuditSink raw_audit_sink(state_dir + "/reserve-audit.jsonl");
#endif

    A2ReserveStore rstore(*st);
    RedactingReserveAuditSink audit_sink(raw_audit_sink);
    jobs::AuditLog audit(clock, &audit_sink);
    std::unique_ptr<StateDirOwnerReserveCaps> owned_caps;
    jobs::CapabilityChecker* effective_caps = caps;
    if (effective_caps == nullptr && allow_state_dir_owner_caps) {
        owned_caps = std::make_unique<StateDirOwnerReserveCaps>(st->lock_descriptor());
        effective_caps = owned_caps.get();
    }
    jobs::ReservePool pool(clock, audit, &rstore, effective_caps);
    if (const auto lst = pool.load(); !lst.ok()) {
        out_stderr = "nexus-engine reserve: load failed: " + lst.what + "\n";
        return 1;
    }

    const bool status_has_owner = (verb == "status" && !req.owner.empty());
    if (verb == "status" && req.owner.empty()) {
        // ReservePool::execute requires a non-empty owner; use a non-matching observer name
        // so stale leases are still expired and capacity/available counts remain authoritative.
        req.owner = "_status_observer";
    }

    jobs::ReserveReply reply;
    const auto exec_st = pool.execute(req, reply);
    if (reply.exit_code_hint == jobs::kReserveNoSlotExit) {
        out_stdout = "state=busy available=" + std::to_string(reply.available) +
                     "/" + std::to_string(reply.capacity) + "\n";
        return jobs::kReserveNoSlotExit;
    }
    if (!exec_st.ok()) {
        out_stderr = "nexus-engine reserve " + verb + " failed: " + exec_st.what + "\n";
        return 1;
    }

    if (verb == "status") {
        const auto active_count = pool.active_leases().size();
        out_stdout = "state=status capacity=" + std::to_string(reply.capacity) +
                     " available=" + std::to_string(reply.available) +
                     " active=" + std::to_string(active_count) + "\n";
        if (status_has_owner && reply.has_lease) {
            // Print only the caller's own lease summary, never raw lease tokens or other owners' leases.
            out_stdout += "lease owner=" + reply.your_lease.owner +
                          " slots=" + std::to_string(reply.your_lease.slots) +
                          " exclusive=" + (reply.your_lease.exclusive ? "1" : "0") +
                          " expires=" + std::to_string(reply.your_lease.expires_unix) + "\n";
        }
        return 0;
    }
    if (verb == "set") {
        out_stdout = "state=" + reply.state + " capacity=" + std::to_string(reply.capacity) +
                     " available=" + std::to_string(reply.available) + "\n";
        return 0;
    }
    if (reply.has_lease) {
        out_stdout = "state=" + reply.state +
                     " lease=" + reply.your_lease.token +
                     " owner=" + reply.your_lease.owner +
                     " slots=" + std::to_string(reply.your_lease.slots) +
                     " expires=" + std::to_string(reply.your_lease.expires_unix) +
                     " available=" + std::to_string(reply.available) +
                     "/" + std::to_string(reply.capacity) + "\n";
        return 0;
    }
    out_stdout = "state=" + reply.state + " available=" + std::to_string(reply.available) +
                 "/" + std::to_string(reply.capacity) + "\n";
    return 0;
}

}  // namespace nexus::app::engine
