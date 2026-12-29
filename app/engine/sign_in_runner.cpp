#include "app/engine/sign_in_runner.h"

#include "app/signin/vendor_login.h"
#include "app/wall/wall.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <utility>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace nexus::app::engine {

namespace {

using signin::HubAccount;
using signin::LoginEnd;
using signin::LoginJob;
using signin::LoginSaid;
using signin::SecretValue;

void log(const std::string& line) { std::fprintf(stderr, "nexus engine: %s\n", line.c_str()); }

std::string log_name(std::uint64_t id, const std::string& account) {
    return "sign-in " + std::to_string(id) + ": " + account + ": ";
}

// Where Codex's browser login listens for the browser's redirect (its own fixed port).
constexpr std::uint16_t kCodexLoginPort = 1455;

}  // namespace

std::optional<VendorLogin> vendor_login(drivers::Harness harness, LoginJob::How how, LoginJob::Step step, bool device,
                                        const std::string& binary, const std::string& stage, const std::string& email,
                                        const std::map<std::string, std::string>& user) {
    if (binary.empty() || binary.front() != '/' || stage.empty()) return std::nullopt;
    VendorLogin out;
    out.env = drivers::build_process_env(harness, stage, user, false, std::nullopt, {});
    // The stand-ins for a browser first; then what lies beside the vendor's program, as in v1 (signin_runner.cpp:427: a
    // program that is a script finds its interpreter there), the server's own places that its wall lets it read, and the
    // system's.
    std::string path = stage + "/bin:" + std::filesystem::path(binary).parent_path().string();
    const auto servers = [&user](std::string_view name) -> std::optional<std::string> {
        const auto it = user.find(std::string(name));
        return it == user.end() ? std::nullopt : std::optional<std::string>(it->second);
    };
#if defined(__APPLE__)
    const auto& reach = wall::darwin_system_roots();
#else
    const auto& reach = wall::linux_system_roots();
#endif
    for (const std::string& part : {drivers::driver_base_env(drivers::Harness::Claude, servers, false, reach)["PATH"],
                                    std::string("/usr/bin:/bin:/usr/sbin:/sbin")}) {
        for (std::size_t at = 0; at < part.size();) {
            const std::size_t end = std::min(part.find(':', at), part.size());
            const std::string dir = part.substr(at, end - at);
            if ((path + ":").find(":" + dir + ":") == std::string::npos) path += ":" + dir;
            at = end + 1;
        }
    }
    out.env["PATH"] = path;
    out.env["TERM"] = "xterm-256color";
    const bool confirm = step == LoginJob::Step::Confirm;
    switch (harness) {
        case drivers::Harness::Codex:
            if (confirm) return std::nullopt;
            out.argv = {binary, "login"};
            if (device) out.argv.emplace_back("--device-auth");
            else out.listen_tcp = {kCodexLoginPort};
            for (const char* setting : {"forced_login_method=\"chatgpt\"", "cli_auth_credentials_store=\"file\""}) {
                out.argv.emplace_back("-c");
                out.argv.emplace_back(setting);
            }
            return out;
        case drivers::Harness::Grok:
            if (confirm) return std::nullopt;
            out.argv = {binary, "login", "--device-auth"};
            return out;
        case drivers::Harness::Antigravity:
            if (confirm) return std::nullopt;
            out.argv = {binary, "acp", "--disable-telemetry", "--gemini-dir", stage + "/.gemini", "--cli_dir_name=.", "--login"};
            out.listen_tcp = {0};       // its language server's own, on this machine
            return out;
        case drivers::Harness::Muse: {
            if (!confirm) {
                out.argv = {binary, "login"};
                return out;
            }
            drivers::HarnessLaunchOptions opts;
            opts.harness = harness;
            opts.binary = binary;
            opts.account_home = stage;
            opts.include_project_tools = false;
            opts.base_env = user;
            drivers::HarnessLaunchSpec spec;
            if (!drivers::build_launch_spec(opts, spec).is_ok()) return std::nullopt;
            out.argv = std::move(spec.argv);
            return out;
        }
        case drivers::Harness::Claude:
            // Claude opens its page through the stand-in, which hands the address over (login_run.cpp furnish).
            out.env["BROWSER"] = stage + "/bin/open";
            out.env["CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC"] = "1";
            if (confirm) {
                out.argv = {binary, "auth", "status", "--json"};
                return out;
            }
            out.listen_tcp = {0};       // its own callback's
            if (how == LoginJob::How::ClaudeToken) {
                out.argv = {binary, "setup-token"};
            } else {
                out.argv = {binary, "auth", "login", "--claudeai"};
                if (!email.empty()) {
                    out.argv.emplace_back("--email");
                    out.argv.push_back(email);
                }
            }
            return out;
        case drivers::Harness::Mock:
            break;
    }
    return std::nullopt;
}

SignInRunner::SignInRunner(Env env, signin::SignInHub& hub) : env_(std::move(env)), hub_(hub) {
    if (!env_.run) env_.run = signin::run_login;
    sweep();
}

SignInRunner::~SignInRunner() {
    for (auto& [name, run] : runs_) run.inbox->stop();
}

std::optional<HubAccount> SignInRunner::account(const std::string& name) const {
    if (env_.accounts) {
        for (HubAccount& a : env_.accounts()) {
            if (a.name == name) return std::move(a);
        }
    }
    return std::nullopt;
}

// What a server that was killed left of its sign-ins: settled at the next one's start, off the loop, so that no login
// lies in a stage until somebody signs in there again.
void SignInRunner::sweep() {
    struct Left {
        std::string home;       // the work was beside it
        std::string provider;
        std::string account;    // whose home it is now: a login that another's run left is given up
    };
    std::vector<Left> homes;
    for (const char* provider : {"claude", "codex", "antigravity", "grok", "muse"}) {
        std::error_code ec;
        if (env_.harness_root.empty()) break;
        const std::filesystem::path dir = std::filesystem::path(env_.harness_root) / provider;
        constexpr std::string_view kBeside = ".signin-";
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            const std::string name = e.path().filename().string();
            if (name.rfind(kBeside, 0) != 0) continue;
            const std::string whose = name.substr(kBeside.size());
            homes.push_back({(dir / whose).string(), provider, env_.holder ? env_.holder(provider, whose) : std::string()});
        }
        // The homes of further accounts: each is its own account's, by its name.
        const std::filesystem::path more = std::filesystem::path(env_.harness_root).parent_path() / "harness-accounts" / provider;
        for (const auto& ai : std::filesystem::directory_iterator(more, ec)) {
            std::error_code in;
            for (const auto& e : std::filesystem::directory_iterator(ai.path(), in)) {
                const std::string name = e.path().filename().string();
                if (name.rfind(kBeside, 0) == 0) homes.push_back({(ai.path() / name.substr(kBeside.size())).string(), provider, name.substr(kBeside.size())});
            }
        }
    }
    if (homes.empty() || !env_.jobs) return;
    AsyncJobSpec spec;
    spec.ai_name = kSeat;
    spec.conn = env_.conn;
    spec.tool_name = "sign-in cleanup";
    spec.work = [homes](const std::atomic<bool>&) {
        for (const Left& left : homes) signin::sweep_login(left.home, left.provider, left.account);
        return std::string();
    };
    spec.on_reply = [](std::string) {};
    if (const auto st = env_.jobs->submit(std::move(spec)); !st.ok()) log("sign-in cleanup did not run: " + st.what);
}

signin::SignInHub::Runner SignInRunner::hooks() {
    signin::SignInHub::Runner r;
    r.start = [this](std::uint64_t id, const std::string& name, bool device) { start(id, name, device); };
    r.held = [this] { return env_.held && env_.held(); };
    r.signs_in = [this](const HubAccount& a) {
        if (env_.held && env_.held()) return false;
        return env_.providers.count(a.provider) != 0 && (a.provider == "claude" || (env_.target && env_.target(a)));
    };
    r.stop = [this](const std::string& name) {
        if (const auto w = waiting_.find(name); w != waiting_.end()) {
            never_started_.emplace_back(name, w->second.id);
            waiting_.erase(w);
        }
        if (const auto it = runs_.find(name); it != runs_.end()) it->second.inbox->stop();
    };
    r.code = [this](std::uint64_t id, const std::string& name, const SecretValue& code) {
        const auto it = runs_.find(name);
        if (it != runs_.end() && it->second.id == id) it->second.inbox->code(code);
        else log(log_name(id, name) + "a pasted code, dropped: its sign-in has ended");
    };
    r.replay = [this](std::uint64_t id, const std::string& name, const signin::SignInTarget& target, const SecretValue& query) {
        const auto it = runs_.find(name);
        if (it != runs_.end() && it->second.id == id) it->second.inbox->redirect(target, query);
        else log(log_name(id, name) + "a browser's answer, dropped: its sign-in has ended");
    };
    return r;
}

namespace {

struct ClaudeLoginTaker {
    std::string account;
    std::string email;
    SignInRunner::Env::Keep keep;
};

// Whoever signed in, the login is kept: under the account that was asked for when it is that one's, under the account
// whose email it is otherwise (nexus-claude-auth file_login). An identity no account here has cannot be kept where it
// would be read. `takers`: the asked account first.
void keep_claude_login(const std::vector<ClaudeLoginTaker>& takers, const std::function<bool()>& stopped, LoginEnd& end) {
    const auto taker = std::find_if(takers.begin(), takers.end(),
                                    [&](const ClaudeLoginTaker& t) { return signin::same_address(t.email, end.email); });
    std::string why;
    if (taker == takers.end()) {
        end = LoginEnd{LoginEnd::Kind::Ended, {}, {}, "it exited " + std::to_string(signin::login_status::kOtherEmail)};
    } else if (!taker->keep || !taker->keep(end.value, stopped, &why)) {
        end = LoginEnd{LoginEnd::Kind::Ended, {}, {}, "its login could not be kept: " + why};
    } else {
        end.account = taker->account;
        end.value = {};
    }
}

}  // namespace

bool same_directory(const std::string& a, const std::string& b) {
    std::error_code ea;
    std::error_code eb;
    const auto ca = std::filesystem::weakly_canonical(a, ea);
    const auto cb = std::filesystem::weakly_canonical(b, eb);
    return ea || eb ? a == b : ca == cb;
}

void SignInRunner::start(std::uint64_t id, const std::string& name, bool device) {
    if (const auto it = runs_.find(name); it != runs_.end()) {
        it->second.inbox->stop();
        waiting_[name] = Waiting{id, device};
        return;
    }
    // The hub is told of a start that failed by the next tick, never from inside its own call.
    Run run;
    run.id = id;
    run.inbox = std::make_shared<signin::LoginInbox>();
    run.heard = std::make_shared<Heard>();
    const std::shared_ptr<Heard> heard = run.heard;
    const auto refuse = [&](const std::string& why) {
        heard->end = LoginEnd{LoginEnd::Kind::Ended, {}, {}, why};
        runs_[name] = std::move(run);
    };
    if (env_.held && env_.held()) return refuse("the AIs are held until the person's word");
    const std::optional<HubAccount> a = account(name);
    if (!a) return refuse("this account was removed");
    run.provider = a->provider;
    const auto harness = drivers::parse_harness(a->provider);
    const std::optional<Target> target = env_.target ? env_.target(*a) : std::nullopt;
    // The target of a Claude login has no home: it goes to the vault.
    if (!harness || *harness == drivers::Harness::Mock || !target || target->binary.empty()) {
        return refuse("no program is set up to sign " + a->provider + " in");
    }
    if (!target->refused.empty()) {
        if (env_.say) env_.say(name, target->refused);
        return refuse(target->refused);
    }
    if (env_.wall == nullptr || !env_.jobs || env_.harness_root.empty()) return refuse("this server starts no programs");
    run.home = target->home;
    if (!target->home.empty() && env_.claim && !env_.claim(*a, *target)) return refuse("its home could not be kept for it");

    const bool claude = *harness == drivers::Harness::Claude;
    LoginJob job;
    job.provider = a->provider;
    job.account = a->name;
    job.device = device;
    job.how = !claude ? LoginJob::How::Vendor : a->email.empty() ? LoginJob::How::ClaudeToken : LoginJob::How::ClaudeVerified;
    job.home = claude ? env_.harness_root + "/claude/" + a->name : target->home;
    // The wall of a seat of its own, which no AI is: its directory is the one beside the home.
    const std::string work = signin::login_directory(job.home);
    const std::string seat = std::filesystem::path(work).filename().string();
    job.inbox = run.inbox;
    if (signin::usesLocalSignInPage(a->provider) && env_.words) {
        for (const char* part : {"title", "heading", "account", "code", "link", "waiting", "open", "saving", "done", "failed",
                                 "refused", "closed"}) {
            job.words[part] = env_.words(part, a->provider, a->name);
        }
    }
    if (a->provider == "codex" && !a->email.empty() && env_.personal_codex.count(a->name) != 0) {
        job.accept = [email = a->email](std::string_view raw) { return signin::codex_personal_login(raw, email); };
    }
    job.says = [heard](LoginSaid said) {
        const std::lock_guard<std::mutex> lock(heard->mu);
        heard->said.push_back(std::move(said));
    };
    // All of the wall that is asked of the loop's own state is asked here; the rest is planned where the run is.
    PlatformWallEnforcer::LoginWall wall;
    wall.seat_name = seat;
    wall.harness = *harness;
    wall.account = a->name;
    wall.account_home = work;
    wall.sibling_homes = env_.wall->sibling_homes(seat);
    job.command = [wall, enforcer = env_.wall, harness = *harness, how = job.how, device, binary = target->binary,
                   email = a->email, user = env_.user](LoginJob::Step step, const std::string& stage, const std::string& terminal,
                                                       signin::LoginCommand& out, std::string* why) {
        std::optional<VendorLogin> login = vendor_login(harness, how, step, device, binary, stage, email, user);
        if (!login) {
            *why = "no such command";
            return false;
        }
        PlatformWallEnforcer::LoginWall mine = wall;
        mine.stage = stage;
        mine.terminal = terminal;
        mine.listen_tcp = login->listen_tcp;
        out.argv = std::move(login->argv);
        for (const auto& [key, value] : login->env) out.env.push_back(key + "=" + value);
        const drivers::Status st = enforcer->wrap_login(mine, out.argv, out.keep);
        if (!st.is_ok()) *why = st.message();
        return st.is_ok();
    };

    std::vector<ClaudeLoginTaker> takers;
    if (job.how == LoginJob::How::ClaudeVerified && env_.keep_claude) {
        takers.push_back({a->name, a->email, env_.keep_claude(a->name)});
        for (const HubAccount& other : env_.accounts()) {
            if (other.provider != "claude" || other.email.empty() || other.name == a->name) continue;
            takers.push_back({other.name, other.email, env_.keep_claude(other.name)});
        }
    }

    AsyncJobSpec spec;
    spec.ai_name = kSeat;
    spec.conn = env_.conn;
    spec.tool_name = kTool;
    spec.started_at_ms = env_.now_ms ? env_.now_ms() : 0;
    spec.on_cancel = [inbox = run.inbox] { inbox->stop(); };
    spec.on_reply = [](std::string) {};
    spec.work = [job = std::move(job), heard, takers = std::move(takers), go = env_.run, root = env_.harness_root](const std::atomic<bool>& cancel) mutable {
#if !defined(_WIN32)
        // What the home lies in, when no driver has started there yet: under harness, or beside it (drivers/rooms.h).
        const std::filesystem::path top = std::filesystem::path(root).parent_path();
        const std::filesystem::path in = std::filesystem::path(job.home).parent_path();
        std::filesystem::path at = top;
        for (const auto& part : in.lexically_relative(top)) (void)::mkdir((at /= part).c_str(), 0700);
#endif
        LoginEnd end;
        try {
            end = go(job);
            if (end.kind == LoginEnd::Kind::ClaudeLogin) {
                keep_claude_login(takers, [&] { return cancel.load() || job.inbox->stopped(); }, end);
            }
        } catch (...) {     // out of memory, most likely: an end all the same, or the account would wait for it for ever
            end = LoginEnd{LoginEnd::Kind::Ended, {}, {}, "it could not be run"};
        }
        takers.clear();     // nothing is left to keep: a stop no longer waits for this run
        const std::lock_guard<std::mutex> lock(heard->mu);
        heard->end = std::move(end);
        return std::string();
    };
    if (const auto st = env_.jobs->submit(std::move(spec)); !st.ok()) return refuse(st.what);
    log(log_name(id, name) + a->provider + " sign-in started");
    runs_[name] = std::move(run);
}

std::string SignInRunner::running_in(const std::string& home) const {
    for (const auto& [name, run] : runs_) {
        if (!run.home.empty() && same_directory(run.home, home)) return name;
    }
    return {};
}

std::pair<std::uint64_t, std::uint64_t> SignInRunner::state_of(const std::string& name) const {
    const auto run = runs_.find(name);
    const auto next = waiting_.find(name);
    return {run == runs_.end() ? 0 : run->second.id, next == waiting_.end() ? 0 : next->second.id};
}

void SignInRunner::tick() {
    // Moved out first: the hub may stop another while it is told.
    for (const auto& [name, id] : std::exchange(never_started_, {})) {
        hub_.sign_in_exited(name, id, "it was ended");
        if (env_.over) env_.over(name);
    }
    std::vector<std::string> names;
    for (const auto& [name, run] : runs_) names.push_back(name);
    for (const std::string& name : names) {
        const auto it = runs_.find(name);
        if (it == runs_.end()) continue;
        const Run run = it->second;     // the hub may start and stop runs while it is told
        std::vector<LoginSaid> said;
        std::optional<LoginEnd> end;
        {
            const std::lock_guard<std::mutex> lock(run.heard->mu);
            said.swap(run.heard->said);
            end.swap(run.heard->end);
        }
        for (const LoginSaid& s : said) {
            switch (s.kind) {
                case LoginSaid::Kind::Url: hub_.sign_in_url(name, run.id, s.value); break;
                case LoginSaid::Kind::Page: hub_.sign_in_paste_page(name, run.id, s.value); break;
                case LoginSaid::Kind::CodeWanted: hub_.sign_in_code_wanted(name, run.id); break;
                case LoginSaid::Kind::Log: log(log_name(run.id, name) + s.line); break;
            }
        }
        if (!end) continue;
        runs_.erase(name);
        ended(name, run, std::move(*end));
        if (env_.over) env_.over(name);
        if (const auto next = waiting_.find(name); next != waiting_.end() && runs_.count(name) == 0) {
            const Waiting w = next->second;
            waiting_.erase(next);
            start(w.id, name, w.device);
        }
    }
}

void SignInRunner::ended(const std::string& name, const Run& run, LoginEnd end) {
    switch (end.kind) {
        case LoginEnd::Kind::Ended:
            hub_.sign_in_exited(name, run.id, end.why);
            return;
        case LoginEnd::Kind::SignedIn:
            signed_in(name, name, run);
            return;
        case LoginEnd::Kind::Token:
            hub_.sign_in_printed(name, end.value);
            return;
        case LoginEnd::Kind::ClaudeLogin:
            signed_in(name, end.account, run);      // kept by the run (keep_claude_login)
            return;
    }
}

void SignInRunner::signed_in(const std::string& asked, const std::string& actual, const Run& run) {
    confirming_ = actual;
    const auto flow = hub_.sign_ins().flowOf(asked);
    const bool live = flow && flow->first == run.id;
    if (live && actual == asked) hub_.sign_in_enrolled(asked, run.provider, run.id);
    else if (live) hub_.sign_in_enrolled_as(asked, actual, run.provider, run.id);
    else hub_.sign_in_late(actual);     // its flow ended first, and the login is there all the same
    confirming_.clear();
}

}  // namespace nexus::app::engine
