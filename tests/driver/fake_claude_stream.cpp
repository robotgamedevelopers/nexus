// A stand-in for the claude CLI under `--input-format stream-json --output-format stream-json`, for the native Claude
// driver's functional tests (a tracer: src/driver/claude_stream.h). It plays the wire recorded on mini-m5
// (fixtures/claude-2.1.322-wire.txt, named by NEXUS_FAKE_CLAUDE_WIRE), taking its arguments and ignoring them:
//
//   - initialize: the recorded answer, under the request's own id.
//   - the prompt "reply": the recorded first turn (an MCP call, Bash, then text and its result), waiting at each
//     control request it makes for the driver's answer naming it.
//   - the prompt "wait": a text block begun and left open until the driver's interrupt, then the recorded interrupt
//     answer and the interrupted turn's end (its user line and its result).
//   - any other prompt: the first turn's result alone.
//
// It ends when its input ends, status 0. A driver protocol conformance case's "prompted" driver needs no more
// (tests/driver/conformance_test.cpp).

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string between(const std::string& s, const std::string& key) {
    const std::string open = "\"" + key + "\":\"";
    const auto at = s.find(open);
    if (at == std::string::npos) return {};
    const auto from = at + open.size();
    return s.substr(from, s.find('"', from) - from);
}

std::string replaced(std::string s, const std::string& from, const std::string& to) {
    for (auto at = s.find(from); !from.empty() && at != std::string::npos; at = s.find(from, at + to.size()))
        s.replace(at, from.size(), to);
    return s;
}

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

void emit(const std::string& line) {
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

// The driver's next line naming `id`, or false when its input ended first. Lines between are dropped.
bool awaitId(const std::string& id) {
    std::string line;
    while (std::getline(std::cin, line))
        if (has(line, ("\"" + id + "\"").c_str())) return true;
    return false;
}

} // namespace

int main() {
    const char* path = std::getenv("NEXUS_FAKE_CLAUDE_WIRE");
    std::ifstream in(path ? path : "");
    if (!in) {
        std::fprintf(stderr, "fake claude: NEXUS_FAKE_CLAUDE_WIRE names no readable wire\n");
        return 3;
    }
    std::vector<std::pair<char, std::string>> wire;
    for (std::string l; std::getline(in, l);)
        if (l.size() > 2) wire.emplace_back(l[0], l.substr(2));
    const std::string initId = wire.empty() ? "" : between(wire[0].second, "request_id");
    std::string initAnswer, interruptId, interruptAnswer, firstResult;
    std::vector<std::string> first, waitStart, interrupted;
    int users = 0;
    enum { Before, First, Second, AfterInterrupt, Done } at = Before;
    for (const auto& [dir, line] : wire) {
        if (dir == '>' && has(line, "\"type\":\"user\"") && !has(line, "tool_result")) {
            ++users;
            at = users == 1 ? First : Second;
            continue;
        }
        if (dir == '>' && has(line, "\"subtype\":\"interrupt\"")) interruptId = between(line, "request_id");
        if (dir == '#' && line == "interrupt answered") { at = AfterInterrupt; continue; }
        if (dir == '#' && line.rfind("result 2", 0) == 0) { at = Done; continue; }
        if (dir != '<') continue;
        if (has(line, "\"type\":\"control_response\"") && between(line, "request_id") == initId) {
            initAnswer = line;
            continue;
        }
        if (!interruptId.empty() && has(line, "\"type\":\"control_response\"") &&
            between(line, "request_id") == interruptId) {
            interruptAnswer = line;
            continue;
        }
        if (at == First) {
            first.push_back(line);
            if (has(line, "\"type\":\"result\"")) firstResult = line;
            // The last text's opening, for "wait": its message start, block start and first delta.
            if (has(line, "\"api_message_id\":\"msg_3\"") && !has(line, "content_block_stop") &&
                !has(line, "message_delta") && !has(line, "message_stop"))
                waitStart.push_back(replaced(line, "done one", "waiting"));
        }
        if (at == AfterInterrupt) interrupted.push_back(line);
    }
    if (initAnswer.empty() || first.empty() || firstResult.empty() || interruptAnswer.empty() || interrupted.empty()) {
        std::fprintf(stderr, "fake claude: the wire is missing a part it plays\n");
        return 3;
    }

    std::string line;
    while (std::getline(std::cin, line)) {
        if (has(line, "\"subtype\":\"initialize\"")) {
            emit(replaced(initAnswer, initId, between(line, "request_id")));
        } else if (has(line, "\"type\":\"user\"")) {
            const std::string prompt = between(line, "content");
            if (prompt == "reply") {
                for (const std::string& l : first) {
                    emit(l);
                    if (has(l, "\"type\":\"control_request\"") && !awaitId(between(l, "request_id"))) return 0;
                }
            } else if (prompt == "wait") {
                for (const std::string& l : waitStart) emit(l);
                std::string got;
                bool interrupt = false;
                while (!interrupt && std::getline(std::cin, got)) interrupt = has(got, "\"subtype\":\"interrupt\"");
                if (!interrupt) return 0;
                emit(replaced(interruptAnswer, interruptId, between(got, "request_id")));
                for (const std::string& l : interrupted) emit(l);
            } else {
                emit(firstResult);
            }
        }
    }
    return 0;
}
