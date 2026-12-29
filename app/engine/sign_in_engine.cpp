// The engine's half of the providers' sign-ins (app/engine/sign_in_runner.h): whose home a login goes to, the words of
// its page, the vault it may go to, and the move of a session to the account that was signed in.
#include "app/engine/engine.h"

#include "app/drivers/rooms.h"
#include "app/engine/claude_renewer.h"
#include "app/engine/claude_token.h"
#include "app/engine/secret_service.h"
#include "app/engine/sign_in_runner.h"
#include "app/engine/tab_start.h"
#include "app/signin/signin_gate.h"
#include "app/signin/vendor_login.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = starlark::detail;

// The Codex accounts the person listed as paid personal ones, whose login must be that identity's Personal workspace
// (v1 codex_account.py personal_email: profile/config.json "personal_chatgpt_accounts").
std::set<std::string> personal_codex_accounts(const std::string& state_dir) {
    std::set<std::string> out;
    std::string text;
    if (!core::platform::read_file(state_dir + "/profile/config.json", 1u << 20, text).ok()) return out;
    jl::JsonValue doc;
    std::string bad;
    if (!jl::parse_json(text, doc, bad) || doc.as_object() == nullptr) return out;
    const auto it = doc.as_object()->find("personal_chatgpt_accounts");
    if (it == doc.as_object()->end() || it->second.as_array() == nullptr) return out;
    for (const jl::JsonValue& name : *it->second.as_array()) {
        if (name.as_string() != nullptr) out.insert(*name.as_string());
    }
    return out;
}

}  // namespace

bool login_there(const std::string& home, drivers::Harness harness) {
    const auto file = signin::vendor_login_file(drivers::harness_name(harness));
    if (!file) return false;
    std::filesystem::path path = home;
    for (const std::string& dir : file->dirs) path /= dir;
    std::error_code ec;     // one that cannot be looked at is there
    return std::filesystem::symlink_status(path / file->name, ec).type() != std::filesystem::file_type::not_found;
}

void UnifiedServerEngine::open_sign_ins(const std::map<std::string, std::string>& binaries, const PlatformWallEnforcer* wall,
                                        const std::map<std::string, std::string>& driver_env) {
    // With no provider's program set up, nothing here could sign anyone in: the hub asks for a paste where it can.
    if (binaries.empty() || !secrets_) return;
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::absolute(cfg_.state_dir, ec) / "harness";
    if (ec) return;
    SignInRunner::Env env;
    env.jobs = shared_async_jobs();
    env.conn = default_async_conn_;
    env.wall = wall;
    env.harness_root = root.string();
    for (const char* name : {"USER", "LOGNAME"}) {
        if (const auto it = driver_env.find(name); it != driver_env.end()) env.user.insert(*it);
    }
    for (const auto& [provider, program] : binaries) {
        const auto harness = drivers::parse_harness(provider);
        if (harness && *harness != drivers::Harness::Mock && std::filesystem::is_regular_file(program, ec)) env.providers.insert(provider);
    }
    env.personal_codex = personal_codex_accounts(cfg_.state_dir);
    env.accounts = [this] { return secrets_ ? secrets_->accounts() : std::vector<signin::HubAccount>{}; };
    env.target = [this, root, binaries](const signin::HubAccount& account) -> std::optional<SignInRunner::Target> {
        const auto harness = drivers::parse_harness(account.provider);
        if (!harness || !drivers_ || !secrets_) return std::nullopt;
        const auto known = binaries.find(account.provider);
        const auto home_of = [&](const std::string& ai, const std::string& session_home = {}) {
            return session_home.empty() ? home_of_account(root.parent_path().string(), launch_roster_, *harness, ai, account.name)
                                        : session_home;
        };
        const bool claude = *harness == drivers::Harness::Claude;
        const drivers::SessionConfig* found = nullptr;
        bool held = false;
        // A session whose home holds another account's login is no place for this one's (login_home_taken).
        const auto may = [&](const drivers::SessionConfig& tab) {
            return tab.account == account.name && tab.harness == *harness &&
                   (claude || login_home_taken(tab.ai_name, *harness, tab.account_home, account.name).empty());
        };
        const auto* pressed = drivers_->session(std::to_string(secrets_->hub().pressed_in(account.name)));
        if (pressed != nullptr && may(pressed->config)) {
            found = &pressed->config;
            held = true;    // the person's own choice: no other is looked for
        }
        for (const std::string& sid : drivers_->session_ids()) {
            const auto* s = drivers_->session(sid);
            if (s == nullptr || (found != nullptr && (held || !s->sign_in_held)) || !may(s->config) || !drivers_->tab_is_open(sid)) continue;
            found = &s->config;
            held = s->sign_in_held;
        }
        SignInRunner::Target out;
        if (found != nullptr) {
            out.home = home_of(found->ai_name, found->account_home);
            out.ai = found->ai_name;
            out.binary = found->binary;
        } else if (!claude) {
            // No session is on it: the first AI it is given to whose home holds no other account's login.
            for (const std::string& ai : secrets_->given_to(account.name)) {
                const std::string home = home_of(ai);
                if (login_home_taken(ai, *harness, home, account.name).empty()) {
                    out.home = home;
                    out.ai = ai;
                    break;
                }
            }
            if (out.home.empty()) return std::nullopt;
        }
        if (out.binary.empty() && known != binaries.end()) out.binary = known->second;
        return out;
    };
    env.words = [this](const std::string& part, const std::string& provider, const std::string& account) {
        const auto said = starlark_->call("scripts/views/secret_words.star", "sign_in_page",
                                          "[" + jl::json_escape(part) + "," + jl::json_escape(provider) + "," +
                                              jl::json_escape(account) + "]");
        jl::JsonValue value;
        std::string bad;
        if (!said.ok || !jl::parse_json(said.result_json, value, bad) || value.as_string() == nullptr) return std::string();
        return *value.as_string();
    };
    env.keep_claude = [this](const std::string& account) -> SignInRunner::Env::Keep {
        VaultClaudeSignInStore::Where where{cfg_.state_dir + "/vault", cfg_.vault_wrap_store, roster_mas_owner_, account,
                                            claude_sign_in_seats(claude_account_roster(account).holders)};
        return [where = std::move(where), saving = claude_sign_ins_saving()](
                   const signin::SecretValue& record, const std::function<bool()>& stopped, std::string* why) {
            struct Saving {  // claude_renewals_left_ms counts it
                std::atomic<int>& n;
                explicit Saving(std::atomic<int>& count) : n(count) { n.fetch_add(1); }
                ~Saving() { n.fetch_sub(1); }
            } counted(*saving);
            return store_claude_sign_in(where, vault::SecretBytes(std::string_view(record.bytes())),
                                        sign_in_save_pause(stopped, renewal_pause), *why);
        };
    };
    env.claim = [this](const signin::HubAccount& account, const SignInRunner::Target& target) {
        const auto harness = drivers::parse_harness(account.provider);
        return harness && (*harness == drivers::Harness::Claude || login_home_taken(target.ai, *harness, target.home, account.name).empty());
    };
    env.holder = [this](const std::string& provider, const std::string& ai) {
        const auto harness = drivers::parse_harness(provider);
        return harness ? login_home_holder(*harness, ai) : std::string();
    };
    env.over = [this](const std::string& account) {
        if (drivers_) (void)drivers_->login_answered(account, bus_clock_ ? bus_clock_->now_ms() : 0);
    };
    env.now_ms = [this] { return bus_clock_ ? bus_clock_->now_ms() : std::uint64_t{0}; };
    env.run = cfg_.sign_in_run_override;
    sign_ins_ = std::make_unique<SignInRunner>(std::move(env), secrets_->hub());
    secrets_->set_runner(sign_ins_->hooks(), signin::localHostName());
}

std::string UnifiedServerEngine::login_home_holder(drivers::Harness harness, const std::string& ai) const {
    const auto it = launch_roster_.home_account.find(home_key(harness, ai));
    return it == launch_roster_.home_account.end() || !login_in_home(harness) ? std::string() : it->second;
}

std::string UnifiedServerEngine::login_home_taken(const std::string& ai, drivers::Harness harness, const std::string& home,
                                                  const std::string& account) const {
    if (!login_in_home(harness)) return {};
    std::error_code ec;
    const std::string state = std::filesystem::absolute(cfg_.state_dir, ec).string();
    const std::string shared = drivers::harness_home(state, harness, ai);
    const std::string in = home.empty() ? home_of_account(state, launch_roster_, harness, ai, account) : home;
    if (sign_ins_) {
        if (const std::string busy = sign_ins_->running_in(in); !busy.empty() && busy != account) return busy;
    }
    if (!login_there(in, harness)) return {};
    if (same_directory(in, shared)) {
        if (const std::string holder = login_home_holder(harness, ai); !holder.empty()) return holder == account ? std::string() : holder;
    }
    // A home no record names: the account of a tab that uses it.
    std::string other;
    for (const std::string& sid : drivers_->session_ids()) {
        const auto* s = drivers_->session(sid);
        // A closed tab counts too: whose the login is that no record names is not known, and it is not written over.
        if (s == nullptr || s->config.harness != harness) continue;
        const std::string& theirs = s->config.account_home;
        if (!same_directory(theirs.empty() ? home_of_account(state, launch_roster_, harness, s->config.ai_name, s->config.account) : theirs, in)) continue;
        if (s->config.account != account) other = s->config.account;
    }
    return other;
}

std::optional<drivers::SessionConfig> UnifiedServerEngine::on_account(const drivers::SessionConfig& cfg,
                                                                      const std::string& account) const {
    const auto provider = launch_roster_.provider_of.find(account);
    if (provider == launch_roster_.provider_of.end()) return std::nullopt;
    const auto harness = drivers::parse_harness(provider->second);
    if (!harness || *harness == drivers::Harness::Mock) return std::nullopt;
    drivers::SessionConfig next = cfg;
    next.account = account;
    next.harness = *harness;
    next.api_billed = std::find(launch_roster_.subscriptions.begin(), launch_roster_.subscriptions.end(), account) ==
                      launch_roster_.subscriptions.end();
    if (const auto ai = launch_roster_.ais.find(cfg.ai_name); ai != launch_roster_.ais.end()) {
        next.limited = roster_limited(ai->second.settings, launch_roster_.subscriptions, account);
    }
    std::error_code ec;
    next.account_home = home_of_account(std::filesystem::absolute(cfg_.state_dir, ec).string(), launch_roster_, *harness,
                                        cfg.ai_name, account);
    if (*harness != cfg.harness) {
        // Another harness takes no program, model or effort of the old one (settle_account).
        const auto program = launch_roster_.programs.find(provider->second);
        next.binary = program == launch_roster_.programs.end() ? std::string() : program->second;
        next.model.clear();
        next.effort.clear();
        if (next.binary.empty()) return std::nullopt;
    }
    if (next.account_home.empty() || !tab_start_refusal(launch_roster_, next).empty()) return std::nullopt;
    return next;
}

std::pair<std::string, std::size_t> UnifiedServerEngine::account_switched_words(const std::string& ai,
                                                                                const std::string& account) const {
    std::string email, label = account;
    if (ai_facts_) {
        for (const auto& linked : ai_facts_->record(ai).accounts) {
            if (linked.name != account) continue;
            email = linked.email;
            if (!linked.label.empty()) label = linked.label;
        }
    }
    if (!starlark_) return {};
    const auto said = starlark_->call("scripts/views/session_labels.star", "account_switched",
                                      "[" + jl::json_escape(email) + "," + jl::json_escape(label) + "]");
    jl::JsonValue value;
    std::string bad;
    if (!said.ok || !jl::parse_json(said.result_json, value, bad)) return {};
    const auto* parts = value.as_array();
    if (parts == nullptr || parts->size() != 2 || (*parts)[0].as_string() == nullptr || (*parts)[1].as_string() == nullptr) return {};
    return {*(*parts)[0].as_string() + *(*parts)[1].as_string(), (*parts)[0].as_string()->size()};
}

// Another of the session's AI's accounts, of any provider, as its person chose or its sign-in turned out. Each account's
// login is in its own home, or in the vault (Claude's), so nothing of a login moves: the driver starts again there.
bool UnifiedServerEngine::switch_session_account(const std::string& session_id, const std::string& account) {
    const auto* s = drivers_ ? drivers_->session(session_id) : nullptr;
    if (s == nullptr) return false;
    const std::string from = s->config.account;
    const auto next = on_account(s->config, account);
    if (!next) return false;
    const auto [text, mark] = account_switched_words(next->ai_name, account);
    const auto moved = drivers_->switch_account(*next, text, mark, bus_clock_ ? bus_clock_->now_ms() : 0);
    if (!moved.is_ok()) {
        std::fprintf(stderr, "nexus engine: session %s was not moved to %s: %s\n", session_id.c_str(), account.c_str(),
                     moved.message().c_str());
        return false;
    }
    // The person's own switch asks what is left of it; one that waits for its turn's end asks then.
    if (from != account && s->config.account == account) account_chosen(session_id);
    return true;
}

void UnifiedServerEngine::carry_out_account_switches() {
    if (!drivers_) return;
    for (const std::string& sid : drivers_->accounts_to_switch()) {
        const auto* s = drivers_->session(sid);
        if (s == nullptr || switch_session_account(sid, std::string(s->next_account))) continue;
        std::fprintf(stderr, "nexus engine: session %s stays on %s: its AI no longer has the account it was to go to\n",
                     sid.c_str(), s->config.account.c_str());
        (void)drivers_->drop_account_switch(sid);
    }
}

}  // namespace nexus::app::engine
