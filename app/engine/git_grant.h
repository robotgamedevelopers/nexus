// git for every AI, as v1.0.80 gave it (policy/nexus_policy.py ai-driver; drivers/rpc/nexus_rpc/git_grant.py):
//   - its commits are its own: GIT_AUTHOR_* and GIT_COMMITTER_* from its registry row, else <Name> and
//     <name>@robotgamedevelopers.ai;
//   - the push guard's hooks (git-hooks in <state>/push-guard, else in v1's ~/.nexus/server/push-guard, where the fleet's
//     push-guard play puts it) are its git's;
//   - a walled AI's fetch and push reach github.com and the listed git hosts with no key in its wall: its git speaks to
//     the server (git_gateway.h), and the server runs ssh, outside that wall and in the broker's own, on the key of
//     that AI's own key. The admin AI has the login's ssh and needs no such way.
//
// The AI's side has its token and the gateway's port in <state>/drivers/git-ways/<ai>.<home|any>, which its wall reads and
// does not write. The reach is the harness's, as in v1, so a Claude session is not given the folder of the same AI's Codex.
//
// What an AI's side can choose is a service and a repository, among those the server lists for it (git_routes.h). The
// answer is looked up at each connection, off the engine's loop: the server profile's config.json, the AI's registry
// row. The key is that AI's own by its place (git_routes.h git_key_file); the login's ssh config is not read.
// app/engine/models/EngineGitGateway.tla; tests/engine_git_gateway_walk.cpp.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "app/broker/git_routes.h"
#include "app/broker/traits.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/async_jobs.h"
#include "app/engine/git_gateway.h"
#include "app/engine/walled_runner.h"

namespace nexus::app::engine {

// How many of one AI's connections run at once, by the descriptors the process may have open (0: no limit): the rest
// of them wait, in order (how many: GitGateway::Limits). A run takes some eight.
std::size_t git_runs_at_once(std::uint64_t descriptor_limit) noexcept;

// The registry's rows as the last read gave them, shared by the loop and the workers. The last good answer is kept in
// a file too, so that the first starts after the server's own have their AIs' names before the registry has answered.
class GitRows {
public:
    using Rows = std::map<std::string, broker::GitIdentityRow>;
    // Reads the registry, on a worker: its answer, or why there is none.
    using Read = std::function<bool(std::string& answer, std::string& why)>;

    GitRows(std::string kept_file, std::function<std::uint64_t()> now_ms);
    [[nodiscard]] Rows now() const;
    [[nodiscard]] bool fresh() const;
    [[nodiscard]] bool due() const;  // whether a read is worth making: not fresh, and none failed just now
    // Worker: rows no older than a minute, or the last this server read when the registry does not answer. One read at a
    // time; those who came meanwhile have its answer, a failure too.
    bool get(const Read& read, Rows& out, std::string& why);
    // The registry's answer for one AI, read for its start (`friend show`): its row is as good as a list's from now on.
    void learn(const std::string& answer);

private:
    static constexpr std::uint64_t kFreshMs = 60'000, kAgainMs = 10'000;
    const std::string kept_file_;
    const std::function<std::uint64_t()> now_ms_;
    mutable std::mutex mu_;
    std::mutex reading_;
    Rows rows_;
    Rows learned_;  // since the last whole read
    std::uint64_t read_at_ms_ = 0;
    bool read_ = false, failed_ = false;
    std::uint64_t failed_at_ms_ = 0;
    std::string failed_why_;
};

class GitGrant {
public:
    struct Config {
        std::string state_dir;
        std::string login_home;        // the server login's: where its AIs' keys and its known_hosts are
        std::string connect_program;   // Linux: nexus-wall-exec, whose git-connect a walled git runs; empty: no way
        std::uint64_t descriptor_limit = 0;
        std::function<AsyncConnectionTag()> connection;  // the engine's own, on which the runs are
        std::function<std::uint64_t()> now_ms;
        // Loop: a registry read for a worker to make; empty with why when the registry's address cannot be read.
        std::function<GitRows::Read(std::string& why)> registry;
        std::function<void(const std::string&)> log;
        std::function<bool(const std::string& file)> is_own_key;  // for a test; unset: the file's own owner and mode say
    };

    GitGrant(WalledProcessRunner& runner, AsyncJobCoordinator& jobs, Config config);
    ~GitGrant();

    // Opens the gateway and puts its helper in place. Not ok: no walled AI has a way to a git host, the rest stands.
    [[nodiscard]] core::platform::Status open();
    void close();

    // Loop: what `ai`'s git is given at a start. `home_only`: Claude's reach (git_routes.h). Not ok, with why, when the push guard is one somebody else could change.
    // `look`: its rules are asked and nothing is made or read anew, so there is no way to a git host in it.
    [[nodiscard]] core::platform::Status settings(const std::string& ai, bool admin, bool home_only,
                                                  drivers::GitSettings& out, bool look = false);

    // Loop: what the registry answered for an AI's start, so that the start's git has that row's name.
    void learn(const std::string& answer) { rows_->learn(answer); }

    // Loop, each time round: starts what was asked for.
    void look();

    [[nodiscard]] std::size_t running() const;
    [[nodiscard]] std::uint16_t port() const { return gateway_.port(); }

    // The push guard: `hooks` empty when none is installed; not ok when it is not a folder of this user's that no one
    // else can change (v1 push_guard).
    [[nodiscard]] static core::platform::Status push_guard(const std::string& state_dir, const std::string& login_home,
                                                           std::string& root, std::string& hooks);
    // The walled side's helper, as `<helper> <grant> <service> <repository>`.
    [[nodiscard]] static std::string helper_script(const std::string& connect_program);

private:
    struct Decided;
    struct Lane {  // one AI's connections
        std::deque<GitAsk> waiting;
        std::size_t running = 0;
    };

    void start(GitAsk ask);
    void run(GitAsk ask, std::shared_ptr<Decided> decided);
    void next(const std::string& ai);
    void ended(const std::string& ai);
    void refresh();
    void take_ports_away();
    void log_once(const std::string& what);
    std::string no_guard() const;
    // Why `email` is not `ai`'s: a person's by the commit guard's rules, or rules that cannot be trusted. Empty: it may be.
    std::string guarded(const std::string& ai, const std::string& email) const;
    core::platform::Status write_grant(const std::string& ai, bool home_only, std::string& dir);
    static bool decide(const GitAsk& ask, const std::string& state_dir, const std::string& home, GitRows& rows,
                       const GitRows::Read& read, const std::function<bool(const std::string&)>& own_key,
                       Decided& out, std::string& why);

    WalledProcessRunner& runner_;
    AsyncJobCoordinator& jobs_;
    const Config config_;
    const std::shared_ptr<GitRows> rows_;
    GitGateway gateway_;
    std::string helper_;
    std::map<std::string, Lane> lanes_;
    std::set<std::string> said_;  // what the log was told once
    bool refreshing_ = false;
};

}  // namespace nexus::app::engine
