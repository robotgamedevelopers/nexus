// The engine's half of the providers' sign-ins (app/engine/sign_in_runner.h): whose home a login goes to, the words of
// its page, the vault it may go to, and the move of a session to the account that was signed in.
#include "app/engine/engine.h"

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

// The home a finished sign-in's login is written to, and that its vendor's program is checked against. The one place
// that says it: LoginHome puts the login file in it (login_home.cpp promote, the file by vendor_login.cpp login_file).
// `session_home` is the home of the session it is for, where one is on the account. Claude's login goes to the vault.
std::string login_home_path(const std::filesystem::path& harness_root, const std::string& provider, const std::string& ai,
                            const std::string& /*account*/, const std::string& session_home) {
    return session_home.empty() ? (harness_root / provider / ai).string() : session_home;
}

}  // namespace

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
            return login_home_path(root, account.provider, ai, account.name, session_home);
        };
        const drivers::SessionConfig* found = nullptr;
        bool held = false;
        const auto* pressed = drivers_->session(std::to_string(secrets_->hub().pressed_in(account.name)));
        if (pressed != nullptr && pressed->config.account == account.name && pressed->config.harness == *harness) {
            found = &pressed->config;
            held = true;    // the person's own choice: no other is looked for
        }
        for (const std::string& sid : drivers_->session_ids()) {
            const auto* s = drivers_->session(sid);
            if (s == nullptr || s->config.account != account.name || s->config.harness != *harness) continue;
            if (found != nullptr && (held || !s->sign_in_held)) continue;
            found = &s->config;
            held = s->sign_in_held;
        }
        // A home that holds another account's login, or is kept for it, takes no other: the two would be one file. That
        // stands when no session of the other is open any more (/signin says whose it is: home_taken_by).
        const auto free = [&](const std::string& ai, const std::string& home) {
            const std::string holder = login_home_holder(*harness, ai);
            return holder.empty() || holder == account.name || home != home_of(ai);
        };
        SignInRunner::Target out;
        if (found != nullptr) {
            out.home = home_of(found->ai_name, found->account_home);
            out.ai = found->ai_name;
            out.binary = found->binary;
            if (*harness != drivers::Harness::Claude && !free(out.ai, out.home)) return std::nullopt;
        } else if (*harness != drivers::Harness::Claude) {
            // No session is on it: the first AI it is given to whose home serves no other account.
            for (const std::string& ai : secrets_->given_to(account.name)) {
                const std::string home = home_of(ai);
                bool taken = !free(ai, home);
                for (const std::string& sid : drivers_->session_ids()) {
                    const auto* s = drivers_->session(sid);
                    taken = taken || (s != nullptr && s->config.ai_name == ai && s->config.account != account.name &&
                                      (s->config.harness == *harness || s->config.account_home == home));
                }
                if (!taken) {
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
        return [where = std::move(where)](const signin::SecretValue& record, const std::function<bool()>& stopped,
                                          std::string* why) {
            // Stopped, it tries its last without a wait: a renewal in progress is not waited for.
            const auto pause = [&stopped] {
                if (!stopped()) renewal_pause();
            };
            return store_claude_sign_in(where, vault::SecretBytes(std::string_view(record.bytes())), pause, *why);
        };
    };
    env.claim = [this](const signin::HubAccount& account, const SignInRunner::Target& target) {
        const auto harness = drivers::parse_harness(account.provider);
        return harness && (*harness == drivers::Harness::Claude || claim_login_home(account.name, *harness, target.ai, target.home));
    };
    env.over = [this](const std::string& account) {
        settle_login_home(account);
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

bool UnifiedServerEngine::claim_login_home(const std::string& account, drivers::Harness harness, const std::string& ai,
                                           const std::string& home) {
    const auto file = signin::vendor_login_file(drivers::harness_name(harness));
    // Kept already (for this account: the target was chosen so), or a home of its own that no other account shares.
    const std::filesystem::path own = std::filesystem::path("harness") / std::string(drivers::harness_name(harness)) / ai;
    const std::filesystem::path given = home;
    const bool shared = given.filename() == own.filename() && given.parent_path().filename() == own.parent_path().filename();
    if (!login_home_holder(harness, ai).empty() || !file || !shared) return true;
    const std::string key = home_key(harness, ai);
    const auto kept = store_->transact([&](store::Transaction& tx) { return tx.put("roster", "home:" + key, store::Bytes(account.begin(), account.end())); });
    if (!kept.is_ok()) return false;
    launch_roster_.home_account[key] = account;
    std::filesystem::path path = home;
    for (const std::string& dir : file->dirs) path /= dir;
    claimed_login_homes_[account] = ClaimedHome{key, (path / file->name).string()};
    return true;
}

void UnifiedServerEngine::settle_login_home(const std::string& account) {
    const auto it = claimed_login_homes_.find(account);
    if (it == claimed_login_homes_.end()) return;
    const ClaimedHome claimed = std::move(it->second);
    claimed_login_homes_.erase(it);
    std::error_code ec;
    if (std::filesystem::symlink_status(claimed.file, ec).type() != std::filesystem::file_type::not_found) return;
    const auto gone = store_->transact([&](store::Transaction& tx) { return tx.erase("roster", "home:" + claimed.key); });
    if (gone.is_ok()) launch_roster_.home_account.erase(claimed.key);
}

// Another of the session's AI's accounts, as its person chose or its sign-in turned out: a Claude one for a Claude one,
// as the login comes from the vault by the account's name, and the driver starts again with it. Any other provider's
// login is a file in the AI's one home for it, which holds one account's. An AI's primary chat stays on the account
// ais.json gives it: a start reads that file again, and refuses a primary that is on another.
bool UnifiedServerEngine::switch_session_account(const std::string& session_id, const std::string& account) {
    const auto* s = drivers_ ? drivers_->session(session_id) : nullptr;
    if (s == nullptr || !bus_) return false;
    for (const auto& [ai, primary] : bus_->snapshot().continuing_sessions) {
        if (std::to_string(primary) == session_id) return false;
    }
    const std::vector<signin::HubAccount> known = secrets_ ? secrets_->accounts() : std::vector<signin::HubAccount>{};
    const auto to = std::find_if(known.begin(), known.end(), [&](const auto& a) { return a.name == account; });
    if (to == known.end() || to->provider != "claude" || s->config.harness != drivers::Harness::Claude) return false;
    drivers::SessionConfig config = s->config;
    config.account = account;
    const auto moved = drivers_->create_or_update_session(config);
    if (!moved.is_ok()) {
        std::fprintf(stderr, "nexus engine: session %s was not moved to %s: %s\n", session_id.c_str(), account.c_str(),
                     moved.message().c_str());
    }
    return moved.is_ok();
}

}  // namespace nexus::app::engine
