#include "tool_link.h"

#include <limits>
#include <utility>

namespace nexus::app::drivers {
namespace {

// A word of Muse's as it goes into the log and to the AI: one line, no control bytes, not long.
std::string plain(std::string_view said) {
    static constexpr std::size_t kMax = 100;
    std::string out;
    for (const char c : said.substr(0, kMax)) {
        const auto b = static_cast<unsigned char>(c);
        out += b < 0x20 || b >= 0x7f ? '?' : c;
    }
    return out;
}

std::string_view reason_words(std::string_view reason) {
    if (reason == "operationTimeout") return "a tool call passed the harness's deadline for one call";
    if (reason == "framingDesync") return "the harness lost the message boundaries on the connection";
    if (reason == "notificationTimeout") return "a notification to the tools could not be written in time";
    if (reason == "cancelNotificationFailed") return "a cancel could not be written to the tools";
    return "its reason";
}

}  // namespace

std::string ToolLink::reconnected_note(std::string_view cause) {
    return "nexus: your connection to the nexus tools dropped (" + std::string(cause) +
           ") and nexus reconnected it; a call that was running when it dropped got no answer, so run it again if you still "
           "need it.";
}

std::string ToolLink::new_host_note(std::string_view cause) {
    return "nexus: your connection to the nexus tools dropped (" + std::string(cause) +
           ") and your harness could not reconnect it inside its process, so nexus started this turn in a new one with the "
           "tools back; a call that was running when it dropped got no answer, and what ran in the old process (its "
           "sub-agents among them) ended, so run again what you still need.";
}

void ToolLink::ask(std::vector<std::string>& replies) {
    state_ = State::Reconnecting;
    ++asked_;
    JsonValue::Object params;
    params["sessionId"] = session_;
    params["server"] = server_;
    JsonValue::Object request;
    request["jsonrpc"] = "2.0";
    request["id"] = std::string(kIdPrefix) + std::to_string(asked_);
    request["method"] = "mcpServer/reconnect";
    request["params"] = JsonValue(std::move(params));
    replies.push_back(JsonValue(std::move(request)).dump());
}

void ToolLink::give_up(const std::string& why, std::vector<std::string>& log) {
    state_ = State::Down;
    log.push_back("muse: the AI's nexus tools are down (" + cause_ + "); " + why +
                  ". The next turn ends this host and starts a new one with a new connection.");
}

bool ToolLink::on_line(const JsonValue& doc, std::vector<std::string>& replies, std::vector<std::string>& log) {
    const auto method = doc.get_str("method");
    if (method && *method == "mcpServer/forfeited" && doc.get("id") == nullptr) {
        const JsonValue none;
        const JsonValue* params = doc.get("params");
        if (params == nullptr || !params->is_object()) params = &none;
        const std::string reason = plain(params->get_str("reason").value_or(""));
        cause_ = "the harness ended the connection: " + std::string(reason_words(reason)) + " (" +
                 (reason.empty() ? "none given" : reason) + ")";
        const auto session = params->get_str("sessionId");
        const auto server = params->get_str("server");
        if (!session || !server) {
            give_up("the notice named no session or server to reconnect", log);
            return true;
        }
        log.push_back("muse: tool server " + plain(*server) + " forfeited: " + cause_ + "; reconnecting");
        session_ = *session;
        server_ = *server;
        ask(replies);
        return true;
    }
    const auto id = method ? std::nullopt : doc.get_str("id");
    if (!id || id->rfind(kIdPrefix, 0) != 0) return false;
    if (state_ != State::Reconnecting || *id != std::string(kIdPrefix) + std::to_string(asked_)) return true;
    const JsonValue* error = doc.get("error");
    if (error == nullptr) {
        state_ = State::Up;
        tries_ = 0;
        note_ = reconnected_note(cause_);
        log.push_back("muse: the AI's nexus tools are up again");
    } else if (tries_ < kRetries) {
        ++tries_;
        log.push_back("muse: the harness refused the reconnect (" + plain(error->get_str("message").value_or("")) +
                      "); asking again");
        ask(replies);
    } else {
        give_up("the harness refused " + std::to_string(kRetries + 1) + " reconnects, the last with: " +
                    plain(error->get_str("message").value_or("")), log);
    }
    return true;
}

std::string with_tool_note(std::string reply, std::string_view note) {
    JsonValue doc;
    if (note.empty() || !parse_json(reply, doc, std::numeric_limits<std::size_t>::max()).is_ok() || !doc.is_object())
        return reply;
    JsonValue::Object out = *doc.as_object();
    if (const JsonValue* result = doc.get("result"); result && result->get("content") && result->get("content")->as_array()) {
        JsonValue::Array content = *result->get("content")->as_array();
        JsonValue::Object text;
        text["type"] = "text";
        text["text"] = std::string(note);
        content.push_back(JsonValue(std::move(text)));
        JsonValue::Object with = *result->as_object();
        with["content"] = JsonValue(std::move(content));
        out["result"] = JsonValue(std::move(with));
    } else if (const JsonValue* error = doc.get("error"); error && error->get_str("message")) {
        JsonValue::Object with = *error->as_object();
        with["message"] = *error->get_str("message") + "\n" + std::string(note);
        out["error"] = JsonValue(std::move(with));
    } else {
        return reply;
    }
    return JsonValue(std::move(out)).dump();
}

}  // namespace nexus::app::drivers
