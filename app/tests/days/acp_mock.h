#pragma once

// Use the two live option shapes from take_queue_test. A new process starts
// on its own defaults, so restoring only the desktop labels cannot pass.
struct AcpMock {
    bool ag;
    S model, effort = "high", session;
    explicit AcpMock(bool antigravity) : ag(antigravity), model(ag ? "gemini-4-carbon" : "grok-4.7") {}

    S options() const {
        const S models = ag
            ? R"([{"name":"Gemini 4 Carbon","value":"gemini-4-carbon"},{"name":"Gemini 4 Hydrogen","value":"gemini-4-hydrogen"}])"
            : R"([{"name":"Grok 4.7","value":"grok-4.7"},{"name":"Grok 4.7 Fast","value":"grok-4.7-build-fast"}])";
        const S levels = R"([{"name":"Low","value":"low"},{"name":"Medium","value":"medium"},{"name":"High","value":"high"}])";
        return R"([{"category":"model","currentValue":")" + model +
               R"(","id":"model","name":"Model","options":)" + models +
               R"(,"type":"select"},{"category":"thought_level","currentValue":")" + effort +
               R"(","id":")" + (ag ? "effort" : "reasoning_effort") +
               R"(","name":"Reasoning Effort","options":)" + levels + R"(,"type":"select"}])";
    }

    void observe(const S &line, Lines &replies, std::ostream &log) {
        drivers::JsonValue doc;
        if (!drivers::parse_json(line, doc).is_ok() || !doc.get("id"))
            return;
        auto method = doc.get_str("method");
        auto params = doc.get("params");
        const S result = R"({"jsonrpc":"2.0","id":)" + doc.get("id")->dump() + R"(,"result":{)";
        if (method == "session/new" || method == "session/load") {
            drivers::JsonValue opened;
            require(replies.size() == 1 && drivers::parse_json(replies[0], opened).is_ok() &&
                    opened.get("result"), "mock ACP open");
            session = opened.get("result")->get_str("sessionId").value();
            replies = {result + R"("sessionId":")" + session + R"(","configOptions":)" + options() + "}}"};
        } else if (method == "session/set_config_option" || method == "session/prompt") {
            require(params && !session.empty() && params->get_str("sessionId") == session, "wrong ACP session");
            if (method == "session/prompt") {
                log << "EFFECTIVE " << model << " " << effort << std::endl;
                return;
            }
            const auto key = params->get_str("configId").value();
            const auto value = params->get_str("value").value();
            if (key == "model") {
                model = value;
                effort = "high"; // A model change can reset its effort.
            } else {
                require(key == (ag ? "effort" : "reasoning_effort"), "wrong ACP effort option");
                effort = value;
            }
            log << "SET " << key << " " << value << std::endl;
            replies = {result + R"("configOptions":)" + options() + "}}"};
        }
    }
};
