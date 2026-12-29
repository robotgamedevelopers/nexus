// One renewal of a Claude account's verified sign-in (claude_renewer.h). Its steps are ClaudeRenewal.tla's actions.
#include "app/engine/claude_renewer.h"

#include "app/broker/json.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace nexus::app::engine {
namespace {

using vault::SecretBytes;
namespace renewal = drivers::claude_renewal;

// The refresh token to the client at the moment it would send it: the last thing before the first byte leaves, so the
// journal is committed here. A failed commit is a lease refused: the client then sends nothing.
class CommitThenLease final : public outbound::SecretSource {
public:
    CommitThenLease(const SecretBytes& token, const std::function<bool()>& commit) : token_(token), commit_(commit) {}
    bool lease(std::string_view, std::string_view, SecretBytes& out, std::string& why) override {
        if (asked_ || !commit_()) {
            asked_ = true;
            why = "the renewal could not be journalled";
            return false;
        }
        asked_ = true;
        committed_ = true;
        out = token_;
        return true;
    }
    bool committed() const { return committed_; }

private:
    const SecretBytes& token_;
    const std::function<bool()>& commit_;
    bool asked_ = false;
    bool committed_ = false;
};

// Connecting ends at its own bound and at the job's cancel; the client's own flag, which would end the exchange too, is
// never set.
class BoundedConnect final : public outbound::TlsBackend {
public:
    BoundedConnect(outbound::TlsBackend& inner, const outbound::ClockMsFn& clock, const std::atomic<bool>& cancel)
        : inner_(inner), clock_(clock), cancel_(cancel) {}
    const char* name() const override { return inner_.name(); }
    std::unique_ptr<outbound::TlsStream> connect(const outbound::TlsDial& dial, std::string& why) override {
        outbound::TlsDial d = dial;
        d.cancel = &cancel_;
        d.budget_ms = std::min(d.budget_ms, HttpsTokenEndpoint::kConnectMs);
        d.deadline_ms = std::min(d.deadline_ms, (clock_ ? clock_() : 0) + HttpsTokenEndpoint::kConnectMs);
        auto stream = inner_.connect(d, why);
        if (cancel_.load(std::memory_order_acquire)) {
            why = "cancelled";
            return nullptr;
        }
        return stream;
    }
    std::unique_ptr<outbound::TlsStream> connect_plain(const outbound::TlsDial&, std::string& why) override {
        why = "a sign-in is never renewed without TLS";
        return nullptr;
    }

private:
    outbound::TlsBackend& inner_;
    const outbound::ClockMsFn& clock_;
    const std::atomic<bool>& cancel_;
};

// HttpsTokenEndpoint over the library this build links.
class SystemTokenEndpoint final : public TokenEndpoint {
public:
    SystemTokenEndpoint() : backend_(outbound::make_system_tls_backend(why_)) {}
    Answer refresh(const renewal::OAuthSettings& settings, const ClaudeSignIn& signed_in,
                   const std::function<bool()>& commit, const std::atomic<bool>& cancel) override {
        if (!backend_) {
            Answer none;
            none.why = why_;
            return none;
        }
        HttpsTokenEndpoint endpoint(*backend_, [] {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now().time_since_epoch())
                                                  .count());
        });
        return endpoint.refresh(settings, signed_in, commit, cancel);
    }

private:
    std::string why_;
    std::unique_ptr<outbound::TlsBackend> backend_;
};

char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }

}  // namespace

std::shared_ptr<TokenEndpoint> make_system_token_endpoint() { return std::make_shared<SystemTokenEndpoint>(); }

void renewal_pause() { std::this_thread::sleep_for(std::chrono::milliseconds(100)); }

std::function<void()> sign_in_save_pause(std::function<bool()> stopped, std::function<void()> pause) {
    return [stopped = std::move(stopped), pause = std::move(pause), left = kRenewalWorstMs / 100]() mutable {
        if (stopped && stopped()) {
            if (left == 0) return;  // the tries that are left run out at once
            --left;
        }
        pause();
    };
}

bool same_email(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](char x, char y) { return ascii_lower(x) == ascii_lower(y); });
}

std::vector<std::string> claude_sign_in_seats(const std::vector<std::string>& holders) {
    std::vector<std::string> seats{"server"};
    for (const std::string& holder : holders) {
        if (std::find(seats.begin(), seats.end(), holder) == seats.end()) seats.push_back(holder);
    }
    return seats;
}

std::string_view renewal_outcome_name(RenewalOutcome outcome) noexcept {
    switch (outcome) {
        case RenewalOutcome::renewed: return "renewed";
        case RenewalOutcome::not_due: return "not-due";
        case RenewalOutcome::deferred: return "deferred";
        case RenewalOutcome::interrupted: return "interrupted";
        case RenewalOutcome::revoked: return "revoked";
        case RenewalOutcome::none: return "none";
        case RenewalOutcome::unusable: return "unusable";
        case RenewalOutcome::other_email: return "other-email";
        case RenewalOutcome::no_settings: return "no-settings";
    }
    return "unusable";
}

VaultClaudeSignInStore::VaultClaudeSignInStore(Where where, std::function<void()> pause, int lock_tries)
    : where_(std::move(where)), pause_(std::move(pause)), lock_tries_(lock_tries),
      name_(verified_claude_secret_name(where_.account)) {}

ClaudeSignInStore::Found VaultClaudeSignInStore::lock(std::string& why) {
    const std::string dir = where_.root + "/renewals";
    if (const auto ds = vault::fs::ensure_private_dir(dir); !ds.ok()) {
        why = ds.message;
        return Found::failed;
    }
    for (int i = 0;; ++i) {
        const vault::Status ls = vault::fs::SlotLock::acquire(dir + "/" + name_ + ".lock", lock_);
        if (ls.ok()) break;
        why = ls.message;
        if (ls.code != vault::ErrorCode::lock_busy) return Found::failed;
        if (i + 1 >= lock_tries_) return Found::busy;
        if (pause_) pause_();
    }
    store_ = std::make_unique<vault::VaultStore>(where_.root, where_.wrap_store, where_.mas_owner);
    if (const auto ls = store_->load(/*recover=*/false); !ls.ok()) {
        why = ls.message;
        return Found::failed;
    }
    return Found::yes;
}

ClaudeSignInStore::Found VaultClaudeSignInStore::open(SecretBytes& record, std::string& why) {
    record.clear();
    if (const Found locked = lock(why); locked != Found::yes) return locked;
    for (const std::string& seat : where_.seats) {
        if (store_->find_seat(seat) == nullptr) continue;
        if (const auto is = store_->load_local_identity(seat, identity_); !is.ok()) {
            why = is.message;
            return Found::failed;
        }
        const vault::Status us = store_->unwrap_secret({}, seat, name_, identity_, record);
        if (us.code == vault::ErrorCode::secret_not_found) continue;
        if (!us.ok()) {
            record.clear();
            why = us.message;
            return Found::failed;
        }
        seat_ = seat;
        return Found::yes;
    }
    return Found::no;
}

ClaudeSignInStore::Found VaultClaudeSignInStore::open_for_sign_in(std::string& why) {
    SecretBytes old;
    const Found found = open(old, why);
    if (found != Found::no) return found;
    for (const std::string& seat : where_.seats) {
        if (store_->find_seat(seat) == nullptr) continue;
        if (const auto is = store_->load_local_identity(seat, identity_); !is.ok()) {
            why = is.message;
            return Found::failed;
        }
        seat_ = seat;
        return Found::yes;
    }
    why = "no vault seat for the account " + where_.account;
    return Found::failed;
}

bool VaultClaudeSignInStore::write(const SecretBytes& record, std::string& why) {
    if (!store_ || seat_.empty()) {
        why = "the stored sign-in is not open";
        return false;
    }
    for (int i = 0; i < kSeatTries; ++i) {
        if (i > 0 && pause_) pause_();
        const vault::Status ws = store_->accept_secret(seat_, name_, record, identity_);
        if (ws.ok()) return true;
        why = ws.message;
        if (ws.code != vault::ErrorCode::held_pending_durability) return false;
    }
    return false;
}

bool VaultClaudeSignInStore::holds(const SecretBytes& record) {
    // Another store: this run's own answers with what it could not write.
    vault::VaultStore disk(where_.root, where_.wrap_store, where_.mas_owner);
    SecretBytes there;
    return !seat_.empty() && disk.load(/*recover=*/false).ok() &&
           disk.unwrap_secret({}, seat_, name_, identity_, there).ok() && there.view_utf8() == record.view_utf8();
}

bool store_claude_sign_in(VaultClaudeSignInStore::Where where, const SecretBytes& record, std::function<void()> pause,
                          std::string& why, int lock_tries) {
    ClaudeSignIn made;
    if (!read_claude_sign_in(record, made, why)) return false;
    VaultClaudeSignInStore store(std::move(where), std::move(pause), lock_tries);
    if (store.open_for_sign_in(why) != ClaudeSignInStore::Found::yes) return false;
    return store.write(claude_record_in_phase(made, RenewalPhase::rest), why);
}

TokenEndpoint::Answer HttpsTokenEndpoint::refresh(const renewal::OAuthSettings& settings, const ClaudeSignIn& signed_in,
                                                  const std::function<bool()>& commit, const std::atomic<bool>& cancel) {
    constexpr std::string_view kMarker = "@refresh-token@";
    CommitThenLease lease(signed_in.refresh_token, commit);
    BoundedConnect backend(backend_, clock_, cancel);
    const std::atomic<bool> never{false};
    outbound::HttpsClient client(backend, &lease, clock_);

    std::string scopes;
    for (const std::string& s : signed_in.scopes) scopes += (scopes.empty() ? "" : " ") + s;
    outbound::HttpsCall call;
    call.method = "POST";
    call.url = settings.token_url;
    call.headers = {{"Content-Type", "application/json"}, {"Accept", "application/json"}};
    call.body = "{\"grant_type\":\"refresh_token\",\"refresh_token\":\"" + std::string(kMarker) + "\",\"client_id\":" +
                broker::dump_json(broker::JsonValue::make_string(settings.client_id)) +
                ",\"scope\":" + broker::dump_json(broker::JsonValue::make_string(scopes)) + "}";
    outbound::Credential credential;
    credential.seat = "server";
    credential.name = "refresh-token";
    credential.into = outbound::Credential::Into::json_body;
    credential.body_marker = std::string(kMarker);
    call.credential = std::move(credential);
    call.timeout_ms = kConnectMs + kExchangeMs;
    call.max_response_bytes = kMaxClaudeRecordBytes;
    call.answer_is_credential = true;

    outbound::HttpsAnswer got = client.call(call, never);
    Answer out;
    if (got.outcome == outbound::Outcome::ok) {
        out.sent = Sent::answered;
        out.status = got.status;
        out.body = SecretBytes(std::string_view(got.body));
    } else {
        out.sent = lease.committed() ? Sent::unknown : Sent::never_left;
        out.why = std::move(got.error);
    }
    vault::wipe_memory(got.body.data(), got.body.size());
    return out;
}

ClaudeAccess claude_access(const ClaudeSignIn& signed_in, double now_ms) {
    if (signed_in.expires_at_ms > now_ms + renewal::kAccessMarginMs) return ClaudeAccess::token;
    if (signed_in.phase == RenewalPhase::revoked || signed_in.phase == RenewalPhase::resending) {
        return ClaudeAccess::sign_in;
    }
    return ClaudeAccess::wait;
}

RenewalResult renew_claude_sign_in(RenewalPorts ports, const RenewalAsk& ask, const std::atomic<bool>& cancel) {
    RenewalResult result;
    const auto step = [&](std::string_view name) {
        if (ports.step) ports.step(name);
    };
    const auto end = [&](RenewalOutcome outcome, std::string why = {}) -> RenewalResult {
        result.outcome = outcome;
        result.why = std::move(why);
        return std::move(result);
    };

    std::string why;
    SecretBytes record;
    switch (ports.store.open(record, why)) {
        case ClaudeSignInStore::Found::yes: break;
        case ClaudeSignInStore::Found::no: return end(RenewalOutcome::none);
        case ClaudeSignInStore::Found::busy: return end(RenewalOutcome::deferred, "another renewal holds the account");
        case ClaudeSignInStore::Found::failed:  // the vault, not the login: it may pass
            return end(RenewalOutcome::deferred, "the vault: " + why);
    }
    ClaudeSignIn signed_in;
    if (!read_claude_sign_in(record, signed_in, why)) return end(RenewalOutcome::unusable, std::move(why));
    if (!ask.email.empty() && !same_email(signed_in.email, ask.email)) {
        return end(RenewalOutcome::other_email);
    }
    step("lock");

    if (signed_in.phase == RenewalPhase::revoked) return end(RenewalOutcome::revoked);
    if (signed_in.phase == RenewalPhase::resending) return end(RenewalOutcome::interrupted);
    const bool resend = signed_in.phase == RenewalPhase::sending;
    // What a send whose outcome is not known leaves: a first one is owed its resend; the resend was the last.
    const RenewalOutcome unknown = resend ? RenewalOutcome::interrupted : RenewalOutcome::deferred;

    renewal::DueInput due;
    due.expires_at_ms = signed_in.expires_at_ms;
    due.obtained_at_ms = signed_in.obtained_at_ms;
    due.busy = ask.busy;
    due.forced = ask.forced;
    due.now_ms = ask.now_ms;
    if (!renewal::renewal_due(due)) return end(RenewalOutcome::not_due);

    const auto settings = ports.settings ? ports.settings() : std::nullopt;
    if (!settings) return end(RenewalOutcome::no_settings);
    if (cancel.load(std::memory_order_acquire)) return end(RenewalOutcome::deferred, "cancelled");

    why.clear();
    const auto commit = [&]() -> bool {
        if (ports.may_send && !ports.may_send()) {
            why = "the server is stopping";
            return false;
        }
        const RenewalPhase phase = resend ? RenewalPhase::resending : RenewalPhase::sending;
        if (!ports.store.write(claude_record_in_phase(signed_in, phase), why)) {
            // The failed write may still be on the disk (a directory that could not be synced), and nothing will be
            // sent: the record is put back as it was, if the disk takes that.
            std::string again;
            (void)ports.store.write(signed_in.record, again);
            return false;
        }
        step("journal");
        return true;
    };
    TokenEndpoint::Answer answer = ports.endpoint.refresh(*settings, signed_in, commit, cancel);
    if (answer.sent == TokenEndpoint::Sent::never_left) {
        return end(RenewalOutcome::deferred, why.empty() ? std::move(answer.why) : std::move(why));
    }
    if (answer.sent == TokenEndpoint::Sent::unknown) {
        step("lost");
        return end(unknown, std::move(answer.why));
    }
    step("reply");

    // Only a refusal's body is read as text: it holds no credential.
    const renewal::Answer said = renewal::classify_token_answer(
        answer.status, answer.status == 200 ? std::string_view() : answer.body.view_utf8());
    const std::string status = "the token endpoint answered " + std::to_string(answer.status);
    switch (said) {
        case renewal::Answer::Granted: {
            const SecretBytes granted = claude_record_granted(signed_in, answer.body, ask.now_ms);
            ClaudeSignIn now;
            if (granted.empty() || !read_claude_sign_in(granted, now, why)) {
                return end(unknown, "the token endpoint's grant cannot be used");
            }
            // A write that failed and is on the disk all the same (its directory not synced) is the stored grant: taken
            // for lost, the next run would ask for a sign-in beside a good one.
            if (!ports.store.write(granted, why) && !ports.store.holds(granted)) {
                return end(unknown, "the renewed sign-in could not be stored: " + why);
            }
            step("save");
            result.access_token = std::move(now.access_token);
            result.refresh_token = std::move(now.refresh_token);
            return end(RenewalOutcome::renewed);
        }
        case renewal::Answer::Revoked:
            // A resend refused as spent: the first request reached the provider and its answer was lost. The journal
            // stays as it is, and nothing is sent again.
            if (resend) return end(RenewalOutcome::interrupted, status + ": the login was spent");
            if (!ports.store.write(claude_record_in_phase(signed_in, RenewalPhase::revoked), why)) {
                return end(RenewalOutcome::revoked, status + "; that could not be stored: " + why);
            }
            step("revoke");
            return end(RenewalOutcome::revoked, status + ": the login is ended");
        case renewal::Answer::Refused:
            // The one resend is spent, whatever the provider said to it.
            if (resend) return end(RenewalOutcome::interrupted, status);
            // Nothing was spent: at rest again. When that cannot be stored the next send is taken for the resend.
            if (ports.store.write(claude_record_in_phase(signed_in, RenewalPhase::rest), why)) step("clear");
            return end(RenewalOutcome::deferred, status);
        case renewal::Answer::Unknown: break;
    }
    return end(unknown, status);
}

}  // namespace nexus::app::engine
