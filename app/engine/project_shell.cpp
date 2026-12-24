#include "app/engine/project_shell.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

#include "app/broker/ssh_github.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/admin_guard_jobs.h"
#include "app/engine/protected_paths.h"
#include "app/guards/roots.h"
#include "app/wall/wall.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace nexus::app::engine {

using core::platform::Code;
using core::platform::Status;

namespace {

Status refused(std::string why) { return Status{Code::invalid, 0, std::move(why)}; }

std::string real_path(const std::string& p) {
    std::error_code ec;
    const fs::path c = fs::weakly_canonical(fs::path(p), ec);
    std::string out = ec ? p : c.string();
    while (out.size() > 1 && out.back() == '/') out.pop_back();
    return out;
}

bool under(const std::string& path, const std::string& root) {
    return !root.empty() && (path == root || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
                                              (root.back() == '/' || path[root.size()] == '/')));
}

bool overlaps(const std::string& a, const std::string& b) { return under(a, b) || under(b, a); }

// The login's private state (v1 PROTECTED): never opened to a shell as a toolchain, nor anything holding it.
constexpr const char* kProtected[] = {".nexus", ".ssh",  ".config", ".codex",       ".claude",
                                      ".gemini", ".grok", ".aws",    ".local/share", "Library"};

// A git name and address of the AI's own (v1 policy/ai_identity.py default_git_identity; docs/accounts.md, "An AI's git
// identity"): no AI commits as the login the server runs as.
std::vector<std::string> git_identity(const std::string& ai) {
    std::string name = ai, address = ai;
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    for (char& c : address) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    address += "@robotgamedevelopers.ai";
    return {"GIT_AUTHOR_NAME=" + name, "GIT_AUTHOR_EMAIL=" + address, "GIT_COMMITTER_NAME=" + name,
            "GIT_COMMITTER_EMAIL=" + address};
}

bool conversation_id(const std::string& s) {
    static constexpr std::size_t kDashes[] = {8, 13, 18, 23};
    if (s.size() != 36) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const bool dash = std::find(std::begin(kDashes), std::end(kDashes), i) != std::end(kDashes);
        const bool hex = (s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f');
        if (dash ? s[i] != '-' : !hex) return false;
    }
    return true;
}

// The wall's line of its grants, whole, in a new file of the AI's own tmp, and the one line that names it; empty when
// it could not be made.
std::string wall_note(const std::string& tmp, const std::string& line) {
#if defined(_WIN32)
    (void)tmp;
    (void)line;
    return {};
#else
    std::string name = tmp + "/project_shell-wall-XXXXXX.txt";
    const int fd = ::mkostemps(name.data(), 4, O_CLOEXEC);
    if (fd < 0) return {};
    const std::string text = line + "\n";
    std::size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n <= 0) break;
        done += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (done != text.size()) return {};
    return "[project_shell: the wall's grants (its WALL line, " + std::to_string(line.size()) + " bytes) are in " + name +
           ": cat it]\n";
#endif
}

}  // namespace

std::vector<std::string> antigravity_reads(const std::string& account_home, const std::string& conversation,
                                           const std::string& state_dir) {
    if (account_home.empty() || !conversation_id(conversation)) return {};
    const std::string data = real_path(account_home) + "/.gemini/antigravity-cli";
    if (!under(data, real_path(state_dir) + "/harness")) return {};
    std::vector<std::string> out;
    for (const std::string& dir : {data + "/mcp/nexus_project", data + "/brain/" + conversation}) {
        std::error_code ec;
        // Reached by no link: the wall grants real paths, and a link would point the grant elsewhere.
        if (fs::is_directory(fs::symlink_status(fs::path(dir), ec)) && real_path(dir) == dir) out.push_back(dir);
    }
    return out;
}

// One run: what the loop gave it, what its worker keeps, and the answer it makes.
struct ProjectShell::Run {
    broker::ProjectShellAsk ask;
    Session session;
    std::shared_ptr<Banner> banner;
    // The worker's alone.
    std::string tmp;
    std::unique_ptr<ProtectedProject::Hold> guarded;
    // The worker makes it, the loop gives it.
    std::mutex mu;
    std::optional<std::pair<bool, std::string>> answer;
};

void ProjectShell::Calls::put(std::uint64_t id, Call call) {
    std::lock_guard<std::mutex> lock(mu_);
    calls_[id] = std::move(call);
}

void ProjectShell::Calls::set_job(std::uint64_t id, std::uint64_t job) {
    std::lock_guard<std::mutex> lock(mu_);
    if (const auto it = calls_.find(id); it != calls_.end()) it->second.job = job;
}

void ProjectShell::Calls::erase(std::uint64_t id) {
    std::lock_guard<std::mutex> lock(mu_);
    calls_.erase(id);
}

std::vector<ProjectShell::Call> ProjectShell::Calls::copy() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<Call> out;
    for (const auto& [id, c] : calls_) {
        (void)id;
        out.push_back(c);
    }
    return out;
}

ProjectShell::ProjectShell(WalledProcessRunner& runner, AsyncJobCoordinator& jobs, Config config)
    : runner_(runner), jobs_(jobs), shared_(std::make_shared<Shared>(std::move(config))),
      calls_(std::make_shared<Calls>()) {}

ProjectShell::~ProjectShell() = default;

bool ProjectShell::serves(const broker::CallerContext& caller) const {
    return shared_->config.session && shared_->config.session(caller.ai_name, caller.session_id).has_value();
}

void ProjectShell::call(const broker::CallerContext& caller, const std::string& request, const broker::JsonValue& args,
                        Answer answer) {
    auto say = [domain = caller.access_domain()](bool ok, bool was_refused, std::string text) {
        broker::BrokerInfraResult r;
        r.ok = ok;
        r.refused = was_refused;
        r.text = std::move(text);
        r.capability = broker::kProjectShell;
        r.action = "run";
        r.domain = domain;
        return r;
    };
    auto run = std::make_shared<Run>();
    std::string why;
    if (!broker::read_project_shell_ask(args, run->ask, why)) return answer(say(false, true, why));
    std::optional<Session> session = shared_->config.session(caller.ai_name, caller.session_id);
    if (!session.has_value()) return answer(say(false, true, "This conversation is not served project_shell."));
    if (session->message_waits && !caller.is_child) return answer(say(true, false, broker::kProjectShellInterrupted));
    run->session = std::move(*session);
    std::shared_ptr<Banner>& banner = banners_[run->session.id];
    if (!banner || banner->conversation != run->session.conversation) {
        banner = std::make_shared<Banner>();
        banner->conversation = run->session.conversation;
    }
    run->banner = banner;

    WalledRunRequest req;
    req.caller_ai = caller.ai_name;
    req.conn = shared_->config.connection();
    req.tool_name = broker::kProjectShell;
    req.mode = WalledRunMode::SeatWorkspace;
    req.own_command = true;
    req.argv = {"/bin/sh", "-c", run->ask.command};
    req.inherit_session_net_tcp = true;
    req.timeout_ms = run->ask.timeout_ms;
    req.reply_margin_ms = broker::kProjectShellMarginSeconds * 1000;
    req.command_hint = "<command>";
    req.at_start = [shared = shared_, run](WalledRunRequest& r, WalledSeatConfig& seat, const std::atomic<bool>& cancel) {
        return start(*shared, *run, r, seat, cancel);
    };
    req.at_end = [run](WalledRunResult& r, const std::atomic<bool>& cancel) { finish(*run, r, cancel); };

    // The call stands in the list until its answer is given, or until the job is dropped without one (its connection
    // closed): both let go of this.
    const std::uint64_t id = ++next_;
    struct Listed {
        std::shared_ptr<Calls> calls;
        std::uint64_t id;
        ~Listed() { calls->erase(id); }
    };
    auto listed = std::make_shared<Listed>(Listed{calls_, id});
    calls_->put(id, Call{caller.connection, request, caller.ai_name, run->session.id, caller.is_child, 0});
    std::uint64_t job = 0;
    const Status st = runner_.submit(
        std::move(req),
        [run, listed, answer, say](WalledRunResult r) {
            if (r.stopped) return answer(say(false, true, r.error));
            if (r.cancelled) return answer(say(true, false, broker::kProjectShellInterrupted));
            {
                std::lock_guard<std::mutex> lock(run->mu);
                if (run->answer.has_value()) return answer(say(run->answer->first, false, run->answer->second));
            }
            if (r.timed_out) {
                broker::ProjectShellEnd end;
                end.timed_out = true;
                end.output = r.stdout_text;
                return answer(say(false, false, broker::project_shell_answer(run->ask, end)));
            }
            answer(say(false, true, r.error.empty() ? "The command did not start." : r.error));
        },
        &job);
    if (!st.ok()) return answer(say(false, true, st.what));
    calls_->set_job(id, job);
}

void ProjectShell::cancel(const broker::CallerContext& caller, const std::string& request) {
    for (const Call& c : calls_->copy()) {
        if (c.connection == caller.connection && c.request == request && c.ai == caller.ai_name) {
            (void)jobs_.cancel_job(c.job);
            return;
        }
    }
}

void ProjectShell::look_for_waiting_messages() {
    const std::vector<Call> calls = calls_->copy();
    if (calls.empty()) return;
    // A message waits on the parent's own call. A sub-agent's alone holds nothing up; once the parent's is ended, the
    // sub-agents' are too, as in v1 (_only_subagent_mcp_active).
    std::set<std::string> waiting, seen;
    for (const Call& c : calls) {
        if (c.child || !seen.insert(c.session).second) continue;
        const auto session = shared_->config.session(c.ai, c.session);
        if (session.has_value() && session->message_waits) waiting.insert(c.session);
    }
    for (const Call& c : calls) {
        if (waiting.count(c.session) != 0) (void)jobs_.cancel_job(c.job);
    }
}

Status ProjectShell::start(Shared& shared, Run& run, WalledRunRequest& request, WalledSeatConfig& seat,
                           const std::atomic<bool>& cancel) {
    if (seat.rw_roots.empty()) return refused("wall refused: seat has no configured writable workspace root");
    const std::string root = real_path(seat.rw_roots.front());
    const std::string home = shared.config.login_home;
    if (const auto why = guards::root_refusal(run.ask.command, root, root, home, os_realpath(), [&cancel]() { return cancel.load(); })) return refused(*why);
    if (!seat.is_admin) {
        if (const std::string link = protected_path_that_is_a_link(root); !link.empty()) {
            return refused("Refused: protected path " + link + " cannot be a symbolic link");
        }
    }
    const std::string path = shared.path.get(cancel);
    if (cancel.load()) return refused("cancelled");

    const std::string state = real_path(shared.config.state_dir);
    run.tmp = state + "/tmp/" + seat.seat_name;
    // The AI's own temporary folder, and the tools' caches in it (v1 account_runtime.cache_env).
    std::map<std::string, std::string> env = {{"PATH", path}, {"LANG", "en_US.UTF-8"}};
    env["TMPDIR"] = run.tmp;
    env["TMPPREFIX"] = run.tmp + "/zsh";
    if (seat.is_admin) {
        std::error_code ec;
        fs::create_directories(run.tmp, ec);
#if !defined(_WIN32)
        (void)::chmod(run.tmp.c_str(), 0700);
#endif
    } else {
        env["PYTHONPYCACHEPREFIX"] = run.tmp + "/pycache";
        env["XDG_CACHE_HOME"] = run.tmp + "/cache";
        env["GOCACHE"] = run.tmp + "/go-build";
        env["NPM_CONFIG_CACHE"] = run.tmp + "/npm";  // npm reads either case; the wall takes npm_ for a token
    }
    drivers::add_no_keychain_git_env(env);
    for (const auto& [name, value] : env) request.server_env.push_back(name + "=" + value);
    for (std::string& kv : git_identity(seat.seat_name)) request.server_env.push_back(std::move(kv));
    if (seat.is_admin) return {};

    // What the shell reads to run what is on its PATH, and never a folder of the login's, of another AI's or of the
    // server's: such a one is left out, not a reason to refuse the command.
    std::vector<std::string> kept_out = seat.sibling_homes;
    kept_out.insert(kept_out.end(), seat.keep_out.begin(), seat.keep_out.end());
    kept_out.push_back(state);
    if (!seat.account_home.empty()) kept_out.push_back(seat.account_home);
    for (const char* name : {"NEXUS_CORE_HOME", "NEXUS_VAULT_WRAP_DIR"}) {
        std::string value;
        if (core::platform::environment_value(name, value) && !value.empty()) kept_out.push_back(value);
    }
    if (!home.empty()) {
        for (const char* sub : kProtected) kept_out.push_back(home + "/" + sub);
    }
    // Nor one the AI writes: a link it made there would have its target read.
    kept_out.insert(kept_out.end(), seat.rw_roots.begin(), seat.rw_roots.end());
    for (std::string& p : kept_out) p = real_path(p);
    const std::string real_home = home.empty() ? std::string() : real_path(home);
#if defined(__APPLE__)
    std::vector<std::string> system = wall::darwin_system_roots();
    system.insert(system.end(), {"/opt/homebrew", "/opt/local"});
#else
    const std::vector<std::string>& system = wall::linux_system_roots();
#endif
    request.server_read_dirs = toolchain_reads(path, system, [&](const std::string& d) {
        if (!real_home.empty() && under(real_home, d)) return false;
        for (const std::string& p : kept_out) {
            if (!p.empty() && overlaps(d, p)) return false;
        }
        std::vector<std::string> dropped;
        (void)wall::wall_floor({d}, root, home, {}, &dropped);
        return dropped.empty();
    });
    request.own_harness_reads = antigravity_reads(run.session.antigravity_home, run.session.conversation, state);
    {
        std::lock_guard<std::mutex> lock(shared.stand_ins_mu);
        if (shared.stand_ins.empty()) {
            const std::string dir = state + "/drivers/shell-stand-ins";
            std::error_code ec;
            fs::create_directories(dir, ec);
#if !defined(_WIN32)
            (void)::chmod(dir.c_str(), 0700);
#endif
            if (!ec && wall::write_ssh_stand_ins(dir).ok) shared.stand_ins = dir;
        }
        request.stand_in_dir = shared.stand_ins;
    }
#if defined(__APPLE__)
    for (const std::string_view rel : kProtectedProjectPaths) seat.deny_write.push_back(root + "/" + std::string(rel));
#elif !defined(_WIN32)
    std::shared_ptr<ProtectedProject> project;
    {
        std::lock_guard<std::mutex> lock(shared.projects_mu);
        std::shared_ptr<ProtectedProject>& p = shared.projects[root];
        if (!p) p = std::make_shared<ProtectedProject>(root);
        project = p;
    }
    run.guarded = ProtectedProject::hold(std::move(project), cancel);
    if (!run.guarded) return refused("cancelled");
#endif
    return {};
}

void ProjectShell::finish(Run& run, WalledRunResult& result, const std::atomic<bool>& cancel) {
    auto done = [&run](bool ok, std::string text) {
        std::lock_guard<std::mutex> lock(run.mu);
        run.answer.emplace(ok, std::move(text));
    };
    if (run.guarded) {
        const std::string changed = run.guarded->leave(&cancel);
        run.guarded.reset();
        if (!changed.empty()) {
            return done(false, "Refused: protected path " + changed + " cannot be modified inside the sandbox");
        }
    }
    if (result.cancelled || !result.launched || (!result.error.empty() && !result.timed_out)) return;
    broker::ProjectShellEnd end;
    end.timed_out = result.timed_out;
    end.exit_code = result.signaled ? -result.exit_code : result.exit_code;
    end.output = result.stdout_text;
    end.cut = result.stdout_truncated;
    if (!result.wall_line.empty()) {
        // With a conversation's first call, with any whose wall is another than those shown before, and with one the wall
        // refused: it would not start, or the output says a path was not permitted.
        bool show = result.exit_code == 125 || result.exit_code == 126 ||
                    end.output.find("Operation not permitted") != std::string::npos ||
                    end.output.find("Permission denied") != std::string::npos;
        {
            std::lock_guard<std::mutex> lock(run.banner->mu);
            if (run.banner->shown.find(result.wall_line) == run.banner->shown.end()) show = true;
            if (show) run.banner->shown[result.wall_line] = true;
        }
        const bool failed = end.timed_out || end.exit_code != 0;
        if (show && failed) end.after = wall_note(run.tmp, result.wall_line);
        if (show && end.after.empty()) {
            constexpr std::size_t kMost = 2048;
            end.after = result.wall_line.size() <= kMost
                            ? result.wall_line + "\n"
                            : result.wall_line.substr(0, kMost) + "... [the WALL line is " +
                                  std::to_string(result.wall_line.size()) + " bytes]\n";
        }
    }
    done(!end.timed_out && end.exit_code == 0, broker::project_shell_answer(run.ask, end));
}

}  // namespace nexus::app::engine
