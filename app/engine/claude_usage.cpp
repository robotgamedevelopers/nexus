// A Claude account's usage, looked up for a person (claude_usage.h).
#include "app/engine/claude_usage.h"

#include "app/drivers/json.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace nexus::app::engine {
namespace {

using drivers::JsonValue;

constexpr std::size_t kMaxAnswer = 65536;           // v1 BOUND
constexpr double kMaxInstant = 9007199254740992.0;  // 2^53

int percent(const JsonValue* value) {
    const auto n = value != nullptr ? value->as_double() : std::nullopt;
    return value != nullptr && value->is_number() && n && *n >= 0 && *n <= 100 ? static_cast<int>(std::ceil(*n)) : -1;
}

std::uint64_t instant(const JsonValue* value) {
    if (value == nullptr) return 0;
    if (const std::string* text = value->as_string()) return claude_reset_instant(*text);
    const auto n = value->is_number() ? value->as_double() : std::nullopt;
    return n && *n > 0 && *n <= kMaxInstant ? static_cast<std::uint64_t>(std::ceil(*n)) : 0;
}

bool is_fable(std::string_view name) {
    constexpr std::string_view kFable = "fable";
    return std::equal(name.begin(), name.end(), kFable.begin(), kFable.end(),
                      [](char a, char b) { return (a >= 'A' && a <= 'Z' ? static_cast<char>(a + ('a' - 'A')) : a) == b; });
}

// The digits of a date, one after another.
class Digits {
public:
    explicit Digits(std::string_view text) : text_(text) {}
    int number(std::size_t digits) {
        int value = 0;
        for (std::size_t i = 0; i < digits; ++i, ++at_) {
            if (at_ >= text_.size() || text_[at_] < '0' || text_[at_] > '9') {
                bad_ = true;
                return 0;
            }
            value = value * 10 + (text_[at_] - '0');
        }
        return value;
    }
    void take(std::string_view one_of) {
        if (at_ >= text_.size() || one_of.find(text_[at_]) == std::string_view::npos) bad_ = true;
        ++at_;
    }
    char peek() const { return at_ < text_.size() ? text_[at_] : '\0'; }
    void skip() { ++at_; }
    bool good() const { return !bad_; }
    bool done() const { return at_ == text_.size(); }

private:
    std::string_view text_;
    std::size_t at_ = 0;
    bool bad_ = false;
};

class TokenLease final : public outbound::SecretSource {
public:
    explicit TokenLease(const vault::SecretBytes& token) : token_(token) {}
    bool lease(std::string_view, std::string_view, vault::SecretBytes& out, std::string&) override {
        out = token_;
        return true;
    }

private:
    const vault::SecretBytes& token_;
};

class SystemUsageEndpoint final : public UsageEndpoint {
public:
    SystemUsageEndpoint() : backend_(outbound::make_system_tls_backend(why_)) {}
    Answer usage(const vault::SecretBytes& access_token, const std::atomic<bool>& cancel) override {
        if (!backend_) return {0, {}, why_};
        HttpsUsageEndpoint endpoint(*backend_, [] {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now().time_since_epoch())
                                                  .count());
        });
        return endpoint.usage(access_token, cancel);
    }

private:
    std::string why_;
    std::unique_ptr<outbound::TlsBackend> backend_;
};

}  // namespace

std::uint64_t claude_reset_instant(std::string_view iso) {
    if (iso.empty() || iso.size() > 64) return 0;
    Digits d(iso);
    const int year = d.number(4);
    d.take("-");
    const int month = d.number(2);
    d.take("-");
    const int day = d.number(2);
    d.take("Tt ");
    const int hour = d.number(2);
    d.take(":");
    const int minute = d.number(2);
    d.take(":");
    const int second = d.number(2);
    bool fraction = false;
    if (d.good() && d.peek() == '.') {
        d.skip();
        fraction = d.number(1) != 0;
        while (d.peek() >= '0' && d.peek() <= '9') fraction = d.number(1) != 0 || fraction;
    }
    int offset = 0;  // seconds; no zone is UTC, as v1 reads it
    if (d.good() && (d.peek() == 'Z' || d.peek() == 'z')) {
        d.skip();
    } else if (d.good() && (d.peek() == '+' || d.peek() == '-')) {
        const int sign = d.peek() == '-' ? -1 : 1;
        d.skip();
        const int hours = d.number(2);
        if (d.peek() == ':') d.skip();
        offset = sign * (hours * 3600 + d.number(2) * 60);
    }
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (!d.good() || !d.done() || month < 1 || month > 12 || day < 1 || day > kDays[month - 1] + (month == 2 && leap ? 1 : 0) ||
        year < 1 || hour > 23 || minute > 59 || second > 59) {
        return 0;
    }
    // Days since 1970-01-01 (Howard Hinnant's days_from_civil).
    const std::int64_t y = month <= 2 ? year - 1 : year;
    const std::int64_t era = y / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const std::int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    const std::int64_t at = days * 86400 + hour * 3600 + minute * 60 + second - offset + (fraction ? 1 : 0);
    return at > 0 ? static_cast<std::uint64_t>(at) : 0;
}

// v1 usage_reading and included_windows.
std::optional<ClaudeUsageReading> read_claude_usage(std::string_view body) {
    JsonValue doc;
    if (!drivers::parse_json(body, doc, kMaxAnswer).is_ok() || !doc.is_object()) return std::nullopt;
    const auto window = [&](std::string_view name) {
        const JsonValue* w = doc.get(name);
        return w != nullptr && w->is_object() ? w : nullptr;
    };
    const auto used = [&](std::string_view name) {
        const JsonValue* w = window(name);
        return w != nullptr ? percent(w->get("utilization")) : -1;
    };
    ClaudeUsageReading out{used("seven_day"), used("seven_day_fable"), used("five_hour"), 0};
    const JsonValue* limits = doc.get("limits");
    const JsonValue::Array none;
    const JsonValue::Array& items = limits != nullptr && limits->as_array() != nullptr ? *limits->as_array() : none;
    for (const JsonValue& item : items) {
        const int value = item.is_object() ? percent(item.get("percent")) : -1;
        if (value < 0) continue;
        const std::string kind = item.get_str("kind").value_or("");
        if (kind == "weekly_all") {
            out.weekly = value;
        } else if (kind == "weekly_scoped") {
            const JsonValue* scope = item.get("scope");
            const JsonValue* model = scope != nullptr && scope->is_object() ? scope->get("model") : nullptr;
            if (model != nullptr && model->is_object() && is_fable(model->get_str("display_name").value_or("")))
                out.fable = value;
        }
    }
    const auto back = [&](int value, const JsonValue* at) {
        if (value >= 100) out.reset_s = std::max(out.reset_s, instant(at));
    };
    if (const JsonValue* w = window("seven_day")) back(out.weekly, w->get("resets_at"));
    if (const JsonValue* w = window("five_hour")) back(out.short_window, w->get("resets_at"));
    for (const JsonValue& item : items) {
        if (item.is_object() && item.get_str("kind") == std::string("weekly_all")) back(out.weekly, item.get("resets_at"));
    }
    return out;
}

UsageEndpoint::Answer HttpsUsageEndpoint::usage(const vault::SecretBytes& access_token, const std::atomic<bool>& cancel) {
    TokenLease lease(access_token);
    outbound::HttpsClient client(backend_, &lease, clock_);
    outbound::HttpsCall call;
    call.url = url_;
    call.headers = {{"anthropic-beta", "oauth-2025-04-20"}, {"Accept", "application/json"}};
    outbound::Credential credential;
    credential.seat = "server";
    credential.name = "access-token";
    credential.prefix = "Bearer ";
    call.credential = std::move(credential);
    call.timeout_ms = kLookupMs;
    call.max_response_bytes = kMaxAnswer;
    outbound::HttpsAnswer got = client.call(call, cancel);
    if (got.outcome != outbound::Outcome::ok) return {0, {}, std::move(got.error)};
    return {got.status, std::move(got.body), {}};
}

std::shared_ptr<UsageEndpoint> make_system_usage_endpoint() { return std::make_shared<SystemUsageEndpoint>(); }

bool ClaudeUsageAsks::ask(const std::string& account, std::uint64_t now_ms) {
    Account& a = accounts_[account];
    if (a.at != At::rest) return false;
    if (!a.last_ms) return true;
    if (a.reset_ms != 0 && *a.last_ms < a.reset_ms && now_ms >= a.reset_ms) return true;  // its credits are back
    return now_ms < *a.last_ms || now_ms - *a.last_ms >= kEveryMs;
}

void ClaudeUsageAsks::renewing(const std::string& account) { accounts_[account].at = At::renewing; }

void ClaudeUsageAsks::sent(const std::string& account, std::uint64_t now_ms) {
    Account& a = accounts_[account];
    a.at = At::sent;
    a.last_ms = now_ms;
}

bool ClaudeUsageAsks::waits_for_renewal(const std::string& account) const {
    const auto it = accounts_.find(account);
    return it != accounts_.end() && it->second.at == At::renewing;
}

bool ClaudeUsageAsks::in_flight(const std::string& account) const {
    const auto it = accounts_.find(account);
    return it != accounts_.end() && it->second.at == At::sent;
}

bool ClaudeUsageAsks::on_its_way(const std::string& account) const {
    const auto it = accounts_.find(account);
    return it != accounts_.end() && it->second.at != At::rest;
}

void ClaudeUsageAsks::waits(const std::string& account, const std::string& session, std::uint64_t now_ms) {
    if (waiting(account, session) == 0) accounts_[account].waiting.emplace_back(session, now_ms);
}

std::size_t ClaudeUsageAsks::waiting(const std::string& account, const std::string& session) const {
    const auto it = accounts_.find(account);
    if (it == accounts_.end()) return 0;
    return static_cast<std::size_t>(std::count_if(it->second.waiting.begin(), it->second.waiting.end(),
                                                  [&](const auto& w) { return w.first == session; }));
}

std::vector<std::string> ClaudeUsageAsks::over(const std::string& account, std::optional<std::uint64_t> reset_s,
                                               const On& on) {
    Account& a = accounts_[account];
    a.at = At::rest;
    if (reset_s) a.reset_ms = *reset_s * 1000;
    std::vector<std::string> out;
    for (auto& [session, asked_ms] : std::exchange(a.waiting, {})) {
        const std::string now_on = on(session);
        if (now_on == account) out.push_back(std::move(session));
        else if (on_its_way(now_on)) waits(now_on, session, asked_ms);
    }
    return out;
}

std::vector<std::string> ClaudeUsageAsks::waited_out(std::uint64_t now_ms, const On& on) {
    std::vector<std::string> out;
    for (auto& [name, a] : accounts_) {
        std::vector<std::pair<std::string, std::uint64_t>> keep;
        for (auto& [session, asked_ms] : a.waiting) {
            if (now_ms >= asked_ms && now_ms - asked_ms < kAnswerMs) {
                keep.emplace_back(std::move(session), asked_ms);
            } else if (const std::string now_on = on(session); now_on == name || on_its_way(now_on)) {
                out.push_back(std::move(session));  // its time is up: what is known of the account it is on
            }
        }
        a.waiting = std::move(keep);
    }
    return out;
}

}  // namespace nexus::app::engine
