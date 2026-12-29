// A client may only lose its own connection. Core's two children run here by their real entry (run_unified_l6_side), and
// this test is core between them: it answers, relays and beats as core/supervisor/peer.cpp does.
//
//   stopped    what must still end the server does: a store that fails; and an update's drain with the link down
//   hostile    the test speaks as the window. Whatever it sends, the server child lives, answers core and its AIs, and
//              takes a good window in afterwards
//   endless    a window that breaks each link the moment it has it: the server gives it a few links, not its whole loop
//   broken     both children are real, and bytes are spoilt on the way, each way: neither exits, and they link again
//   elsewhere  a window over a link of its own (pump_sync): the same bytes end nothing but its sync
#include "app/sync/prompt_outbox.h"
#include "app/sync/wire.h"
#include "desktop_test_harness.h"

#include <time.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <iostream>
#include <thread>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
using Clock = std::chrono::steady_clock;

constexpr const char* kState = "app.pair.sync.state";

// How long this test waits for what must come. On a machine that is full an answer has taken 37 s: only a wait this long says
// that it does not come. How much the server does before it answers is counted in processor time (answers_in_time).
constexpr int kComesMs = 120'000;
// The server's own time for one answer. All that this test gives it to do takes it less than half a second (measured: at most 93 ms
// before one answer); a server that made its whole state anew for each request would need many seconds.
constexpr long long kAnswerMs = 2000;

std::uint64_t id_of(const std::string& name) {
    return name == kState ? 256u : name == "app.pair.sync.cmd" ? 257u : name == "app.pair.sync.blob" ? 258u : 0u;
}

// One child, on a thread, and core's end of its connection.
class Child {
public:
    Child(ci::Side side, engine::EngineConfig config) : session_(ci::Role::core) {
        require(cp::local_pair(core_, app_).ok(), "a connection");
        cp::give_room(core_);       // as core and Nexus.app make it
        cp::give_room(app_);
        options_.struct_size = sizeof options_;
        options_.abi_version = NEXUS_APP_ABI_VERSION;
        options_.connection_handle = app_.get();
        thread_ = std::thread([this, side, config = std::move(config)] {
            exit_code = engine::run_unified_l6_side(side, &options_, config);
            app_.reset();
            exited = true;
        });
        ci::Hello hello{};
        require(session_.accept_hello(core_, hello).ok(), "the child's hello");
        require(until([&] { return ready; }), "the child is ready");
    }
    ~Child() {
        core_.reset();
        thread_.join();
    }

    void send(ci::ChannelOp op, const std::string& name, std::uint64_t id, const store::Bytes& payload = {},
              const std::string& reason = {}) {
        ci::Message m{};
        m.kind = ci::MessageKind::channel;
        m.channel = {op, id, name, reason, payload};
        if (exited) throw std::runtime_error("the child is gone: " + error());
        if (const auto st = session_.send(core_, m); !st.ok()) throw std::runtime_error("the child does not take " + name + ": " + st.what);
    }
    void relay(const ci::Channel& ch) { send(ch.op, ch.name, ch.id, ch.payload, ch.reason); }

    // What core does with it for a moment: a beat now and then, and what it says goes to `heard`.
    void turn() {
        if (handed_over) return;
        const bool over = exited;       // what it said before it ended is still read
        if (!over && ready && Clock::now() - beaten_ > std::chrono::milliseconds(20)) {
            beaten_ = Clock::now();
            ci::Message beat{};
            beat.kind = ci::MessageKind::heartbeat;
            beat.heartbeat = {ci::Side::server, ++round_};
            require(session_.send(core_, beat).ok(), "a beat");
        }
        for (int i = 0; i < 64; ++i) {
            ci::Message m{};
            bool got = false;
            if (const auto st = session_.poll_recv(core_, m, got); !st.ok()) throw std::runtime_error("the child is gone: " + error() + " " + st.what);
            if (!got) {
                if (over) throw std::runtime_error("the child ended: " + error());
                break;
            }
            if (m.kind == ci::MessageKind::ready) ready = true;
            if (m.kind == ci::MessageKind::handover) {
                handed_over = true;
                return;     // and it ends
            }
            if (m.kind == ci::MessageKind::heartbeat) answered = m.heartbeat.round;
            if (m.kind == ci::MessageKind::channel) {
                if (m.channel.name == kState && m.channel.op == ci::ChannelOp::close) ++closes;
                if (m.channel.name == kState && m.channel.op == ci::ChannelOp::open) ++opens;
                if (m.channel.name == "nexus.engine.rpc") ++replies;
                if (m.channel.name == "app.pair.sync.cmd") command_bytes += m.channel.payload.size();
                unheard_.push_back(std::move(m.channel));
            }
        }
        tell();
    }
    // What it said before anybody listened is kept for whoever does.
    void forget() { unheard_.clear(); }
    void tell() {
        while (heard && !unheard_.empty()) {
            const ci::Channel next = std::move(unheard_.front());
            unheard_.pop_front();
            heard(next);
        }
    }
    template <class Done>
    bool until(Done&& done, int ms = kComesMs) {
        const auto end = Clock::now() + std::chrono::milliseconds(ms);
        while (!done()) {
            if (Clock::now() > end) return false;
            turn();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }
    // It answers core's beat and an AI's side of it answers a call: its loop goes round.
    void lives(const char* when) {
        const auto beat = round_;
        const int before = replies;
        const std::string call = R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})";
        send(ci::ChannelOp::data, "nexus.engine.rpc", 9, store::Bytes(call.begin(), call.end()));
        require(until([&] { return answered > beat && replies > before; }), when);
    }

    bool ready = false, handed_over = false;
    void beat_no_more() { beaten_ = Clock::now() + std::chrono::hours(1); }
    std::uint64_t answered = 0;
    int closes = 0, opens = 0, replies = 0;
    std::size_t command_bytes = 0;      // of its answers to a window's commands
    std::function<void(const ci::Channel&)> heard;
    std::atomic<bool> exited{false};
    int exit_code = 0;

private:
    std::string error() const { return exited ? std::string(options_.error_buf) : std::string("still running"); }

    cp::Handle core_, app_;
    NexusAppRunOptions options_{};
    ci::Session session_;
    std::thread thread_;
    std::uint64_t round_ = 0;
    Clock::time_point beaten_{};
    std::deque<ci::Channel> unheard_;
};

// The processor time of this process but for the calling thread's: here, the server's.
long long others_ms() {
    const auto of = [](clockid_t clock) {
        timespec at{};
        require(::clock_gettime(clock, &at) == 0, "a processor clock");
        return static_cast<long long>(at.tv_sec) * 1000 + at.tv_nsec / 1'000'000;
    };
    return of(CLOCK_PROCESS_CPUTIME_ID) - of(CLOCK_THREAD_CPUTIME_ID);
}

// The server answers all the while: what it does before one answer is little. That is told in processor time. The time on the
// wall is the machine's too, and that of all else that runs there: one answer took 29 s on CI's Mac at a load of 150.
void answers_in_time(Child& server, const char* when) {
    const auto began = Clock::now();
    long long longest = 0;
    for (int i = 0; i < 5; ++i) {
        const auto before = others_ms();
        server.lives(when);
        longest = std::max(longest, others_ms() - before);
    }
    std::fprintf(stderr, "%s: 5 answers in %lld ms, the server's own time for one %lld ms at most\n", when,
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()), longest);
    require(longest < kAnswerMs, "and it takes little of the server's time");
}

struct World {
    explicit World(const char* repo_root) : state("nexus-own-link"), away("nexus-own-link-window") {
        write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true,"memory":false}]})");
        config.state_dir = state.path.string();
        config.game_dir = repo_root;
        config.repo_root = repo_root;
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2d7c9";
        config.driver_process_host_override = &host;
        window_config.game_dir = repo_root;
        window_config.repo_root = repo_root;
        window_config.state_dir = away.path.string();
        window_config.composer_checkpoint_path = (away.path / "composers.bin").string();
        window_config.roster_selection_path = (away.path / "selection.bin").string();
    }
    Scratch state, away;
    // The AI answers each prompt at once, on the server's own thread.
    PerSessionMockHost host{[](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") == std::string_view::npos) return {};
        return {make_text_delta("The AI goes on."),
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                R"({"type":"result","subtype":"success","is_error":false,"result":"The AI goes on."})"};
    }};
    engine::EngineConfig config, window_config;
};

// A good window's sync over what the test relays.
class Relay final : public sync::ChannelTransport {
public:
    explicit Relay(Child& server) : server_(server) {
        server.forget();    // what was said on the links before this one
        server.heard = [this](const ci::Channel& ch) {
            if (ch.op == ci::ChannelOp::data && id_of(ch.name) != 0) in_[ch.name].insert(in_[ch.name].end(), ch.payload.begin(), ch.payload.end());
        };
    }
    ~Relay() override { server_.heard = {}; }
    void forget() { in_.clear(); }
    sync::Status send(const std::string& channel, const void* data, std::size_t size) override {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        const std::string name = "app.pair." + channel;
        server_.send(ci::ChannelOp::data, name, id_of(name), store::Bytes(bytes, bytes + size));
        return sync::Status::ok();
    }
    sync::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
        auto& queue = in_["app.pair." + channel];
        got = std::min(capacity, queue.size());
        std::copy_n(queue.begin(), got, static_cast<std::uint8_t*>(data));
        queue.erase(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(got));
        return sync::Status::ok();
    }

private:
    Child& server_;
    std::map<std::string, std::deque<std::uint8_t>> in_;
};

// What the window holds of the session's transcript and its queue.
std::string words_in(sync::WindowSync& window, const std::string& session) {
    std::uint64_t open = 0;
    std::vector<sync::SyncedTranscriptEntry> entries;
    std::string said;
    if (sync::read_replicated_session_transcript(window, std::stoull(session), open, entries)) {
        for (const auto& entry : entries) said += entry.text + "\n";
    }
    for (const auto& row : window.list("session_prompt_queue")) said.append(row.value.begin(), row.value.end()).push_back('\n');
    return said;
}

void good_window(Child& server, const char* what) {
    Relay relay(server);
    sync::WindowSync window(relay);
    require(window.send_hello().is_ok(), "hello");
    std::string session;
    require(server.until([&] {
                (void)window.tick();
                if (const auto row = window.get("roster", "primary:alpha")) session.assign(row->value.begin(), row->value.end());
                return window.ready() && !session.empty();
            }),
            what);
    require(window.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload({session, "are you there?"})).is_ok(), "a prompt");
    std::string shown;
    if (!server.until([&] {
            (void)window.tick();
            shown = words_in(window, session);
            return shown.find("The AI goes on.") != std::string::npos;
        })) {
        for (const auto& answer : window.take_command_results()) {
            shown += (answer.accepted ? "taken " : "refused ") + std::string(answer.payload.begin(), answer.payload.end()) + "\n";
        }
        for (char& c : shown) if (static_cast<unsigned char>(c) < 32 && c != '\n') c = '.';
        throw std::runtime_error(std::string(what) + ": its AI does not answer; there is\n" + shown);
    }
}

std::size_t count(const std::string& text, const std::string& words) {
    std::size_t n = 0;
    for (auto at = text.find(words); at != std::string::npos; at = text.find(words, at + 1)) ++n;
    return n;
}

store::Bytes frame(sync::wire::MsgType type, const store::Bytes& body, std::uint16_t major = sync::kWireMajor,
                   std::uint16_t min_reader = sync::kMinReaderMajor) {
    sync::SyncVersion version;
    version.wire_major = major;
    version.min_reader_major = min_reader;
    return sync::wire::encode_frame(version, type, store::ByteSpan(body));
}

struct Attack {
    const char* name;
    const char* channel;
    std::uint64_t id;
    store::Bytes bytes;
};

std::vector<Attack> attacks() {
    using sync::wire::MsgType;
    const store::Bytes junk(3000, 0xA5);
    return {
        {"bytes that are no frame", kState, 256, junk},
        {"a hello that is none", kState, 256, frame(MsgType::WindowHello, {1, 2, 3})},
        {"a frame only a server sends", kState, 256, frame(MsgType::DeltaBatch, junk)},
        {"a version that cannot be read", kState, 256, frame(MsgType::WindowHello, junk, 99, 99)},
        {"a command that is none", "app.pair.sync.cmd", 257, frame(MsgType::Command, {0xFF})},
        {"an image request that is none", "app.pair.sync.blob", 258, frame(MsgType::BlobRequest, {0xFF})},
        {"a file's piece that is none", "app.pair.sync.blob", 258, frame(MsgType::UploadChunk, {0xFF})},
        {"the wrong channel id", kState, 257, junk},
        {"a channel that is not the sync's", "app.pair.other", 9, junk},
    };
}

void hostile(const char* repo_root) {
    for (const auto& attack : attacks()) {
        World w(repo_root);
        Child server(ci::Side::server, w.config);
        const std::string what = std::string("hostile, ") + attack.name + ": ";
        server.send(ci::ChannelOp::data, attack.channel, attack.id, attack.bytes);
        if (!server.until([&] { return server.closes == 1; })) throw std::runtime_error(what + "the link did not end");
        server.lives((what + "the server goes on").c_str());
        // More of the same on a link that is no more, and then a window that starts over.
        server.send(ci::ChannelOp::data, attack.channel, attack.id, attack.bytes);
        server.lives((what + "and on").c_str());
        require(server.opens == 0, "no link is made before the window has let go of the old one");
        server.send(ci::ChannelOp::open, kState, 256);
        if (!server.until([&] { return server.opens == 1; })) throw std::runtime_error(what + "no new link");
        good_window(server, (what + "a good window is taken in").c_str());
        require(server.closes == 1, "and its link holds");
    }
}

// A window may name any number under app.pair.*: it closes and feeds no connection but its own.
void others_connections(const char* repo_root) {
    World w(repo_root);
    Child server(ci::Side::server, w.config);
    server.lives("a call on the engine's connection 9");
    for (const std::uint64_t id : {std::uint64_t{0}, std::uint64_t{9}, std::uint64_t{1} << 48}) {
        server.send(ci::ChannelOp::close, "app.pair.other", id);
        server.lives("which no window can close");
    }
    require(server.closes == 1, "the window lost its own link for it");
    // An image needs the engine's own connection, and it is still there.
    server.send(ci::ChannelOp::open, kState, 256);
    require(server.until([&] { return server.opens == 1; }), "another link");
    good_window(server, "a window links");
}

// What a window sends in good form is much work: core's beat and the AIs' calls are answered all the while.
void busy(const char* repo_root) {
    World w(repo_root);
    Child server(ci::Side::server, w.config);
    store::Writer hello;
    hello.str("window-busy");
    hello.u64(0);
    hello.u64(0);
    hello.u8(1);        // the whole state, each time
    hello.u64(77);
    const store::Bytes one = frame(sync::wire::MsgType::WindowHello, hello.take());
    store::Bytes many;
    for (int i = 0; i < 400; ++i) many.insert(many.end(), one.begin(), one.end());
    const auto began = Clock::now();
    for (int i = 0; i < 20; ++i) {
        server.send(ci::ChannelOp::data, kState, 256, many);
        server.turn();      // core reads whatever it sends
        server.forget();
    }
    std::fprintf(stderr, "8000 requests sent in %lld ms\n",
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()));
    answers_in_time(server, "the server answers between two of a window's requests");
}

// The same with commands, each of which the server writes down: as many as it holds before their hello, and as many again.
void busy_with_commands(const char* repo_root) {
    World w(repo_root);
    Child server(ci::Side::server, w.config);
    Relay relay(server);
    const auto command = [](std::uint64_t seq) {
        store::Writer w;
        w.str("window-busy");
        w.u64(seq);
        w.str("nothing.of.the.kind");
        w.bytes(store::Bytes{});
        w.u64(77);
        return frame(sync::wire::MsgType::Command, w.take());
    };
    // Ahead of its hello, and out of order until it is in: the server holds them.
    store::Bytes held;
    for (std::uint64_t seq = 2; seq < 1026; ++seq) {
        const auto one = command(seq);
        held.insert(held.end(), one.begin(), one.end());
    }
    server.send(ci::ChannelOp::data, "app.pair.sync.cmd", 257, held);
    server.lives("the server answers with a window's commands held");
    store::Writer hello;
    hello.str("window-busy");
    hello.u64(0);
    hello.u64(1);
    hello.u8(1);
    hello.u64(77);
    server.send(ci::ChannelOp::data, kState, 256, frame(sync::wire::MsgType::WindowHello, hello.take()));
    // And then one at a time, as many messages as fit in core's hands.
    for (std::uint64_t seq = 1026; seq < 3000; ++seq) {
        server.send(ci::ChannelOp::data, "app.pair.sync.cmd", 257, command(seq));
        if (seq % 50 == 0) server.turn();
    }
    // That the answers come between the commands is the loop's: after five of them there is most often more of the work still to be
    // done. Where there is none, for the disk was fast or the machine gave this side no time, one command more has its answer:
    // the server is through them all, and none is stuck.
    answers_in_time(server, "the server answers between a window's commands");
    const std::size_t done = server.command_bytes;
    if (!server.until([&] { return server.command_bytes > done; }, 1000)) {
        std::fprintf(stderr, "the window's commands were all done before the fifth answer\n");
        server.send(ci::ChannelOp::data, "app.pair.sync.cmd", 257, command(3000));
        require(server.until([&] { return server.command_bytes > done; }), "every command has its answer");
    }
    require(server.closes == 0, "for they are all in good form");
}

// Core reads nothing for longer than a write to it once waited (5 s), for its window does not: the server's loop goes on,
// what it has to say waits its turn, and nothing is lost of it.
void unread(const char* repo_root) {
    World w(repo_root);
    Child server(ci::Side::server, w.config);
    store::Writer hello;
    hello.str("window-unread");
    hello.u64(0);
    hello.u64(0);
    hello.u8(1);
    hello.u64(77);
    const store::Bytes one = frame(sync::wire::MsgType::WindowHello, hello.take());
    server.lives("a server");
    const auto end = Clock::now() + std::chrono::milliseconds(5600);
    int asked = 0;      // each is taken in, though nobody reads its answer: a send that is not throws
    while (Clock::now() < end || asked < 1001) {    // a full machine lets this side ask less often
        server.send(ci::ChannelOp::data, kState, 256, one);     // the whole state again
        ++asked;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    server.lives("the server is there, and answers");
    require(server.closes == 0, "and its window has not lost its link");
}

// The window's prompt is on its way when the link is spoilt: it goes again on the next, and the AI has it once.
void once(const char* repo_root) {
    World w(repo_root);
    std::atomic<int> prompts{0};
    PerSessionMockHost counts([&](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"type\":\"user\"") != std::string_view::npos) ++prompts;
        return {};
    });
    w.config.driver_process_host_override = &counts;
    Child server(ci::Side::server, w.config);
    Relay relay(server);
    sync::WindowSync window(relay);
    require(window.send_hello().is_ok(), "hello");
    std::string session;
    const auto tick = [&] {
        (void)window.tick();
        if (const auto row = window.get("roster", "primary:alpha")) session.assign(row->value.begin(), row->value.end());
        return window.ready() && !session.empty();
    };
    require(server.until(tick), "the window links");
    for (int round = 1; round <= 3; ++round) {
        const int closes = server.closes, opens = server.opens;
        // Before it, after it, and with the answer on its way.
        if (round == 1) server.send(ci::ChannelOp::data, kState, 256, store::Bytes(3000, 0xA5));
        require(window.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload({session, "say this once"})).is_ok(), "a prompt");
        if (round == 2) (void)window.tick();
        if (round == 3) {
            // The server has the prompt and has answered it, and the answer is never read.
            const auto beat = server.answered;
            require(server.until([&] { return server.answered > beat + 3; }), "the server has taken the prompt");
        }
        if (round != 1) server.send(ci::ChannelOp::data, kState, 256, store::Bytes(3000, 0xA5));
        require(server.until([&] { return server.closes == closes + 1; }), "the link ends");
        relay.forget();
        server.send(ci::ChannelOp::open, kState, 256);
        require(server.until([&] { return server.opens == opens + 1; }), "there is another");
        window.on_link_reconnected();
        require(server.until([&] {
                    tick();
                    return window.pending_command_count() == 0;
                }),
                "the prompt has its answer");
    }
    require(server.until([&] { return prompts.load() >= 1; }), "the AI has a prompt");
    std::size_t accepted = 0;
    for (const auto& answer : window.take_command_results()) accepted += answer.accepted ? 1 : 0;
    require(accepted == 3, "each of the three is answered once");
    std::size_t said = 0;
    require(server.until([&] {
                tick();
                said = count(words_in(window, session), "say this once");
                return said >= 3;
            }),
            "each is there");
    for (int i = 0; i < 100; ++i) {
        server.turn();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(prompts.load() == 1, "one turn is open, and the first prompt went to the AI once");
}

void stopped(const char* repo_root) {
    {
        World w(repo_root);
        store::MemFs disk;
        w.config.store_fs_override = &disk;
        Child server(ci::Side::server, w.config);
        Relay relay(server);
        sync::WindowSync window(relay);
        require(window.send_hello().is_ok(), "hello");
        std::string session;
        require(server.until([&] {
                    (void)window.tick();
                    if (const auto row = window.get("roster", "primary:alpha")) session.assign(row->value.begin(), row->value.end());
                    return window.ready() && !session.empty();
                }),
                "a window links");
        disk.fail_next_sync(1000);
        (void)window.send_command(sync::kCmdSessionSubmitPrompt, sync::encode_submit_prompt_payload({session, "it cannot be kept"}));
        bool ended = false;
        try {
            ended = server.until([&] {
                (void)window.tick();
                return server.exited.load();
            });
        } catch (const std::exception&) {
            ended = true;
        }
        for (int i = 0; i < kComesMs && !server.exited; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        require(ended && server.exited && server.exit_code == static_cast<int>(cp::Code::os),
                "a store that failed ends the server, whoever's command it was");
    }
    {
        World w(repo_root);
        Child server(ci::Side::server, w.config);
        server.send(ci::ChannelOp::data, kState, 256, store::Bytes(3000, 0xA5));
        require(server.until([&] { return server.closes == 1; }), "the link ends");
        server.send(ci::ChannelOp::open, kState, 256);
        server.beat_no_more();
        server.send(ci::ChannelOp::data, "nexus.runtime.drain", 1);
        require(server.until([&] { return server.handed_over; }), "an update's drain goes through while the link rests");
    }
}

void endless(const char* repo_root) {
    World w(repo_root);
    Child server(ci::Side::server, w.config);
    const store::Bytes junk(3000, 0xA5);
    int broken = 0;
    const auto end = Clock::now() + std::chrono::milliseconds(3000);
    server.send(ci::ChannelOp::data, kState, 256, junk);
    const auto last = end + std::chrono::milliseconds(kComesMs);
    while (Clock::now() < end || (server.closes < 2 && Clock::now() < last)) {
        server.turn();
        if (server.closes > broken) {
            ++broken;
            server.send(ci::ChannelOp::open, kState, 256);
        }
        server.send(ci::ChannelOp::data, kState, 256, junk);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(server.closes >= 2, "it breaks one link after another");
    require(server.closes <= 5, "and is given fewer and fewer");
    server.lives("the server goes on beside a window that never stops");
}

void broken(const char* repo_root) {
    World w(repo_root);
    Child server(ci::Side::server, w.config), window(ci::Side::window, w.window_config);
    // Core's relay, which can spoil what passes.
    bool spoil_to_server = false;
    int hellos = 0, states = 0;
    window.heard = [&](const ci::Channel& ch) {
        if (id_of(ch.name) == 0) return;
        ci::Channel passed = ch;
        if (ch.op == ci::ChannelOp::data && ch.name == kState) ++hellos;
        if (spoil_to_server && ch.op == ci::ChannelOp::data) {
            for (auto& b : passed.payload) b = static_cast<std::uint8_t>(~b);
            spoil_to_server = false;
        }
        server.relay(passed);
    };
    server.heard = [&](const ci::Channel& ch) {
        if (id_of(ch.name) == 0) return;
        if (ch.op == ci::ChannelOp::data && ch.name == kState) ++states;
        window.relay(ch);
    };
    const auto both = [&](auto&& done, const char* what) {
        require(server.until([&] {
                    window.turn();
                    return done();
                }),
                what);
    };
    both([&] { return hellos >= 1 && states >= 1; }, "the two children link");

    for (int round = 0; round < 2; ++round) {
        // Bytes nobody can read reach the server, as if the window had sent them; and then the window, from the server.
        const int opens = server.opens, said = hellos, told = states;
        if (round == 0) server.send(ci::ChannelOp::data, kState, 256, store::Bytes(3000, 0xA5));
        else window.send(ci::ChannelOp::data, kState, 256, store::Bytes(3000, 0xA5));
        both([&] { return server.opens > opens && hellos > said && states > told; }, "the link ends, and there is another");
        server.lives("the server goes on");
        const auto beat = window.answered;
        both([&] { return window.answered > beat + 2; }, "and so does the window");
    }
    // What the window sends of its own accord is spoilt too.
    const int opens = server.opens;
    spoil_to_server = true;
    window.send(ci::ChannelOp::close, kState, 256, {}, "a link ended by hand");
    both([&] { return !spoil_to_server && server.opens > opens; }, "a link after that");
    server.send(ci::ChannelOp::data, kState, 256, store::Bytes(3000, 0xA5));
    server.lives("the server still goes on");
    server.heard = {};
    window.heard = {};
}

void elsewhere(const char* repo_root) {
    World w(repo_root);
    w.config.local_roster_window = true;
    engine::UnifiedServerEngine server(w.config);
    require(server.open().ok(), "a server");
    for (const auto& attack : attacks()) {
        sync::MemoryChannelPair pair;
        require(server.start_sync_channel(pair.server_side()).ok(), "a window's link");
        pair.inject_window_to_server(std::string(attack.channel).substr(9), store::ByteSpan(attack.bytes));
        for (int i = 0; i < 5; ++i) server.pump_sync();
        server.stop_sync_channel();
    }
    Desktop desktop(server, w.config);
    const auto alpha = desktop.tab("alpha");
    desktop.type_and_submit(alpha, "are you there?");
    require(desktop.pump_until([&] { return server.drivers().session(std::to_string(alpha.session_id))->turn_answered; }),
            "its AI answers the next window");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: app_engine_own_link_test <repo-root> [hostile | work | ends]\n";
        return 2;
    }
    const std::string part = argc > 2 ? argv[2] : "";
    int ran = 0;
    const auto run = [&](const char* of, const char* name, void (*test)(const char*)) {
        if (!part.empty() && part != of) return;
        const auto began = Clock::now();
        test(argv[1]);
        ++ran;
        std::fprintf(stderr, "%s: %lld ms\n", name,
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count()));
    };
    try {
        run("hostile", "hostile", hostile);
        run("hostile", "others' connections", others_connections);
        run("work", "busy", busy);
        run("work", "busy with commands", busy_with_commands);
        run("work", "unread", unread);
        run("ends", "once", once);
        run("ends", "stopped", stopped);
        run("ends", "endless", endless);
        run("ends", "broken", broken);
        run("ends", "elsewhere", elsewhere);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_own_link_test: " << e.what() << "\n";
        return 1;
    }
    if (ran == 0) {
        std::cerr << "app_engine_own_link_test: no part is called " << part << "\n";
        return 2;
    }
    std::cout << "app_engine_own_link_test: passed\n";
    return 0;
}
