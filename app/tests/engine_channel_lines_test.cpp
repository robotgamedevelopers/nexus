// The engine's line channels hold at most kMaxChannelLineBytes of one line (app/engine/channel_lines.h): a line of
// the limit is read, a line one byte longer closes its channel with the named error, and a peer that never sends a
// newline costs the limit and no more. The second half runs the reader over a real link::Session pair, joined by
// queues in memory and a clock the test advances: no socket and no real time.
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

using Feed = engine::ChannelLines::Feed;

struct Seen {
    std::vector<std::string> lines;
    void operator()(std::string_view line) { lines.emplace_back(line); }
};

// A line one byte under the limit, at the limit, and one byte over, each with its newline in the same read.
void test_whole_line_at_the_limit(std::size_t limit) {
    for (const std::size_t size : {limit - 1, limit}) {
        engine::ChannelLines lines(limit);
        Seen seen;
        const std::string text = std::string(size, 'a') + "\n";
        CHECK(lines.feed(7, text, seen) == Feed::ok);
        CHECK(seen.lines.size() == 1 && seen.lines[0].size() == size);
        CHECK(lines.buffered_bytes(7) == 0);
    }
    engine::ChannelLines lines(limit);
    Seen seen;
    const std::string over = std::string(limit + 1, 'a') + "\n";
    CHECK(lines.feed(7, over, seen) == Feed::too_long);
    CHECK(seen.lines.empty());
    CHECK(lines.buffered_bytes(7) == 0 && lines.channel_count() == 0);
}

// The same three lines arriving in pieces: what is held follows what was fed up to the limit, and the read that
// passes it is the one refused, newline or not.
void test_split_line_at_the_limit(std::size_t limit, std::size_t piece) {
    for (const std::size_t size : {limit - 1, limit}) {
        engine::ChannelLines lines(limit);
        Seen seen;
        const std::string body(size, 'b');
        std::size_t fed = 0;
        while (fed < size) {
            const std::size_t n = std::min(piece, size - fed);
            CHECK(lines.feed(3, std::string_view(body).substr(fed, n), seen) == Feed::ok);
            fed += n;
            CHECK(lines.buffered_bytes(3) == fed);
            CHECK(lines.buffered_bytes(3) <= limit);
        }
        CHECK(seen.lines.empty());
        CHECK(lines.feed(3, "\n", seen) == Feed::ok);
        CHECK(seen.lines.size() == 1 && seen.lines[0] == body);
        CHECK(lines.buffered_bytes(3) == 0);
    }
    // One byte over, no newline ever: refused at the byte that passes the limit, nothing kept.
    engine::ChannelLines lines(limit);
    Seen seen;
    const std::string body(limit, 'c');
    std::size_t fed = 0;
    while (fed < limit) {
        const std::size_t n = std::min(piece, limit - fed);
        CHECK(lines.feed(3, std::string_view(body).substr(fed, n), seen) == Feed::ok);
        fed += n;
    }
    CHECK(lines.buffered_bytes(3) == limit);
    CHECK(lines.feed(3, "c", seen) == Feed::too_long);
    CHECK(seen.lines.empty());
    CHECK(lines.buffered_bytes(3) == 0 && lines.channel_count() == 0);
}

void test_order_carriage_returns_and_channels() {
    const std::size_t limit = 8;
    {
        // Lines before the over-long one are delivered; it and what follows it are not.
        engine::ChannelLines lines(limit);
        Seen seen;
        CHECK(lines.feed(1, "one\n\ntwo\n123456789\nthree\n", seen) == Feed::too_long);
        CHECK(seen.lines.size() == 2 && seen.lines[0] == "one" && seen.lines[1] == "two");
    }
    {
        // The over-long line starts in one read and passes the limit in the next, with a line after it.
        engine::ChannelLines lines(limit);
        Seen seen;
        CHECK(lines.feed(1, "ok\n12345", seen) == Feed::ok);
        CHECK(lines.feed(1, "6789\nlater\n", seen) == Feed::too_long);
        CHECK(seen.lines.size() == 1 && seen.lines[0] == "ok");
    }
    {
        // A carriage return before the newline is dropped from the line and counts toward the limit, as in v1.
        engine::ChannelLines lines(limit);
        Seen seen;
        CHECK(lines.feed(1, "1234567\r\n", seen) == Feed::ok);
        CHECK(seen.lines.size() == 1 && seen.lines[0] == "1234567");
        CHECK(lines.feed(1, "12345678\r\n", seen) == Feed::too_long);
        CHECK(seen.lines.size() == 1);
    }
    {
        // One channel passing the limit leaves another channel's line as it was.
        engine::ChannelLines lines(limit);
        Seen seen;
        CHECK(lines.feed(2, "half", seen) == Feed::ok);
        CHECK(lines.feed(1, "123456789", seen) == Feed::too_long);
        CHECK(lines.buffered_bytes(2) == 4 && lines.channel_count() == 1);
        CHECK(lines.feed(2, "-two\n", seen) == Feed::ok);
        CHECK(seen.lines.size() == 1 && seen.lines[0] == "half-two");
        lines.erase(2);
        CHECK(lines.channel_count() == 0);
    }
}

// A peer that sends bytes and never a newline, read the way the loop reads (kChannelReadBytes a pass): the reader
// holds the limit at most, and the pass that takes it over ends the channel.
void test_no_newline_costs_the_limit() {
    engine::ChannelLines lines;
    Seen seen;
    const std::string chunk(engine::kChannelReadBytes, 'x');
    std::size_t fed = 0, peak = 0;
    Feed last = Feed::ok;
    while (last == Feed::ok && fed < (64u << 20)) {
        last = lines.feed(9, chunk, seen);
        fed += chunk.size();
        peak = std::max(peak, lines.buffered_bytes(9));
    }
    CHECK(last == Feed::too_long);
    CHECK(fed == engine::kMaxChannelLineBytes + engine::kChannelReadBytes);
    CHECK(peak == engine::kMaxChannelLineBytes);
    CHECK(seen.lines.empty() && lines.channel_count() == 0);
}

void test_reply_names_the_error() {
    CHECK(engine::kMaxChannelLineBytes == (1u << 20));
    const std::string reply = engine::channel_line_too_long_reply(engine::kMaxChannelLineBytes);
    CHECK(reply.find(R"("ok":false)") != std::string::npos);
    CHECK(reply.find(R"("error":"line-too-long: )") != std::string::npos);
    CHECK(reply.find("1048576") != std::string::npos);
    CHECK(reply.find('\n') == std::string::npos);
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
    std::size_t closed = 0, peak_buffered = 0;

    void pass(link::Session& server) {
        for (const link::ChannelId cid : server.channels()) {
            link::ChannelStatus st;
            if (!server.channel_status(cid, st) || !st.open || st.name != "nexus.mcp") continue;
            if (st.local_closed) {
                lines.erase(cid);
                continue;
            }
            if (st.readable_bytes > 0) {
                const bool open = engine::read_line_channel(server, cid, lines, [&](std::string_view line) {
                    line_sizes.push_back(line.size());
                    const std::string reply = "{\"ok\":true,\"bytes\":" + std::to_string(line.size()) + "}\n";
                    (void)server.write_channel(cid, reply.data(), reply.size());
                });
                if (!open) ++closed;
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

void test_channel_closed_with_named_error_over_the_link() {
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
    bool client_saw_end = false;
    const auto read_replies = [&] {
        std::string got;
        const link::Status rs = client.read_channel_string(cid, 4096, got);
        replies += got;
        if (rs.code == link::Code::closed) client_saw_end = true;
    };

    // A line of exactly the limit is read and answered.
    const std::size_t limit = engine::kMaxChannelLineBytes;
    CHECK(send_all(pair, client, server, side, cid, std::string(limit, 'a') + "\n"));
    for (int i = 0; i < 400000 && replies.find('\n') == std::string::npos; ++i) {
        round(pair, client, server, side);
        read_replies();
    }
    CHECK(side.line_sizes.size() == 1 && side.line_sizes[0] == limit);
    CHECK(replies == "{\"ok\":true,\"bytes\":" + std::to_string(limit) + "}\n");
    CHECK(side.closed == 0);
    replies.clear();

    // One byte more and no newline: the channel is closed with the named error, and the line is never delivered.
    CHECK(send_all(pair, client, server, side, cid, std::string(limit + 1, 'b')));
    for (int i = 0; i < 400000 && !client_saw_end; ++i) {
        round(pair, client, server, side);
        read_replies();
    }
    CHECK(side.closed == 1);
    CHECK(side.line_sizes.size() == 1);
    // The read that passed the limit was at most kChannelReadBytes long, and nothing past the limit was ever held.
    CHECK(side.peak_buffered <= limit);
    CHECK(side.peak_buffered + engine::kChannelReadBytes > limit);
    CHECK(replies == engine::channel_line_too_long_reply(limit) + "\n");
    CHECK(replies.find(std::string(engine::kChannelLineTooLong)) != std::string::npos);
    CHECK(client_saw_end);
    link::ChannelStatus st;
    CHECK(server.channel_status(cid, st) && st.local_closed);
    CHECK(side.lines.channel_count() == 0);

    // What the peer sends after that is not read into the engine: the reader holds nothing of the channel.
    (void)client.write_channel(cid, "more\n", 5);
    for (int i = 0; i < 200; ++i) round(pair, client, server, side);
    CHECK(side.line_sizes.size() == 1);
    CHECK(side.lines.channel_count() == 0 && side.closed == 1);
}

}  // namespace

int main() {
    test_whole_line_at_the_limit(8);
    test_whole_line_at_the_limit(engine::kMaxChannelLineBytes);
    test_split_line_at_the_limit(8, 1);
    test_split_line_at_the_limit(engine::kMaxChannelLineBytes, 4096);
    test_split_line_at_the_limit(engine::kMaxChannelLineBytes, engine::kChannelReadBytes);
    test_order_carriage_returns_and_channels();
    test_no_newline_costs_the_limit();
    test_reply_names_the_error();
    test_channel_closed_with_named_error_over_the_link();
    return check::finish("app_engine_channel_lines_test");
}
