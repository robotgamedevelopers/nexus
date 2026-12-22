// nexus application, layer A7: nexus_version and nexus_health, in v1's words (see status_tools.h).
#include "app/broker/status_tools.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <cstdio>

namespace nexus::app::broker {
namespace {

// At most this many holders are named; the rest are counted (v1 nexus_rpc/spawn_slots.py SHOWN).
constexpr std::size_t kShownHolders = 16;

std::string quota_text(int minutes, const std::string& model, double used_percent) {
    const std::string span = (minutes % 1440 == 0) ? (std::to_string(minutes / 1440) + "d")
                             : ((minutes % 60 == 0) ? (std::to_string(minutes / 60) + "h") : (std::to_string(minutes) + "m"));
    const int pct = std::max(0, std::min(100, static_cast<int>(std::floor(used_percent + 0.5))));
    return (model.empty() ? span : (span + " " + model)) + " " + std::to_string(100 - pct) + "% left";
}

std::string strip_trailing_dots(std::string s) {
    while (!s.empty() && s.back() == '.') s.pop_back();
    return s;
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
    if (!std::isfinite(usd) || usd <= 0.0) return "$0.00";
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
    const std::size_t min_len = raw.find('.') + 3;  // two places always kept ("$0.01", never "$0.0")
    while (raw.size() > min_len && raw.back() == '0') raw.pop_back();
    return raw;
}

std::string format_meter_line(const SessionMeterSnapshot& m) {
    std::vector<std::string> parts;
    const bool has_used = m.context_used >= 0, has_win = m.context_window > 0;
    if (has_used && has_win) {
        const std::int64_t pct = (m.context_used * 100 + m.context_window / 2) / m.context_window;
        parts.push_back("context " + format_tokens(static_cast<std::uint64_t>(m.context_used)) + "/" +
                        format_tokens(static_cast<std::uint64_t>(m.context_window)) + " (" + std::to_string(pct) + "%)");
    } else if (has_used) {
        parts.push_back("context " + format_tokens(static_cast<std::uint64_t>(m.context_used)));
    } else if (has_win) {
        parts.push_back("context window " + format_tokens(static_cast<std::uint64_t>(m.context_window)));
    }
    if (m.has_tokens) {
        const std::uint64_t cached = m.cached_read + m.cached_write;
        std::string tok = "tokens " + format_tokens(m.tokens_in) + " in";
        if (cached > 0) tok += " (" + format_tokens(cached) + " cached)";
        parts.push_back(tok + ", " + format_tokens(m.tokens_out) + " out");
    }
    if (std::isfinite(m.cost_usd) && m.cost_usd >= 0.0) parts.push_back("cost " + format_cost(m.cost_usd));
    // A row is shown only when it is whole: a span of a minute or more and a finite, non-negative use (v1 meterLine).
    std::vector<SessionMeterSnapshot::QuotaRow> rows;
    for (const auto& q : m.quota) {
        if (q.minutes >= 1 && std::isfinite(q.used_percent) && q.used_percent >= 0.0) rows.push_back(q);
    }
    if (!rows.empty()) {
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

std::string format_bus_line(const HealthSnapshot& snap) {
    switch (snap.bus_kind) {
    case HealthSnapshot::BusKind::query: {
        const std::string said = snap.bus_text.substr(0, snap.bus_text.find('\n'));
        if (snap.bus_error) return "Bus: not answering: " + strip_trailing_dots(said) + ".";
        // "Waiting 3 (2 in driver, oldest 18m)": the count, then what the server says of where they are.
        const std::string rest = said.rfind("Waiting ", 0) == 0 ? said.substr(8) : said;
        const std::size_t at = rest.find(" (");
        const std::string count = rest.substr(0, at);
        const std::string where = at == std::string::npos ? std::string() : rest.substr(at);
        return "Bus: delivering; " + count + " message" + (count == "1" ? "" : "s") + " waiting for this turn" + where +
               ".";
    }
    case HealthSnapshot::BusKind::native:
        return "Bus: nexus_bus_send is yours; delivery is not checked here (this nexus server answers no bus query: "
               "update it).";
    case HealthSnapshot::BusKind::sender:
        return "Bus: you send over the message bus (nexus_bus_send); delivery is not checked here.";
    case HealthSnapshot::BusKind::none:
        break;
    }
    return "Bus: none for this AI.";
}

std::string running_readout(const std::string& harness, const std::vector<std::string>& labels, std::size_t programs,
                            std::int64_t limit) {
    std::string line = "Sub-agents: " + (labels.empty() ? std::string("none") : std::to_string(labels.size())) + " running";
    if (programs > 0) line += ", and " + std::to_string(programs) + " background program" + (programs == 1 ? "" : "s");
    line += limit >= 0 ? "; at most " + std::to_string(limit) + " at once."
                       : "; " + harness + " has no setting for how many run at once, so nexus sets none.";
    if (labels.empty()) return line;
    line += "\nHeld by:";
    for (std::size_t i = 0; i < labels.size() && i < kShownHolders; ++i) {
        line += "\n- " + (labels[i].empty() ? std::string("unlabelled") : labels[i]);
    }
    if (labels.size() > kShownHolders) line += "\n- and " + std::to_string(labels.size() - kShownHolders) + " more";
    return line;
}

std::string format_health_report(const HealthSnapshot& snap) {
    std::string tools;
    if (!snap.drops_measured) {
        tools = "Tools: missing (drops are not measured).";
    } else {
        tools = "Tools: up (this call came over them).";
        if (!snap.drops.empty()) {
            const std::size_t n = snap.drops.size();
            tools += " They dropped and came back " + std::to_string(n) + (n == 1 ? " time" : " times") +
                     " on this host; the last cause: " + snap.drops.back().first + ".";
        }
    }
    const std::string capacity = !snap.capacity.empty()
        ? snap.capacity
        : running_readout(snap.harness, snap.subagent_labels, snap.background_programs, snap.subagent_limit);
    std::string report = tools + "\n" + format_bus_line(snap) + "\n" + capacity + "\n" + format_meter_line(snap.meter);
    if (snap.first_tab_figures) {
        report += "\nThese figures are the first tab for this AI, until row 1.3 carries the real session.";
    }
    return report;
}

std::string format_version_report(const VersionSnapshot& v) {
    std::string server = "server: " + (v.app_version.empty() ? std::string("unknown") : v.app_version) + " (build " +
                         (v.build.empty() ? std::string("none") : v.build);
    if (!v.commit.empty()) server += ", commit " + v.commit;
    server += ")";
    const auto describe = [](const std::vector<VersionClient>& clients) {
        std::string out;
        for (const VersionClient& c : clients) {
            if (!out.empty()) out += ", ";
            out += c.version.empty() ? std::string("unknown (before 1.0.27)") : c.version;
            if (!c.id.empty()) out += " (" + c.id + ")";
        }
        return out;
    };
    std::string client = "client: ";
    if (!v.clients.empty()) client += describe(v.clients);
    else if (!v.swapped_clients.empty()) client += "none connected (last before swap: " + describe(v.swapped_clients) + ")";
    else client += "none connected";
    if (!v.installed_client_version.empty()) client += "; installed Nexus.app " + v.installed_client_version;
    return server + "\n" + client;
}

BrokerInfraResult handle_version(const CallerContext& caller, const JsonValue& args) {
    // nexus_version takes no fields; v1 refuses the first one given by name (house_tool.py house_fields).
    if (args.is_object() && !args.object_val.empty()) {
        return BrokerInfraResult{false, true, "Unknown field \"" + args.object_val.front().first + "\".", "version.read",
                                 "", "version", caller.access_domain(), {}};
    }
    return BrokerInfraResult{true, false, format_version_report(caller.versions), "version.read", "", "version",
                             caller.access_domain(), {}};
}

std::string format_waiting_mail(int waiting, int in_driver, int oldest_minutes) {
    std::string line = "Waiting " + std::to_string(waiting);
    if (in_driver > 0) {
        const int oldest = oldest_minutes < 0 ? 0 : oldest_minutes;
        line += " (" + std::to_string(in_driver) + " in driver, oldest " + std::to_string(oldest) + "m)";
    }
    return line;
}

void apply_running_status(CallerContext& caller, const RunningStatus& status) {
    // Drops are not measured here. Do not clear them, and do not report Tools: up.
    caller.health.drops_measured = false;
    caller.health.first_tab_figures = true;
    caller.health.bus_kind = status.bus_kind;
    caller.health.bus_error = status.bus_error;
    caller.health.bus_text = status.bus_text;
    caller.health.capacity = status.capacity;
    caller.health.harness = status.harness.empty() ? "unknown" : status.harness;
    caller.health.subagent_labels = status.subagent_labels;
    caller.health.background_programs = status.background_programs;
    caller.health.subagent_limit = status.subagent_limit;
    caller.health.meter = status.meter;
    caller.versions.app_version = status.app_version;
    caller.versions.build = status.build;
    caller.versions.commit = status.commit;
    caller.versions.clients = status.clients;
    caller.versions.swapped_clients.clear();
    caller.versions.installed_client_version = status.installed_client_version;
}

RunningStatus assemble_running_status(std::string app_version, std::string build, std::string commit,
                                           const SessionReadout& session, bool bus_present,
                                           const WaitingMail& mail,
                                           const std::vector<std::string>& client_ids, bool bus_failed,
                                           std::string bus_failure) {
    RunningStatus status;
    status.app_version = std::move(app_version);
    status.build = std::move(build);
    status.commit = std::move(commit);
    if (!session.present || session.harness.empty()) {
        status.harness = "unknown";
        status.subagent_limit = -1;
    } else {
        status.harness = session.harness;
        status.subagent_labels = session.subagent_labels;
        status.subagent_limit = session.harness == "antigravity" ? static_cast<std::int64_t>(-1) : session.subagent_limit;
        if (session.child_count > session.subagent_labels.size()) {
            status.background_programs = static_cast<std::size_t>(session.child_count) - session.subagent_labels.size();
        }
    }
    // Muse stores no capacity sentence. Leave it empty so the report uses running_readout.
    if (session.has_meter) status.meter = session.meter;
    if (bus_failed) {
        status.bus_kind = HealthSnapshot::BusKind::query;
        status.bus_error = true;
        status.bus_text = bus_failure.empty() ? std::string("the bus is not answering") : std::move(bus_failure);
    } else if (bus_present) {
        status.bus_kind = HealthSnapshot::BusKind::query;
        status.bus_text = format_waiting_mail(mail.waiting, mail.in_driver, mail.oldest_minutes);
    } else if (session.present && session.native_bus_sender) {
        status.bus_kind = HealthSnapshot::BusKind::sender;
    } else {
        status.bus_kind = HealthSnapshot::BusKind::none;
    }
    status.clients.reserve(client_ids.size());
    for (const std::string& id : client_ids) {
        status.clients.push_back(VersionClient{id, "missing"});
    }
    return status;
}

BrokerInfraResult handle_health(const CallerContext& caller) {
    return BrokerInfraResult{true, false, format_health_report(caller.health), "health.read", "", "health",
                             caller.access_domain(), {}};
}

}  // namespace nexus::app::broker
