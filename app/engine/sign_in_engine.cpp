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

std::string shared_login_home(const std::string& state_dir, drivers::Harness harness, const std::string& ai) {
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::absolute(state_dir, ec) / "harness";
    return login_home_path(root, std::string(drivers::harness_name(harness)), ai, {}, {});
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
            return login_home_path(root, account.provider, ai, account.name, session_home);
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
        return harness && (*harness == drivers::Harness::Claude || claim_login_home(account.name, *harness, target.ai, target.home));
    };
    env.holder = [this](const std::string& provider, const std::string& ai) {
        const auto harness = drivers::parse_harness(provider);
        return harness ? login_home_holder(*harness, ai) : std::string();
    };
    env.over = [this](const std::string& account) {
        if (sign_ins_ && !sign_ins_->running(account)) settle_login_home(account);   // not while an older run still ends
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
    const std::string shared = shared_login_home(cfg_.state_dir, harness, ai);
    const std::string in = home.empty() ? shared : home;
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
        if (!same_directory(theirs.empty() ? shared_login_home(cfg_.state_dir, harness, s->config.ai_name) : theirs, in)) continue;
        if (s->config.account != account) other = s->config.account;
    }
    return other;
}

bool UnifiedServerEngine::claim_login_home(const std::string& account, drivers::Harness harness, const std::string& ai,
                                           const std::string& home) {
    if (!login_home_taken(ai, harness, home, account).empty()) return false;
    if (!same_directory(home, shared_login_home(cfg_.state_dir, harness, ai))) return true;     // no other AI or account shares it
    std::string was = login_home_holder(harness, ai);
    if (was == account) return true;
    const std::string key = home_key(harness, ai);
    // Taken over from a claim that was never settled: whose it was before that one.
    if (const auto before = store_->get("roster", "home-was:" + key)) was.assign(before->value.begin() + 1, before->value.end());
    const auto kept = store_->transact([&](store::Transaction& tx) {
        // Whose it was, for the next start of a server that ends in the middle (fill_launch_roster).
        const std::string before = "=" + was;   // "=" alone: nobody's
        if (auto st = tx.put("roster", "home-was:" + key, store::Bytes(before.begin(), before.end())); !st.is_ok()) return st;
        return tx.put("roster", "home:" + key, store::Bytes(account.begin(), account.end()));
    });
    if (!kept.is_ok()) return false;
    launch_roster_.home_account[key] = account;
    claimed_login_homes_[account] = ClaimedHome{key, was, home, harness};
    return true;
}

void UnifiedServerEngine::settle_login_home(const std::string& account) {
    const auto it = claimed_login_homes_.find(account);
    if (it == claimed_login_homes_.end()) return;
    const ClaimedHome claimed = std::move(it->second);
    claimed_login_homes_.erase(it);
    const bool landed = login_there(claimed.home, claimed.harness);
    if (!landed && signin::login_pending(claimed.home)) return;     // it may still land, for this account alone
    const auto settled = store_->transact([&](store::Transaction& tx) {
        if (auto st = tx.erase("roster", "home-was:" + claimed.key); landed || !st.is_ok()) return st;
        return claimed.was.empty() ? tx.erase("roster", "home:" + claimed.key)
                                   : tx.put("roster", "home:" + claimed.key, store::Bytes(claimed.was.begin(), claimed.was.end()));
    });
    if (!settled.is_ok() || landed) return;
    if (claimed.was.empty()) launch_roster_.home_account.erase(claimed.key);
    else launch_roster_.home_account[claimed.key] = claimed.was;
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
        return false;
    }
    account_chosen(session_id);  // the person's own switch asks what is left of it
    return true;
}

}  // namespace nexus::app::engine
