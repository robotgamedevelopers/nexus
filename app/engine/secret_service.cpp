#include "app/engine/secret_service.h"

#include "app/drivers/rooms.h"
#include "app/drivers/sessions.h"
#include "app/engine/claude_grant.h"
#include "app/engine/claude_token.h"
#include "app/migration/handover.h"
#include "app/migration/v1_json.h"
#include "app/signin/login_home.h"
#include "app/signin/secrets.h"
#include "app/starlark/json_lite.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/vault.h"
#include "store.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <set>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

// The numbers of secret requests and sign-ins, never given twice: one record each, in a kind no window is shown
// (window_record_kinds.h lists what one is).
constexpr const char* kSequenceKind = "secret_sequence";

std::optional<std::uint64_t> number_of(const std::string& text) {
    std::uint64_t v = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (ec != std::errc{} || end != text.data() + text.size() || v == 0) return std::nullopt;
    return v;
}

std::optional<std::uint64_t> mint(store::Store& store, const std::string& sequence, std::string* why) {
    std::uint64_t next = 0;
    const store::Status st = store.transact([&](store::Transaction& tx) {
        std::uint64_t last = 0;
        if (const auto old = tx.get(kSequenceKind, sequence)) {
            const auto n = number_of(std::string(old->value.begin(), old->value.end()));
            if (!n) return store::Status::failed("the last number kept is not a number");
            last = *n;
        }
        next = last + 1;
        const std::string text = std::to_string(next);
        return tx.put(kSequenceKind, sequence, store::Bytes(text.begin(), text.end()));
    });
    if (st.is_ok()) return next;
    if (why != nullptr) *why = st.message();
    return std::nullopt;
}

std::string args_json(const std::vector<std::string>& args) {
    std::string out = "[";
    for (const std::string& a : args) out += (out.size() > 1 ? "," : "") + jl::json_escape(a);
    return out + "]";
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// VaultSecretKeeper

const VaultSecretKeeper::Account* VaultSecretKeeper::find(const std::string& name) const {
    const auto it = std::find_if(accounts_.begin(), accounts_.end(),
                                 [&](const Account& a) { return a.facts.name == name; });
    return it == accounts_.end() ? nullptr : &*it;
}

bool VaultSecretKeeper::takes(const std::string& account, const std::string& what, bool vault) const {
    if (vault) {
        // The accounts' own secrets and the AI's minted keys live in the same seat under these names: an AI's ask for an
        // entry never takes their place, however it is spelt. Nor may it be spelt as an account's login is, which the
        // person would take it for.
        const auto fold = [](std::string_view s) {
            std::string out;
            for (const char c : s) {
                out += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c == '-' || c == '.' ? '_' : c;
            }
            return out;
        };
        const std::string name = fold(what);
        const auto is_login = [&](const Account& a) {
            const std::vector<std::string> files = signin::secretFiles(a.facts.provider);
            return std::any_of(files.begin(), files.end(), [&](const std::string& f) { return fold(f) == name; });
        };
        return !vault::reserved_secret_name(what) &&
               std::none_of(accounts_.begin(), accounts_.end(), is_login);
    }
    // The vault's name folds case, '.', '-' and '_': two accounts that meet there would take each other's login.
    const std::string mine = migration::canonical_vault_secret_name(account, what);
    return std::none_of(accounts_.begin(), accounts_.end(), [&](const Account& a) {
        return a.facts.name != account && migration::canonical_vault_secret_name(a.facts.name, what) == mine;
    });
}

signin::Kept VaultSecretKeeper::put(const std::string& seat, const std::string& name, const signin::SecretValue& value,
                                    std::string* why) {
    const auto fail = [&](const vault::Status& st) {
        // The vault's words name seats and entries, never a value.
        if (why != nullptr) *why = std::string(vault::error_name(st.code)) + ": " + st.message;
        return signin::Kept::Failed;
    };
    vault::PqIdentity identity;
    if (const vault::Status st = vault_.load_local_identity(seat, identity); !st.ok()) return fail(st);
    const std::string& b = value.bytes();
    const vault::SecretBytes bytes(reinterpret_cast<const std::uint8_t*>(b.data()), b.size());
    if (const vault::Status st = vault_.accept_secret(seat, name, bytes, identity); !st.ok()) {
        // The desk holds an account's value itself and writes it again, and tells an entry's asker it was not stored: the
        // vault keeps no copy of its own behind that answer.
        vault_.forget_pending(seat, name);
        return fail(st);
    }
    return signin::Kept::Durable;
}

signin::Kept VaultSecretKeeper::keep(const std::string& account, const std::string& what,
                                     const signin::SecretValue& value, std::string* why) {
    const Account* a = find(account);
    if (a == nullptr) {
        if (why != nullptr) *why = "the account is no longer set up";
        return signin::Kept::Failed;
    }
    return put(a->seat, migration::canonical_vault_secret_name(account, what), value, why);
}

signin::Kept VaultSecretKeeper::keepVault(const std::string& ai, const std::string&, const std::string& name,
                                          const signin::SecretValue& value, std::string* why) {
    return put(ai, name, value, why);
}

bool VaultSecretKeeper::forget(const std::string& account, const std::vector<std::string>& seats,
                               const std::vector<std::string>& names, std::string* why) {
    (void)account;  // names are vault-global; the seats already scope them to this account's login
    const auto fail = [&](const std::string& what) {
        if (why != nullptr) *why = what;
        return false;
    };
    for (const std::string& seat : seats) {
        vault::PqIdentity identity;
        if (const vault::Status ls = vault_.load_local_identity(seat, identity); !ls.ok()) {
            if (ls.code == vault::ErrorCode::unknown_seat) continue;  // never registered: holds nothing
            return fail(std::string(vault::error_name(ls.code)) + ": " + ls.message);
        }
        for (const std::string& name : names) {
            if (const vault::Status rs = vault_.remove_secret(seat, name, identity); !rs.ok()) {
                return fail(std::string(vault::error_name(rs.code)) + ": " + rs.message);
            }
            vault_.forget_pending(seat, name);  // a value held for its asker goes with the stored one
        }
    }
    return true;
}

bool VaultSecretKeeper::entries(const std::string& ai, const std::string& account, std::vector<std::string>& names) const {
    vault::PqIdentity identity;
    vault::VaultPayload payload;    // wiped as it goes
    if (!vault_.load_local_identity(ai, identity).ok() || !vault_.load_seat_payload(ai, ai, identity, payload, true).ok()) return false;
    names.clear();
    for (const auto& held : payload.secrets) {
        if (signin::isVaultSecretName(held.first) && takes(account, held.first, true)) names.push_back(held.first);
    }
    return true;
}

bool VaultSecretKeeper::entry(const std::string& ai, const std::string& account, const std::string& name,
                              signin::SecretValue& value) {
    if (!signin::isVaultSecretName(name) || !takes(account, name, true)) return false;
    vault::PqIdentity identity;
    vault::SecretBytes held;
    if (!vault_.load_local_identity(ai, identity).ok() || !vault_.unwrap_secret(ai, ai, name, identity, held).ok()) return false;
    value = signin::SecretValue(held.view_utf8());
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// SecretService

SecretService::SecretService(Env env, const std::string& state_dir)
    : env_(std::move(env)), state_dir_(state_dir) {
    migration::V1Registry reg;
    std::string accounts_text;
    std::string ais_text;
    const bool have = core::platform::read_file(state_dir + "/nexus-config/accounts.json", 4u << 20, accounts_text).ok() &&
                      core::platform::read_file(state_dir + "/nexus-config/ais.json", 4u << 20, ais_text).ok() &&
                      migration::parse_v1_accounts_json(accounts_text, reg).ok() &&
                      migration::parse_v1_ais_json(ais_text, reg).ok();
    if (have) {     // the engine's own read of the same files has refused a bad one, in words, before this
        for (const migration::V1Account& a : reg.accounts) {
            VaultSecretKeeper::Account row{{a.name, a.provider, a.email}, "server"};
            // A Claude account's login is the server's alone: the import, the renewal and a sign-in here write one place.
            for (const migration::V1Ai& ai : reg.ais) {
                if (a.provider == "claude") break;
                if (std::find(ai.accounts.begin(), ai.accounts.end(), a.name) != ai.accounts.end()) {
                    row.seat = ai.name;
                    break;
                }
            }
            accounts_.push_back(std::move(row));
        }
        for (const migration::V1Ai& ai : reg.ais) {
            linked_[ai.name].insert(ai.accounts.begin(), ai.accounts.end());
            ais_.push_back(ai.name);
        }
    }
    if (env_.vault != nullptr) keeper_ = std::make_unique<VaultSecretKeeper>(*env_.vault, accounts_);

    signin::SignInHub::Env h;
    h.mint = [this](const std::string& sequence, std::string* why) { return mint(*env_.store, sequence, why); };
    h.accounts = [this] { return accounts(); };
    h.linked = [this](const std::string& ai, const std::string& account) {
        const auto it = linked_.find(ai);
        return it != linked_.end() && it->second.count(account) != 0;
    };
    h.session = [this](signin::SessionId id) -> std::optional<signin::HubSession> {
        const drivers::SessionSnapshot* s = env_.drivers ? env_.drivers->session(session_name(id)) : nullptr;
        if (s == nullptr) return std::nullopt;
        return signin::HubSession{s->config.ai_name, s->shown_account(), false};    // the one its tab shows
    };
    h.home_taken_by = [this](signin::SessionId id, const signin::HubAccount& account) {
        const drivers::SessionSnapshot* s = env_.drivers ? env_.drivers->session(session_name(id)) : nullptr;
        return s != nullptr && env_.home_taken_by ? env_.home_taken_by(s->config, account.name, account.provider) : std::string();
    };
    h.sessions_on = [this](const std::string& account) {
        std::vector<signin::SessionId> out;
        if (env_.drivers == nullptr) return out;
        for (const std::string& sid : env_.drivers->session_ids()) {
            const drivers::SessionSnapshot* s = env_.drivers->session(sid);
            const auto id = number_of(sid);
            if (s != nullptr && id && s->config.account == account && env_.drivers->tab_is_open(sid)) out.push_back(*id);
        }
        return out;
    };
    h.switch_account = [this](signin::SessionId id, const std::string& account) {
        if (!env_.switch_account || env_.switch_account(session_name(id), account)) return;
        const drivers::SessionSnapshot* s = env_.drivers ? env_.drivers->session(session_name(id)) : nullptr;
        say(id, "switch_not_made", {account, s != nullptr ? s->config.account : std::string()});
    };
    // Its provider answers it: a turn on it was answered just now, or the providers' own check says so.
    h.probe = [this](const std::string& account) {
        return account == answered_ || (env_.probe && env_.probe(account));
    };
    h.pastes_sign_in = env_.login_reaches_drivers;
    h.signed_in = [this](const std::string& account) {
        // A session goes on only with a login its next driver is started with: without one it would be refused again at
        // once. Claude's comes from the vault; every other provider's is in its driver's own home.
        const auto a = std::find_if(accounts_.begin(), accounts_.end(), [&](const auto& x) { return x.facts.name == account; });
        const bool reaches = env_.login_reaches_drivers || (a != accounts_.end() && a->facts.provider != "claude");
        if (!reaches || env_.drivers == nullptr) return;
        if (account != answered_) {
            stored_ = true;
            // A login that was stored just now. Claude's renewal learns of it first. A driver that runs on the login before
            // it is replaced at its next turn: it may be another person's, or no longer good.
            const bool claude = a != accounts_.end() && a->facts.provider == "claude";
            if (env_.stored && env_.stored(account, claude)) return;
            (void)env_.drivers->login_renewed(account, true, env_.now_ms ? env_.now_ms() : 0);
            return;
        }
        (void)env_.drivers->clear_account_sign_in_hold(account, env_.now_ms ? env_.now_ms() : 0);
    };
    h.tell = [this](signin::SessionId id, const std::string& fn, const std::vector<std::string>& args) { say(id, fn, args); };
    h.answered = [this](const signin::SecretReply& reply) {
        const auto it = waiting_.find(reply.asker.ask);
        if (reply.asker.session == 0 || it == waiting_.end()) return;
        const Answered done = std::move(it->second);
        waiting_.erase(it);
        asker_of_.erase(reply.asker.ask);
        if (done) done(reply);
    };
    h.log = [](const std::string& line) { std::fprintf(stderr, "nexus engine: %s\n", line.c_str()); };
    h.changed = [this] {
        for (const auto& [name, link] : links_) link->changed();
    };
    h.takers = [this] { return window_linked(); };
    h.now_ms = [this] { return env_.now_ms ? env_.now_ms() : std::uint64_t{0}; };
    hub_ = std::make_unique<signin::SignInHub>(std::move(h), keeper_.get());
}

SecretService::~SecretService() {
    while (!links_.empty()) detach(links_.begin()->first);
    waiting_.clear();   // the engine is closing: its AIs' calls end with it
    tool_asks_.clear();
    hub_->drop();
}

void SecretService::say(signin::SessionId id, const std::string& fn, const std::vector<std::string>& args) {
    if (!env_.words || env_.drivers == nullptr) return;
    const std::optional<std::string> text = env_.words(fn, args_json(args));
    if (text && !text->empty()) (void)env_.drivers->append_mid_turn_notice(session_name(id), *text);
}

std::vector<signin::HubAccount> SecretService::accounts() const {
    std::vector<signin::HubAccount> out;
    for (const auto& a : accounts_) out.push_back(a.facts);
    return out;
}

std::vector<std::string> SecretService::given_to(const std::string& account) const {
    std::vector<std::string> out;
    for (const std::string& ai : ais_) {
        if (const auto it = linked_.find(ai); it != linked_.end() && it->second.count(account) != 0) out.push_back(ai);
    }
    return out;
}

std::string SecretService::session_name(signin::SessionId id) const { return std::to_string(id); }

void SecretService::attach(std::uint64_t window, sync::ChannelTransport& transport) {
    detach(window);
    signin::PrivateServer::Hooks hooks;
    hooks.state = [this](const std::string& window) { return hub_->state_for(window); };
    hooks.act = [this](const std::string& window, const signin::PrivateAction& action) { return hub_->act(window, action); };
    hooks.vault = [this](const std::string&, const signin::PrivateAction& action, signin::SecretValue& reply) {
        return vault_page(action, reply);
    };
    hooks.gone = [this](const std::string& window) { hub_->window_gone(window); };
    hooks.come = [this] {
        hub_->windows_changed();
        // What was refused while no window could show it, or was put away unanswered with the last one.
        for (const std::string& a : held_) ask_again(a);
    };
    links_[window] = std::make_unique<signin::PrivateServer>(transport, std::move(hooks));
}

void SecretService::detach(std::uint64_t window) {
    // Moved out first: the link's end lets its window's sign-ins go, which would tell the link that is going.
    const auto it = links_.find(window);
    if (it == links_.end()) return;
    const std::unique_ptr<signin::PrivateServer> going = std::move(it->second);
    links_.erase(it);
}

bool SecretService::own_names(const std::string& ai, const std::string& account, std::vector<std::string>& names) const {
    names.clear();
    if (!keeper_) return false;
    vault::PqIdentity own;
    if (env_.vault->load_local_identity(ai, own).code == vault::ErrorCode::unknown_seat) return true;
    return keeper_->entries(ai, account, names);
}

// v1.0.80's `vault-window` and `vault-scope` (src/server/server.cpp:1511, :3885): only for a session that is, now, that
// AI's on that account. The seat is the session's AI's, whatever the window names.
std::string SecretService::vault_page(const signin::PrivateAction& action, signin::SecretValue& reply) {
    const drivers::SessionSnapshot* s = env_.drivers != nullptr ? env_.drivers->session(session_name(action.session)) : nullptr;
    if (!keeper_) return signin::kNoVault;
    // By the account the tab shows: one chosen waits for the turn's end, and the window says that one.
    if (s == nullptr || s->config.ai_name.empty() || s->shown_account().empty() || s->config.ai_name != action.ai ||
        s->shown_account() != action.account) {
        return signin::act_refusal::kSessionChanged;
    }
    const std::string ai = s->config.ai_name, account = s->shown_account();
    constexpr const char* kFailed = "vault-failed";
    if (action.kind == signin::PrivateActionKind::VaultNames) {
        std::vector<std::string> names;
        if (!keeper_->entries(ai, account, names)) return kFailed;
        std::string lines;
        for (const auto& name : names) lines += name + "\n";
        reply = signin::SecretValue(lines);
        return {};
    }
    if (action.kind == signin::PrivateActionKind::VaultShow) return keeper_->entry(ai, account, action.name, reply) ? "" : kFailed;
    if (!signin::isVaultSecretName(action.name) || !keeper_->takes(account, action.name, true)) return signin::refusal::kNameTaken;
    if (const std::string shape = signin::secretShapeCode(action.secret, true); !shape.empty()) return shape;
    return keeper_->keepVault(ai, account, action.name, action.secret, nullptr) == signin::Kept::Durable ? "" : kFailed;
}

void SecretService::ask_again(const std::string& account) { hub_->report_signed_in(account, false); }

void SecretService::prompted(const std::string& session_id) {
    const drivers::SessionSnapshot* s = env_.drivers != nullptr ? env_.drivers->session(session_id) : nullptr;
    if (s == nullptr || s->config.account.empty()) return;
    // The prompt itself lifts the session's own hold and tries the login once more (app/drivers/sign_in.cpp): the account
    // stays signed out until one is there.
    if (s->sign_in_held || env_.drivers->account_signed_out(s->config.account)) ask_again(s->config.account);
}

void SecretService::sign_in_asked(const std::string& session_id) {
    const drivers::SessionSnapshot* s = env_.drivers != nullptr ? env_.drivers->session(session_id) : nullptr;
    const auto id = number_of(session_id);
    if (s == nullptr || !id) return;
    const std::string account = s->shown_account();
    if (!account.empty()) {
        ask_again(account);
        if (const auto flow = hub_->sign_ins().flowOf(account)) asked_for_[account] = flow->first;
    }
    if (!account.empty() && (hub_->sign_ins().live(account) || hub_->secrets().busy(account))) return;
    if (const std::string holder = hub_->home_taken_by(*id, account); !account.empty() && !holder.empty()) {
        say(*id, "sign_in_home_taken", {s->config.ai_name, std::string(drivers::harness_name(s->config.harness)), account, holder});
        return;
    }
    say(*id, "sign_in_unavailable", {account});
}

void SecretService::sign_out(const std::string& session_id) {
    const drivers::SessionSnapshot* s = env_.drivers != nullptr ? env_.drivers->session(session_id) : nullptr;
    const auto id = number_of(session_id);
    if (s == nullptr || !id) return;
    const std::string account = s->shown_account();
    if (account.empty()) {
        say(*id, "sign_out_no_account", {});
        return;
    }
    // v1 src/server/server.cpp signOutWith: a sign-in of this account finishes first.
    if (hub_->sign_ins().live(account) || hub_->secrets().busy(account)) {
        say(*id, "sign_out_sign_in_running", {account});
        return;
    }
    if (env_.drivers == nullptr) return;
    const std::uint64_t now = env_.now_ms ? env_.now_ms() : 0;
    // v1 src/server/drivers.cpp retireForSignOut: work using the login refuses; only idle drivers retire. A start
    // that waits for this very login, and a session already held for a sign-in, are no work: the gate ends the wait
    // below, and their prompts wait for the next sign-in.
    for (const std::string& sid : env_.drivers->session_ids()) {
        const drivers::SessionSnapshot* o = env_.drivers->session(sid);
        if (o == nullptr || o->config.account != account || o->sign_in_held || env_.drivers->start_waits(sid)) {
            continue;
        }
        if (!o->queue.empty() || o->child_count > 0) {
            say(*id, "sign_out_busy", {account});
            return;
        }
        const std::string work = env_.drivers->upgrade_work(sid);
        if (!work.empty() && work != drivers::DriverSessionManager::kUpgradeWorkEnding) {
            say(*id, "sign_out_busy", {account});
            return;
        }
    }
    for (const std::string& sid : env_.drivers->session_ids()) {
        const drivers::SessionSnapshot* o = env_.drivers->session(sid);
        if (o == nullptr || o->config.account != account) continue;
        if (const auto retired = env_.drivers->stop_idle_for_upgrade(sid, now); !retired.is_ok()) {
            say(*id, "sign_out_retire_failed", {account});
            return;
        }
    }
    // The saved login goes under the locks a sign-in takes. v1 server.cpp signOutWith + secret_files.cpp forgetClaude.
    const VaultSecretKeeper::Account* row = nullptr;
    for (const auto& a : accounts_) {
        if (a.facts.name == account) {
            row = &a;
            break;
        }
    }
    if (row != nullptr && row->facts.provider == "claude" && keeper_ != nullptr) {
        if (const std::string why = forget_claude_login(*row); !why.empty()) {
            say(*id, "sign_out_failed", {account, why});
            return;
        }
    }
    const std::string provider = row != nullptr ? row->facts.provider : std::string();
    for (const std::string& home : homes_for(account)) {
        const std::string gone = signin::LoginHome::forget_login(home, provider);
        if (gone == "busy") {
            say(*id, "sign_out_sign_in_running", {account});
            return;
        }
        if (!gone.empty()) {
            say(*id, "sign_out_failed", {account, gone});
            return;
        }
    }
    hub_->report_signed_in(account, false);  // the sign-in is offered again, as v1's card comes back
    // A start that waited for its login ends by the gate, refused: the queue is kept and the reason said once.
    env_.drivers->login_lost(account, now);
}

std::string SecretService::forget_claude_login(const VaultSecretKeeper::Account& row) {
    const std::string& account = row.facts.name;
    const std::string name = verified_claude_secret_name(account);
    // The renewal's lock (VaultClaudeSignInStore::lock): <state_dir>/vault/renewals/<NAME>.lock. Held while a
    // renewal runs, so a renewal never writes back what this removes.
    const std::string dir = state_dir_ + "/vault/renewals";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) return "the renewal's lock was not made: " + ec.message();
    vault::fs::SlotLock lock;
    const vault::Status ls = vault::fs::SlotLock::acquire(dir + "/" + name + ".lock", lock);
    if (!ls.ok()) {
        if (ls.code == vault::ErrorCode::lock_busy) return "the login lock is unavailable. Retry /logout.";
        return std::string("the login lock was not taken: ") + ls.message;
    }
    std::set<std::string> seats{"server"};
    for (const auto& [ai, accts] : linked_) {
        if (accts.count(account) != 0) seats.insert(ai);
    }
    const std::vector<std::string> names{name, claude_token_secret_name(account)};
    std::string why;
    if (!keeper_->forget(account, {seats.begin(), seats.end()}, names, &why)) return why;
    return {};
}

std::vector<std::string> SecretService::homes_for(const std::string& account) const {
    std::set<std::string> homes;
    if (env_.drivers != nullptr) {
        for (const std::string& sid : env_.drivers->session_ids()) {
            const drivers::SessionSnapshot* s = env_.drivers->session(sid);
            if (s != nullptr && s->config.account == account && !s->config.account_home.empty()) {
                homes.insert(s->config.account_home);
            }
        }
    }
    // An AI with no open session keeps the home its next session opens with (home_of_account): its own harness home,
    // and the account's where logins live beside the first.
    if (const auto row = std::find_if(accounts_.begin(), accounts_.end(),
                                      [&](const auto& a) { return a.facts.name == account; });
        row != accounts_.end()) {
        if (const auto harness = drivers::parse_harness(row->facts.provider)) {
            for (const auto& [ai, accts] : linked_) {
                if (accts.count(account) == 0) continue;
                if (const std::string own = drivers::harness_home(state_dir_, *harness, ai); !own.empty()) {
                    homes.insert(own);
                }
                if (const std::string hers = drivers::harness_home(state_dir_, *harness, ai, account); !hers.empty()) {
                    homes.insert(hers);
                }
            }
        }
    }
    return {homes.begin(), homes.end()};
}

void SecretService::follow_holds() {
    if (env_.drivers == nullptr) return;
    std::set<std::string> held;
    std::set<std::string> answered;
    std::map<std::string, Seen> now;
    for (const std::string& sid : env_.drivers->session_ids()) {
        const drivers::SessionSnapshot* s = env_.drivers->session(sid);
        if (s == nullptr || s->config.account.empty()) continue;
        const std::string& account = s->config.account;
        // An open tab of an account that is signed out asks for its sign-in, whichever tab the login was refused in; a closed
        // tab's hold asks nobody.
        if ((s->sign_in_held || env_.drivers->account_signed_out(account)) && held.count(account) == 0 &&
            env_.drivers->tab_is_open(sid)) {
            held.insert(account);
        }
        // A /restart, or a prompt, lifts the hold of a session whose last turn was answered, on an account that is signed
        // out all the same: no answer came of it, and the offer stands.
        const Seen seen{account, s->turn_answered && !s->sign_in_held && !env_.drivers->account_signed_out(account)};
        // An answered turn is the provider's word that the login works. A hold that merely ended is not: /restart, a
        // move to another account and a closed session end one too.
        const auto before = seen_.find(sid);
        const bool first = !followed_;
        if (seen.answered && (first || (before != seen_.end() && before->second.account == account && !before->second.answered))) {
            answered.insert(account);
        }
        now.emplace(sid, seen);
    }
    seen_ = std::move(now);
    const std::set<std::string> before = std::exchange(held_, held);
    if (!std::exchange(followed_, true)) {
        // And those the provider confirms, whose sessions are all on another account (v1's probe at its start).
        for (const auto& a : accounts_) {
            if (env_.probe && held.count(a.facts.name) == 0 && env_.probe(a.facts.name)) answered.insert(a.facts.name);
        }
        hub_->start_signed_in(answered);
    } else {
        for (const std::string& a : answered) {
            // A sign-in the person has begun, or asked for with /signin, is theirs to end: the answer came with the login
            // there was before it, and maybe from another AI's own.
            const auto flow = hub_->sign_ins().flowOf(a);
            const auto asked = asked_for_.find(a);
            const bool by_name = flow && asked != asked_for_.end() && asked->second == flow->first;
            if (hub_->sign_ins().live(a) && flow && (by_name || flow->second != signin::SignInState::Needed)) continue;
            answered_ = a;
            hub_->report_signed_in(a, true);
            answered_.clear();
        }
    }
    for (const std::string& a : held) {
        if (before.count(a) == 0) ask_again(a);
    }
    for (auto it = asked_for_.begin(); it != asked_for_.end();) {
        const auto flow = hub_->sign_ins().flowOf(it->first);   // the offer that follows an ended one was not asked for
        it = flow && flow->first == it->second ? std::next(it) : asked_for_.erase(it);
    }
}

void SecretService::tick() {
    if (std::exchange(stored_, false)) hub_->withdraw_stale_offers();
    settle_tool_asks();
    follow_holds();
    // One window's vault request a pass, in turn: each opens the vault's file on this loop (private_link.h beat).
    if (!links_.empty()) {
        auto next = links_.upper_bound(beaten_);
        if (next == links_.end()) next = links_.begin();
        beaten_ = next->first;
        next->second->beat();
    }
    for (const auto& [name, link] : links_) link->tick();
    const auto at = hub_->wake_at();
    if (at && env_.now_ms && *at <= env_.now_ms()) hub_->tick();
    for (const auto& [name, link] : links_) link->tick();   // what that changed goes now, not a beat later
}

std::string SecretService::ask(std::uint64_t session, const std::string& account, const std::string& what,
                               const std::string& why, Answered done) {
    const std::uint64_t n = ++next_ask_;
    waiting_[n] = std::move(done);
    asker_of_[n] = session;
    std::string refused = session == 0 ? std::string(signin::refusal::kNoSession)
                                       : hub_->ask_secret(signin::SecretAsker{session, n, {}}, account, what, why);
    if (!refused.empty()) {
        waiting_.erase(n);
        asker_of_.erase(n);
    }
    return refused;
}

std::string SecretService::ask_vault(std::uint64_t session, const std::string& name, Answered done, bool by_child) {
    const std::uint64_t n = ++next_ask_;
    waiting_[n] = std::move(done);
    asker_of_[n] = session;
    std::string refused = hub_->ask_vault_secret(signin::SecretAsker{session, n, {}}, name, by_child);
    if (!refused.empty()) {
        waiting_.erase(n);
        asker_of_.erase(n);
    }
    return refused;
}

// The turn in which `session`'s AI may ask: its open one, until the person stops it (v1's Asker.closed); 0 for none. The
// manager's word for the stop ends with the person's next prompt, while the stopped turn may still be closing: the turn's
// number is what stays stopped.
std::uint64_t SecretService::tool_turn(const std::string& session) {
    const drivers::SessionSnapshot* s = env_.drivers != nullptr ? env_.drivers->session(session) : nullptr;
    if (s == nullptr || s->open_turn == 0) {
        stopped_turns_.erase(session);
        return 0;
    }
    if (s->stopped_by_person) stopped_turns_[session] = s->open_turn;
    const auto stopped = stopped_turns_.find(session);
    if (stopped != stopped_turns_.end() && stopped->second == s->open_turn) return 0;
    if (stopped != stopped_turns_.end()) stopped_turns_.erase(stopped);
    return s->open_turn;
}

void SecretService::stopped(const std::string& session) {
    (void)tool_turn(session);
    settle_tool_asks();
}

// A turn that ended, was stopped or was followed by another ends its tool's wait.
void SecretService::settle_tool_asks() {
    tool_asks_.settle([this](const std::string& session) { return tool_turn(session); }, "refused: cancelled");
}

void SecretService::ask_for_tool(const std::string& session, const std::string& account, const std::string& what,
                                 const std::string& why, ToolAsks::Done done) {
    tool_ask(session, std::move(done),
             [&](std::uint64_t id, Answered answer) { return ask(id, account, what, why, std::move(answer)); });
}

void SecretService::ask_vault_for_tool(const std::string& session, const std::string& name, bool by_child,
                                       ToolAsks::Done done) {
    // v1 says "cancelled" alone for this one (drivers/claude/src/driver.ts askVaultSecret).
    tool_ask(session,
             [done = std::move(done)](const std::string& said) { done(said == "refused: cancelled" ? "cancelled" : said); },
             [&](std::uint64_t id, Answered answer) { return ask_vault(id, name, std::move(answer), by_child); });
}

void SecretService::tool_ask(const std::string& session, ToolAsks::Done done,
                             const std::function<std::string(std::uint64_t, Answered)>& asks) {
    const std::uint64_t turn = tool_turn(session);
    const auto id = number_of(session);
    if (!id || turn == 0) return done("refused: cancelled");
    if (tool_asks_.open(session)) return done("refused: busy");
    const std::uint64_t n = next_ask_ + 1;      // the number it is given: its answer may come before the ask returns
    if (!tool_asks_.add(n, session, turn, std::move(done))) return;
    const std::string refused = asks(*id, [this, n](const signin::SecretReply& reply) {
        tool_asks_.answered(n, reply.stored ? std::string("stored") : "refused: " + reply.reason);
    });
    // Refused before a request was made: to v1's server such an ask was malformed (docs/secrets.md).
    if (refused.empty()) return;
    const bool nobody = refused == signin::refusal::kNoStore || refused == signin::refusal::kNoId;
    tool_asks_.answered(n, std::string("refused: ") + (nobody ? signin::reason::kNoClient : signin::reason::kMalformed));
}

void SecretService::forget_asker(std::uint64_t session) {
    for (auto it = asker_of_.begin(); it != asker_of_.end();) {
        if (it->second == session) {
            waiting_.erase(it->first);
            it = asker_of_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace nexus::app::engine
