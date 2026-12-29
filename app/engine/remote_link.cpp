#include "app/engine/remote_link.h"

#include "app/common/one_line.h"
#include "app/engine/engine.h"
#include "app/engine/window_door.h"
#include "app/sync/session_cursor.h"
#include "core/crypto/pq_sign.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace nexus::app::engine {

namespace cl = core::link;

namespace {

constexpr int kLongestWaitMs = 250;
constexpr std::int64_t kGoodbyeMs = 2000;   // v1.0.80 src/link/client.cpp kShutdownWait

std::string_view trimmed(std::string_view s) {
    const auto from = s.find_first_not_of(" \t\r");
    if (from == std::string_view::npos) return {};
    return s.substr(from, s.find_last_not_of(" \t\r") - from + 1);
}

std::string new_client_id() {
    unsigned char bytes[8] = {};
    (void)core::platform::random_bytes(bytes, sizeof bytes);
    std::string id = "window-";
    for (const unsigned char b : bytes) {
        id.push_back("0123456789abcdef"[b >> 4]);
        id.push_back("0123456789abcdef"[b & 15]);
    }
    return id;
}

}  // namespace

ServerChoice read_server_choice(std::string_view config) {
    // v1.0.80 src/config.h: one setting a line, the key its first word, the value the rest; # a comment; a key given
    // twice keeps its first value.
    ServerChoice choice;
    bool host = false, command = false;
    while (!config.empty()) {
        const auto end = config.find('\n');
        const std::string_view line = trimmed(config.substr(0, end));
        config = end == std::string_view::npos ? std::string_view{} : config.substr(end + 1);
        if (line.empty() || line.front() == '#') continue;
        const auto space = line.find_first_of(" \t");
        const std::string_view key = line.substr(0, space);
        const std::string_view value = space == std::string_view::npos ? std::string_view{} : trimmed(line.substr(space));
        if (value.empty()) continue;
        if (key == "server" && !std::exchange(host, true)) choice.host = std::string(value);
        if (key == "server-command" && !std::exchange(command, true)) choice.command = std::string(value);
    }
    if (choice.host == "localhost" || choice.host == "127.0.0.1" || choice.host == "::1") choice.host.clear();
    if (!choice.host.empty() && !cl::ssh_host_usable(choice.host)) {
        choice.problem = "the server named in the client's config is not one word ssh can take as a host";
        choice.host.clear();
    }
    return choice;
}

ServerChoice load_server_choice(const std::string& state_dir) {
    if (state_dir.empty()) return {};
    std::ifstream in(std::filesystem::path(state_dir) / "client" / "config", std::ios::binary);
    if (!in) return {};
    return read_server_choice(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
}

core::platform::Status use_configured_server(const std::string& state_dir, EngineConfig& cfg) {
    const ServerChoice server = load_server_choice(state_dir);
    if (!server.problem.empty()) std::fprintf(stderr, "nexus window: %s\n", server.problem.c_str());
    cfg.local_roster_window = server.host.empty();     // what is opened here is on the machine the AIs are on
    if (server.host.empty()) return {};
    const std::string kept = state_dir + "/client/servers/" + server_folder(server.host);
    std::error_code made;
    std::filesystem::create_directories(kept, made);
    if (made) return {core::platform::Code::os, made.value(), kept + ": " + made.message()};
    cfg.server_host = server.host;
    cfg.server_command = server.command.empty() ? default_link_command() : server.command;
    cfg.composer_checkpoint_path = kept + "/l6-composers.bin";
    cfg.roster_selection_path = kept + "/l6-roster-selection.bin";
    return {};
}

std::string server_folder(const std::string& host) {
    std::string name;
    for (const char c : host.substr(0, 40)) {
        name.push_back((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ? c : '_');
    }
    return name + "-" + core::crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(host.data()), host.size()).substr(0, 16);
}

std::string default_link_command() {
    // <root>/current names the core that runs there (core/boot/boot.cpp); the words after come from the bootstrap.
    return R"(sh -c 'r="$HOME/.nexus/core"; exec "$r/cores/$(cat "$r/current")/core" link "$r" "$@"' nexus)";
}

// One session. It borrows its cipher, epochs and socket, declared before it.
struct RemoteLink::Live {
    cl::Aes256OcbCipher cipher;
    cl::MemoryEpochStore epochs;
    cl::UdpSocket udp;
    std::unique_ptr<cl::Session> session;
    std::unique_ptr<SspSyncBridge> bridge;
    std::uint64_t heard_seq = 0;

    bool ended() const {
        for (const cl::ChannelId id : session->channels()) {
            cl::ChannelStatus status;
            if (session->channel_status(id, status) && status.remote_eof) return true;
        }
        return false;
    }
    bool pending() const {
        for (const cl::ChannelId id : session->channels()) {
            cl::ChannelStatus status;
            if (session->channel_status(id, status) && status.tx_pending_bytes > 0) return true;
        }
        return false;
    }
};

RemoteLink::RemoteLink(Options options)
    : options_(std::move(options)),
      clock_(options_.clock != nullptr ? *options_.clock : cl::system_clock()),
      runner_(options_.runner != nullptr ? *options_.runner : cl::process_command_runner()) {
    if (options_.client.empty()) options_.client = new_client_id();
    options_.bootstrap.extra_remote_args = {"--client", options_.client};
    options_.bootstrap.bind_resolved_address = true;
#if !defined(_WIN32)
    int fds[2];
    if (::pipe(fds) == 0) {
        for (const int fd : fds) {
            (void)::fcntl(fd, F_SETFL, O_NONBLOCK);
            (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        }
        wake_read_ = fds[0];
        wake_write_ = fds[1];
    }
#endif
    thread_ = std::thread([this] { run(); });
}

RemoteLink::~RemoteLink() {
    stop_ = true;
    nudge();
    thread_.join();
#if !defined(_WIN32)
    if (wake_read_ >= 0) (void)::close(static_cast<int>(wake_read_));
    if (wake_write_ >= 0) (void)::close(static_cast<int>(wake_write_));
#endif
}

void RemoteLink::nudge() {
#if !defined(_WIN32)
    const char c = 1;
    if (wake_write_ >= 0) [[maybe_unused]] const auto n = ::write(static_cast<int>(wake_write_), &c, 1);
#endif
}

void RemoteLink::wait(int ms) {
#if defined(_WIN32)
    std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(ms, 1, 5)));
#else
    std::intptr_t socket = -1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const Live* const newest = next_ ? next_.get() : live_.get();
        // One that ended is read no more, so what still comes on its socket must not wake this.
        if (newest != nullptr && !redial_.serverEnded()) socket = newest->udp.native_handle();
    }
    // Only this thread closes a socket (a session let go of is destroyed on it, or by connection_id() after its
    // successor was made): the newest one's stays open for the wait.
    struct pollfd fds[2] = {{static_cast<int>(wake_read_), POLLIN, 0}, {static_cast<int>(socket), POLLIN, 0}};
    (void)::poll(fds, 2, std::max(1, ms));
    if ((fds[0].revents & POLLIN) != 0) {
        char drained[256];
        while (::read(static_cast<int>(wake_read_), drained, sizeof drained) > 0) {
        }
    }
#endif
}

std::unique_ptr<RemoteLink::Live> RemoteLink::dial(std::string& problem) {
    cl::BootstrapResult reached;
    if (const auto st = cl::bootstrap(options_.bootstrap, clock_, runner_, reached); !st.ok()) {
        problem = common::one_line(st.what);
        return nullptr;
    }
    auto made = std::make_unique<Live>();
    cl::Status st = cl::Aes256OcbCipher::create(reached.connect.key, made->cipher);
    if (st.ok()) st = made->udp.open_client(reached.host.find(':') != std::string::npos);
    if (!st.ok()) {
        problem = common::one_line(st.what);
        return nullptr;
    }
    cl::SessionOptions options;
    options.role = cl::Role::client;
    options.peer = cl::Endpoint{reached.host, reached.connect.port};
    options.pacing_ms = 1;
    options.initial_rto_ms = 40;
    options.epochs = &made->epochs;
    made->session = std::make_unique<cl::Session>(options, made->cipher, made->udp, clock_);
    made->bridge = std::make_unique<SspSyncBridge>(*made->session);
    return made;
}

void RemoteLink::run() {
    const auto now = [this] { return static_cast<sync::RedialMs>(std::max<std::int64_t>(0, clock_.now_ms())); };
    bool said_lost = false;
    while (!stop_) {
        ++turns_;
        bool due = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            due = !stop_asking_ && redial_.due(now());
            if (due && (live_ || next_) && !std::exchange(said_lost, true)) {
                std::fprintf(stderr, "nexus window: the link to %s: %s; asking for a new session\n",
                             options_.bootstrap.target.c_str(),
                             redial_.serverEnded() ? "the server ended the session" : "the server has not been heard");
            }
        }
        if (due) {
            std::string problem;
            std::unique_ptr<Live> made = dial(problem);     // ssh: seconds, and only this thread waits for it
            std::unique_ptr<Live> gone;
            std::lock_guard<std::mutex> lock(mutex_);
            if (made) {
                gone = std::move(next_);    // one the window never took
                next_ = std::move(made);
                redial_.dialed(now());
                failed_ = false;
                problem_.clear();
                ++made_;
            } else {
                redial_.failed(now());
                if (problem != problem_) {
                    std::fprintf(stderr, "nexus window: the link to %s: %s\n", options_.bootstrap.target.c_str(),
                                 problem.c_str());
                }
                failed_ = true;
                problem_ = problem;
            }
        }
        int ms = kLongestWaitMs;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (Live* const newest = next_ ? next_.get() : live_.get(); newest != nullptr && !redial_.serverEnded()) {
                (void)newest->bridge->tick_link();
                if (newest->session->rx_highest_seq() != newest->heard_seq) {
                    newest->heard_seq = newest->session->rx_highest_seq();
                    heard_at_ = static_cast<std::int64_t>(now());
                    redial_.heard(now());
                    if (redial_.proved(now())) {
                        refusal_.clear();
                        said_lost = false;
                    }
                }
                if (newest->ended()) redial_.ended();
                ms = newest->pending() ? 2 : 50;    // its pacing and its sending again; else its heartbeat's
            }
            if (!stop_asking_) {
                ms = static_cast<int>(std::min<sync::RedialMs>(static_cast<sync::RedialMs>(ms), redial_.waitMs(now())));
            }
        }
        wait(ms);
    }
    // The end of the session, said until the server has it or two seconds have passed.
    std::lock_guard<std::mutex> lock(mutex_);
    Live* const newest = next_ ? next_.get() : live_.get();
    if (newest == nullptr || redial_.lost(now())) return;
    for (const cl::ChannelId id : newest->session->channels()) (void)newest->session->close_channel(id);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(kGoodbyeMs);
    do {
        (void)newest->session->tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while (std::chrono::steady_clock::now() < until &&
             newest->session->peer_acked_state() < newest->session->tx_state_num());
}

sync::Status RemoteLink::send(const std::string& channel, const void* data, std::size_t size) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!live_ || redial_.serverEnded()) return sync::Status::make(sync::Code::Busy, "no session with the server yet");
        if (const auto st = live_->bridge->send(channel, data, size); !st.is_ok()) return st;
    }
    nudge();
    return sync::Status::ok();
}

sync::Status RemoteLink::receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& out_got) {
    out_got = 0;
    std::lock_guard<std::mutex> lock(mutex_);
    // A session that ended is read no further, and is no error: the next one is on its way.
    if (live_ && !live_->bridge->receive(channel, data, capacity, out_got).is_ok()) out_got = 0;
    return sync::Status::ok();
}

std::uint64_t RemoteLink::connection_id() const {
    std::unique_ptr<Live> gone;
    std::lock_guard<std::mutex> lock(mutex_);
    if (next_) {
        gone = std::exchange(live_, std::move(next_));
        next_.reset();
        ++connection_;
    }
    return connection_;
}

void RemoteLink::drop_link(const std::string& why) {
    std::fprintf(stderr, "nexus window: the link is let go: %s\n", common::one_line(why).c_str());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        redial_.ended();
    }
    nudge();
}

void RemoteLink::refused(const std::string& said, bool window_too_old) {
    const std::string why = common::one_line(said);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refusal_ == why && redial_.serverEnded()) return;
        std::fprintf(stderr, "nexus window: the link to %s: %s\n", options_.bootstrap.target.c_str(), why.c_str());
        refusal_ = why;
        // Only a newer window can link then. A server too old is asked on, for the day it is updated.
        stop_asking_ = window_too_old;
        redial_.ended();
    }
    nudge();
}

std::optional<sync::ChannelTransport::Standing> RemoteLink::standing() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Standing s;
    const auto now = static_cast<sync::RedialMs>(std::max<std::int64_t>(0, clock_.now_ms()));
    // Heard, and by the session the window is on: one made and not yet heard is still on its way.
    const Live* const newest = next_ ? next_.get() : live_.get();
    s.connected = newest != nullptr && newest->heard_seq != 0 && !redial_.lost(now);
    if (s.connected) s.heard_ms_ago = now - static_cast<std::uint64_t>(heard_at_);
    s.connected = s.connected && refusal_.empty();
    if (failed_) s.problem = problem_;
    if (!refusal_.empty()) s.problem = refusal_;
    s.host = options_.bootstrap.target;
    return s;
}

}  // namespace nexus::app::engine
