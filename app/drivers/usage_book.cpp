#include "usage_book.h"

#include "json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <utility>
#include <variant>

namespace nexus::app::drivers {

namespace {

// The account names the credits book takes (credits.cpp), the same here.
bool valid_account(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    for (unsigned char c : s) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == '@' || c == '+' || c == '-')) return false;
    }
    return true;
}

bool valid_session(std::string_view s) {
    if (s.empty() || s.size() > 256) return false;
    for (unsigned char c : s) {
        if (c < 0x21 || c > 0x7e) return false;
    }
    return true;
}

// A window's model as v1 keeps it: one short line ("" for every model).
bool valid_model(std::string_view s) {
    if (s.size() > proto::kMaxChildModel) return false;
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

// The largest minutes v1 reads of a window (sync/credit_checks.h readUsage: 525600, a year).
constexpr unsigned kMaxWindowMinutes = 525600;
// v1 keeps any percentage a harness reports up to INT32_MAX (Hub::reportQuota), and reads it as at most 100 used.
constexpr std::uint64_t kMaxUsedPercent = 2147483647u;
// v1's token counts stay under 2^53 (health.py _add_into).
constexpr std::uint64_t kMaxTokens = (std::uint64_t{1} << 53) - 1;

bool contains_insensitive(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    const auto lower = [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    };
    return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [&](char a, char b) {
               return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b));
           }) != hay.end();
}

bool window_less(const UsageWindow& a, const UsageWindow& b) {
    return a.minutes != b.minutes ? a.minutes < b.minutes : a.model < b.model;
}

Bytes to_bytes(const std::string& s) {
    return Bytes(reinterpret_cast<const std::uint8_t*>(s.data()),
                 reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

std::optional<JsonValue> read_doc(const store::Record& r) {
    const std::string txt(reinterpret_cast<const char*>(r.value.data()), r.value.size());
    JsonValue doc;
    if (!parse_json(txt, doc).is_ok() || !doc.is_object()) return std::nullopt;
    return doc;
}

AccountUsage decode_account(const std::string& account, const JsonValue& doc, std::size_t max_windows) {
    AccountUsage out;
    out.account = account;
    out.fallback_credits = doc.get_bool("fallback").value_or(false);
    out.login = doc.get_str("login").value_or("");
    if (const JsonValue* ws = doc.get("windows"); ws && ws->is_array()) {
        for (const auto& w : *ws->as_array()) {
            if (!w.is_object()) continue;
            const auto minutes = w.get_u64("minutes");
            const auto used = w.get_u64("used");
            const std::string model = w.get_str("model").value_or("");
            if (!minutes || !used || *minutes > kMaxWindowMinutes || *used > kMaxUsedPercent || !valid_model(model)) {
                continue;
            }
            if (out.windows.size() >= max_windows) break;
            out.windows.push_back(UsageWindow{static_cast<unsigned>(*minutes), model, static_cast<unsigned>(*used),
                                              w.get_u64("at").value_or(0)});
        }
    }
    std::sort(out.windows.begin(), out.windows.end(), window_less);
    return out;
}

std::string encode_account(const AccountUsage& u) {
    JsonValue::Array ws;
    for (const auto& w : u.windows) {
        JsonValue::Object o;
        o["minutes"] = JsonValue(static_cast<std::uint64_t>(w.minutes));
        o["model"] = w.model;
        o["used"] = JsonValue(static_cast<std::uint64_t>(w.used_percent));
        o["at"] = JsonValue(w.observed_ms);
        ws.emplace_back(std::move(o));
    }
    JsonValue::Object root;
    root["windows"] = JsonValue(std::move(ws));
    root["fallback"] = u.fallback_credits;
    if (!u.login.empty()) root["login"] = u.login;
    return JsonValue(std::move(root)).dump();
}

SessionUsageRecord decode_session(const std::string& session, const JsonValue& doc) {
    SessionUsageRecord r;
    r.session = session;
    r.account = doc.get_str("account").value_or("");
    r.context_used = doc.get_u64("context_used");
    r.context_window = doc.get_u64("context_window");
    r.input_tokens = doc.get_u64("input").value_or(0);
    r.output_tokens = doc.get_u64("output").value_or(0);
    r.cache_read_tokens = doc.get_u64("cache_read").value_or(0);
    r.cache_write_tokens = doc.get_u64("cache_write").value_or(0);
    r.has_tokens = doc.get_bool("has_tokens").value_or(false);
    r.saw_session_tokens = doc.get_bool("saw_session_tokens").value_or(false);
    r.cost_usd = doc.get_double("cost_usd");
    return r;
}

std::string encode_session(const SessionUsageRecord& r) {
    JsonValue::Object o;
    o["account"] = r.account;
    if (r.context_used) o["context_used"] = JsonValue(*r.context_used);
    if (r.context_window) o["context_window"] = JsonValue(*r.context_window);
    o["input"] = JsonValue(r.input_tokens);
    o["output"] = JsonValue(r.output_tokens);
    o["cache_read"] = JsonValue(r.cache_read_tokens);
    o["cache_write"] = JsonValue(r.cache_write_tokens);
    o["has_tokens"] = r.has_tokens;
    o["saw_session_tokens"] = r.saw_session_tokens;
    if (r.cost_usd) o["cost_usd"] = JsonValue(*r.cost_usd);
    return JsonValue(std::move(o)).dump();
}

bool same_numbers(const SessionUsageRecord& a, const SessionUsageRecord& b) {
    return a.account == b.account && a.context_used == b.context_used && a.context_window == b.context_window &&
           a.input_tokens == b.input_tokens && a.output_tokens == b.output_tokens &&
           a.cache_read_tokens == b.cache_read_tokens && a.cache_write_tokens == b.cache_write_tokens &&
           a.has_tokens == b.has_tokens && a.saw_session_tokens == b.saw_session_tokens && a.cost_usd == b.cost_usd;
}

bool valid_cost(std::optional<double> c) {
    return c.has_value() && std::isfinite(*c) && *c >= 0.0;
}

std::uint64_t add_sat(std::uint64_t a, std::uint64_t b) {
    return b > kMaxTokens - std::min(a, kMaxTokens) ? kMaxTokens : a + b;
}

std::optional<std::uint64_t> token(std::optional<std::uint64_t> v) {
    if (v && *v <= kMaxTokens) return v;
    return std::nullopt;
}

// v1 health.py _add_into: each count given, added.
bool add_counts(SessionUsageRecord& r, const proto::Usage& u) {
    bool any = false;
    if (auto v = token(u.input)) { r.input_tokens = add_sat(r.input_tokens, *v); any = true; }
    if (auto v = token(u.output)) { r.output_tokens = add_sat(r.output_tokens, *v); any = true; }
    if (auto v = token(u.cache_read)) { r.cache_read_tokens = add_sat(r.cache_read_tokens, *v); any = true; }
    if (auto v = token(u.cache_write)) { r.cache_write_tokens = add_sat(r.cache_write_tokens, *v); any = true; }
    if (any) r.has_tokens = true;
    return any;
}

void set_context(SessionUsageRecord& r, const proto::Usage& u) {
    if (auto v = token(u.context_used)) r.context_used = v;
    if (u.context_window && *u.context_window > 0 && *u.context_window <= kMaxTokens) r.context_window = u.context_window;
}

// v1 Hub::reportQuota on an account in memory; true when a number changed (the reading's time alone is not one).
bool put_window(AccountUsage& u, unsigned minutes, unsigned used, const std::string& model, std::uint64_t now_ms,
                std::size_t max_windows) {
    bool changed = false;
    if (minutes != UsageBook::kLimitMinutes && used < 100) {
        const auto before = u.windows.size();
        u.windows.erase(std::remove_if(u.windows.begin(), u.windows.end(),
                                       [](const UsageWindow& w) {
                                           return w.minutes == UsageBook::kLimitMinutes && w.model.empty();
                                       }),
                        u.windows.end());
        changed = before != u.windows.size();
    }
    for (auto& w : u.windows) {
        if (w.minutes == minutes && w.model == model) {
            if (w.used_percent != used) changed = true;
            w.used_percent = used;
            w.observed_ms = now_ms;
            return changed;
        }
    }
    if (u.windows.size() >= max_windows) return changed;
    UsageWindow w{minutes, model, used, now_ms};
    u.windows.insert(std::upper_bound(u.windows.begin(), u.windows.end(), w, window_less), w);
    return true;
}

bool drop_window(AccountUsage& u, unsigned minutes, const std::string& model) {
    const auto before = u.windows.size();
    u.windows.erase(std::remove_if(u.windows.begin(), u.windows.end(),
                                   [&](const UsageWindow& w) { return w.minutes == minutes && w.model == model; }),
                    u.windows.end());
    return before != u.windows.size();
}

} // namespace

UsageBook::UsageBook(store::Store& st, std::size_t max_windows)
    : st_(st), max_windows_(std::min(max_windows, kMaxWindows)) {}

Status UsageBook::load() {
    accounts_.clear();
    sessions_.clear();
    by_account_.clear();
    live_.clear();
    dirty_accounts_.clear();
    dirty_sessions_.clear();
    stored_accounts_.clear();
    stored_sessions_.clear();
    for (const auto& r : st_.list(std::string(kAccountKind))) {
        stored_accounts_.insert(r.key);
        if (!valid_account(r.key)) continue;
        if (auto doc = read_doc(r)) accounts_[r.key] = decode_account(r.key, *doc, max_windows_);
    }
    for (const auto& r : st_.list(std::string(kSessionKind))) {
        stored_sessions_.insert(r.key);
        if (!valid_session(r.key)) continue;
        if (auto doc = read_doc(r)) {
            sessions_[r.key] = decode_session(r.key, *doc);
            index_session(sessions_[r.key], std::string());
        }
    }
    return Status::ok();
}

Status UsageBook::flush() {
    // Keys whose record would be erased but is not in the store need no write: drop them, so that a flush with
    // nothing to write makes no commit.
    for (auto it = dirty_accounts_.begin(); it != dirty_accounts_.end();) {
        auto a = accounts_.find(*it);
        const bool empty = a == accounts_.end() || (a->second.windows.empty() && !a->second.fallback_credits);
        it = (empty && stored_accounts_.count(*it) == 0) ? dirty_accounts_.erase(it) : std::next(it);
    }
    for (auto it = dirty_sessions_.begin(); it != dirty_sessions_.end();) {
        it = (sessions_.count(*it) == 0 && stored_sessions_.count(*it) == 0) ? dirty_sessions_.erase(it)
                                                                             : std::next(it);
    }
    if (dirty_accounts_.empty() && dirty_sessions_.empty()) return Status::ok();
    const std::string akind(kAccountKind);
    const std::string skind(kSessionKind);
    std::set<std::string> now_accounts = stored_accounts_;
    std::set<std::string> now_sessions = stored_sessions_;
    Status s = st_.transact([&](store::Transaction& tx) {
        for (const auto& key : dirty_accounts_) {
            auto it = accounts_.find(key);
            const bool empty = it == accounts_.end() || (it->second.windows.empty() && !it->second.fallback_credits);
            if (empty) {
                if (stored_accounts_.count(key) > 0) {
                    Status e = tx.erase(akind, key);
                    if (!e.is_ok()) return e;
                    now_accounts.erase(key);
                }
                continue;
            }
            Status p = tx.put(akind, key, to_bytes(encode_account(it->second)), store::SchemaVersion{1, 0, 1});
            if (!p.is_ok()) return p;
            now_accounts.insert(key);
        }
        for (const auto& key : dirty_sessions_) {
            auto it = sessions_.find(key);
            if (it == sessions_.end()) {
                if (stored_sessions_.count(key) > 0) {
                    Status e = tx.erase(skind, key);
                    if (!e.is_ok()) return e;
                    now_sessions.erase(key);
                }
                continue;
            }
            Status p = tx.put(skind, key, to_bytes(encode_session(it->second)), store::SchemaVersion{1, 0, 1});
            if (!p.is_ok()) return p;
            now_sessions.insert(key);
        }
        return Status::ok();
    });
    if (!s.is_ok()) return s; // the changes stay dirty: the next flush writes them
    ++commits_;
    stored_accounts_ = std::move(now_accounts);
    stored_sessions_ = std::move(now_sessions);
    dirty_accounts_.clear();
    dirty_sessions_.clear();
    return Status::ok();
}

Status UsageBook::report_quota(const std::string& account, bool subscription, unsigned minutes,
                               unsigned used_percent, const std::string& model, std::uint64_t now_ms) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    if (minutes > kMaxWindowMinutes || used_percent > kMaxUsedPercent || !valid_model(model)) {
        return Status::refused("invalid quota window");
    }
    if (!subscription || !known(account)) return Status::ok(); // v1 hub.cpp:3852-3853
    AccountUsage& u = account_for(account);
    if (put_window(u, minutes, used_percent, model, now_ms, max_windows_)) dirty_accounts_.insert(account);
    return Status::ok();
}

Status UsageBook::limit_reached(const std::string& account, bool subscription, std::uint64_t now_ms) {
    return report_quota(account, subscription, kLimitMinutes, 100, "", now_ms);
}

Status UsageBook::answered(const std::string& account) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    auto it = accounts_.find(account);
    if (it != accounts_.end() && drop_window(it->second, kLimitMinutes, "")) dirty_accounts_.insert(account);
    return Status::ok();
}

Status UsageBook::set_verified(const std::string& account, bool subscription, int weekly, int fable,
                               int short_window, bool fallback_credits, std::uint64_t now_ms) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    if (!subscription || !known(account)) return Status::ok(); // v1 looks up only a subscription's (Hub::lookable)
    AccountUsage& u = account_for(account);
    bool changed = u.fallback_credits != fallback_credits;
    u.fallback_credits = fallback_credits;
    const auto window = [&](unsigned minutes, const std::string& model, int value) {
        if (value >= 0 && value <= 100) {
            changed = put_window(u, minutes, static_cast<unsigned>(value), model, now_ms, max_windows_) || changed;
        } else {
            changed = drop_window(u, minutes, model) || changed;
        }
    };
    window(10080, "", weekly);
    window(10080, "Fable", fable);
    window(300, "", short_window);
    if (changed) dirty_accounts_.insert(account);
    return Status::ok();
}

Status UsageBook::replace_models(const std::string& account, bool subscription, const std::vector<proto::Quota>& models,
                                 std::uint64_t now_ms) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    if (!subscription || !known(account)) return Status::ok();
    AccountUsage& u = account_for(account);
    const auto before = u.windows.size();
    u.windows.erase(std::remove_if(u.windows.begin(), u.windows.end(), [&](const UsageWindow& w) {
        return !w.model.empty() && std::none_of(models.begin(), models.end(), [&](const proto::Quota& q) {
            return q.model == w.model && q.minutes == w.minutes;
        });
    }), u.windows.end());
    if (u.windows.size() != before) dirty_accounts_.insert(account);
    for (const proto::Quota& q : models) (void)report_quota(account, true, q.minutes, q.used_percent, q.model, now_ms);
    return Status::ok();
}

Status UsageBook::set_fallback(const std::string& account, bool subscription, bool fallback_credits) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    if (!subscription || !known(account)) return Status::ok();
    AccountUsage& u = account_for(account);
    if (u.fallback_credits == fallback_credits) return Status::ok();
    u.fallback_credits = fallback_credits;
    dirty_accounts_.insert(account);
    return Status::ok();
}

Status UsageBook::forget(const std::string& account) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    if (accounts_.erase(account) > 0 || stored_accounts_.count(account) > 0) dirty_accounts_.insert(account);
    return Status::ok();
}

std::string UsageBook::login_key(std::string_view provider, std::string_view email) {
    std::string key(provider);
    if (provider == "claude") {
        key += ' ';
        key += email;
    }
    return key;
}

// The account's record, made under its current login.
AccountUsage& UsageBook::account_for(const std::string& account) {
    AccountUsage& u = accounts_[account];
    u.account = account;
    if (known_) {
        auto k = known_->find(account);
        if (k != known_->end() && u.login != k->second) {
            u.login = k->second;
            dirty_accounts_.insert(account);
        }
    }
    return u;
}

Status UsageBook::set_known_accounts(const std::map<std::string, std::string>& accounts) {
    known_ = accounts;
    std::vector<std::string> gone;
    for (auto& [name, u] : accounts_) {
        auto k = accounts.find(name);
        if (k == accounts.end()) {
            gone.push_back(name);
        } else if (u.login.empty()) {
            // A record kept before its login was known takes the current one.
            u.login = k->second;
            dirty_accounts_.insert(name);
        } else if (u.login != k->second) {
            gone.push_back(name); // v1 sameLogin: another login's readings are not this one's
        }
    }
    for (const auto& name : stored_accounts_) {
        if (accounts.count(name) == 0) gone.push_back(name);
    }
    for (const auto& name : gone) {
        accounts_.erase(name);
        dirty_accounts_.insert(name);
    }
    return Status::ok();
}

std::optional<AccountUsage> UsageBook::account(const std::string& account) const {
    auto it = accounts_.find(account);
    if (it == accounts_.end() || (it->second.windows.empty() && !it->second.fallback_credits)) return std::nullopt;
    return it->second;
}

std::vector<AccountUsage> UsageBook::accounts() const {
    std::vector<AccountUsage> out;
    for (const auto& [_, u] : accounts_) {
        if (!u.windows.empty() || u.fallback_credits) out.push_back(u);
    }
    return out;
}

// A call that changed no number writes nothing; one that only made a record with nothing in it keeps none.
void UsageBook::settle_session(const std::string& session, bool existed, const SessionUsageRecord& before) {
    auto it = sessions_.find(session);
    if (it == sessions_.end()) return;
    const SessionUsageRecord& r = it->second;
    const bool empty = !r.has_tokens && !r.saw_session_tokens && !r.context_used && !r.context_window && !r.cost_usd &&
                       r.input_tokens == 0 && r.output_tokens == 0 && r.cache_read_tokens == 0 &&
                       r.cache_write_tokens == 0;
    if (!existed && empty) {
        auto ait = by_account_.find(r.account);
        if (ait != by_account_.end()) {
            ait->second.erase(session);
            if (ait->second.empty()) by_account_.erase(ait);
        }
        sessions_.erase(it);
        return;
    }
    if (!same_numbers(before, r)) dirty_sessions_.insert(session);
}

void UsageBook::index_session(const SessionUsageRecord& r, const std::string& old_account) {
    if (old_account != r.account) {
        auto old = by_account_.find(old_account);
        if (old != by_account_.end()) {
            old->second.erase(r.session);
            if (old->second.empty()) by_account_.erase(old);
        }
    }
    if (!r.account.empty()) by_account_[r.account].insert(r.session);
}

SessionUsageRecord& UsageBook::session_for(const std::string& session, const std::string& account) {
    SessionUsageRecord& r = sessions_[session];
    r.session = session;
    if (!account.empty() && r.account != account) {
        const std::string old = r.account;
        r.account = account;
        index_session(r, old);
    }
    return r;
}

Status UsageBook::session_totals(const std::string& session, const std::string& account, const proto::Usage& u,
                                 std::optional<double> cost_usd) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    if (!account.empty() && !valid_account(account)) return Status::refused("invalid account name");
    const bool existed = sessions_.count(session) > 0;
    const SessionUsageRecord before = existed ? sessions_[session] : SessionUsageRecord{};
    SessionUsageRecord& r = session_for(session, account);
    set_context(r, u);
    if (u.input || u.output || u.cache_read || u.cache_write) {
        if (auto v = token(u.input)) r.input_tokens = *v;
        if (auto v = token(u.output)) r.output_tokens = *v;
        if (auto v = token(u.cache_read)) r.cache_read_tokens = *v;
        if (auto v = token(u.cache_write)) r.cache_write_tokens = *v;
        r.has_tokens = true;
        r.saw_session_tokens = true;
    }
    if (valid_cost(cost_usd)) r.cost_usd = cost_usd;
    settle_session(session, existed, before);
    return Status::ok();
}

Status UsageBook::session_context(const std::string& session, const std::string& account, const proto::Usage& u,
                                  std::optional<double> cost_usd) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    if (!account.empty() && !valid_account(account)) return Status::refused("invalid account name");
    const bool existed = sessions_.count(session) > 0;
    const SessionUsageRecord before = existed ? sessions_[session] : SessionUsageRecord{};
    SessionUsageRecord& r = session_for(session, account);
    set_context(r, u);
    if (valid_cost(cost_usd)) r.cost_usd = cost_usd;
    settle_session(session, existed, before);
    return Status::ok();
}

Status UsageBook::session_add(const std::string& session, const std::string& account, const proto::Usage& u) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    if (!account.empty() && !valid_account(account)) return Status::refused("invalid account name");
    const bool existed = sessions_.count(session) > 0;
    const SessionUsageRecord before = existed ? sessions_[session] : SessionUsageRecord{};
    SessionUsageRecord& r = session_for(session, account);
    set_context(r, u);
    if (!r.saw_session_tokens) (void)add_counts(r, u);
    settle_session(session, existed, before);
    return Status::ok();
}

Status UsageBook::session_live(const std::string& session, const std::string& account, const proto::Usage& u) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    if (!account.empty() && !valid_account(account)) return Status::refused("invalid account name");
    Live& l = live_[session];
    if (auto v = token(u.input)) { l.input = add_sat(l.input, *v); l.any = true; }
    if (auto v = token(u.output)) { l.output = add_sat(l.output, *v); l.any = true; }
    if (auto v = token(u.cache_read)) { l.cache_read = add_sat(l.cache_read, *v); l.any = true; }
    if (auto v = token(u.cache_write)) { l.cache_write = add_sat(l.cache_write, *v); l.any = true; }
    return Status::ok();
}

Status UsageBook::turn_done(const std::string& session, const std::string& account,
                            const std::optional<proto::Usage>& u, std::optional<double> cost_usd) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    if (!account.empty() && !valid_account(account)) return Status::refused("invalid account name");
    std::optional<proto::Usage> counts = u;
    if (auto lit = live_.find(session); lit != live_.end()) {
        // v1 commit_live_tokens / finalize_live_tokens: the turn's summary replaces its live counts, or they stand.
        // A summary with no token in it (Grok's _meta with totalTokens and no usage: v1 acp_usage(None,
        // replace_live=True)) is no summary: the live counts stand, with its context.
        const bool summary = counts.has_value() && (counts->input || counts->output || counts->cache_read ||
                                                    counts->cache_write);
        if (!summary && lit->second.any) {
            proto::Usage l = counts.value_or(proto::Usage{});
            l.input = lit->second.input;
            l.output = lit->second.output;
            l.cache_read = lit->second.cache_read;
            l.cache_write = lit->second.cache_write;
            counts = l;
        }
        live_.erase(lit);
    }
    if (!counts.has_value() && !valid_cost(cost_usd)) return Status::ok();
    const bool existed = sessions_.count(session) > 0;
    const SessionUsageRecord before = existed ? sessions_[session] : SessionUsageRecord{};
    SessionUsageRecord& r = session_for(session, account);
    if (valid_cost(cost_usd)) r.cost_usd = cost_usd;
    if (counts.has_value()) {
        set_context(r, *counts);
        if (!r.saw_session_tokens) (void)add_counts(r, *counts);
    }
    settle_session(session, existed, before);
    return Status::ok();
}

Status UsageBook::session_cleared(const std::string& session) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    live_.erase(session);
    auto it = sessions_.find(session);
    if (it != sessions_.end()) {
        auto ait = by_account_.find(it->second.account);
        if (ait != by_account_.end()) {
            ait->second.erase(session);
            if (ait->second.empty()) by_account_.erase(ait);
        }
        sessions_.erase(it);
    }
    if (stored_sessions_.count(session) > 0) dirty_sessions_.insert(session);
    return Status::ok();
}

Status UsageBook::keep_sessions(const std::set<std::string>& sessions) {
    std::vector<std::string> gone;
    for (const auto& [id, _] : sessions_) {
        if (sessions.count(id) == 0) gone.push_back(id);
    }
    for (const auto& id : stored_sessions_) {
        if (sessions.count(id) == 0 && sessions_.count(id) == 0) gone.push_back(id);
    }
    for (const auto& id : gone) {
        if (valid_session(id)) {
            (void)session_cleared(id);
        } else {
            dirty_sessions_.insert(id); // a record that cannot be read: erased at the next flush
        }
    }
    return Status::ok();
}

std::optional<SessionUsageRecord> UsageBook::session(const std::string& session) const {
    auto it = sessions_.find(session);
    if (it == sessions_.end()) return std::nullopt;
    return it->second;
}

AccountTokens UsageBook::account_tokens(const std::string& account) const {
    AccountTokens out;
    auto ait = by_account_.find(account);
    if (ait == by_account_.end()) return out;
    for (const auto& id : ait->second) {
        auto it = sessions_.find(id);
        if (it == sessions_.end()) continue;
        const SessionUsageRecord& r = it->second;
        ++out.sessions;
        out.input_tokens = add_sat(out.input_tokens, r.input_tokens);
        out.output_tokens = add_sat(out.output_tokens, r.output_tokens);
        out.cache_read_tokens = add_sat(out.cache_read_tokens, r.cache_read_tokens);
        out.cache_write_tokens = add_sat(out.cache_write_tokens, r.cache_write_tokens);
        out.has_tokens = out.has_tokens || r.has_tokens;
        if (r.cost_usd) out.cost_usd = out.cost_usd.value_or(0.0) + *r.cost_usd;
    }
    return out;
}

void feed_usage(UsageBook& book, Harness harness, const std::string& session, const std::string& account,
                bool subscription, const proto::DriverMessage& msg, std::uint64_t now_ms) {
    const auto quota = [&](const proto::Quota& q) {
        if (account.empty()) return;
        (void)book.report_quota(account, subscription, q.minutes, q.used_percent, q.model, now_ms);
        if (q.has_fallback_credits) (void)book.set_fallback(account, subscription, true);
    };
    const bool acp_or_muse = harness == Harness::Grok || harness == Harness::Antigravity || harness == Harness::Muse;
    if (const auto* q = std::get_if<proto::Quota>(&msg)) {
        quota(*q);
    } else if (const auto* u = std::get_if<proto::Usage>(&msg)) {
        switch (harness) {
            case Harness::Grok: (void)book.session_live(session, account, *u); break;
            case Harness::Antigravity:
            case Harness::Muse:
            case Harness::Codex: (void)book.session_add(session, account, *u); break;
            case Harness::Claude:
            case Harness::Mock: (void)book.session_totals(session, account, *u, std::nullopt); break;
        }
    } else if (const auto* mu = std::get_if<proto::MeterUpdate>(&msg)) {
        proto::Usage meter = mu->usage.value_or(proto::Usage{});
        if (mu->context_used) meter.context_used = mu->context_used;
        if (mu->context_window) meter.context_window = mu->context_window;
        if (mu->usage || mu->context_used || mu->context_window || mu->cost_usd) {
            if (acp_or_muse) {
                (void)book.session_context(session, account, meter, mu->cost_usd);
            } else {
                (void)book.session_totals(session, account, meter, mu->cost_usd);
            }
        }
        for (const auto& limit : mu->quota) quota(limit);
    } else if (const auto* dn = std::get_if<proto::Done>(&msg)) {
        (void)book.turn_done(session, account, dn->usage, dn->session_cost_usd);
    }
}

bool usage_has_fallback(const AccountUsage* usage, Harness harness) {
    return harness == Harness::Antigravity || (usage != nullptr && usage->fallback_credits);
}

std::optional<unsigned> usage_least_left(const AccountUsage& usage, std::string_view model, Harness harness) {
    const bool fallback = usage_has_fallback(&usage, harness);
    std::optional<unsigned> least;
    for (const auto& w : usage.windows) {
        if (w.minutes == UsageBook::kLimitMinutes) {
            if (!fallback) least = 0u;
            continue;
        }
        if (!w.model.empty() && (model.empty() || !contains_insensitive(model, w.model))) continue;
        if (fallback) continue;
        const unsigned left = 100u - std::min(w.used_percent, 100u);
        least = std::min(least.value_or(100u), left);
    }
    return least;
}

std::optional<UsageWindow> usage_zero_window(const AccountUsage& usage, std::string_view model, Harness harness) {
    if (usage_has_fallback(&usage, harness)) return std::nullopt;
    for (const auto& w : usage.windows) {
        if (w.used_percent < 100) continue;
        if (!w.model.empty() && (model.empty() || !contains_insensitive(model, w.model))) continue;
        return w;
    }
    return std::nullopt;
}

} // namespace nexus::app::drivers
