// nexus application, layer A7: nexus_version and 4-line nexus_health + SessionMeter formatting.
#include "app/broker/status_tools.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nexus::app::broker {
namespace {

std::string quota_text(int minutes, const std::string& model, double used_percent) {
    std::string span;
    if (minutes % 1440 == 0) span = std::to_string(minutes / 1440) + "d";
    else if (minutes % 60 == 0) span = std::to_string(minutes / 60) + "h";
    else span = std::to_string(minutes) + "m";
    const int pct = std::max(0, std::min(100, static_cast<int>(std::floor(used_percent + 0.5))));
    const std::string label = model.empty() ? span : (span + " " + model);
    return label + " " + std::to_string(100 - pct) + "% left";
}

std::string meter_line(const SessionMeterSnapshot& m) {
    std::vector<std::string> parts;
    const bool has_used = m.context_used >= 0;
    const bool has_win = m.context_window > 0;
    if (has_used && has_win) {
        const std::int64_t pct = (m.context_used * 100 + m.context_window / 2) / m.context_window;
        parts.push_back("context " + format_tokens(static_cast<std::uint64_t>(m.context_used)) + "/" +
                        format_tokens(static_cast<std::uint64_t>(m.context_window)) + " (" +
                        std::to_string(pct) + "%)");
    } else if (has_used) {
        parts.push_back("context " + format_tokens(static_cast<std::uint64_t>(m.context_used)));
    } else if (has_win) {
        parts.push_back("context window " + format_tokens(static_cast<std::uint64_t>(m.context_window)));
    }
    if (m.has_tokens) {
        const std::uint64_t cached = m.cached_read + m.cached_write;
        std::string tok = "tokens " + format_tokens(m.tokens_in) + " in";
        if (cached > 0) tok += " (" + format_tokens(cached) + " cached)";
        tok += ", " + format_tokens(m.tokens_out) + " out";
        parts.push_back(std::move(tok));
    }
    if (std::isfinite(m.cost_usd) && m.cost_usd >= 0.0) {
        parts.push_back("cost " + format_cost(m.cost_usd));
    }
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
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) line += "; ";
        line += parts[i];
    }
    line.push_back('.');
    return line;
}

}  // namespace

std::string format_tokens(std::uint64_t n) {
    if (n < 1000) return std::to_string(n);
    std::uint64_t tenths = 0;
    char unit = 'k';
    if (n >= 999950) {
        tenths = (n + 50000) / 100000;
        unit = 'M';
    } else {
        tenths = (n + 50) / 100;
        unit = 'k';
    }
    if (tenths % 10 == 0) return std::to_string(tenths / 10) + unit;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + unit;
}

std::string format_cost(double usd) {
    if (usd <= 0.0) return "$0.00";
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

    std::string bus;
    if (snap.bus_status == "delivering") {
        bus = "Bus: delivering; " + std::to_string(snap.bus_waiting) + " message" +
              (snap.bus_waiting == 1 ? "" : "s") + " waiting for this turn" +
              (snap.bus_detail.empty() ? "" : " (" + snap.bus_detail + ")") + ".";
    } else if (snap.bus_status == "error") {
        bus = "Bus: not answering: " + snap.bus_detail + ".";
    } else if (snap.bus_status == "native") {
        bus = "Bus: nexus_bus_send is yours; delivery is not checked here.";
    } else if (snap.bus_status == "sender") {
        bus = "Bus: you send over the message bus (nexus_bus_send); delivery is not checked here.";
    } else {
        bus = "Bus: none for this AI.";
    }

    const std::string sub = "Sub-agents: " + std::to_string(snap.subagents_active) + " active of " +
                            std::to_string(snap.subagents_limit) + " limit.";
    return tools + "\n" + bus + "\n" + sub + "\n" + meter_line(snap.meter);
}

BrokerInfraResult handle_version(const CallerContext& caller) {
    BrokerInfraResult r;
    r.ok = true;
    r.action = "version";
    r.capability = "version.read";
    r.domain = caller.access_domain();
    const auto& v = caller.versions;
    r.text = "nexus core " + std::to_string(v.core_major) + "." + std::to_string(v.core_minor) +
             " (schema " + std::to_string(v.schema_build) + "); application " + v.app_version +
             "; client " + v.client_version;
    return r;
}

BrokerInfraResult handle_health(const CallerContext& caller) {
    BrokerInfraResult r;
    r.ok = true;
    r.action = "health";
    r.capability = "health.read";
    r.domain = caller.access_domain();
    r.text = format_health_report(caller.health);
    return r;
}

}  // namespace nexus::app::broker
