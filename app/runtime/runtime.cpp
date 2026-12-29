// nexus application, layer A1: application host state machine, channels, processes, swap drain, and guards.
#include "app/runtime/runtime.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace nexus::app::runtime {
namespace {

using core::interface::Channel;
using core::interface::ChannelOp;
using core::interface::Hello;
using core::interface::Message;
using core::interface::MessageKind;
using core::interface::ProcessNoticeOp;
using core::interface::Role;
using core::interface::Side;
using core::platform::Code;
using core::platform::Handle;
using core::platform::Status;

Status err_status(Code code, std::string what) {
    return Status{code, 0, std::move(what)};
}

std::uint64_t elapsed_ms(std::uint64_t now_ms, std::uint64_t since_ms) {
    return now_ms > since_ms ? now_ms - since_ms : 0;
}

}  // namespace

const char* app_phase_name(AppPhase phase) {
    switch (phase) {
        case AppPhase::awaiting_hello: return "awaiting_hello";
        case AppPhase::adopting: return "adopting";
        case AppPhase::ready: return "ready";
        case AppPhase::draining: return "draining";
        case AppPhase::handed_over: return "handed_over";
        case AppPhase::refused: return "refused";
        case AppPhase::closed: return "closed";
    }
    return "unknown";
}

AppHost::AppHost(HostConfig config)
    : config_(std::move(config)),
      session_(Role::application, config_.limits),
      last_beat_sent_ms_(config_.initial_now_ms),
      last_peer_beat_ms_(config_.initial_now_ms) {}

Status AppHost::refuse(Code code, const std::string& what, bool peer_closed) {
    if (code == Code::closed) link_closed_ = true;
    phase_ = peer_closed ? AppPhase::closed : AppPhase::refused;
    return err_status(code, what);
}

// Core's end of the connection is gone: that is seen by a write as well as by a read.
Status AppHost::refuse_send(const Status& s) { return refuse(s.code, s.what, s.code == Code::closed); }

bool AppHost::can_mark_ready() const {
    if (phase_ != AppPhase::adopting) return false;
    if (config_.require_handover && !handover_adopted_) return false;
    if (held_adopted_ < config_.expected_held) return false;
    return true;
}

HeldProcess* AppHost::mutable_held_process(std::uint64_t process_id) {
    auto it = held_processes_.find(process_id);
    return it != held_processes_.end() ? &it->second : nullptr;
}

Status AppHost::handshake(const Handle& connection, std::uint64_t now_ms) {
    if (phase_ != AppPhase::awaiting_hello) {
        return err_status(Code::invalid, std::string("app handshake: invalid phase ") + app_phase_name(phase_));
    }
    if (config_.side != Side::server && config_.side != Side::window) {
        return refuse(Code::invalid, "app handshake: unknown runtime side");
    }
    if (Status s = check_app_manifest(config_.manifest, config_.limits.major, config_.limits.minor, 0); !s.ok()) {
        return refuse(s.code, s.what);
    }
    const Hello hello = config_.manifest.to_hello(config_.side);
    Status hs = session_.client_handshake(connection, hello, &hello_reply_);
    if (!hs.ok()) return refuse(hs.code, hs.what);
    phase_ = AppPhase::adopting;
    last_beat_sent_ms_ = std::max(last_beat_sent_ms_, now_ms);
    last_peer_beat_ms_ = std::max(last_peer_beat_ms_, now_ms);
    return Status{};
}

Status AppHost::mark_ready(const Handle& connection, const std::string& detail, std::uint64_t now_ms) {
    if (phase_ != AppPhase::adopting) {
        return err_status(Code::invalid, std::string("app mark_ready: invalid phase ") + app_phase_name(phase_));
    }
    if (config_.require_handover && !handover_adopted_) {
        return err_status(Code::invalid, "app mark_ready: handover state not yet adopted");
    }
    if (held_adopted_ < config_.expected_held) {
        return err_status(Code::invalid, "app mark_ready: lent processes adopted " +
                                             std::to_string(held_adopted_) + " < expected " +
                                             std::to_string(config_.expected_held));
    }
    Message msg;
    msg.kind = MessageKind::ready;
    msg.ready.side = config_.side;
    msg.ready.detail = detail;
    Status s = session_.send(connection, msg);
    if (!s.ok()) return refuse(s.code, s.what);
    phase_ = AppPhase::ready;
    last_beat_sent_ms_ = std::max(last_beat_sent_ms_, now_ms);
    last_peer_beat_ms_ = std::max(last_peer_beat_ms_, now_ms);
    return Status{};
}

Status AppHost::check_deadline(std::uint64_t now_ms) {
    if (config_.heartbeat_timeout_ms == 0) return Status{};
    if (phase_ != AppPhase::ready && phase_ != AppPhase::draining) return Status{};
    const std::uint64_t sent_gap = elapsed_ms(now_ms, last_beat_sent_ms_);
    const std::uint64_t peer_gap = elapsed_ms(now_ms, last_peer_beat_ms_);
    if (sent_gap > config_.heartbeat_timeout_ms) {
        return refuse(Code::closed, "app heartbeat: outbound beat deadline exceeded (" +
                                        std::to_string(sent_gap) + "ms > " +
                                        std::to_string(config_.heartbeat_timeout_ms) + "ms)");
    }
    if (peer_gap > config_.heartbeat_timeout_ms) {
        return refuse(Code::closed, "app heartbeat: peer beat deadline exceeded (" +
                                        std::to_string(peer_gap) + "ms > " +
                                        std::to_string(config_.heartbeat_timeout_ms) + "ms)");
    }
    return Status{};
}

Status AppHost::say_opening(const Handle& connection) {
    if (phase_ != AppPhase::adopting) {
        return err_status(Code::invalid, std::string("app say_opening: invalid phase ") + app_phase_name(phase_));
    }
    Message msg;
    msg.kind = MessageKind::channel;
    msg.channel = {core::interface::ChannelOp::data, 1, core::interface::kOpeningChannel, {}, {}};
    const Status sent = session_.send(connection, msg);
    if (sent.code == Code::closed) link_closed_ = true;
    return sent;
}

Status AppHost::say_refused(const Handle& connection, const std::string& why) {
    if (phase_ != AppPhase::adopting) {
        return err_status(Code::invalid, std::string("app say_refused: invalid phase ") + app_phase_name(phase_));
    }
    constexpr std::size_t kMost = 4096;     // of a reason: some words, and a path
    Message msg;
    msg.kind = MessageKind::channel;
    msg.channel = {core::interface::ChannelOp::close, 1, core::interface::kOpeningChannel, why.substr(0, kMost), {}};
    return session_.send(connection, msg);
}

Status AppHost::send_heartbeat(const Handle& connection, std::uint64_t round, std::uint64_t now_ms) {
    if (phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
        return err_status(Code::invalid, std::string("app heartbeat: cannot send in phase ") + app_phase_name(phase_));
    }
    if (config_.heartbeat_timeout_ms != 0) {
        const std::uint64_t sent_gap = elapsed_ms(now_ms, last_beat_sent_ms_);
        if (sent_gap > config_.heartbeat_timeout_ms) {
            return refuse(Code::closed, "app heartbeat: outbound beat deadline exceeded");
        }
    }
    Message msg;
    msg.kind = MessageKind::heartbeat;
    msg.heartbeat.side = config_.side;
    msg.heartbeat.round = round;
    Status s = session_.post(connection, std::move(msg));
    if (!s.ok()) return refuse_send(s);
    last_beat_sent_ms_ = std::max(last_beat_sent_ms_, now_ms);
    return check_deadline(now_ms);
}

Status AppHost::validate_channel_outbound(const Channel& ch) const {
    if (ch.id == 0) return err_status(Code::invalid, "app channel: zero channel id");
    if (phase_ == AppPhase::draining) {
        if (ch.op == ChannelOp::open) {
            return err_status(Code::invalid, "app channel: cannot open new channel while draining");
        }
        return Status{};
    }
    // A send before this one found core's end gone: this one finds the same, and is no fault of the sender's.
    if (phase_ == AppPhase::closed && link_closed_) return err_status(Code::closed, "app channel: core's end is closed");
    if (phase_ != AppPhase::ready) {
        return err_status(Code::invalid, std::string("app channel: cannot send in phase ") + app_phase_name(phase_));
    }
    return Status{};
}

Status AppHost::queue_channel(const Channel& ch) {
    if (Status s = validate_channel_outbound(ch); !s.ok()) return s;
    outbound_channels_.push_back(ch);
    return Status{};
}

Status AppHost::send_channel_wire(const Handle& connection, const Channel& ch) {
    Message msg;
    msg.kind = MessageKind::channel;
    msg.channel = ch;
    Status s = session_.post(connection, std::move(msg));
    if (!s.ok()) return refuse_send(s);

    ChannelState& state = channels_[ch.id];
    state.id = ch.id;
    if (!ch.name.empty()) state.name = ch.name;
    if (ch.op == ChannelOp::open) {
        state.open = true;
    } else if (ch.op == ChannelOp::data) {
        state.bytes_sent += ch.payload.size();
    } else if (ch.op == ChannelOp::close) {
        state.open = false;
    }
    return Status{};
}

Status AppHost::send_channel(const Handle& connection, const Channel& ch) {
    if (Status s = validate_channel_outbound(ch); !s.ok()) return s;
    if (!outbound_channels_.empty()) {
        if (Status fs = flush_channels(connection); !fs.ok()) return fs;
    }
    return send_channel_wire(connection, ch);
}

Status AppHost::flush_channels(const Handle& connection) {
    if (phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
        return err_status(Code::invalid, std::string("app flush_channels: invalid phase ") + app_phase_name(phase_));
    }
    while (!outbound_channels_.empty()) {
        Channel next = std::move(outbound_channels_.front());
        outbound_channels_.pop_front();
        if (Status s = send_channel_wire(connection, next); !s.ok()) return s;
    }
    return Status{};
}

Status AppHost::request_process(const Handle& connection, core::interface::ProcessRequest request, Handle attached) {
    if (phase_ != AppPhase::ready) {
        return err_status(Code::invalid, std::string("app process_request: invalid phase ") + app_phase_name(phase_));
    }
    if (config_.side != Side::server) {
        return err_status(Code::invalid, "app process_request: only server side may send process requests");
    }
    Message msg;
    msg.kind = MessageKind::process_request;
    msg.process_request = std::move(request);
    msg.handle = std::move(attached);
    Status s = session_.post(connection, std::move(msg));
    if (!s.ok()) return refuse_send(s);
    return Status{};
}

Status AppHost::submit_surface(const Handle& connection, const core::interface::Surface& surface,
                               Handle surface_handle) {
    if (phase_ != AppPhase::ready) {
        return err_status(Code::invalid, std::string("app submit_surface: invalid phase ") + app_phase_name(phase_));
    }
    if (config_.side != Side::window) {
        return err_status(Code::invalid, "app submit_surface: only window side may submit surfaces");
    }
    if (!surface_handle.valid()) {
        return err_status(Code::invalid, "app submit_surface: valid surface handle required");
    }
    Message msg;
    msg.kind = MessageKind::surface;
    msg.surface = surface;
    msg.handle = std::move(surface_handle);
    Status s = session_.post(connection, std::move(msg));
    if (!s.ok()) return refuse_send(s);
    return Status{};
}

Status AppHost::submit_unchanged(const Handle& connection, std::uint64_t frame_number) {
    if (phase_ != AppPhase::ready) {
        return err_status(Code::invalid, std::string("app submit_unchanged: invalid phase ") + app_phase_name(phase_));
    }
    if (config_.side != Side::window) {
        return err_status(Code::invalid, "app submit_unchanged: only the window side answers ticks");
    }
    if (agreed_minor() < 1) return err_status(Code::invalid, "app submit_unchanged: core speaks interface minor 0");
    Message msg;
    msg.kind = MessageKind::surface;
    msg.surface.frame_number = frame_number;
    msg.surface.unchanged = true;
    if (Status s = session_.post(connection, std::move(msg)); !s.ok()) return refuse_send(s);
    return Status{};
}

Status AppHost::begin_drain() {
    if (phase_ != AppPhase::ready) {
        return err_status(Code::invalid, std::string("app begin_drain: invalid phase ") + app_phase_name(phase_));
    }
    phase_ = AppPhase::draining;
    return Status{};
}

Status AppHost::emit_handover(const Handle& connection, std::uint64_t generation,
                              const std::vector<std::uint8_t>& payload) {
    if (phase_ != AppPhase::draining) {
        return err_status(Code::invalid,
                          std::string("app emit_handover: must enter draining before sending handover (currently ") +
                              app_phase_name(phase_) + ")");
    }
    if (!outbound_channels_.empty()) {
        return err_status(Code::invalid, "app emit_handover: " + std::to_string(outbound_channels_.size()) +
                                             " outbound channel message(s) still unflushed");
    }
    Message msg;
    msg.kind = MessageKind::handover;
    msg.handover.side = config_.side;
    msg.handover.generation = generation;
    msg.handover.payload = payload;
    Status s = session_.send(connection, msg);
    if (!s.ok()) return refuse(s.code, s.what);
    phase_ = AppPhase::handed_over;
    return Status{};
}

Status AppHost::dispatch_message(Message& msg, AppHandler& handler, std::uint64_t now_ms) {
    if (phase_ == AppPhase::refused || phase_ == AppPhase::closed || phase_ == AppPhase::handed_over) {
        return err_status(Code::invalid, std::string("app dispatch: terminal phase ") + app_phase_name(phase_));
    }

    // Structural defense-in-depth guard: rescue chord must never reach any application handler.
    if (msg.kind == MessageKind::input && core::interface::is_rescue_chord(msg.input, config_.limits.rescue)) {
        return refuse(Code::invalid, "app dispatch: rescue chord stripped before handler delivery");
    }

    switch (msg.kind) {
        case MessageKind::handover: {
            if (phase_ != AppPhase::adopting && phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
                return refuse(Code::invalid, "app dispatch: handover received in invalid phase");
            }
            if (Status s = handler.on_handover(msg.handover.generation, msg.handover.payload); !s.ok()) return s;
            handover_adopted_ = true;
            return Status{};
        }
        case MessageKind::process_notice: {
            if (config_.side != Side::server) {
                return refuse(Code::invalid, "app dispatch: process_notice delivered to window side");
            }
            if (phase_ != AppPhase::adopting && phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
                return refuse(Code::invalid, "app dispatch: process_notice received in invalid phase");
            }
            const auto& n = msg.process_notice;
            if (n.op == ProcessNoticeOp::lent && !msg.handle.valid()) {
                return refuse(Code::invalid, "app dispatch: lent process_notice missing handle");
            }
            HeldProcess& hp = held_processes_[n.process_id];
            hp.process_id = n.process_id;
            if (n.os_pid != 0) hp.os_pid = n.os_pid;
            if (n.op == ProcessNoticeOp::lent) {
                hp.held = true;
                hp.exited = false;
                hp.descriptors.insert_or_assign(n.descriptor_slot, std::move(msg.handle));
                if (adopted_lent_ids_.insert(n.process_id).second) {
                    ++held_adopted_;
                }
            } else if (n.op == ProcessNoticeOp::held) {
                hp.held = true;
                if (msg.handle.valid()) {
                    hp.descriptors.insert_or_assign(n.descriptor_slot, std::move(msg.handle));
                }
            } else if (n.op == ProcessNoticeOp::spawned) {
                hp.exited = false;
                if (msg.handle.valid()) {
                    hp.descriptors.insert_or_assign(n.descriptor_slot, std::move(msg.handle));
                }
            } else if (n.op == ProcessNoticeOp::stopped || n.op == ProcessNoticeOp::exited ||
                       n.op == ProcessNoticeOp::failed) {
                hp.exited = true;
                hp.signaled = n.signaled;
                hp.exit_code = n.exit_code;
                hp.descriptors.clear();
            }
            return handler.on_process_notice(n, &hp);
        }
        case MessageKind::heartbeat: {
            if (phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
                return refuse(Code::invalid, "app dispatch: heartbeat received before ready");
            }
            last_peer_beat_ms_ = std::max(last_peer_beat_ms_, now_ms);
            if (Status ds = check_deadline(now_ms); !ds.ok()) return ds;
            return handler.on_heartbeat(msg.heartbeat);
        }
        case MessageKind::channel: {
            if (phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
                return refuse(Code::invalid, "app dispatch: channel message received before ready");
            }
            // The other child's channels, which core passes on under app.pair.*, are the handler's alone: their numbers and
            // names are that child's choice, and nothing is kept of them here.
            if (msg.channel.name.rfind("app.pair.", 0) != 0) {
                ChannelState& state = channels_[msg.channel.id];
                state.id = msg.channel.id;
                if (!msg.channel.name.empty()) state.name = msg.channel.name;
                if (msg.channel.op == ChannelOp::open) state.open = true;
                else if (msg.channel.op == ChannelOp::data) state.bytes_received += msg.channel.payload.size();
                else if (msg.channel.op == ChannelOp::close) state.open = false;
            }
            return handler.on_channel(msg.channel);
        }
        case MessageKind::frame_tick: {
            if (config_.side != Side::window) {
                return refuse(Code::invalid, "app dispatch: frame_tick delivered to server side");
            }
            if (phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
                return refuse(Code::invalid, "app dispatch: frame_tick received before ready");
            }
            return handler.on_frame_tick(msg.frame_tick);
        }
        case MessageKind::input: {
            if (config_.side != Side::window) {
                return refuse(Code::invalid, "app dispatch: input delivered to server side");
            }
            if (phase_ != AppPhase::ready && phase_ != AppPhase::draining) {
                return refuse(Code::invalid, "app dispatch: input received before ready");
            }
            if (msg.input.kind == core::interface::InputKind::paste || msg.input.kind == core::interface::InputKind::drop) {
                return handler.on_clipboard(msg.input, std::move(msg.handle));
            }
            return handler.on_input(msg.input);
        }
        case MessageKind::hello:
        case MessageKind::hello_reply:
        case MessageKind::ready:
        case MessageKind::process_request:
        case MessageKind::surface:
            return refuse(Code::invalid, std::string("app dispatch: unexpected message ") +
                                             core::interface::kind_name(msg.kind));
    }
    return refuse(Code::invalid, "app dispatch: invalid message kind");
}

Status AppHost::recv_once(const Handle& connection, AppHandler& handler, std::uint64_t now_ms) {
    if (Status ds = check_deadline(now_ms); !ds.ok()) return ds;
    // While core has not taken all that was sent to it, both are waited for: what it has room for, and what it says.
    const auto start = std::chrono::steady_clock::now();
    const auto limit = std::chrono::milliseconds(config_.limits.io_timeout_ms);
    while (session_.unsent() != 0 && (limit.count() < 0 || std::chrono::steady_clock::now() - start < limit)) {
        bool got = false;
        if (Status ps = poll_recv_once(connection, handler, got, now_ms); !ps.ok() || got) return ps;
        const auto before = session_.unsent();
        if (before == 0) break;
        core::platform::wait_ready(connection, true, 5);
        if (Status fs = session_.flush(connection); !fs.ok()) return refuse_send(fs);
        // Room for a byte may be too little for what is next (a descriptor, on macOS): never a tight loop.
        if (session_.unsent() == before) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Message msg;
    Status rs = session_.recv(connection, msg);
    if (!rs.ok()) {
        const bool eof = (rs.code == Code::closed && session_.phase() == core::interface::Phase::closed);
        return refuse(rs.code, rs.what, eof);
    }
    return dispatch_message(msg, handler, now_ms);
}

Status AppHost::poll_recv_once(const Handle& connection, AppHandler& handler, bool& got_message, std::uint64_t now_ms) {
    got_message = false;
    if (Status ds = check_deadline(now_ms); !ds.ok()) return ds;
    if (Status fs = session_.flush(connection); !fs.ok()) return refuse_send(fs);
    Message msg;
    bool ready = false;
    Status rs = session_.poll_recv(connection, msg, ready);
    if (!rs.ok()) {
        const bool eof = (rs.code == Code::closed && session_.phase() == core::interface::Phase::closed);
        return refuse(rs.code, rs.what, eof);
    }
    if (!ready) return Status{};
    got_message = true;
    return dispatch_message(msg, handler, now_ms);
}

}  // namespace nexus::app::runtime
