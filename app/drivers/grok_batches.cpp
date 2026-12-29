#include "grok_batches.h"

#include "rooms.h"
#include "sessions.h"
#include "startup_text.h"

#include <algorithm>
#include <set>
#include <utility>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::drivers {

using grok_batch::EndHow;
using grok_batch::EndKind;

GrokBatch::GrokBatch(unsigned max_subagents, grok_batch::ProcessGrokWorkerHost::Spawn spawn,
                     grok_batch::GrokBatchRunner::Sweep sweep)
    : host(std::move(spawn)), runner(max_subagents, &host, [this] { return seconds; }, std::move(sweep)) {
    host.bind(&runner);
    runner.set_on_change([this] { changed = true; });
}

proto::ChildAgents GrokBatch::together() const {
    proto::ChildAgents all = own;
    const auto labels = runner.state().active_labels();
    if (labels.empty()) return all;
    const auto runs = runner.state().active_runs();
    all.labels.resize(own.count);
    all.models.resize(own.count);
    all.efforts.resize(own.count);
    for (std::size_t i = 0; i < labels.size() && all.labels.size() < proto::kMaxChildLabels; ++i) {
        all.labels.push_back(labels[i]);
        all.models.push_back(runs[i].first);
        all.efforts.push_back(runs[i].second);
    }
    all.count = own.count + static_cast<std::uint32_t>(labels.size());
    all.wake_required = false;
    return all;
}

grok_batch::GrokBatchRunner* DriverSessionManager::grok_batch_runner(const std::string& session_id) {
    const auto it = sessions_.find(session_id);
    if (closed_ || it == sessions_.end()) return nullptr;
    Runtime& rt = it->second;
    const SessionConfig& c = rt.snap.config;
    if (c.harness != Harness::Grok || !c.include_project_tools || c.account_home.empty()) return nullptr;
    if (!rt.batch) {
        rt.batch = std::make_shared<GrokBatch>(
            clamp_max_subagents(c.max_subagents),
            [this, session_id](std::unique_ptr<ProcessHandle>& out) { return spawn_grok_worker(session_id, out); },
            [this](const std::string& home) { return host_.end_left_grok_workers(home); });
        rt.batch->seconds = static_cast<double>(last_now_ms_) / 1000.0;
        rt.batch->own.count = rt.snap.child_count;  // until now every child was Grok's own
        rt.batch->own.labels = rt.snap.child_labels;
        rt.batch->own.models = rt.snap.child_models;
        rt.batch->own.efforts = rt.snap.child_efforts;
        rt.batch->runner.state().set_native_running(rt.snap.child_count);
        rt.batch->host.set_served_tools([this, session_id] {
            const auto at = sessions_.find(session_id);
            std::set<std::string> tools = served_tools_ && at != sessions_.end() ? served_tools_(at->second.snap.config)
                                                                                 : std::set<std::string>{};
            tools.erase(std::string(grok_batch::kToolName));
            return tools;
        });
    }
    bind_grok_batch(rt);
    return &rt.batch->runner;
}

void DriverSessionManager::bind_grok_batch(Runtime& rt) {
    GrokBatch& b = *rt.batch;
    const SessionConfig& c = rt.snap.config;
    if (const std::string& now = rt.snap.vendor_session_id; now != b.conversation && (!now.empty() || !rt.proc)) {
        if (!b.conversation.empty()) b.runner.reconcile_clear();
        b.conversation = now;
        b.runner.attach_ledger(c.account_home, now);
    }
    if (!rt.proc || rt.closing_since_ms) return;
    b.driver = rt.driver_number;
    b.runner.state().set_max_subagents(clamp_max_subagents(c.max_subagents));
    b.host.set_session(driver_working_dir(c.harness, c.account_home, c.project_dir, c.session_id, true),
                       rt.child_seat_mcp ? std::optional(rt.child_seat_mcp->mcp_command) : std::nullopt, c.model);
}

void DriverSessionManager::end_grok_batch(Runtime& rt, EndKind kind, std::string_view why) {
    if (!rt.batch) return;
    const auto counts = rt.batch->runner.state().counts();
    if (counts.queued + counts.working + counts.waiting != 0) rt.batch->runner.end({kind, std::string(why)});
}

Status DriverSessionManager::poll_grok_batch(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.batch) return Status::ok();
    GrokBatch& b = *rt.batch;
    b.seconds = std::max(b.seconds, static_cast<double>(now_ms) / 1000.0);
    {
        const grok_batch::GrokBatchRunner::Hold one_save(b.runner);
        if (!rt.proc || rt.closing_since_ms || b.driver != rt.driver_number) {
            // The workers use its connection to the tools, which went with it (v1 grok_batch.py host_end).
            const EndHow how = grok_batch::host_end("its process had ended", rt.snap.stopped_by_person, false);
            end_grok_batch(rt, how.kind, how.reason);
            b.own = {};
        }
        bind_grok_batch(rt);
        b.host.pump(now_ms);
        b.runner.poll();
    }
    if (!std::exchange(b.changed, false) || !rt.proc) return Status::ok();
    return count_children(rt, b.together(), false, now_ms);
}

Status DriverSessionManager::spawn_grok_worker(const std::string& session_id, std::unique_ptr<ProcessHandle>& out) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end() || !it->second.proc || !it->second.child_seat_mcp) {
        return Status::refused("the Grok batch worker host is not bound to an active session");
    }
    Runtime& rt = it->second;
    const SessionConfig& c = rt.snap.config;
    const bool admin = seat_is_admin(c.ai_name);
    // Its own wall, made anew: a wall's plan is read once, by the program it starts.
    HarnessLaunchOptions lopts = launch_options(c, {}, admin);
    if (git_settings_source_) {
        if (Status gs = git_settings_source_(c, admin, false, lopts.wall.git); !gs.is_ok()) return gs;
    }
    const SeatMcpBinding& tools = *rt.child_seat_mcp;
    lopts.wall.mcp_socket = tools.mcp_socket;
    lopts.wall.dial_fd = tools.dial_fd;
    lopts.wall.mcp_bridge_bin = tools.mcp_bridge_bin;
    lopts.mcp_config_dir = tools.mcp_config_dir;
    HarnessLaunchSpec parent, spec;
    if (Status s = build_launch_spec(lopts, parent); !s.is_ok()) return s;
    if (Status s = grok_batch::build_grok_worker_launch_spec(parent, c.account_home, spec); !s.is_ok()) return s;
    std::vector<int> kept;
    if (tools.dial_fd) kept.push_back(*tools.dial_fd);
    const std::size_t ours = kept.size();
    Status s = Status::ok();
    if (requires_engine_wall(c.harness, admin)) {
        const std::vector<std::string> bare = spec.argv;
        if (!has_wall()) s = Status::refused("no wall is set, and a worker never runs unwalled");
        else s = wall_env_wrapper_ ? wall_env_wrapper_(c, lopts, spec.argv, kept, spec.env) : wall_wrapper_(c, lopts, spec.argv, kept);
        if (s.is_ok() && !wraps_command(bare, spec.argv)) s = Status::refused("the wall wrapper returned without wrapping the command");
    }
    if (s.is_ok()) {
        spec.cwd = driver_working_dir(c.harness, c.account_home, c.project_dir, c.session_id, true);
        s = host_.spawn(spec, kept, out);
    }
#if !defined(_WIN32)
    for (std::size_t i = ours; i < kept.size(); ++i) {
        if (kept[i] >= 3) ::close(kept[i]);
    }
#endif
    return s;
}

}  // namespace nexus::app::drivers
