// TRACER BULLET, NOT THE PRODUCT (declared 2026-11-30, branch rowan/no-node-tracer). It answers one question: can
// Nexus drive the claude CLI directly over its stream-json protocol, with no Node and no Agent SDK? Its end: one turn
// in and one answer out, and a stop, end to end against a fake claude that plays a recorded wire
// (tests/driver/fixtures/claude-2.1.322-wire.txt, recorded on mini-m5 through the SDK 0.3.322 the Node driver pins).
// What it taught goes into the layer plan; its code is thrown away or rewritten layer by layer.
//
// One Claude Code process (`claude --input-format stream-json --output-format stream-json ...`) on one side, the
// driver protocol (docs/driver-protocol.md) on the other, as a pure state machine: lines in, lines out, no I/O, no
// time. The verb that runs it over real pipes is src/server/claude_driver_main.cpp; its model is
// models/ClaudeStream.tla (the control channel and one turn: Initialize, Answer, Send, Stop, Result).
//
// The Claude side, as the SDK speaks it (sdk.mjs ProcessTransport and Query):
//   - the driver's control requests: {"request_id","type":"control_request","request":{"subtype":...}}, answered by
//     {"type":"control_response","response":{"subtype":"success"|"error","request_id",...}}. The first is `initialize`
//     (hooks, the in-process MCP servers' manifests, the appended system prompt, tool aliases); `interrupt` stops a turn.
//   - Claude's control requests (`can_use_tool`, `hook_callback`, `mcp_message`, ...), each answered exactly once.
//   - a prompt: {"type":"user","message":{"role":"user","content":...},"parent_tool_use_id":null,"session_id":""}.
//   - Claude's messages: system init (session id, apiKeySource), stream_event (text deltas, with
//     --include-partial-messages), assistant (tool calls), result (the turn's end, its cost and usage).

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "driver/protocol.h"

namespace nexus::driver::claude {

// What one step asks to be done, in order: lines to write to Claude's standard input (each without its newline),
// messages for the server, and whether to close Claude's input or end the driver.
struct Output {
    std::vector<std::string> toClaude;
    std::vector<DriverMessage> toServer;
    bool closeClaude = false;
    bool exit = false;
    int status = 0;
};

// What the Starlark table (policy/rules/server/claude.star) gives the stream: the initialize request's body, a JSON
// object whose subtype is "initialize", and the input fields a tool's one-line summary is taken from, first found.
struct Table {
    std::string initialize;
    std::vector<std::string> summaryKeys;
};

class Stream {
public:
    explicit Stream(Table table);

    // The driver's start: hello to the server, initialize to Claude.
    void start(Output& out);
    // One line the server wrote, decoded (or refused), and its text: a refusal carries the turn the line names, if
    // it can be read (rule 4).
    void fromServer(const Decoded<ServerMessage>& item, Output& out, std::string_view line = {});
    // The server's input ended: Claude is closed and the driver ends, owing no done.
    void serverEnded(Output& out);
    // One line Claude wrote, without its newline.
    void fromClaude(std::string_view line, Output& out);
    // Claude's output ended (it exited).
    void claudeEnded(Output& out);

    // For the tests and the trace: where the stream is.
    bool initialized() const { return initialized_; }
    std::uint64_t openTurn() const { return open_; }
    bool stopping() const { return stopping_; }
    std::uint64_t answered() const { return answered_; }

private:
    void writePrompt(Output& out);
    void finish(Outcome outcome, Output& out);
    void closeText(Output& out);
    void refuse(const std::string& cause, std::optional<std::uint64_t> turn, Output& out);
    std::string nextId();

    Table table_;
    std::string initId_;
    std::string interruptId_;
    std::uint64_t ids_ = 0;
    bool initialized_ = false;
    bool ended_ = false;
    std::uint64_t open_ = 0;        // the open turn, 0 for none
    std::uint64_t last_ = 0;        // the last turn sent
    bool written_ = false;          // the open turn's prompt is in Claude's input
    std::string held_;              // the open turn's prompt, held until initialize is answered
    bool stopping_ = false;
    bool textOpen_ = false;
    std::string session_;
    std::uint64_t answered_ = 0;    // Claude's control requests answered
};

} // namespace nexus::driver::claude
