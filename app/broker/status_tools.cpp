// nexus application, layer A7: nexus_version and 4-line nexus_health + SessionMeter formatting.
#include "app/broker/status_tools.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace nexus::app::broker {
namespace {

std::string quota_text(int minutes, const std::string& model, double used_percent) {
    const std::string span = (minutes % 1440 == 0) ? (std::to_string(minutes / 1440) + "d")
                             : ((minutes % 60 == 0) ? (std::to_string(minutes / 60) + "h") : (std::to_string(minutes) + "m"));
    int pct = 0;
    if (!std::isfinite(used_percent)) {
        pct = (!std::isnan(used_percent) && used_percent > 0.0) ? 100 : 0;
    } else {
        const double clamped = std::max(0.0, std::min(100.0, std::floor(used_percent + 0.5)));
        pct = static_cast<int>(clamped);
    }
    return (model.empty() ? span : (span + " " + model)) + " " + std::to_string(100 - pct) + "% left";
}

std::string meter_line(const SessionMeterSnapshot& m) {
    std::vector<std::string> parts;
    const bool has_used = m.context_used >= 0, has_win = m.context_window > 0;
    if (has_used && has_win) {
        const std::uint64_t u_used = static_cast<std::uint64_t>(m.context_used);
        const std::uint64_t u_win = static_cast<std::uint64_t>(m.context_window);
        const std::uint64_t q = u_used / u_win;
        const std::uint64_t r = u_used % u_win;
        std::uint64_t frac_pct = 0;
        if (u_win <= (std::numeric_limits<std::uint64_t>::max() - u_win / 2u) / 100u) {
            frac_pct = (r * 100u + u_win / 2u) / u_win;
        } else {
            const long double ld = (static_cast<long double>(r) * 100.0L + static_cast<long double>(u_win) * 0.5L) /
                                   static_cast<long double>(u_win);
            frac_pct = static_cast<std::uint64_t>(std::max(0.0L, std::min(100.0L, std::floor(ld))));
        }
        const std::uint64_t pct = (q <= (std::numeric_limits<std::uint64_t>::max() - frac_pct) / 100u)
                                      ? (q * 100u + frac_pct)
                                      : std::numeric_limits<std::uint64_t>::max();
        parts.push_back("context " + format_tokens(static_cast<std::uint64_t>(m.context_used)) + "/" +
                        format_tokens(static_cast<std::uint64_t>(m.context_window)) + " (" + std::to_string(pct) + "%)");
    } else if (has_used) {
        parts.push_back("context " + format_tokens(static_cast<std::uint64_t>(m.context_used)));
    } else if (has_win) {
        parts.push_back("context window " + format_tokens(static_cast<std::uint64_t>(m.context_window)));
    }
    if (m.has_tokens) {
        const std::uint64_t cached =
            (m.cached_read > std::numeric_limits<std::uint64_t>::max() - m.cached_write)
                ? std::numeric_limits<std::uint64_t>::max()
                : (m.cached_read + m.cached_write);
        std::string tok = "tokens " + format_tokens(m.tokens_in) + " in";
        if (cached > 0) tok += " (" + format_tokens(cached) + " cached)";
        parts.push_back(tok + ", " + format_tokens(m.tokens_out) + " out");
    }
    if (std::isfinite(m.cost_usd) && m.cost_usd >= 0.0) parts.push_back("cost " + format_cost(m.cost_usd));
    if (!m.quota.empty()) {
        auto rows = m.quota;
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
            return a.minutes != b.minutes ? a.minutes < b.minutes : a.model < b.model;
        });
        std::string q = "quota ";
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (i > 0) q += ", ";
            q += quota_text(rows[i].minutes, rows[i].model, rows[i].used_percent);
        }
        parts.push_back(std::move(q));
    }
    if (parts.empty()) return "Meter: no usage reported yet.";
    std::string line = "Meter: ";
    for (std::size_t i = 0; i < parts.size(); ++i) { if (i > 0) line += "; "; line += parts[i]; }
    return line + ".";
}

}  // namespace

std::string format_tokens(std::uint64_t n) {
    if (n < 1000) return std::to_string(n);
    const std::uint64_t tenths = (n >= 999950) ? ((n + 50000) / 100000) : ((n + 50) / 100);
    const char unit = (n >= 999950) ? 'M' : 'k';
    return (tenths % 10 == 0) ? (std::to_string(tenths / 10) + unit)
                              : (std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + unit);
}

std::string format_cost(double usd) {
    if (!std::isfinite(usd)) return (!std::isnan(usd) && usd > 0.0) ? "$inf" : "$0.00";
    if (usd <= 0.0) return "$0.00";
    if (usd >= 1e15) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "$%.2e", usd);
        return buf;
    }
    if (usd >= 0.01) {
        const long long cents = static_cast<long long>(std::floor(usd * 100.0 + 0.5));
        char buf[32];
        std::snprintf(buf, sizeof buf, "$%lld.%02lld", cents / 100, cents % 100);
        return buf;
    }
    const long long ten_k = static_cast<long long>(std::floor(usd * 10000.0 + 0.5));
    if (ten_k == 0) return "<$0.0001";
    char buf[32];
    std::snprintf(buf, sizeof buf, "$%lld.%04lld", ten_k / 10000, ten_k % 10000);
    std::string raw(buf);
    while (raw.size() > 4 && raw.back() == '0') raw.pop_back();
    return raw;
}

std::string format_health_report(const HealthSnapshot& snap) {
    std::string tools = "Tools: up (this call came over them).";
    if (!snap.drop_causes.empty()) {
        const std::size_t n = snap.drop_causes.size();
        tools += " They dropped and came back " + std::to_string(n) + (n == 1 ? " time" : " times") +
                 " on this host; the last cause: " + snap.drop_causes.back() + ".";
    }
    std::string bus = "Bus: none for this AI.";
    if (snap.bus_status == "delivering") {
        bus = "Bus: delivering; " + std::to_string(snap.bus_waiting) + " message" + (snap.bus_waiting == 1 ? "" : "s") +
              " waiting for this turn" + (snap.bus_detail.empty() ? "" : " (" + snap.bus_detail + ")") + ".";
    } else if (snap.bus_status == "error") bus = "Bus: not answering: " + snap.bus_detail + ".";
    else if (snap.bus_status == "native") bus = "Bus: nexus_bus_send is yours; delivery is not checked here.";
    else if (snap.bus_status == "sender") bus = "Bus: you send over the message bus (nexus_bus_send); delivery is not checked here.";

    return tools + "\n" + bus + "\nSub-agents: " + std::to_string(snap.subagents_active) + " active of " +
           std::to_string(snap.subagents_limit) + " limit.\n" + meter_line(snap.meter);
}

BrokerInfraResult handle_version(const CallerContext& caller) {
    const auto& v = caller.versions;
    return BrokerInfraResult{true, false,
                             "nexus core " + std::to_string(v.core_major) + "." + std::to_string(v.core_minor) +
                                 " (schema " + std::to_string(v.schema_build) + "); application " + v.app_version +
                                 "; client " + v.client_version,
                             "version.read", "", "version", caller.access_domain(), {}};
}

BrokerInfraResult handle_health(const CallerContext& caller) {
    return BrokerInfraResult{true, false, format_health_report(caller.health), "health.read", "", "health",
                             caller.access_domain(), {}};
}

}  // namespace nexus::app::broker
