// The start of a harness's program for a look at what its account has used, apart from the session's own driver
// (app/engine/vendor_usage.h): the session's wall, home and environment, with no project tools, no conversation and
// nothing of it kept. start_driver's own refusals hold: a home that holds another account's login is never read.
#include "sessions.h"

#include "rooms.h"
#include "startup_text.h"
#include "wall_spec.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::drivers {

LookLaunch::~LookLaunch() {
#if !defined(_WIN32)
    for (const int fd : fds) {
        if (fd >= 3) ::close(fd);
    }
#endif
}

std::string DriverSessionManager::look_refusal(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && start_refusal_ ? start_refusal_(it->second.snap.shown_config()) : std::string();
}

Status DriverSessionManager::look_launch(const std::string& session_id, LookLaunch& out) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (all_starts_held_) return Status::refused("no AI starts yet: this server was brought over from nexus v1 and waits for its person's word");
    SessionConfig cfg = it->second.snap.shown_config();   // of the account its tab shows
    cfg.include_project_tools = false;
    const bool admin = seat_is_admin(cfg.ai_name);
    const bool must_wall = requires_engine_wall(cfg.harness, admin);  // as start_driver: the admin's Antigravity too
    if (cfg.harness == Harness::Mock || cfg.binary.empty() || cfg.account_home.empty())
        return Status::refused("no program is set up for it");
    if (std::string why = look_refusal(session_id); !why.empty()) return Status::refused(std::move(why));
    if (must_wall && !has_wall()) return Status::refused("no wall is set");
    HarnessLaunchOptions opts;
    opts.harness = cfg.harness;
    opts.binary = cfg.binary;
    opts.account_home = cfg.account_home;
    opts.include_project_tools = false;
    opts.memory_off = true;
    opts.walled_by_engine = must_wall;
    opts.wall.admin = admin && !must_wall;
    opts.wall.limited = cfg.limited;
    opts.wall.cwd = driver_working_dir(cfg.harness, cfg.account_home, cfg.project_dir, cfg.session_id, false);
    opts.wall.keep_out = cfg.keep_out;
    std::vector<std::string> reach = walled_system_reach_;
    if (!cfg.project_dir.empty()) reach.push_back(cfg.project_dir);
    reach.push_back(cfg.account_home);
    opts.base_env = driver_base_env(cfg.harness, engine_env_, opts.wall.admin, reach);
    if (Status s = write_start_room(cfg.harness, cfg.account_home, cfg.project_dir, false, {}); !s.is_ok()) return s;
    if (Status s = build_launch_spec(opts, out.spec); !s.is_ok()) return s;
    if (!must_wall) return Status::ok();
    const std::vector<std::string> bare = out.spec.argv;
    const Status walled = wall_env_wrapper_ ? wall_env_wrapper_(cfg, opts, out.spec.argv, out.fds, out.spec.env)
                                            : wall_wrapper_(cfg, opts, out.spec.argv, out.fds);
    if (walled.is_ok() && !wraps_command(bare, out.spec.argv))
        return Status::refused("the wall wrapper returned without wrapping the command");
    return walled;
}

}  // namespace nexus::app::drivers
