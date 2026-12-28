// Functional: the server child's own loop (run_unified_l6_side over a local pair, on a thread) pushes what a driver says
// though its parent sends nothing, no heartbeat among it (audit 03-window M1: it came on the one-second heartbeat).
// Every wait has a bound; what is checked is that the words come at all without a message, never how fast.
#include "app/engine/engine.h"
#include "app/tests/claude_token_fixture.h"
#include "app/runtime/abi.h"
#include "app/sync/transcript_log.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <stdlib.h>
#if !defined(_WIN32)
#include <unistd.h>   // macOS declares mkdtemp here
#endif

namespace {

namespace ae = nexus::app::engine;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace drivers = nexus::app::drivers;
namespace sync_ns = nexus::app::sync;
namespace fs = std::filesystem;

// A mock harness written to from the test's thread and read from the server's.
class SharedHost final : public drivers::ProcessHost {
public:
    drivers::Status spawn(const drivers::HarnessLaunchSpec&, const std::vector<int>&,
                          std::unique_ptr<drivers::ProcessHandle>& out) override {
        out = std::make_unique<Handle>(*this);
        return drivers::Status::ok();
    }
    drivers::Status adopt(const drivers::HandoverProcessState&, std::unique_ptr<drivers::ProcessHandle>&) override {
        return drivers::Status::refused("adopt unused in fixture");
    }
    void say(std::string line) {
        std::lock_guard<std::mutex> g(mu_);
        lines_.push_back(std::move(line));
    }
    bool written() {
        std::lock_guard<std::mutex> g(mu_);
        return written_;
    }
    void hold_next_read(std::string line) {
        std::lock_guard<std::mutex> g(mu_);
        lines_.push_back(std::move(line));
        hold_read_ = true;
    }
    bool wait_for_held_read() {
        std::unique_lock<std::mutex> lock(mu_);
        return read_state_.wait_for(lock, std::chrono::seconds(5), [this] { return held_read_; });
    }
    void release_read() {
        {
            std::lock_guard<std::mutex> g(mu_);
            hold_read_ = false;
        }
        read_state_.notify_all();
    }

    // Read only after joining the server thread.
    bool closed_input = false;
    bool signalled = false;

private:
    class Handle final : public drivers::ProcessHandle {
    public:
        explicit Handle(SharedHost& host) : host_(host) {}
        drivers::Status write_line(std::string_view line) override {
            std::lock_guard<std::mutex> g(host_.mu_);
            if (line.find("go on") != std::string_view::npos) host_.written_ = true;
            return drivers::Status::ok();
        }
        drivers::Status close_stdin() override {
            host_.closed_input = true;
            return drivers::Status::ok();
        }
        drivers::Status read_lines(int, std::vector<std::string>& out, bool& eof) override {
            std::unique_lock<std::mutex> lock(host_.mu_);
            if (host_.hold_read_) {
                host_.held_read_ = true;
                host_.read_state_.notify_all();
                host_.read_state_.wait(lock, [this] { return !host_.hold_read_; });
            }
            out.assign(host_.lines_.begin(), host_.lines_.end());
            host_.lines_.clear();
            eof = false;
            return drivers::Status::ok();
        }
        drivers::ProcessExit poll_exit() override {
            return drivers::ProcessExit{host_.closed_input || host_.signalled, 0, std::nullopt};
        }
        drivers::Status terminate(bool) override {
            host_.signalled = true;
            return drivers::Status::ok();
        }
        std::int64_t pid() const override { return 6001; }
        drivers::Status detach_for_handover(drivers::HandoverProcessState&) override {
            return drivers::Status::refused("handover unused in fixture");
        }

    private:
        SharedHost& host_;
    };
    std::mutex mu_;
    std::condition_variable read_state_;
    std::deque<std::string> lines_;
    bool written_ = false;
    bool hold_read_ = false;
    bool held_read_ = false;
};

// The window's end of the pair: the same channels the parent relays.
class PairTransport final : public sync_ns::ChannelTransport {
public:
    PairTransport(ci::Session& session, const cp::Handle& conn) : session_(session), conn_(conn) {}
    std::uint64_t sends = 0;

    sync_ns::Status send(const std::string& channel, const void* data, std::size_t size) override {
        ++sends;
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        ci::Message m{};
        m.kind = ci::MessageKind::channel;
        const std::string name = "app.pair." + channel;
        const std::uint64_t id = channel == sync_ns::kChannelState ? 256 : channel == sync_ns::kChannelCmd ? 257 : 258;
        m.channel = {ci::ChannelOp::data, id, name, {}, {bytes, bytes + size}};
        return session_.send(conn_, m).ok() ? sync_ns::Status::ok()
                                            : sync_ns::Status::make(sync_ns::Code::Closed, "send");
    }
    sync_ns::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
        for (bool any = true; any;) {
            ci::Message m{};
            any = false;
            if (!session_.poll_recv(conn_, m, any).ok()) return sync_ns::Status::make(sync_ns::Code::Closed, "recv");
            if (any && m.kind == ci::MessageKind::channel) {
                auto& q = in_[m.channel.name];
                q.insert(q.end(), m.channel.payload.begin(), m.channel.payload.end());
            }
        }
        auto& q = in_["app.pair." + channel];
        got = std::min(capacity, q.size());
        std::copy_n(q.begin(), got, static_cast<std::uint8_t*>(data));
        q.erase(q.begin(), q.begin() + static_cast<std::ptrdiff_t>(got));
        return sync_ns::Status::ok();
    }

private:
    ci::Session& session_;
    const cp::Handle& conn_;
    std::map<std::string, std::deque<std::uint8_t>> in_;
};

bool write_file(const fs::path& path, const std::string& text) {
    std::ofstream out(path);
    out << text;
    return static_cast<bool>(out);
}

const char* run(const fs::path& state, const char* repo_root, bool close_during_push) {
    fs::create_directories(state / "nexus-config");
    if (!write_file(state / "nexus-config/accounts.json",
                    R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})") ||
        !write_file(state / "nexus-config/ais.json",
                    R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})") ||
        !write_file(state / "nexus-config/driver-launch.json",
                    R"({"version":1,"binaries":{"claude":"/fixture/bin/claude"}})"))
        return "write the fixtures";
    nexus::app::test::store_claude_fixture_tokens(state / "nexus-config");   // no Claude starts without its login

    SharedHost host;
    ae::EngineConfig config;
    config.state_dir = state.string();
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.driver_process_host_override = &host;

    cp::Handle core_end, app_end;
    if (!cp::local_pair(core_end, app_end).ok()) return "local pair";
    NexusAppRunOptions options{};
    options.struct_size = sizeof(options);
    options.abi_version = NEXUS_APP_ABI_VERSION;
    options.connection_handle = app_end.get();
    std::thread child([&] {
        (void)ae::run_unified_l6_side(ci::Side::server, &options, config);
        app_end.reset();
    });
    struct Join {
        cp::Handle& end;
        std::thread& t;
        void finish() {
            end.reset();
            if (t.joinable()) t.join();
        }
        ~Join() { finish(); }
    } join{core_end, child};

    ci::Session session{ci::Role::core};
    ci::Hello hello{};
    if (!session.accept_hello(core_end, hello).ok()) return "the child's hello";
    PairTransport link(session, core_end);
    sync_ns::WindowSync win(link);
    const auto until = [&](auto&& done, bool tick) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (std::chrono::steady_clock::now() < deadline) {
            if (tick && !win.tick().is_ok()) return false;
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };
    std::uint64_t sid = 0;
    if (!until([&] {
            const auto rec = win.ready() ? win.get("roster", "primary:alpha") : std::nullopt;
            if (rec) sid = std::strtoull(std::string(rec->value.begin(), rec->value.end()).c_str(), nullptr, 10);
            return sid != 0;
        }, true))
        return "the window is shown alpha's session";
    sync_ns::SubmitPromptRequest prompt;
    prompt.session_id = std::to_string(sid);
    prompt.prompt = "go on";
    if (!win.send_command(sync_ns::kCmdSessionSubmitPrompt, sync_ns::encode_submit_prompt_payload(prompt)).is_ok())
        return "send the prompt";
    const auto text = [&] {
        std::uint64_t open = 0;
        std::vector<sync_ns::SyncedTranscriptEntry> entries;
        return sync_ns::read_session_transcript(win, sid, open, entries) && !entries.empty() ? entries.back().text
                                                                                             : std::string();
    };
    if (!until([&] { return host.written() && text() == "go on" && win.pending_command_count() == 0; }, true))
        return "the prompt reaches the harness and its bubble the window";

    // From here the parent says nothing at all.
    const std::uint64_t sends = link.sends;
    std::string said;
    for (int i = 0; i < 20; ++i) {
        const std::string word = "word" + std::to_string(i) + " and more. ";
        said += word;
        host.say(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")" +
                 word + R"("}}})");
        if (!until([&] { return text().find("word" + std::to_string(i)) != std::string::npos; }, true))
            return "a chunk came with no message from the parent";
    }
    if (link.sends != sends) return "the window sent something, so the check proves nothing";
    if (!close_during_push) {
        join.finish();
        if (!host.closed_input || host.signalled) return "the parent closed the link, but the driver did not get a clean EOF";
        return nullptr;
    }
    // Pause inside the driver's read, after the server has polled core and before it publishes this delta.
    // With core gone, the outbound write discovers the close instead of the next receive.
    host.hold_next_read(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"last words from the harness before core closes its link. "}}})");
    const bool held = host.wait_for_held_read();
    core_end.reset();
    host.release_read();    // Release the server on both success and timeout, before joining it.
    join.finish();
    if (!held) return "the server did not reach the driver's read";
    if (!host.closed_input || host.signalled) return "core closed during a driver push, but the driver did not get a clean EOF";
    return nullptr;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string dir = (fs::temp_directory_path() / "nexus-server-pace-XXXXXX").string();
    if (::mkdtemp(dir.data()) == nullptr) return 2;
    const char* failed = run(fs::path(dir) / "receive", argv[1], false);
    if (!failed) failed = run(fs::path(dir) / "send", argv[1], true);
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (failed) {
        std::fprintf(stderr, "server pace: FAILED: %s\n", failed);
        return 1;
    }
    std::printf("server pace: 20 chunks pushed with no message from the parent\n");
    return 0;
}
