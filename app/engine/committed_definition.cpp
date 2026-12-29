// Row 1.16 part 2b: each AI's committed definition, read with git inside that AI's own wall (committed_definition.h).
#include "app/engine/committed_definition.h"

#include "app/drivers/registry_definition.h"
#include "app/wall/wall.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <sstream>
#include <utility>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace {

// The reader asked for a git command this load has no answer for yet: the run to make next.
constexpr const char* kPendingRun = "committed definition: git run pending";

}  // namespace

std::string find_on_path(const std::string& name) {
#if !defined(_WIN32)
    std::string path_env;
    if (core::platform::environment_value("PATH", path_env)) {
        std::istringstream ss(path_env);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (dir.empty() || dir.front() != '/') continue;
            const std::string cand = dir + "/" + name;
            if (::access(cand.c_str(), X_OK) == 0) return cand;
        }
    }
#else
    (void)name;
#endif
    return {};
}

std::string find_git_program() {
#if !defined(_WIN32)
    std::string path;
    (void)core::platform::environment_value("PATH", path);
#if defined(__APPLE__)
    const auto& reach = wall::darwin_system_roots();
#else
    const auto& reach = wall::linux_system_roots();
#endif
    return git_of(path, reach, [](const std::string& p) { return ::access(p.c_str(), X_OK) == 0; });
#else
    return {};
#endif
}

std::string git_of(const std::string& path, const std::vector<std::string>& reach,
                   const std::function<bool(const std::string&)>& runs) {
    std::vector<std::string> dirs = {"/opt/homebrew/bin", "/usr/local/bin"};
    std::istringstream in(path);
    for (std::string dir; std::getline(in, dir, ':');) {
        if (dir != "/usr/bin") dirs.push_back(dir);
    }
    dirs.emplace_back("/usr/bin");
    for (const std::string& dir : dirs) {
        const bool within = std::any_of(reach.begin(), reach.end(), [&](const std::string& root) {
            return dir == root || dir.compare(0, root.size() + 1, root + "/") == 0;
        });
        if (within && dir.find("/..") == std::string::npos && runs(dir + "/git")) return dir + "/git";
    }
    return {};
}

CommittedDefinitionLoader::CommittedDefinitionLoader(WalledProcessRunner& runner, CommittedLoadConnection conn,
                                                     CommittedLoadConfig config, CommittedLoadDone done,
                                                     drivers::RealpathFn realpath_fn, RegistryRead registry)
    : runner_(runner),
      conn_(std::move(conn)),
      config_(std::move(config)),
      done_(std::move(done)),
      realpath_fn_(realpath_fn ? std::move(realpath_fn) : drivers::RealpathFn(drivers::posix_realpath)),
      registry_(std::move(registry)) {}

std::uint64_t CommittedDefinitionLoader::load(const std::string& session_id, drivers::CommittedInstructionsRequest def) {
    Load fresh;
    fresh.def = std::move(def);
    return begin(session_id, std::move(fresh));
}

std::uint64_t CommittedDefinitionLoader::load_from_registry(const std::string& session_id, const std::string& ai,
                                                            const std::string& harness) {
    Load fresh;
    fresh.def.ai_name = ai;
    fresh.def.harness = harness;
    fresh.registry_owed = true;
    return begin(session_id, std::move(fresh));
}

std::uint64_t CommittedDefinitionLoader::begin(const std::string& session_id, Load fresh) {
    auto it = loads_.find(session_id);
    if (it != loads_.end() && it->second.in_flight) ++stale_in_flight_[session_id];
    fresh.generation = next_generation_++;
    const std::uint64_t generation = fresh.generation;
    loads_[session_id] = std::move(fresh);
    advance(session_id);
    return generation;
}

bool CommittedDefinitionLoader::drop_stale(const std::string& session_id, std::uint64_t generation) {
    const auto it = loads_.find(session_id);
    if (it != loads_.end() && it->second.generation == generation) return false;
    auto stale = stale_in_flight_.find(session_id);
    if (stale != stale_in_flight_.end() && stale->second > 0 && --stale->second == 0) stale_in_flight_.erase(stale);
    return true;
}

void CommittedDefinitionLoader::ask_registry(const std::string& session_id, Load& load) {
    const std::string ai = load.def.ai_name;
    if (!registry_) {
        finish(session_id, load, drivers::Status::refused(ai + "'s definition cannot be read: no registry"), {});
        return;
    }
    const std::uint64_t generation = load.generation;
    std::weak_ptr<int> alive = alive_;
    load.in_flight = true;
    ++load.runs;
    const core::platform::Status submitted =
        registry_(session_id, ai, [this, alive, session_id, generation](bool ok, std::string answer) {
            if (alive.expired()) return;
            registry_landed(session_id, generation, ok, std::move(answer));
        });
    if (!submitted.ok()) {
        load.in_flight = false;
        --load.runs;
        finish(session_id, load,
               drivers::Status::failed(ai + "'s definition could not be asked of nova-config: " + submitted.what), {});
    }
}

void CommittedDefinitionLoader::registry_landed(const std::string& session_id, std::uint64_t generation, bool ok,
                                                std::string answer) {
    if (drop_stale(session_id, generation)) return;
    Load& load = loads_.at(session_id);
    load.in_flight = false;
    const std::string ai = load.def.ai_name;
    if (!ok) {
        finish(session_id, load,
               drivers::Status::failed("nova-config could not read " + ai + "'s definition: " + answer), {});
        return;
    }
    drivers::CommittedInstructionsRequest def;
    const drivers::Status read = drivers::parse_registry_definition(answer, ai, load.def.harness, def);
    if (!read.is_ok()) {
        finish(session_id, load, read, {});
        return;
    }
    load.def = std::move(def);
    load.registry_owed = false;
    advance(session_id);
}

void CommittedDefinitionLoader::forget(const std::string& session_id) {
    auto it = loads_.find(session_id);
    if (it == loads_.end()) return;
    if (it->second.in_flight) ++stale_in_flight_[session_id];
    loads_.erase(it);
}

std::optional<CommittedLoadView> CommittedDefinitionLoader::view(const std::string& session_id) const {
    CommittedLoadView v;
    const auto stale = stale_in_flight_.find(session_id);
    v.stale_in_flight = stale == stale_in_flight_.end() ? 0 : stale->second;
    const auto it = loads_.find(session_id);
    if (it == loads_.end()) {
        if (v.stale_in_flight == 0) return std::nullopt;
        v.phase = CommittedLoadPhase::Done;
        return v;
    }
    v.generation = it->second.generation;
    v.phase = it->second.phase;
    v.runs = it->second.runs;
    v.in_flight = it->second.in_flight;
    v.pronouns = it->second.def.pronouns;
    return v;
}

void CommittedDefinitionLoader::finish(const std::string& session_id, Load& load, const drivers::Status& status,
                                       const drivers::CommittedInstructionsResult& result) {
    load.phase = CommittedLoadPhase::Done;
    load.in_flight = false;
    load.answers.clear();
    if (done_) done_(session_id, load.generation, status, result);
}

void CommittedDefinitionLoader::advance(const std::string& session_id) {
    auto it = loads_.find(session_id);
    if (it == loads_.end()) return;
    Load& load = it->second;
    if (load.phase == CommittedLoadPhase::Done || load.in_flight) return;
    if (load.registry_owed) {
        ask_registry(session_id, load);
        return;
    }

    // The reader over the answers so far: the first git command without one is the run to make next.
    std::optional<std::vector<std::string>> missing;
    const drivers::GitRunner replay = [&](const std::string&, const std::vector<std::string>& args,
                                          drivers::GitExecResult& out) -> drivers::Status {
        const auto a = load.answers.find(args);
        if (a != load.answers.end()) {
            out = a->second;
            return drivers::Status::ok();
        }
        missing = args;
        return drivers::Status::failed(kPendingRun);
    };
    drivers::CommittedInstructionsResult result;
    const drivers::Status read = drivers::read_committed_instructions(load.def, result, replay, realpath_fn_);
    if (!missing.has_value()) {
        finish(session_id, load, read, result);
        return;
    }
    if (config_.git_program.empty()) {
        finish(session_id, load,
               drivers::Status::refused(load.def.ai_name + "'s home checkout cannot be read: no git program found"),
               {});
        return;
    }
    if (load.runs >= config_.max_runs) {
        finish(session_id, load,
               drivers::Status::refused(load.def.ai_name + "'s startup definition needs more git runs than " +
                                        std::to_string(config_.max_runs)),
               {});
        return;
    }

    // The home by its real path: v1 takes a home that is a link to its checkout, and the wall refuses to work through one.
    std::string home = load.def.home_repo_dir;
    (void)realpath_fn_(load.def.home_repo_dir, home);
    WalledRunRequest req;
    req.caller_ai = load.def.ai_name;
    req.conn = conn_ ? conn_(session_id, load.def.ai_name) : AsyncConnectionTag{};
    req.tool_name = "committed_definition";
    req.mode = WalledRunMode::SeatWorkspace;
    req.argv = {config_.git_program, "-C", home};
    req.argv.insert(req.argv.end(), missing->begin(), missing->end());
    req.working_directory = home;
    req.server_ro_roots = {load.def.home_repo_dir};  // as named: it need not be where the AI works
    req.server_job = true;
    req.timeout_ms = config_.timeout_ms;
    // One byte past the reader's own bound, so a blob it would refuse is seen whole enough to be refused, never cut.
    OutputCapSpec cap;
    cap.head_bytes = drivers::kMaxStartupContextBytes + 1;
    cap.tail_bytes = 0;
    req.output_cap_override = cap;
    req.command_hint = "git";

    const std::uint64_t generation = load.generation;
    std::weak_ptr<int> alive = alive_;
    load.in_flight = true;
    ++load.runs;
    const core::platform::Status submitted = runner_.submit(
        std::move(req), [this, alive, session_id, generation, args = *missing](WalledRunResult r) mutable {
            if (alive.expired()) return;
            landed(session_id, generation, std::move(args), std::move(r));
        });
    if (!submitted.ok()) {
        // Never out: `runs` counts the runs that went out.
        load.in_flight = false;
        --load.runs;
        finish(session_id, load,
               drivers::Status::failed(load.def.ai_name + "'s home checkout could not be read in its wall: " +
                                        submitted.what),
               {});
    }
}

void CommittedDefinitionLoader::landed(const std::string& session_id, std::uint64_t generation,
                                       std::vector<std::string> git_args, WalledRunResult r) {
    if (drop_stale(session_id, generation)) return;
    Load& load = loads_.at(session_id);
    load.in_flight = false;
    if (!r.launched || r.timed_out || r.cancelled || r.stopped || r.signaled) {
        std::string why = r.timed_out ? "it timed out" : r.cancelled || r.stopped ? "it was stopped"
                          : r.signaled ? "it was killed" : (r.error.empty() ? "it did not start" : r.error);
        finish(session_id, load,
               drivers::Status::failed(load.def.ai_name + "'s home checkout could not be read in its wall: git " +
                                        why),
               {});
        return;
    }
    drivers::GitExecResult answer;
    // A cut answer is never read as whole: the reader sees git as failed and refuses with its own words.
    const bool cut = r.stdout_truncated || r.stdout_total_bytes > drivers::kMaxStartupContextBytes ||
                     r.stdout_text.size() > drivers::kMaxStartupContextBytes;
    answer.exit_status = cut ? 128 : r.exit_code;
    answer.stdout_bytes = std::move(r.stdout_text);
    answer.stderr_bytes = std::move(r.stderr_text);
    load.answers.emplace(std::move(git_args), std::move(answer));
    advance(session_id);
}

}  // namespace nexus::app::engine
