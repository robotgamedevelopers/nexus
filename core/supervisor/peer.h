// nexus core: the production application peer (docs/design/nexus-2.md, "The core/application interface"). Each pair is
// two child processes, `core app server` and `core app window`, each on a connection of its own that speaks the
// interface. Everything it tells the supervisor is what the application said or did:
//   hello          the side's own hello, with its version and state epochs
//   self-check     the server side's ready: an application says ready only once its own start checks have passed
//   ready, surface what each side sends
//   heartbeat      each side's answer to core's: core beats every ready side once a second
//   exited         the side's process ended, or its connection closed
// An application that stops answering is hung; the supervisor's heartbeat timeout restarts it (CoreSupervisor.tla,
// HealthyNeverShunned: a healthy application, which answers, is never shunned for silence).
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "held/held.h"
#include "interface/interface.h"
#include "supervisor/supervisor.h"
#include "window/window.h"

namespace nexus::core::supervisor {

class ProcessPeer final : public AppPeer {
public:
    ProcessPeer(std::string root, window::Presenter& presenter, boot::Clock& clock, std::int64_t beat_every_ms = 1000);
    ~ProcessPeer() override;

    // Every pair ends as at an ordinary stop: asked, waited for, and killed only when its time is up. stop_pair, which the
    // supervisor calls for a side that failed, hung or was replaced, kills at once, but for a server that says it is saving
    // a login: that one is waited for, as long as it says and no longer.
    void end_all();

    Status start_pair(PairId pair, const std::string& build_id, const std::string& app_dir,
                      const std::vector<std::uint8_t>& handover) override;
    Status start_pair_limited(PairId pair, const std::string& build_id, const std::string& app_dir,
                              const std::vector<std::uint8_t>& handover,
                              const platform::ResourceLimits& limits) override;
    Status start_pair_with_window_handover(
        PairId pair, const std::string& build_id, const std::string& app_dir,
        const std::vector<std::uint8_t>& server_handover, const std::vector<std::uint8_t>& window_handover,
        const platform::ResourceLimits& limits) override;
    Status stop_pair(PairId pair) override;
    Status request_handover(PairId pair, std::vector<std::uint8_t>& out) override;
    Status request_pair_handover(PairId pair, std::vector<std::uint8_t>& server,
                                 std::vector<std::uint8_t>& window) override;
    void send_frame_tick(PairId pair, std::uint64_t frame_seq) override;
    void switch_presentation(PairId active_pair, std::uint64_t surface_handle, std::uint64_t frame_seq) override;
    void set_idle(PairId pair, bool idle) override;
    void poll_events(std::vector<AppEvent>& out) override;
    bool pair_alive(PairId pair) const override;
    bool terminal_handover(PairId pair) const override;
    void send_input(PairId pair, interface::Message& message) override;
    void set_held(held::Manager& manager, const ManagerHeldHost& host) {
        held_ = &manager;
        held_host_ = &host;
    }
    Status lend_held_to(PairId pair, held::HeldId id);

private:
    struct Side {
        platform::Handle conn;
        platform::Handle said;      // its standard output: IFACE, then REFUSED on failure or a login save notice at stop
        std::string said_text;      // the end of what it said there
        platform::Process proc;
        std::unique_ptr<interface::Session> session;
        bool ready = false;
        bool ended = false;
        std::int64_t last_beat_ms = 0;
        // Messages sent since the side last said anything: core sends a tick only while few are unanswered, so a
        // side that stops reading never fills its connection and never holds up core's frame.
        int unanswered = 0;
        bool must_draw = false;  // the presenter did not take its last surface
        std::uint64_t round = 0;
        std::vector<std::uint8_t> handover;
        bool drain_pending = false;
        bool holds_files = false;   // the window's: interface::kWindowHoldsChannel
        bool handed_over = false;
        Status drain_result;
        std::vector<interface::Message> for_sibling;  // said to the other side before that one was ready, in order
    };
    struct Pair {
        std::string build_id;
        Side sides[2];
        bool terminal_server = false;
        bool server_retired = false;
    };

    Status start_side(PairId pair, Pair& p, int r, const std::string& build_id,
                      const std::vector<std::uint8_t>& handover, const platform::ResourceLimits& limits);
    void pump(PairId pair, Pair& p, std::int64_t now, bool awaiting_drain = false);
    bool post(PairId pair, Side& side, int r, interface::Message m);
    void ended(PairId pair, Side& side, int r, const std::string& why, const platform::ExitStatus* known = nullptr);
    void push(PairId pair, int r, AppEvent::Kind kind);
    static bool refused_open(Side& side, int wait_ms, std::string& why);
    void stop(Pair& p);
    void let_login_be_saved(Side& server);
    void handle_process_request(PairId pair, Side& side, const interface::ProcessRequest& req);
    Status send_process_notice(PairId pair, Side& side, const interface::ProcessNotice& notice, platform::native_handle h = platform::invalid_handle);
    void poll_held();

    std::string root_;
    window::Presenter& presenter_;
    boot::Clock& clock_;
    std::int64_t beat_every_ms_;
    std::map<PairId, Pair> pairs_;
    std::vector<AppEvent> events_;
    held::Manager* held_ = nullptr;
    const ManagerHeldHost* held_host_ = nullptr;
};

}  // namespace nexus::core::supervisor
