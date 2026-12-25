#include "muse_boot.h"

#include "agent_requests.h"
#include "platform/platform.h"

#include <utility>

namespace nexus::app::drivers {

namespace {

std::string request(std::uint64_t req_id, std::string_view method, JsonValue::Object params) {
    JsonValue::Object root;
    root["jsonrpc"] = "2.0";
    root["id"] = JsonValue(req_id);
    root["method"] = std::string(method);
    root["params"] = JsonValue(std::move(params));
    return JsonValue(std::move(root)).dump();
}

JsonValue model_target(std::string_view model) {
    JsonValue::Object target;
    target["modelId"] = std::string(model);
    return JsonValue(std::move(target));
}

// muse_close_reason (backends.py:985-995).
std::string close_reason(const std::string& ended) {
    return "nexus closed this sub-agent: its runtime ended when the Muse host it ran on stopped (" +
           (ended.empty() ? "nexus or this AI's driver was started again" : "nexus ended it because " + ended) +
           "). Spawn it again to run its work.";
}

}  // namespace

std::string new_muse_command_id(std::uint64_t now_ms) {
    std::uint64_t bits = 0;
    static std::uint64_t used = 0;
    if (!nexus::core::platform::random_bytes(&bits, sizeof bits).ok()) bits = (now_ms << 20) + ++used;
    return agent_requests::muse_command_id(now_ms, bits & 0x3FFFFFFFFFFFFFFFULL);
}

std::string refused_words(std::string_view method, const JsonValue* error) {
    std::string words;
    bool gap = false;
    for (const char c : error && error->is_object() ? error->get_str("message").value_or("") : std::string()) {
        if (c == ' ' || (c >= '\t' && c <= '\r')) {
            gap = !words.empty();
            continue;
        }
        if (std::exchange(gap, false)) words += ' ';
        words += c;
    }
    constexpr std::size_t kMost = 300;
    if (words.size() > kMost) {
        std::size_t end = kMost;
        while (end > 0 && (static_cast<unsigned char>(words[end]) & 0xc0) == 0x80) --end;
        words.resize(end);
    }
    return "The harness refused " + std::string(method) + (words.empty() ? "." : ": " + words);
}

std::string muse_set_model_line(std::uint64_t req_id, const std::string& command_id, std::string_view session,
                                std::string_view model) {
    JsonValue::Object p;
    p["commandId"] = command_id;
    p["sessionId"] = std::string(session);
    p["model"] = model_target(model);
    return request(req_id, "session/setModel", std::move(p));
}

MuseBoot::MuseBoot(const JsonValue& open, std::string session, std::string_view model, std::string ended)
    : session_(std::move(session)), ended_(std::move(ended)) {
    const JsonValue* held = open.get("session");
    if (held && !held->is_object()) held = nullptr;
    const JsonValue* mode = held ? held->get("approvalMode") : nullptr;
    if (!mode || !mode->is_object() || mode->get_str("mode") != std::string(kMuseApprovalMode)) {
        Call c{"session/setApprovalMode", {}};
        c.params["mode"] = std::string(kMuseApprovalMode);
        calls_.push_back(std::move(c));
    }
    if (!model.empty() && (!held || held->get_str("modelId") != std::string(model))) {
        Call c{"session/setModel", {}};
        c.params["model"] = model_target(model);
        calls_.push_back(std::move(c));
    }
    Call view{"view/subscribe", {}};
    if (const auto cursor = open.get_str("viewCursor")) view.params["after"] = *cursor;
    calls_.push_back(std::move(view));
    calls_.push_back(Call{"subagent/list", {}});
}

std::string MuseBoot::line(std::uint64_t req_id, const std::string& command_id) const {
    const Call& call = calls_.front();
    JsonValue::Object p = call.params;
    p["sessionId"] = session_;
    if (call.method != "view/subscribe" && call.method != "subagent/list") p["commandId"] = command_id;
    return request(req_id, call.method, std::move(p));
}

std::optional<std::string> MuseBoot::answered(const JsonValue& doc, std::string* log) {
    const Call call = std::move(calls_.front());
    calls_.pop_front();
    const JsonValue* error = doc.get("error");
    if (error && error->is_null()) error = nullptr;
    const JsonValue* result = doc.get("result");
    if (error || !result) {
        std::string words = refused_words(call.method, error);
        if (call.method != "subagent/list" && call.method != "subagent/close") return words;
        if (log) *log = std::move(words);
        return std::nullopt;
    }
    if (call.method != "subagent/list") return std::nullopt;
    const JsonValue* rows = result->get("subagents");
    const auto* list = rows ? rows->as_array() : nullptr;
    if (!list) {
        if (log) *log = "The answer to subagent/list was no list of sub-agents.";
        return std::nullopt;
    }
    for (const auto& row : *list) {
        const auto child = row.is_object() ? row.get_str("subagentId") : std::nullopt;
        if (!child || child->empty()) continue;
        const std::string status = row.get_str("controlStatus").value_or("");
        if (status == "resultReady" || status == "closed") continue;  // MUSE_ENDED
        Call c{"subagent/close", {}};
        c.params["subagentId"] = *child;
        c.params["reason"] = close_reason(ended_);
        calls_.push_back(std::move(c));
    }
    return std::nullopt;
}

}  // namespace nexus::app::drivers
