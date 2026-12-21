// nexus application, layer A7: nexus_version and nexus_health, in v1's words (see status_tools.h).
#include "app/broker/status_tools.h"
#include "app/broker/duty_tool.h"

#include <algorithm>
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

BrokerInfraResult handle_presence_status(const CallerContext& caller, const JsonValue& args,
                                         const PolicyEvaluator& policy, PeerBusHost& host,
                                         const SecretRedactor& redactor) {
    std::string action, name, taking, text, kinds;
    args.get_string("action", action);
    const auto refuse = [&](std::string why) {
        return BrokerInfraResult{false, true, std::move(why), "bus.peer", "", action, caller.access_domain(), {}};
    };
    const bool on = args.find("on") != nullptr, off = args.find("off") != nullptr;
    if ((on || off) && (action != "notify" || (on && off))) {
        return refuse("Give the notify action one of on or off, or neither to see your settings.");
    }
    for (const auto& item : args.object_val) {
        const auto& key = item.first;
        if (!item.second.is_string() ||
            !(key == "action" || (action == "who" && key == "name") ||
              (action == "status" && (key == "text" || key == "taking")) ||
              (action == "notify" && (key == "on" || key == "off")))) {
            return refuse("nexus_bus_status: unexpected or invalid argument '" + key + "'.");
        }
    }
    if (on || off) {
        args.get_string(on ? "on" : "off", kinds);
        if (kinds.empty() || kinds.size() > 256 || kinds.front() == ',' || kinds.back() == ',' ||
            kinds.find(",,") != std::string::npos ||
            kinds.find_first_not_of("abcdefghijklmnopqrstuvwxyz-,") != std::string::npos) {
            return refuse("Give comma-separated note kinds, at most 256 characters.");
        }
    }
    if (args.get_string("name", name)) {
        constexpr auto letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        if (name.empty() || name.size() > 128 || name.find_first_of(letters) != 0 ||
            name.find_first_not_of(std::string(letters) + "._-") != std::string::npos) {
            return refuse("Give a name with the who or start action, and only with it.");
        }
    }
    if (action == "status") {
        if (!args.find("text") && !args.find("taking")) {
            return refuse("Give the status action text (what you work on: any words, punctuation included; friends "
                          "read its first 200 bytes as one line), taking (open, busy or clear), or both, and nothing else.");
        }
        if (args.get_string("taking", taking) && taking != "clear" && taking != "open" && taking != "busy") {
            return refuse("Give taking as open, busy or clear.");
        }
        if (args.get_string("text", text) &&
            (text.find_first_not_of(" \t\r\n\f\v") == std::string::npos ||
             std::count_if(text.begin(), text.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; }) > 65536)) {
            return refuse("A status text is some words, at most 65536 characters.");
        }
    }
    const bool writes = on || off || action == "status";
    const auto decision = policy.evaluate(PolicyQuery{caller, "nexus_bus_status", action, name, writes, args});
    if (!decision.allowed) {
        return {false, true, decision.reason, decision.capability, name, action, decision.domain, {}};
    }
    const auto answer = action == "status" ? host.set_peer_status(caller, taking, redactor.redact(text))
        : host.peer_status(caller, on ? "notify on" : off ? "notify off" : action, on || off ? kinds : name);
    return {answer.ok, !answer.ok, answer.text, decision.capability, name, action, caller.access_domain(), {}};
}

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
    std::string tools = "Tools: up (this call came over them).";
    if (!snap.drops.empty()) {
        const std::size_t n = snap.drops.size();
        tools += " They dropped and came back " + std::to_string(n) + (n == 1 ? " time" : " times") +
                 " on this host; the last cause: " + snap.drops.back().first + ".";
    }
    const std::string capacity = !snap.capacity.empty()
        ? snap.capacity
        : running_readout(snap.harness, snap.subagent_labels, snap.background_programs, snap.subagent_limit);
    return tools + "\n" + format_bus_line(snap) + "\n" + capacity + "\n" + format_meter_line(snap.meter);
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

BrokerInfraResult handle_health(const CallerContext& caller) {
    return BrokerInfraResult{true, false, format_health_report(caller.health), "health.read", "", "health",
                             caller.access_domain(), {}};
}

}  // namespace nexus::app::broker
