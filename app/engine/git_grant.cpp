#include "app/engine/git_grant.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <utility>

#include "app/broker/confined_io.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_fleet.h"
#include "app/broker/ssh_github.h"
#include "app/broker/ssh_login.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace nexus::app::engine {

using core::platform::Code;
using core::platform::Handle;
using core::platform::Status;

namespace {

Status refused(std::string why) { return Status{Code::invalid, 0, std::move(why)}; }

constexpr const char* kKnownHosts = "known_hosts";  // in the run's scratch directory, its working directory
constexpr std::size_t kMostKnownHosts = 4u << 20;

std::string quoted(const std::string& word) {
    std::string out = "'";
    for (const char c : word) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}

#if !defined(_WIN32)
// <dir>/<name>, new and whole with a rename: whatever has that name is replaced, never written through.
bool put_file(int dir, const char* name, const std::string& bytes, mode_t mode) {
    const std::string fresh = std::string(".") + name + ".new";
    (void)::unlinkat(dir, fresh.c_str(), 0);
    Handle h(::openat(dir, fresh.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode));
    if (!h.valid()) return false;
    const int fd = static_cast<int>(h.get());
    std::size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return ::fchmod(fd, mode) == 0 && ::renameat(dir, fresh.c_str(), dir, name) == 0;
}

// A folder of this user's under `dir`, made when it is not there, and never one reached by a link.
Handle own_folder(int dir, const char* name) {
    if (::mkdirat(dir, name, 0700) != 0 && errno != EEXIST) return {};
    Handle h(::openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat st{};
    if (!h.valid() || ::fstat(static_cast<int>(h.get()), &st) != 0 || st.st_uid != ::geteuid()) return {};
    if ((st.st_mode & 0777) != 0700 && ::fchmod(static_cast<int>(h.get()), 0700) != 0) return {};
    return h;
}
#endif

std::string real(const std::string& p) {
    std::error_code ec;
    const fs::path c = fs::canonical(fs::path(p), ec);
    return ec ? std::string() : c.string();
}

// A key only this login reads, itself and no link to one.
bool is_own_key(const std::string& file) {
#if !defined(_WIN32)
    struct stat st{};
    return ::lstat(file.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 077) == 0;
#else
    (void)file;
    return false;
#endif
}

// The admin's second login in the profile's work-routes.json (v1.0.80 docs/accounts.md, "Project tools in a Claude session
// on macOS"; drivers/claude/src/main.ts): its own gh, without which its gh is the person's, and its own alias for one
// repository. False with why when its entry does not read, as v1 refused the start.
bool work_routes(const std::string& state_dir, const std::string& ai, bool admin, drivers::GitSettings& out, std::string& why) {
    std::string text;
    bool present = false;
    broker::JsonValue doc;
    if (!broker::read_own_config_file(state_dir + "/profile/work-routes.json", "work-routes.json", broker::kSshLoginConfigMost, text,
                                      present, why)) {
        return false;
    }
    if (!present) return true;
    if (!broker::parse_json(text, doc, why, true) || !doc.is_object()) {
        why = "work-routes.json must contain a JSON object";
        return false;
    }
    const broker::JsonValue* mine = doc.find(ai);
    if (mine == nullptr || !admin) return true;
    std::string gh, alias, repository;
    if (!mine->is_object() || !mine->get_string("ghConfig", gh) || gh.empty() || gh.front() != '/' ||
        !mine->get_string("githubAlias", alias) || !broker::is_git_host_name(alias) ||
        !mine->get_string("repository", repository) || broker::git_repository(repository) != repository) {
        why = "work-routes.json: " + ai + " needs a repository, a githubAlias and an absolute ghConfig";
        return false;
    }
    out.environment["GH_CONFIG_DIR"] = gh;
    out.config.emplace_back("url.git@" + alias + ":" + repository + ".git.insteadOf", "git@github.com:" + repository + ".git");
    return true;
}

std::vector<broker::GitHost> listed_hosts(const std::string& state_dir, std::string& why) {
    std::string text;
    bool present = false;
    std::vector<broker::GitHost> hosts;
    broker::JsonValue doc;
    if (!broker::read_own_config_file(state_dir + "/profile/config.json", "config.json", broker::kSshLoginConfigMost, text,
                                      present, why) ||
        !present) {
        return {};
    }
    if (!broker::parse_json(text, doc, why, true) || !broker::parse_git_hosts(doc, hosts, why)) return {};
    return hosts;
}

}  // namespace

std::size_t git_runs_at_once(std::uint64_t descriptor_limit) noexcept {
    if (descriptor_limit == 0) return 64;
    return static_cast<std::size_t>(std::clamp<std::uint64_t>(descriptor_limit / 128, 4, 64));
}

namespace {
// Of a limit of 10,240: 1,280 of one AI's wait and 2,560 of all, and 80 of one AI's run.
GitGateway::Limits gateway_limits(std::uint64_t descriptor_limit) {
    GitGateway::Limits l;
    if (descriptor_limit == 0) return l;
    l.waiting = static_cast<std::size_t>(std::max<std::uint64_t>(16, descriptor_limit / 8));
    l.all_waiting = 2 * l.waiting;
    return l;
}
}  // namespace

// ---- The registry's rows -------------------------------------------------------------------------------------------

GitRows::GitRows(std::string kept_file, std::function<std::uint64_t()> now_ms)
    : kept_file_(std::move(kept_file)), now_ms_(std::move(now_ms)) {
    std::string text, why;
    broker::JsonValue doc;
    if (kept_file_.empty() || !core::platform::read_file(kept_file_, 1u << 20, text).ok() ||
        !broker::parse_json(text, doc, why) || !doc.is_object()) {
        return;
    }
    for (const auto& [ai, v] : doc.object_val) {
        broker::GitIdentityRow row;
        (void)v.get_string("repository", row.repository);
        (void)v.get_string("github_ssh_alias", row.github_alias);
        (void)v.get_string("git_name", row.git_name);
        (void)v.get_string("git_email", row.git_email);
        rows_[ai] = std::move(row);
    }
}

GitRows::Rows GitRows::now() const {
    std::lock_guard<std::mutex> lock(mu_);
    return rows_;
}

bool GitRows::fresh() const {
    std::lock_guard<std::mutex> lock(mu_);
    return read_ && now_ms_() < read_at_ms_ + kFreshMs;
}

bool GitRows::due() const {
    if (fresh()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    return !failed_ || now_ms_() >= failed_at_ms_ + kAgainMs;
}

bool GitRows::get(const Read& read, Rows& out, std::string& why) {
    std::lock_guard<std::mutex> one(reading_);
    // While the registry does not answer, the last rows it gave this server serve, as v1's drivers kept theirs.
    const auto last = [&] {
        std::lock_guard<std::mutex> lock(mu_);
        if (!read_ && !learned_.empty()) {
            why.clear();
            out = learned_;
            return true;
        }
        if (!read_) {
            why = failed_why_.empty() ? "the AI registry's address could not be read" : failed_why_;
            return false;
        }
        why.clear();
        out = rows_;
        return true;
    };
    if (!fresh()) {
        std::string answer, left_out;
        Rows rows;
        if (!read || !due()) return last();
        if (!read(answer, why) || !broker::read_git_rows(answer, rows, left_out, why)) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                failed_why_ = why;
                failed_at_ms_ = now_ms_();
                failed_ = true;
            }
            return last();
        }
        if (!kept_file_.empty()) {
            broker::JsonValue doc = broker::JsonValue::make_object();
            for (const auto& [ai, row] : rows) {
                broker::JsonValue v = broker::JsonValue::make_object();
                v.set("repository", broker::JsonValue::make_string(row.repository));
                v.set("github_ssh_alias", broker::JsonValue::make_string(row.github_alias));
                v.set("git_name", broker::JsonValue::make_string(row.git_name));
                v.set("git_email", broker::JsonValue::make_string(row.git_email));
                doc.set(ai, std::move(v));
            }
#if !defined(_WIN32)
            const fs::path at(kept_file_);
            const Handle dir(::open(at.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
            // A copy for the next server's first starts: without it they have their default names.
            if (dir.valid()) {
                const bool kept = put_file(static_cast<int>(dir.get()), at.filename().c_str(), broker::dump_json(doc), 0600);
                (void)kept;
            }
#endif
        }
        std::lock_guard<std::mutex> lock(mu_);
        rows_ = std::move(rows);
        learned_.clear();
        read_ = true;
        failed_ = false;
        read_at_ms_ = now_ms_();
    }
    out = now();
    return true;
}

void GitRows::learn(const std::string& answer) {
    Rows rows;
    std::string left_out, why;
    if (!broker::read_git_rows(answer, rows, left_out, why)) return;
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& [ai, row] : rows) rows_[ai] = learned_[ai] = row;
}

// ---- The grant -----------------------------------------------------------------------------------------------------

struct GitGrant::Decided {
    broker::GitRoute route;
    std::string key_file;
    std::vector<std::string> known_hosts;
    std::string why;
    bool ok = false;
};

GitGrant::GitGrant(WalledProcessRunner& runner, AsyncJobCoordinator& jobs, Config config)
    : runner_(runner), jobs_(jobs), config_(std::move(config)),
      rows_(std::make_shared<GitRows>(config_.state_dir + "/broker/git-rows.json", config_.now_ms)),
      gateway_(gateway_limits(config_.descriptor_limit)) {}

GitGrant::~GitGrant() { close(); }

std::string GitGrant::helper_script(const std::string& connect_program) {
    const std::string head =
        "#!/bin/sh\n"
        "# git-connect <grant> <service> <repository>: an AI's git reaches the server, which reaches the git host for it.\n"
        "port=$(/bin/cat \"$1/port\" 2>/dev/null)\n"
        "[ -n \"$port\" ] || { echo \"nexus: this session has no way to the server's git; it has one from its next start\" >&2; "
        "exit 1; }\n";
    if (!connect_program.empty()) {
        return head + "exec " + quoted(connect_program) + " git-connect \"$port\" \"$1/token\" \"$2\" \"$3\"\n";
    }
    // It ends with nc, and holds no end of git's own by then: a shell that waited for the whole pipeline would keep a git
    // the server left waiting.
    return head +
           "exec 3<&0\n"
           "token=$(/bin/cat \"$1/token\") || exit 1\n"  // before nc connects: a connection that says nothing yet is the first to go
           "{ printf '%s %s %s\\n' \"$token\" \"$2\" \"$3\" && exec /bin/cat <&3; } | /usr/bin/nc 127.0.0.1 \"$port\" &\n"
           "exec 3<&- >&-\n"
           "wait $!\n";
}

Status GitGrant::open() {
    // Said at the server's start, as v1 did, not when somebody pushes.
    std::string root, hooks;
    if (const Status guard = push_guard(config_.state_dir, config_.login_home, root, hooks); !guard.ok()) {
        log_once("git: no AI starts: " + guard.what);
    } else if (hooks.empty()) {
        log_once(no_guard());
    }
#if defined(_WIN32)
    return refused("no git grant on this platform");
#else
#if defined(__linux__)
    if (config_.connect_program.empty()) return refused("nexus-wall-exec, which a walled git reaches the server by, was not found");
#endif
    const std::string state = real(config_.state_dir);
    if (state.empty()) return refused("no server directory");
    const Handle top(::open(state.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    const Handle drivers = top.valid() ? own_folder(static_cast<int>(top.get()), "drivers") : Handle{};
    const Handle folder = drivers.valid() ? own_folder(static_cast<int>(drivers.get()), "git-grant") : Handle{};
    if (!folder.valid() || !put_file(static_cast<int>(folder.get()), "git-connect", helper_script(config_.connect_program), 0700)) {
        return refused("the git helper could not be written in " + state + "/drivers/git-grant");
    }
    take_ports_away();
    if (Status st = gateway_.open([this] { jobs_.wake(); }); !st.ok()) return st;
    helper_ = state + "/drivers/git-grant/git-connect";
    // The registry is not read here: a job refuses an upgrade's drain, and each AI's own row comes with its start.
    return {};
#endif
}

void GitGrant::take_ports_away() {
    std::error_code ec;
    for (fs::directory_iterator it(config_.state_dir + "/drivers/git-ways", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code gone;
        fs::remove(it->path() / "port", gone);
    }
}

void GitGrant::close() {
    // Before the port is free: whoever listens on it next is not taken for the server.
    if (gateway_.port() != 0) take_ports_away();
    gateway_.close();
    lanes_.clear();
}

Status GitGrant::push_guard(const std::string& state_dir, const std::string& login_home, std::string& root, std::string& hooks) {
    root.clear();
    hooks.clear();
#if !defined(_WIN32)
    std::string place = state_dir + "/push-guard";
    struct stat st{};
    // Where v1 had it, and nova-fleet's play puts it.
    if (::lstat(place.c_str(), &st) != 0 && errno == ENOENT) place = login_home + "/.nexus/server/push-guard";
    if (::lstat(place.c_str(), &st) != 0 && errno == ENOENT) return {};
    const std::string at = real(place);
    // A link to nothing is not "none installed": somebody put it there.
    if (at.empty()) return refused("the push guard " + place + " cannot be reached");
    for (const std::string& dir : {at, at + "/git-hooks"}) {
        if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 022) != 0) {
            return refused("the push guard " + dir + " must be a directory of this user's that no one else can change");
        }
    }
    root = at;
    hooks = at + "/git-hooks";
#else
    (void)state_dir;
    (void)login_home;
#endif
    return {};
}

std::string GitGrant::no_guard() const {
    return "git: no push guard is installed at " + config_.login_home + "/.nexus/server/push-guard (a directory, or a link to "
           "one, holding git-hooks/): every AI's git runs without it";
}

std::string GitGrant::guarded(const std::string& ai, const std::string& email) const {
    for (const char* rules : {"/.config/nova-fleet/commit-guard", "/.nexus/server/fleet-config/commit-guard"}) {
        const std::string path = config_.login_home + rules;
        std::string text, why;
        bool present = false;
        if (!broker::read_own_config_file(path, path, 65536, text, present, why)) return ai + ": the commit guard's rules " + path + " cannot be read";
        if (present && broker::is_guarded_person(text, email)) {
            return ai + ": startup.git_email " + email + " is a person's address the commit guard protects";
        }
    }
    return {};
}

void GitGrant::log_once(const std::string& what) {
    if (said_.insert(what).second && config_.log) config_.log(what);
}

Status GitGrant::write_grant(const std::string& ai, bool home_only, std::string& dir) {
#if defined(_WIN32)
    (void)ai;
    (void)home_only;
    (void)dir;
    return refused("no git grant on this platform");
#else
    const std::string state = real(config_.state_dir);
    const std::string token = gateway_.token_of(ai, home_only), name = ai + (home_only ? ".home" : ".any");
    if (state.empty() || token.empty() || !broker::is_git_ai_name(ai)) return refused("no grant can be made for " + ai);
    const Handle top(::open(state.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    const Handle drivers = top.valid() ? own_folder(static_cast<int>(top.get()), "drivers") : Handle{};
    const Handle ways = drivers.valid() ? own_folder(static_cast<int>(drivers.get()), "git-ways") : Handle{};
    const Handle grant = ways.valid() ? own_folder(static_cast<int>(ways.get()), name.c_str()) : Handle{};
    dir = state + "/drivers/git-ways/" + name;
    if (!grant.valid() || !put_file(static_cast<int>(grant.get()), "token", token, 0600) ||
        !put_file(static_cast<int>(grant.get()), "port", std::to_string(gateway_.port()), 0600)) {
        return refused("its way to the server's git could not be written in " + dir);
    }
    return {};
#endif
}

Status GitGrant::settings(const std::string& ai, bool admin, bool home_only, drivers::GitSettings& out, bool look) {
    out = drivers::GitSettings{};
    if (!look && rows_->due()) refresh();
    const GitRows::Rows rows = rows_->now();
    broker::GitIdentityRow row;
    if (const auto it = rows.find(ai); it != rows.end()) row = it->second;
    std::string name, email, why = row.unusable;
    if (why.empty()) why = broker::git_address_taken(rows, ai);
    if (why.empty() && broker::git_identity(ai, row, name, email, why)) why = guarded(ai, email);
    if (!why.empty()) {
        log_once("git: " + why + "; it commits under its default name until the row is right");
        broker::GitIdentityRow plain;
        if (!broker::git_identity(ai, plain, name, email, why)) return refused(why);
    }
    out.environment = {{"GIT_AUTHOR_NAME", name}, {"GIT_AUTHOR_EMAIL", email}, {"GIT_COMMITTER_NAME", name}, {"GIT_COMMITTER_EMAIL", email}};
    if (!admin && !look && gateway_.port() != 0) {
        std::string dir;
        if (Status st = write_grant(ai, home_only, dir); !st.ok()) {
            log_once("git: " + ai + " has no way to a git host: " + st.what);
        } else {
            std::string hosts_why;
            const std::vector<broker::GitHost> hosts = listed_hosts(config_.state_dir, hosts_why);
            if (!hosts_why.empty() || hosts.empty()) {
                log_once("git: no git host but github.com: " + (hosts_why.empty() ? "none is listed in git_hosts of " + config_.state_dir + "/profile/config.json" : hosts_why));
            }
            // With no row at all, what it has is not known yet.
            std::optional<std::string> https;
            const std::string home = broker::github_home(row);
            if (home_only && !home.empty() && !row.github_alias.empty()) https = home + ".git";
            if (!home_only && (rows.count(ai) == 0 || !row.github_alias.empty())) https = "";
            out.config = broker::git_url_settings(hosts, ai, helper_, dir, https);
            out.read_dirs.push_back(fs::path(helper_).parent_path().string());
            out.read_dirs.push_back(dir);
            out.port = gateway_.port();
        }
    }
    std::string root, hooks;
    if (Status st = push_guard(config_.state_dir, config_.login_home, root, hooks); !st.ok()) return st;
    if (hooks.empty()) {
        log_once(no_guard());
    } else {
        out.config.emplace_back("core.hooksPath", hooks);
        out.read_dirs.push_back(root);
    }
    if (!work_routes(config_.state_dir, ai, admin, out, why)) return refused(why);
    return {};
}

void GitGrant::refresh() {
    if (refreshing_ || !config_.registry) return;
    std::string why;
    const GitRows::Read read = config_.registry(why);
    if (!read) return log_once("git: the AI registry is not read: " + why);
    AsyncJobSpec job;
    job.ai_name = "server";
    job.conn = config_.connection();
    job.tool_name = "git";
    job.started_at_ms = config_.now_ms();
    auto said = std::make_shared<std::string>();
    job.work = [rows = rows_, read, said](const std::atomic<bool>&) {
        GitRows::Rows ignored;
        return rows->get(read, ignored, *said) ? std::string("ok") : std::string("no");
    };
    job.on_reply = [this, said](std::string kind) {
        refreshing_ = false;
        if (kind == "no") log_once("git: the AI registry could not be read: " + *said);
    };
    job.make_error_reply = [](const std::string&) { return std::string("error"); };
    job.make_cancel_reply = job.make_stop_reply = [] { return std::string("error"); };
    refreshing_ = jobs_.submit(std::move(job)).ok();
}

std::size_t GitGrant::running() const {
    std::size_t n = 0;
    for (const auto& [ai, lane] : lanes_) n += lane.running;
    return n;
}

void GitGrant::look() {
    std::vector<GitAsk> asks = gateway_.take();
    std::set<std::string> who;
    for (GitAsk& a : asks) {
        who.insert(a.ai);
        lanes_[a.ai].waiting.push_back(std::move(a));
    }
    for (const std::string& ai : who) next(ai);
}

void GitGrant::next(const std::string& ai) {
    Lane& lane = lanes_[ai];
    const std::size_t most = git_runs_at_once(config_.descriptor_limit);
    while (!lane.waiting.empty() && lane.running < most) {
        GitAsk ask = std::move(lane.waiting.front());
        lane.waiting.pop_front();
        gateway_.left(ai);
        ++lane.running;
        start(std::move(ask));
    }
    if (lane.waiting.empty() && lane.running == 0) lanes_.erase(ai);
}

void GitGrant::ended(const std::string& ai) {
    const auto it = lanes_.find(ai);
    if (it == lanes_.end()) return;
    if (it->second.running > 0) --it->second.running;
    // One refused at once ends inside next(), which goes on with the rest itself.
}

bool GitGrant::decide(const GitAsk& ask, const std::string& state_dir, const std::string& home, GitRows& rows,
                      const GitRows::Read& read, const std::function<bool(const std::string&)>& own_key, Decided& out,
                      std::string& why) {
    const std::vector<broker::GitHost> hosts = listed_hosts(state_dir, why);
    // A list that does not read costs its own hosts; github.com still answers (docs/policy.md, "Git hosts").
    if (!why.empty() && ask.repository.front() == '@') return false;
    why.clear();
    GitRows::Rows all;
    if (!rows.get(read, all, why)) return false;
    const auto it = all.find(ask.ai);
    if (it == all.end()) {
        why = ask.ai + " has no row in the AI registry";
        return false;
    }
    if (!broker::route_git_request(hosts, ask.ai, it->second, ask.home_only, ask.repository, out.route, why)) return false;
    if (out.route.host == broker::kGithubHost) {
        for (const auto& [other, row] : all) {
            if (other != ask.ai && row.github_alias == out.route.alias) {
                why = ask.ai + "'s ssh alias " + out.route.alias + " is also " + other + "'s: each AI has a key of its own";
                return false;
            }
        }
    }
    out.key_file = broker::git_key_file(hosts, home, out.route.host, ask.ai, why);
    if (out.key_file.empty()) return false;
    out.known_hosts = {home + "/.ssh/known_hosts", "/etc/ssh/ssh_known_hosts"};
    if (!own_key(out.key_file)) {
        why = ask.ai + " has no key of its own for " + out.route.host + ": the server looks for it in ~/.ssh/nexus-" +
              out.route.host.substr(0, out.route.host.find('.')) + "/" + ask.ai + ", a file of its login's that no one else can read";
        return false;
    }
    return true;
}

void GitGrant::start(GitAsk ask) {
    std::string why;
    const std::string ai = ask.ai;
    auto held = std::make_shared<GitAsk>(std::move(ask));
    auto decided = std::make_shared<Decided>();
    AsyncJobSpec job;
    job.ai_name = ai;
    job.conn = config_.connection();
    job.tool_name = "git";
    job.started_at_ms = config_.now_ms();
    job.own_room = true;
    // Its address and password are the loop's to read, and only when a read is due.
    GitRows::Read read;
    if (rows_->due()) read = config_.registry ? config_.registry(why) : GitRows::Read{};
    job.work = [held, decided, read, rows = rows_, state = config_.state_dir, home = config_.login_home,
                own_key = config_.is_own_key ? config_.is_own_key : is_own_key](const std::atomic<bool>&) {
        decided->ok = decide(*held, state, home, *rows, read, own_key, *decided, decided->why);
        return std::string("ok");
    };
    job.on_reply = [this, held, decided, ai](std::string kind) {
        if (kind == "ok" && decided->ok) return run(std::move(*held), decided);
        if (kind == "ok") {
            log_once("nexus broker: ai=" + ai + " tool=git command=" + held->service + " result=refused: " + decided->why);
            refuse_git(*held, decided->why);
        } else if (kind == "error") {
            refuse_git(*held, "the server could not decide this");
        }
        ended(ai);
        next(ai);
    };
    job.make_error_reply = [](const std::string&) { return std::string("error"); };
    job.make_cancel_reply = job.make_stop_reply = [] { return std::string("stopped"); };
    if (const Status st = jobs_.submit(std::move(job)); !st.ok()) {
        refuse_git(*held, ai + " is stopped");
        ended(ai);
    }
}

void GitGrant::run(GitAsk ask, std::shared_ptr<Decided> decided) {
    const std::string ai = ask.ai;
    const std::string what = "nexus broker: ai=" + ai + " tool=git target=" + decided->route.host + "/" +
                             decided->route.repository + " command=" + ask.service + " result=";
    auto held = std::make_shared<GitAsk>(std::move(ask));
    broker::CommandSpec ssh;
    ssh.argv = broker::git_ssh_argv(decided->route, held->service, broker::kBrokerKeyFileToken, kKnownHosts);
    ssh.program = ssh.argv.front();
    ssh = broker::with_broker_key(std::move(ssh));

    WalledRunRequest req;
    req.caller_ai = ai;
    req.conn = config_.connection();
    req.tool_name = "git";
    req.mode = WalledRunMode::BrokerOwned;
    req.argv = std::move(ssh.argv);
    req.own_room = true;
    req.broker_stdio = held->connection;
    req.broker_stdio_end = [](Handle& connection, const WalledBackendOutcome& o) {
        if (o.cancelled) return;
        end_unanswered_git(connection, std::string("the git host's ssh ended with ") + (o.signaled ? "signal " : "exit ") +
                                           std::to_string(o.exit_code) + " before any answer");
    };
    req.broker_grant.net_tcp = {std::to_string(decided->route.port)};
    req.broker_key_secret = [decided](vault::SecretBytes& out) {
        const fs::path key(decided->key_file);
        std::string bytes, why;
        bool too_large = false;
        if (!broker::confined_read_bytes(key.parent_path().string(), key.filename().string(), 64u << 10, bytes, too_large, why)) {
            vault::wipe_memory(bytes.data(), bytes.size());
            return refused("the key for " + decided->route.host + " could not be read: " + why);
        }
        out = vault::SecretBytes(bytes);
        vault::wipe_memory(bytes.data(), bytes.size());
        return Status{};
    };
    req.broker_before = [decided](const std::string& scratch, const std::atomic<bool>&) {
        std::string pinned;
        for (const std::string& file : decided->known_hosts) {
            std::string text;
            if (core::platform::read_file(file, kMostKnownHosts, text).ok()) pinned += text + "\n";
        }
        if (pinned.empty()) return refused("the server's login has no known_hosts, so no git host's key is known");
        bool exists = false;
        std::string why;
        return broker::confined_create_new(scratch, kKnownHosts, pinned, exists, why)
                   ? Status{}
                   : refused("the git hosts' keys could not be put beside ssh: " + why);
    };
    const Status st = runner_.submit(std::move(req), [this, held, ai, what](WalledRunResult r) {
        std::string said = r.stopped || r.cancelled ? "stopped" : !r.launched ? "not started: " + r.error
                           : r.signaled                 ? "signal " + std::to_string(r.exit_code)
                                                        : "exit " + std::to_string(r.exit_code);
        if (r.launched && r.exit_code != 0) said += ": " + r.stderr_text.substr(0, std::min<std::size_t>(r.stderr_text.find('\n'), 300));
        if (config_.log) config_.log(what + said);
        // Stopped: its program may be ending still, and the connection is the run's until it has.
        if (!r.launched && !r.stopped && !r.cancelled) refuse_git(*held, r.error);
        ended(ai);
        next(ai);
    });
    if (!st.ok()) {
        refuse_git(*held, st.what);
        ended(ai);
        next(ai);
    }
}

}  // namespace nexus::app::engine
