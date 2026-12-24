#include "credits.h"

#include "../store/codec.h"
#include "json.h"

#include <cctype>

namespace nexus::app::drivers {

namespace {

bool valid_account_name(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    for (unsigned char c : s) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == '@' || c == '+' || c == '-')) return false;
    }
    return true;
}

} // namespace

bool CreditsBook::takes(const std::string& account, std::uint64_t reset_at_s) {
    return valid_account_name(account) && reset_at_s != 0 && reset_at_s <= kMaxResetAtSeconds;
}

Status CreditsBook::stage_out(store::Transaction& tx, const std::string& account, std::uint64_t reset_at_s) {
    if (!takes(account, reset_at_s)) return Status::refused("invalid credit book entry");
    JsonValue::Object o;
    o["account"] = account;
    o["reset_at"] = JsonValue(reset_at_s);
    const std::string dump = JsonValue(std::move(o)).dump();
    Bytes raw(reinterpret_cast<const std::uint8_t*>(dump.data()),
              reinterpret_cast<const std::uint8_t*>(dump.data()) + dump.size());
    return tx.put(std::string(kKind), account, std::move(raw), store::SchemaVersion{1, 0, 1});
}

Status CreditsBook::stage_back(store::Transaction& tx, const std::string& account) {
    if (!valid_account_name(account)) return Status::refused("invalid account name");
    return tx.erase(std::string(kKind), account);
}

Status CreditsBook::record_out(store::Store& st, const std::string& account, std::uint64_t reset_at_s) {
    if (!takes(account, reset_at_s)) return Status::refused("invalid credit book entry");
    return st.transact([&](store::Transaction& tx) { return stage_out(tx, account, reset_at_s); });
}

Status CreditsBook::record_back(store::Store& st, const std::string& account) {
    if (!valid_account_name(account)) return Status::refused("invalid account name");
    return st.transact([&](store::Transaction& tx) { return stage_back(tx, account); });
}

Status CreditsBook::expire(store::Store& st, std::uint64_t now_s, std::vector<std::string>* expired_accounts) {
    if (expired_accounts) expired_accounts->clear();
    const auto recs = st.list(std::string(kKind));
    std::vector<std::string> to_erase;
    for (const auto& r : recs) {
        const std::string txt(reinterpret_cast<const char*>(r.value.data()), r.value.size());
        JsonValue doc;
        if (!parse_json(txt, doc).is_ok()) continue;
        const std::uint64_t at = doc.get_u64("reset_at").value_or(0);
        if (at <= now_s || at > kMaxResetAtSeconds) {
            to_erase.push_back(r.key);
        }
    }
    if (to_erase.empty()) return Status::ok();
    Status stx = st.transact([&](store::Transaction& tx) {
        for (const auto& k : to_erase) {
            Status e = tx.erase(std::string(kKind), k);
            if (!e.is_ok()) return e;
        }
        return Status::ok();
    });
    if (stx.is_ok() && expired_accounts) *expired_accounts = std::move(to_erase);
    return stx;
}

std::uint64_t CreditsBook::until(const store::Store& st, const std::string& account, std::uint64_t now_s) {
    auto rec = st.get(std::string(kKind), account);
    if (!rec.has_value()) return 0;
    const std::string txt(reinterpret_cast<const char*>(rec->value.data()), rec->value.size());
    JsonValue doc;
    if (!parse_json(txt, doc).is_ok()) return 0;
    const std::uint64_t at = doc.get_u64("reset_at").value_or(0);
    return (at > now_s && at <= kMaxResetAtSeconds) ? at : 0;
}

std::vector<CreditBookEntry> CreditsBook::entries(const store::Store& st, std::uint64_t now_s) {
    std::vector<CreditBookEntry> out;
    for (const auto& r : st.list(std::string(kKind))) {
        const std::string txt(reinterpret_cast<const char*>(r.value.data()), r.value.size());
        JsonValue doc;
        if (!parse_json(txt, doc).is_ok()) continue;
        const std::uint64_t at = doc.get_u64("reset_at").value_or(0);
        if (at > now_s && at <= kMaxResetAtSeconds) {
            out.push_back(CreditBookEntry{r.key, at});
        }
    }
    return out;
}

void SessionCredits::limit_reported(std::optional<std::uint64_t> reset_at_s, const std::string& account) {
    if (account != reported_account_) {
        reported_ = 0;
        reported_account_ = account;
    }
    if (reset_at_s.has_value() && *reset_at_s > 0 && *reset_at_s <= kMaxResetAtSeconds) {
        reported_ = *reset_at_s;
    }
}

void SessionCredits::exhausted() {
    out_ = true;
    reset_at_ = reported_;
    out_account_ = reported_account_;
}

void SessionCredits::answered() {
    out_ = false;
    reset_at_ = 0;
    out_account_.clear();
    reported_ = 0;
    reported_account_.clear();
    wait_until_ = 0;
}

void SessionCredits::throttled(std::optional<std::uint64_t> reset_at_s) {
    if (reset_at_s.has_value() && *reset_at_s > 0 && *reset_at_s <= kMaxResetAtSeconds &&
        *reset_at_s > wait_until_) {
        wait_until_ = *reset_at_s;
    }
}

void SessionCredits::account_changed() {
    answered();
    last_woke_reset_at_ = 0;
}

bool SessionCredits::held_out(std::uint64_t now_ms, bool has_fallback) const {
    if (has_fallback) return false;
    return out_ && reset_at_ > 0 && reset_at_ <= kMaxResetAtSeconds && (reset_at_ * 1000ULL) > now_ms;
}

bool SessionCredits::waits(std::uint64_t now_ms, bool has_fallback) const {
    if (has_fallback) return false;
    return wait_until_ > 0 && wait_until_ <= kMaxResetAtSeconds && (wait_until_ * 1000ULL) > now_ms;
}

bool SessionCredits::holds(std::uint64_t now_ms, bool has_fallback) const {
    return held_out(now_ms, has_fallback) || waits(now_ms, has_fallback);
}

bool SessionCredits::can_auto_send(std::uint64_t now_ms, Harness harness, bool account_has_fallback) const {
    const bool fallback = app::drivers::account_has_fallback_credits(harness, account_has_fallback);
    if (fallback) return true;
    return !holds(now_ms, false);
}

bool SessionCredits::check_reset_auto_wake(std::uint64_t now_ms, Harness harness, bool account_has_fallback) {
    if (!out_) return false;
    const bool fallback = app::drivers::account_has_fallback_credits(harness, account_has_fallback);
    if (!fallback) {
        if (reset_at_ == 0 || (reset_at_ * 1000ULL) > now_ms) return false;
    }
    if (reset_at_ > 0 && reset_at_ <= last_woke_reset_at_ && !fallback) {
        return false;
    }
    if (reset_at_ > last_woke_reset_at_) last_woke_reset_at_ = reset_at_;
    answered();
    return true;
}

void SessionCredits::restore(bool out, std::uint64_t reset_at_s, std::string account,
                             std::uint64_t last_woke_reset_at) {
    out_ = out;
    reset_at_ = reset_at_s;
    out_account_ = std::move(account);
    reported_ = reset_at_s;
    reported_account_ = out_account_;
    last_woke_reset_at_ = last_woke_reset_at;
}

Status can_admin_start(const AdminStartCheckInput& in) {
    if (!in.is_requester_admin) {
        return Status::refused("Only an AI with fleet admin can start another AI's driver.");
    }
    if (in.sign_in_held || in.no_credential) {
        return Status::refused("Account needs a sign-in, which only the person can perform.");
    }
    const std::string zero = zero_quota_window(in.harness, in.account_has_fallback, in.quota, in.model);
    if (!zero.empty()) {
        return Status::refused("Account has 0% credits left (" + zero +
                               "); switch accounts or wait for credits to reset.");
    }
    if (in.credits_out) {
        return Status::refused("Account is out of credits until reset (" + std::to_string(in.reset_at_s) + ").");
    }
    if (!in.driver_down) {
        return Status::refused("Driver is not down; nothing to start.");
    }
    if (in.model_limit_pending) {
        return Status::refused("Model limit is pending the person's choice.");
    }
    return Status::ok();
}

} // namespace nexus::app::drivers
