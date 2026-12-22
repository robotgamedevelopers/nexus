// The engine's line channels hold at most kMaxChannelLineBytes of one line (app/engine/channel_lines.h,
// line_buffer.h): a line of the limit is read, a line one byte longer is answered with JSON-RPC -32600 and the id of
// its head, as v1.0.80 answers it (drivers/rpc/nexus_rpc/project_tools.py, answer_each), and the channel goes on with the
// next line; a peer that never sends a newline costs the limit and no more. The second half runs the reader over a
// real link::Session pair, joined by queues in memory and a clock the test advances: no socket and no real time.
#include "app/engine/channel_lines.h"

#include "check.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace engine = nexus::app::engine;
namespace link = nexus::core::link;

namespace {

struct Seen {
    std::vector<std::string> lines;
    std::vector<std::string> heads;
    void feed(engine::ChannelLines& cl, std::uint64_t ch, std::string_view chunk) {
        cl.feed(ch, chunk, [&](std::string_view l) { lines.emplace_back(l); },
                [&](std::string_view h) { heads.emplace_back(h); });
    }
};

// A line one byte under the limit, at the limit, and one byte over, each with its newline in the same read, then a
// line after it: the one over is answered by its head, the others are read, and the channel goes on.
void test_whole_line_at_the_limit(std::size_t limit) {
    engine::ChannelLines lines(limit);
    Seen seen;
    const std::string over = R"({"id":7,)" + std::string(limit + 1 - 8, 'c');
    const std::string text = std::string(limit - 1, 'a') + "\n" + std::string(limit, 'b') + "\n" + over + "\nnext\n";
    seen.feed(lines, 7, text);
    CHECK(seen.lines.size() == 3);
    CHECK(seen.lines[0].size() == limit - 1 && seen.lines[1].size() == limit && seen.lines[2] == "next");
    CHECK(seen.heads.size() == 1 && seen.heads[0] == over.substr(0, std::min(limit, engine::kOverlongHeadBytes)));
    CHECK(lines.buffered_bytes(7) == 0 && !lines.dropping(7));
}

// The same lines arriving in pieces: what is held follows what was fed up to the limit, and past it only the head.
void test_split_line_at_the_limit(std::size_t limit, std::size_t piece) {
    for (const std::size_t size : {limit - 1, limit, limit + 1}) {
        engine::ChannelLines lines(limit);
        Seen seen;
        const std::string body(size, 'b');
        std::size_t fed = 0;
        while (fed < size) {
            const std::size_t n = std::min(piece, size - fed);
            seen.feed(lines, 3, std::string_view(body).substr(fed, n));
            fed += n;
            CHECK(lines.buffered_bytes(3) <= limit);
            if (fed <= limit) CHECK(lines.buffered_bytes(3) == fed);
        }
        CHECK(seen.lines.empty() && seen.heads.empty());
        CHECK(lines.dropping(3) == (size > limit));
        seen.feed(lines, 3, "\n");
        if (size > limit) {
            CHECK(seen.lines.empty() && seen.heads.size() == 1);
        } else {
            CHECK(seen.lines.size() == 1 && seen.lines[0] == body);
        }
        CHECK(lines.buffered_bytes(3) == 0 && !lines.dropping(3));
        seen.feed(lines, 3, "after\n");
        CHECK(!seen.lines.empty() && seen.lines.back() == "after");
    }
}

void test_order_empty_lines_and_channels() {
    const std::size_t limit = 8;
    {
        // Lines before and after the over-long one are read, in order; empty lines are not handed on.
        engine::ChannelLines lines(limit);
        Seen seen;
        seen.feed(lines, 1, "one\n\ntwo\n123456789\nthree\n");
        CHECK(seen.lines.size() == 3 && seen.lines[0] == "one" && seen.lines[1] == "two" && seen.lines[2] == "three");
        CHECK(seen.heads.size() == 1);
    }
    {
        // One channel passing the limit leaves another channel's line as it was.
        engine::ChannelLines lines(limit);
        Seen seen;
        seen.feed(lines, 2, "half");
        seen.feed(lines, 1, "123456789");
        CHECK(lines.dropping(1) && lines.buffered_bytes(2) == 4 && lines.channel_count() == 2);
        seen.feed(lines, 2, "-two\n");
        CHECK(seen.lines.size() == 1 && seen.lines[0] == "half-two");
        lines.erase(2);
        lines.erase(1);
        CHECK(lines.channel_count() == 0);
    }
}

// A peer that sends bytes and never a newline, read the way the loop reads (kChannelReadBytes a pass): the reader
// holds the limit at most, then only the head, however much comes.
void test_no_newline_costs_the_limit() {
    engine::ChannelLines lines;
    Seen seen;
    const std::string chunk(engine::kChannelReadBytes, 'x');
    std::size_t peak = 0;
    for (std::size_t fed = 0; fed < (64u << 20); fed += chunk.size()) {
        seen.feed(lines, 9, chunk);
        peak = std::max(peak, lines.buffered_bytes(9));
    }
    CHECK(peak == engine::kMaxChannelLineBytes);
    CHECK(lines.dropping(9) && lines.buffered_bytes(9) == engine::kOverlongHeadBytes);
    CHECK(seen.lines.empty() && seen.heads.empty());
}

// ---- over a link::Session pair ----

class TestClock final : public link::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }

private:
    std::int64_t now_ = 1000;
};

struct Packet {
    link::Endpoint from;
    std::vector<std::uint8_t> data;
};

struct Wire {
    link::Endpoint client_ep{"10.0.0.10", 41000};
    link::Endpoint server_ep{"10.0.0.99", 60001};
    std::deque<Packet> to_server, to_client;
};

class Port final : public link::DatagramTransport {
public:
    Port(Wire& wire, bool client) : wire_(wire), client_(client) {}
    link::Status send(const link::Endpoint&, const std::uint8_t* data, std::size_t size) override {
        (client_ ? wire_.to_server : wire_.to_client)
            .push_back(Packet{client_ ? wire_.client_ep : wire_.server_ep, std::vector<std::uint8_t>(data, data + size)});
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        auto& queue = client_ ? wire_.to_client : wire_.to_server;
        got = !queue.empty();
        if (!got) return link::Status{};
        from = queue.front().from;
        out = std::move(queue.front().data);
        queue.pop_front();
        return link::Status{};
    }

private:
    Wire& wire_;
    bool client_;
};

struct Pair {
    Wire wire;
    TestClock clock;
    Port client_port{wire, true}, server_port{wire, false};
    link::Aes256OcbCipher client_cipher, server_cipher;
    link::MemoryEpochStore client_epochs, server_epochs;
};

link::SessionOptions options(link::Role role, const link::Endpoint& peer, link::EpochStore& epochs) {
    link::SessionOptions o;  // as run_ssp_server_loop and run_ssp_client set them
    o.role = role;
    o.peer = peer;
    o.pacing_ms = 1;
    o.initial_rto_ms = 40;
    o.epochs = &epochs;
    return o;
}

// The loop's pass over its nexus.mcp channels (run_ssp_server_loop), with what the test watches.
struct ServerSide {
    engine::ChannelLines lines;
    std::vector<std::size_t> line_sizes;
    std::size_t peak_buffered = 0;

    void pass(link::Session& server) {
        for (const link::ChannelId cid : server.channels()) {
            link::ChannelStatus st;
            if (!server.channel_status(cid, st) || !st.open || st.name != "nexus.mcp") continue;
            if (st.readable_bytes > 0) {
                engine::read_line_channel(server, cid, lines, [&](std::string_view line) {
                    line_sizes.push_back(line.size());
                    const std::string reply = "{\"ok\":true,\"bytes\":" + std::to_string(line.size()) + "}\n";
                    (void)server.write_channel(cid, reply.data(), reply.size());
                });
            }
            peak_buffered = std::max(peak_buffered, lines.buffered_bytes(cid));
        }
    }
};

void round(Pair& pair, link::Session& client, link::Session& server, ServerSide& side) {
    CHECK(client.tick().ok());
    CHECK(server.tick().ok());
    side.pass(server);
    pair.clock.advance(1);
}

// Writes `bytes` to the client's channel as its queue takes them, running rounds between; false if it never fits.
bool send_all(Pair& pair, link::Session& client, link::Session& server, ServerSide& side, link::ChannelId cid,
              std::string_view bytes) {
    constexpr std::size_t kPiece = 32768;
    std::size_t at = 0;
    for (int rounds = 0; at < bytes.size() && rounds < 400000; ++rounds) {
        const std::size_t n = std::min(kPiece, bytes.size() - at);
        const link::Status ws = client.write_channel(cid, bytes.data() + at, n);
        if (ws.ok()) {
            at += n;
        } else if (ws.code != link::Code::busy) {
            return false;
        }
        round(pair, client, server, side);
    }
    return at == bytes.size();
}

void test_line_past_the_limit_answered_and_channel_kept_over_the_link() {
    Pair pair;
    std::vector<std::uint8_t> key(32);
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(0x40 + i);
    CHECK(link::Aes256OcbCipher::create(key, pair.client_cipher).ok());
    CHECK(link::Aes256OcbCipher::create(key, pair.server_cipher).ok());
    link::Session client(options(link::Role::client, pair.wire.server_ep, pair.client_epochs), pair.client_cipher,
                         pair.client_port, pair.clock);
    link::Session server(options(link::Role::server, link::Endpoint{}, pair.server_epochs), pair.server_cipher,
                         pair.server_port, pair.clock);
    ServerSide side;

    link::ChannelId cid = 0;
    CHECK(client.open_channel("nexus.mcp", cid).ok());

    std::string replies;
    const auto read_replies = [&] {
        std::string got;
        (void)client.read_channel_string(cid, 4096, got);
        replies += got;
    };
    const auto wait_reply = [&] {
        for (int i = 0; i < 400000 && replies.find('\n') == std::string::npos; ++i) {
            round(pair, client, server, side);
            read_replies();
        }
    };

    // A line of exactly the limit is read and answered.
    const std::size_t limit = engine::kMaxChannelLineBytes;
    CHECK(send_all(pair, client, server, side, cid, std::string(limit, 'a') + "\n"));
    wait_reply();
    CHECK(side.line_sizes.size() == 1 && side.line_sizes[0] == limit);
    CHECK(replies == "{\"ok\":true,\"bytes\":" + std::to_string(limit) + "}\n");
    replies.clear();

    // One byte more: answered with -32600 and the id from its head, never delivered, and never more than the limit
    // held of it.
    const std::string over = R"({"jsonrpc":"2.0","id":41,"method":"tools/call","params":")";
    CHECK(send_all(pair, client, server, side, cid, over + std::string(limit + 1 - over.size(), 'b') + "\n"));
    wait_reply();
    CHECK(side.line_sizes.size() == 1);
    CHECK(side.peak_buffered <= limit);
    CHECK(replies == engine::overlong_rpc_reply(over, limit) + "\n");
    CHECK(replies.find(R"("id":41,"error":{"code":-32600)") != std::string::npos);
    replies.clear();

    // The channel is still open: the next request on it is read and answered.
    CHECK(send_all(pair, client, server, side, cid, "next\n"));
    wait_reply();
    CHECK(side.line_sizes.size() == 2 && side.line_sizes[1] == 4);
    CHECK(replies == "{\"ok\":true,\"bytes\":4}\n");
    link::ChannelStatus st;
    CHECK(server.channel_status(cid, st) && st.open && !st.local_closed);
}

}  // namespace

int main() {
    test_whole_line_at_the_limit(8);
    test_whole_line_at_the_limit(engine::kMaxChannelLineBytes);
    test_split_line_at_the_limit(8, 1);
    test_split_line_at_the_limit(engine::kMaxChannelLineBytes, 4096);
    test_split_line_at_the_limit(engine::kMaxChannelLineBytes, engine::kChannelReadBytes);
    test_order_empty_lines_and_channels();
    test_no_newline_costs_the_limit();
    test_line_past_the_limit_answered_and_channel_kept_over_the_link();
    return check::finish("app_engine_channel_lines_test");
}
