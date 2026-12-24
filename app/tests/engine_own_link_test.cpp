// A client may only lose its own connection. Core's two children run here by their real entry (run_unified_l6_side), and
// this test is core between them: it answers, relays and beats as core/supervisor/peer.cpp does.
//
//   hostile    the test speaks as the window. Whatever it sends, the server child lives, answers core and its AIs, and
//              takes a good window in afterwards
//   endless    a window that breaks each link the moment it has it: the server gives it a few links, not its whole loop
//   broken     both children are real, and bytes are spoilt on the way, each way: neither exits, and they link again
//   elsewhere  a window over a link of its own (pump_sync): the same bytes end nothing but its sync
#include "app/sync/prompt_outbox.h"
#include "app/sync/wire.h"
#include "desktop_test_harness.h"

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

std::uint64_t id_of(const std::string& name) {
    return name == kState ? 256u : name == "app.pair.sync.cmd" ? 257u : name == "app.pair.sync.blob" ? 258u : 0u;
}

// One child, on a thread, and core's end of its connection.
class Child {
public:
    Child(ci::Side side, engine::EngineConfig config) : session_(ci::Role::core) {
        require(cp::local_pair(core_, app_).ok(), "a connection");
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
        if (exited || !session_.send(core_, m).ok()) throw std::runtime_error("the child is gone: " + error());
    }
    void relay(const ci::Channel& ch) { send(ch.op, ch.name, ch.id, ch.payload, ch.reason); }

    // What core does with it for a moment: a beat now and then, and what it says goes to `heard`.
    void turn() {
        if (exited) throw std::runtime_error("the child ended: " + error());
        if (ready && Clock::now() - beaten_ > std::chrono::milliseconds(20)) {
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
            if (!got) break;
            if (m.kind == ci::MessageKind::ready) ready = true;
            if (m.kind == ci::MessageKind::heartbeat) answered = m.heartbeat.round;
            if (m.kind == ci::MessageKind::channel) {
                if (m.channel.name == kState && m.channel.op == ci::ChannelOp::close) ++closes;
                if (m.channel.name == kState && m.channel.op == ci::ChannelOp::open) ++opens;
                if (m.channel.name == "nexus.engine.rpc") ++replies;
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
    bool until(Done&& done, int ms = 10000) {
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

    bool ready = false;
    std::uint64_t answered = 0;
    int closes = 0, opens = 0, replies = 0;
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

struct World {
    explicit World(const char* repo_root) : state("nexus-own-link"), away("nexus-own-link-window") {
        write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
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
    require(server.until([&] {
                (void)window.tick();
                for (const auto& row : window.list("session_transcript")) {
                    if (std::string(row.value.begin(), row.value.end()).find("The AI goes on.") != std::string::npos) return true;
                }
                return false;
            }),
            "its AI answers a good window's prompt");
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

void endless(const char* repo_root) {
    World w(repo_root);
    Child server(ci::Side::server, w.config);
    const store::Bytes junk(3000, 0xA5);
    int broken = 0;
    const auto end = Clock::now() + std::chrono::milliseconds(3000);
    server.send(ci::ChannelOp::data, kState, 256, junk);
    while (Clock::now() < end) {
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
    bool spoil_to_server = false, spoil_to_window = false;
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
        ci::Channel passed = ch;
        if (ch.op == ci::ChannelOp::data && ch.name == kState) ++states;
        if (spoil_to_window && ch.op == ci::ChannelOp::data) {
            for (auto& b : passed.payload) b = static_cast<std::uint8_t>(~b);
            spoil_to_window = false;
        }
        window.relay(passed);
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
        std::cerr << "usage: app_engine_own_link_test <repo-root>\n";
        return 2;
    }
    try {
        hostile(argv[1]);
        endless(argv[1]);
        broken(argv[1]);
        elsewhere(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "app_engine_own_link_test: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_own_link_test: passed\n";
    return 0;
}
