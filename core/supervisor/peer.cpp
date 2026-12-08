// nexus core: the production application peer. See peer.h.
#include "supervisor/peer.h"

#include <utility>

namespace nexus::core::supervisor {

namespace {

// How long a child has to load its application and say IFACE.
constexpr int kStartupHandshakeMs = 5000;
// How long its hello, or any one message to or from it, may take: a side that does not read holds a send this long.
constexpr int kMessageTimeoutMs = 2000;
// The longest a drain for a handover is waited on.
constexpr std::int64_t kHandoverWaitMs = 1000;
// Frame ticks unanswered before core stops ticking a window (an application answers each with a heartbeat).
constexpr int kMaxUnanswered = 8;

AppRole role_of(int r) {
    return r == 0 ? AppRole::server : AppRole::window;
}

interface::Side side_of(int r) {
    return r == 0 ? interface::Side::server : interface::Side::window;
}

const char* name_of(int r) {
    return r == 0 ? "server" : "window";
}

Status refuse(const std::string& what) {
    return Status{Code::os, 0, what};
}

}  // namespace

ProcessPeer::ProcessPeer(std::string root, window::Presenter& presenter, boot::Clock& clock, std::int64_t beat_every_ms)
    : root_(std::move(root)), presenter_(presenter), clock_(clock), beat_every_ms_(beat_every_ms) {}

ProcessPeer::~ProcessPeer() {
    for (auto& kv : pairs_) {
        stop(kv.second);
    }
}

Status ProcessPeer::start_pair(PairId pair, const std::string& build_id, const std::string& app_dir,
                               const std::vector<std::uint8_t>& handover) {
    return start_pair_limited(pair, build_id, app_dir, handover, platform::ResourceLimits{});
}

Status ProcessPeer::start_pair_limited(PairId pair, const std::string& build_id, const std::string& app_dir,
                                       const std::vector<std::uint8_t>& handover,
                                       const platform::ResourceLimits& limits) {
    (void)app_dir;  // the child finds its build under the root by its id, and verifies it there
    Pair p;
    p.build_id = build_id;
    for (int r = 0; r < 2; ++r) {
        if (Status s = start_side(pair, p, r, build_id, handover, limits); !s.ok()) {
            stop(p);
            return s;
        }
    }
    const std::int64_t now = clock_.now_ms();
    for (Side& side : p.sides) {
        side.last_beat_ms = now;
    }
    pairs_[pair] = std::move(p);
    return Status{};
}

Status ProcessPeer::start_side(PairId pair, Pair& p, int r, const std::string& build_id,
                               const std::vector<std::uint8_t>& handover, const platform::ResourceLimits& limits) {
    Side& side = p.sides[r];
    std::string self_exe;
    if (Status s = platform::self_path(self_exe); !s.ok()) {
        return s;
    }
    platform::Handle app_conn, said, says;
    if (Status s = platform::local_pair(side.conn, app_conn); !s.ok()) {
        return s;
    }
    if (Status s = platform::local_pair(said, says); !s.ok()) {
        return s;
    }
    platform::SpawnOptions sp{};
    sp.argv = {self_exe, "app", name_of(r), root_, build_id};
    if (!handover.empty()) {
        sp.argv.push_back("--expect-handover");
    }
    sp.handles = {{0, app_conn.get()}, {1, says.get()}};
    if (const platform::native_handle err = platform::standard_handle(2); err != platform::invalid_handle) {
        sp.handles.push_back({2, err});
    }
    sp.limits = limits;
    if (Status s = platform::Process::spawn(sp, side.proc); !s.ok()) {
        return s;
    }
    app_conn.reset();
    says.reset();

    // The child says IFACE once it has loaded the application, just before the application speaks.
    char buf[64] = {};
    std::size_t got = 0;
    const Status rs = platform::read_some_timeout(said, buf, sizeof buf - 1, kStartupHandshakeMs, got);
    const std::string line(buf, got);
    if (!rs.ok() || line.find("IFACE") == std::string::npos) {
        std::string why = rs.ok() ? "it ended before it spoke" : rs.what;
        if (line.find("READY") != std::string::npos) {
            why = "it speaks no interface (it said READY, not IFACE)";
        }
        return refuse(std::string("application ") + name_of(r) + " failed its startup handshake: " + why);
    }
    interface::Limits il;
    il.io_timeout_ms = kMessageTimeoutMs;
    side.session = std::make_unique<interface::Session>(interface::Role::core, il);
    interface::Hello hello{};
    if (Status s = side.session->accept_hello(side.conn, hello); !s.ok()) {
        return s;
    }
    if (hello.side != side_of(r)) {
        return refuse(std::string("application ") + name_of(r) + " said hello as the other side");
    }
    // What the application said, as it said it: its version and its state epochs.
    AppEvent ev{};
    ev.pair = pair;
    ev.role = role_of(r);
    ev.kind = AppEvent::Kind::hello;
    ev.version = SchemaVersion(hello.major, hello.min_minor, hello.minor);
    ev.min_readable_state_epoch = hello.min_readable_state_epoch;
    ev.current_state_epoch = hello.current_state_epoch;
    events_.push_back(std::move(ev));
    if (!handover.empty()) {
        interface::Message hm{};
        hm.kind = interface::MessageKind::handover;
        hm.handover = {side_of(r), 1, handover};
        if (Status s = side.session->send(side.conn, hm); !s.ok()) {
            return s;
        }
    }
    return Status{};
}

void ProcessPeer::push(PairId pair, int r, AppEvent::Kind kind) {
    AppEvent ev{};
    ev.pair = pair;
    ev.role = role_of(r);
    ev.kind = kind;
    events_.push_back(std::move(ev));
}

void ProcessPeer::ended(PairId pair, Side& side, int r, const std::string& why) {
    if (side.ended) {
        return;
    }
    side.ended = true;
    side.session.reset();
    side.conn.reset();
    AppEvent ev{};
    ev.pair = pair;
    ev.role = role_of(r);
    ev.kind = AppEvent::Kind::exited;
    ev.detail = why;
    ev.exit_status = {false, 1};
    bool done = false;
    platform::ExitStatus status{};
    if (side.proc.running() && side.proc.poll(done, status).ok() && done) {
        ev.exit_status = status;
    }
    events_.push_back(std::move(ev));
}

void ProcessPeer::pump(PairId pair, Pair& p, std::int64_t now) {
    for (int r = 0; r < 2; ++r) {
        Side& side = p.sides[r];
        if (side.ended) {
            continue;
        }
        bool done = false;
        platform::ExitStatus status{};
        if (side.proc.running() && side.proc.poll(done, status).ok() && done) {
            side.ended = true;
            side.session.reset();
            side.conn.reset();
            AppEvent ev{};
            ev.pair = pair;
            ev.role = role_of(r);
            ev.kind = AppEvent::Kind::exited;
            ev.exit_status = status;
            events_.push_back(std::move(ev));
            continue;
        }
        for (int n = 0; n < 32 && side.session; ++n) {
            interface::Message m{};
            bool got = false;
            const Status ps = side.session->poll_recv(side.conn, m, got);
            if (!ps.ok()) {
                ended(pair, side, r, ps.what);
                break;
            }
            if (!got) {
                break;
            }
            side.unanswered = 0;
            if (m.kind == interface::MessageKind::ready) {
                // The server's ready is the application's self-check: it says ready only once its start checks pass.
                side.ready = true;
                if (r == 0) {
                    push(pair, r, AppEvent::Kind::self_check_passed);
                }
                push(pair, r, AppEvent::Kind::ready);
            } else if (m.kind == interface::MessageKind::heartbeat) {
                push(pair, r, AppEvent::Kind::heartbeat);
            } else if (m.kind == interface::MessageKind::handover) {
                side.handover = std::move(m.handover.payload);
                side.handed_over = true;
            } else if (m.kind == interface::MessageKind::surface) {
                const auto fmt = m.surface.format == 2 ? window::PixelFormat::bgra8 : window::PixelFormat::rgba8;
                const window::SurfaceDesc sd{m.surface.frame_number, m.surface.width_px, m.surface.height_px,
                                             m.surface.scale,        m.surface.kind,     m.surface.stride,
                                             fmt};
                if (presenter_.submit_surface(pair, sd, nullptr, std::move(m.handle)).ok()) {
                    AppEvent ev{};
                    ev.pair = pair;
                    ev.role = role_of(r);
                    ev.kind = AppEvent::Kind::surface_frame;
                    ev.surface_handle = m.surface.frame_number;
                    ev.frame_number = m.surface.frame_number;
                    events_.push_back(std::move(ev));
                }
            }
            // process_request, process_notice and channel: held processes are not wired into the daemon yet.
        }
        // Core's heartbeat to each ready side, idle or not: its answer is how a hung application is told from a
        // quiet one.
        if (!side.ended && side.ready && side.session && now - side.last_beat_ms >= beat_every_ms_) {
            interface::Message beat{};
            beat.kind = interface::MessageKind::heartbeat;
            beat.heartbeat = {side_of(r), ++side.round};
            if (Status s = side.session->send(side.conn, beat); !s.ok()) {
                ended(pair, side, r, s.what);
            } else {
                side.last_beat_ms = now;
                ++side.unanswered;
            }
        }
    }
}

void ProcessPeer::stop(Pair& p) {
    for (Side& side : p.sides) {
        side.session.reset();
        side.conn.reset();
        if (side.proc.running()) {
            platform::ExitStatus ex{};
            (void)side.proc.kill_group();
            (void)side.proc.wait(ex);
        }
    }
}

Status ProcessPeer::stop_pair(PairId pair) {
    if (auto it = pairs_.find(pair); it != pairs_.end()) {
        stop(it->second);
        pairs_.erase(it);
    }
    return Status{};
}

Status ProcessPeer::request_handover(PairId pair, std::vector<std::uint8_t>& out) {
    out.clear();
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) {
        return Status{};
    }
    Pair& p = it->second;
    for (int r = 0; r < 2; ++r) {
        Side& side = p.sides[r];
        side.handover.clear();
        side.handed_over = false;
        if (side.ended || !side.ready || !side.session) {
            continue;
        }
        interface::Message drain{};
        drain.kind = interface::MessageKind::channel;
        drain.channel = {interface::ChannelOp::data, 1, "nexus.runtime.drain", {}, {}};
        if (Status s = side.session->send(side.conn, drain); !s.ok()) {
            ended(pair, side, r, s.what);
        }
    }
    const std::int64_t start = clock_.now_ms();
    auto answered = [&](const Side& side) { return side.ended || !side.ready || side.handed_over; };
    while (!(answered(p.sides[0]) && answered(p.sides[1])) && clock_.now_ms() - start < kHandoverWaitMs) {
        pump(pair, p, clock_.now_ms());
        clock_.sleep_ms(2);
    }
    // The server holds the application's state; the window's handover stands in only when the server has none.
    out = !p.sides[0].handover.empty() ? std::move(p.sides[0].handover) : std::move(p.sides[1].handover);
    for (Side& side : p.sides) {
        side.handover.clear();
        side.handed_over = false;
    }
    return Status{};
}

void ProcessPeer::send_frame_tick(PairId pair, std::uint64_t frame_seq) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) {
        return;
    }
    Side& side = it->second.sides[1];
    // No ticks to a window that has stopped answering: a full connection must not hold up core's frame.
    if (side.ended || !side.ready || !side.session || side.unanswered >= kMaxUnanswered) {
        return;
    }
    const window::WindowGeometry& g = presenter_.geometry();
    interface::Message tick{};
    tick.kind = interface::MessageKind::frame_tick;
    tick.frame_tick = {frame_seq, g.width_px, g.height_px, static_cast<float>(g.width_px), static_cast<float>(g.height_px),
                       g.scale};
    if (Status s = side.session->send(side.conn, tick); !s.ok()) {
        ended(pair, side, 1, s.what);
    } else {
        ++side.unanswered;
    }
}

void ProcessPeer::switch_presentation(PairId, std::uint64_t, std::uint64_t) {
    // The presenter follows the supervisor's snapshot each frame (rescue::DisplayRuntime::step_frame).
}

void ProcessPeer::set_idle(PairId, bool) {
    // An idle pair is still beaten: its liveness is watched while it waits.
}

void ProcessPeer::poll_events(std::vector<AppEvent>& out) {
    const std::int64_t now = clock_.now_ms();
    for (auto& kv : pairs_) {
        pump(kv.first, kv.second, now);
    }
    out.insert(out.end(), std::make_move_iterator(events_.begin()), std::make_move_iterator(events_.end()));
    events_.clear();
}

bool ProcessPeer::pair_alive(PairId pair) const {
    auto it = pairs_.find(pair);
    return it != pairs_.end() && !it->second.sides[0].ended && !it->second.sides[1].ended;
}

void ProcessPeer::send_input(PairId pair, const interface::Message& message) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) {
        return;
    }
    Side& side = it->second.sides[1];
    if (side.ended || !side.ready || !side.session) {
        return;
    }
    if (Status s = side.session->send(side.conn, message); !s.ok()) {
        ended(pair, side, 1, s.what);
    }
}

}  // namespace nexus::core::supervisor
