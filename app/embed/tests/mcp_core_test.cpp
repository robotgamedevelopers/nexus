// Unit tests of the game MCP server's request path (src/mcp_core.h), fed bytes directly: no sockets, no clock.
// Who is refused (Origin, Host, bearer, path, method, content type), HTTP framing (Content-Length, chunked,
// pipelining, limits), and the MCP methods over registered observe and decide tools into the outbox.

#include "mcp_core.h"
#include "secret.h"
#include "test_check.h"

#include <cstring>
#include <string>
#include <vector>

using namespace nexus::embed;
using nexus::app::drivers::parse_json;

namespace {

const std::string kBearer(64, 'a');
constexpr std::uint16_t kPort = 41000;

struct Seen {
    std::vector<std::pair<nxe_event_kind, std::string>> events;
};

nxe_status observe_unit(void* user, const char* args, std::size_t len, nxe_reply* reply) {
    (void)user;
    JsonValue v;
    if (!parse_json(std::string_view(args, len), v).is_ok()) return NXE_BAD_ARG;
    const auto id = v.get_i64("id");
    if (!id || *id != 7) {
        const char* msg = "no such unit";
        reply->write(reply->ctx, msg, std::strlen(msg));
        return NXE_TOOL_ERROR;
    }
    const char* r = "{\"id\":7,\"hp\":40}";
    reply->write(reply->ctx, r, std::strlen(r));
    return NXE_OK;
}

nxe_status decide_move(void* user, const char* args, std::size_t len, nxe_decision* out, nxe_reply* reply) {
    (void)user;
    JsonValue v;
    if (!parse_json(std::string_view(args, len), v).is_ok()) return NXE_BAD_ARG;
    const auto unit = v.get_i64("unit");
    const auto zone = v.get_i64("zone");
    if (!unit || !zone) {
        const char* msg = "unit and zone are required";
        reply->write(reply->ctx, msg, std::strlen(msg));
        return NXE_TOOL_ERROR;
    }
    out->kind = 3;
    out->actor = static_cast<std::uint32_t>(*unit);
    out->args[0] = *zone;
    out->seq = 999; // ignored: the library numbers decisions
    return NXE_OK;
}

nxe_status observe_crash(void*, const char*, std::size_t, nxe_reply*) { return NXE_NO_MEMORY; }

std::vector<ToolEntry> tools() {
    nxe_tool_def defs[3] = {};
    defs[0] = {"get_unit", "A unit by id", R"({"type":"object","properties":{"id":{"type":"integer"}}})",
               NXE_TOOL_OBSERVE, observe_unit, nullptr, nullptr};
    defs[1] = {"move_unit", "Order a unit to a zone",
               R"({"type":"object","properties":{"unit":{"type":"integer"},"zone":{"type":"integer"}}})",
               NXE_TOOL_DECIDE, nullptr, decide_move, nullptr};
    defs[2] = {"crash", "Fails", R"({"type":"object"})", NXE_TOOL_OBSERVE, observe_crash, nullptr, nullptr};
    std::vector<ToolEntry> out;
    CHECK(copy_tools(defs, 3, out).is_ok());
    return out;
}

HttpRequest post(const std::string& body) {
    HttpRequest r;
    r.method = "POST";
    r.target = "/mcp";
    r.version = "HTTP/1.1";
    r.headers["host"] = "127.0.0.1:" + std::to_string(kPort);
    r.headers["authorization"] = "Bearer " + kBearer;
    r.headers["content-type"] = "application/json";
    r.headers["accept"] = "application/json, text/event-stream";
    r.body = body;
    return r;
}

JsonValue json(const std::string& s) {
    JsonValue v;
    CHECK(parse_json(s, v).is_ok());
    return v;
}

struct Fixture {
    Outbox outbox{4};
    Seen seen;
    McpCore core;
    Fixture()
        : core(tools(), kBearer, "sid-1", &outbox, [this](nxe_event_kind k, nxe_status, std::string t) {
              seen.events.emplace_back(k, std::move(t));
          }) {
        core.set_port(kPort);
    }
    JsonValue rpc(const std::string& body) {
        const HttpResponse r = core.handle(post(body));
        CHECK(r.status == 200);
        return json(r.body);
    }
};

void test_refusals() {
    Fixture f;
    const std::string init = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})";
    auto r = post(init);
    r.headers["origin"] = "http://evil.example";
    CHECK(f.core.handle(r).status == 403);

    r = post(init);
    r.headers["host"] = "evil.example:" + std::to_string(kPort);
    CHECK(f.core.handle(r).status == 403);
    r.headers["host"] = "127.0.0.1:1";
    CHECK(f.core.handle(r).status == 403);
    r.headers.erase("host");
    CHECK(f.core.handle(r).status == 403);

    r = post(init);
    r.headers.erase("authorization");
    const HttpResponse no_auth = f.core.handle(r);
    CHECK(no_auth.status == 401);
    CHECK(no_auth.body.find(kBearer) == std::string::npos);
    r.headers["authorization"] = "Bearer " + std::string(64, 'b');
    CHECK(f.core.handle(r).status == 401);
    r.headers["authorization"] = "Bearer " + kBearer + "x";
    CHECK(f.core.handle(r).status == 401);
    r.headers["authorization"] = "Basic " + kBearer;
    CHECK(f.core.handle(r).status == 401);
    r.headers["authorization"] = "bearer " + kBearer; // the scheme is case-insensitive
    CHECK(f.core.handle(r).status == 200);

    r = post(init);
    r.target = "/other";
    CHECK(f.core.handle(r).status == 404);
    r = post(init);
    r.method = "GET";
    CHECK(f.core.handle(r).status == 405);
    r.method = "DELETE";
    CHECK(f.core.handle(r).status == 405);
    r = post(init);
    r.headers["content-type"] = "text/plain";
    CHECK(f.core.handle(r).status == 415);
    r = post(init);
    r.headers["accept"] = "text/html";
    CHECK(f.core.handle(r).status == 406);
    r = post(init);
    r.headers["mcp-session-id"] = "sid-other";
    CHECK(f.core.handle(r).status == 404);

    // Every refusal before the bearer check was reported; none ran a tool or touched the outbox.
    std::size_t refused = 0;
    for (const auto& e : f.seen.events) refused += e.first == NXE_EV_REFUSED_CALL;
    CHECK(refused >= 12);
    CHECK(f.outbox.head() == 0);
}

void test_initialize_and_list() {
    Fixture f;
    auto r = post(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})");
    const HttpResponse resp = f.core.handle(r);
    CHECK(resp.status == 200);
    bool sid = false;
    for (const auto& [k, v] : resp.headers) sid = sid || (k == "Mcp-Session-Id" && v == "sid-1");
    CHECK(sid);
    const JsonValue init = json(resp.body);
    CHECK(init.get("result")->get_str("protocolVersion") == std::optional<std::string>("2025-03-26"));
    CHECK(init.get("result")->get("capabilities")->get("tools") != nullptr);

    const JsonValue unknown_version =
        f.rpc(R"({"jsonrpc":"2.0","id":2,"method":"initialize","params":{"protocolVersion":"1999-01-01"}})");
    CHECK(unknown_version.get("result")->get_str("protocolVersion") == std::optional<std::string>("2025-06-18"));

    const HttpResponse note = f.core.handle(post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})"));
    CHECK(note.status == 202 && note.body.empty());

    const JsonValue list = f.rpc(R"({"jsonrpc":"2.0","id":"a","method":"tools/list"})");
    CHECK(list.get_str("id") == std::optional<std::string>("a"));
    const auto* arr = list.get("result")->get("tools")->as_array();
    CHECK(arr && arr->size() == 3);
    CHECK((*arr)[0].get_str("name") == std::optional<std::string>("get_unit"));
    CHECK((*arr)[1].get("inputSchema")->get_str("type") == std::optional<std::string>("object"));

    CHECK(f.rpc(R"({"jsonrpc":"2.0","id":3,"method":"ping"})").get("result") != nullptr);
    CHECK(f.rpc(R"({"jsonrpc":"2.0","id":4,"method":"resources/list"})").get("error")->get_i64("code") ==
          std::optional<std::int64_t>(-32601));
    CHECK(f.rpc(R"([{"jsonrpc":"2.0","id":5,"method":"ping"}])").get("error")->get_i64("code") ==
          std::optional<std::int64_t>(-32600));
    CHECK(f.rpc(R"({"id":6,"method":"ping"})").get("error") != nullptr); // no jsonrpc 2.0
    CHECK(f.rpc("{not json").get("error")->get_i64("code") == std::optional<std::int64_t>(-32700));
}

void test_tools_call() {
    Fixture f;
    JsonValue ok = f.rpc(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_unit","arguments":{"id":7}}})");
    CHECK(ok.get("result")->get_bool("isError") == std::optional<bool>(false));
    CHECK((*ok.get("result")->get("content")->as_array())[0].get_str("text") ==
          std::optional<std::string>("{\"id\":7,\"hp\":40}"));

    JsonValue refused = f.rpc(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"get_unit","arguments":{"id":8}}})");
    CHECK(refused.get("result")->get_bool("isError") == std::optional<bool>(true));
    CHECK((*refused.get("result")->get("content")->as_array())[0].get_str("text") ==
          std::optional<std::string>("no such unit"));

    JsonValue crash = f.rpc(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"crash"}})");
    CHECK(crash.get("result")->get_bool("isError") == std::optional<bool>(true));

    JsonValue unknown = f.rpc(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"Bash","arguments":{}}})");
    CHECK(unknown.get("error")->get_i64("code") == std::optional<std::int64_t>(-32602));
    bool reported = false;
    for (const auto& e : f.seen.events) reported = reported || (e.first == NXE_EV_REFUSED_CALL && e.second == "unknown tool Bash");
    CHECK(reported);

    JsonValue bad_args = f.rpc(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"get_unit","arguments":[1]}})");
    CHECK(bad_args.get("error") != nullptr);
}

void test_decide_into_outbox() {
    Fixture f;
    f.outbox.note_frame(1200);
    JsonValue q = f.rpc(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"move_unit","arguments":{"unit":5,"zone":9}}})");
    CHECK(q.get("result")->get_bool("isError") == std::optional<bool>(false));
    const auto text = (*q.get("result")->get("content")->as_array())[0].get_str("text");
    CHECK(text && text->find("queued: decision 1, seen at frame 1200") == 0);

    JsonValue rej = f.rpc(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"move_unit","arguments":{"unit":5}}})");
    CHECK(rej.get("result")->get_bool("isError") == std::optional<bool>(true));
    CHECK(f.outbox.head() == 1); // a rejected decision is not queued

    for (int i = 0; i < 3; ++i) {
        f.rpc(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"move_unit","arguments":{"unit":1,"zone":2}}})");
    }
    JsonValue full = f.rpc(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"move_unit","arguments":{"unit":1,"zone":2}}})");
    CHECK(full.get("result")->get_bool("isError") == std::optional<bool>(true));
    CHECK((*full.get("result")->get("content")->as_array())[0].get_str("text")->find("not queued") == 0);

    nxe_decision out[4];
    std::uint32_t n = 0;
    CHECK(f.outbox.poll(out, 4, &n) == Outbox::Result::Ok && n == 4);
    CHECK(out[0].seq == 1 && out[0].kind == 3 && out[0].actor == 5 && out[0].args[0] == 9);
    CHECK(out[0].observed_frame == 1200);

    f.outbox.close();
    JsonValue closed = f.rpc(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"move_unit","arguments":{"unit":1,"zone":2}}})");
    CHECK((*closed.get("result")->get("content")->as_array())[0].get_str("text")->find("not queued: the session has stopped") == 0);
}

void test_in_process_call() {
    Fixture f;
    const JsonValue r = json(f.core.call_in_process("get_unit", R"({"id":7})"));
    CHECK(r.get("result")->get_bool("isError") == std::optional<bool>(false));
    CHECK(json(f.core.call_in_process("get_unit", "{bad")).get("error") != nullptr);
}

void test_http_parser() {
    HttpRequestParser p;
    const std::string req = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:1\r\nContent-Length: 5\r\n\r\nhello";
    // Byte by byte: NeedMore until the last byte.
    for (std::size_t i = 0; i + 1 < req.size(); ++i) CHECK(p.feed(req.substr(i, 1)) == HttpRequestParser::State::NeedMore);
    CHECK(p.feed(req.substr(req.size() - 1)) == HttpRequestParser::State::Done);
    CHECK(p.request().body == "hello" && p.request().headers.at("host") == "127.0.0.1:1");

    // Pipelined: the second request is left over.
    p.reset();
    CHECK(p.feed(req + req) == HttpRequestParser::State::Done);
    const std::string left = p.take_leftover();
    CHECK(left == req);

    // Chunked.
    p.reset();
    CHECK(p.feed("POST /mcp HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2;x=y\r\nde\r\n0\r\n\r\n") ==
          HttpRequestParser::State::Done);
    CHECK(p.request().body == "abcde");

    auto fails = [](const std::string& raw, int status) {
        HttpRequestParser q;
        const bool failed = q.feed(raw) == HttpRequestParser::State::Error && q.error_status() == status;
        if (!failed) std::fprintf(stderr, "expected %d for: %s\n", status, raw.substr(0, 60).c_str());
        return failed;
    };
    CHECK(fails("GARBAGE\r\n\r\n", 400));
    CHECK(fails("POST /mcp HTTP/2.0\r\n\r\n", 400));
    CHECK(fails("POST /mcp HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx", 400));
    CHECK(fails("POST /mcp HTTP/1.1\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n", 400));
    CHECK(fails("POST /mcp HTTP/1.1\r\nTransfer-Encoding: gzip\r\n\r\n", 501));
    CHECK(fails("POST /mcp HTTP/1.1\r\nContent-Length: -1\r\n\r\n", 400));
    CHECK(fails("POST /mcp HTTP/1.1\r\nContent-Length: 999999999\r\n\r\n", 413));
    CHECK(fails("POST /mcp HTTP/1.1\r\nX: " + std::string(20000, 'a'), 431));
    CHECK(fails("POST /mcp HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n", 400));
    CHECK(fails("POST /mcp HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nTrailer: x\r\n\r\n", 400));
    CHECK(fails("POST /mcp HTTP/1.1\r\nBad Name: x\r\n\r\n", 400));

    HttpResponse resp;
    resp.status = 401;
    resp.body = "no";
    const std::string s = resp.serialize(false);
    CHECK(s.find("HTTP/1.1 401 Unauthorized\r\n") == 0);
    CHECK(s.find("Content-Length: 2\r\n") != std::string::npos && s.find("Connection: close") != std::string::npos);
}

void test_copy_tools_refusals() {
    std::vector<ToolEntry> out;
    nxe_tool_def d{"ok", "", R"({"type":"object"})", NXE_TOOL_OBSERVE, observe_unit, nullptr, nullptr};
    CHECK(copy_tools(&d, 1, out).is_ok());
    CHECK(!copy_tools(&d, 0, out).is_ok());
    nxe_tool_def two[2] = {d, d};
    CHECK(!copy_tools(two, 2, out).is_ok()); // duplicate
    nxe_tool_def bad = d;
    bad.name = "has space";
    CHECK(!copy_tools(&bad, 1, out).is_ok());
    bad = d;
    bad.input_schema = R"({"type":"string"})";
    CHECK(!copy_tools(&bad, 1, out).is_ok());
    bad.input_schema = "nope";
    CHECK(!copy_tools(&bad, 1, out).is_ok());
    bad = d;
    bad.observe = nullptr;
    CHECK(!copy_tools(&bad, 1, out).is_ok());
    bad = d;
    bad.kind = NXE_TOOL_DECIDE;
    CHECK(!copy_tools(&bad, 1, out).is_ok());
}

void test_constant_time_equal_and_redactor() {
    CHECK(constant_time_equal("abc", "abc"));
    CHECK(!constant_time_equal("abc", "abd"));
    CHECK(!constant_time_equal("abc", "ab"));
    Redactor r;
    r.add("sk-secret-token-123456");
    CHECK(r.redact("x sk-secret-token-123456 y") == "x [redacted] y");
    CHECK(r.contains_secret("prefix 736b2d7365637265742d746f6b656e2d313233343536 suffix")); // hex form
    CHECK(!r.contains_secret("nothing here"));
    std::string hex;
    CHECK(random_hex(32, hex).is_ok() && hex.size() == 64);
}

} // namespace

int main() {
    test_refusals();
    test_initialize_and_list();
    test_tools_call();
    test_decide_into_outbox();
    test_in_process_call();
    test_http_parser();
    test_copy_tools_refusals();
    test_constant_time_equal_and_redactor();
    return test_check_report("mcp_core_test");
}
