#include "app/engine/application_pair.h"
#include "core/boot/login_save_notice.h"

#include "app/engine/client_channel.h"
#include "app/engine/notice_channel.h"
#include "app/engine/composer_caret_channel.h"
#include "app/engine/overlay_channel.h"

#include <poll.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#include <utility>

namespace nexus::app::engine {

namespace ci = core::interface;
namespace cp = core::platform;
namespace cw = core::window;
namespace cc = client_channel;
namespace oc = overlay_channel;
using Life = AppKeeper::Life;
using Act = AppKeeper::Act;

namespace {

// For a hello, the one thing that is waited for. Nothing sent to a child is: what it does not take is kept for it.
constexpr int kGreetingMs = 2000;
// A window that owes a frame or a heartbeat this long has hung. The server's is longer: ending it ends every AI's turn.
constexpr double kHeldInputSeconds = 5;
// What a window sends the server waits here once this much is on its way to the server unread: should the window end, what
// is still here is dropped with it. A window sends its sync in pieces of 64 KiB (engine.cpp L6SyncTransport), so one larger
// than kLargestPiece at once is not the window's to send.
constexpr std::size_t kServerUnread = 64u * 1024u, kLargestPiece = 96u * 1024u, kLongestReason = 512;
// A window that sends this much more than its server reads ends by itself, and so does a child that leaves this much unread:
// twice the largest frame of the sync.
constexpr std::size_t kMostHeld = 64u * 1024u * 1024u;
constexpr double kWindowBudget = 5, kServerBudget = 30, kServerBeatEvery = 1, kReadSeconds = 0.005;

std::uint64_t nanoseconds(double seconds) { return static_cast<std::uint64_t>(seconds * 1e9); }

const char* name_of(AppKeeper::Child child) {
    return child == AppKeeper::Child::server ? "application server" : "application window";
}

// The sync between the two children, which is passed on: by its names, and not whatever a child calls app.pair.*.
bool pair_channel(const ci::Message& m) {
    if (m.kind != ci::MessageKind::channel) return false;
    for (const char* name : {"app.pair.sync.state", "app.pair.sync.cmd", "app.pair.sync.blob", "app.pair.sync.private", "app.pair.sync.term"})
        if (m.channel.name == name) return true;
    return false;
}

// What a message held here costs: all of it, for a window may send many that say nothing.
std::size_t cost(const ci::Message& m) {
    return sizeof m + m.channel.name.size() + m.channel.reason.size() + m.channel.payload.size();
}

bool sync_state(const ci::Message& m) {
    return m.channel.name == "app.pair.sync.state" && m.channel.op == ci::ChannelOp::data && !m.channel.payload.empty();
}

ci::Message channel(ci::Channel said) {
    ci::Message m;
    m.kind = ci::MessageKind::channel;
    m.channel = std::move(said);
    return m;
}

ci::Limits limits() {
    ci::Limits l;
    l.io_timeout_ms = kGreetingMs;
    return l;
}

bool is_typed(ci::InputKind kind) {
    return kind == ci::InputKind::key_down || kind == ci::InputKind::text || kind == ci::InputKind::paste;
}

}  // namespace

struct ApplicationPair::Process {
    explicit Process(ci::Side s, bool gives) : side(s), expects_handover(gives) {}

    // Hello was taken, and the handover, where it waits for one, was sent: what is sent now it reads once it is ready.
    bool can_take() const { return greeted && !expects_handover; }
    // Never waits for the child.
    cp::Status send(ci::Message m) {
        if (const auto st = session.post(connection, std::move(m)); !st.ok()) return st;
        if (session.unsent() > kMostHeld) return {cp::Code::busy, 0, "it does not read what it is sent"};
        return {};
    }

    ci::Side side;
    bool expects_handover;
    bool greeted = false;
    ci::Session session{ci::Role::core, limits()};
    cp::Handle connection;
    cp::Handle status;
    core::boot::LoginSaveNotice notice;
    cp::Process process;    // destroyed first: it ends the child, whatever it still does
};

ApplicationPair::ApplicationPair(Options options, core::rescue::DisplayRuntime& display)
    : options_(std::move(options)), display_(display), pacer_(nanoseconds(kWindowBudget)) {}

ApplicationPair::~ApplicationPair() = default;

std::unique_ptr<ApplicationPair::Process>& ApplicationPair::at(Child child) {
    switch (child) {
        case Child::server: return server_;
        case Child::window: return window_;
        case Child::next: return next_;
        case Child::old: break;
    }
    return old_;
}

core::platform::Process* ApplicationPair::process_for_test(Child child) {
    return at(child) ? &at(child)->process : nullptr;
}

void ApplicationPair::begin() {
    keeper_.begin(AwakeClock::seconds());
    carry_out();
}

// ---- Children come and go ----

void ApplicationPair::start(Child child, bool handover) {
    const auto side = child == Child::server ? ci::Side::server : ci::Side::window;
    auto p = std::make_unique<Process>(side, handover);
    cp::SpawnOptions spawn;
    spawn.argv = options_.command(side, handover);
    cp::Handle app_end, status_end;
    cp::Status st = cp::local_pair(p->connection, app_end);
    // This server-only pair survives the close that asks it to stop.
    if (st.ok() && child == Child::server) st = cp::local_pair(p->status, status_end);
    if (st.ok()) {
        cp::give_room(p->connection);
        cp::give_room(app_end);
        spawn.handles = {{0, app_end.get()}};
        if (status_end.valid()) spawn.handles.push_back({1, status_end.get()});
        if (const auto err = cp::standard_handle(2); err != cp::invalid_handle) spawn.handles.push_back({2, err});
        st = cp::Process::spawn(spawn, p->process);
    }
    at(child) = std::move(p);
    if (!st.ok()) {
        lose(child, "it could not be started: " + st.what);
        restart_why_ = "not_started";
    }
}

void ApplicationPair::close(Child child) {
    auto& p = at(child);
    if (!p || !p->connection.valid()) return;
    if (before_close) before_close();
    p->connection.reset();
}

void ApplicationPair::lose(Child child, const std::string& why) {
    if (!at(child)) return;
    const Life was = keeper_.life(child);
    const std::string refused = child == Child::server ? std::exchange(refused_, {}) : std::string();
    if (was != Life::leaving) {
        // A server that could not open said what a person mends: that, and not how its connection ended.
        why_ = refused.empty() ? std::string(name_of(child)) + ": " + why : "The server cannot open: " + refused;
        std::fprintf(stderr, "nexus: %s\n", why_.c_str());
    }
    if (child == Child::next) restart_why_ = "ended";
    // The rest of a secret whose card went with the window is for nobody: the next one's prompt would take it.
    // So is what was taken for it and not sent.
    if (child == Child::window && was != Life::leaving && secret_input_) {
        drop_typed_ = true;
        held_input_.erase(std::remove_if(held_input_.begin(), held_input_.end(),
                                         [](const ci::Message& m) { return is_typed(m.input.kind); }),
                          held_input_.end());
    }
    close(child);
    at(child).reset();
    keeper_.lost(child, AwakeClock::seconds());
}

void ApplicationPair::poll_exits() {
    for (const Child child : {Child::server, Child::window, Child::next, Child::old}) {
        auto& p = at(child);
        // One with a connection still open is read to its end first: that is where its last words and its end show.
        if (!p || p->connection.valid()) continue;
        bool ended = false;
        cp::ExitStatus status{};
        if (!p->process.poll(ended, status).ok() || ended) {
            if (child == Child::server && keeper_.goal() == AppKeeper::Goal::quit && (status.signaled || status.code != 0))
                std::fprintf(stderr, "nexus: the application server ended with %d as nexus quit\n", status.code);
            lose(child, "it ended");
        }
    }
}

void ApplicationPair::carry_out() {
    for (int guard = 0; guard < 64; ++guard) {
        AppKeeper::Order order{};
        while (keeper_.take(order)) {
            auto& p = at(order.child);
            switch (order.act) {
                case Act::start:
                    if (order.child == Child::window) new_window();
                    start(order.child, order.child == Child::next);
                    break;
                case Act::recover:
                    held_.clear();
                    held_bytes_ = 0;
                    link_.new_server();
                    server_synced_ = false;
                    server_beat_ = 0;
                    next_server_beat_ = 0;
                    start(order.child, true);
                    break;
                case Act::ask_handover:
                    if (!p) break;
                    if (const auto st = p->send(channel({ci::ChannelOp::data, 1, "nexus.runtime.drain", {}, {}})); !st.ok())
                        lose(order.child, st.what);
                    break;
                case Act::give_handover: {
                    // The window that gave it ends by itself; the one that was next is the window.
                    close(Child::window);
                    old_ = std::move(window_);
                    window_ = std::move(next_);
                    new_window();
                    ci::Message m;
                    m.kind = ci::MessageKind::handover;
                    m.handover = {ci::Side::window, 1, std::exchange(handover_, {})};
                    window_->expects_handover = false;
                    if (const auto st = window_->send(std::move(m)); !st.ok()) lose(Child::window, st.what);
                    break;
                }
                case Act::end_link:
                    // What the window that is gone still had to say is nobody's now.
                    for (auto it = held_.begin(); it != held_.end();) {
                        if (!pair_channel(*it)) { ++it; continue; }
                        held_bytes_ -= cost(*it);
                        it = held_.erase(it);
                    }
                    window_synced_ = false;
                    if (server_ && server_->can_take()) {
                        link_.told();
                        to_server(channel(cc::link_ended()));
                    }
                    break;
                case Act::let_go: close(order.child); break;
                case Act::kill:
                    close(order.child);
                    p.reset();
                    break;
                case Act::failed: show_failure(order.child); break;
                case Act::refused:
                    to_window(cc::restart_failed(restart_why_));
                    break;
            }
        }
        const double now = AwakeClock::seconds();
        const auto saving = server_ && keeper_.life(Child::server) == Life::leaving
            ? server_->notice.read(server_->status) : 0;
        const auto turn = keeper_.turn(now, saving);
        if (turn == AppKeeper::Turn::nothing) return;
        const char* late = turn == AppKeeper::Turn::server_late ? "the application server"
            : turn == AppKeeper::Turn::window_late || turn == AppKeeper::Turn::next_late ? "the application window" : nullptr;
        if (turn == AppKeeper::Turn::next_late) restart_why_ = "late";
        if (late != nullptr) {
            why_ = std::string(late) + " did not answer in time";
            std::fprintf(stderr, "nexus: %s, so it is ended\n", why_.c_str());
        }
    }
}

// The frames that follow are another child's: nothing of the last one's is owed any more.
void ApplicationPair::new_window() {
    auto& presenter = display_.presenter();
    if (owner_ != 0) (void)presenter.notify_owner_fault(owner_, false);
    focus_told_ = false;
    owner_ = ++owners_;
    const auto st = owner_ == 1 ? presenter.activate_initial(owner_) : presenter.request_swap(owner_);
    if (!st.ok() && display_status_.ok()) display_status_ = st;
    // The way out of a rescue view the person opened leads to this window now.
    presenter.set_rescue_return(owner_);
    pacer_ = cw::FramePacer(nanoseconds(kWindowBudget));
    pacer_.display_ticked(0);
    caret_ = {};
    window_beat_ = 0;
    window_beat_due_ = false;
    overlay_wait_ = {};
}

void ApplicationPair::draw_rescue(const std::string& message) {
    display_.rescue().activate_chord();
    display_.feed_pty(reinterpret_cast<const std::uint8_t*>(message.data()), message.size());
    constexpr std::uint32_t width = 640, height = 360;
    std::vector<std::uint8_t> pixels(width * height * 4u);
    core::rescue::RenderTarget target{pixels.data(), width, height, width * 4u, 1,
                                      core::rescue::RenderTarget::PixelFormat::rgba8};
    const auto drawn = display_.rescue().render(target);
    cp::Status st{drawn.code, drawn.os_error, drawn.what};
    if (st.ok()) st = display_.presenter().submit_rescue_rgba(width, height, target.stride_bytes, pixels.data());
    if (!st.ok() && display_status_.ok()) display_status_ = st;
}

void ApplicationPair::show_failure(Child child) {
    auto& presenter = display_.presenter();
    // The hotkey still has to show the rescue view, though the application never sent its settings.
    if (options_.overlay && !overlay_configured_ && overlay_wait_.fall_back(AwakeClock::seconds(), true)) {
        overlay_configured_ = true;
        presenter.configure_overlay({});
    }
    cp::Status st = presenter.notify_owner_fault(owner_, true);
    if (st.ok()) st = presenter.enter_rescue();
    if (!st.ok()) {
        if (display_status_.ok()) display_status_ = st;
        return;
    }
    recovering_ = true;
    const int again = static_cast<int>(keeper_.due_in(child, AwakeClock::seconds()) + 0.999);
    std::string why;
    for (const char c : why_) why += c == '\n' ? std::string("\r\n") : std::string(1, c);
    draw_rescue("nexus lost a part of itself and starts it again in " + std::to_string(again) +
                " s. See the client log.\r\n\r\n" + why + "\r\n");
}

// ---- A turn of the loop ----

std::vector<cp::native_handle> ApplicationPair::connections() const {
    std::vector<cp::native_handle> out;
    for (const auto* p : {&server_, &window_, &next_, &old_}) {
        if (*p && (*p)->connection.valid()) out.push_back((*p)->connection.get());
    }
    return out;
}

void ApplicationPair::display_ticked(std::uint64_t present_at_ns) {
    pacer_.display_ticked(present_at_ns);
    window_beat_due_ = true;
}

cp::Status ApplicationPair::receive() {
    for (const Child child : {Child::server, Child::window, Child::next}) {
        if (!at(child) || !at(child)->connection.valid()) continue;
        if (const auto st = at(child)->session.flush(at(child)->connection); !st.ok()) lose(child, st.what);
    }
    for (const Child child : {Child::server, Child::window, Child::next}) {
        const double began = AwakeClock::seconds();
        for (int i = 0; i < 32 && at(child) && at(child)->connection.valid(); ++i) {
            if (i != 0 && AwakeClock::seconds() - began > kReadSeconds) break;     // the rest is for the next turn
            const auto* before = at(child).get();
            const auto st = read(child);
            if (st.code == cp::Code::busy) break;           // nothing more to read
            if (at(child).get() != before) break;           // it is another child now, or none
            if (!st.ok()) {
                lose(child, st.what);
                break;
            }
        }
        carry_out();
    }
    poll_exits();
    send_to_server();
    if (keeper_.life(Child::server) == Life::up) beat_server();
    pass_click();
    carry_out();
    return display_status_;
}

cp::Status ApplicationPair::greet(Child child) {
    auto& p = *at(child);
    ci::Hello hello;
    if (auto st = p.session.accept_hello(p.connection, hello); !st.ok()) return st;
    if (hello.side != p.side) return {cp::Code::invalid, 0, "hello named the other side"};
    p.greeted = true;
    if (child == Child::server && p.expects_handover) {
        // Nothing to give a server that follows one that was lost: it reads its store, and what was open there.
        ci::Message m;
        m.kind = ci::MessageKind::handover;
        m.handover = {ci::Side::server, 1, {}};
        p.expects_handover = false;
        if (auto st = p.send(std::move(m)); !st.ok()) return st;
    }
    keeper_.hello(child, AwakeClock::seconds());
    return {};
}

// One message, if there is one: Code::busy when there is none.
cp::Status ApplicationPair::read(Child child) {
    auto& p = *at(child);
    if (!p.greeted) {
        // Looked at first, for accept_hello waits for a whole one.
        pollfd look{static_cast<int>(p.connection.get()), POLLIN, 0};
        if (::poll(&look, 1, 0) <= 0) return {cp::Code::busy, 0, ""};
        return greet(child);
    }
    ci::Message m;
    bool got = false;
    if (auto st = p.session.poll_recv(p.connection, m, got); !st.ok()) {
        if (st.code == cp::Code::busy) st.code = cp::Code::closed;     // a descriptor that never came: an end, with its reason
        return st;
    }
    if (!got) return {cp::Code::busy, 0, ""};
    if (m.kind == ci::MessageKind::ready) {
        if (m.ready.side != p.side) return {cp::Code::invalid, 0, "ready named the other side"};
        keeper_.ready(child, AwakeClock::seconds());
        return {};
    }
    if (child == Child::server) return from_server(m);
    if (child == Child::window) return from_window(m);
    return {};
}

// Dropped, and said once for each name: two children of one build know each other's channels, so this is a fault of ours.
void ApplicationPair::unknown_channel(Child from, const ci::Message& m) {
    if (m.kind != ci::MessageKind::channel || m.channel.name.rfind("app.pair.", 0) != 0) return;
    if (unknown_.size() >= 16 || !unknown_.insert(m.channel.name.substr(0, 64)).second) return;
    std::fprintf(stderr, "nexus: the %s speaks on a channel that is not passed on: %s\n", name_of(from),
                 m.channel.name.substr(0, 64).c_str());
}

cp::Status ApplicationPair::from_server(ci::Message& m) {
    if (m.kind == ci::MessageKind::channel && m.channel.name == ci::kOpeningChannel) {
        if (m.channel.op == ci::ChannelOp::close) refused_ = std::move(m.channel.reason);
        else keeper_.opening(Child::server, AwakeClock::seconds());
    } else if (m.kind == ci::MessageKind::channel && cc::is_link(m.channel, ci::ChannelOp::open)) {
        link_.answered();
    } else if (pair_channel(m)) {
        // What it still says to a window that is gone is nobody's.
        if (!link_.passes() || !keeper_.linked() || !window_ || !window_->can_take()) return {};
        server_synced_ |= sync_state(m);
        if (const auto st = window_->send(std::move(m)); !st.ok()) lose(Child::window, st.what);
    } else if (m.kind == ci::MessageKind::heartbeat && m.heartbeat.side == ci::Side::server &&
               m.heartbeat.round == server_beat_) {
        server_beat_ = 0;
    } else {
        unknown_channel(Child::server, m);
    }
    return {};
}

void ApplicationPair::from_server_for_test(ci::Message m) {
    if (const auto st = from_server(m); !st.ok()) lose(Child::server, st.what);
    carry_out();
}

void ApplicationPair::from_window_for_test(ci::Message m) {
    if (!window_) return;
    if (const auto st = from_window(m); !st.ok()) lose(Child::window, st.what);
    carry_out();
}

void ApplicationPair::to_server(ci::Message m) {
    if (!server_) return;
    held_bytes_ += cost(m);
    held_.push_back(std::move(m));
    send_to_server();
}

void ApplicationPair::send_to_server() {
    while (server_ && server_->can_take() && !held_.empty() && server_->session.unsent() <= kServerUnread) {
        ci::Message m = std::move(held_.front());
        held_.pop_front();
        held_bytes_ -= cost(m);
        // One that has no form is the window's fault and is dropped: only a connection that failed is the server's end.
        if (const auto st = server_->send(std::move(m)); !st.ok() && st.code != cp::Code::invalid && st.code != cp::Code::too_long)
            return lose(Child::server, st.what);
    }
}

void ApplicationPair::to_window(ci::Channel said) {
    if (keeper_.life(Child::window) != Life::up || !window_) return;
    if (const auto st = window_->send(channel(std::move(said))); !st.ok()) lose(Child::window, st.what);
}

cp::Status ApplicationPair::from_window(ci::Message& m) {
    if (m.kind == ci::MessageKind::handover) {
        handover_ = std::move(m.handover.payload);
        keeper_.handed_over(AwakeClock::seconds());
        if (keeper_.life(Child::window) == Life::leaving) close(Child::window);
        carry_out();    // at once: from here on the window is another child
        return {};
    }
    if (pair_channel(m)) {
        if (m.channel.payload.size() > kLargestPiece || m.channel.reason.size() > kLongestReason) return {cp::Code::too_long, 0, "it sent more at once than it may"};
        if (held_bytes_ + cost(m) > kMostHeld) return {cp::Code::too_long, 0, "it sent more than its server reads"};
        window_synced_ |= sync_state(m);
        to_server(std::move(m));
        return {};
    }
    if (m.kind == ci::MessageKind::channel && m.channel.name == "nexus.runtime.drain" &&
        m.channel.op == ci::ChannelOp::close) {
        std::fprintf(stderr, "nexus: the window could not save what it holds: %s\n", m.channel.reason.c_str());
        restart_why_ = "unsaved";
        keeper_.handover_refused(AwakeClock::seconds());
        return {};
    }
    // A window on its way out has its last words passed on, and shows and asks nothing more.
    if (keeper_.life(Child::window) == Life::leaving) return {};
    auto& presenter = display_.presenter();
    if (m.kind == ci::MessageKind::channel && m.channel.name == oc::kToCore) {
        oc::ToCore what{};
        oc::OverlaySettings settings;
        if (!oc::decode(m.channel, what, settings))
            return {cp::Code::invalid, 0, "it sent an overlay message that cannot be read"};
        switch (what) {
            case oc::ToCore::settings:
                presenter.configure_overlay(settings);
                overlay_wait_.configured();
                overlay_configured_ = true;
                break;
            case oc::ToCore::hide: presenter.hide_overlay(false); break;
            case oc::ToCore::hide_hand_off: presenter.hide_overlay(true); break;
            case oc::ToCore::show: presenter.show_overlay(); break;
        }
        return {};
    }
    if (m.kind == ci::MessageKind::channel && m.channel.name == cc::kToCore) {
        cc::Request request{};
        if (!cc::decode(m.channel, request)) return {cp::Code::invalid, 0, "it sent a request that cannot be read"};
        if (request == cc::Request::restart) restart_window();
        else quit_window();
        return {};
    }
    if (m.kind == ci::MessageKind::channel && m.channel.name == notice_channel::kToCore) {
        notice_channel::Notice said;
        if (!notice_channel::decode(m.channel, said)) return {cp::Code::invalid, 0, "it sent a notification that cannot be read"};
        if (notice) notice(said);
        return {};
    }
    if (m.kind == ci::MessageKind::channel && m.channel.name == composer_caret::kChannelName) {
        if (pacer_.in_flight() != 0) (void)composer_caret::decode(m.channel, caret_);
        return {};
    }
    if (m.kind == ci::MessageKind::heartbeat && m.heartbeat.round == window_beat_) window_beat_ = 0;
    if (m.kind == ci::MessageKind::surface) return frame(m);
    unknown_channel(Child::window, m);
    return {};
}

cp::Status ApplicationPair::frame(ci::Message& m) {
    auto& presenter = display_.presenter();
    const auto& s = m.surface;
    using Answer = cw::FramePacer::Answer;
    if (s.unchanged) {
        if (pacer_.answered(s.frame_number, Answer::unchanged)) return presenter.frame_unchanged(owner_, s.frame_number);
        return {cp::Code::invalid, 0, "it answered a frame it was not asked for"};
    }
    namespace sf = ci::surface_format;
    if (s.frame_number != pacer_.in_flight() || s.kind != options_.surface || !m.handle.valid() ||
        (s.format != sf::rgba8 && s.format != sf::bgra8 && s.format != sf::rgba16f)) {
        return {cp::Code::invalid, 0, "it returned an invalid frame"};
    }
    // Minor 1 names the caret in the surface; before it, a channel of the application's own did.
    const cw::TextCaret caret_at = window_->session.agreed_minor() >= 1
        ? cw::TextCaret{s.caret_x, s.caret_y, s.caret_width, s.caret_height} : caret_;
    const cw::SurfaceDesc desc{s.frame_number, s.width_px, s.height_px, s.scale, s.kind, s.stride,
                               cw::pixel_format(s.format), caret_at, s.cursor, s.color_space, s.frame_number,
                               s.secret_input, s.text_epoch};
    if (auto st = presenter.submit_surface(owner_, desc, nullptr, std::move(m.handle)); !st.ok()) return st;
    if (!pacer_.answered(s.frame_number, Answer::surface)) return {cp::Code::invalid, 0, "it answered a frame it was not asked for"};
    secret_input_ = s.secret_input;
    drop_typed_ = false;
    if (recovering_) {
        // The window is back: the rescue view goes with its first frame.
        recovering_ = false;
        if (auto st = presenter.exit_rescue(owner_); !st.ok()) return st;
        display_.rescue().app_recovered();
        if (const auto back = display_.rescue().try_return_to_app(); !back.ok()) return {back.code, back.os_error, back.what};
    }
    return {};
}

cp::Status ApplicationPair::step(const ci::FrameTick& tick) {
    auto& presenter = display_.presenter();
    const double now = AwakeClock::seconds();
    if (keeper_.life(Child::window) == Life::up && options_.overlay) {
        if (overlay_wait_.ask(now)) to_window(oc::encode(oc::FromCore::ask));
        if (!overlay_configured_ && overlay_wait_.fall_back(now, false)) {
            overlay_configured_ = true;
            presenter.configure_overlay({});
        }
        if (overlay_configured_ && std::exchange(show_when_configured_, false)) presenter.show_overlay();
        for (cw::OverlayNotice notice{}; presenter.take_overlay_notice(notice);) to_window(oc::encode(notice));
    }
    take_input();
    send_held_input();
    if (keeper_.life(Child::window) == Life::up && window_ && !keeper_.asked()) {
        // One frame is in flight at a time (core/window/frame_pacer.h): a slow application cannot queue up obsolete
        // frames or stall the window's next events with writes.
        if (pacer_.overdue(nanoseconds(now))) {
            lose(Child::window, "it stopped producing frames");
        } else if (!presenter.wants_frames() && !recovering_) {
            // Nothing is drawn for a hidden overlay; the window's sync goes on, a beat for each of the display's ticks.
            // The tick stays due, so that a show has its frame asked for in the turn it begins.
            beat_window(tick.frame_number);
        } else {
            ci::Message m;
            m.kind = ci::MessageKind::frame_tick;
            m.frame_tick = tick;
            if (pacer_.take(tick.frame_number, nanoseconds(now), m.frame_tick.present_at_ns)) {
                if (const auto st = window_->send(std::move(m)); !st.ok()) lose(Child::window, st.what);
            }
        }
    }
    leave_when_due();
    carry_out();
    return display_status_;
}

// Reads the person's input at once, whatever the children do: the rescue shortcut is in it.
void ApplicationPair::take_input() {
    auto& presenter = display_.presenter();
    for (int i = 0; i < 256; ++i) {
        ci::Message input;
        cw::OwnerId target = cw::kRescueOwner;
        bool rescue_toggle = false;
        const bool received = presenter.pop_input(input, target, rescue_toggle);
        if (rescue_toggle) {
            if (presenter.snapshot().rescue_active) {
                draw_rescue("Press the rescue shortcut again to return to Nexus.\r\n");
            } else {
                display_.rescue().app_recovered();
                (void)display_.rescue().try_return_to_app();
            }
            continue;
        }
        if (!received) return;
        const auto kind = input.input.kind;
        if (target == cw::kRescueOwner || keeper_.goal() != AppKeeper::Goal::run) {
            if (kind == ci::InputKind::focus) focus_told_ = false;
            continue;
        }
        if (drop_typed_ && is_typed(kind)) continue;
        const bool moves = kind == ci::InputKind::pointer_move;
        if (moves && !held_input_.empty() && held_input_.back().input.kind == ci::InputKind::pointer_move) held_input_.pop_back();
        held_input_.push_back(std::move(input));
    }
}

// To the window, unless one is only coming: its prompt takes text once it has been drawn.
void ApplicationPair::send_held_input() {
    if (keeper_.life(Child::window) != Life::up || keeper_.asked() || recovering_) return;
    if (display_.presenter().wants_frames() && !pacer_.has_surface()) return;
    // The native window says who has the keyboard only as that changes: a window that is new to it is told how it stands.
    if (window_ && !std::exchange(focus_told_, true)) {
        ci::Message focus;
        focus.kind = ci::MessageKind::input;
        focus.input.kind = ci::InputKind::focus;
        focus.input.focused = display_.presenter().geometry().focused;
        if (const auto st = window_->send(std::move(focus)); !st.ok()) return lose(Child::window, st.what);
    }
    while (window_ && !held_input_.empty()) {
        auto input = std::move(held_input_.front());
        held_input_.pop_front();
        if (!ci::input_for_minor(input, window_->session.agreed_minor())) continue;
        // An input larger than a frame holds was not sent, and the window goes on without it.
        if (const auto st = window_->send(std::move(input)); !st.ok() && st.code != cp::Code::too_long) return lose(Child::window, st.what);
    }
}

// One in flight, as with frames.
void ApplicationPair::beat_window(std::uint64_t round) {
    const double now = AwakeClock::seconds();
    if (window_beat_ != 0) {
        if (now >= window_beat_deadline_) lose(Child::window, "it stopped answering");
        return;
    }
    if (!std::exchange(window_beat_due_, false)) return;
    ci::Message m;
    m.kind = ci::MessageKind::heartbeat;
    m.heartbeat = {ci::Side::window, round};
    if (const auto st = window_->send(std::move(m)); !st.ok()) return lose(Child::window, st.what);
    window_beat_ = round;
    window_beat_deadline_ = now + kWindowBudget;
}

void ApplicationPair::beat_server() {
    const double now = AwakeClock::seconds();
    if (server_beat_ != 0) {
        if (now >= server_beat_deadline_) lose(Child::server, "it stopped answering");
        return;
    }
    if (now < next_server_beat_) return;
    ci::Message m;
    m.kind = ci::MessageKind::heartbeat;
    m.heartbeat = {ci::Side::server, ++server_round_};
    // Past what the window sent and still waits here: the server is not to be given up for how much that is.
    if (const auto st = server_->send(std::move(m)); !st.ok()) return lose(Child::server, st.what);
    server_beat_ = server_round_;
    server_beat_deadline_ = now + kServerBudget;
    next_server_beat_ = now + kServerBeatEvery;
}

// ---- What the person asked ----

void ApplicationPair::restart_window() {
    (void)keeper_.restart_window(AwakeClock::seconds());
    carry_out();
}

void ApplicationPair::quit_window() {
    if (keeper_.goal() != AppKeeper::Goal::run || leave_ != AppKeeper::Goal::run) return;
    leave_ = AppKeeper::Goal::no_window;
    leave_by_ = AwakeClock::seconds() + kHeldInputSeconds;
}

void ApplicationPair::quit() {
    if (leave_ == AppKeeper::Goal::quit || keeper_.goal() == AppKeeper::Goal::quit) return;
    leave_ = AppKeeper::Goal::quit;
    leave_by_ = AwakeClock::seconds() + kHeldInputSeconds;
}

void ApplicationPair::leave_when_due() {
    if (leave_ != AppKeeper::Goal::run && (held_input_.empty() || AwakeClock::seconds() >= leave_by_)) leave_now();
}

void ApplicationPair::leave_now() {
    const auto goal = std::exchange(leave_, AppKeeper::Goal::run);
    held_input_.clear();
    if (goal == AppKeeper::Goal::quit) {
        keeper_.quit(AwakeClock::seconds());
    } else {
        keeper_.quit_window(AwakeClock::seconds());
        overlay_configured_ = false;    // the next window's settings are a launch's
        show_when_configured_ = false;
        if (native_window) native_window(false);
    }
    carry_out();
}

void ApplicationPair::open_window() {
    if (keeper_.goal() == AppKeeper::Goal::run) {
        // A quit of the window that still waits for held keys is taken back.
        if (leave_ == AppKeeper::Goal::no_window) {
            leave_ = AppKeeper::Goal::run;
            if (native_window) native_window(true);
        }
        return display_.presenter().show_overlay();
    }
    if (keeper_.goal() == AppKeeper::Goal::quit) return;
    if (native_window) native_window(true);
    show_when_configured_ = options_.overlay;
    keeper_.open_window(AwakeClock::seconds());
    carry_out();
}

void ApplicationPair::notice_clicked(std::uint64_t session) {
    open_window();
    clicked_ = session;
    pass_click();
}

// For the window that is up: one that starts, or is being replaced, is given it once it can show it.
void ApplicationPair::pass_click() {
    if (clicked_ == 0 || keeper_.life(Child::window) != Life::up || keeper_.asked()) return;
    to_window(notice_channel::clicked(std::exchange(clicked_, 0)));
}

void ApplicationPair::quit_and_wait() {
    // No frame is drawn from here on, so what is held goes to the window as it is, if there is one to take it.
    take_input();
    if (keeper_.life(Child::window) == Life::up && !keeper_.asked()) {
        while (window_ && !held_input_.empty()) {
            auto input = std::move(held_input_.front());
            held_input_.pop_front();
            if (ci::input_for_minor(input, window_->session.agreed_minor())) (void)window_->send(std::move(input));
        }
    }
    quit();
    leave_now();
    while (!done()) {
        (void)receive();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

}  // namespace nexus::app::engine
