// The engine's side of Claude's sign-ins: what a start is handed (claude_token.h), and the renewal of the verified ones
// (claude_renewals.h's book on the loop, claude_renewer.h's runs on the job coordinator's workers).
#include "app/broker/json.h"
#include "app/engine/claude_desk.h"
#include "app/engine/claude_token.h"
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace nexus::app::engine {

namespace {
// How often the book is asked, when nothing is urgent: its own pace is a minute an account.
constexpr std::uint64_t kBookMs = 1000;

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

void log(const std::string& account, const std::string& text) {
    std::fprintf(stderr, "nexus engine: Claude login of %s: %s\n", account.c_str(), text.c_str());
}
}  // namespace

ClaudeAccountRoster UnifiedServerEngine::claude_account_roster(std::string_view account) const {
    ClaudeAccountRoster known;
    known.accounts = roster_account_names_;
    for (std::size_t i = 0; i < roster_ais_.size(); ++i) {
        const bool runs_on = i < roster_accounts_.size() && roster_accounts_[i] == account;
        const bool lists = i < roster_account_lists_.size() &&
                           std::find(roster_account_lists_[i].begin(), roster_account_lists_[i].end(), account) !=
                               roster_account_lists_[i].end();
        if (runs_on || lists) known.holders.push_back(roster_ais_[i]);
    }
    if (const auto it = roster_account_emails_.find(std::string(account)); it != roster_account_emails_.end()) {
        known.email = it->second;
    }
    return known;
}

void UnifiedServerEngine::hide_claude_sign_in(std::string_view account, std::string_view access,
                                              std::string_view refresh) {
    if (!shared_redactor_) return;
    const std::string name = verified_claude_secret_name(account);
    // The pairs of the last three sign-ins stay hidden: an older one was replaced three
    // times over, and the redactor's own pattern for the provider's tokens still knows its shape.
    auto& pairs = claude_desk_->hidden[name];
    if (pairs.empty() || pairs.back().first.view_utf8() != access || pairs.back().second.view_utf8() != refresh) {
        pairs.emplace_back(vault::SecretBytes(access), vault::SecretBytes(refresh));
        if (pairs.size() > 3) pairs.pop_front();
    }
    std::vector<std::string_view> all;
    for (const auto& pair : pairs) {
        all.push_back(pair.first.view_utf8());
        all.push_back(pair.second.view_utf8());
    }
    shared_redactor_->set_secret_views(name, all);
}

namespace {
// What a server over a test's drivers asks its providers through, unless the test brings a stand-in: nothing leaves.
constexpr const char* kNoProvider = "this server runs a test's drivers and reaches no provider";
struct NoTokenEndpoint final : TokenEndpoint {
    Answer refresh(const drivers::claude_renewal::OAuthSettings&, const ClaudeSignIn&, const std::function<bool()>&,
                   const std::atomic<bool>&) override {
        Answer none;
        none.why = kNoProvider;
        return none;
    }
};
struct NoCloudCodeEndpoint final : CloudCodeEndpoint {
    Answer post(const std::string&, const vault::SecretBytes&, const std::string&, std::uint64_t, const std::atomic<bool>&) override {
        return {0, {}, kNoProvider};
    }
};
struct NoUsageEndpoint final : UsageEndpoint {
    Answer usage(const vault::SecretBytes&, const std::atomic<bool>&) override { return {0, {}, kNoProvider}; }
};
}  // namespace

void UnifiedServerEngine::open_claude_renewals() {
    claude_desk_ = std::make_shared<ClaudeRenewalDesk>();
    const bool of_a_test = cfg_.driver_process_host_override != nullptr;
    claude_desk_->endpoint = cfg_.claude_token_endpoint_override ? cfg_.claude_token_endpoint_override
                             : of_a_test ? std::make_shared<NoTokenEndpoint>() : make_system_token_endpoint();
    claude_desk_->usage = cfg_.claude_usage_endpoint_override ? cfg_.claude_usage_endpoint_override
                          : of_a_test ? std::make_shared<NoUsageEndpoint>() : make_system_usage_endpoint();
    claude_desk_->cloud = cfg_.cloud_code_endpoint_override ? cfg_.cloud_code_endpoint_override
                          : of_a_test ? std::make_shared<NoCloudCodeEndpoint>() : make_system_cloud_code_endpoint();
    const auto now = [this] { return static_cast<double>(bus_clock_ ? bus_clock_->now_ms() : 0ULL); };
    // The tokens inside each stored record (the vault feeds the redactor the record whole).
    for (const auto& [account, email] : roster_account_emails_) {
        const VerifiedStart stored = verified_start(*vault_, account, claude_account_roster(account), now());
        if (stored.signed_in.record.empty()) continue;
        hide_claude_sign_in(account, stored.signed_in.access_token.view_utf8(),
                            stored.signed_in.refresh_token.view_utf8());
    }
    drivers_->set_claude_token_source(make_claude_token_source(
        *vault_, [this](std::string_view account) { return claude_account_roster(account); },
        [this](std::string_view name, std::string_view token) {
            if (shared_redactor_) shared_redactor_->add_secret_view(name, token);
        },
        {now, [this](const std::string& account) { claude_desk_->book.ended_token(account); },
         [this](const std::string& account) { claude_desk_->book.has_sign_in(account); }}));
    using StartAnswer = drivers::DriverSessionManager::StartAnswer;
    drivers_->set_login_gate([this, now](const drivers::SessionConfig& cfg, std::string&) {
        if (cfg.harness != drivers::Harness::Claude || roster_account_emails_.count(cfg.account) == 0) {
            return StartAnswer::Ready;
        }
        // A token with life left, or a start that says what is wrong with the login (claude_token.cpp).
        const bool may = claude_desk_->book.may_start(cfg.account, drivers_->owes_go_on(cfg.session_id), [&] {
            return verified_start(*vault_, cfg.account, claude_account_roster(cfg.account), now()).is ==
                   VerifiedStart::Is::renewing;
        });
        return may ? StartAnswer::Ready : StartAnswer::Waits;
    });
    drivers_->set_login_changing([this](const std::string& account) {
        return roster_account_emails_.count(account) != 0 && claude_desk_->book.waits(account);
    });
    drivers_->set_login_refused([this, now](const std::string& account) {
        // A login that is not stored, or is lost, needs the person at once.
        if (roster_account_emails_.count(account) == 0) return false;
        const VerifiedStart stored = verified_start(*vault_, account, claude_account_roster(account), now());
        if (stored.is != VerifiedStart::Is::token && stored.is != VerifiedStart::Is::renewing &&
            stored.is != VerifiedStart::Is::failed) {  // failed: the vault could not be read just then
            return false;
        }
        const bool answered = claude_desk_->book.refused(account, static_cast<std::uint64_t>(now()));
        log(account, answered ? "a driver's token was refused; it is renewed before any sign-in is asked"
                              : "refused again after two renewals: the person signs in");
        return answered;
    });
}

void UnifiedServerEngine::tick_claude_renewals(std::uint64_t now_ms) {
    if (!claude_desk_ || claude_desk_->stopping.load()) return;
    ClaudeRenewalDesk& desk = *claude_desk_;
    if (roster_account_emails_.empty()) return;
    desk.out.erase(std::remove_if(desk.out.begin(), desk.out.end(), [](const auto& o) { return o->over.load(); }),
                   desk.out.end());
    const bool soon = now_ms >= desk.looked_ms && now_ms - desk.looked_ms < kBookMs;  // a clock set back is not soon
    if (soon && !desk.book.urgent()) return;
    desk.looked_ms = now_ms;
    const auto jobs = shared_async_jobs();
    if (!jobs) return;

    const auto accounts = drivers_->claude_login_uses();
    std::vector<ClaudeRenewals::Use> uses;
    for (const auto& use : accounts) {
        if (use.alive && roster_account_emails_.count(use.account) != 0) 
            // A lookup's request is on the token too, but it never holds back the answer to a refusal.
            uses.push_back({use.account, use.busy || (desk.asks.in_flight(use.account) && !desk.book.owes_refusal(use.account))});
    }
    for (const auto& [account, email] : roster_account_emails_) {
        if ((desk.book.owes_start(account) || desk.book.owes_refusal(account)) && !drivers_->login_waited_for(account))
            desk.book.nobody_waits(account);
    }
    for (const ClaudeRenewals::Run& run : desk.book.due(uses, now_ms)) {
        const ClaudeAccountRoster roster = claude_account_roster(run.account);
        const auto use = std::find_if(accounts.begin(), accounts.end(),
                                      [&](const auto& u) { return u.account == run.account; });
        // One no session runs on yet, chosen while a turn is still on the account before it: the server's own claude.
        std::string cli = use != accounts.end() ? use->binary : std::string();
        if (const auto own = driver_binaries_.find("claude"); cli.empty() && own != driver_binaries_.end()) cli = own->second;
        VaultClaudeSignInStore::Where where{cfg_.state_dir + "/vault", cfg_.vault_wrap_store, roster_mas_owner_,
                                            run.account, claude_sign_in_seats(roster.holders)};
        RenewalAsk ask{run.busy, run.forced, static_cast<double>(now_ms), roster.email};
        auto result = std::make_shared<RenewalResult>();
        result->outcome = RenewalOutcome::deferred;  // a job that ends before its work does
        AsyncJobSpec spec;
        spec.ai_name = "server";
        spec.conn = default_async_conn_;
        spec.tool_name = "claude-renewal";
        spec.started_at_ms = now_ms;
        auto out = std::make_shared<RenewalOut>();
        desk.out.push_back(out);
        // No descriptor slot is waited for: an account has one run at a time, and its sessions wait while it is out.
        spec.work = [where = std::move(where), ask = std::move(ask), endpoint = desk.endpoint, result, out,
                     keep = claude_desk_,  // kept to its end, for `stopping`: the coordinator's own flag cuts nothing here
                     cli = std::move(cli)](const std::atomic<bool>&) {
            struct Over {
                std::shared_ptr<RenewalOut> out;
                ~Over() { out->over.store(true); }
            } over{out};
            VaultClaudeSignInStore store(where, renewal_pause);
            *result = renew_claude_sign_in(
                {store, *endpoint, [&cli] { return drivers::claude_renewal::read_claude_oauth_settings_at(cli); },
                 {},
                 // Either this sees the stop, or claude_renewals_left_ms sees `sending_ms`.
                 [&out, &keep] {
                     out->sending_ms.store(steady_ms());
                     if (!keep->stopping.load()) return true;
                     out->sending_ms.store(0);
                     return false;
                 }},
                ask, keep->stopping);
            return std::string("ok");
        };
        spec.on_reply = [this, account = run.account, result](std::string) { finish_claude_renewal(account, *result); };
        if (const core::platform::Status st = jobs->submit(std::move(spec)); !st.ok()) {
            out->over.store(true);
            result->why = "its job did not start: " + st.what;
            finish_claude_renewal(run.account, *result);
        }
    }
}

void UnifiedServerEngine::stop_claude_renewals() {
    if (claude_desk_) claude_desk_->stopping.store(true);
}

std::uint64_t UnifiedServerEngine::claude_renewals_left_ms() const {
    if (!claude_desk_) return 0;
    std::uint64_t left = claude_desk_->saving->load() > 0 ? kRenewalWorstMs : 0;
    for (const auto& out : claude_desk_->out) {
        if (out->over.load()) continue;
        const std::uint64_t since = out->sending_ms.load();
        if (since == 0) {  // queued or connecting: told to stop it ends at once, else its exchange is all to come
            left = std::max(left, claude_desk_->stopping.load() ? kRenewalStopMs : kRenewalWorstMs);
            continue;
        }
        const std::uint64_t ran = steady_ms() - since;
        // It is sent: never as little as a run that sends nothing more, or it would count as nothing to save.
        left = std::max(left, ran + kRenewalStopMs < kRenewalWorstMs ? kRenewalWorstMs - ran : kRenewalStopMs + 1);
    }
    return left;
}

std::shared_ptr<std::atomic<int>> UnifiedServerEngine::claude_sign_ins_saving() const {
    return claude_desk_ ? claude_desk_->saving : std::make_shared<std::atomic<int>>(0);
}

void UnifiedServerEngine::finish_claude_renewal(const std::string& account, RenewalResult& result) {
    if (!claude_desk_ || !drivers_) return;
    const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    // Before anything runs on the new token.
    if (result.outcome == RenewalOutcome::renewed) {
        hide_claude_sign_in(account, result.access_token.view_utf8(), result.refresh_token.view_utf8());
    }
    const ClaudeRenewals::Ended end = claude_desk_->book.ended(account, result.outcome, now_ms);
    if (end.tell) {
        std::string text(renewal_outcome_name(result.outcome));
        if (result.outcome == RenewalOutcome::deferred) text = "its renewal has been put off five times; nexus keeps trying";
        log(account, result.why.empty() ? text : text + " (" + result.why + ")");
        if (end.look_alone) {
            // Nobody but a person's look wanted it: the log's alone (AGENTS.md "The usage card").
        } else if (result.outcome == RenewalOutcome::unusable || result.outcome == RenewalOutcome::other_email ||
            result.outcome == RenewalOutcome::no_settings) {
            tell_claude_account(account, std::string(renewal_outcome_name(result.outcome)));
        } else if (result.outcome == RenewalOutcome::deferred) {
            tell_claude_account(account, "deferred", /*only_waiting=*/true);
        }
    }
    switch (end.then) {
        case ClaudeRenewals::Then::nothing: break;
        case ClaudeRenewals::Then::go_on: (void)drivers_->login_answered(account, now_ms); break;
        case ClaudeRenewals::Then::release:
            (void)drivers_->login_renewed(account, result.outcome == RenewalOutcome::renewed, now_ms);
            break;
        case ClaudeRenewals::Then::sign_in: drivers_->login_lost(account, now_ms); break;
    }
    usage_after_renewal(account);
}

// What nexus cannot get past alone, said in the account's sessions (v1 Hub::tellAccount) in the scripts' words.
void UnifiedServerEngine::tell_claude_account(const std::string& account, const std::string& what, bool only_waiting) {
    if (!starlark_) return;
    std::string args = "[" + broker::dump_json(broker::JsonValue::make_string(account)) + "," +
                       broker::dump_json(broker::JsonValue::make_string(what)) + "]";
    const auto words = starlark_->call("scripts/views/login_notices.star", "renewal_notice", args);
    starlark::detail::JsonValue value;
    std::string why;
    if (!words.ok || !starlark::detail::parse_json(words.result_json, value, why)) return;
    const auto* text = value.as_string();
    if (text == nullptr || text->empty()) return;
    for (const std::string& sid : drivers_->session_ids()) {
        const auto* snap = drivers_->session(sid);
        if (snap != nullptr && snap->shown_account() == account && (!only_waiting || drivers_->start_waits(sid)) &&
            drivers_->tab_is_open(sid))
            (void)drivers_->append_mid_turn_notice(sid, *text);
    }
}

void UnifiedServerEngine::claude_sign_in_stored(const std::string& account) {
    if (!claude_desk_ || !drivers_ || !vault_) return;
    const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    const VerifiedStart stored =
        verified_start(*vault_, account, claude_account_roster(account), static_cast<double>(now_ms));
    if (!stored.signed_in.record.empty()) {
        hide_claude_sign_in(account, stored.signed_in.access_token.view_utf8(),
                            stored.signed_in.refresh_token.view_utf8());
    }
    claude_desk_->book.signed_in(account);
    (void)drivers_->login_renewed(account, true, now_ms);
    usage_after_renewal(account);
}

// ---- What an account has used, for the person who asks (claude_usage.h) ----

drivers::Status UnifiedServerEngine::usage_asked(const std::string& sid) {
    const auto* snap = drivers_->session(sid);
    if (snap == nullptr) return drivers::Status::not_found("unknown session: " + sid);
    const std::string account = snap->shown_account();
    std::uint64_t card = 0;
    if (const auto shown = drivers_->show_usage(sid, card); !shown.is_ok()) return shown;
    account_chosen(sid);
    if (claude_desk_ && claude_desk_->asks.on_its_way(account)) claude_desk_->asks.shows(account, sid, card);
    else if (card == 0) std::fprintf(stderr, "nexus engine: /usage in session %s: no usage percentage known; no card shown\n", sid.c_str());
    return drivers::Status::ok();
}

std::function<std::string(const std::string&)> UnifiedServerEngine::session_account() const {
    return [this](const std::string& sid) {
        const auto* snap = drivers_ ? drivers_->session(sid) : nullptr;
        return snap != nullptr ? snap->shown_account() : std::string();
    };
}

void UnifiedServerEngine::account_chosen(const std::string& sid) {
    const auto* snap = drivers_ ? drivers_->session(sid) : nullptr;
    if (snap == nullptr || !claude_desk_) return;
    // Of the account shown: a turn may still run on the one before.
    const drivers::SessionConfig shown = snap->shown_config();
    if (shown.api_billed || shown.account.empty()) return;
    // Which have a lookup (v1 Server::usageCommand): a verified Claude subscription, a Codex one, an Antigravity one.
    const bool claude = shown.harness == drivers::Harness::Claude && roster_account_emails_.count(shown.account) != 0;
    if (!claude && shown.harness != drivers::Harness::Codex && shown.harness != drivers::Harness::Antigravity) return;
    const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    const std::string& account = shown.account;
    if (!claude_desk_->asks.ask(account, now_ms)) return;
    if (claude) begin_claude_usage(account, now_ms);
    else begin_vendor_usage(sid, now_ms);
}

void UnifiedServerEngine::begin_claude_usage(const std::string& account, std::uint64_t now_ms) {
    ClaudeRenewalDesk& desk = *claude_desk_;
    const auto over = [&](const std::string& why) {
        log(account, "usage lookup not run: " + why);
        usage_over(account, std::nullopt);
    };
    if (import_held_) return over("the AIs are held until the person's word");
    const ClaudeAccountRoster roster = claude_account_roster(account);
    if (drivers_->account_signed_out(account)) return over("the account is signed out");
    if (desk.book.waits(account)) {  // the token it has now is about to end
        desk.asks.renewing(account);
        return;
    }
    VerifiedStart stored = verified_start(*vault_, account, roster, static_cast<double>(now_ms));
    if (stored.is == VerifiedStart::Is::renewing) {
        desk.asks.renewing(account);
        desk.book.look(account);
        return;
    }
    if (stored.is != VerifiedStart::Is::token) return over("the account has no login that works");
    const auto jobs = shared_async_jobs();
    if (!jobs || desk.stopping.load()) return over("the server is closing");

    struct Lookup {
        vault::SecretBytes token;
        UsageEndpoint::Answer answer;
    };
    auto lookup = std::make_shared<Lookup>();
    lookup->token = std::move(stored.signed_in.access_token);
    lookup->answer.why = "it was cut";
    AsyncJobSpec spec;
    spec.ai_name = "server";
    spec.conn = default_async_conn_;
    spec.tool_name = "claude-usage";
    spec.started_at_ms = now_ms;
    spec.work = [lookup, endpoint = desk.usage](const std::atomic<bool>& cancel) {
        lookup->answer = endpoint->usage(lookup->token, cancel);
        return std::string("ok");
    };
    spec.on_reply = [this, account, email = roster.email, lookup](std::string) {
        if (!claude_desk_ || !drivers_) return;
        const UsageEndpoint::Answer& got = lookup->answer;
        std::optional<ClaudeUsageReading> reading;
        if (got.status == 200) reading = read_claude_usage(got.body);
        // Signed out, or another login, meanwhile: what was read is not this account's.
        const auto now_email = roster_account_emails_.find(account);
        const bool same = now_email != roster_account_emails_.end() && same_email(now_email->second, email) &&
                          !drivers_->account_signed_out(account);
        log(account, "usage lookup " + (!same ? "dropped: the account changed"
                                        : reading ? std::string(reading->any() ? "read" : "read no window")
                                        : got.status == 0 ? "failed: " + got.why
                                        : got.status == 200 ? "unreadable"
                                                            : "refused (HTTP " + std::to_string(got.status) + ")"));
        if (!same) reading.reset();
        if (reading) {
            const auto kept = drivers_->usage_looked_up(account, reading->weekly, reading->fable, reading->short_window,
                                                        bus_clock_ ? bus_clock_->now_ms() : 0ULL);
            if (!kept.is_ok()) log(account, "its usage was not stored: " + kept.message());
        }
        usage_over(account, reading ? std::make_optional(reading->reset_s) : std::nullopt);
    };
    desk.asks.sent(account, now_ms);
    if (const core::platform::Status st = jobs->submit(std::move(spec)); !st.ok()) over("its job did not start: " + st.what);
}

void UnifiedServerEngine::usage_after_renewal(const std::string& account) {
    if (!claude_desk_->asks.waits_for_renewal(account) || claude_desk_->book.waits(account)) return;
    const std::uint64_t now_ms = bus_clock_ ? bus_clock_->now_ms() : 0ULL;
    const auto stored = verified_start(*vault_, account, claude_account_roster(account), static_cast<double>(now_ms));
    if (stored.is == VerifiedStart::Is::renewing) {  // the renewal did not come through: not tried again for a look
        log(account, "usage lookup not run: its login could not be renewed just now");
        usage_over(account, std::nullopt);
        return;
    }
    begin_claude_usage(account, now_ms);
}

// Each card asked on the account gets the figures its lookup read, where it stands (AGENTS.md "The usage card").
void UnifiedServerEngine::usage_over(const std::string& account, std::optional<std::uint64_t> reset_s) {
    for (const auto& [sid, card] : claude_desk_->asks.over(account, reset_s, session_account())) {
        std::uint64_t drawn = card;
        const auto told = card != 0 ? drivers_->update_usage(sid, card, account) : drivers_->show_usage(sid, drawn);
        if (!told.is_ok()) {
            std::fprintf(stderr, "nexus engine: the usage card of session %s was not written: %s\n", sid.c_str(),
                         told.message().c_str());
        } else if (drawn == 0) {
            std::fprintf(stderr, "nexus engine: /usage in session %s: no usage percentage known; no card shown\n", sid.c_str());
        }
    }
}

}  // namespace nexus::app::engine
