// The native Claude driver's stream (src/driver/claude_stream.h, a tracer), as a pure state machine: no process, no
// time, no socket. The replay walks the wire the Agent SDK and the claude CLI spoke on mini-m5
// (fixtures/claude-2.1.322-wire.txt: `>` from the SDK to Claude, `<` from Claude, `#` the recorder's notes): Claude's
// lines are fed to the stream, the server's sends and stop where the SDK's prompts and interrupt were, and what the
// stream writes to Claude is held against what the SDK wrote. Unit.
//
//   driver_claude_stream_test <group> <fixture>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "driver/claude_stream.h"

namespace {

using namespace nexus::driver;
using claude::Output;
using claude::Stream;
using claude::Table;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string fixture;

Table table() {
    return Table{"{\"subtype\":\"initialize\"}",
        {"command", "file_path", "notebook_path", "path", "pattern", "url", "query", "description", "prompt"}};
}

Decoded<ServerMessage> server(const ServerMessage& m) { return Decoded<ServerMessage>{m, {}}; }

std::string between(const std::string& s, const std::string& key) {
    const std::string open = "\"" + key + "\":\"";
    const auto at = s.find(open);
    if (at == std::string::npos) return {};
    const auto from = at + open.size();
    return s.substr(from, s.find('"', from) - from);
}

void replace(std::string& s, const std::string& from, const std::string& to) {
    for (auto at = s.find(from); !from.empty() && at != std::string::npos; at = s.find(from, at + to.size()))
        s.replace(at, from.size(), to);
}

struct Wire {
    char dir;
    std::string line;
};

std::vector<Wire> load() {
    std::vector<Wire> out;
    std::ifstream in(fixture);
    std::string l;
    while (std::getline(in, l))
        if (l.size() > 2) out.push_back({l[0], l.substr(2)});
    return out;
}

template <class T>
std::vector<T> all(const std::vector<DriverMessage>& ms) {
    std::vector<T> out;
    for (const auto& m : ms)
        if (const T* t = std::get_if<T>(&m)) out.push_back(*t);
    return out;
}

// The recorded wire, replayed: the stream answers every control request Claude made, with the SDK's own answer where
// the SDK's came from no tool of its own (the hook); writes the prompts and the interrupt as the SDK did; and gives the
// server the turn: its session, its tools, its text, done ok; then the second turn done stopped.
void replay() {
    const std::vector<Wire> wire = load();
    CHECK(wire.size() > 40);
    const std::string recordedInit = between(wire[0].line, "request_id");
    std::string recordedInterrupt;
    for (const auto& w : wire)
        if (w.dir == '>' && w.line.find("\"subtype\":\"interrupt\"") != std::string::npos)
            recordedInterrupt = between(w.line, "request_id");
    CHECK(!recordedInit.empty() && !recordedInterrupt.empty());

    Stream s(table());
    Output start;
    s.start(start);
    CHECK(start.toServer.size() == 1 && std::holds_alternative<Hello>(start.toServer[0]));
    CHECK(start.toClaude.size() == 1 &&
        start.toClaude[0] == "{\"request_id\":\"nexus-1\",\"type\":\"control_request\",\"request\":{\"subtype\":\"initialize\"}}");

    std::vector<DriverMessage> toServer;
    std::vector<std::string> written;   // every line the stream wrote to Claude after its initialize
    std::uint64_t turn = 0;
    bool promptHeld = false;
    for (std::size_t i = 1; i < wire.size(); ++i) {
        const Wire& w = wire[i];
        Output o;
        if (w.dir == '>' && w.line.find("\"type\":\"user\"") != std::string::npos) {
            // Where the SDK wrote a prompt, the server sends one.
            const std::string prompt = between(w.line, "content");
            s.fromServer(server(Send{++turn, prompt}), o);
            if (s.initialized()) {
                CHECK(o.toClaude.size() == 1 && o.toClaude[0] == w.line);
            } else {
                CHECK(o.toClaude.empty());      // held until Claude answers initialize
                promptHeld = true;
            }
        } else if (w.dir == '#' && w.line == "interrupt") {
            s.fromServer(server(Stop{turn}), o);
            std::string expect;
            for (std::size_t j = i + 1; j < wire.size() && expect.empty(); ++j)
                if (wire[j].dir == '>') expect = wire[j].line;
            replace(expect, recordedInterrupt, "nexus-2");
            CHECK(o.toClaude.size() == 1 && o.toClaude[0] == expect);
            CHECK(s.stopping());
        } else if (w.dir == '<') {
            std::string line = w.line;
            replace(line, recordedInit, "nexus-1");
            replace(line, recordedInterrupt, "nexus-2");
            const bool wasInit = s.initialized();
            s.fromClaude(line, o);
            if (!wasInit && s.initialized() && promptHeld) {
                std::string prompt;
                for (std::size_t j = 0; j < wire.size() && prompt.empty(); ++j)
                    if (wire[j].dir == '>' && wire[j].line.find("\"type\":\"user\"") != std::string::npos)
                        prompt = wire[j].line;
                CHECK(o.toClaude.size() == 1 && o.toClaude[0] == prompt);
                promptHeld = false;
            }
            if (line.find("\"type\":\"control_request\"") != std::string::npos) {
                // Answered once, at once, naming Claude's request.
                CHECK(o.toClaude.size() == 1);
                const std::string id = between(line, "request_id");
                CHECK(!o.toClaude.empty() && between(o.toClaude[0], "request_id") == id);
                CHECK(!o.toClaude.empty() && o.toClaude[0].find("\"type\":\"control_response\"") == 1);
                if (line.find("\"subtype\":\"hook_callback\"") != std::string::npos && i + 1 < wire.size())
                    CHECK(!o.toClaude.empty() && wire[i + 1].dir == '>' && o.toClaude[0] == wire[i + 1].line);
            }
        }
        for (auto& l : o.toClaude) written.push_back(l);
        for (auto& m : o.toServer) toServer.push_back(m);
        CHECK(!o.exit);
    }
    CHECK(!promptHeld);
    CHECK(s.openTurn() == 0);
    CHECK(s.answered() == 3);   // two PreToolUse hooks and the MCP call

    const auto sessions = all<Session>(toServer);
    CHECK(sessions.size() == 1 && sessions[0].id == "d204383f-d396-47aa-98fc-9fb5bd133cbd");
    const auto credentials = all<Credential>(toServer);
    CHECK(!credentials.empty() && credentials[0].billing == Billing::ApiKey);   // the recording ran on a fake key
    const auto tools = all<Tool>(toServer);
    CHECK(tools.size() == 2);
    CHECK(tools.size() == 2 && tools[0] == (Tool{1, "mcp__nexus__nexus_echo", "mcp__nexus__nexus_echo"}));
    CHECK(tools.size() == 2 && tools[1] == (Tool{1, "Bash", "echo hi"}));
    const auto texts = all<Text>(toServer);
    CHECK(texts.size() == 1 && texts[0] == (Text{1, "done one"}));
    CHECK(all<TextEnd>(toServer).size() == 1);
    const auto dones = all<Done>(toServer);
    CHECK(dones.size() == 2);
    if (dones.size() == 2) {
        CHECK(dones[0].turn == 1 && dones[0].outcome == Outcome::Ok);
        CHECK(dones[0].sessionCostUsd.has_value() && *dones[0].sessionCostUsd > 0);
        CHECK(dones[0].usage.has_value() && dones[0].usage->input == 3u && dones[0].usage->output == 3u);
        CHECK(dones[1].turn == 2 && dones[1].outcome == Outcome::Stopped);
    }
    CHECK(all<Error>(toServer).empty());
    // Nothing of a turn after its done (rule 5): the last message of turn 1 is its done.
    std::size_t lastOfOne = 0, doneOfOne = 0;
    for (std::size_t i = 0; i < toServer.size(); ++i) {
        std::visit([&](const auto& m) {
            if constexpr (requires { m.turn; }) {
                if constexpr (std::is_same_v<std::decay_t<decltype(m.turn)>, std::uint64_t>)
                    if (m.turn == 1) lastOfOne = i;
            }
        }, toServer[i]);
        if (const Done* d = std::get_if<Done>(&toServer[i]); d && d->turn == 1) doneOfOne = i;
    }
    CHECK(lastOfOne == doneOfOne);
}

Stream ready(Output& o) {
    Stream s(table());
    s.start(o);
    s.fromClaude("{\"type\":\"control_response\",\"response\":{\"subtype\":\"success\",\"request_id\":\"nexus-1\","
                 "\"response\":{}}}", o);
    CHECK(s.initialized());
    return s;
}

// Rule 4: a send while a turn is open, or not above the last turn, is the server's bug: one protocol error with the
// line's turn, Claude closed, and an exit other than 0.
void refusals() {
    {
        Output o;
        Stream s = ready(o);
        Output a, b;
        s.fromServer(server(Send{3, "one"}), a);
        CHECK(a.toClaude.size() == 1 && !a.exit);
        s.fromServer(server(Send{4, "two"}), b);
        const auto errors = all<Error>(b.toServer);
        CHECK(errors.size() == 1 && errors[0].code == ErrorCode::Protocol && errors[0].turn == 4u);
        CHECK(b.exit && b.status != 0 && b.closeClaude && b.toClaude.empty());
    }
    {
        Output o;
        Stream s = ready(o);
        Output a, b;
        s.fromServer(server(Send{5, "one"}), a);
        s.fromClaude("{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false}", a);
        CHECK(all<Done>(a.toServer).size() == 1);
        s.fromServer(server(Send{5, "again"}), b);
        CHECK(all<Error>(b.toServer).size() == 1 && b.exit && b.status != 0);
    }
    {
        Output o;
        Stream s = ready(o);
        Output a;
        s.fromServer(Decoded<ServerMessage>{std::nullopt, "line 1: not JSON"}, a, "nope");
        const auto errors = all<Error>(a.toServer);
        CHECK(errors.size() == 1 && errors[0].code == ErrorCode::Protocol && !errors[0].turn);
        CHECK(a.exit && a.status != 0);
    }
    {
        // A known kind with a field missing: the error carries the turn the line names (rule 4).
        Output o;
        Stream s = ready(o);
        Output a;
        const std::string line = "{\"kind\":\"send\",\"turn\":7}";
        s.fromServer(decodeServerMessage(line), a, line);
        const auto errors = all<Error>(a.toServer);
        CHECK(errors.size() == 1 && errors[0].code == ErrorCode::Protocol && errors[0].turn == 7u);
        CHECK(a.exit && a.status != 0);
    }
}

// A stop before Claude answered initialize: the prompt was never written, so the turn ends stopped at once and the
// prompt never goes. A stop of no open turn, or a second stop, does nothing (rule 7).
void stops() {
    Stream s(table());
    Output o;
    s.start(o);
    Output a, b, c, d;
    s.fromServer(server(Stop{1}), a);
    CHECK(a.toClaude.empty() && a.toServer.empty());
    s.fromServer(server(Send{1, "held"}), b);
    CHECK(b.toClaude.empty());
    s.fromServer(server(Stop{1}), c);
    const auto dones = all<Done>(c.toServer);
    CHECK(dones.size() == 1 && dones[0].outcome == Outcome::Stopped && c.toClaude.empty());
    s.fromClaude("{\"type\":\"control_response\",\"response\":{\"subtype\":\"success\",\"request_id\":\"nexus-1\"}}", d);
    CHECK(s.initialized() && d.toClaude.empty());

    Output e, f, g;
    s.fromServer(server(Send{2, "go"}), e);
    CHECK(e.toClaude.size() == 1);
    s.fromServer(server(Stop{2}), f);
    CHECK(f.toClaude.size() == 1 && f.toClaude[0].find("\"subtype\":\"interrupt\"") != std::string::npos);
    s.fromServer(server(Stop{2}), g);
    CHECK(g.toClaude.empty() && g.toServer.empty());   // one interrupt per stop of the open turn
}

// Every control request Claude makes is answered exactly once: a permission is allowed with its input, an MCP call
// gets a JSON-RPC answer with the call's id, and a subtype nexus does not take is refused, never left hanging.
void controls() {
    Output o;
    Stream s = ready(o);
    Output a, b, c;
    s.fromClaude("{\"type\":\"control_request\",\"request_id\":\"r1\",\"request\":{\"subtype\":\"can_use_tool\","
                 "\"tool_name\":\"Bash\",\"input\":{\"command\":\"ls\"}}}", a);
    CHECK(a.toClaude.size() == 1 && a.toClaude[0] ==
        "{\"type\":\"control_response\",\"response\":{\"subtype\":\"success\",\"request_id\":\"r1\",\"response\":"
        "{\"behavior\":\"allow\",\"updatedInput\":{\"command\":\"ls\"}}}}");
    s.fromClaude("{\"type\":\"control_request\",\"request_id\":\"r2\",\"request\":{\"subtype\":\"mcp_message\","
                 "\"server_name\":\"nexus\",\"message\":{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\"}}}", b);
    CHECK(b.toClaude.size() == 1 && b.toClaude[0].find("\"request_id\":\"r2\"") != std::string::npos &&
        b.toClaude[0].find("\"id\":7") != std::string::npos);
    s.fromClaude("{\"type\":\"control_request\",\"request_id\":\"r3\",\"request\":{\"subtype\":\"elicitation\"}}", c);
    CHECK(c.toClaude.size() == 1 && c.toClaude[0].find("\"subtype\":\"error\",\"request_id\":\"r3\"") !=
        std::string::npos);
    CHECK(s.answered() == 3);
}

// Claude exiting is a harness error, with the open turn, and the driver ends (owing no done: the server cuts it).
void exits() {
    Output o;
    Stream s = ready(o);
    Output a, b;
    s.fromServer(server(Send{1, "go"}), a);
    s.claudeEnded(b);
    const auto errors = all<Error>(b.toServer);
    CHECK(errors.size() == 1 && errors[0].code == ErrorCode::Harness && errors[0].turn == 1u);
    CHECK(all<Done>(b.toServer).empty() && b.exit && b.status != 0);
}

struct Group {
    const char* name;
    void (*run)();
};

const Group kGroups[] = {{"replay", replay}, {"refusals", refusals}, {"stops", stops}, {"controls", controls},
    {"exits", exits}};

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: driver_claude_stream_test <group> <fixture>\n");
        return 2;
    }
    fixture = argv[2];
    bool ran = false;
    for (const Group& g : kGroups) {
        if (std::strcmp(argv[1], g.name) != 0) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "driver_claude_stream_test: no group %s\n", argv[1]);
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "driver_claude_stream_test %s: %d check(s) failed\n", argv[1], failures);
        return 1;
    }
    std::printf("driver_claude_stream_test %s: ok\n", argv[1]);
    return 0;
}
