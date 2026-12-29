#pragma once

#include "app/drivers/json.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The native prompt protocols for the ordinary-day desktop fixture.
struct DayMock {
    std::string seat;
    bool hold = false;
    bool login_needed = false;
    unsigned turns = 0;
    unsigned steers = 0;

    std::vector<std::string> write(std::string_view line) {
        nexus::app::drivers::JsonValue doc;
        if (!nexus::app::drivers::parse_json(line, doc).is_ok())
            return {};
        if (seat == "claude")
            return claude_write(doc);
        if (seat == "codex")
            return codex_write(doc);
        if (seat == "antigravity")
            return antigravity_write(doc);
        if (seat == "grok")
            return grok_write(doc);
        if (seat == "muse")
            return muse_write(doc);
        return {};
    }

#ifdef UPDATE_VERSION
    // Native start events from child_agents_test and own_turn_test. No completion
    // is sent. The process that owned this work is gone on the next launch.
    std::vector<std::string> delegate() const {
        using O = nexus::app::drivers::JsonValue::Object;
        if (seat == "codex")
            return {codex_event("item/completed", {{"threadId",codex_thread_id()}, {"turnId",codex_turn_id_},
                       {"item",O{{"type","subAgentActivity"},{"kind","started"},
                                 {"agentThreadId","helper"},{"agentPath","/root/helper"}}}})};
        if (seat == "muse")
            return {muse_event("item/started", {{"item",O{{"itemId","helper"},{"kind","subagent"},
                          {"status","inProgress"},{"controlStatus","running"},
                          {"agentPath","main/helper/1"},{"turnId",muse_turn}}}})};
        if (seat == "grok")
            return {codex_event("_x.ai/session_notification", {{"sessionId",grok_session_id},
                       {"update",O{{"sessionUpdate","subagent_spawned"},{"subagent_id","helper"},
                                   {"description","Check notes"},{"model","grok-4.7"}}}})};
        auto update = [&](O u) {
            return codex_event("session/update", {{"sessionId",antigravity_session},{"update",u}});
        };
        return {update({{"sessionUpdate","tool_call"},{"toolCallId","c1"},{"name","invoke_subagent"},
                        {"rawInput",O{{"Role","Reviewer"},{"TypeName","nexus-worker"}}},{"status","in_progress"}}),
                update({{"sessionUpdate","tool_call_update"},{"toolCallId","c1"},{"status","completed"},
                        {"rawOutput",R"({"conversationId":"helper"})"}})};
    }

    std::vector<std::string> exhaust(std::uint64_t reset) {
        using J = nexus::app::drivers::JsonValue;
        using O = J::Object;
        hold = false;
        if (seat == "claude") {
            claude_turn_open = false;
            return {J(O{{"type","rate_limit_event"}, {"rate_limit_info",O{
                         {"status","rejected"},{"rateLimitType","five_hour"},{"resetsAt",reset}}}}).dump(),
                    J(O{{"type","result"},{"subtype","success"},{"is_error",true},
                        {"result","limit reached"},{"session_id","day-claude-claude"}}).dump()};
        }
        if (seat == "codex") {
            O used{{"usedPercent",100},{"resetsAt",reset}};
            O failure{{"message","limit reached"},{"codexErrorInfo","usageLimitExceeded"}};
            return {codex_event("account/rateLimits/updated", {{"rateLimits",O{{"primary",used}}}}),
                    codex_event("error", {{"threadId",codex_thread_id()},{"turnId",codex_turn_id_},
                                          {"willRetry",false},{"error",failure}}),
                    codex_end("failed")};
        }
        if (seat == "muse") {
            O quota{{"limitKind","tierLimit"},{"resetsAtMs",reset * 1000}};
            auto event = muse_event("turn/completed", {{"turnId",muse_turn},{"terminal","failed"},
                                {"error",O{{"kind","modelError"},{"quota",quota}}}});
            muse_turn.clear();
            return {event};
        }
        // The two ACP mocks retain their JSON request ids in different forms.
        const auto call = seat == "grok" ? grok_prompt_id : antigravity_prompt_id.value().dump();
        antigravity_prompt_id.reset();
        grok_prompt_id.clear();
        J error(O{{"message","quota depleted"},{"code",-32029},{"data",O{{"resetsAt",reset}}}});
        return {R"({"jsonrpc":"2.0","id":)" + call + R"(,"error":)" + error.dump() + "}"};
    }
#endif

    std::vector<std::string> finish() {
        if (seat == "claude")
            return claude_finish();
        if (seat == "codex")
            return codex_finish();
        if (seat == "antigravity")
            return antigravity_finish();
        if (seat == "grok")
            return grok_finish();
        if (seat == "muse")
            return muse_finish();
        return {};
    }

  private:
    std::string reply_marker() const { return "REPLY_" + seat + "_" + std::to_string(turns) + " is in progress "; }

    static std::string reply(const nexus::app::drivers::JsonValue &id, std::string_view payload = "{}") {
        return R"({"jsonrpc":"2.0","id":)" + id.dump() + R"(,"result":)" + std::string(payload) + '}';
    }
    bool claude_turn_open = false;
    nexus::app::drivers::JsonValue::Array claude_steer_uuids;

    std::string claude_delta(const std::string &words) const {
        return nexus::app::drivers::JsonValue(
                   nexus::app::drivers::JsonValue::Object{
                       {"type", "stream_event"},
                       {"event",
                        nexus::app::drivers::JsonValue::Object{
                            {"type", "content_block_delta"},
                            {"index", 0},
                            {"delta", nexus::app::drivers::JsonValue::Object{{"type", "text_delta"}, {"text", words}}},
                        }},
                   })
            .dump();
    }

    std::string claude_result() {
        claude_turn_open = false;
        nexus::app::drivers::JsonValue::Object result{
            {"type", "result"},
            {"subtype", "success"},
            {"is_error", false},
            {"user_message_uuids", std::move(claude_steer_uuids)},
        };
        claude_steer_uuids.clear();
        return nexus::app::drivers::JsonValue(std::move(result)).dump();
    }

    std::vector<std::string> claude_finish() {
        if (!claude_turn_open)
            return {};
        return {claude_delta("complete."), claude_result()};
    }

    std::vector<std::string> claude_write(const nexus::app::drivers::JsonValue &json) {
        const auto type = json.get_str("type");
        if (type == "control_request") {
            const auto *request = json.get("request");
            if (request && request->get_str("subtype") == "initialize") {
                using J = nexus::app::drivers::JsonValue;
                return {J(J::Object{{"type", "control_response"},
                                    {"response", J::Object{{"subtype", "success"},
                                                           {"request_id", json.get_str("request_id").value_or("")},
                                                           {"response", J::Object{}}}}})
                            .dump(),
                        J(J::Object{{"type", "system"},
                                    {"subtype", "init"},
                                    {"session_id", "day-claude-" + seat},
                                    {"claude_code_version", "2.1.322"}})
                            .dump()};
            }
            if (request && (request->get_str("subtype") == "set_model" || request->get_str("subtype") == "apply_flag_settings")) {
                using J = nexus::app::drivers::JsonValue;
                return {J(J::Object{{"type", "control_response"},
                                    {"response", J::Object{{"subtype", "success"},
                                                           {"request_id", json.get_str("request_id").value_or("")},
                                                           {"response", J::Object{}}}}})
                            .dump()};
            }
            if (claude_turn_open && request && request->get_str("subtype") == "interrupt") {
                // Claude reports a result after interruption. Include the UUIDs it already took.
                return {claude_result()};
            }
            return {};
        }
        if (type != "user")
            return {};
        if (const auto uuid = json.get_str("uuid"); uuid && !uuid->empty()) {
            if (!claude_turn_open)
                return {};
            ++steers;
            claude_steer_uuids.emplace_back(*uuid);
            return {nexus::app::drivers::JsonValue(nexus::app::drivers::JsonValue::Object{
                                                       {"type", "command_lifecycle"},
                                                       {"state", "started"},
                                                       {"command_uuid", *uuid},
                                                   })
                        .dump()};
        }

        if (const auto *message = json.get("message")) {
            auto content = message->get_str("content").value_or("");
            if (content.rfind("/goal ", 0) == 0) {
                using J = nexus::app::drivers::JsonValue;
                std::string said = content == "/goal clear" ? "Goal cleared." : "Goal set: " + content.substr(6);
                return {J(J::Object{{"type", "system"}, {"subtype", "local_command_output"}, {"content", said}}).dump(),
                        claude_result()};
            }
        }
        ++turns;
        claude_turn_open = true;
        claude_steer_uuids.clear();
        std::vector<std::string> lines{
            claude_delta(reply_marker() + " "),
        };
        if (!hold) {
            lines.push_back(claude_delta("complete."));
            lines.push_back(claude_result());
        }
        return lines;
    }

    std::string codex_turn_id_;
    std::string codex_reply_;

    std::string codex_thread_id() const { return "codex-thread-" + std::string(seat); }

    static std::string codex_event(const char *method, nexus::app::drivers::JsonValue::Object params) {
        return nexus::app::drivers::JsonValue(nexus::app::drivers::JsonValue::Object{
                                                  {"jsonrpc", "2.0"},
                                                  {"method", method},
                                                  {"params", std::move(params)},
                                              })
            .dump();
    }

    std::string codex_end(const char *status) {
        const std::string line = codex_event(
            "turn/completed", {
                                  {"threadId", codex_thread_id()},
                                  {"turn", nexus::app::drivers::JsonValue::Object{{"id", codex_turn_id_}, {"status", status}}},
                              });
        codex_turn_id_.clear();
        codex_reply_.clear();
        return line;
    }

    std::vector<std::string> codex_finish() {
        if (codex_turn_id_.empty())
            return {};
        std::vector<std::string> out;
        out.push_back(codex_event("item/completed", {
                                                        {"threadId", codex_thread_id()},
                                                        {"turnId", codex_turn_id_},
                                                        {"item",
                                                         nexus::app::drivers::JsonValue::Object{
                                                             {"type", "agentMessage"},
                                                             {"id", codex_turn_id_ + "-reply"},
                                                             {"text", codex_reply_},
                                                         }},
                                                    }));
        out.push_back(codex_end("completed"));
        return out;
    }

    std::vector<std::string> codex_write(const nexus::app::drivers::JsonValue &json) {
        const std::string method = json.get_str("method").value_or("");
        const auto *id = json.get("id");
        if (!id)
            return {}; // The initialized notification receives no reply.
        const auto *params = json.get("params");
        const auto param = [&](const char *name) { return params ? params->get_str(name).value_or("") : std::string{}; };
        const auto codex_reply = [&](nexus::app::drivers::JsonValue::Object result) {
            return reply(*id, nexus::app::drivers::JsonValue(std::move(result)).dump());
        };
        const auto refuse = [&](const char *message) -> std::vector<std::string> {
            return {nexus::app::drivers::JsonValue(
                        nexus::app::drivers::JsonValue::Object{
                            {"jsonrpc", "2.0"},
                            {"id", *id},
                            {"error", nexus::app::drivers::JsonValue::Object{{"code", -32602}, {"message", message}}},
                        })
                        .dump()};
        };

        if (method == "initialize")
            return {codex_reply({{"userAgent", "nexus-day-codex"}})};
        if (method == "account/read") {
            return {
                codex_reply({{"account", nexus::app::drivers::JsonValue::Object{{"type", "chatgpt"}, {"planType", "plus"}}}})};
        }
        const std::string thread = codex_thread_id();
        if (method == "thread/start" || method == "thread/resume") {
            if (method == "thread/resume" && param("threadId") != thread)
                return refuse("unexpected fixture thread to resume");
            codex_turn_id_.clear();
            codex_reply_.clear();
            return {codex_reply({{"thread", nexus::app::drivers::JsonValue::Object{{"id", thread}}}})};
        }
        if (method == "thread/goal/get")
            return {codex_reply({{"goal", nullptr}})};
        if (param("threadId") != thread)
            return refuse("unexpected fixture thread");

        if (method == "turn/start") {
            if (!codex_turn_id_.empty())
                return refuse("fixture turn is already running");
            ++turns;
            const std::string suffix = std::string(seat) + "_" + std::to_string(turns);
            codex_turn_id_ = "codex-turn-" + suffix;
            codex_reply_ = reply_marker();
            const nexus::app::drivers::JsonValue turn =
                nexus::app::drivers::JsonValue::Object{{"id", codex_turn_id_}, {"status", "inProgress"}};
            std::vector<std::string> out{
                codex_reply({{"turn", turn}}),
                codex_event("turn/started", {{"threadId", thread}, {"turn", turn}}),
                codex_event("item/agentMessage/delta",
                            {
                                {"threadId", thread},
                                {"turnId", codex_turn_id_},
                                {"itemId", codex_turn_id_ + "-reply"},
                                {"delta", codex_reply_},
                            }),
            };
            if (!hold) {
                auto tail = codex_finish();
                for (auto &line : tail)
                    out.push_back(std::move(line));
            }
            return out;
        }
        if (method == "turn/steer") {
            const std::string expected = param("expectedTurnId");
            if (codex_turn_id_.empty() || (!expected.empty() && expected != codex_turn_id_))
                return refuse("unexpected fixture steer turn");
            ++steers;
            return {codex_reply({{"turnId", codex_turn_id_}})};
        }
        if (method == "turn/interrupt") {
            const std::string target = param("turnId");
            if (codex_turn_id_.empty())
                return {reply(*id)};
            if (!target.empty() && target != codex_turn_id_)
                return refuse("unexpected fixture interrupt turn");
            return {reply(*id), codex_end("interrupted")};
        }
        return {reply(*id)};
    }

    std::string antigravity_session;
    std::optional<nexus::app::drivers::JsonValue> antigravity_prompt_id;
    bool antigravity_reply_pending = false;

    std::string antigravity_delta(const std::string &text) const {
        return nexus::app::drivers::JsonValue(
                   nexus::app::drivers::JsonValue::Object{
                       {"jsonrpc", "2.0"},
                       {"method", "session/update"},
                       {"params",
                        nexus::app::drivers::JsonValue::Object{
                            {"sessionId", antigravity_session},
                            {"update",
                             nexus::app::drivers::JsonValue::Object{
                                 {"sessionUpdate", "agent_message_chunk"},
                                 {"content", nexus::app::drivers::JsonValue::Object{{"type", "text"}, {"text", text}}},
                             }},
                        }},
                   })
            .dump();
    }

    std::vector<std::string> antigravity_finish() {
        if (!antigravity_prompt_id)
            return {};
        std::vector<std::string> lines;
        if (antigravity_reply_pending)
            lines.push_back(antigravity_delta("complete."));
        lines.push_back(reply(*antigravity_prompt_id, R"({"stopReason":"end_turn"})"));
        antigravity_prompt_id.reset();
        antigravity_reply_pending = false;
        return lines;
    }

    std::vector<std::string> antigravity_write(const nexus::app::drivers::JsonValue &json) {
        const auto method = json.get_str("method");
        if (method == "session/cancel") {
            if (!antigravity_prompt_id)
                return {};
            auto cancelled = reply(*antigravity_prompt_id, R"({"stopReason":"cancelled"})");
            antigravity_prompt_id.reset();
            antigravity_reply_pending = false;
            return {std::move(cancelled)};
        }

        const auto *id = json.get("id");
        if (!id)
            return {};
        if (method == "initialize") {
            antigravity_prompt_id.reset();
            antigravity_reply_pending = false;
            return {reply(*id, R"({"protocolVersion":1,"agentCapabilities":{"loadSession":true}})")};
        }
        if (method == "session/new" || method == "session/load") {
            const auto *params = json.get("params");
            const auto resumed = params ? params->get_str("sessionId") : std::nullopt;
            antigravity_session = resumed.value_or("day-antigravity-" + seat);
            return {reply(
                *id, nexus::app::drivers::JsonValue(nexus::app::drivers::JsonValue::Object{{"sessionId", antigravity_session}})
                         .dump())};
        }
        if (method != "session/prompt")
            return {};

        std::vector<std::string> lines;
        if (id->is_int()) {
            ++turns;
            antigravity_reply_pending = true;
            lines.push_back(antigravity_delta(reply_marker() + " "));
        } else if (const auto *steer = id->as_string(); steer && steer->rfind("nexus-steer-", 0) == 0 && antigravity_prompt_id) {
            ++steers;
            // The steer reply is independent of the still-running numeric opener.
            return {reply(*id, R"({"stopReason":"end_turn"})")};
        } else {
            return {};
        }
        antigravity_prompt_id = *id;
        if (!hold) {
            for (auto &line : antigravity_finish())
                lines.push_back(std::move(line));
        }
        return lines;
    }

    std::string grok_session_id;
    std::string grok_prompt_id;

    static std::string grok_result(const std::string &id, nexus::app::drivers::JsonValue::Object result) {
        return R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + nexus::app::drivers::JsonValue(std::move(result)).dump() +
               "}";
    }

    std::string grok_delta(const std::string &words) const {
        return nexus::app::drivers::JsonValue(
                   nexus::app::drivers::JsonValue::Object{
                       {"jsonrpc", "2.0"},
                       {"method", "session/update"},
                       {"params",
                        nexus::app::drivers::JsonValue::Object{
                            {"sessionId", grok_session_id},
                            {"update",
                             nexus::app::drivers::JsonValue::Object{
                                 {"sessionUpdate", "agent_message_chunk"},
                                 {"content", nexus::app::drivers::JsonValue::Object{{"type", "text"}, {"text", words}}},
                             }},
                        }},
                   })
            .dump();
    }

    std::vector<std::string> grok_end(const char *reason) {
        if (grok_prompt_id.empty())
            return {};
        const std::string id = std::exchange(grok_prompt_id, {});
        return {grok_result(id, {{"stopReason", reason}})};
    }

    std::vector<std::string> grok_finish() { return grok_end("end_turn"); }

    std::vector<std::string> grok_write(const nexus::app::drivers::JsonValue &json) {
        const auto method = json.get_str("method");
        if (method == "session/cancel")
            return grok_end("cancelled");

        const auto *request_id = json.get("id");
        if (!request_id)
            return {};
        const std::string id = request_id->dump();
        if (method == "initialize") {
            grok_prompt_id.clear();
            return {grok_result(id, {{"protocolVersion", 1}, {"agentCapabilities", nexus::app::drivers::JsonValue::Object{}}})};
        }
        if (method == "session/new" || method == "session/load") {
            if (login_needed)
                return {R"({"jsonrpc":"2.0","id":)" + id + R"(,"error":{"code":-32000,"message":"Authentication required"}})"};
            const auto *params = json.get("params");
            grok_session_id = "grok-" + seat;
            if (method == "session/load" && params)
                grok_session_id = params->get_str("sessionId").value_or(grok_session_id);
            return {grok_result(id, {{"sessionId", grok_session_id}})};
        }
        if (method == "_x.ai/billing")
            return {grok_result(id, {{"subscription_tier", "SuperGrok"}, {"on_demand_enabled", false}})};
        if (method == "_x.ai/interject" && grok_prompt_id.empty()) {
            // A late interjection runs as its own turn (grok-1.0.88-interject-late.json).
            ++steers;
            using J = nexus::app::drivers::JsonValue;
            auto event = [&](const char *method_name, J::Object params) {
                params["sessionId"] = grok_session_id;
                return J(J::Object{{"jsonrpc", "2.0"}, {"method", method_name}, {"params", std::move(params)}}).dump();
            };
            const auto p = "interject-fallback-" + id;
            return {grok_result(id, {{"result", J::Object{{"status", "queued"}}}}),
                    event("_x.ai/queue/changed", {{"runningKind", "prompt"}, {"runningPromptId", p}, {"entries", J::Array{}}}),
                    grok_delta("Late mail answered. "),
                    event("_x.ai/session_notification",
                          {{"update",
                            J::Object{{"sessionUpdate", "turn_completed"}, {"prompt_id", p}, {"stop_reason", "end_turn"}}}})};
        }
        if (method == "_x.ai/interject" && !grok_prompt_id.empty()) {
            ++steers;
            return {grok_result(id, {{"result", nexus::app::drivers::JsonValue::Object{{"status", "queued"}}}})};
        }
        if (method != "session/prompt")
            return {};

        ++turns;
        grok_prompt_id = id;
        const auto first = grok_delta(reply_marker());
        if (hold)
            return {first};
        auto lines = grok_finish();
        lines.insert(lines.begin(), first);
        return lines;
    }

    std::string muse_session;
    std::string muse_model = "muse-spark-1.3";
    std::string muse_turn;
    unsigned muse_items = 0;

    std::string muse_event(const std::string &method, nexus::app::drivers::JsonValue::Object params) const {
        params["sessionId"] = muse_session;
        return nexus::app::drivers::JsonValue(nexus::app::drivers::JsonValue::Object{
                                                  {"jsonrpc", "2.0"},
                                                  {"method", method},
                                                  {"params", std::move(params)},
                                              })
            .dump();
    }

    std::string muse_text(const std::string &words) {
        return muse_event("item/completed", {{"item", nexus::app::drivers::JsonValue::Object{
                                                          {"kind", "agentMessage"},
                                                          {"itemId", muse_turn + "-item-" + std::to_string(++muse_items)},
                                                          {"turnId", muse_turn},
                                                          {"status", "completed"},
                                                          {"text", words},
                                                      }}});
    }

    std::string muse_end(const std::string &terminal) {
        const auto line = muse_event("turn/completed", {{"turnId", muse_turn}, {"terminal", terminal}});
        muse_turn.clear();
        return line;
    }

    std::vector<std::string> muse_finish() {
        if (muse_turn.empty())
            return {};
        return {muse_text("complete."), muse_end("completed")};
    }

    std::vector<std::string> muse_write(const nexus::app::drivers::JsonValue &json) {
        const auto *id = json.get("id");
        if (!id)
            return {};
        const auto method = json.get_str("method");
        const auto *params = json.get("params");
        if (method == "initialize")
            return {reply(*id, R"({"experimentalApi":true,"grantedCapabilities":["sessionMcp"]})")};
        if (method == "account/read")
            return {reply(
                *id, R"({"state":"accountLogin","credentialRequired":true,"account":{"type":"chatgpt","planType":"plus"}})")};
        if (method == "usage/refresh")
            return {reply(*id, R"({"subscriptionActive":true,"tierName":"Fixture"})")};
        if (method == "session/start" || method == "session/resume") {
            muse_turn.clear();
            if (muse_session.empty())
                muse_session = "muse-" + seat;
            if (params) {
                if (const auto selected = params->get_str("modelId"))
                    muse_model = *selected;
                if (const auto resumed = params->get_str("sessionId"))
                    muse_session = *resumed;
            }
            return {reply(*id, nexus::app::drivers::JsonValue(
                                   nexus::app::drivers::JsonValue::Object{
                                       {"session",
                                        nexus::app::drivers::JsonValue::Object{
                                            {"sessionId", muse_session},
                                            {"modelId", muse_model},
                                            {"approvalMode", nexus::app::drivers::JsonValue::Object{{"mode", "promptUnmatched"},
                                                                                                    {"source", "startup"}}},
                                            {"status", "idle"},
                                        }},
                                       {"viewCursor", "v10:" + muse_session + ":1"},
                                   })
                                   .dump())};
        }
        if (method == "session/setModel") {
            const auto *model = params ? params->get("model") : nullptr;
            if (model) {
                if (const auto selected = model->get_str("modelId"))
                    muse_model = *selected;
            }
            return {reply(*id)};
        }
        if (method == "subagent/list")
            return {reply(*id, R"({"subagents":[]})")};
        if (method == "view/subscribe")
            return {reply(*id, nexus::app::drivers::JsonValue(
                                   nexus::app::drivers::JsonValue::Object{{"viewCursor", "v10:" + muse_session + ":1"}})
                                   .dump())};
        if (method == "session/setApprovalMode" || method == "subagent/close" || method == "session/close")
            return {reply(*id)};
        if (method == "turn/start") {
            muse_turn = "muse-" + seat + "-turn-" + std::to_string(++turns);
            muse_items = 0;
            std::vector<std::string> lines{
                reply(*id, nexus::app::drivers::JsonValue(
                               nexus::app::drivers::JsonValue::Object{{"status", "accepted"}, {"turnId", muse_turn}})
                               .dump()),
                muse_event("turn/started", {{"turnId", muse_turn}}),
                muse_text(reply_marker()),
            };
            if (!hold) {
                lines.push_back(muse_text("complete."));
                lines.push_back(muse_end("completed"));
            }
            return lines;
        }
        if (method == "turn/steer") {
            if (!muse_turn.empty())
                ++steers;
            return {reply(*id)};
        }
        if (method == "turn/interrupt") {
            if (muse_turn.empty())
                return {reply(*id)};
            return {reply(*id), muse_end("cancelled")};
        }
        return {};
    }
};
