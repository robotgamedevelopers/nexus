// nexus core: the production application peer. See peer.h.
#include "supervisor/peer.h"

#include "boot/ordered_stop.h"
#include "boot/login_save_notice.h"

#include <algorithm>
#include <cstdio>
#include <utility>
#include <vector>

namespace nexus::core::supervisor {

namespace {

// How long a child has to load its application and say IFACE.
constexpr int kStartupHandshakeMs = 5000;
// How long its hello may take after that. The window loads its drawing module first, which on a busy machine takes
// seconds, and a build given up on here is shunned: so as long as Nexus.app gives a window to start (app/engine/app_keeper.h
// kWindowStartSeconds). One that ends before its hello is seen at once, by its connection.
constexpr int kHelloMs = 20000;
// How long any other message to or from it may take: a side that does not read holds a send this long.
constexpr int kMessageTimeoutMs = 2000;
constexpr std::size_t kMostUnsent = std::size_t(64) << 20;  // twice the largest frame of the sync between the two sides
// With this much on its way to the server unread, the window is not read: what it sends waits in its own connection, and
// the server is never ended for it, nor core's heartbeat kept behind it.
constexpr std::size_t kServerUnread = std::size_t(1) << 20;
// The longest a drain for a handover is waited on.
constexpr std::int64_t kHandoverWaitMs = 1000;
constexpr char kDrainChannel[] = "nexus.runtime.drain";
// Frame ticks unanswered before core stops ticking a window (an application answers each with a heartbeat).
constexpr int kMaxUnanswered = 8;
// Heartbeats a server left unanswered when it is taken for hung: core sends five in the supervisor's heartbeat_timeout_ms.
constexpr int kQuietBeats = 4;
// What one side may say to the other before that one is ready: a greeting and what was typed.
constexpr std::size_t kMaxKeptForSibling = 4096;

// What the two sides say to each other.
bool passes_on(const interface::Message& m) {
    return m.kind == interface::MessageKind::channel && m.channel.name.rfind("app.pair.sync.", 0) == 0;
}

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
    end_all();
}

namespace {
bool gone(platform::Process& process) {
    if (!process.running()) return true;
    bool done = false;
    platform::ExitStatus status{};
    return !process.poll(done, status).ok() || done;
}
}  // namespace

// Core's own ordinary end (boot/ordered_stop.h).
void ProcessPeer::end_all() {
    struct Ending { Side* server; Side* window; boot::OrderedStop stop; boot::LoginSaveNotice notice{}; };
    std::vector<Ending> ending;
    for (auto& kv : pairs_) {
        for (Side& side : kv.second.sides) {
            side.session.reset();
            side.conn.reset();      // the ask: a side whose connection closed ends by itself
        }
        ending.push_back({&kv.second.sides[0], &kv.second.sides[1], boot::OrderedStop(clock_.now_ms())});
    }
    for (bool waiting = !ending.empty(); waiting;) {
        waiting = false;
        for (Ending& each : ending) {
            const bool server = gone(each.server->proc), window = gone(each.window->proc);
            const auto saving = each.notice.read(each.server->said);
            const auto kill = each.stop.due(clock_.now_ms(), server, window, saving);
            if (kill.server) {
                std::fprintf(stderr, "nexus core: the application server did not end in %lld ms, so it is killed\n",
                             static_cast<long long>(boot::server_end_ms(saving)));
                (void)each.server->proc.kill_group();
            }
            if (kill.window) (void)each.window->proc.kill_group();
            waiting |= !server || !window;
        }
        if (waiting) clock_.sleep_ms(5);
    }
    pairs_.clear();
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
    platform::Handle app_conn, says;
    if (Status s = platform::local_pair(side.conn, app_conn); !s.ok()) {
        return s;
    }
    platform::give_room(side.conn);
    platform::give_room(app_conn);
    if (Status s = platform::local_pair(side.said, says); !s.ok()) {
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
#if defined(_WIN32)
    if (Status s = side.proc.bind_inherited_peer(side.conn); !s.ok()) return s;
#endif

    // The child says IFACE once it has loaded the application, just before the application speaks.
    char buf[64] = {};
    std::size_t got = 0;
    const Status rs = platform::read_some_timeout(side.said, buf, sizeof buf - 1, kStartupHandshakeMs, got);
    const std::string line(buf, got);
    if (!rs.ok() || line.find("IFACE") == std::string::npos) {
        const std::string why = rs.ok() ? "it ended before it spoke" : rs.what;
        return refuse(std::string("application ") + name_of(r) + " failed its startup handshake: " + why);
    }
    if (const std::size_t eol = line.find('\n'); eol != std::string::npos) side.said_text = line.substr(eol + 1);
    interface::Limits il;
    il.io_timeout_ms = kHelloMs;
    side.session = std::make_unique<interface::Session>(interface::Role::core, il);
    interface::Hello hello{};
    if (Status s = side.session->accept_hello(side.conn, hello); !s.ok()) return s;
    side.session->set_io_timeout(kMessageTimeoutMs);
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
        // It may have refused its open and ended without reading this: judged by what it said, as at any other time.
        if (Status s = side.session->send(side.conn, hm); !s.ok()) ended(pair, side, r, s.what);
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

// Takes what the side said on its standard output, so that it never fills, and keeps its end. True once that holds a
// whole REFUSED line.
bool ProcessPeer::refused_open(Side& side, int wait_ms, std::string& why) {
    constexpr std::size_t kKept = 4096;
    for (int n = 0; n < 64 && side.said.valid(); ++n) {
        char buf[1024];
        std::size_t got = 0;
        const Status rs = platform::read_some_timeout(side.said, buf, sizeof buf, wait_ms, got);
        if (got == 0) {
            if (!rs.ok() && rs.code != Code::busy) side.said.reset();
            break;
        }
        side.said_text.append(buf, got);
        if (side.said_text.size() > kKept) side.said_text.erase(0, side.said_text.size() - kKept);
        if (side.said_text.find("REFUSED ") != std::string::npos && side.said_text.back() == '\n') break;
    }
    const std::size_t at = side.said_text.rfind("REFUSED ");
    if (at == std::string::npos || (at != 0 && side.said_text[at - 1] != '\n')) return false;
    const std::size_t end = side.said_text.find('\n', at);
    if (end == std::string::npos) return false;
    why = side.said_text.substr(at + 8, end - at - 8);
    return true;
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
    // Its connection closes a moment before its last line comes, when it refused its open.
    if (std::string refused; !side.ready && refused_open(side, 500, refused)) {
        ev.kind = AppEvent::Kind::open_refused;
        ev.detail = std::move(refused);
    }
    events_.push_back(std::move(ev));
}

// Core's loop never waits for an application: what a side does not take is kept for it, and one that leaves kMostUnsent
// unread has stopped reading.
bool ProcessPeer::post(PairId pair, Side& side, int r, interface::Message m) {
    if (Status s = side.session->post(side.conn, std::move(m)); s.code == Code::too_long) {
        return false;   // no frame holds it: nothing was sent, and the side is as it was
    } else if (!s.ok()) {
        ended(pair, side, r, s.what);
        return false;
    }
    if (side.session->unsent() > kMostUnsent) {
        ended(pair, side, r, "it does not read what it is sent");
        return false;
    }
    return true;
}

void ProcessPeer::pump(PairId pair, Pair& p, std::int64_t now, bool awaiting_drain) {
    for (int r = 0; r < 2; ++r) {
        Side& side = p.sides[r];
        // Keep window input queued while the server decides. Forwarding it
        // to a closing socket could discard the unread server reply.
        if (awaiting_drain && r == 1 && p.sides[0].drain_pending) continue;
        if (side.ended || side.handed_over) {
            continue;
        }
        if (std::string unused; side.said.valid()) (void)refused_open(side, 0, unused);
        bool done = false;
        platform::ExitStatus status{};
        // A draining application can exit immediately after writing its reply.
        // Read any buffered handover before reaping.
        if (!side.drain_pending && side.proc.running() && side.proc.poll(done, status).ok() && done) {
            ended(pair, side, r, "", &status);
            continue;
        }
        if (side.session) {
            if (Status fs = side.session->flush(side.conn); !fs.ok()) {
                ended(pair, side, r, fs.what);
                continue;
            }
        }
        Side& sibling = p.sides[1 - r];
        // A side may speak to its sibling as soon as it is ready, and the sibling (a server that opens a large store) may
        // be minutes from it. What it says is kept, in order; the rest is read as ever, or its connection fills with its
        // answers to core's beats, and it gives core up. It is given on at the pace of any other step: the sibling may be
        // sending its own first words.
        if (sibling.ready && sibling.session && !sibling.ended && !sibling.handed_over && !side.for_sibling.empty()) {
            const std::size_t some = std::min<std::size_t>(side.for_sibling.size(), 32);
            for (std::size_t i = 0; i < some && !sibling.ended; ++i) {
                post(pair, sibling, 1 - r, std::move(side.for_sibling[i]));
            }
            side.for_sibling.erase(side.for_sibling.begin(), side.for_sibling.begin() + static_cast<std::ptrdiff_t>(some));
        }
        for (int n = 0; n < 32 && side.session; ++n) {
            if (side.for_sibling.size() >= kMaxKeptForSibling) break;  // it waits in the connection, as it would for any reader
            if (r == 1 && sibling.session && sibling.session->unsent() > kServerUnread) break;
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
                    // L6 and the runtime entry point release their state and exit
                    // after handover. Legacy peers may remain available for rollback.
                    p.terminal_server = m.ready.detail == "nexus-engine-server-ready" ||
                                        m.ready.detail == "app-server-ready";
                    push(pair, r, AppEvent::Kind::self_check_passed);
                }
                push(pair, r, AppEvent::Kind::ready);
            } else if (r == 0 && !side.ready && m.kind == interface::MessageKind::channel &&
                       m.channel.name == interface::kOpeningChannel) {
                // Its end with a reason is a refusal, which core takes from the exit and the line beside it (ended).
                if (m.channel.op == interface::ChannelOp::data) push(pair, r, AppEvent::Kind::opening);
            } else if (r == 1 && m.kind == interface::MessageKind::channel && m.channel.name == interface::kWindowHoldsChannel) {
                side.holds_files = m.channel.payload.size() == 1 && m.channel.payload[0] == 1;
            } else if (m.kind == interface::MessageKind::heartbeat) {
                push(pair, r, AppEvent::Kind::heartbeat);
            } else if (m.kind == interface::MessageKind::handover && side.drain_pending) {
                if (m.handover.side != side_of(r)) {
                    ended(pair, side, r, "handover from wrong application side");
                    break;
                }
                side.handover = std::move(m.handover.payload);
                side.drain_pending = false;
                side.handed_over = true;
                if (r == 0 && p.terminal_server) p.server_retired = true;
                break;
            } else if (m.kind == interface::MessageKind::channel && side.drain_pending &&
                       m.channel.op == interface::ChannelOp::close && m.channel.id == 1 &&
                       m.channel.name == kDrainChannel) {
                side.drain_pending = false;
                side.drain_result = {Code::busy, 0, std::string(name_of(r)) + " refused drain: " + m.channel.reason};
                break;
            } else if (m.kind == interface::MessageKind::surface && m.surface.unchanged) {
                // The frame's number is the supervisor's, not a tick of the presenter's.
                (void)presenter_.frame_unchanged(pair, window::Overlay::kUnknownTick);
            } else if (m.kind == interface::MessageKind::surface) {
                const auto fmt = window::pixel_format(m.surface.format);
                const window::SurfaceDesc sd{m.surface.frame_number, m.surface.width_px, m.surface.height_px,
                                             m.surface.scale,        m.surface.kind,     m.surface.stride,
                                             fmt,
                                             {m.surface.caret_x, m.surface.caret_y, m.surface.caret_width,
                                              m.surface.caret_height}, m.surface.cursor, m.surface.color_space, 0,
                                             m.surface.secret_input, m.surface.text_epoch};
                if (presenter_.submit_surface(pair, sd, nullptr, std::move(m.handle)).ok()) {
                    AppEvent ev{};
                    ev.pair = pair;
                    ev.role = role_of(r);
                    ev.kind = AppEvent::Kind::surface_frame;
                    ev.surface_handle = m.surface.frame_number;
                    ev.frame_number = m.surface.frame_number;
                    events_.push_back(std::move(ev));
                    side.must_draw = false;
                } else {
                    side.must_draw = true;  // it takes the frame for shown: the next tick asks for one, not "unchanged"
                }
            } else if (passes_on(m) &&
                       side.ready && !sibling.ended && !sibling.handed_over &&
                       (!sibling.ready || !side.for_sibling.empty())) {
                side.for_sibling.push_back(std::move(m));
            } else if (passes_on(m) && side.ready &&
                       sibling.ready && sibling.session && !sibling.handed_over) {
                post(pair, sibling, 1 - r, std::move(m));
            } else if (m.kind == interface::MessageKind::process_request && r == 0 && held_ != nullptr &&
                       !sibling.ended) {
                handle_process_request(pair, side, m.process_request);
            }
        }
        // Core's heartbeat to each ready side, idle or not: its answer is how a hung application is told from a
        // quiet one.
        if (!side.ended && side.ready && side.session && !side.handed_over && !(awaiting_drain && side.drain_pending) &&
            now - side.last_beat_ms >= beat_every_ms_) {
            interface::Message beat{};
            beat.kind = interface::MessageKind::heartbeat;
            beat.heartbeat = {side_of(r), ++side.round};
            if (post(pair, side, r, std::move(beat))) {
                side.last_beat_ms = now;
                ++side.unanswered;
            }
        }
    }
}

// The server of a pair that is stopped may be well, and in the middle of a login's renewal: the provider has taken the old
// one, and the new one is not on the disk yet. It is asked to end, and says at once whether that is so. Core's loop waits
// here meanwhile: another server cannot open the store before this one has ended.
void ProcessPeer::let_login_be_saved(Side& server) {
    // It may not have been heard as ready yet: the window's own start can fail while the server already works.
    if (server.ended || server.handed_over || !server.session || !server.proc.running()) return;
    server.session.reset();
    server.conn.reset();    // the ask
    const boot::OrderedStop stop(clock_.now_ms());
    // By the heartbeats it left unanswered: core sends one only while its own loop goes on, so a time in which core did not
    // listen is not held against the server.
    const bool quiet = server.unanswered >= kQuietBeats;
    boot::LoginSaveNotice notice;
    while (!gone(server.proc)) {
        const auto saving = notice.read(server.said);
        if (stop.cut_after_failure(clock_.now_ms(), notice.heard(), saving, quiet)) return;
        clock_.sleep_ms(5);
    }
}

void ProcessPeer::stop(Pair& p) {
    for (int r : {1, 0}) {      // the window first: nobody waits for it
        Side& side = p.sides[r];
        if (r == 0) let_login_be_saved(side);
        side.session.reset();
        side.conn.reset();
        side.said.reset();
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
    if (it == pairs_.end()) return Status{Code::closed, 0, "handover: application pair missing"};
    Pair& p = it->second;
    for (const Side& side : p.sides) {
        if (side.ended || !side.ready || !side.session) {
            return Status{Code::closed, 0, "handover: application pair unavailable"};
        }
        if (side.drain_pending) {
            return Status{Code::busy, 0, "handover: previous drain still pending"};
        }
    }

    // Asked before the server, which ends with its drain: a window's refusal would come too late.
    if (p.sides[1].holds_files) return Status{Code::busy, 0, interface::kWindowHolds};

    // Drain the server first. A busy server keeps its window and drafts intact.
    const std::int64_t start = clock_.now_ms();
    auto request = [&](int r) -> Status {
        Side& side = p.sides[r];
        side.drain_result = Status{};
        interface::Message drain{};
        drain.kind = interface::MessageKind::channel;
        drain.channel = {interface::ChannelOp::data, 1, kDrainChannel, {}, {}};
        if (!post(pair, side, r, std::move(drain))) return Status{Code::closed, 0, "handover: the application does not take the request"};
        side.drain_pending = true;
        while (side.drain_pending) {
            pump(pair, p, clock_.now_ms(), true);
            if (!pair_alive(pair)) return Status{Code::closed, 0, "handover: application exited during drain"};
            if (!side.drain_pending) break;
            if (clock_.now_ms() - start >= kHandoverWaitMs) {
                // There is no request token on a handover. Leave the request pending
                // so a late reply cannot authorize a subsequent swap.
                return Status{Code::busy, 0, std::string(name_of(r)) + " handover timed out"};
            }
            clock_.sleep_ms(2);
        }
        return side.drain_result;
    };
    Status result = request(0);
    if (result.ok()) result = request(1);
    if (!result.ok()) {
        // Once the server has released its state, the pair cannot resume. Route
        // the failed transfer through normal last-good recovery on the next step.
        if (p.server_retired) server = std::move(p.sides[0].handover);
        if (p.sides[0].handed_over) ended(pair, p.sides[0], 0, result.what);
        return result;
    }
    server = std::move(p.sides[0].handover);
    window = std::move(p.sides[1].handover);
    for (Side& side : p.sides) side.handed_over = false;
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
    tick.frame_tick = {frame_seq, g.width_px, g.height_px, static_cast<float>(g.width_px) / g.scale,
                       static_cast<float>(g.height_px) / g.scale, g.scale, 0, g.headroom, g.potential_headroom,
                       g.notch.left, g.notch.top, g.notch.right, g.notch.bottom};
    tick.frame_tick.must_draw = side.must_draw;
    if (post(pair, side, 1, std::move(tick))) ++side.unanswered;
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
        // A server may finish draining after the synchronous request timed out.
        Side& server = kv.second.sides[0];
        if (server.handed_over) ended(kv.first, server, 0, "late server handover");
    }
    poll_held();
    out.insert(out.end(), std::make_move_iterator(events_.begin()), std::make_move_iterator(events_.end()));
    events_.clear();
}

bool ProcessPeer::terminal_handover(PairId pair) const {
    const auto it = pairs_.find(pair);
    return it != pairs_.end() && it->second.server_retired;
}

bool ProcessPeer::pair_alive(PairId pair) const {
    auto it = pairs_.find(pair);
    return it != pairs_.end() && !it->second.sides[0].ended && !it->second.sides[1].ended;
}

void ProcessPeer::send_input(PairId pair, interface::Message& message) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) {
        return;
    }
    Side& side = it->second.sides[1];
    if (side.ended || !side.ready || !side.session) {
        return;
    }
    if (!interface::input_for_minor(message, side.session->agreed_minor())) return;
    // An input larger than a frame holds was not sent, and the window goes on without it.
    (void)post(pair, side, 1, std::move(message));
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
    if (!held_->app_connected() || pair != held_host_->active_pair() || !pair_alive(pair)) {
        return Status{Code::closed, 0, "lend_held_to: application pair is not active and connected"};
    }
    Side& srv = pairs_.at(pair).sides[0];
    held::HeldInfo hi{};
    if (Status gs = held_->get(id, hi); !gs.ok()) {
        return gs;
    }
    held::LendResult lr{};
    auto send_one = [&](std::size_t slot, platform::native_handle h) -> Status {
        return send_process_notice(pair, srv,
                                   {interface::ProcessNoticeOp::lent, id, hi.record.pid, false, 0,
                                    static_cast<std::uint32_t>(slot), ""}, h);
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
    if (it == pairs_.end() || it->second.sides[0].ended || it->second.sides[1].ended ||
        !it->second.sides[0].session) {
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
