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
    return start_pair_with_window_handover(pair, build_id, app_dir, handover, handover, limits);
}

Status ProcessPeer::start_pair_with_window_handover(
    PairId pair, const std::string& build_id, const std::string& app_dir,
    const std::vector<std::uint8_t>& server_handover, const std::vector<std::uint8_t>& window_handover,
    const platform::ResourceLimits& limits) {
    (void)app_dir;  // the child finds its build under the root by its id, and verifies it there
    Pair p;
    p.build_id = build_id;
    for (int r = 0; r < 2; ++r) {
        const auto& handover = r == 0 ? server_handover : window_handover;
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
        const std::string why = rs.ok() ? "it ended before it spoke" : rs.what;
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

void ProcessPeer::ended(PairId pair, Side& side, int r, const std::string& why, const platform::ExitStatus* known) {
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
    ev.exit_status = known != nullptr ? *known : platform::ExitStatus{false, 1};
    bool done = false;
    platform::ExitStatus status{};
    if (known == nullptr && side.proc.running() && side.proc.poll(done, status).ok() && done) {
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
            ended(pair, side, r, "", &status);
            continue;
        }
        Side& sibling = p.sides[1 - r];
        for (int n = 0; n < 32 && side.session; ++n) {
            // A side may send its first channel frame immediately after ready. Leave
            // it in the socket until its sibling can receive it, preserving wire order.
            if (side.ready && !sibling.ready && !sibling.ended) break;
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
            } else if (m.kind == interface::MessageKind::channel &&
                       m.channel.name.rfind("app.pair.", 0) == 0 && side.ready &&
                       sibling.ready && sibling.session) {
                if (Status s = sibling.session->send(sibling.conn, m); !s.ok()) {
                    ended(pair, sibling, 1 - r, s.what);
                }
            } else if (m.kind == interface::MessageKind::process_request && r == 0 && held_ != nullptr) {
                handle_process_request(pair, side, m.process_request);
            }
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
    std::vector<std::uint8_t> window;
    const auto st = request_pair_handover(pair, out, window);
    if (st.ok() && out.empty()) out = std::move(window);
    return st;
}

Status ProcessPeer::request_pair_handover(PairId pair, std::vector<std::uint8_t>& server,
                                         std::vector<std::uint8_t>& window) {
    server.clear();
    window.clear();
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
    server = std::move(p.sides[0].handover);
    window = std::move(p.sides[1].handover);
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
    poll_held();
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

Status ProcessPeer::send_process_notice(PairId pair, Side& side, const interface::ProcessNotice& notice,
                                        platform::native_handle h) {
    if (side.ended || !side.session) {
        return Status{Code::closed, 0, "send_process_notice: server side not connected"};
    }
    interface::Message msg{};
    msg.kind = interface::MessageKind::process_notice;
    msg.process_notice = notice;
    if (h != platform::invalid_handle) {
        msg.handle = platform::Handle(h);
    }
    const Status s = side.session->send(side.conn, msg);
    (void)msg.handle.release();
    if (!s.ok()) {
        ended(pair, side, 0, s.what);
    }
    return s;
}

Status ProcessPeer::lend_held_to(PairId pair, held::HeldId id) {
    if (held_ == nullptr) {
        return refuse("lend_held_to: no held manager");
    }
    auto it = pairs_.find(pair);
    if (it == pairs_.end() || it->second.sides[0].ended || !it->second.sides[0].session) {
        return Status{Code::closed, 0, "lend_held_to: server side not connected"};
    }
    Side& srv = it->second.sides[0];
    held::HeldInfo hi{};
    if (Status gs = held_->get(id, hi); !gs.ok()) {
        return gs;
    }
    held::LendResult lr{};
    auto send_one = [&](std::size_t slot, platform::native_handle h) -> Status {
        interface::Message msg{};
        msg.kind = interface::MessageKind::process_notice;
        msg.process_notice = {interface::ProcessNoticeOp::lent, id, hi.record.pid, false, 0,
                              static_cast<std::uint32_t>(slot), ""};
        msg.handle = platform::Handle(h);
        const Status s = srv.session->send(srv.conn, msg);
        (void)msg.handle.release();
        return s;
    };
    auto notify_exit = [&](const held::HeldInfo& exited_info) -> Status {
        const auto& ex = exited_info.record.exit_status;
        return send_process_notice(pair, srv, {interface::ProcessNoticeOp::exited, id, exited_info.record.pid, ex.signaled, ex.code, 0, ""});
    };
    if (Status ls = held_->lend_via(id, send_one, lr, notify_exit); !ls.ok()) {
        return ls;
    }
    return Status{};
}

void ProcessPeer::handle_process_request(PairId pair, Side& side, const interface::ProcessRequest& req) {
    // A warm app can have requests queued from before its held epoch ended.
    if (pair != held_host_->active_pair() || !held_->app_connected()) {
        return;
    }
    auto fail_notice = [&](const Status& s) {
        (void)send_process_notice(pair, side, {interface::ProcessNoticeOp::failed, req.process_id, 0, false, 0, 0, s.what});
    };
    switch (req.op) {
        case interface::ProcessOp::spawn: {
            held::SpawnRequest sr{};
            sr.kind = "app";
            sr.directory = req.directory;
            sr.argv.push_back(req.executable);
            sr.argv.insert(sr.argv.end(), req.args.begin(), req.args.end());
            sr.environment = req.env;
            sr.inherit_environment = req.env.empty();
            platform::Handle core_end, child_end;
            if (Status ps = platform::local_pair(core_end, child_end); !ps.ok()) {
                fail_notice(ps);
                return;
            }
            sr.channels.push_back({{0, 1}, "stdio", std::move(core_end), std::move(child_end)});
            held::HeldInfo info{};
            if (Status ss = held_->spawn(sr, info); !ss.ok()) {
                fail_notice(ss);
                return;
            }
            const auto op = req.held ? interface::ProcessNoticeOp::held : interface::ProcessNoticeOp::spawned;
            (void)send_process_notice(pair, side, {op, info.record.id, info.record.pid, false, 0, 0, ""});
            return;
        }
        case interface::ProcessOp::hold: {
            held::HeldInfo info{};
            if (Status gs = held_->get(req.process_id, info); !gs.ok()) {
                fail_notice(gs);
                return;
            }
            (void)send_process_notice(pair, side, {interface::ProcessNoticeOp::held, info.record.id, info.record.pid, false, 0, 0, ""});
            return;
        }
        case interface::ProcessOp::lend: {
            if (Status ls = lend_held_to(pair, req.process_id); !ls.ok()) {
                fail_notice(ls);
            }
            return;
        }
        case interface::ProcessOp::stop: {
            platform::ExitStatus ex{};
            if (Status ss = held_->stop(req.process_id, ex); !ss.ok()) {
                fail_notice(ss);
                return;
            }
            (void)send_process_notice(pair, side, {interface::ProcessNoticeOp::stopped, req.process_id, 0, ex.signaled, ex.code, 0, ""});
            return;
        }
    }
}

void ProcessPeer::poll_held() {
    if (held_ == nullptr) {
        return;
    }
    (void)held_->poll_all();
    if (!held_->app_connected()) {
        return;
    }
    const PairId active_pair = held_host_->active_pair();
    auto it = pairs_.find(active_pair);
    if (it == pairs_.end() || it->second.sides[0].ended || !it->second.sides[0].session) {
        return;
    }
    Side& srv = it->second.sides[0];
    for (const auto& info : held_->list()) {
        if (info.record.core_epoch != held_->core_epoch() || info.record.state != held::State::exited) {
            continue;
        }
        if (info.exit_delivered) {
            continue;
        }
        const auto& ex = info.record.exit_status;
        if (send_process_notice(active_pair, srv,
                                {interface::ProcessNoticeOp::exited, info.record.id, info.record.pid, ex.signaled, ex.code, 0, ""})
                .ok()) {
            (void)held_->mark_exit_delivered(info.record.id);
        }
    }
}

}  // namespace nexus::core::supervisor
