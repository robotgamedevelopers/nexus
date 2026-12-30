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

std::string reconnect_line(const std::string& id, const std::string& session, const std::string& server) {
    JsonValue::Object params;
    params["sessionId"] = session;
    params["server"] = server;
    JsonValue::Object request;
    request["jsonrpc"] = "2.0";
    request["id"] = id;
    request["method"] = "mcpServer/reconnect";
    request["params"] = JsonValue(std::move(params));
    return JsonValue(std::move(request)).dump();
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

void ToolLink::ask(std::uint64_t now_ms, std::vector<std::string>& replies) {
    state_ = State::Reconnecting;
    asked_ms_ = now_ms;
    replies.push_back(reconnect_line(std::string(kIdPrefix) + std::to_string(++asked_), session_, server_));
}

void ToolLink::ask_other(Other other, std::vector<std::string>& replies, std::vector<std::string>& log) {
    if (others_.size() >= kMaxOthers) {
        log.push_back("muse: tool server " + plain(other.server) + " is left as it is: too many reconnects wait");
        return;
    }
    const std::string id = std::string(kOtherPrefix) + std::to_string(++others_asked_);
    replies.push_back(reconnect_line(id, other.session, other.server));
    others_[id] = std::move(other);
}

void ToolLink::ended(std::string_view harness, std::string_view cause, bool by_nexus, std::vector<std::string>& log) {
    if (state_ == State::Down) return;
    cause_ = (by_nexus ? "the nexus side of the connection failed: " : "the connection ended: ") + std::string(cause);
    give_up(std::string(harness) + (by_nexus ? " cannot be told to reconnect" : " has no request that reconnects it inside its process"),
            log, harness);
}

void ToolLink::give_up(const std::string& why, std::vector<std::string>& log, std::string_view harness) {
    state_ = State::Down;
    log.push_back(std::string(harness) + ": the AI's nexus tools are down (" + cause_ + "); " + why +
                  ". The next turn ends this host and starts a new one with a new connection.");
}

bool ToolLink::on_line(const JsonValue& doc, std::string_view root, std::uint64_t now_ms, std::vector<std::string>& replies,
                       std::vector<std::string>& log) {
    const auto method = doc.get_str("method");
    if (method && *method == "mcpServer/forfeited" && doc.get("id") == nullptr) {
        const JsonValue* params = doc.get("params");
        const auto said = [params](std::string_view key) { return params ? params->get_str(key) : std::nullopt; };
        const std::string reason = plain(said("reason").value_or(""));
        const std::string cause = "the harness ended the connection: " + std::string(reason_words(reason)) + " (" +
                                  (reason.empty() ? "none given" : reason) + ")";
        const auto session = said("sessionId");
        const auto server = said("server");
        if (session && server && (*server != kServer || (!root.empty() && *session != root))) {
            log.push_back("muse: tool server " + plain(*server) + " of session " + plain(*session) + " forfeited: " + cause +
                          "; reconnecting");
            ask_other(Other{*session, *server}, replies, log);
            return true;
        }
        cause_ = cause;
        if (!session || !server) {
            give_up("the notice named no session or server to reconnect", log);
            return true;
        }
        log.push_back("muse: tool server " + plain(*server) + " forfeited: " + cause_ + "; reconnecting");
        session_ = *session;
        server_ = *server;
        ask(now_ms, replies);
        return true;
    }
    const auto id = method ? std::nullopt : doc.get_str("id");
    if (!id || id->rfind(kIdPrefix, 0) != 0) return false;
    const JsonValue* error = doc.get("error");
    const bool refused = error != nullptr && !error->is_null();
    const std::string words = refused ? plain(error->get_str("message").value_or("")) : std::string();
    if (const auto it = others_.find(*id); it != others_.end()) {
        Other other = std::move(it->second);
        others_.erase(it);
        if (!refused) return true;
        const bool again = other.tries++ < kRetries;
        log.push_back("muse: the harness refused to reconnect " + plain(other.server) + " (" + words +
                      (again ? "); asking again" : "); it is left as it is"));
        if (again) ask_other(std::move(other), replies, log);
        return true;
    }
    if (state_ != State::Reconnecting || *id != std::string(kIdPrefix) + std::to_string(asked_)) return true;
    if (!refused) {
        state_ = State::Up;
        tries_ = 0;
        note_ = std::make_shared<ToolNote>(ToolNote{reconnected_note(cause_)});
        log.push_back("muse: the AI's nexus tools are up again");
    } else if (tries_ < kRetries) {
        ++tries_;
        log.push_back("muse: the harness refused the reconnect (" + words + "); asking again");
        ask(now_ms, replies);
    } else {
        give_up("the harness refused " + std::to_string(kRetries + 1) + " reconnects, the last with: " + words, log);
    }
    return true;
}

bool join_tool_note(std::string& reply, std::string_view note) {
    JsonValue doc;
    if (!parse_json(reply, doc, std::numeric_limits<std::size_t>::max()).is_ok() || !doc.is_object()) return false;
    JsonValue::Object out = *doc.as_object();
    if (const JsonValue* result = doc.get("result"); result && result->get("content") && result->get("content")->as_array()) {
        JsonValue::Array content = *result->get("content")->as_array();
        JsonValue::Object text;
        text["type"] = "text";
        text["text"] = std::string(note);
        content.emplace_back(std::move(text));
        JsonValue::Object with = *result->as_object();
        with["content"] = JsonValue(std::move(content));
        out["result"] = JsonValue(std::move(with));
    } else if (const JsonValue* error = doc.get("error"); error && error->get_str("message")) {
        JsonValue::Object with = *error->as_object();
        with["message"] = *error->get_str("message") + "\n" + std::string(note);
        out["error"] = JsonValue(std::move(with));
    } else {
        return false;
    }
    reply = JsonValue(std::move(out)).dump();
    return true;
}

}  // namespace nexus::app::drivers
