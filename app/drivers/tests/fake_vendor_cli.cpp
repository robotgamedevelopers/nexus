#include "json.h"
#include "protocol.h"

#include <cstdio>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    using namespace nexus::app::drivers;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--check") {
            std::cout << proto::encode_driver_message(proto::Hello{1, "mock", {"check", "steer"}}) << "\n";
            std::cout << proto::encode_driver_message(proto::Ready{}) << "\n";
            std::cout.flush();
            return 0;
        }
        if (std::string(argv[i]) == "--broken-canary") {
            std::cerr << "canary self-check failure\n";
            return 2;
        }
    }

    // Minimal Antigravity ACP / JSON-RPC responder over stdio.
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        JsonValue doc;
        if (!parse_json(line, doc).is_ok()) continue;
        const auto method = doc.get_str("method").value_or("");
        const auto id_val = doc.get("id");
        std::string id_str = "0";
        if (id_val && id_val->as_u64()) id_str = std::to_string(*id_val->as_u64());

        if (method == "initialize") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id_str
                      << ",\"result\":{\"protocolVersion\":1}}\n";
        } else if (method == "session/new" || method == "session/load") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id_str
                      << ",\"result\":{\"sessionId\":\"fake-acp-sid-1\"}}\n";
        } else if (method == "session/prompt") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"method\":\"session/update\",\"params\":{\"sessionId\":\"fake-acp-sid-1\","
                         "\"update\":{\"sessionUpdate\":\"agent_message_chunk\",\"content\":{\"type\":\"text\",\"text\":\"ok-from-cli\"}}}}\n";
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id_str
                      << ",\"result\":{\"stopReason\":\"end_turn\"}}\n";
        }
        std::cout.flush();
    }
    return 0;
}
