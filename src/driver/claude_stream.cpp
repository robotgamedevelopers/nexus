// TRACER BULLET, NOT THE PRODUCT: see claude_stream.h. Model: models/ClaudeStream.tla.

#include "driver/claude_stream.h"

#include <memory>
#include <utility>
#include <variant>

#include "pr/json.h"

namespace nexus::driver::claude {

namespace {

PrStringView pr(std::string_view s) { return PrStringView{s.data(), s.size()}; }

using Json = std::unique_ptr<PrJson, decltype(&prJsonDestroy)>;
using Writer = std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)>;

Json parse(std::string_view text) {
    Json doc(prJsonCreate(), prJsonDestroy);
    if (!prJsonParse(doc.get(), pr(text), nullptr) || prJsonKind(doc.get(), 0) != PrJsonKind_Object) doc.reset();
    return doc;
}

Writer writer() { return Writer(prJsonWriterCreate(), prJsonWriterDestroy); }

std::string text(const Writer& w) {
    const PrStringView t = prJsonWriterText(w.get());
    return std::string(t.data, t.size);
}

PrJsonValueIndex member(const PrJson* d, PrJsonValueIndex object, std::string_view key) {
    if (object == kPrJsonMissing || prJsonKind(d, object) != PrJsonKind_Object) return kPrJsonMissing;
    return prJsonMember(d, object, pr(key));
}

// The string at `index`, or empty when it is missing or not a string.
std::string_view string(const PrJson* d, PrJsonValueIndex index) {
    if (index == kPrJsonMissing || prJsonKind(d, index) != PrJsonKind_String) return {};
    const PrStringView s = prJsonString(d, index);
    return std::string_view(s.data, s.size);
}

std::string_view field(const PrJson* d, PrJsonValueIndex object, std::string_view key) {
    return string(d, member(d, object, key));
}

bool isTrue(const PrJson* d, PrJsonValueIndex index) {
    return index != kPrJsonMissing && prJsonKind(d, index) == PrJsonKind_True;
}

std::optional<std::uint64_t> whole(const PrJson* d, PrJsonValueIndex index) {
    if (index == kPrJsonMissing || prJsonKind(d, index) != PrJsonKind_Number) return std::nullopt;
    const double v = prJsonNumber(d, index, -1);
    if (!(v >= 0) || v > double(kMaxInteger) || v != double(std::uint64_t(v))) return std::nullopt;
    return std::uint64_t(v);
}

// A message from the top-level agent (not a sub-agent's): parent_tool_use_id null or absent.
bool topLevel(const PrJson* d) {
    const PrJsonValueIndex p = member(d, 0, "parent_tool_use_id");
    return p == kPrJsonMissing || prJsonKind(d, p) == PrJsonKind_Null;
}

// One line, no control characters, at most 200 bytes (cut at a character boundary), as the protocol's tool summary.
std::string oneLine(std::string_view s) {
    std::string out;
    for (unsigned char c : s) {
        if (out.size() >= 200 && (c & 0xC0) != 0x80) break;
        out.push_back(c < 0x20 || c == 0x7F ? ' ' : char(c));
    }
    return out;
}

} // namespace

Stream::Stream(Table table) : table_(std::move(table)) {}

std::string Stream::nextId() { return "nexus-" + std::to_string(++ids_); }

void Stream::start(Output& out) {
    out.toServer.push_back(Hello{kProtocolVersion, "claude", {}});
    initId_ = nextId();
    Json body = parse(table_.initialize);
    auto w = writer();
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("request_id"));
    prJsonWriterString(w.get(), pr(initId_));
    prJsonWriterKey(w.get(), pr("type"));
    prJsonWriterString(w.get(), pr("control_request"));
    prJsonWriterKey(w.get(), pr("request"));
    if (body) {
        prJsonWriterValue(w.get(), body.get(), 0);
    } else {
        prJsonWriterBeginObject(w.get());
        prJsonWriterKey(w.get(), pr("subtype"));
        prJsonWriterString(w.get(), pr("initialize"));
        prJsonWriterEndObject(w.get());
    }
    prJsonWriterEndObject(w.get());
    out.toClaude.push_back(text(w));
}

void Stream::refuse(const std::string& cause, std::optional<std::uint64_t> turn, Output& out) {
    out.toServer.push_back(Error{cause, "This is nexus-server's bug: report it.", turn, ErrorCode::Protocol});
    out.closeClaude = true;
    out.exit = true;
    out.status = 2;
    ended_ = true;
}

void Stream::fromServer(const Decoded<ServerMessage>& item, Output& out, std::string_view line) {
    if (ended_) return;
    if (!item.message) {
        std::optional<std::uint64_t> turn;
        if (Json doc = parse(line)) {
            turn = whole(doc.get(), member(doc.get(), 0, "turn"));
            if (turn == 0u) turn.reset();
        }
        refuse("nexus-server wrote a line the driver cannot read: " + item.error, turn, out);
        return;
    }
    const ServerMessage& m = *item.message;
    if (const auto* send = std::get_if<Send>(&m)) {
        if (open_ != 0) {
            refuse("nexus-server sent turn " + std::to_string(send->turn) + " while turn " + std::to_string(open_) +
                " is open", send->turn, out);
            return;
        }
        if (send->turn <= last_) {
            refuse("nexus-server sent turn " + std::to_string(send->turn) + " after turn " + std::to_string(last_),
                send->turn, out);
            return;
        }
        open_ = last_ = send->turn;
        held_ = send->prompt;
        written_ = false;
        stopping_ = false;
        textOpen_ = false;
        if (initialized_) writePrompt(out);
    } else if (const auto* stop = std::get_if<Stop>(&m)) {
        if (stop->turn != open_ || open_ == 0 || stopping_) return;     // any other stop is ignored (rule 7)
        stopping_ = true;
        if (!written_) {
            // Claude never had the prompt: nothing runs, the turn ends here.
            finish(Outcome::Stopped, out);
            return;
        }
        interruptId_ = nextId();
        out.toClaude.push_back("{\"request_id\":\"" + interruptId_ +
            "\",\"type\":\"control_request\",\"request\":{\"subtype\":\"interrupt\"}}");
    } else if (std::holds_alternative<Steer>(m) || std::holds_alternative<FollowUp>(m)) {
        // The hello named neither: a steer or follow-up is the server's bug (docs/driver-protocol.md, "Refused").
        refuse("nexus-server wrote a steer or follow-up, which this driver's hello did not name", std::nullopt, out);
    }
    // settings, server, secret, bus-result and unknown kinds: the tracer skips them (a later layer takes each).
}

void Stream::writePrompt(Output& out) {
    auto w = writer();
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("type"));
    prJsonWriterString(w.get(), pr("user"));
    prJsonWriterKey(w.get(), pr("message"));
    prJsonWriterBeginObject(w.get());
    prJsonWriterKey(w.get(), pr("role"));
    prJsonWriterString(w.get(), pr("user"));
    prJsonWriterKey(w.get(), pr("content"));
    prJsonWriterString(w.get(), pr(held_));
    prJsonWriterEndObject(w.get());
    prJsonWriterKey(w.get(), pr("parent_tool_use_id"));
    prJsonWriterNull(w.get());
    prJsonWriterKey(w.get(), pr("session_id"));
    prJsonWriterString(w.get(), pr(""));
    prJsonWriterEndObject(w.get());
    out.toClaude.push_back(text(w));
    held_.clear();
    written_ = true;
}

void Stream::serverEnded(Output& out) {
    if (ended_) return;
    out.closeClaude = true;
    out.exit = true;
    out.status = 0;
    ended_ = true;
}

void Stream::closeText(Output& out) {
    if (!textOpen_) return;
    out.toServer.push_back(TextEnd{open_});
    textOpen_ = false;
}

void Stream::finish(Outcome outcome, Output& out) {
    closeText(out);
    out.toServer.push_back(Done{open_, outcome, std::nullopt, std::nullopt});
    open_ = 0;
    written_ = false;
    stopping_ = false;
    held_.clear();
}

void Stream::fromClaude(std::string_view line, Output& out) {
    if (ended_) return;
    Json doc = parse(line);
    if (!doc) return;                       // not a JSON object: Claude's own noise, never the protocol's
    const PrJson* d = doc.get();
    const std::string_view type = field(d, 0, "type");

    if (type == "control_request") {
        // Every request Claude makes is answered exactly once, at once (ClaudeStream.tla AnsweredOnce).
        const std::string_view id = field(d, 0, "request_id");
        const PrJsonValueIndex request = member(d, 0, "request");
        const std::string_view subtype = field(d, request, "subtype");
        auto w = writer();
        prJsonWriterBeginObject(w.get());
        prJsonWriterKey(w.get(), pr("type"));
        prJsonWriterString(w.get(), pr("control_response"));
        prJsonWriterKey(w.get(), pr("response"));
        prJsonWriterBeginObject(w.get());
        auto ok = [&] {
            prJsonWriterKey(w.get(), pr("subtype"));
            prJsonWriterString(w.get(), pr("success"));
            prJsonWriterKey(w.get(), pr("request_id"));
            prJsonWriterString(w.get(), pr(id));
            prJsonWriterKey(w.get(), pr("response"));
        };
        if (subtype == "can_use_tool") {
            // nexus runs bypassPermissions behind its wall: a call that still asks is allowed, input unchanged.
            ok();
            prJsonWriterBeginObject(w.get());
            prJsonWriterKey(w.get(), pr("behavior"));
            prJsonWriterString(w.get(), pr("allow"));
            const PrJsonValueIndex input = member(d, request, "input");
            if (input != kPrJsonMissing) {
                prJsonWriterKey(w.get(), pr("updatedInput"));
                prJsonWriterValue(w.get(), d, input);
            }
            prJsonWriterEndObject(w.get());
        } else if (subtype == "hook_callback") {
            // The tracer registers the wall's PreToolUse hook nowhere yet: whatever asks goes on.
            ok();
            prJsonWriterBeginObject(w.get());
            prJsonWriterKey(w.get(), pr("continue"));
            prJsonWriterBool(w.get(), true);
            prJsonWriterEndObject(w.get());
        } else if (subtype == "mcp_message") {
            // The tracer serves no tool: a JSON-RPC error for the call, so Claude's model sees why.
            const PrJsonValueIndex message = member(d, request, "message");
            ok();
            prJsonWriterBeginObject(w.get());
            prJsonWriterKey(w.get(), pr("mcp_response"));
            prJsonWriterBeginObject(w.get());
            prJsonWriterKey(w.get(), pr("jsonrpc"));
            prJsonWriterString(w.get(), pr("2.0"));
            prJsonWriterKey(w.get(), pr("id"));
            const PrJsonValueIndex rpcId = member(d, message, "id");
            if (rpcId == kPrJsonMissing) prJsonWriterNull(w.get());
            else prJsonWriterValue(w.get(), d, rpcId);
            prJsonWriterKey(w.get(), pr("error"));
            prJsonWriterBeginObject(w.get());
            prJsonWriterKey(w.get(), pr("code"));
            prJsonWriterNumber(w.get(), -32601);
            prJsonWriterKey(w.get(), pr("message"));
            prJsonWriterString(w.get(), pr("this driver serves no tools yet"));
            prJsonWriterEndObject(w.get());
            prJsonWriterEndObject(w.get());
            prJsonWriterEndObject(w.get());
        } else {
            prJsonWriterKey(w.get(), pr("subtype"));
            prJsonWriterString(w.get(), pr("error"));
            prJsonWriterKey(w.get(), pr("request_id"));
            prJsonWriterString(w.get(), pr(id));
            prJsonWriterKey(w.get(), pr("error"));
            prJsonWriterString(w.get(), pr("nexus does not answer " + std::string(subtype)));
        }
        prJsonWriterEndObject(w.get());
        prJsonWriterEndObject(w.get());
        out.toClaude.push_back(text(w));
        ++answered_;
        return;
    }

    if (type == "control_response") {
        const PrJsonValueIndex response = member(d, 0, "response");
        const std::string_view id = field(d, response, "request_id");
        if (id == initId_ && !initialized_) {
            if (field(d, response, "subtype") != "success") {
                out.toServer.push_back(Error{"Claude refused nexus's initialize: " +
                    std::string(field(d, response, "error")), "Check the Claude program in the drivers file.",
                    open_ == 0 ? std::nullopt : std::optional<std::uint64_t>(open_), ErrorCode::Harness});
                out.closeClaude = true;
                out.exit = true;
                out.status = 1;
                ended_ = true;
                return;
            }
            initialized_ = true;
            if (open_ != 0 && !written_ && !stopping_) writePrompt(out);
        }
        // An interrupt's answer changes nothing here: the turn ends at its result.
        return;
    }

    if (type == "system" && field(d, 0, "subtype") == "init") {
        const std::string_view session = field(d, 0, "session_id");
        if (!session.empty() && session != session_) {
            session_ = std::string(session);
            out.toServer.push_back(Session{session_});
        }
        const std::string_view source = field(d, 0, "apiKeySource");
        out.toServer.push_back(Credential{source == "none" ? Billing::Subscription : Billing::ApiKey, {}});
        return;
    }

    if (open_ == 0 || !written_) return;   // a turn Claude began itself (a wake) is a later layer's

    if (type == "stream_event" && topLevel(d)) {
        const PrJsonValueIndex event = member(d, 0, "event");
        const std::string_view kind = field(d, event, "type");
        if (kind == "content_block_delta") {
            const PrJsonValueIndex delta = member(d, event, "delta");
            if (field(d, delta, "type") == "text_delta") {
                const std::string_view t = field(d, delta, "text");
                if (!t.empty()) {
                    out.toServer.push_back(Text{open_, std::string(t)});
                    textOpen_ = true;
                }
            }
        } else if (kind == "content_block_stop" || kind == "message_stop") {
            closeText(out);
        }
        return;
    }

    if (type == "assistant" && topLevel(d)) {
        const PrJsonValueIndex content = member(d, member(d, 0, "message"), "content");
        if (content == kPrJsonMissing || prJsonKind(d, content) != PrJsonKind_Array) return;
        for (std::uint32_t i = 0; i < prJsonCount(d, content); ++i) {
            const PrJsonValueIndex block = prJsonElement(d, content, i);
            const std::string_view bt = field(d, block, "type");
            if (bt != "tool_use" && bt != "server_tool_use" && bt != "mcp_tool_use") continue;
            const std::string name = oneLine(field(d, block, "name"));
            if (name.empty()) continue;
            const PrJsonValueIndex input = member(d, block, "input");
            std::string summary = name;
            for (const std::string& key : table_.summaryKeys) {
                const std::string_view v = field(d, input, key);
                if (!v.empty()) {
                    summary = oneLine(v);
                    break;
                }
            }
            closeText(out);
            out.toServer.push_back(Tool{open_, name, summary});
        }
        return;
    }

    if (type == "result") {
        const bool error = isTrue(d, member(d, 0, "is_error")) || field(d, 0, "subtype") != "success";
        Usage usage;
        const PrJsonValueIndex u = member(d, 0, "usage");
        usage.input = whole(d, member(d, u, "input_tokens"));
        usage.output = whole(d, member(d, u, "output_tokens"));
        usage.cacheRead = whole(d, member(d, u, "cache_read_input_tokens"));
        usage.cacheWrite = whole(d, member(d, u, "cache_creation_input_tokens"));
        std::optional<double> cost;
        const PrJsonValueIndex c = member(d, 0, "total_cost_usd");
        if (c != kPrJsonMissing && prJsonKind(d, c) == PrJsonKind_Number && prJsonNumber(d, c, -1) >= 0)
            cost = prJsonNumber(d, c, 0);
        Outcome outcome = Outcome::Ok;
        if (stopping_) {
            outcome = Outcome::Stopped;
        } else if (error) {
            closeText(out);
            out.toServer.push_back(Error{"Claude ended the turn with an error (" +
                std::string(field(d, 0, "subtype")) + ")", "Send the prompt again.", open_, ErrorCode::Harness});
            outcome = Outcome::Error;
        }
        closeText(out);
        out.toServer.push_back(Done{open_, outcome, cost,
            usage == Usage{} ? std::nullopt : std::optional<Usage>(usage)});
        open_ = 0;
        written_ = false;
        stopping_ = false;
        return;
    }
}

void Stream::claudeEnded(Output& out) {
    if (ended_) return;
    out.toServer.push_back(Error{"Claude exited", "Send the prompt again; nexus starts Claude again.",
        open_ == 0 ? std::nullopt : std::optional<std::uint64_t>(open_), ErrorCode::Harness});
    out.exit = true;
    out.status = 1;
    ended_ = true;
}

} // namespace nexus::driver::claude
