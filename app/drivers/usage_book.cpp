#include "usage_book.h"

#include "json.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <utility>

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

AccountUsage decode_account(const std::string& account, const JsonValue& doc) {
    AccountUsage out;
    out.account = account;
    out.fallback_credits = doc.get_bool("fallback").value_or(false);
    if (const JsonValue* ws = doc.get("windows"); ws && ws->is_array()) {
        for (const auto& w : *ws->as_array()) {
            if (!w.is_object()) continue;
            const auto minutes = w.get_u64("minutes");
            const auto used = w.get_u64("used");
            const std::string model = w.get_str("model").value_or("");
            if (!minutes || !used || *minutes > kMaxWindowMinutes || *used > kMaxUsedPercent || !valid_model(model)) {
                continue;
            }
            if (out.windows.size() >= UsageBook::kMaxWindows) break;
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
    return JsonValue(std::move(root)).dump();
}

AccountUsage load_account(const store::Store& st, const std::string& account) {
    if (auto rec = st.get(UsageBook::kAccountKind, account)) {
        if (auto doc = read_doc(*rec)) return decode_account(account, *doc);
    }
    AccountUsage out;
    out.account = account;
    return out;
}

// Writes the account's record, or erases it when nothing is known of the account.
Status save_account(store::Store& st, const AccountUsage& u) {
    const std::string kind(UsageBook::kAccountKind);
    if (u.windows.empty() && !u.fallback_credits) {
        return st.transact([&](store::Transaction& tx) {
            if (!tx.get(kind, u.account).has_value()) return Status::ok();
            return tx.erase(kind, u.account);
        });
    }
    const Bytes raw = to_bytes(encode_account(u));
    return st.transact([&](store::Transaction& tx) {
        return tx.put(kind, u.account, raw, store::SchemaVersion{1, 0, 1});
    });
}

// v1 Hub::reportQuota on a loaded account; true when it changed.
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
            w.used_percent = used;
            w.observed_ms = now_ms;
            return true;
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

std::optional<SessionUsageRecord> decode_session(const std::string& session, const JsonValue& doc) {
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

SessionUsageRecord load_session(const store::Store& st, const std::string& session, const std::string& account) {
    if (auto got = UsageBook::session(st, session)) {
        got->account = account.empty() ? got->account : account;
        return *got;
    }
    SessionUsageRecord r;
    r.session = session;
    r.account = account;
    return r;
}

Status save_session(store::Store& st, const SessionUsageRecord& r) {
    const Bytes raw = to_bytes(encode_session(r));
    return st.transact([&](store::Transaction& tx) {
        return tx.put(std::string(UsageBook::kSessionKind), r.session, raw, store::SchemaVersion{1, 0, 1});
    });
}

bool finite_cost(std::optional<double> c) {
    return c.has_value() && *c >= 0.0 && *c <= std::numeric_limits<double>::max();
}

std::uint64_t add_sat(std::uint64_t a, std::uint64_t b) {
    return b > std::numeric_limits<std::uint64_t>::max() - a ? std::numeric_limits<std::uint64_t>::max() : a + b;
}

} // namespace

Status UsageBook::report_quota(store::Store& st, const std::string& account, unsigned minutes,
                               unsigned used_percent, const std::string& model, std::uint64_t now_ms,
                               std::size_t max_windows) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    if (minutes > kMaxWindowMinutes || used_percent > kMaxUsedPercent || !valid_model(model)) {
        return Status::refused("invalid quota window");
    }
    AccountUsage u = load_account(st, account);
    if (!put_window(u, minutes, used_percent, model, now_ms, std::min(max_windows, kMaxWindows))) return Status::ok();
    return save_account(st, u);
}

Status UsageBook::limit_reached(store::Store& st, const std::string& account, std::uint64_t now_ms,
                                std::size_t max_windows) {
    return report_quota(st, account, kLimitMinutes, 100, "", now_ms, max_windows);
}

Status UsageBook::answered(store::Store& st, const std::string& account) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    AccountUsage u = load_account(st, account);
    if (!drop_window(u, kLimitMinutes, "")) return Status::ok();
    return save_account(st, u);
}

Status UsageBook::set_verified(store::Store& st, const std::string& account, int weekly, int fable,
                               int short_window, bool fallback_credits, std::uint64_t now_ms,
                               std::size_t max_windows) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    AccountUsage u = load_account(st, account);
    u.fallback_credits = fallback_credits;
    const std::size_t cap = std::min(max_windows, kMaxWindows);
    const auto window = [&](unsigned minutes, const std::string& model, int value) {
        if (value >= 0 && value <= 100) {
            (void)put_window(u, minutes, static_cast<unsigned>(value), model, now_ms, cap);
        } else {
            (void)drop_window(u, minutes, model);
        }
    };
    window(10080, "", weekly);
    window(10080, "Fable", fable);
    window(300, "", short_window);
    return save_account(st, u);
}

Status UsageBook::set_fallback(store::Store& st, const std::string& account, bool fallback_credits) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    AccountUsage u = load_account(st, account);
    if (u.fallback_credits == fallback_credits) return Status::ok();
    u.fallback_credits = fallback_credits;
    return save_account(st, u);
}

Status UsageBook::forget(store::Store& st, const std::string& account) {
    if (!valid_account(account)) return Status::refused("invalid account name");
    AccountUsage u;
    u.account = account;
    return save_account(st, u);
}

std::optional<AccountUsage> UsageBook::account(const store::Store& st, const std::string& account) {
    if (!valid_account(account)) return std::nullopt;
    auto rec = st.get(kAccountKind, account);
    if (!rec.has_value()) return std::nullopt;
    auto doc = read_doc(*rec);
    if (!doc.has_value()) return std::nullopt;
    return decode_account(account, *doc);
}

std::vector<AccountUsage> UsageBook::accounts(const store::Store& st) {
    std::vector<AccountUsage> out;
    for (const auto& r : st.list(std::string(kAccountKind))) {
        if (!valid_account(r.key)) continue;
        if (auto doc = read_doc(r)) out.push_back(decode_account(r.key, *doc));
    }
    return out;
}

Status UsageBook::session_usage(store::Store& st, const std::string& session, const std::string& account,
                                const proto::Usage& u, std::optional<double> cost_usd) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    if (!account.empty() && !valid_account(account)) return Status::refused("invalid account name");
    SessionUsageRecord r = load_session(st, session, account);
    if (u.context_used) r.context_used = u.context_used;
    if (u.context_window) r.context_window = u.context_window;
    if (u.input || u.output || u.cache_read || u.cache_write) {
        if (u.input) r.input_tokens = *u.input;
        if (u.output) r.output_tokens = *u.output;
        if (u.cache_read) r.cache_read_tokens = *u.cache_read;
        if (u.cache_write) r.cache_write_tokens = *u.cache_write;
        r.has_tokens = true;
        r.saw_session_tokens = true;
    }
    if (finite_cost(cost_usd)) r.cost_usd = cost_usd;
    return save_session(st, r);
}

Status UsageBook::turn_done(store::Store& st, const std::string& session, const std::string& account,
                            const std::optional<proto::Usage>& u, std::optional<double> cost_usd) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    if (!account.empty() && !valid_account(account)) return Status::refused("invalid account name");
    if (!u.has_value() && !finite_cost(cost_usd)) return Status::ok();
    SessionUsageRecord r = load_session(st, session, account);
    if (finite_cost(cost_usd)) r.cost_usd = cost_usd;
    if (u.has_value() && !r.saw_session_tokens) {
        r.input_tokens = add_sat(r.input_tokens, u->input.value_or(0));
        r.output_tokens = add_sat(r.output_tokens, u->output.value_or(0));
        r.cache_read_tokens = add_sat(r.cache_read_tokens, u->cache_read.value_or(0));
        r.cache_write_tokens = add_sat(r.cache_write_tokens, u->cache_write.value_or(0));
        r.has_tokens = true;
    }
    return save_session(st, r);
}

Status UsageBook::session_cleared(store::Store& st, const std::string& session) {
    if (!valid_session(session)) return Status::refused("invalid session id");
    const std::string kind(kSessionKind);
    return st.transact([&](store::Transaction& tx) {
        if (!tx.get(kind, session).has_value()) return Status::ok();
        return tx.erase(kind, session);
    });
}

std::optional<SessionUsageRecord> UsageBook::session(const store::Store& st, const std::string& session) {
    if (!valid_session(session)) return std::nullopt;
    auto rec = st.get(kSessionKind, session);
    if (!rec.has_value()) return std::nullopt;
    auto doc = read_doc(*rec);
    if (!doc.has_value()) return std::nullopt;
    return decode_session(session, *doc);
}

AccountTokens UsageBook::account_tokens(const store::Store& st, const std::string& account) {
    AccountTokens out;
    if (!valid_account(account)) return out;
    for (const auto& rec : st.list(std::string(kSessionKind))) {
        auto doc = read_doc(rec);
        if (!doc.has_value() || doc->get_str("account").value_or("") != account) continue;
        auto r = decode_session(rec.key, *doc);
        if (!r.has_value()) continue;
        ++out.sessions;
        out.input_tokens = add_sat(out.input_tokens, r->input_tokens);
        out.output_tokens = add_sat(out.output_tokens, r->output_tokens);
        out.cache_read_tokens = add_sat(out.cache_read_tokens, r->cache_read_tokens);
        out.cache_write_tokens = add_sat(out.cache_write_tokens, r->cache_write_tokens);
        out.has_tokens = out.has_tokens || r->has_tokens;
        if (r->cost_usd) out.cost_usd = out.cost_usd.value_or(0.0) + *r->cost_usd;
    }
    return out;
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
