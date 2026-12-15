#include "meter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>

namespace nexus::app::drivers {

namespace {

bool contains_insensitive(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(hay[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

std::string span_label(unsigned minutes) {
    if (minutes % 1440u == 0) return std::to_string(minutes / 1440u) + "d";
    if (minutes % 60u == 0) return std::to_string(minutes / 60u) + "h";
    return std::to_string(minutes) + "m";
}

std::string strip_trailing_dots(std::string_view s) {
    while (!s.empty() && s.back() == '.') s.remove_suffix(1);
    return std::string(s);
}

} // namespace

std::string fmt_tokens(std::uint64_t n) {
    if (n < 1000u) return std::to_string(n);
    std::uint64_t tenths = 0;
    char unit = 'k';
    if (n >= 999950u) {
        tenths = (n / 100000u) + ((n % 100000u) >= 50000u ? 1u : 0u);
        unit = 'M';
    } else {
        tenths = (n + 50u) / 100u;
        unit = 'k';
    }
    const std::uint64_t whole = tenths / 10u;
    const std::uint64_t frac = tenths % 10u;
    if (frac == 0) return std::to_string(whole) + unit;
    return std::to_string(whole) + "." + std::to_string(frac) + unit;
}

std::string fmt_cost(double usd) {
    if (!std::isfinite(usd) || usd < 0.0) return "$0.00";
    if (usd == 0.0) return "$0.00";
    if (usd > 1e14) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "$%.6g", usd);
        return buf;
    }
    if (usd >= 0.01) {
        const auto cents = static_cast<std::uint64_t>(std::floor(usd * 100.0 + 0.5));
        char buf[32];
        std::snprintf(buf, sizeof(buf), "$%llu.%02llu",
                      static_cast<unsigned long long>(cents / 100u),
                      static_cast<unsigned long long>(cents % 100u));
        return buf;
    }
    const auto ten_k = static_cast<std::uint64_t>(std::floor(usd * 10000.0 + 0.5));
    if (ten_k == 0) return "<$0.0001";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llu.%04llu",
                  static_cast<unsigned long long>(ten_k / 10000u),
                  static_cast<unsigned long long>(ten_k % 10000u));
    std::string raw(buf);
    const std::size_t min_len = raw.find('.') + 3;
    while (raw.size() > min_len && raw.back() == '0') raw.pop_back();
    return "$" + raw;
}

int clamp_used_percent(double used_percent) noexcept {
    if (!std::isfinite(used_percent) || used_percent <= 0.0) return 0;
    if (used_percent >= 100.0) return 100;
    return static_cast<int>(std::floor(used_percent + 0.5));
}

std::string quota_text(unsigned minutes, std::string_view model, double used_percent) {
    const std::string span = span_label(minutes);
    const int pct = clamp_used_percent(used_percent);
    std::string label = model.empty() ? span : (span + " " + std::string(model));
    return label + " " + std::to_string(100 - pct) + "% left";
}

std::string meter_line(const std::optional<SessionMeter>& meter) {
    if (!meter.has_value()) return "Meter: no usage reported yet.";
    std::vector<std::string> parts;
    const bool has_used = meter->context_used.has_value();
    const bool has_window = meter->context_window.has_value() && *meter->context_window > 0;
    if (has_used && has_window) {
        const std::uint64_t used = *meter->context_used;
        const std::uint64_t win = *meter->context_window;
        const std::uint64_t whole = used / win;
        const std::uint64_t rem = used % win;
        const std::uint64_t rem_pct = static_cast<std::uint64_t>(
            std::floor(static_cast<long double>(rem) * 100.0L / static_cast<long double>(win) + 0.5L));
        const std::uint64_t pct =
            (whole > (std::numeric_limits<std::uint64_t>::max() - rem_pct) / 100u)
                ? std::numeric_limits<std::uint64_t>::max()
                : (whole * 100u + rem_pct);
        parts.push_back("context " + fmt_tokens(used) + "/" + fmt_tokens(win) + " (" + std::to_string(pct) + "%)");
    } else if (has_used) {
        parts.push_back("context " + fmt_tokens(*meter->context_used));
    } else if (has_window) {
        parts.push_back("context window " + fmt_tokens(*meter->context_window));
    }

    if (meter->tokens.has_value()) {
        const auto& t = *meter->tokens;
        const std::uint64_t cr = t.cached_read.value_or(0);
        const std::uint64_t cw = t.cached_write.value_or(0);
        const std::uint64_t cached =
            (cr > std::numeric_limits<std::uint64_t>::max() - cw)
                ? std::numeric_limits<std::uint64_t>::max()
                : (cr + cw);
        if (cached > 0) {
            parts.push_back("tokens " + fmt_tokens(t.input) + " in (" + fmt_tokens(cached) + " cached), " +
                            fmt_tokens(t.output) + " out");
        } else {
            parts.push_back("tokens " + fmt_tokens(t.input) + " in, " + fmt_tokens(t.output) + " out");
        }
    }

    if (meter->cost_usd.has_value() && std::isfinite(*meter->cost_usd) && *meter->cost_usd >= 0.0) {
        parts.push_back("cost " + fmt_cost(*meter->cost_usd));
    }

    std::vector<MeterQuota> rows;
    for (const auto& q : meter->quota) {
        if (q.minutes >= 1 && std::isfinite(q.used_percent) && q.used_percent >= 0.0) {
            rows.push_back(q);
        }
    }
    if (!rows.empty()) {
        std::sort(rows.begin(), rows.end(), [](const MeterQuota& a, const MeterQuota& b) {
            return a.minutes != b.minutes ? a.minutes < b.minutes : a.model < b.model;
        });
        std::string qs = "quota ";
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (i > 0) qs += ", ";
            qs += quota_text(rows[i].minutes, rows[i].model, rows[i].used_percent);
        }
        parts.push_back(std::move(qs));
    }

    if (parts.empty()) return "Meter: no usage reported yet.";
    std::string out = "Meter: ";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += "; ";
        out += parts[i];
    }
    out.push_back('.');
    return out;
}

std::string bus_line(const HealthBusStatus& bus) {
    switch (bus.kind) {
        case HealthBusStatus::Kind::Query: {
            const std::size_t nl = bus.text.find('\n');
            const std::string_view first = std::string_view(bus.text).substr(0, nl);
            if (bus.error) return "Bus: not answering: " + strip_trailing_dots(first) + ".";
            std::string_view rest = first;
            if (rest.rfind("Waiting ", 0) == 0) rest.remove_prefix(8);
            const std::size_t paren = rest.find(" (");
            const std::string_view count = rest.substr(0, paren);
            const std::string_view where = (paren == std::string_view::npos) ? std::string_view() : rest.substr(paren);
            return "Bus: delivering; " + std::string(count) + " message" + (count == "1" ? "" : "s") +
                   " waiting for this turn" + std::string(where) + ".";
        }
        case HealthBusStatus::Kind::Native:
            return "Bus: nexus_bus_send is yours; delivery is not checked here (this nexus server answers no bus query: update it).";
        case HealthBusStatus::Kind::Sender:
            return "Bus: you send over the message bus (nexus_bus_send); delivery is not checked here.";
        case HealthBusStatus::Kind::None:
            return "Bus: none for this AI.";
    }
    return "Bus: none for this AI.";
}

std::string health_text(const std::vector<std::pair<std::string, std::string>>& drops, const HealthBusStatus& bus,
                        std::string_view capacity, const std::optional<SessionMeter>& meter) {
    std::string tools = "Tools: up (this call came over them).";
    if (!drops.empty()) {
        tools += " They dropped and came back " + std::to_string(drops.size()) + " time" +
                 (drops.size() == 1 ? "" : "s") + " on this host; the last cause: " + drops.back().first + ".";
    }
    return tools + "\n" + bus_line(bus) + "\n" + std::string(capacity) + "\n" + meter_line(meter);
}

bool account_has_fallback_credits(Harness harness, bool account_has_fallback) {
    return harness == Harness::Antigravity || account_has_fallback;
}

std::string format_usage_report(Harness harness, const std::optional<SessionMeter>& meter, bool account_has_fallback,
                                bool active) {
    if (!active) return "**Usage**\nNo subscription bound";
    std::vector<std::string> lines = {"**Usage**"};
    std::vector<MeterQuota> rows;
    if (meter.has_value()) {
        for (const auto& q : meter->quota) {
            if (std::isfinite(q.used_percent) && q.used_percent >= 0.0) {
                rows.push_back(q);
            }
        }
    }
    std::sort(rows.begin(), rows.end(), [](const MeterQuota& a, const MeterQuota& b) {
        if (a.model != b.model) return a.model < b.model;
        return a.minutes < b.minutes;
    });
    bool any_exhausted = false;
    for (const auto& q : rows) {
        const int pct_used = clamp_used_percent(q.used_percent);
        if (pct_used >= 100) any_exhausted = true;
        std::string label = q.model;
        if (label.empty()) {
            if (q.minutes == 300) label = "5-hour";
            else if (q.minutes == 10080) label = "Weekly";
            else if (q.minutes == 43200) label = "Monthly";
            else if (q.minutes == 0) label = "Included";
            else label = span_label(q.minutes);
        }
        lines.push_back(label + " " + std::to_string(100 - pct_used) + "% left");
    }
    if (any_exhausted && account_has_fallback_credits(harness, account_has_fallback)) {
        lines.push_back(harness == Harness::Antigravity ? "Using G1 credits" : "Using API Rate");
    }
    if (meter.has_value()) {
        const std::string ml = meter_line(meter);
        if (ml != "Meter: no usage reported yet.") {
            lines.push_back(ml);
        }
    }
    if (lines.size() == 1) {
        lines.push_back("No usage reported yet.");
    }
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

std::string zero_quota_window(Harness harness, bool account_has_fallback, const std::vector<MeterQuota>& quota,
                              std::string_view model) {
    if (account_has_fallback_credits(harness, account_has_fallback)) return {};
    std::vector<MeterQuota> rows = quota;
    std::sort(rows.begin(), rows.end(), [](const MeterQuota& a, const MeterQuota& b) {
        return a.minutes != b.minutes ? a.minutes < b.minutes : a.model < b.model;
    });
    for (const auto& q : rows) {
        if (q.used_percent < 100.0) continue;
        if (!q.model.empty() && (model.empty() || !contains_insensitive(model, q.model))) continue;
        return quota_text(q.minutes, q.model, q.used_percent);
    }
    return {};
}

} // namespace nexus::app::drivers
