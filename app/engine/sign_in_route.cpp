#include "app/engine/sign_in_route.h"

#include "app/drivers/wall_spec.h"
#include "app/starlark/json_lite.h"

#include <cctype>
#include <cstdlib>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;
using HeldPromptBranch = drivers::DriverSessionManager::HeldPromptBranch;

std::string args_of(std::initializer_list<std::string_view> strings) {
    std::string out = "[";
    bool first = true;
    for (const std::string_view s : strings) {
        if (!first) out += ",";
        first = false;
        out += jl::json_escape(s);
    }
    return out + "]";
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// The engine's sessions are named by their bus id; any other name has no bus session to hold.
std::optional<std::uint64_t> bus_id(const std::string& session_id) {
    if (session_id.empty() || session_id.size() > 20) return std::nullopt;
    for (const char c : session_id) {
        if (c < '0' || c > '9') return std::nullopt;
    }
    const std::uint64_t id = std::strtoull(session_id.c_str(), nullptr, 10);
    if (id == 0) return std::nullopt;
    return id;
}

}  // namespace

SignInRoute::SignInRoute(Env env, SignInLogins::Hooks runner) : env_(std::move(env)), logins_([&] {
    runner.output = [this](const LoginRun& run, std::string_view line) { on_output(run, line); };
    runner.ended = [this](const LoginRun& run, const WalledRunResult& result) { on_ended(run, result); };
    return std::move(runner);
}()) {}

bool SignInRoute::signs_in(drivers::Harness harness) {
    switch (harness) {
        case drivers::Harness::Codex:
        case drivers::Harness::Grok:
        case drivers::Harness::Antigravity:
        case drivers::Harness::Muse:
        case drivers::Harness::Mock:  // the test harness: its "login" is its own binary
            return true;
        case drivers::Harness::Claude:
            return false;
    }
    return false;
}

void SignInRoute::say(const std::string& session_id, std::string_view fn, const std::string& args_json) {
    if (!env_.drivers || !env_.words || env_.drivers->session(session_id) == nullptr) return;
    const std::optional<std::string> text = env_.words(fn, args_json);
    if (!text || text->empty()) return;
    (void)env_.drivers->append_mid_turn_notice(session_id, *text);
}

std::string SignInRoute::email_of(const std::string& account) const {
    if (!env_.account) return {};
    const auto facts = env_.account(account);
    // v1 names an account by its email only where its login is verified to be that email's: Claude's.
    return facts && facts->provider == "claude" ? facts->email : std::string();
}

drivers::Status SignInRoute::sign_in(const std::string& session_id) {
    if (!env_.drivers) return drivers::Status::refused("no driver manager");
    const drivers::SessionSnapshot* snap = env_.drivers->session(session_id);
    if (snap == nullptr) return drivers::Status::not_found("unknown session: " + session_id);
    const drivers::SessionConfig cfg = snap->config;
    const std::string provider(drivers::harness_name(cfg.harness));
    if (cfg.account.empty() || !signs_in(cfg.harness)) {
        say(session_id, "login_unavailable", args_of({cfg.account, provider, "no-login"}));
        return drivers::Status::ok();
    }

    drivers::HarnessLaunchOptions opts;
    opts.harness = cfg.harness;
    opts.binary = cfg.binary;
    opts.account_home = cfg.account_home;
    opts.login = true;
    if (env_.base_env) opts.base_env = env_.base_env(cfg);
    drivers::HarnessLaunchSpec spec;
    if (const drivers::Status built = drivers::build_launch_spec(opts, spec); !built.is_ok()) {
        say(session_id, "login_unavailable", args_of({cfg.account, provider, built.message()}));
        return drivers::Status::ok();
    }

    const std::optional<AsyncConnectionTag> conn = env_.bind ? env_.bind(cfg.ai_name, session_id) : std::nullopt;
    if (!conn) {
        say(session_id, "login_unavailable", args_of({cfg.account, provider, "no-runner"}));
        return drivers::Status::ok();
    }
    LoginStart start;
    start.account = cfg.account;
    start.provider = provider;
    start.ai_name = cfg.ai_name;
    start.session_id = session_id;
    start.conn = *conn;
    start.argv = spec.argv;
    for (const auto& [name, value] : spec.env) start.server_env.push_back(name + "=" + value);

    std::string why;
    switch (logins_.start(std::move(start), &why)) {
        case SignInLogins::Begun::Started:
            say(session_id, "login_started", args_of({cfg.account, provider}));
            break;
        case SignInLogins::Begun::AlreadyRunning:
            if (env_.unbind) env_.unbind(*conn);
            say(session_id, "login_running", args_of({cfg.account}));
            break;
        case SignInLogins::Begun::Refused:
            if (env_.unbind) env_.unbind(*conn);
            say(session_id, "login_unavailable", args_of({cfg.account, provider, why}));
            break;
    }
    return drivers::Status::ok();
}

drivers::Status SignInRoute::account(const std::string& session_id, const std::string& named) {
    if (!env_.drivers) return drivers::Status::refused("no driver manager");
    const drivers::SessionSnapshot* snap = env_.drivers->session(session_id);
    if (snap == nullptr) return drivers::Status::not_found("unknown session: " + session_id);
    const std::string account = snap->config.account;
    const std::string email = env_.account ? [&] {
        const auto facts = env_.account(account);
        return facts ? facts->email : std::string();
    }() : std::string();
    if (!account.empty() && (named == account || (!email.empty() && lower(named) == lower(email)))) {
        return sign_in(session_id);
    }
    say(session_id, "account_not_this", args_of({account}));
    return drivers::Status::ok();
}

void SignInRoute::tell_refused(const std::string& session_id) {
    if (!env_.drivers) return;
    const drivers::SessionSnapshot* snap = env_.drivers->session(session_id);
    if (snap == nullptr) return;
    const std::string account = snap->config.account;
    say(session_id, "prompt_refused", args_of({account, email_of(account)}));
}

HeldPromptBranch SignInRoute::branch(const drivers::SessionConfig& cfg) const {
    // A deliberate difference while this route runs no login for a harness (Claude's): refused, its session would have
    // no way out but a server restart. The person's prompt tries the login again instead.
    if (!signs_in(cfg.harness)) return HeldPromptBranch::StartsAgain;
    const auto facts = env_.account ? env_.account(cfg.account) : std::nullopt;
    // needsVerifiedLogin (hub.cpp:3830-3835): a Claude account with an email.
    if (facts && facts->provider == "claude" && !facts->email.empty()) return HeldPromptBranch::Refused;
    // The primary chat on an account that signs in through nexus (isPrimary && signsIn, hub.cpp:2775).
    if (env_.is_primary && env_.is_primary(cfg.session_id) && signs_in(cfg.harness)) return HeldPromptBranch::Refused;
    return HeldPromptBranch::StartsAgain;
}

std::map<std::string, std::map<std::uint64_t, std::string>> SignInRoute::signed_out_sessions(
    const drivers::DriverSessionManager& drivers) {
    std::map<std::string, std::map<std::uint64_t, std::string>> out;
    for (const std::string& sid : drivers.session_ids()) {
        const drivers::SessionSnapshot* snap = drivers.session(sid);
        if (snap == nullptr) continue;
        auto& mine = out[lower(snap->config.ai_name)];
        const std::optional<std::uint64_t> id = bus_id(sid);
        if (!id || snap->config.account.empty()) continue;
        if (snap->sign_in_held || drivers.account_signed_out(snap->config.account)) {
            mine.emplace(*id, snap->config.account);
        }
    }
    return out;
}

void SignInRoute::sync_bus_holds(bus::BusEngine& bus) const {
    if (!env_.drivers) return;
    for (auto& [ai, sessions] : signed_out_sessions(*env_.drivers)) {
        (void)bus.set_signed_out_sessions(ai, std::move(sessions));
    }
}

void SignInRoute::on_output(const LoginRun& run, std::string_view line) {
    say(run.session_id, "login_line", args_of({run.provider, line}));
}

void SignInRoute::on_ended(const LoginRun& run, const WalledRunResult& result) {
    const std::string email = email_of(run.account);
    std::string outcome;
    std::string detail;
    if (run.phase == LoginPhase::Landed) {
        outcome = "landed";
    } else if (run.phase == LoginPhase::Cancelled) {
        outcome = "cancelled";
    } else if (result.stopped) {
        outcome = "stopped";
    } else if (result.timed_out) {
        outcome = "timed_out";
    } else {
        outcome = "failed";
        if (!result.error.empty()) {
            detail = result.error;
        } else if (env_.words) {
            detail = env_.words("login_exit_detail",
                                "[" + std::to_string(result.exit_code) + "," +
                                    (result.signaled ? "true" : "false") + "]")
                         .value_or(std::string());
        }
    }
    say(run.session_id, "login_ended", args_of({run.account, email, outcome, detail}));
    if (env_.unbind) env_.unbind(run.conn);
    // Signed in: every session on the account opens at most one turn (v1 Drivers::signedIn).
    if (run.phase == LoginPhase::Landed && env_.drivers) {
        (void)env_.drivers->clear_account_sign_in_hold(run.account, env_.now_ms ? env_.now_ms() : 0);
    }
}

}  // namespace nexus::app::engine
