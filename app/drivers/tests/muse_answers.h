#pragma once

// What a signed-in Muse host answers to nexus's requests at its start (muse_host.cpp), in the shape of the recorded 1.4.25
// (drivers/rpc/fixtures/muse-1.4.25-*.json); ids made up. For the rigs whose mock process stands in for Muse.

#include "json.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers::muse_answers {

inline std::string result(const std::string& id, const std::string& body) {
    return R"({"jsonrpc":"2.0","id":)" + id + R"(,"result":)" + body + "}";
}

// The answer's lines; none for a request that is not of the start (turn/start, turn/steer), or a notification.
inline std::vector<std::string> at_start(std::string_view line, const std::string& session,
                                         const std::string& model = "muse-spark-1.3") {
    JsonValue doc;
    if (!parse_json(line, doc).is_ok() || !doc.get("id")) return {};
    const std::string id = doc.get("id")->dump();
    const std::string method = doc.get_str("method").value_or("");
    if (method == "initialize") return {result(id, R"({"experimentalApi":true,"grantedCapabilities":["sessionMcp"]})")};
    if (method == "account/read") {  // Muse's words, and Codex's for a rig that stands in for both
        return {result(id, R"({"state":"accountLogin","credentialRequired":true,)"
                           R"("account":{"type":"chatgpt","planType":"plus"}})")};
    }
    if (method == "usage/refresh") return {result(id, R"({"subscriptionActive":true,"tierName":"Fixture"})")};
    if (method == "session/start" || method == "session/resume") {
        return {result(id, R"({"session":{"sessionId":")" + session + R"(","modelId":")" + model +
                               R"(","approvalMode":{"mode":"promptUnmatched","source":"startup"},"status":"idle"},)" +
                               R"("viewCursor":"v10:)" + session + R"(:1"})")};
    }
    if (method == "view/subscribe") return {result(id, R"({"viewCursor":"v10:)" + session + R"(:1"})")};
    if (method == "subagent/list") return {result(id, R"({"subagents":[]})")};
    if (method == "session/setModel" || method == "session/setApprovalMode" || method == "subagent/close")
        return {result(id, "{}")};
    return {};
}

// How many polls read them all: one for each request but the last, whose answer the next one reads.
inline constexpr int kStartPolls = 9;

}  // namespace nexus::app::drivers::muse_answers
