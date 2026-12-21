#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "app/broker/mcp_server.h"
#include "app/drivers/grok_batch.h"

namespace nexus::app::broker {

// Resolves authenticated callers against the host's live Grok parent sessions. Dispatch and the worker event
// loop share an owner thread. Drain accepted waits on that thread before destroying the broker.
class BatchToolHost {
public:
    using Runner = drivers::grok_batch::GrokBatchRunner;
    using Lookup = std::function<Runner*(const CallerContext&)>;

    static void install(BrokerConfig& config, Lookup lookup) {
        auto resolve = [lookup = std::move(lookup)](const CallerContext& caller) -> Runner* {
            return !caller.is_child && lookup ? lookup(caller) : nullptr;
        };
        config.child_batch_visible = [resolve](const CallerContext& caller) { return resolve(caller) != nullptr; };
        config.child_batch_tool = [resolve](const CallerContext& caller, const JsonValue& args)
            -> std::optional<BrokerInfraResult> {
            Runner* runner = resolve(caller);
            if (!runner) return std::nullopt;
            Call call(caller, args);
            if (!call.parsed.is_ok()) return call.invalid_args();
            if (auto result = runner->handle_tool(call.args)) return call.metadata.broker_result(*result);
            return std::nullopt;
        };
        config.child_batch_wait = [resolve](const CallerContext& caller, const JsonValue& args,
                                            BrokerConfig::BatchAnswer answer) {
            Runner* runner = resolve(caller);
            if (!runner) return false;
            Call call(caller, args);
            if (!call.parsed.is_ok()) {
                answer(call.invalid_args());
                return true;
            }
            auto complete = [metadata = std::move(call.metadata), answer = std::move(answer)](const Result& result) {
                answer(metadata.broker_result(result));
            };
            if (auto result = runner->handle_tool_with_reply(call.args, complete)) complete(*result);
            return true;
        };
    }

private:
    using Result = drivers::grok_batch::ToolResult;

    struct Metadata {
        std::string action;
        std::string target;
        AccessDomain domain;

        BrokerInfraResult broker_result(const Result& result) const {
            return {!result.is_error, false, result.text, "child.batch", target, action, domain, {}};
        }
    };

    struct Call {
        drivers::JsonValue args;
        drivers::Status parsed;
        Metadata metadata;

        Call(const CallerContext& caller, const JsonValue& input)
            : parsed(drivers::parse_json(dump_json(input), args)), metadata{{}, {}, caller.access_domain()} {
            input.get_string("action", metadata.action);
            if (!input.get_string("task_id", metadata.target)) input.get_string("batch_id", metadata.target);
        }

        BrokerInfraResult invalid_args() const {
            return metadata.broker_result({true, "Invalid child batch arguments: " + parsed.message()});
        }
    };
};

}  // namespace nexus::app::broker
