#include "app/engine/window_door.h"

#include "app/common/one_line.h"
#include "app/engine/engine.h"
#include "app/signin/private_link.h"
#include "app/terminals/terminal_link.h"

#include <algorithm>
#include <cstdio>

namespace nexus::app::engine {

namespace cl = core::link;
namespace cp = core::platform;

namespace {

constexpr std::size_t kLongestRequest = 256;
constexpr std::int64_t kCallerMs = 2000;    // for a caller to say its one line (v1's kControlTimeoutMs)

// The window's transport on the server: the bridge, and a link the server gives up on (a window that will not read).
class DoorBridge final : public SspSyncBridge {
public:
    using SspSyncBridge::SspSyncBridge;
    void drop_link(const std::string& why) override {
        std::fprintf(stderr, "nexus engine: a window's link is let go: %s\n", why.c_str());
        dropped = true;
    }
    bool dropped = false;
};

}  // namespace

struct WindowDoor::Caller {
    cp::Handle connection;
    std::string line;
    std::int64_t since = 0;
};

// The session borrows the cipher, the epochs and the socket: declared before it, so they outlive it.
struct WindowDoor::Linked {
    std::string client;
    cl::Aes256OcbCipher cipher;
    cl::MemoryEpochStore epochs;    // the key dies with this process, and so may its epochs
    cl::UdpSocket udp;
    std::unique_ptr<cl::Session> session;
    std::unique_ptr<DoorBridge> bridge;
    std::uint64_t window = 0;       // the engine's name for it
    std::uint64_t heard_seq = 0;
    std::int64_t heard_at = 0;      // its making, until it is first heard

    bool ended() const {
        for (const cl::ChannelId id : session->channels()) {
            cl::ChannelStatus status;
            if (session->channel_status(id, status) && status.remote_eof) return true;
        }
        return bridge->dropped;
    }
};

std::string window_door_path(const std::string& state_dir) { return state_dir + "/window.sock"; }

bool window_client_ok(const std::string& client) {
    return !client.empty() && client.size() <= 64 && std::all_of(client.begin(), client.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
    });
}

WindowDoor::WindowDoor(UnifiedServerEngine& engine, cl::Clock& clock) : engine_(engine), clock_(clock) {}

WindowDoor::~WindowDoor() { close(); }

cp::Status WindowDoor::open(const std::string& state_dir) {
    if (open_) return {};
    if (const auto st = cp::Listener::listen(window_door_path(state_dir), listener_); !st.ok()) return st;
    open_ = true;
    return {};
}

std::string WindowDoor::answer(const std::string& line) {
    // LINK <address> <client>
    const auto first = line.find(' ');
    const auto second = first == std::string::npos ? first : line.find(' ', first + 1);
    if (second == std::string::npos || line.substr(0, first) != "LINK") return "ERROR not a request for a link\n";
    std::string connect;
    const auto st = link(line.substr(first + 1, second - first - 1), line.substr(second + 1), connect);
    // Moved, not copied: the key is in one string, which the caller wipes.
    return st.ok() ? std::move(connect) : "ERROR " + st.what + "\n";
}

cp::Status WindowDoor::link(const std::string& address, const std::string& client, std::string& connect) {
    if (!window_client_ok(client)) return {cp::Code::invalid, 0, "a window names itself with letters, digits and hyphens"};
    if (const auto st = check_link_bind_address(address); !st.ok()) return st;

    auto made = std::make_unique<Linked>();
    std::vector<std::uint8_t> key(cl::kAes256KeyBytes);
    if (const auto st = cp::random_bytes(key.data(), key.size()); !st.ok()) return st;
    cl::Status st = cl::Aes256OcbCipher::create(key, made->cipher);
    if (st.ok()) st = made->udp.open_bound(address, 0);
    if (st.ok()) connect = cl::format_connect_line(made->udp.local_port(), key);
    cl::secure_zero(key.data(), key.size());
    if (!st.ok()) return {cp::Code::os, st.os_error, st.what};

    cl::SessionOptions options;
    options.role = cl::Role::server;
    options.pacing_ms = 1;
    options.initial_rto_ms = 40;
    options.epochs = &made->epochs;
    // What a window's sync, its private link and its terminals open (app/sync/sync.h, app/signin/private_link.h,
    // app/terminals/terminal_link.h), and no other.
    options.peer_channels = {sync::kChannelState, sync::kChannelCmd, sync::kChannelBlob, signin::kPrivateChannel,
                             terminals::kChannelTerminals};
    made->session = std::make_unique<cl::Session>(options, made->cipher, made->udp, clock_);
    made->bridge = std::make_unique<DoorBridge>(*made->session);
    made->client = client;
    made->heard_at = clock_.now_ms();
    if (const auto as = engine_.attach_window(*made->bridge, made->window); !as.ok()) return as;

    // The window's session before this one: it asks for another only when it has given that one up.
    for (std::size_t i = linked_.size(); i > 0; --i) {
        if (linked_[i - 1]->client == client) drop(i - 1);
    }
    linked_.push_back(std::move(made));
    return {};
}

void WindowDoor::drop(std::size_t index) {
    const std::unique_ptr<Linked> going = std::move(linked_[index]);
    linked_.erase(linked_.begin() + static_cast<std::ptrdiff_t>(index));
    engine_.detach_window(going->window);
    say_goodbye(*going);
}

// The end of every channel, in a datagram or two: the window asks for a new session at once. One that does not hear it
// finds this one quiet (app/sync/redial.h).
void WindowDoor::say_goodbye(Linked& window) {
    if (!window.session->connected()) return;
    for (const cl::ChannelId id : window.session->channels()) (void)window.session->close_channel(id);
    (void)window.session->tick();
}

void WindowDoor::pump() {
    if (!open_) return;
    const std::int64_t now = clock_.now_ms();
    for (;;) {
        cp::Handle connection;
        bool got = false;
        if (!listener_.accept_ready(connection, got).ok() || !got) break;
        auto caller = std::make_unique<Caller>();
        caller->connection = std::move(connection);
        caller->since = now;
        callers_.push_back(std::move(caller));
    }
    for (std::size_t i = 0; i < callers_.size();) {
        Caller& c = *callers_[i];
        char buffer[kLongestRequest];
        std::size_t got = 0;
        const auto st = cp::read_some_timeout(c.connection, buffer, sizeof buffer, 0, got);
        bool over = !st.ok() && st.code != cp::Code::busy;
        if (st.ok()) {
            over = got == 0;
            c.line.append(buffer, got);
        }
        if (const auto end = c.line.find('\n'); end != std::string::npos && end <= kLongestRequest) {
            std::string said = answer(c.line.substr(0, end));
            // One short line into an empty socket: it never waits for the caller.
            (void)cp::write_all_timeout(c.connection, said.data(), said.size(), 0);
            cl::secure_zero(said.data(), said.size());
            over = true;
        }
        if (over || c.line.size() > kLongestRequest || now - c.since > kCallerMs) {
            callers_.erase(callers_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    for (std::size_t i = 0; i < linked_.size();) {
        Linked& w = *linked_[i];
        const auto link = w.bridge->tick_link();
        if (w.session->rx_highest_seq() != w.heard_seq) {
            w.heard_seq = w.session->rx_highest_seq();
            w.heard_at = now;
        }
        bool over = !link.ok() || w.ended() || now - w.heard_at > kWindowSilentMs;
        if (!over) {
            sync::ServerSync* const sync = engine_.window_sync(w.window);
            const auto ss = sync != nullptr ? sync->tick() : sync::Status::make(sync::Code::Closed, "no sync");
            if (!ss.is_ok()) {
                std::fprintf(stderr, "nexus engine: a window's link is let go: %s\n", common::one_line(ss.message).c_str());
                over = true;
            }
        }
        if (!over) (void)w.session->tick();     // what that said goes now
        if (over || w.bridge->dropped) {
            drop(i);
        } else {
            ++i;
        }
    }
}

void WindowDoor::close() {
    callers_.clear();
    while (!linked_.empty()) drop(linked_.size() - 1);
    if (open_) listener_.close();
    open_ = false;
}

std::vector<std::intptr_t> WindowDoor::sockets() const {
    std::vector<std::intptr_t> out;
    for (const auto& w : linked_) out.push_back(w->udp.native_handle());
    return out;
}

int WindowDoor::wait_ms(int most) const {
    int least = most;
    for (const auto& w : linked_) {
        for (const cl::ChannelId id : w->session->channels()) {
            cl::ChannelStatus status;
            // Something on its way: its pacing and its sending again are the loop's to keep.
            if (w->session->channel_status(id, status) && status.tx_pending_bytes > 0) least = std::min(least, 2);
        }
    }
    return callers_.empty() ? least : std::min(least, 10);
}

}  // namespace nexus::app::engine
