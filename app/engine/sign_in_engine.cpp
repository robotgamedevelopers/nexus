// The engine's half of the providers' sign-ins (app/engine/sign_in_runner.h): whose home a login goes to, the words of
// its page, the vault it may go to, and the move of a session to the account that was signed in.
#include "app/engine/engine.h"
#include "app/wall/kept_out.h"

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
    env.held = [this] { return import_held_; };
    env.wall = wall;
    env.harness_root = root.string();
    for (const char* name : {"USER", "LOGNAME", "PATH"}) {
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
            return session_home.empty() ? home_of_account(launch_roster_.state_dir, launch_roster_, *harness, ai, account.name)
                                        : session_home;
        };
        const bool claude = *harness == drivers::Harness::Claude;
        // As for a start of the AI's (tab_start_refusal): what ais.json says now, about the directories of its open tabs. A
        // closed tab keeps the settings it had, and says nothing here.
        const auto contradicts = [&](const std::string& ai, const std::string& home) -> std::string {
            const auto it = launch_roster_.ais.find(ai);
            if (it == launch_roster_.ais.end() || it->second.settings.keeps_out.empty()) return {};
            std::vector<wall::OwnDirectory> own;
            const auto has = [&own](std::string_view what, const std::string& dir) {
                const bool there = std::any_of(own.begin(), own.end(), [&](const wall::OwnDirectory& o) { return o.second == dir; });
                if (!dir.empty() && !there) own.emplace_back(what, dir);
            };
            has("account's home", home);
            has("memory directory", it->second.settings.memory_dir);
            has("cairns directory", it->second.settings.cairns_dir);
            for (const std::string& sid : drivers_->session_ids()) {
                const auto* s = drivers_->session(sid);
                if (s == nullptr || s->config.ai_name != ai || !drivers_->tab_is_open(sid)) continue;
                const drivers::SessionConfig tab = s->shown_config();
                has("project directory", tab.project_dir);
                has("memory directory", tab.memory_dir);
                has("account's home", tab.account_home);
            }
            return wall::kept_out_refusal(it->second.settings.keeps_out, own);
        };
        // Each tab as it is shown: one that goes to this account when its turn ends is on it, in the home it will have there.
        std::optional<drivers::SessionConfig> found;
        bool held = false;
        // With no tab pressed, an AI that ais.json contradicts is passed over for the next; its own answer only when no other
        // can have the login. A Claude login is the account's, not an AI's.
        std::optional<SignInRunner::Target> contradicted;
        const auto passed_over = [&](const std::string& ai, const std::string& home, const std::string& binary) {
            std::string why = claude ? std::string() : contradicts(ai, home);
            if (why.empty()) return false;
            if (!contradicted) contradicted = SignInRunner::Target{home, ai, binary, std::move(why)};
            return true;
        };
        // A session whose home holds another account's login is no place for this one's (login_home_taken).
        const auto may = [&](const drivers::SessionConfig& tab) {
            return tab.account == account.name && tab.harness == *harness &&
                   (claude || login_home_taken(tab.ai_name, *harness, tab.account_home, account.name).empty());
        };
        const auto* pressed = drivers_->session(std::to_string(secrets_->hub().pressed_in(account.name)));
        if (pressed != nullptr && may(pressed->shown_config())) {
            found = pressed->shown_config();
            held = true;    // the person's own choice: no other is looked for
        } else if (const auto its = secrets_->given_to(account.name); pressed != nullptr && !claude &&
                   std::find(its.begin(), its.end(), pressed->config.ai_name) != its.end()) {
            // The tab is on another of its AI's accounts, and goes to this one when it is signed in: its AI's own home for it,
            // never that of another AI that has the account too.
            const std::string& ai = pressed->config.ai_name;
            const std::string home = home_of(ai);
            if (!login_home_taken(ai, *harness, home, account.name).empty()) return std::nullopt;
            return SignInRunner::Target{home, ai, known != binaries.end() ? known->second : std::string(), contradicts(ai, home)};
        }
        for (const std::string& sid : drivers_->session_ids()) {
            const auto* s = drivers_->session(sid);
            if (s == nullptr || (found && (held || !s->sign_in_held)) || !may(s->shown_config()) || !drivers_->tab_is_open(sid)) continue;
            const drivers::SessionConfig tab = s->shown_config();
            if (passed_over(tab.ai_name, home_of(tab.ai_name, tab.account_home), tab.binary)) continue;
            found = tab;
            held = s->sign_in_held;
        }
        SignInRunner::Target out;
        if (found) {
            out.home = home_of(found->ai_name, found->account_home);
            out.ai = found->ai_name;
            out.binary = found->binary;
        } else if (!claude) {
            // No session is on it: the first AI it is given to whose home holds no other account's login.
            for (const std::string& ai : secrets_->given_to(account.name)) {
                const std::string home = home_of(ai);
                if (login_home_taken(ai, *harness, home, account.name).empty() && !passed_over(ai, home, {})) {
                    out.home = home;
                    out.ai = ai;
                    break;
                }
            }
            if (out.home.empty() && !contradicted) return std::nullopt;
            if (out.home.empty()) out = *contradicted;
        }
        if (out.binary.empty() && known != binaries.end()) out.binary = known->second;
        // The pressed tab's AI is judged whatever the login is; for a Claude login it alone is.
        if (claude) out.refused = pressed != nullptr ? contradicts(pressed->config.ai_name, {}) : std::string();
        else if (out.refused.empty()) out.refused = contradicts(out.ai, out.home);
        return out;
    };
    env.say = [this](const std::string& account, const std::string& line) {
        const auto tab = secrets_ && drivers_ ? secrets_->hub().pressed_in(account) : 0;
        if (tab != 0) (void)drivers_->append_mid_turn_notice(std::to_string(tab), line);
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
        // claude_renewals_left_ms counts the run from its start, for as long as this is kept: a login that is
        // whole just after a stop asked how long is left is still saved. (One whose program is told to end before it was
        // asked who signed in is given up, and the person signs in again.)
        struct Saving {
            std::shared_ptr<std::atomic<int>> n;
            explicit Saving(std::shared_ptr<std::atomic<int>> count) : n(std::move(count)) { n->fetch_add(1); }
            ~Saving() { n->fetch_sub(1); }
            Saving(const Saving&) = delete;
            Saving& operator=(const Saving&) = delete;
        };
        return [where = std::move(where), counted = std::make_shared<Saving>(claude_sign_ins_saving())](
                   const signin::SecretValue& record, const std::function<bool()>& stopped, std::string* why) {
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
    const std::string& state = launch_roster_.state_dir;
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

// Another of the session's AI's accounts, of any provider, as its sign-in turned out: the same change the person makes with
// /account (session_life.cpp choose_account), with nothing said of it here, since the sign-in's own card does. Each account's
// login is in its own home, or in the vault (Claude's), so nothing of a login moves. A turn that runs is not cut: the tab
// goes there when it has ended.
bool UnifiedServerEngine::switch_session_account(const std::string& session_id, const std::string& account) {
    const auto* s = drivers_ ? drivers_->session(session_id) : nullptr;
    if (s == nullptr || !account_linked(s->config.ai_name, account)) return false;
    auto launch = account_launch(s->config.ai_name, account);
    if (!launch) return false;
    drivers::SessionConfig next = s->config;
    next.account = account;
    next.harness = launch->harness;
    next.binary = launch->binary;
    next.account_home = launch->account_home;
    std::string why = tab_start_refusal(launch_roster_, next);
    if (why.empty()) {
        drivers::DriverSessionManager::AccountChange change;
        change.next = std::move(*launch);
        change.pinned = true;   // named by the person
        // Glenn, 2026-12-04 (v1 src/sync/hub.cpp:3201-3204): an AI with nothing to do goes on after its account is switched.
        if (const auto said = starlark_ ? starlark_->call("scripts/policy/account_choice.star", "go_on", "[]") : starlark::CallResult{};
            said.ok) {
            starlark::detail::JsonValue words;
            std::string unread;
            if (starlark::detail::parse_json(said.result_json, words, unread) && words.as_string()) change.go_on = *words.as_string();
        }
        const auto moved = drivers_->set_account(session_id, std::move(change), bus_clock_ ? bus_clock_->now_ms() : 0);
        if (!moved.is_ok()) why = moved.message();
    }
    if (!why.empty()) {
        std::fprintf(stderr, "nexus engine: session %s was not moved to %s: %s\n", session_id.c_str(), account.c_str(), why.c_str());
        return false;
    }
    account_chosen(session_id);  // the person's own switch asks what is left of it
    return true;
}

}  // namespace nexus::app::engine
