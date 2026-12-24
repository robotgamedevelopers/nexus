// The window's link to its server on another machine (roadmap row 4.9; port piece R), v1.0.80's src/link/client.h on
// core's link: a thread of its own that runs `core link` there over ssh (core/link/link.h bootstrap), and then keeps the
// UDP session. The window's sync reads and writes it as it does core's own transport, and never waits on it.
//
// When the session is lost (the server ended it, as one that stops or is replaced does, or it has not been heard for
// kQuietMs), the thread asks for another by itself, with the backoff app/sync/redial.h decides. Nothing is asked of the
// person. What the window had sent and had no answer for, its sync sends again under its own numbers
// (WindowSync::on_link_reconnected), and the server runs none of it twice.
//
// A new session is the window's from its next connection_id() on, and only from there: that is the call by which the
// engine finds out (UnifiedWindowEngine::tick_window_sync), so no half of a frame of the old session is ever joined to
// the new one's.
#pragma once

#include "app/engine/ssp_sync_bridge.h"
#include "app/sync/redial.h"
#include "core/link/link.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace nexus::app::engine {

// The server a window talks to, from the client's settings file (<state dir>/client/config, v1's own file, its `server`
// and `server-command` lines). No host: core's own server child, on this machine.
struct ServerChoice {
    std::string host;       // as ssh takes it
    std::string command;    // what ssh runs there in place of this build's own; empty: that
    std::string problem;    // why a `server` line could not be used
};
ServerChoice read_server_choice(std::string_view config);
ServerChoice load_server_choice(const std::string& state_dir);

struct EngineConfig;
// Gives a window's config the server its client's settings file names, and that server's own folder for what the window
// keeps: its unsent words, the prompts it has no answer for, its tabs, all by numbers that mean other conversations on
// another server. Leaves the config alone when the file names none.
core::platform::Status use_configured_server(const std::string& state_dir, EngineConfig& cfg);

// The folder a window keeps one server's things in: the host's safe characters, and a digest that tells two apart.
std::string server_folder(const std::string& host);

// What ssh runs on the server's machine: `core link` of the core that runs there now, in the person's own directory.
// It goes through sh, whatever their login shell is.
std::string default_link_command();

class RemoteLink final : public sync::ChannelTransport {
public:
    struct Options {
        core::link::BootstrapOptions bootstrap;     // target and remote_command; the rest is made here
        std::string client;                         // the window's name for itself; empty: one is made
        core::link::Clock* clock = nullptr;         // null: the system's. A test's is asked from both threads
        core::link::CommandRunner* runner = nullptr;    // null: a child process
    };
    explicit RemoteLink(Options options);
    ~RemoteLink() override;     // ends the session, so that the server lets it go at once
    RemoteLink(const RemoteLink&) = delete;
    RemoteLink& operator=(const RemoteLink&) = delete;

    sync::Status send(const std::string& channel, const void* data, std::size_t size) override;
    sync::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& out_got) override;
    std::uint64_t connection_id() const override;
    void drop_link(const std::string& why) override;
    void refused(const std::string& why, bool window_too_old) override;
    std::optional<Standing> standing() const override;

    std::uint64_t sessions_made() const noexcept { return made_.load(); }
    std::uint64_t turns() const noexcept { return turns_.load(); }    // of the link's thread, for a test that it rests

private:
    struct Live;
    void run();
    std::unique_ptr<Live> dial(std::string& problem);
    void wait(int ms);
    void nudge();

    Options options_;
    core::link::Clock& clock_;
    core::link::CommandRunner& runner_;

    mutable std::mutex mutex_;          // everything below, and each session's own state
    mutable std::unique_ptr<Live> live_;    // the session the window's sync is on
    mutable std::unique_ptr<Live> next_;    // a newer one, not yet taken by connection_id()
    mutable std::uint64_t connection_ = 1;
    sync::Redial redial_;
    std::string problem_;
    bool failed_ = false;
    std::int64_t heard_at_ = 0;
    std::string refusal_;           // why the two ends cannot work together, until a session has proved they do
    bool stop_asking_ = false;      // and this window is the one to update

    std::atomic<std::uint64_t> made_{0}, turns_{0};
    std::atomic<bool> stop_{false};
    std::intptr_t wake_read_ = -1, wake_write_ = -1;
    std::thread thread_;
};

}  // namespace nexus::app::engine
