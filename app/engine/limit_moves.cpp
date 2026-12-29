// What a session goes on on after a limit ended its turn, chosen by the server once a loop pass (v1.0.80 src/sync/hub.cpp
// nextSubscription :5116-5190, rotate, switchModelAfterLimit :5563-5604). What the session does meanwhile, and how its
// request goes on once, is app/drivers/limit_moves.cpp's. Which one and the words are the game's:
// scripts/policy/after_limit.star.
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
#include "app/engine/tab_start.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

// v1's credits.reuse_seconds: an account that gave no reset time is taken for out this long.
constexpr std::uint64_t kUnknownResetMs = 5ULL * 60 * 1000;
constexpr std::size_t kMaxModel = 64;  // v1 Limits::setting

bool holds(const std::vector<std::string>& names, const std::string& name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

// Whether any session of the account's was refused so lately, with no reset said, that it is taken for out still: the
// usage book's mark, which an answer or a lower reading takes away.
bool refused_lately(const drivers::UsageBook& book, const std::string& account, std::uint64_t now_ms) {
    const auto usage = book.account(account);
    return usage && std::any_of(usage->windows.begin(), usage->windows.end(), [&](const drivers::UsageWindow& w) {
        return w.minutes == drivers::UsageBook::kLimitMinutes && w.observed_ms <= now_ms && now_ms - w.observed_ms < kUnknownResetMs;
    });
}

std::string list_json(const std::vector<std::string>& names) {
    std::string out = "[";
    for (const auto& name : names) out += (out.size() > 1 ? "," : "") + jl::json_escape(name);
    return out + "]";
}

}  // namespace

std::string UnifiedServerEngine::ask_after_limit(const char* fn, const std::string& fields) const {
    if (!starlark_) return {};
    const auto said = starlark_->call("scripts/policy/after_limit.star", fn, "[{" + fields + "}]");
    jl::JsonValue value;
    std::string why = said.error;
    if (said.ok && jl::parse_json(said.result_json, value, why) && value.as_string()) return *value.as_string();
    std::fprintf(stderr, "nexus engine: after_limit.star %s gave no answer: %s\n", fn, why.c_str());
    return {};
}

// Whether the AI has a login of the account's here: one to sign in to first is not gone to by itself.
bool UnifiedServerEngine::signed_in_here(const drivers::SessionConfig& cfg) const {
    if (drivers_->account_signed_out(cfg.account)) return false;
    if (cfg.harness != drivers::Harness::Claude) return login_there(cfg.account_home, cfg.harness);
    if (!vault_) return false;
    const ClaudeAccountRoster known = claude_account_roster(cfg.account);
    if (!known.email.empty()) {
        const auto is = verified_start(*vault_, cfg.account, known,
                                       static_cast<double>(bus_clock_ ? bus_clock_->now_ms() : 0ULL)).is;
        return is == VerifiedStart::Is::token || is == VerifiedStart::Is::renewing;
    }
    vault::SecretBytes token;
    bool found = false;
    return find_claude_token(*vault_, cfg.ai_name, cfg.account, known.holders, token, found).ok() && found;
}

void UnifiedServerEngine::settle_limits(std::uint64_t now_ms) {
    if (!drivers_ || !store_) return;
    for (const std::string& sid : drivers_->limits_to_choose()) {
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr) continue;
        const bool went = snap->limit.waits == drivers::SessionSnapshot::Limit::Waits::Model ? go_to_model(sid, *snap, now_ms)
                                                                                             : go_to_account(sid, *snap, now_ms);
        if (went) continue;
        if (const auto left = drivers_->leave_at_limit(sid); !left.is_ok()) {
            std::fprintf(stderr, "nexus engine: session %s after its limit: %s\n", sid.c_str(), left.message().c_str());
        }
    }
}

bool UnifiedServerEngine::go_to_account(const std::string& sid, const drivers::SessionSnapshot& snap, std::uint64_t now_ms) {
    const drivers::SessionConfig was = snap.config;
    const auto ai = launch_roster_.ais.find(was.ai_name);
    if (ai == launch_roster_.ais.end()) return false;
    std::vector<std::string> eligible;
    std::size_t out = 0;
    for (const std::string& name : ai->second.accounts) {
        // One billed by use is never chosen for the person (v1 subscriptionsFor).
        if (name == was.account || holds(snap.limit.tried, name) || !holds(launch_roster_.subscriptions, name)) continue;
        const auto launch = account_launch(was.ai_name, name);
        if (!launch) continue;
        drivers::SessionConfig next = was;
        next.account = name;
        next.harness = launch->harness;
        next.binary = launch->binary;
        next.account_home = launch->account_home;
        if (!tab_start_refusal(launch_roster_, next).empty() || !signed_in_here(next)) continue;
        if (drivers::CreditsBook::until(*store_, name, now_ms / 1000ULL) != 0 || refused_lately(drivers_->usage_book(), name, now_ms)) {
            ++out;
        } else {
            eligible.push_back(name);
        }
    }
    const std::string account = eligible.empty() ? std::string()
        : ask_after_limit("account_after_limit", "\"current\":" + jl::json_escape(was.account) + ",\"linked\":" +
                                                     list_json(ai->second.accounts) + ",\"eligible\":" + list_json(eligible));
    if (!holds(eligible, account)) {
        // The window's one "Out of credits" says it; why is the log's (Glenn, 2026-11-30).
        std::fprintf(stderr, "nexus engine: session %s: %s reached its usage limit, and %s has no other signed-in subscription "
                     "for this turn (%zu known to be out)\n", sid.c_str(), was.account.c_str(), was.ai_name.c_str(), out);
        return false;
    }
    const auto record = std::find_if(roster_account_records_.begin(), roster_account_records_.end(),
                                     [&](const auto& a) { return a.name == account; });
    std::string email, label;
    if (record != roster_account_records_.end()) {
        email = record->email;
        label = record->label;
    }
    const std::string notice = ask_after_limit("switched_to_account", "\"name\":" + jl::json_escape(account) + ",\"email\":" +
                                                                          jl::json_escape(email) + ",\"label\":" + jl::json_escape(label));
    // Where the email ends, or the label starts, as choose_account marks it.
    const auto at = notice.rfind(!email.empty() ? email : label.empty() ? account : label);
    drivers::DriverSessionManager::AccountChange change;
    change.next = *account_launch(was.ai_name, account);
    change.notice = notice;
    change.email_end = at == std::string::npos ? 0 : at + email.size();
    change.after_limit = true;
    if (const auto moved = drivers_->set_account(sid, std::move(change), now_ms); !moved.is_ok()) {
        std::fprintf(stderr, "nexus engine: session %s on %s: %s\n", sid.c_str(), account.c_str(), moved.message().c_str());
        const auto* now = drivers_->session(sid);
        if (now == nullptr || now->shown_account() != account) return false;     // it is left; else its start is tried again
    }
    std::fprintf(stderr, "nexus engine: session %s: %s reached its usage limit; it goes on on %s\n", sid.c_str(),
                 was.account.c_str(), account.c_str());
    return true;
}

bool UnifiedServerEngine::go_to_model(const std::string& sid, const drivers::SessionSnapshot& snap, std::uint64_t now_ms) {
    const drivers::SessionConfig cfg = snap.config;
    if (cfg.harness != drivers::Harness::Claude || snap.limit.model_switched || !signed_in_here(cfg)) return false;
    const std::string was = "\"was\":" + jl::json_escape(cfg.model);
    const std::string model = ask_after_limit("model_after_limit", "\"model\":" + jl::json_escape(cfg.model));
    if (model.empty() || model == cfg.model || model.size() > kMaxModel ||
        !std::all_of(model.begin(), model.end(), [](char c) { return c >= ' ' && c <= '~'; })) {
        return false;
    }
    const auto went = drivers_->switch_model_after_limit(
        sid, model, ask_after_limit("switched_to_model", was + ",\"model\":" + jl::json_escape(model)), now_ms);
    if (!went.is_ok()) std::fprintf(stderr, "nexus engine: session %s after its model's limit: %s\n", sid.c_str(), went.message().c_str());
    const auto* now = drivers_->session(sid);
    if (now == nullptr || now->config.model != model) return false;
    std::fprintf(stderr, "nexus engine: session %s: a model's limit; it goes on on %s\n", sid.c_str(), model.c_str());
    return true;
}

}  // namespace nexus::app::engine
