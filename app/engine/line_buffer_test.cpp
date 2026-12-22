// engine_line_buffer_test: the per-channel line buffer of the SSP nexus.mcp channel (app/engine/line_buffer.h) holds
// v1.0.80's bound. A line of exactly 1 MiB before its newline is taken, one byte more is answered as too long and
// passed over, and the next line is taken again; a peer that never sends a newline never makes the buffer hold more
// than the limit. No time, no sockets, no files.

#include "app/engine/line_buffer.h"
#include "app/starlark/json_lite.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

using nexus::app::engine::kMaxRpcLineBytes;
using nexus::app::engine::kOverlongHeadBytes;
using nexus::app::engine::LineBuffer;
using nexus::app::engine::overlong_request_id;
using nexus::app::engine::overlong_rpc_reply;

#define LB_CHECK(cond)                                                                       \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "LINE BUFFER TEST FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                    \
        }                                                                                    \
    } while (0)

namespace {

struct Event {
    bool overlong = false;
    std::string text;  // the line, or the head of a line too long
    bool operator==(const Event& o) const { return overlong == o.overlong && text == o.text; }
};

std::vector<Event> feed_in_chunks(LineBuffer& lb, std::string_view data, std::size_t chunk) {
    std::vector<Event> out;
    for (std::size_t at = 0; at < data.size(); at += chunk) {
        lb.feed(
            data.substr(at, chunk), [&](std::string_view line) { out.push_back({false, std::string(line)}); },
            [&](std::string_view head) { out.push_back({true, std::string(head)}); });
        LB_CHECK(lb.buffered() <= lb.max_line());
    }
    return out;
}

// The bytes before each newline, byte by byte: the behaviour the chunked buffer must have whatever the chunking.
std::vector<Event> reference(std::string_view data, std::size_t max_line, std::size_t head) {
    std::vector<Event> out;
    std::string partial;
    bool dropping = false;
    for (char c : data) {
        if (c == '\n') {
            out.push_back({dropping, partial});
            partial.clear();
            dropping = false;
        } else if (dropping) {
        } else if (partial.size() == max_line) {
            dropping = true;
            partial.resize(std::min(head, max_line));
        } else {
            partial.push_back(c);
        }
    }
    return out;
}

std::string pattern(std::size_t n, char seed) {
    std::string s(n, 'x');
    for (std::size_t i = 0; i < n; ++i) s[i] = static_cast<char>('a' + (static_cast<std::size_t>(seed) + i) % 26);
    return s;
}

void test_boundary_one_under_at_and_one_over() {
    const std::size_t L = kMaxRpcLineBytes;
    LB_CHECK(L == 1048576u);  // v1.0.80: asyncio limit=2**20 (project_tools.py)
    const std::string under = pattern(L - 1, 'a');
    const std::string at = pattern(L, 'b');
    const std::string over = pattern(L + 1, 'c');
    const std::string next = R"({"op":"bus.status"})";
    const std::string stream = under + "\n" + at + "\n" + over + "\n" + next + "\n";
    for (std::size_t chunk : {std::size_t{1} << 18, std::size_t{4096}, std::size_t{7}, stream.size()}) {
        LineBuffer lb;
        const auto ev = feed_in_chunks(lb, stream, chunk);
        LB_CHECK(ev.size() == 4);
        LB_CHECK(!ev[0].overlong && ev[0].text == under);
        LB_CHECK(!ev[1].overlong && ev[1].text == at);
        LB_CHECK(ev[2].overlong && ev[2].text == over.substr(0, kOverlongHeadBytes));
        LB_CHECK(!ev[3].overlong && ev[3].text == next);  // the channel goes on after a line too long
        LB_CHECK(lb.buffered() == 0 && !lb.dropping());
    }
}

void test_peer_that_never_sends_a_newline() {
    const std::size_t L = kMaxRpcLineBytes;
    LineBuffer lb;
    const std::string chunk = pattern(262144, 'q');  // the SSP reader's read size
    int events = 0;
    std::size_t peak = 0;
    // 64 MiB with no newline: the buffer never holds more than the limit, and once past it only the head.
    for (int i = 0; i < 256; ++i) {
        lb.feed(chunk, [&](std::string_view) { ++events; }, [&](std::string_view) { ++events; });
        peak = std::max(peak, lb.buffered());
        if (static_cast<std::size_t>(i + 1) * chunk.size() > L) {
            LB_CHECK(lb.dropping());
            LB_CHECK(lb.buffered() == kOverlongHeadBytes);
        }
    }
    LB_CHECK(events == 0);
    LB_CHECK(peak <= L);
    std::string head;
    lb.feed("\n", [&](std::string_view) { LB_CHECK(false); }, [&](std::string_view h) { head = std::string(h); });
    LB_CHECK(head == chunk.substr(0, kOverlongHeadBytes));
    LB_CHECK(lb.buffered() == 0 && !lb.dropping());
}

void test_every_chunking_matches_byte_by_byte_at_capacity_three() {
    // Every stream of 'a' and '\n' up to 11 bytes, each cut into chunks of 1..12: the same lines and the same heads.
    for (std::size_t len = 0; len <= 11; ++len) {
        for (std::size_t bits = 0; bits < (std::size_t{1} << len); ++bits) {
            std::string s(len, 'a');
            for (std::size_t i = 0; i < len; ++i) {
                if ((bits >> i) & 1u) s[i] = '\n';
                else s[i] = static_cast<char>('a' + i);
            }
            const auto want = reference(s, 3, 2);
            for (std::size_t chunk = 1; chunk <= 12; ++chunk) {
                LineBuffer lb(3, 2);
                const auto got = feed_in_chunks(lb, s, chunk);
                LB_CHECK(got == want);
                LB_CHECK(lb.buffered() <= 3);
            }
        }
    }
}

void test_reset_forgets_the_line_in_progress() {
    LineBuffer lb(3, 2);
    std::vector<Event> ev;
    auto on_line = [&](std::string_view l) { ev.push_back({false, std::string(l)}); };
    auto on_over = [&](std::string_view h) { ev.push_back({true, std::string(h)}); };
    lb.feed("abcdef", on_line, on_over);
    LB_CHECK(lb.dropping());
    lb.reset();
    LB_CHECK(!lb.dropping() && lb.buffered() == 0);
    lb.feed("xy\n", on_line, on_over);
    LB_CHECK(ev.size() == 1 && !ev[0].overlong && ev[0].text == "xy");
}

void test_empty_lines_and_several_lines_in_one_chunk() {
    LineBuffer lb;
    std::vector<Event> ev;
    lb.feed("a\n\nbc\nd", [&](std::string_view l) { ev.push_back({false, std::string(l)}); },
            [&](std::string_view h) { ev.push_back({true, std::string(h)}); });
    LB_CHECK(ev.size() == 3 && ev[0].text == "a" && ev[1].text.empty() && ev[2].text == "bc");
    LB_CHECK(lb.buffered() == 1);
}

void test_request_id_as_v1_reads_it() {
    // project_tools.py request_id: the first "id": number-or-string at the head, loaded as JSON, else null.
    LB_CHECK(overlong_request_id(R"({"jsonrpc": "2.0", "id": 7, "method": "tools/call")") == "7");
    LB_CHECK(overlong_request_id(R"({"id" :  -42,)") == "-42");
    LB_CHECK(overlong_request_id(R"({"id": "a-1", "method")") == R"("a-1")");
    LB_CHECK(overlong_request_id(R"({"id": "q\"x\u00e9"})") == R"("q\"x\u00e9")");
    LB_CHECK(overlong_request_id(R"({"method": "tools/call", "params": {"a": 1})") == "null");
    LB_CHECK(overlong_request_id(R"({"id": 007})") == "null");          // json.loads refuses a leading zero
    LB_CHECK(overlong_request_id(R"({"id": "bad\q"})") == "null");      // matched, but not JSON: no id
    LB_CHECK(overlong_request_id(R"({"id": null, "x": {"id": 3}})") == "3");  // the pattern skips null
    LB_CHECK(overlong_request_id("{\"id\": 1234567890123456789}") == "123456789012345678");  // \d{1,18}
    const std::string long_id = "\"" + std::string(129, 'z') + "\"";
    LB_CHECK(overlong_request_id("{\"id\": " + long_id + ", \"p\": {\"id\": 9}}") == "9");  // over 128: next "id"
    LB_CHECK(overlong_request_id("{\"id\": \"cut") == "null");  // a string the head cuts: no match

    // A string id is given back in ASCII, as json.dumps gives it; bytes that are not UTF-8 give no id, as v1's failed
    // json.loads (surrogates pass, as its surrogatepass decode lets them).
    LB_CHECK(overlong_request_id("{\"id\": \"caf\xc3\xa9\"}") == "\"caf\\u00e9\"");
    LB_CHECK(overlong_request_id("{\"id\": \"\xf0\x9f\x98\x80\"}") == "\"\\ud83d\\ude00\"");
    LB_CHECK(overlong_request_id("{\"id\": \"\xed\xa0\x80\"}") == "\"\\ud800\"");
    LB_CHECK(overlong_request_id("{\"id\": \"\xe2\x82\xac\"}") == "\"\\u20ac\"");
    LB_CHECK(overlong_request_id("{\"id\": \"a\xff" "b\"}") == "null");          // not UTF-8 at all
    LB_CHECK(overlong_request_id("{\"id\": \"\xc0\x80\"}") == "null");       // overlong NUL
    LB_CHECK(overlong_request_id("{\"id\": \"\xe0\x80\xaf\"}") == "null");  // overlong slash
    LB_CHECK(overlong_request_id("{\"id\": \"\xf4\x90\x80\x80\"}") == "null");  // past U+10FFFF
    LB_CHECK(overlong_request_id("{\"id\": \"\xc3\"}") == "null");            // cut by the closing quote
    LB_CHECK(overlong_request_id("{\"id\": \"\x80\"}") == "null");            // a lone continuation byte
}

void test_reply_is_json_rpc_and_names_the_limit() {
    namespace jl = nexus::starlark::detail;
    const std::string reply = overlong_rpc_reply(R"({"jsonrpc": "2.0", "id": 7, "method": "tools/call", "params)",
                                                 kMaxRpcLineBytes);
    jl::JsonValue v;
    std::string err;
    LB_CHECK(jl::parse_json(reply, v, err) && v.is_object());
    LB_CHECK(reply.find("\"id\":7,") != std::string::npos);
    LB_CHECK(reply.find("\"code\":-32600") != std::string::npos);
    LB_CHECK(reply.find("longer than the 1048576 bytes nexus reads in one line") != std::string::npos);
    LB_CHECK(reply.find('\n') == std::string::npos);
    // An id that is not UTF-8 never makes the reply invalid JSON.
    const std::string bad_id = overlong_rpc_reply("{\"jsonrpc\":\"2.0\",\"id\":\"\xff\xfe\",", kMaxRpcLineBytes);
    LB_CHECK(jl::parse_json(bad_id, v, err) && v.is_object());
    LB_CHECK(bad_id.find("\"id\":null,") != std::string::npos);
    const std::string utf8_id = overlong_rpc_reply("{\"id\":\"\xc3\xa9\",", kMaxRpcLineBytes);
    LB_CHECK(jl::parse_json(utf8_id, v, err) && v.is_object());
    LB_CHECK(utf8_id.find("\"id\":\"\\u00e9\",") != std::string::npos);
    const std::string no_id = overlong_rpc_reply("xxxx", 3);
    LB_CHECK(jl::parse_json(no_id, v, err) && v.is_object());
    LB_CHECK(no_id.find("\"id\":null,") != std::string::npos);
}

}  // namespace

int main() {
    test_boundary_one_under_at_and_one_over();
    test_peer_that_never_sends_a_newline();
    test_every_chunking_matches_byte_by_byte_at_capacity_three();
    test_reset_forgets_the_line_in_progress();
    test_empty_lines_and_several_lines_in_one_chunk();
    test_request_id_as_v1_reads_it();
    test_reply_is_json_rpc_and_names_the_limit();
    std::printf("engine_line_buffer_test: ok\n");
    return 0;
}
