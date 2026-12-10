#include "mcp_core.h"

#include "game_launch.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>

namespace nexus::embed {

using app::drivers::parse_json;
using app::drivers::Status;

namespace {

constexpr const char* kProtocolVersions[] = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
constexpr const char* kDefaultProtocol = "2025-06-18";

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    return std::string(s.substr(a, b - a));
}

bool is_token_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || std::strchr("!#$%&'*+-.^_`|~", c) != nullptr;
}

const char* reason(int status) {
    switch (status) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 406: return "Not Acceptable";
        case 413: return "Content Too Large";
        case 415: return "Unsupported Media Type";
        case 431: return "Request Header Fields Too Large";
        case 501: return "Not Implemented";
        default: return "Error";
    }
}

JsonValue rpc_error(const JsonValue& id, int code, std::string message) {
    JsonValue::Object err;
    err["code"] = code;
    err["message"] = std::move(message);
    JsonValue::Object root;
    root["jsonrpc"] = "2.0";
    root["id"] = id;
    root["error"] = JsonValue(std::move(err));
    return JsonValue(std::move(root));
}

JsonValue rpc_result(const JsonValue& id, JsonValue result) {
    JsonValue::Object root;
    root["jsonrpc"] = "2.0";
    root["id"] = id;
    root["result"] = std::move(result);
    return JsonValue(std::move(root));
}

JsonValue text_result(std::string text, bool is_error) {
    JsonValue::Object item;
    item["type"] = "text";
    item["text"] = std::move(text);
    JsonValue::Object res;
    res["content"] = JsonValue(JsonValue::Array{JsonValue(std::move(item))});
    res["isError"] = is_error;
    return JsonValue(std::move(res));
}

struct ReplyBuf {
    std::string bytes;
    bool overflow = false;
};

void reply_write(void* ctx, const char* utf8, std::size_t len) {
    auto* r = static_cast<ReplyBuf*>(ctx);
    if (!utf8 || r->overflow) return;
    if (r->bytes.size() + len > kMaxReplyBytes) {
        r->overflow = true;
        return;
    }
    r->bytes.append(utf8, len);
}

} // namespace

bool constant_time_equal(std::string_view a, std::string_view b) {
    // The length is not secret (a bearer's length is fixed); the bytes are compared without an early exit.
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff = static_cast<unsigned char>(diff | (static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i])));
    }
    return diff == 0;
}

const char* status_name(nxe_status s) {
    switch (s) {
        case NXE_OK: return "ok";
        case NXE_BAD_ARG: return "bad argument";
        case NXE_NO_MEMORY: return "out of memory";
        case NXE_STATE: return "not allowed in this state";
        case NXE_SIGNED_OUT: return "signed out";
        case NXE_GRANT_INVALID: return "grant invalid";
        case NXE_HARNESS_MISSING: return "harness missing";
        case NXE_WALL_UNAVAILABLE: return "wall unavailable";
        case NXE_TOOLS_UNEXPECTED: return "tools unexpected";
        case NXE_SPAWN: return "spawn failed";
        case NXE_TIMED_OUT: return "timed out";
        case NXE_TOOL_ERROR: return "tool error";
        case NXE_FULL: return "full";
        case NXE_EMPTY: return "empty";
        case NXE_CLOSED: return "closed";
        case NXE_VERSION: return "ABI version mismatch";
        case NXE_IO: return "I/O error";
    }
    return "unknown status";
}

// ---- HTTP ----

void HttpRequestParser::reset() {
    phase_ = Phase::Head;
    req_ = HttpRequest{};
    body_len_ = 0;
    error_status_ = 0;
    error_.clear();
}

std::string HttpRequestParser::take_leftover() {
    std::string out = std::move(buf_);
    buf_.clear();
    return out;
}

HttpRequestParser::State HttpRequestParser::fail(int status, std::string why) {
    phase_ = Phase::Error;
    error_status_ = status;
    error_ = std::move(why);
    return State::Error;
}

HttpRequestParser::State HttpRequestParser::feed(std::string_view bytes) {
    if (phase_ == Phase::Error) return State::Error;
    if (phase_ == Phase::Done) return State::Done;
    buf_.append(bytes.data(), bytes.size());
    if (phase_ == Phase::Head) {
        const State s = parse_head();
        if (s != State::Done) return s;
    }
    return parse_body();
}

HttpRequestParser::State HttpRequestParser::parse_head() {
    const std::size_t end = buf_.find("\r\n\r\n");
    if (end == std::string::npos) {
        if (buf_.size() > kMaxHeaderBytes) return fail(431, "request head over 16 KiB");
        return State::NeedMore;
    }
    if (end > kMaxHeaderBytes) return fail(431, "request head over 16 KiB");
    const std::string head = buf_.substr(0, end);
    buf_.erase(0, end + 4);

    std::size_t line_end = head.find("\r\n");
    const std::string start = head.substr(0, line_end);
    const std::size_t sp1 = start.find(' ');
    const std::size_t sp2 = sp1 == std::string::npos ? std::string::npos : start.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) return fail(400, "malformed request line");
    req_.method = start.substr(0, sp1);
    req_.target = start.substr(sp1 + 1, sp2 - sp1 - 1);
    req_.version = start.substr(sp2 + 1);
    if (req_.method.empty() || !std::all_of(req_.method.begin(), req_.method.end(), is_token_char)) {
        return fail(400, "malformed method");
    }
    if (req_.version != "HTTP/1.1" && req_.version != "HTTP/1.0") return fail(400, "not HTTP/1.x");

    std::size_t pos = line_end == std::string::npos ? head.size() : line_end + 2;
    while (pos < head.size()) {
        std::size_t e = head.find("\r\n", pos);
        if (e == std::string::npos) e = head.size();
        const std::string line = head.substr(pos, e - pos);
        pos = e + 2;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) return fail(400, "malformed header line");
        const std::string name = lower(line.substr(0, colon));
        if (!std::all_of(name.begin(), name.end(), is_token_char)) return fail(400, "malformed header name");
        const std::string value = trim(std::string_view(line).substr(colon + 1));
        if (!req_.headers.emplace(name, value).second) return fail(400, "header " + name + " repeated");
    }

    const auto te = req_.headers.find("transfer-encoding");
    const auto cl = req_.headers.find("content-length");
    if (te != req_.headers.end()) {
        if (cl != req_.headers.end()) return fail(400, "both Content-Length and Transfer-Encoding");
        if (lower(te->second) != "chunked") return fail(501, "transfer encoding other than chunked");
        phase_ = Phase::Chunked;
    } else if (cl != req_.headers.end()) {
        const std::string& v = cl->second;
        if (v.empty() || v.size() > 9 || !std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            return fail(400, "malformed Content-Length");
        }
        body_len_ = static_cast<std::size_t>(std::stoul(v));
        if (body_len_ > kMaxBodyBytes) return fail(413, "body over 4 MiB");
        phase_ = Phase::Body;
    } else {
        body_len_ = 0;
        phase_ = Phase::Body;
    }
    return State::Done;
}

HttpRequestParser::State HttpRequestParser::parse_body() {
    if (phase_ == Phase::Body) {
        if (buf_.size() < body_len_) return State::NeedMore;
        req_.body = buf_.substr(0, body_len_);
        buf_.erase(0, body_len_);
        phase_ = Phase::Done;
        return State::Done;
    }
    if (phase_ == Phase::Chunked) {
        for (;;) {
            const std::size_t e = buf_.find("\r\n");
            if (e == std::string::npos) {
                if (buf_.size() > 32) return fail(400, "malformed chunk size");
                return State::NeedMore;
            }
            std::string size_line = buf_.substr(0, e);
            if (const auto semi = size_line.find(';'); semi != std::string::npos) size_line.resize(semi);
            size_line = trim(size_line);
            if (size_line.empty() || size_line.size() > 8 ||
                !std::all_of(size_line.begin(), size_line.end(),
                             [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; })) {
                return fail(400, "malformed chunk size");
            }
            const std::size_t n = static_cast<std::size_t>(std::stoul(size_line, nullptr, 16));
            if (n == 0) {
                // Last chunk: no trailers accepted, just the closing CRLF.
                if (buf_.size() < e + 4) return State::NeedMore;
                if (buf_.compare(e + 2, 2, "\r\n") != 0) return fail(400, "chunked trailers are not accepted");
                buf_.erase(0, e + 4);
                phase_ = Phase::Done;
                return State::Done;
            }
            if (req_.body.size() + n > kMaxBodyBytes) return fail(413, "body over 4 MiB");
            if (buf_.size() < e + 2 + n + 2) return State::NeedMore;
            if (buf_.compare(e + 2 + n, 2, "\r\n") != 0) return fail(400, "chunk not ended by CRLF");
            req_.body.append(buf_, e + 2, n);
            buf_.erase(0, e + 2 + n + 2);
        }
    }
    return phase_ == Phase::Done ? State::Done : State::NeedMore;
}

std::string HttpResponse::serialize(bool keep_alive) const {
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason(status) + "\r\n";
    for (const auto& [k, v] : headers) out += k + ": " + v + "\r\n";
    out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
    out += "Cache-Control: no-store\r\n\r\n";
    out += body;
    return out;
}

// ---- tools ----

Status copy_tools(const nxe_tool_def* tools, std::size_t n, std::vector<ToolEntry>& out) {
    out.clear();
    if (n == 0 || !tools) return Status::refused("a session needs at least one tool");
    if (n > 256) return Status::refused("at most 256 tools per session");
    std::set<std::string> names;
    for (std::size_t i = 0; i < n; ++i) {
        const nxe_tool_def& d = tools[i];
        if (!d.name || !app::drivers::valid_game_tool_name(d.name)) {
            return Status::refused("tool " + std::to_string(i) + ": its name must be 1..64 of [A-Za-z0-9_-]");
        }
        const std::string name = d.name;
        if (!names.insert(name).second) return Status::refused("tool " + name + " is registered twice");
        ToolEntry e;
        e.name = name;
        e.description = d.description ? d.description : "";
        if (!d.input_schema) return Status::refused("tool " + name + ": input_schema is required");
        Status ps = parse_json(d.input_schema, e.input_schema, 256u * 1024u, 32);
        if (!ps.is_ok()) return Status::refused("tool " + name + ": input_schema is not JSON: " + ps.message());
        if (!e.input_schema.is_object() || e.input_schema.get_str("type") != std::optional<std::string>("object")) {
            return Status::refused("tool " + name + ": input_schema must be an object schema with \"type\":\"object\"");
        }
        e.kind = d.kind;
        if (d.kind == NXE_TOOL_OBSERVE) {
            if (!d.observe) return Status::refused("tool " + name + ": an observe tool needs its observe callback");
            e.observe = d.observe;
        } else if (d.kind == NXE_TOOL_DECIDE) {
            if (!d.decide) return Status::refused("tool " + name + ": a decide tool needs its decide callback");
            e.decide = d.decide;
        } else {
            return Status::refused("tool " + name + ": kind must be NXE_TOOL_OBSERVE or NXE_TOOL_DECIDE");
        }
        e.user = d.user;
        out.push_back(std::move(e));
    }
    return Status::ok();
}

// ---- MCP ----

McpCore::McpCore(std::vector<ToolEntry> tools, std::string bearer, std::string mcp_session_id, Outbox* outbox,
                 EventSink sink)
    : tools_(std::move(tools)), bearer_(std::move(bearer)), mcp_session_id_(std::move(mcp_session_id)),
      outbox_(outbox), sink_(std::move(sink)) {}

HttpResponse McpCore::refuse(int status, std::string why, bool report) {
    if (sink_ && report) sink_(NXE_EV_REFUSED_CALL, NXE_BAD_ARG, "MCP request refused (" + std::to_string(status) + "): " + why);
    HttpResponse r;
    r.status = status;
    if (status == 401) r.headers.emplace_back("WWW-Authenticate", "Bearer");
    if (status == 405) r.headers.emplace_back("Allow", "POST");
    r.headers.emplace_back("Content-Type", "text/plain; charset=utf-8");
    r.body = why + "\n";
    return r;
}

HttpResponse McpCore::handle(const HttpRequest& req) {
    auto header = [&](const char* name) -> const std::string* {
        const auto it = req.headers.find(name);
        return it == req.headers.end() ? nullptr : &it->second;
    };
    // Who may call, before anything is parsed.
    if (header("origin")) return refuse(403, "a request with an Origin header (a browser) is not served");
    const std::string* host = header("host");
    const std::string port = std::to_string(port_);
    if (!host || (*host != "127.0.0.1:" + port && *host != "localhost:" + port)) {
        return refuse(403, "Host must be 127.0.0.1:" + port);
    }
    const std::string* auth = header("authorization");
    if (!auth || auth->size() < 7 || lower(auth->substr(0, 7)) != "bearer " ||
        !constant_time_equal(std::string_view(*auth).substr(7), bearer_)) {
        return refuse(401, "the session's bearer is required");
    }
    const std::string path = req.target.substr(0, req.target.find('?'));
    if (path != "/mcp") return refuse(404, "only /mcp is served");
    // An authenticated client's GET (asking for a server stream) or DELETE is a probe, not a stranger: no event.
    if (req.method != "POST") return refuse(405, "only POST is served (no server stream)", false);
    const std::string* ctype = header("content-type");
    if (!ctype || lower(*ctype).find("application/json") == std::string::npos) {
        return refuse(415, "Content-Type must be application/json");
    }
    if (const std::string* accept = header("accept")) {
        const std::string a = lower(*accept);
        if (a.find("application/json") == std::string::npos && a.find("*/*") == std::string::npos &&
            a.find("application/*") == std::string::npos) {
            return refuse(406, "this server answers application/json only");
        }
    }
    if (const std::string* sid = header("mcp-session-id"); sid && *sid != mcp_session_id_) {
        return refuse(404, "unknown Mcp-Session-Id");
    }

    HttpResponse r;
    r.headers.emplace_back("Content-Type", "application/json");
    JsonValue msg;
    Status ps = parse_json(req.body, msg, kMaxBodyBytes, 64);
    if (!ps.is_ok()) {
        r.body = rpc_error(JsonValue(nullptr), -32700, "parse error: " + ps.message()).dump();
        return r;
    }
    if (msg.is_array()) {
        r.body = rpc_error(JsonValue(nullptr), -32600, "JSON-RPC batches are not served").dump();
        return r;
    }
    bool notification = false;
    JsonValue out = dispatch(msg, notification);
    if (notification) {
        HttpResponse acc;
        acc.status = 202;
        return acc;
    }
    if (msg.get_str("method") == std::optional<std::string>("initialize") && !out.get("error")) {
        r.headers.emplace_back("Mcp-Session-Id", mcp_session_id_);
    }
    r.body = out.dump();
    return r;
}

JsonValue McpCore::dispatch(const JsonValue& msg, bool& is_notification) {
    const JsonValue* idp = msg.get("id");
    const JsonValue id = idp ? *idp : JsonValue(nullptr);
    if (!msg.is_object() || msg.get_str("jsonrpc") != std::optional<std::string>("2.0")) {
        return rpc_error(id, -32600, "not a JSON-RPC 2.0 object");
    }
    const auto method = msg.get_str("method");
    if (!method) {
        // A response from the client (we send no requests): accepted and dropped.
        is_notification = true;
        return JsonValue(nullptr);
    }
    if (!idp) {
        is_notification = true; // notifications/initialized, notifications/cancelled, ...
        return JsonValue(nullptr);
    }
    if (!id.is_int() && !id.is_string()) return rpc_error(JsonValue(nullptr), -32600, "id must be a string or integer");
    const JsonValue* params = msg.get("params");
    const JsonValue empty = JsonValue::object();
    if (!params) params = &empty;
    if (!params->is_object()) return rpc_error(id, -32602, "params must be an object");

    if (*method == "initialize") {
        std::string version = kDefaultProtocol;
        if (const auto asked = params->get_str("protocolVersion")) {
            for (const char* v : kProtocolVersions) {
                if (*asked == v) version = v;
            }
        }
        JsonValue::Object tools_cap;
        tools_cap["listChanged"] = false;
        JsonValue::Object caps;
        caps["tools"] = JsonValue(std::move(tools_cap));
        JsonValue::Object info;
        info["name"] = "nexus-game";
        info["version"] = "1";
        JsonValue::Object res;
        res["protocolVersion"] = version;
        res["capabilities"] = JsonValue(std::move(caps));
        res["serverInfo"] = JsonValue(std::move(info));
        return rpc_result(id, JsonValue(std::move(res)));
    }
    if (*method == "ping") return rpc_result(id, JsonValue::object());
    if (*method == "tools/list") {
        JsonValue::Array list;
        for (const auto& t : tools_) {
            JsonValue::Object o;
            o["name"] = t.name;
            o["description"] = t.description;
            o["inputSchema"] = t.input_schema;
            list.emplace_back(std::move(o));
        }
        JsonValue::Object res;
        res["tools"] = JsonValue(std::move(list));
        return rpc_result(id, JsonValue(std::move(res)));
    }
    if (*method == "tools/call") {
        bool is_error_response = false;
        JsonValue res = tools_call(*params, id, is_error_response);
        return is_error_response ? res : rpc_result(id, std::move(res));
    }
    return rpc_error(id, -32601, "method not served: " + *method);
}

JsonValue McpCore::tools_call(const JsonValue& params, const JsonValue& id, bool& is_error_response) {
    const auto name = params.get_str("name");
    if (!name) {
        is_error_response = true;
        return rpc_error(id, -32602, "tools/call needs a name");
    }
    const auto it = std::find_if(tools_.begin(), tools_.end(), [&](const ToolEntry& t) { return t.name == *name; });
    if (it == tools_.end()) {
        if (sink_) sink_(NXE_EV_REFUSED_CALL, NXE_BAD_ARG, "unknown tool " + name->substr(0, 64));
        is_error_response = true;
        return rpc_error(id, -32602, "unknown tool: " + name->substr(0, 64));
    }
    const JsonValue* args = params.get("arguments");
    const JsonValue empty = JsonValue::object();
    if (!args || args->is_null()) args = &empty;
    if (!args->is_object()) {
        is_error_response = true;
        return rpc_error(id, -32602, "arguments must be an object");
    }
    const std::string args_json = args->dump();
    ReplyBuf buf;
    nxe_reply reply{&buf, reply_write};

    if (it->kind == NXE_TOOL_OBSERVE) {
        const nxe_status st = it->observe(it->user, args_json.c_str(), args_json.size(), &reply);
        if (buf.overflow) return text_result("the tool's reply was over 4 MiB and was dropped", true);
        if (st == NXE_OK) return text_result(std::move(buf.bytes), false);
        if (st == NXE_TOOL_ERROR) return text_result(buf.bytes.empty() ? "refused" : std::move(buf.bytes), true);
        return text_result(std::string("internal error: ") + status_name(st), true);
    }

    nxe_decision d{};
    const nxe_status st = it->decide(it->user, args_json.c_str(), args_json.size(), &d, &reply);
    if (buf.overflow) return text_result("the tool's reply was over 4 MiB and was dropped", true);
    if (st == NXE_TOOL_ERROR) return text_result(buf.bytes.empty() ? "rejected" : std::move(buf.bytes), true);
    if (st != NXE_OK) return text_result(std::string("internal error: ") + status_name(st), true);
    std::uint64_t seq = 0;
    std::int64_t frame = 0;
    switch (outbox_->post(d, &seq, &frame)) {
        case Outbox::Result::Ok: {
            std::string text = "queued: decision " + std::to_string(seq) + ", seen at frame " + std::to_string(frame);
            if (!buf.bytes.empty()) text += "\n" + buf.bytes;
            return text_result(std::move(text), false);
        }
        case Outbox::Result::Full:
            return text_result("not queued: the game has not yet taken the decisions already queued; try again later",
                               true);
        case Outbox::Result::Closed:
            return text_result("not queued: the session has stopped", true);
        case Outbox::Result::Empty:
        case Outbox::Result::BadArg:
            break;
    }
    return text_result("internal error: outbox", true);
}

std::string McpCore::call_in_process(std::string_view name, std::string_view args_json) {
    JsonValue args;
    if (args_json.empty()) {
        args = JsonValue::object();
    } else if (!parse_json(args_json, args).is_ok()) {
        return rpc_error(JsonValue(nullptr), -32700, "parse error in args_json").dump();
    }
    JsonValue::Object p;
    p["name"] = std::string(name);
    p["arguments"] = std::move(args);
    JsonValue::Object msg;
    msg["jsonrpc"] = "2.0";
    msg["id"] = 1;
    msg["method"] = "tools/call";
    msg["params"] = JsonValue(std::move(p));
    HttpRequest req;
    req.method = "POST";
    req.target = "/mcp";
    req.version = "HTTP/1.1";
    req.headers["host"] = "127.0.0.1:" + std::to_string(port_);
    req.headers["authorization"] = "Bearer " + bearer_;
    req.headers["content-type"] = "application/json";
    req.body = JsonValue(std::move(msg)).dump();
    HttpResponse r = handle(req);
    if (r.status != 200) return rpc_error(JsonValue(nullptr), -32000, "HTTP " + std::to_string(r.status)).dump();
    return r.body;
}

} // namespace nexus::embed
