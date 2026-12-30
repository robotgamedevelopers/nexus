#pragma once

// Muse's connection to its nexus tools, kept up for the life of its host, as v1's ToolLink does
// (drivers/rpc/nexus_rpc/tool_link.py; the words in tests/driver/tool_link_cases.json). Muse ends the connection to an MCP
// server when one call passes its own limit (3 minutes in 1.4.25), says mcpServer/forfeited, and reconnects only when told
// by mcpServer/reconnect. Untold, every nexus tool of the AI answers that the connection is closed, in every later turn.
//   - a forfeit is answered with a reconnect at once, a refused one asked again kRetries times;
//   - then the link is down, and the next turn starts a new host, if this one has had a turn
//     (sessions.cpp replace_host_without_tools); so it does when a request has had no answer for kAnswerMs, where v1 waits
//     for ever;
//   - the AI is told once, with its next tool result: what dropped, and how it came back.
// Only the root session's nexus server is the AI's tools: another server, or a sub-agent's session, is asked back in the
// same way and says nothing of the link, where v1 takes any for it. Only the answer to the latest request counts: a forfeit
// since has overtaken an older one.
// The model is models/MuseToolLink.tla, bound to this code by tests/tool_link_walk.cpp.
// A connection that ends with no notice is told by the server's end of it (ended), for Codex, Grok and Antigravity: they say
// nothing when it goes, and have no request that brings it back in the same process, so the link is down at once.
// Not here: one that ends so on Muse or Claude (tool_link.py closed, dropped; drivers/claude/src/tool-link.ts).

#include "json.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

// What the AI is to be told. Every answer of the broker's to a tool call offers it until one has carried it. nexus cannot see
// an answer thrown away: a call the person's stop or Muse's cancel ended can carry it to nobody.
struct ToolNote {
    std::string text;
    bool given = false;
};

class ToolLink {
public:
    enum class State : std::uint8_t { Up, Reconnecting, Down };
    static constexpr int kRetries = 2;
    static constexpr std::uint64_t kAnswerMs = 45'000;
    static constexpr std::string_view kIdPrefix = "nexus-reconnect-";
    static constexpr std::string_view kOtherPrefix = "nexus-reconnect-other-";
    static constexpr std::string_view kServer = "nexus";

    // A line of Muse's. True: it was about the link, and is no event of any turn. What it is answered goes to replies, and
    // what the server's log says to log.
    // root: the AI's own session, "" before it is known.
    bool on_line(const JsonValue& doc, std::string_view root, std::uint64_t now_ms, std::vector<std::string>& replies,
                 std::vector<std::string>& log);

    // The last connection of the harness's to its tools ended while it runs on (v1 ToolLink.closed, dropped).
    // by_nexus: nexus's own side ended it.
    void ended(std::string_view harness, std::string_view cause, bool by_nexus, std::vector<std::string>& log);

    State state() const { return state_; }
    bool down() const { return state_ == State::Down; }
    // Down, or asked back and not answered in time.
    bool lost(std::uint64_t now_ms) const {
        return down() || (state_ == State::Reconnecting && now_ms >= asked_ms_ + kAnswerMs);
    }
    int tries() const { return tries_; }
    std::uint64_t asked() const { return asked_; }
    const std::string& cause() const { return cause_; }
    // The last note, given or not; null when the link never came back on this host.
    const std::shared_ptr<ToolNote>& note() const { return note_; }

    static std::string reconnected_note(std::string_view cause);
    static std::string new_host_note(std::string_view cause);

private:
    struct Other {
        std::string session, server;
        int tries = 0;
    };
    static constexpr std::size_t kMaxOthers = 32;  // asked and not answered; one more is only logged

    void ask(std::uint64_t now_ms, std::vector<std::string>& replies);
    void ask_other(Other other, std::vector<std::string>& replies, std::vector<std::string>& log);
    void give_up(const std::string& why, std::vector<std::string>& log, std::string_view harness = "muse");

    State state_ = State::Up;
    int tries_ = 0;            // refused reconnects since the link was last up
    std::uint64_t asked_ = 0;  // the number of the latest request
    std::uint64_t asked_ms_ = 0;
    std::string cause_, session_, server_;
    std::shared_ptr<ToolNote> note_;
    std::map<std::string, Other> others_;  // by the id they were asked with
    std::uint64_t others_asked_ = 0;
};

// Adds note to an MCP answer to a tools/call: one more text of its result, or behind the words of its error. False, and the
// answer untouched, when it has neither.
bool join_tool_note(std::string& reply, std::string_view note);

}  // namespace nexus::app::drivers
