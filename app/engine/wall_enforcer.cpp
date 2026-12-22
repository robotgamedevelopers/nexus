#include "app/engine/wall_enforcer.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <vector>
#if defined(__linux__)
#include <sys/mman.h>
#endif

namespace nexus::app::engine {

using core::platform::Code;
using core::platform::Status;
namespace fs = std::filesystem;

namespace {

std::string canonical_clean(const std::string& raw) {
    if (raw.empty()) return {};
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(raw), ec);
    if (ec) p = fs::path(raw).lexically_normal();
    std::string s = p.generic_string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

bool is_same_or_under(const std::string& path, const std::string& base) {
    if (path.empty() || base.empty()) return false;
    if (path == base) return true;
    if (base == "/") return !path.empty() && path[0] == '/';
    return path.size() > base.size() &&
           path.compare(0, base.size(), base) == 0 &&
           path[base.size()] == '/';
}

bool overlaps_forbidden(const std::string& path, const std::string& forbidden) {
    // Refuse if `path` is equal to, inside, or an ancestor of `forbidden` (granting a parent of vault/store
    // would grant access to vault/store itself!).
    return is_same_or_under(path, forbidden) || is_same_or_under(forbidden, path);
}

bool is_valid_single_segment(const std::string& s) {
    if (s.empty() || s == "." || s == "..") return false;
    for (unsigned char c : s) {
        if (c == '/' || c == '\\' || c == '\0' || c < 0x20u || c == 0x7Fu) return false;
    }
    return true;
}

bool has_sensitive_cred_segment(const std::string& path) {
    const std::string c = canonical_clean(path);
    auto has_suffix_or_infix = [&](const std::string& seg) -> bool {
        const std::size_t pos = c.find(seg);
        if (pos == std::string::npos) return false;
        const std::size_t end = pos + seg.size();
        return end == c.size() || c[end] == '/';
    };
    return has_suffix_or_infix("/.ssh") ||
           has_suffix_or_infix("/.config/nova-bus") ||
           has_suffix_or_infix("/.config/nova-secrets");
}

#if defined(__linux__)
bool is_trusted_helper(const std::string& path, std::string* reason) {
    if (path.empty()) return false;
    std::error_code ec;
    const fs::path resolved = fs::canonical(fs::path(path), ec);
    if (ec) {
        if (reason) *reason = "helper binary not found or unresolvable: " + path;
        return false;
    }
    const uid_t my_uid = ::geteuid();
    struct stat st{};
    if (::stat(resolved.c_str(), &st) != 0) {
        if (reason) *reason = "stat failed on helper binary";
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        if (reason) *reason = "helper binary is not a regular file";
        return false;
    }
    if (::access(resolved.c_str(), X_OK) != 0) {
        if (reason) *reason = "helper binary is not executable";
        return false;
    }
    if (st.st_uid != 0 && st.st_uid != my_uid) {
        if (reason) *reason = "helper binary is not owned by root or engine uid";
        return false;
    }
    if ((st.st_mode & 0022) != 0) {
        if (reason) *reason = "helper binary is group- or other-writable";
        return false;
    }

    // Walk every ancestor directory up to "/": every ancestor must be owned by root or my_uid and
    // non-group/other-writable, EXCEPT a root-owned sticky directory (e.g. /tmp 01777) is allowed
    // only when its immediate child along the path is owned by root or my_uid and not group/other-writable.
    fs::path cur = resolved.parent_path();
    uid_t child_uid = st.st_uid;
    mode_t child_mode = st.st_mode;
    while (!cur.empty()) {
        struct stat dst{};
        if (::stat(cur.c_str(), &dst) != 0 || !S_ISDIR(dst.st_mode)) {
            if (reason) *reason = "helper parent directory stat failed: " + cur.string();
            return false;
        }
        if (dst.st_uid != 0 && dst.st_uid != my_uid) {
            if (reason) *reason = "helper parent directory not owned by root or engine uid: " + cur.string();
            return false;
        }
        if ((dst.st_mode & 0022) != 0) {
            const bool safe_sticky_root =
                (dst.st_uid == 0) && ((dst.st_mode & S_ISVTX) != 0) &&
                (child_uid == 0 || child_uid == my_uid) && ((child_mode & 0022) == 0);
            if (!safe_sticky_root) {
                if (reason) *reason = "helper parent directory is writable without root sticky protection: " + cur.string();
                return false;
            }
        }
        child_uid = dst.st_uid;
        child_mode = dst.st_mode;
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return true;
}

int make_plan_memfd(const std::string& encoded) {
    const int mfd = ::memfd_create("nxwall-plan", MFD_CLOEXEC);
    if (mfd < 0) return -1;
    std::size_t off = 0;
    while (off < encoded.size()) {
        const ssize_t n = ::write(mfd, encoded.data() + off, encoded.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(mfd);
            return -1;
        }
        off += static_cast<std::size_t>(n);
    }
    if (::lseek(mfd, 0, SEEK_SET) != 0) {
        ::close(mfd);
        return -1;
    }
    return mfd;
}

int pick_free_target_fd(const std::vector<core::held::ChannelSpec>& channels) {
    for (int cand = 3; cand < 1024; ++cand) {
        bool used = false;
        for (const auto& c : channels) {
            if (std::find(c.target_fds.begin(), c.target_fds.end(), cand) != c.target_fds.end()) {
                used = true;
                break;
            }
        }
        if (!used) return cand;
    }
    return -1;
}
#endif

// A whole decimal TCP port, 1-65535: no sign, no spaces, no names ("ephemeral" has no v2 wall form yet).
bool parse_tcp_port(const std::string& tok, std::uint16_t& out) {
    if (tok.empty() || tok.size() > 5) return false;
    unsigned v = 0;
    for (char c : tok) {
        if (c < '0' || c > '9') return false;
        v = v * 10u + static_cast<unsigned>(c - '0');
    }
    if (v == 0 || v > 65535u) return false;
    out = static_cast<std::uint16_t>(v);
    return true;
}

}  // namespace

PlatformWallEnforcer::PlatformWallEnforcer(std::string state_dir, std::string wall_exec_bin)
    : state_dir_(std::move(state_dir)), wall_exec_bin_(std::move(wall_exec_bin)) {
    std::error_code ec;
    if (!state_dir_.empty()) {
        fs::create_directories(fs::path(state_dir_) / "tmp", ec);
        fs::create_directories(fs::path(state_dir_) / "work", ec);
    }
}

std::string PlatformWallEnforcer::resolve_wall_exec_bin(std::string* refusal_reason) const {
#if defined(__linux__)
    if (!wall_exec_bin_.empty()) {
        if (is_trusted_helper(wall_exec_bin_, refusal_reason)) return wall_exec_bin_;
        // Explicit override failed trust check: refuse immediately without falling back!
        return {};
    }
    char exe_buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (n > 0) {
        exe_buf[n] = '\0';
        const fs::path exe_dir = fs::path(exe_buf).parent_path();
        const fs::path cand1 = exe_dir / "nexus-wall-exec";
        if (is_trusted_helper(cand1.string(), refusal_reason)) return cand1.string();
        const fs::path cand2 = exe_dir.parent_path() / "nexus-wall-exec";
        if (is_trusted_helper(cand2.string(), refusal_reason)) return cand2.string();
    }
#if defined(NEXUS_WALL_EXEC_BIN)
    if (is_trusted_helper(NEXUS_WALL_EXEC_BIN, refusal_reason)) return NEXUS_WALL_EXEC_BIN;
#endif
#else
    (void)refusal_reason;
#endif
    return {};
}

Status PlatformWallEnforcer::validate_policy_paths(const wall::WallPolicySpec& pspec,
                                                   const std::string& account_home) const {
    const std::string c_state = canonical_clean(state_dir_);
    const std::string c_home = canonical_clean(account_home);

    std::vector<std::string> forbidden_state;
    if (!c_state.empty()) {
        forbidden_state.push_back(c_state + "/vault");
        forbidden_state.push_back(c_state + "/store");
        forbidden_state.push_back(c_state + "/audit");
        forbidden_state.push_back(c_state + "/link");
        forbidden_state.push_back(c_state + "/bus");
    }

    auto check_path = [&](const std::string& raw, bool is_write) -> Status {
        if (raw.empty()) return Status{};
        const std::string c = canonical_clean(raw);
        if (!c_state.empty()) {
            if (c == c_state) {
                return Status{Code::invalid, 0, "wall refused: cannot grant server state_dir root: " + raw};
            }
            for (const std::string& forb : forbidden_state) {
                if (overlaps_forbidden(c, forb)) {
                    return Status{Code::invalid, 0,
                                  "wall refused: path touches forbidden server state floor: " + raw};
                }
            }
        }
        if (is_write) {
            if (!c_home.empty() && c == c_home) {
                return Status{Code::invalid, 0, "wall refused: cannot grant account_home root as write path"};
            }
            if (has_sensitive_cred_segment(c)) {
                return Status{Code::invalid, 0,
                              "wall refused: sensitive credential directory cannot be writable: " + raw};
            }
        }
        return Status{};
    };

    if (Status s = check_path(pspec.ai_home, true); !s.ok()) return s;
    if (Status s = check_path(pspec.cwd, false); !s.ok()) return s;
    for (const std::string& w : pspec.extra_write_dirs) {
        if (Status s = check_path(w, true); !s.ok()) return s;
    }
    for (const std::string& r : pspec.extra_read_dirs) {
        if (Status s = check_path(r, false); !s.ok()) return s;
    }
    return Status{};
}

Status PlatformWallEnforcer::wrap_with_plan(const wall::WallPolicySpec& pspec,
                                            std::vector<std::string>& argv,
                                            core::held::SpawnRequest* held_req,
                                            std::vector<int>* driver_preserve_fds,
                                            std::vector<std::string>* out_env) const {
    if (argv.empty()) {
        return Status{Code::invalid, 0, "wall refused: empty command argv"};
    }
    const wall::HostCapabilities host = wall::probe_host_wall();
    const wall::WallPlan plan = wall::build_plan(pspec, host);
    if (!plan.ok()) {
        const std::string reason =
            plan.refusals.empty() ? "plan rejected" : (plan.refusals[0].code + ": " + plan.refusals[0].detail);
        return Status{Code::invalid, 0, "wall refused: " + reason};
    }
    if (plan.unwalled) {
        return Status{Code::invalid, 0, "wall refused: non-admin process cannot run unwalled"};
    }

#if defined(__APPLE__)
    (void)held_req;
    (void)driver_preserve_fds;
    if (plan.os == wall::TargetOS::macos) {
        std::vector<std::string> wrapped;
        wrapped.push_back("/usr/bin/sandbox-exec");
        wrapped.push_back("-p");
        wrapped.push_back(plan.darwin.profile_text);
        for (const std::string& kv : plan.darwin.params) {
            wrapped.push_back("-D");
            wrapped.push_back(kv);
        }
        wrapped.push_back("--");
        wrapped.push_back(plan.resolved_command);
        for (std::size_t i = 1; i < argv.size(); ++i) wrapped.push_back(argv[i]);
        argv = std::move(wrapped);
        if (out_env != nullptr) *out_env = plan.env;
        return Status{};
    }
#elif defined(__linux__)
    if (plan.os == wall::TargetOS::linux_os) {
        std::string trust_reason;
        const std::string helper = resolve_wall_exec_bin(&trust_reason);
        if (helper.empty()) {
            return Status{Code::invalid, 0,
                          "wall refused: untrusted or missing nexus-wall-exec helper: " + trust_reason};
        }
        // Preserve caller-requested fds >= 3 (dial_fds / held channels) across nexus-wall-exec close-all;
        // the wall plan memfd itself is added AFTER this so it is always closed before execve.
        wall::LinuxWallPlan linux_plan = plan.linux_plan;
        if (held_req != nullptr) {
            for (const auto& ch : held_req->channels) {
                for (int tfd : ch.target_fds) {
                    if (tfd >= 3) linux_plan.keep_fds.push_back(tfd);
                }
            }
        } else if (driver_preserve_fds != nullptr) {
            for (int pfd : *driver_preserve_fds) {
                if (pfd >= 3) linux_plan.keep_fds.push_back(pfd);
            }
        }
        std::string encoded;
        std::string ser_err;
        if (!wall::serialize_linux_plan(linux_plan, encoded, &ser_err)) {
            return Status{Code::invalid, 0, "wall refused: " + ser_err};
        }
        const int mfd = make_plan_memfd(encoded);
        if (mfd < 0) {
            return Status{Code::os, errno, "wall refused: failed to create plan memfd"};
        }
        int child_plan_fd = -1;
        if (held_req != nullptr) {
            child_plan_fd = pick_free_target_fd(held_req->channels);
            if (child_plan_fd < 0) {
                ::close(mfd);
                return Status{Code::invalid, 0, "wall refused: no free target fd for --plan-fd"};
            }
            const int dup_fd = ::fcntl(mfd, F_DUPFD_CLOEXEC, 3);
            if (dup_fd < 0) {
                ::close(mfd);
                return Status{Code::os, errno, "wall refused: dup plan memfd failed"};
            }
            held_req->channels.push_back({{child_plan_fd}, std::string(jobs::kWallPlanChannel),
                                          core::platform::Handle(mfd),
                                          core::platform::Handle(dup_fd)});
        } else if (driver_preserve_fds != nullptr) {
            child_plan_fd = mfd;
            driver_preserve_fds->push_back(mfd);
        } else {
            ::close(mfd);
            return Status{Code::invalid, 0, "wall refused: no fd carrier for --plan-fd"};
        }

        std::vector<std::string> wrapped;
        wrapped.push_back(helper);
        wrapped.push_back("--plan-fd");
        wrapped.push_back(std::to_string(child_plan_fd));
        wrapped.push_back("--");
        wrapped.push_back(plan.resolved_command);
        for (std::size_t i = 1; i < argv.size(); ++i) wrapped.push_back(argv[i]);
        argv = std::move(wrapped);
        if (out_env != nullptr) *out_env = plan.env;
        return Status{};
    }
#else
    (void)held_req;
    (void)driver_preserve_fds;
    (void)out_env;
#endif
    return Status{Code::invalid, 0, "wall refused: unsupported host OS"};
}

Status PlatformWallEnforcer::ensure_seat_tmp_dir(const std::string& seat_name,
                                                 std::string& out_tmp_dir) const {
    if (!is_valid_single_segment(seat_name)) {
        return Status{Code::invalid, 0, "wall refused: invalid seat_name"};
    }
    if (state_dir_.empty()) {
        return Status{Code::invalid, 0, "wall refused: empty state_dir"};
    }
    const fs::path tmp_root = fs::path(state_dir_) / "tmp";
    const fs::path seat_tmp = tmp_root / seat_name;
#if !defined(_WIN32)
    auto open_verified_0700_dir = [](int dirfd, const char* name, int& out_fd) -> Status {
        if (dirfd == AT_FDCWD) {
            if (::mkdir(name, 0700) != 0 && errno != EEXIST) {
                return Status{Code::os, errno, "wall refused: mkdir failed"};
            }
        } else {
            if (::mkdirat(dirfd, name, 0700) != 0 && errno != EEXIST) {
                return Status{Code::os, errno, "wall refused: mkdirat failed"};
            }
        }
        int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
        flags |= O_CLOEXEC;
#endif
        const int fd = (dirfd == AT_FDCWD) ? ::open(name, flags) : ::openat(dirfd, name, flags);
        if (fd < 0) {
            return Status{Code::invalid, errno, "wall refused: per-seat tmp directory is a symlink or inaccessible"};
        }
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
            ::close(fd);
            return Status{Code::invalid, 0, "wall refused: per-seat tmp directory ownership/type check failed"};
        }
        if (::fchmod(fd, 0700) != 0) {
            const int err = errno;
            ::close(fd);
            return Status{Code::os, err, "wall refused: fchmod 0700 failed on per-seat tmp directory"};
        }
        out_fd = fd;
        return Status{};
    };
    int root_fd = -1;
    if (Status rs = open_verified_0700_dir(AT_FDCWD, tmp_root.c_str(), root_fd); !rs.ok()) return rs;
    int seat_fd = -1;
    const Status ss = open_verified_0700_dir(root_fd, seat_name.c_str(), seat_fd);
    ::close(root_fd);
    if (!ss.ok()) return ss;
    ::close(seat_fd);
#else
    std::error_code ec;
    fs::create_directories(seat_tmp, ec);
    if (ec) return Status{Code::os, 0, "wall refused: failed to create per-seat tmp_dir"};
#endif
    out_tmp_dir = seat_tmp.string();
    return Status{};
}

Status PlatformWallEnforcer::build_driver_policy(const drivers::SessionConfig& scfg,
                                                 const drivers::WallOptions& wopts,
                                                 wall::WallPolicySpec& pspec) const {
    pspec = wall::WallPolicySpec{};
    pspec.role = wall::SeatRole::ai;
    pspec.admin_unwalled = false;
    pspec.seat_name = !scfg.ai_name.empty() ? scfg.ai_name : scfg.session_id;
    if (!is_valid_single_segment(pspec.seat_name)) {
        return Status{Code::invalid, 0, "wall refused: invalid seat_name"};
    }

    std::string seat_tmp_dir;
    if (Status ts = ensure_seat_tmp_dir(pspec.seat_name, seat_tmp_dir); !ts.ok()) {
        return ts;
    }

    std::string real_login_home;
    if (!core::platform::environment_value("HOME", real_login_home) ||
        real_login_home.empty() || !fs::path(real_login_home).is_absolute()) {
        real_login_home.clear();
#if !defined(_WIN32)
        struct passwd pwd{};
        struct passwd* pw_res = nullptr;
        std::vector<char> pw_buf(4096, 0);
        if (::getpwuid_r(::geteuid(), &pwd, pw_buf.data(), pw_buf.size(), &pw_res) == 0 &&
            pw_res != nullptr && pw_res->pw_dir != nullptr && pw_res->pw_dir[0] == '/') {
            real_login_home = pw_res->pw_dir;
        }
#endif
    }
    if (real_login_home.empty()) {
        real_login_home = !scfg.account_home.empty() ? scfg.account_home : state_dir_;
    }
    pspec.login_home = real_login_home;

    // Never grant account_home root as a write root: grant project_dir (or narrowed write_dirs[0] / state_dir/work/<ai>).
    if (!wopts.write_dirs.empty()) {
        pspec.ai_home = wopts.write_dirs.front();
        for (std::size_t i = 1; i < wopts.write_dirs.size(); ++i) {
            if (wopts.write_dirs[i] != pspec.ai_home) pspec.extra_write_dirs.push_back(wopts.write_dirs[i]);
        }
    } else {
        if (!scfg.project_dir.empty()) {
            pspec.ai_home = scfg.project_dir;
        } else {
            const fs::path work_ai = fs::path(state_dir_) / "work" / pspec.seat_name;
            std::error_code ec;
            fs::create_directories(work_ai, ec);
            pspec.ai_home = work_ai.string();
        }
        const std::string& mem = !wopts.memory_dir.empty() ? wopts.memory_dir : scfg.memory_dir;
        if (!mem.empty() && mem != pspec.ai_home) {
            pspec.extra_write_dirs.push_back(mem);
        }
    }

    pspec.tmp_dir = std::move(seat_tmp_dir);
    pspec.cwd = !wopts.cwd.empty() ? wopts.cwd : (!scfg.project_dir.empty() ? scfg.project_dir : pspec.ai_home);
    pspec.extra_read_dirs = !wopts.read_dirs.empty() ? wopts.read_dirs : scfg.read_dirs;

    auto add_deny = [&](const std::string& d) {
        if (d.empty()) return;
        if (std::find(pspec.deny_dirs.begin(), pspec.deny_dirs.end(), d) == pspec.deny_dirs.end()) {
            pspec.deny_dirs.push_back(d);
        }
    };
    for (const std::string& d : scfg.keep_out) add_deny(d);
    for (const std::string& d : wopts.keep_out) add_deny(d);

    if (!scfg.account_home.empty()) {
        const std::string c_home = canonical_clean(scfg.account_home);
        if (!c_home.empty() && c_home != "/") {
            add_deny(c_home + "/.ssh");
            add_deny(c_home + "/.nexus/core");
            add_deny(c_home + "/.nexus/server");
            add_deny(c_home + "/.config/nova-bus");
            add_deny(c_home + "/.config/nova-secrets");
        }
    }
    const std::string c_login = canonical_clean(real_login_home);
    if (!c_login.empty() && c_login != "/") {
        add_deny(c_login + "/.nexus/core");
        add_deny(c_login + "/.nexus/server");
    }
    for (const char* floor_var : {"NEXUS_APP_ROOT", "NEXUS_CORE_HOME"}) {
        std::string fval;
        if (core::platform::environment_value(floor_var, fval) && !fval.empty() && fs::path(fval).is_absolute()) {
            const std::string cf = canonical_clean(fval);
            if (!cf.empty() && cf != "/") add_deny(cf);
        }
    }

    pspec.net_deny = true;
    for (const std::string& tok : wopts.net_tcp) {
        std::uint16_t port = 0;
        if (!parse_tcp_port(tok, port)) {
            return Status{Code::invalid, 0, "wall refused: driver net_tcp entry is not a TCP port (1-65535): " + tok};
        }
        pspec.net_egress_tcp.push_back(port);
    }

    const std::vector<std::string>& eff_deny_write =
        !wopts.deny_write.empty() ? wopts.deny_write : scfg.deny_write;
#if defined(__linux__)
    // The Linux wall cannot hold a read-only hole inside a write grant without putting directory entries the AI
    // named into the plan (PR #1270, third read), so any session setting deny_write fails closed rather than dropping it.
    if (!eff_deny_write.empty()) {
        return Status{Code::invalid, 0,
                      "wall refused: deny_write is not enforced by the Linux wall yet; the driver is not started without it"};
    }
#endif
    pspec.deny_write = eff_deny_write;

    return validate_policy_paths(pspec, scfg.account_home);
}

Status PlatformWallEnforcer::wrap_seat_argv(const SeatWallRequest& req,
                                            std::vector<std::string>& argv,
                                            std::vector<std::string>& environment,
                                            std::vector<int>& preserve_fds) const {
    if (req.rw_paths.empty()) {
        return Status{Code::invalid, 0, "wall refused: seat has no writable root"};
    }

    drivers::SessionConfig scfg;
    scfg.ai_name = req.seat_name;
    scfg.account_home = req.account_home;
    scfg.project_dir = req.rw_paths.front();
    scfg.read_dirs = req.ro_paths;
    scfg.keep_out = req.keep_out;
    scfg.deny_write = req.deny_write;
    scfg.net_tcp = req.net_tcp;

    drivers::WallOptions wopts;
    wopts.admin = false;
    wopts.limited = true;
    wopts.cwd = !req.working_directory.empty() ? req.working_directory : req.rw_paths.front();
    wopts.write_dirs = req.rw_paths;
    wopts.read_dirs = req.ro_paths;
    wopts.keep_out = req.keep_out;
    wopts.deny_write = req.deny_write;
    wopts.net_tcp = req.net_tcp;

    wall::WallPolicySpec pspec;
    if (Status bs = build_driver_policy(scfg, wopts, pspec); !bs.ok()) {
        return bs;
    }
    pspec.preflight_command = true;
    pspec.argv = argv;

    auto is_stripped_env_name = [](const std::string& name) -> bool {
        if (name.rfind("LD_", 0) == 0 || name.rfind("DYLD_", 0) == 0) return true;
        static const char* const kStripped[] = {
            "SSH_AUTH_SOCK", "SSH_AGENT_PID", "SSH_CONNECTION", "SSH_CLIENT", "SSH_TTY",
            "GIT_ASKPASS", "SSH_ASKPASS", "SSH_ASKPASS_REQUIRE", "GIT_SSH", "GIT_SSH_COMMAND",
            "GIT_CREDENTIALS", "BASH_ENV", "ENV", "PROMPT_COMMAND", "IFS",
        };
        for (const char* b : kStripped) {
            if (name == b) return true;
        }
        return false;
    };

    for (const std::string& kv : environment) {
        pspec.caller_env.push_back(kv);
        const std::size_t eq = kv.find('=');
        if (eq != std::string::npos && eq > 0) {
            const std::string name = kv.substr(0, eq);
            const std::string val = kv.substr(eq + 1);
            if ((name == "NEXUS_APP_ROOT" || name == "NEXUS_CORE_HOME") &&
                !val.empty() && fs::path(val).is_absolute()) {
                const std::string cf = canonical_clean(val);
                if (!cf.empty() && cf != "/" &&
                    std::find(pspec.deny_dirs.begin(), pspec.deny_dirs.end(), cf) == pspec.deny_dirs.end()) {
                    pspec.deny_dirs.push_back(cf);
                }
            }
            if (!is_stripped_env_name(name)) {
                pspec.pass_env.push_back(name);
            }
        }
    }
    auto add_baseline_env = [&](const char* key, const char* fallback) {
        for (const std::string& existing : pspec.caller_env) {
            const std::size_t eq = existing.find('=');
            if (eq != std::string::npos && std::string_view(existing).substr(0, eq) == key) {
                return;
            }
        }
        std::string v;
        if (core::platform::environment_value(key, v) && !v.empty()) {
            pspec.caller_env.push_back(std::string(key) + "=" + v);
        } else if (fallback != nullptr) {
            pspec.caller_env.push_back(std::string(key) + "=" + fallback);
        }
    };
    add_baseline_env("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    add_baseline_env("LANG", "C.UTF-8");
    add_baseline_env("USER", nullptr);
    add_baseline_env("LOGNAME", nullptr);

    return wrap_with_plan(pspec, argv, nullptr, &preserve_fds, &environment);
}

Status PlatformWallEnforcer::wrap(const jobs::WallSpec& spec, core::held::SpawnRequest& request) {
    wall::WallPolicySpec pspec;
    pspec.role = wall::SeatRole::ai;
    pspec.admin_unwalled = false;
    pspec.seat_name = spec.profile_id.empty() ? "job" : spec.profile_id;
    if (!is_valid_single_segment(pspec.seat_name)) return Status{Code::invalid, 0, "wall refused: invalid seat_name/profile_id"};
    pspec.login_home = state_dir_;
    pspec.ai_home = !spec.rw_paths.empty()
                        ? spec.rw_paths[0]
                        : (!request.directory.empty() ? request.directory : (state_dir_ + "/work"));
    pspec.tmp_dir = state_dir_ + "/tmp";
    pspec.cwd = !request.directory.empty() ? request.directory : pspec.ai_home;
    pspec.extra_read_dirs = spec.ro_paths;
    for (const std::string& rw : spec.rw_paths) {
        if (rw != pspec.ai_home) pspec.extra_write_dirs.push_back(rw);
    }
    pspec.net_deny = !spec.allow_network;
    pspec.preflight_command = true;
    pspec.argv = request.argv;
    if (Status vs = validate_policy_paths(pspec, {}); !vs.ok()) return vs;
    return wrap_with_plan(pspec, request.argv, &request, nullptr);
}

drivers::Status PlatformWallEnforcer::wrap_driver(const drivers::SessionConfig& scfg,
                                                  const drivers::HarnessLaunchOptions& lopts,
                                                  std::vector<std::string>& argv,
                                                  std::vector<int>& preserve_fds) const {
    wall::WallPolicySpec pspec;
    if (Status bs = build_driver_policy(scfg, lopts.wall, pspec); !bs.ok()) {
        return drivers::Status::refused(bs.what);
    }
    if (lopts.wall.dial_fd.has_value()) {
        const int dfd = *lopts.wall.dial_fd;
        if (dfd < 3) return drivers::Status::refused("wall refused: dial fd must be >= 3");
        if (std::find(preserve_fds.begin(), preserve_fds.end(), dfd) == preserve_fds.end()) {
            return drivers::Status::refused("wall refused: the MCP bridge dial fd is not among the driver's kept fds");
        }
        pspec.dial_fds.push_back(dfd);
    }
    pspec.preflight_command = false;
    pspec.argv = argv;

    const Status st = wrap_with_plan(pspec, argv, nullptr, &preserve_fds);
    if (!st.ok()) return drivers::Status::refused(st.what);
    return drivers::Status::ok();
}

}  // namespace nexus::app::engine
