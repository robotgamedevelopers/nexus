// What a session goes on on after a limit ended its turn (app/drivers/model_limit.h), chosen by the server, once a loop pass:
//   - an account's limit, on the automatic choice: the AI's next account that may take the work (v1 Hub::rotate and
//     nextSubscription, src/sync/hub.cpp:5116-5220), its harness with it. None: the account is out as any is.
//   - the limit of Claude's model: another model, by itself, when the game says so (v1 Hub::switchModelAfterLimit,
//     hub.cpp:5574-5604); else it stays with the person.
// Which account, which model and the words are the game's: scripts/policy/after_limit.star.
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
#include "app/engine/tab_start.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

constexpr const char* kScript = "scripts/policy/after_limit.star";
constexpr std::size_t kMaxModel = 64;  // v1 Limits::setting

// 0 for one that is no number, which marks nothing.
std::uint64_t numeric_session_id(const std::string& sid) {
    std::uint64_t id = 0;
    const char* end = sid.data() + sid.size();
    const auto parsed = std::from_chars(sid.data(), end, id);
    return parsed.ec == std::errc{} && parsed.ptr == end ? id : 0;
}

std::string list_json(const std::vector<std::string>& names) {
    std::string out = "[";
    for (const auto& name : names) out += (out.size() > 1 ? "," : "") + jl::json_escape(name);
    return out + "]";
}

bool holds(const std::vector<std::string>& names, const std::string& name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

// A switch line as the script gives it: where its first part ends, a line break, the line.
std::pair<std::size_t, std::string> marked(const std::string& said) {
    const auto cut = said.find('\n');
    if (cut == std::string::npos || cut == 0 || cut > 6 || said.find_first_not_of("0123456789") != cut) return {0, said};
    return {std::stoul(said.substr(0, cut)), said.substr(cut + 1)};
}

}  // namespace

std::string UnifiedServerEngine::ask_after_limit(const char* fn, const std::string& args) const {
    if (!starlark_) return {};
    const auto said = starlark_->call(kScript, fn, "[" + args + "]");
    jl::JsonValue value;
    std::string why;
    if (!said.ok || !jl::parse_json(said.result_json, value, why)) {
        std::fprintf(stderr, "nexus engine: %s failed: %s\n", fn, said.ok ? why.c_str() : said.error.c_str());
        return {};
    }
    if (const auto* text = value.as_string()) return *text;
    return said.result_json == "true" ? "true" : std::string();
}

bool UnifiedServerEngine::has_login(const drivers::SessionConfig& cfg) const {
    if (drivers_->account_signed_out(cfg.account)) return false;
    if (cfg.harness != drivers::Harness::Claude || !vault_) return true;  // in the AI's home, which tab_start_refusal judges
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

// The session's settings on another of its AI's accounts, as at the server's open (provision_primary_drivers): the harness
// is the account's provider's, and another harness takes no program, home, model or effort of the old one.
std::optional<drivers::SessionConfig> UnifiedServerEngine::on_account(const drivers::SessionConfig& cfg,
                                                                      const std::string& account) const {
    const auto provider = launch_roster_.provider_of.find(account);
    if (provider == launch_roster_.provider_of.end()) return std::nullopt;
    const auto harness = drivers::parse_harness(provider->second);
    if (!harness || *harness == drivers::Harness::Mock) return std::nullopt;
    drivers::SessionConfig next = cfg;
    next.account = account;
    next.api_billed = !holds(launch_roster_.subscriptions, account);
    if (const auto ai = launch_roster_.ais.find(cfg.ai_name); ai != launch_roster_.ais.end()) {
        next.limited = roster_limited(ai->second.settings, launch_roster_.subscriptions, account);
    }
    if (*harness != cfg.harness) {
        const auto program = launch_roster_.programs.find(provider->second);
        if (program == launch_roster_.programs.end()) return std::nullopt;
        next.harness = *harness;
        next.binary = program->second;
        next.account_home = cfg_.state_dir + "/harness/" + provider->second + "/" + cfg.ai_name;
        next.model.clear();
        next.effort.clear();
    }
    return next;
}

void UnifiedServerEngine::settle_limits(std::uint64_t now_ms) {
    if (!drivers_ || !store_) return;
    for (const std::string& sid : drivers_->limits_reached()) {
        const auto* snap = drivers_->session(sid);
        if (snap == nullptr) continue;
        const bool done = drivers::awaits_choice(*snap) ? settle_model_limit(sid, *snap, now_ms)
                                                        : settle_account_limit(sid, *snap, now_ms);
        if (done) continue;
        std::string words;
        if (drivers::awaits_choice(*snap)) {
            words = ask_after_limit("left_to_person", "{}");
            if (words.empty()) words = "This model is at its limit. Choose another with /model to go on.";
        }
        if (const auto left = drivers_->limit_left(sid, now_ms, words); !left.is_ok()) {
            std::fprintf(stderr, "nexus engine: session %s after its limit: %s\n", sid.c_str(), left.message().c_str());
        }
    }
}

bool UnifiedServerEngine::settle_account_limit(const std::string& sid, const drivers::SessionSnapshot& snap,
                                               std::uint64_t now_ms) {
    const drivers::SessionConfig was = snap.config;
    const auto ai = launch_roster_.ais.find(was.ai_name);
    if (ai == launch_roster_.ais.end()) return false;
    const auto& linked = ai->second.accounts;
    std::vector<std::string> eligible;
    std::size_t out = 0;
    for (const std::string& name : linked) {
        // An API account is billed by use, so it is never chosen for the person (v1 subscriptionsFor).
        if (name == was.account || holds(snap.model_limit.spent_accounts, name) || !holds(launch_roster_.subscriptions, name)) {
            continue;
        }
        const auto next = on_account(was, name);
        if (!next || !tab_start_refusal(launch_roster_, *next).empty() || !has_login(*next)) continue;
        // Never to one known to be out until its reset (Glenn, 2026-12-01).
        if (drivers::CreditsBook::until(*store_, name, now_ms / 1000ULL) != 0) ++out;
        else eligible.push_back(name);
    }
    const std::string account = eligible.empty() ? std::string()
        : ask_after_limit("account_after_limit", "{\"current\":" + jl::json_escape(was.account) + ",\"linked\":" +
                                                     list_json(linked) + ",\"eligible\":" + list_json(eligible) + "}");
    if (!holds(eligible, account)) {
        // The window's one "Out of credits" says it; why is the log's (Glenn, 2026-11-30).
        std::fprintf(stderr, "nexus-server: session %s: the account %s reached its usage limit, and %s has no other signed-in "
                     "subscription for this turn (%zu known to be out)\n", sid.c_str(), was.account.c_str(),
                     was.ai_name.c_str(), out);
        return false;
    }
    if (const auto moved = drivers_->create_or_update_session(*on_account(was, account)); !moved.is_ok()) {
        std::fprintf(stderr, "nexus-server: session %s on %s: %s\n", sid.c_str(), account.c_str(), moved.message().c_str());
    }
    say_moved(sid, account);
    std::fprintf(stderr, "nexus-server: session %s: the account %s reached its usage limit; the session moved to %s\n",
                 sid.c_str(), was.account.c_str(), account.c_str());
    return true;
}

void UnifiedServerEngine::say_moved(const std::string& sid, const std::string& account) {
    const auto* now = drivers_->session(sid);
    if (now == nullptr || now->config.account != account) return;
    std::string email, label = account;
    if (ai_facts_) {
        for (const auto& linked : ai_facts_->record(now->config.ai_name).accounts) {
            if (linked.name != account) continue;
            email = linked.email;
            if (!linked.label.empty()) label = linked.label;
        }
    }
    const auto [mark, line] = marked(ask_after_limit("switched_to_account", "{\"email\":" + jl::json_escape(email) +
                                                                               ",\"label\":" + jl::json_escape(label) + "}"));
    if (!line.empty()) (void)drivers_->append_account_switch(sid, line, mark);
}

bool UnifiedServerEngine::settle_model_limit(const std::string& sid, const drivers::SessionSnapshot& snap,
                                             std::uint64_t now_ms) {
    const drivers::SessionConfig cfg = snap.config;
    // Once until a turn is answered: Claude may have refused the model that was chosen (session_settings.cpp).
    if (cfg.harness != drivers::Harness::Claude || snap.model_limit.switched || !has_login(cfg)) return false;
    std::string args = "{\"ai\":" + jl::json_escape(cfg.ai_name) + ",\"account\":" + jl::json_escape(cfg.account) +
                       ",\"was\":" + jl::json_escape(cfg.model);
    const std::string asked = args + ",\"model\":" + jl::json_escape(cfg.model) + "}";
    if (ask_after_limit("switch_model_after_limit", asked) != "true") return false;
    const std::string model = ask_after_limit("model_after_limit", asked);
    if (model.empty() || model == cfg.model || model.size() > kMaxModel ||
        !std::all_of(model.begin(), model.end(), [](char c) { return c >= ' ' && c <= '~'; })) {
        return false;
    }
    args += ",\"model\":" + jl::json_escape(model) + "}";
    const auto [mark, line] = marked(ask_after_limit("switched_to_model", args));
    if (const auto switched = drivers_->switch_model_after_limit(sid, model, line, mark, now_ms); !switched.is_ok()) {
        std::fprintf(stderr, "nexus-server: session %s after its model's limit: %s\n", sid.c_str(), switched.message().c_str());
        return false;
    }
    if (attention_) attention_->switched(numeric_session_id(sid), ask_after_limit("switched_mark", args));
    std::fprintf(stderr, "nexus-server: session %s: a model limit; it goes on on %s\n", sid.c_str(), model.c_str());
    return true;
}

}  // namespace nexus::app::engine
