#include "app/engine/wall_enforcer.h"

#include <filesystem>
#include <system_error>

#if defined(__linux__)
#include <limits.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

using core::platform::Code;
using core::platform::Status;
namespace fs = std::filesystem;

namespace {

bool is_exec_file(const std::string& path) {
    if (path.empty()) return false;
#if defined(__linux__)
    return ::access(path.c_str(), X_OK) == 0;
#else
    std::error_code ec;
    return fs::is_regular_file(path, ec);
#endif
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

std::string PlatformWallEnforcer::resolve_wall_exec_bin() const {
    if (is_exec_file(wall_exec_bin_)) return wall_exec_bin_;
#if defined(__linux__)
    char exe_buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (n > 0) {
        exe_buf[n] = '\0';
        const fs::path exe_dir = fs::path(exe_buf).parent_path();
        const fs::path cand1 = exe_dir / "nexus-wall-exec";
        if (is_exec_file(cand1.string())) return cand1.string();
        const fs::path cand2 = exe_dir.parent_path() / "nexus-wall-exec";
        if (is_exec_file(cand2.string())) return cand2.string();
    }
#endif
#if defined(NEXUS_WALL_EXEC_BIN)
    if (is_exec_file(NEXUS_WALL_EXEC_BIN)) return NEXUS_WALL_EXEC_BIN;
#endif
    return {};
}

Status PlatformWallEnforcer::wrap_with_plan(const wall::WallPolicySpec& pspec,
                                            std::vector<std::string>& argv) const {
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
        return Status{};
    }
#elif defined(__linux__)
    if (plan.os == wall::TargetOS::linux_os) {
        const std::string helper = resolve_wall_exec_bin();
        if (helper.empty()) {
            return Status{Code::invalid, 0, "wall refused: nexus-wall-exec helper binary not found"};
        }
        const std::string encoded = wall::serialize_linux_plan(plan.linux_plan);
        std::vector<std::string> wrapped;
        wrapped.push_back(helper);
        wrapped.push_back("--plan");
        wrapped.push_back(encoded);
        wrapped.push_back("--");
        wrapped.push_back(plan.resolved_command);
        for (std::size_t i = 1; i < argv.size(); ++i) wrapped.push_back(argv[i]);
        argv = std::move(wrapped);
        return Status{};
    }
#endif
    return Status{Code::invalid, 0, "wall refused: unsupported host OS"};
}

Status PlatformWallEnforcer::wrap(const jobs::WallSpec& spec, core::held::SpawnRequest& request) {
    wall::WallPolicySpec pspec;
    pspec.role = wall::SeatRole::ai;
    pspec.admin_unwalled = false;
    pspec.seat_name = spec.profile_id.empty() ? "job" : spec.profile_id;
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
    return wrap_with_plan(pspec, request.argv);
}

drivers::Status PlatformWallEnforcer::wrap_driver(const drivers::SessionConfig& scfg,
                                                  const drivers::HarnessLaunchOptions& lopts,
                                                  std::vector<std::string>& argv) const {
    wall::WallPolicySpec pspec;
    pspec.role = wall::SeatRole::ai;
    pspec.admin_unwalled = false;
    pspec.seat_name = !scfg.ai_name.empty() ? scfg.ai_name : scfg.session_id;
    pspec.login_home = state_dir_;
    pspec.ai_home = !scfg.account_home.empty()
                        ? scfg.account_home
                        : (!scfg.project_dir.empty() ? scfg.project_dir : (state_dir_ + "/work"));
    pspec.tmp_dir = state_dir_ + "/tmp";
    pspec.cwd = !scfg.project_dir.empty() ? scfg.project_dir : pspec.ai_home;
    pspec.extra_read_dirs = scfg.read_dirs;
    if (!scfg.project_dir.empty() && scfg.project_dir != pspec.ai_home) {
        pspec.extra_write_dirs.push_back(scfg.project_dir);
    }
    if (!scfg.memory_dir.empty() && scfg.memory_dir != pspec.ai_home) {
        pspec.extra_write_dirs.push_back(scfg.memory_dir);
    }
    pspec.deny_dirs = scfg.keep_out;
    pspec.net_deny = true;
    pspec.preflight_command = false;
    pspec.argv = argv;
    (void)lopts;

    const Status st = wrap_with_plan(pspec, argv);
    if (!st.ok()) return drivers::Status::refused(st.what);
    return drivers::Status::ok();
}

}  // namespace nexus::app::engine
