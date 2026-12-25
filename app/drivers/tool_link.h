#pragma once

// Muse's connection to its nexus tools, kept up for the life of its host, as v1's ToolLink does
// (drivers/rpc/nexus_rpc/tool_link.py; the words in tests/driver/tool_link_cases.json). Muse ends the connection to an MCP
// server when one call passes its own limit (3 minutes in 1.4.25), says mcpServer/forfeited, and reconnects only when told
// by mcpServer/reconnect. Untold, every nexus tool of the AI answers that the connection is closed, in every later turn.
//   - a forfeit is answered with a reconnect at once, a refused one asked again kRetries times;
//   - then the link is down, and the next turn starts a new host (sessions.cpp replace_host_without_tools);
//   - the AI is told once, with its next tool result: what dropped, and how it came back.
// Only the answer to the latest request counts: a forfeit since has overtaken an older one.
// The model is models/MuseToolLink.tla, bound to this code by tests/tool_link_walk.cpp.
// Not here: a connection that ends with no notice, on Muse or another harness (tool_link.py closed, dropped).

#include "json.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

class ToolLink {
public:
    enum class State : std::uint8_t { Up, Reconnecting, Down };
    static constexpr int kRetries = 2;
    static constexpr std::string_view kIdPrefix = "nexus-reconnect-";

    // A line of Muse's. True: it was about the link, and is no event of any turn. What it is answered goes to replies, and
    // what the server's log says to log.
    bool on_line(const JsonValue& doc, std::vector<std::string>& replies, std::vector<std::string>& log);

    State state() const { return state_; }
    bool down() const { return state_ == State::Down; }
    int tries() const { return tries_; }
    std::uint64_t asked() const { return asked_; }
    const std::string& cause() const { return cause_; }
    // The line the AI has not been given yet; "" for none. Taken once.
    const std::string& note() const { return note_; }
    std::string take_note() { return std::exchange(note_, {}); }

    static std::string reconnected_note(std::string_view cause);
    static std::string new_host_note(std::string_view cause);

private:
    void ask(std::vector<std::string>& replies);
    void give_up(const std::string& why, std::vector<std::string>& log);

    State state_ = State::Up;
    int tries_ = 0;           // refused reconnects since the link was last up
    std::uint64_t asked_ = 0;  // the number of the latest request
    std::string cause_, session_, server_, note_;
};

// An MCP answer to a tools/call with note as one more text of its result, or behind the words of its error.
std::string with_tool_note(std::string reply, std::string_view note);

}  // namespace nexus::app::drivers
