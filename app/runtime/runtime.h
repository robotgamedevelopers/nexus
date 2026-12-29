// nexus application, layer A1: application host runtime over core/interface for server and window sides.
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "app/runtime/loader.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"

namespace nexus::app::runtime {

enum class AppPhase : std::uint8_t {
    awaiting_hello = 1,
    adopting = 2,
    ready = 3,
    draining = 4,
    handed_over = 5,
    refused = 6,
    closed = 7,
};

const char* app_phase_name(AppPhase phase);

struct ChannelState {
    std::uint64_t id = 0;
    std::string name;
    bool open = false;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
};

struct HeldProcess {
    std::uint64_t process_id = 0;
    std::int64_t os_pid = 0;
    bool held = false;
    bool exited = false;
    bool signaled = false;
    std::int32_t exit_code = 0;
    std::map<std::uint32_t, core::platform::Handle> descriptors;
};

struct HostConfig {
    core::interface::Side side = core::interface::Side::server;
    AppManifest manifest;
    core::interface::Limits limits;
    bool require_handover = false;
    std::uint32_t expected_held = 0;
    std::uint64_t heartbeat_timeout_ms = 0;
    std::uint64_t initial_now_ms = 0;
};

class AppHandler {
public:
    virtual ~AppHandler() = default;

    virtual core::platform::Status on_handover(std::uint64_t /*generation*/,
                                               const std::vector<std::uint8_t>& /*payload*/) {
        return core::platform::Status{};
    }
    virtual core::platform::Status on_channel(const core::interface::Channel& /*channel*/) {
        return core::platform::Status{};
    }
    virtual core::platform::Status on_process_notice(const core::interface::ProcessNotice& /*notice*/,
                                                     const HeldProcess* /*tracked*/) {
        return core::platform::Status{};
    }
    virtual core::platform::Status on_frame_tick(const core::interface::FrameTick& /*tick*/) {
        return core::platform::Status{};
    }
    virtual core::platform::Status on_input(const core::interface::Input& /*input*/) {
        return core::platform::Status{};
    }
    // A paste or a drop (interface minor 1), with the file its image is in, if it has one.
    virtual core::platform::Status on_clipboard(const core::interface::Input& input, core::platform::Handle /*image*/) {
        return on_input(input);
    }
    virtual core::platform::Status on_heartbeat(const core::interface::Heartbeat& /*beat*/) {
        return core::platform::Status{};
    }
    virtual core::platform::Status on_build_handover(std::vector<std::uint8_t>& /*out_payload*/) {
        return core::platform::Status{};
    }
};

class AppHost {
public:
    explicit AppHost(HostConfig config);

    AppPhase phase() const { return phase_; }
    // A later call can report an invalid phase after the first failed write closed the link.
    bool link_closed() const { return link_closed_; }
    const HostConfig& config() const { return config_; }
    const core::interface::Session& session() const { return session_; }
    const core::interface::HelloReply& hello_reply() const { return hello_reply_; }

    bool handover_adopted() const { return handover_adopted_; }
    std::uint32_t held_adopted() const { return held_adopted_; }
    bool can_mark_ready() const;
    std::size_t pending_outbound_count() const { return outbound_channels_.size(); }
    std::uint64_t last_beat_sent_ms() const { return last_beat_sent_ms_; }
    std::uint64_t last_peer_beat_ms() const { return last_peer_beat_ms_; }

    const std::map<std::uint64_t, ChannelState>& channels() const { return channels_; }
    const std::map<std::uint64_t, HeldProcess>& held_processes() const { return held_processes_; }
    HeldProcess* mutable_held_process(std::uint64_t process_id);

    core::platform::Status handshake(const core::platform::Handle& connection, std::uint64_t now_ms = 0);
    core::platform::Status mark_ready(const core::platform::Handle& connection,
                                      const std::string& detail = std::string(),
                                      std::uint64_t now_ms = 0);
    // Between the hello and the ready: the server says that it is opening its store, which core waits for as long as it
    // goes on saying so.
    core::platform::Status say_opening(const core::platform::Handle& connection);
    // The server cannot open, by what a person mends: why, in words, before it ends with core::interface::kOpenRefusedExit.
    core::platform::Status say_refused(const core::platform::Handle& connection, const std::string& why);
    core::platform::Status check_deadline(std::uint64_t now_ms);

    core::platform::Status send_heartbeat(const core::platform::Handle& connection, std::uint64_t round,
                                          std::uint64_t now_ms = 0);

    core::platform::Status queue_channel(const core::interface::Channel& channel);
    core::platform::Status send_channel(const core::platform::Handle& connection,
                                        const core::interface::Channel& channel);
    core::platform::Status flush_channels(const core::platform::Handle& connection);

    core::platform::Status request_process(const core::platform::Handle& connection,
                                           core::interface::ProcessRequest request,
                                           core::platform::Handle attached = core::platform::Handle{});

    core::platform::Status submit_surface(const core::platform::Handle& connection,
                                          const core::interface::Surface& surface,
                                          core::platform::Handle surface_handle);
    // What core speaks (Session::agreed_minor), after the handshake.
    std::uint32_t agreed_minor() const { return session_.agreed_minor(); }
    // Answers a tick with "nothing changed": core keeps showing the last surface. Interface minor 1.
    core::platform::Status submit_unchanged(const core::platform::Handle& connection, std::uint64_t frame_number);

    core::platform::Status begin_drain();
    core::platform::Status emit_handover(const core::platform::Handle& connection,
                                         std::uint64_t generation,
                                         const std::vector<std::uint8_t>& payload);

    core::platform::Status recv_once(const core::platform::Handle& connection,
                                     AppHandler& handler,
                                     std::uint64_t now_ms = 0);
    core::platform::Status poll_recv_once(const core::platform::Handle& connection,
                                          AppHandler& handler,
                                          bool& got_message,
                                          std::uint64_t now_ms = 0);

    // Exposes inbound dispatch cleanly for bounded harness checks (never bypasses rescue-chord stripping).
    core::platform::Status dispatch_message(core::interface::Message& msg,
                                            AppHandler& handler,
                                            std::uint64_t now_ms = 0);

private:
    core::platform::Status refuse(core::platform::Code code, const std::string& what, bool peer_closed = false);
    core::platform::Status refuse_send(const core::platform::Status& s);
    core::platform::Status validate_channel_outbound(const core::interface::Channel& ch) const;
    core::platform::Status send_channel_wire(const core::platform::Handle& connection,
                                             const core::interface::Channel& channel);

    HostConfig config_;
    core::interface::Session session_;
    core::interface::HelloReply hello_reply_;
    AppPhase phase_ = AppPhase::awaiting_hello;
    bool link_closed_ = false;
    bool handover_adopted_ = false;
    std::uint32_t held_adopted_ = 0;
    std::uint64_t last_beat_sent_ms_ = 0;
    std::uint64_t last_peer_beat_ms_ = 0;
    std::map<std::uint64_t, ChannelState> channels_;
    std::deque<core::interface::Channel> outbound_channels_;
    std::map<std::uint64_t, HeldProcess> held_processes_;
    std::set<std::uint64_t> adopted_lent_ids_;
};

}  // namespace nexus::app::runtime
