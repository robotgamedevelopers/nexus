#include "app/engine/bus_roster_query.h"

#include "app/broker/json.h"

#include <set>
#include <utility>

namespace nexus::app::engine {

namespace {

using broker::JsonValue;

bool ascii_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

// v1 ai_identity: [A-Za-z0-9] then up to 127 of rest.
bool word(std::string_view s, std::string_view rest) {
    if (s.empty() || s.size() > 128 || !ascii_alnum(s.front())) return false;
    for (char c : s.substr(1))
        if (!ascii_alnum(c) && rest.find(c) == std::string_view::npos) return false;
    return true;
}

// v1 ai_identity.bus_endpoint: 127[.]0[.]0[.]1:[1-9][0-9]{0,4}, at most 65535.
bool endpoint(std::string_view address) {
    constexpr std::string_view loopback = "127.0.0.1:";
    if (address.substr(0, loopback.size()) != loopback) return false;
    const std::string_view port = address.substr(loopback.size());
    if (port.empty() || port.size() > 5 || port.front() < '1' || port.front() > '9') return false;
    unsigned value = 0;
    for (char c : port) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<unsigned>(c - '0');
    }
    return value <= 65535;
}

}  // namespace

bool bus_roster_from_friend_list(std::string_view json, std::string& roster_text, std::string& why) {
    JsonValue response;
    std::string perr;
    if (!broker::parse_json(json, response, perr, false, kBusRosterCaptureBytes)) {
        why = "nova-config's answer is not JSON: " + perr;
        return false;
    }
    // v1 registry_items.
    const JsonValue* result = response.is_object() ? response.find("result") : nullptr;
    const JsonValue* status = result != nullptr && result->is_object() ? result->find("status") : nullptr;
    const JsonValue* items = response.is_object() ? response.find("items") : nullptr;
    if (status == nullptr || !status->is_string() || status->string_val != "ok" || items == nullptr ||
        !items->is_array()) {
        why = "nova-config could not read the AI registry";
        return false;
    }
    // v1 bus_roster(config, include_policy=True).
    std::string text(bus::kBusRosterHeader);
    std::set<std::string> names;
    for (const JsonValue& item : items->array_val) {
        const JsonValue* kind = item.is_object() ? item.find("kind") : nullptr;
        if (kind == nullptr || !kind->is_string()) {
            why = "nova-config returned an invalid AI registry item";
            return false;
        }
        // nova-config's row kind is "friend"; the word stays only at this boundary.
        if (kind->string_val != "friend") continue;
        const JsonValue* row = item.find("fields");
        const JsonValue* enabled = row != nullptr && row->is_object() ? row->find("enabled") : nullptr;
        if (enabled == nullptr || !enabled->is_bool()) {
            why = "nova-config returned invalid AI registry fields";
            return false;
        }
        if (!enabled->bool_val) continue;
        const JsonValue* name = row->find("name");
        const JsonValue* harness = row->find("harness");
        if (name == nullptr || !name->is_string() || !word(name->string_val, "._-") || harness == nullptr ||
            !harness->is_string() || !word(harness->string_val, "._:/-")) {
            why = "invalid AI name or harness in the message bus roster";
            return false;
        }
        if (!names.insert(name->string_val).second) {
            why = "nova-config returned duplicate enabled rows for one AI";
            return false;
        }
        const JsonValue* startup = row->find("startup");
        if (startup != nullptr && !startup->is_null() && !startup->is_object()) {
            why = "the AI registry startup field must be an object";
            return false;
        }
        const bool has_startup = startup != nullptr && startup->is_object();
        std::string address;
        const JsonValue* owner = has_startup ? startup->find("bus_owner") : nullptr;
        if (owner != nullptr && owner->is_string() && owner->string_val == "nexus-server") {
            // v1 native_bus_endpoint: the listener is required then, and must be loopback.
            const JsonValue* listener = startup->find("bus_listener");
            if (listener == nullptr || (listener->is_string() && listener->string_val.empty())) {
                why = "startup.bus_owner requires startup.bus_listener for that AI";
                return false;
            }
            if (!listener->is_string() || !endpoint(listener->string_val)) {
                why = "startup.bus_listener must be 127.0.0.1:<port> with port 1 through 65535";
                return false;
            }
            address = listener->string_val;
        }
        const JsonValue* mode = has_startup ? startup->find("no_sandbox") : nullptr;
        if (mode != nullptr && !mode->is_bool()) {
            why = "invalid no_sandbox registry setting";
            return false;
        }
        const bool no_sandbox = mode != nullptr && mode->bool_val;
        text += name->string_val + "\t" + harness->string_val + "\t" + address + "\t" +
                (no_sandbox ? "no-sandbox" : "sandbox") + "\n";
    }
    roster_text = std::move(text);
    return true;
}

core::platform::Status make_bus_roster_run_request(const std::string& run_as, AsyncConnectionTag conn, bool walled,
                                                   WalledRunRequest& out) {
    if (walled) {
        return core::platform::Status{core::platform::Code::invalid, 0,
                                      "bus roster: a walled pinned helper has no way to the registry yet "
                                      "(pinned_helper_net_tcp, #2151)"};
    }
    WalledRunRequest req;
    req.caller_ai = run_as;
    req.conn = conn;
    req.tool_name = std::string(kBusRosterTool);
    req.mode = WalledRunMode::PinnedHelper;
    req.helper_name = std::string(kBusRosterHelper);
    req.argv = {"friend", "list", "--json"};
    req.timeout_ms = bus::kBusRosterDeadlineMs;
    OutputCapSpec cap;
    cap.head_bytes = kBusRosterCaptureBytes;
    cap.tail_bytes = 0;
    req.output_cap_override = cap;
    out = std::move(req);
    return {};
}

bus::BusRosterQueryEnd bus_roster_query_end(const WalledRunResult& run) {
    bus::BusRosterQueryEnd end;
    end.launched = run.launched;
    end.timed_out = run.timed_out;
    end.signaled = run.signaled || run.cancelled || run.stopped;
    end.exit_code = run.exit_code;
    if (run.launched && !end.timed_out && !end.signaled && run.exit_code == 0 && !run.stdout_truncated) {
        std::string why;
        if (!bus_roster_from_friend_list(run.stdout_text, end.out, why)) end.out.clear();
    }
    return end;
}

}  // namespace nexus::app::engine
