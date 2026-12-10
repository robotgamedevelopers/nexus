#pragma once

// The game MCP server's request path, without sockets: an HTTP/1.1 request parser and the MCP handler (streamable
// HTTP, JSON responses only) that serves exactly the host-registered tools. mcp_listener.cpp feeds it bytes from
// 127.0.0.1; unit tests feed it bytes directly.
//
// A request is refused, before any JSON is read, when it carries an Origin header (403: browsers), a Host other than
// 127.0.0.1:<port> or localhost:<port> (403: DNS rebinding), or no `Authorization: Bearer <the session's bearer>`
// (401, compared in constant time). Only POST /mcp is served; GET (a server stream) and DELETE answer 405.

#include "nexus_host.h"
#include "outbox.h"

#include "json.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::embed {

using app::drivers::JsonValue;
using app::drivers::Status;

inline constexpr std::size_t kMaxHeaderBytes = 16u * 1024u;
inline constexpr std::size_t kMaxBodyBytes = 4u * 1024u * 1024u;
inline constexpr std::size_t kMaxReplyBytes = 4u * 1024u * 1024u;

struct HttpRequest {
    std::string method;
    std::string target;
    std::string version;                       // "HTTP/1.1"
    std::map<std::string, std::string> headers; // names lower-cased; a repeated header is refused
    std::string body;
};

class HttpRequestParser {
public:
    enum class State { NeedMore, Done, Error };

    // Feeds bytes; once Done, request() is the request and leftover() any bytes past it (a pipelined next request).
    State feed(std::string_view bytes);
    const HttpRequest& request() const { return req_; }
    std::string take_leftover();
    int error_status() const { return error_status_; } // 400, 413, 431 or 501
    const std::string& error() const { return error_; }
    void reset();

private:
    State fail(int status, std::string why);
    State parse_head();
    State parse_body();

    enum class Phase { Head, Body, Chunked, Done, Error } phase_ = Phase::Head;
    std::string buf_;
    HttpRequest req_;
    std::size_t body_len_ = 0;
    int error_status_ = 0;
    std::string error_;
};

struct HttpResponse {
    int status = 200;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::string serialize(bool keep_alive) const;
};

struct ToolEntry {
    std::string name;
    std::string description;
    JsonValue input_schema;
    nxe_tool_kind kind = NXE_TOOL_OBSERVE;
    nxe_observe_fn observe = nullptr;
    nxe_decide_fn decide = nullptr;
    void* user = nullptr;
};

// Validates a host's tool definitions and copies them (schema parsed, an object with "type":"object").
app::drivers::Status copy_tools(const nxe_tool_def* tools, std::size_t n, std::vector<ToolEntry>& out);

using EventSink = std::function<void(nxe_event_kind kind, nxe_status status, std::string text)>;

class McpCore {
public:
    McpCore(std::vector<ToolEntry> tools, std::string bearer, std::string mcp_session_id, Outbox* outbox,
            EventSink sink);

    void set_port(std::uint16_t port) { port_ = port; }
    std::uint16_t port() const { return port_; }
    const std::vector<ToolEntry>& tools() const { return tools_; }

    HttpResponse handle(const HttpRequest& req);

    // The in-process path of nexus_api.session_call_tool: a tools/call request built with the session's own bearer
    // and Host and run through handle(). Returns the JSON-RPC response body.
    std::string call_in_process(std::string_view name, std::string_view args_json);

private:
    HttpResponse refuse(int status, std::string why, bool report = true);
    JsonValue dispatch(const JsonValue& msg, bool& is_notification);
    JsonValue tools_call(const JsonValue& params, const JsonValue& id, bool& is_error_response);

    std::vector<ToolEntry> tools_;
    std::string bearer_;
    std::string mcp_session_id_;
    Outbox* outbox_;
    EventSink sink_;
    std::uint16_t port_ = 0;
};

bool constant_time_equal(std::string_view a, std::string_view b);
const char* status_name(nxe_status s);

} // namespace nexus::embed
