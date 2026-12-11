// Deterministic seeded walk driving real AppHost + AppModule checks over local_pair sockets and emitting
// AppRuntimeTraceData.tla for TLC trace checking against AppRuntime.tla.
#include "app/runtime/runtime.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"
#include "tests/walk.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using nexus::app::runtime::AppHandler;
using nexus::app::runtime::AppHost;
using nexus::app::runtime::AppManifest;
using nexus::app::runtime::AppPhase;
using nexus::app::runtime::HostConfig;
using nexus::app::runtime::app_phase_name;
using nexus::app::runtime::check_swap_compatibility;
using nexus::core::interface::Channel;
using nexus::core::interface::ChannelOp;
using nexus::core::interface::Input;
using nexus::core::interface::InputKind;
using nexus::core::interface::Message;
using nexus::core::interface::MessageKind;
using nexus::core::interface::ProcessNoticeOp;
using nexus::core::interface::Role;
using nexus::core::interface::Side;
using nexus::core::platform::Handle;
using nexus::core::platform::Status;
using nexus::core::platform::local_pair;

struct WalkHandler final : public AppHandler {
    int rescue_hits = 0;
    Status on_input(const Input& in) override {
        if (nexus::core::interface::is_rescue_chord(in)) ++rescue_hits;
        return Status{};
    }
};

struct Episode {
    Side side = Side::server;
    bool require_handover = false;
    std::uint32_t expected_held = 0;
    std::uint64_t beat_timeout = 100;
    std::uint64_t now_ms = 0;
    bool conn_open = false;
    Handle core_conn;
    Handle app_conn;
    std::unique_ptr<nexus::core::interface::Session> core_sess;
    std::unique_ptr<AppHost> host;
    WalkHandler handler;
    AppManifest baseline;
    std::string phase_override;

    void reset(bool req_ho, std::uint32_t exp_held, std::uint64_t bt, Side s) {
        side = s;
        require_handover = req_ho;
        expected_held = exp_held;
        beat_timeout = bt;
        now_ms = 0;
        phase_override.clear();
        core_conn.reset();
        app_conn.reset();
        conn_open = local_pair(core_conn, app_conn).ok();
        core_sess = std::make_unique<nexus::core::interface::Session>(Role::core);

        HostConfig cfg;
        cfg.side = s;
        cfg.require_handover = req_ho;
        cfg.expected_held = exp_held;
        cfg.heartbeat_timeout_ms = bt;
        cfg.initial_now_ms = 0;
        cfg.manifest.app_version = "1.0.17";
        cfg.manifest.core_major = nexus::core::interface::kInterfaceMajor;
        cfg.manifest.core_min_minor = 0;
        cfg.manifest.core_minor = nexus::core::interface::kInterfaceMinor;
        cfg.manifest.schema_build = nexus::core::interface::schema_build();
        cfg.manifest.record_versions_read = {1u};
        cfg.manifest.record_versions_written = {1u};
        cfg.manifest.record_write = 1u;
        baseline = cfg.manifest;
        host = std::make_unique<AppHost>(cfg);
    }

    std::string current_phase() const {
        return phase_override.empty() ? std::string(app_phase_name(host->phase())) : phase_override;
    }
};

std::string rec(const char* op, const std::string& phase, bool req_ho, std::uint32_t exp_held,
                std::uint64_t bt, bool maj_ok, bool min_ok, bool rb_ok, std::uint64_t now_ms,
                bool rescue, bool ho_adopted, std::uint32_t held_adopted, std::size_t pending_out,
                bool rescue_delivered, std::uint64_t last_beat_sent_ms, std::uint64_t last_peer_beat_ms) {
    std::ostringstream o;
    o << "[op |-> \"" << op << "\", phase |-> \"" << phase << "\""
      << ", requireHandover |-> " << walk::boolean(req_ho)
      << ", expectedHeld |-> " << exp_held
      << ", beatTimeout |-> " << bt
      << ", majOk |-> " << walk::boolean(maj_ok)
      << ", minOk |-> " << walk::boolean(min_ok)
      << ", rollbackOk |-> " << walk::boolean(rb_ok)
      << ", nowMs |-> " << now_ms
      << ", rescue |-> " << walk::boolean(rescue)
      << ", handoverAdopted |-> " << walk::boolean(ho_adopted)
      << ", heldAdopted |-> " << held_adopted
      << ", pendingOutbound |-> " << pending_out
      << ", rescueDelivered |-> " << walk::boolean(rescue_delivered)
      << ", lastBeatSentMs |-> " << last_beat_sent_ms
      << ", lastPeerBeatMs |-> " << last_peer_beat_ms << "]";
    return o.str();
}

std::string snapshot(const char* op, const Episode& ep, bool maj_ok = true, bool min_ok = true,
                     bool rb_ok = true, bool rescue = false) {
    return rec(op, ep.current_phase(), ep.require_handover, ep.expected_held, ep.beat_timeout,
               maj_ok, min_ok, rb_ok, ep.now_ms, rescue, ep.host->handover_adopted(),
               ep.host->held_adopted(), ep.host->pending_outbound_count(), ep.handler.rescue_hits > 0,
               ep.host->last_beat_sent_ms(), ep.host->last_peer_beat_ms());
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;

    walk::Random rng(args.seed);
    std::vector<std::string> records;
    Episode ep;
    ep.reset(false, 0, 100, Side::server);
    records.push_back(snapshot("init", ep));

    auto do_reset = [&]() {
        const bool req_ho = rng.below(2) == 1;
        const std::uint32_t exp_held = req_ho ? static_cast<std::uint32_t>(rng.below(2)) : 0u;
        const std::uint64_t bt = rng.below(4) == 0 ? 0 : 100;
        const Side s = (exp_held == 0 && rng.below(2) == 1) ? Side::window : Side::server;
        ep.reset(req_ho, exp_held, bt, s);
        records.push_back(snapshot("reset", ep));
    };

    if (args.faulty == "earlyready") {
        ep.reset(true, 1, 100, Side::server);
        records.push_back(snapshot("reset", ep));
        if (!ep.conn_open) return 1;
        nexus::core::interface::Hello peer_hello;
        Status cs;
        std::thread ct([&]() { cs = ep.core_sess->accept_hello(ep.core_conn, peer_hello); });
        Status hs = ep.host->handshake(ep.app_conn, ep.now_ms);
        ct.join();
        if (!cs.ok() || !hs.ok()) return 1;
        records.push_back(snapshot("handshake", ep));
        // Fault injection: pretend mark_ready succeeded before handover adoption!
        records.push_back(rec("mark_ready", "ready", ep.require_handover, ep.expected_held, ep.beat_timeout,
                              true, true, true, ep.now_ms, false, ep.host->handover_adopted(),
                              ep.host->held_adopted(), ep.host->pending_outbound_count(), false,
                              ep.now_ms, ep.now_ms));
    }

    do_reset();

    while (records.size() <= static_cast<std::size_t>(args.steps) + 2) {
        if (!ep.conn_open) return 1;
        const AppPhase ph = ep.host->phase();

        if (ph == AppPhase::refused || ph == AppPhase::closed || ph == AppPhase::handed_over ||
            ep.now_ms > 50000 || !ep.phase_override.empty()) {
            do_reset();
            continue;
        }

        if (ph == AppPhase::awaiting_hello) {
            const unsigned pick = rng.below(8);
            bool maj_ok = pick != 0;
            bool min_ok = pick != 1;
            bool rb_ok = pick != 2;

            AppManifest cand = ep.baseline;
            if (!maj_ok) cand.core_major = 99;
            if (!min_ok) { cand.core_min_minor = 99; cand.core_minor = 99; }
            if (!rb_ok) { cand.record_versions_written = {2u}; cand.record_write = 2u; }

            Status compat = check_swap_compatibility(ep.baseline, cand, true);
            if (!rb_ok) {
                if (compat.ok()) return 1;
                ep.phase_override = "refused";
                records.push_back(snapshot("handshake", ep, maj_ok, min_ok, rb_ok));
                continue;
            }
            if (!maj_ok || !min_ok) {
                HostConfig bad_cfg = ep.host->config();
                bad_cfg.manifest = cand;
                ep.host = std::make_unique<AppHost>(bad_cfg);
                Status hs = ep.host->handshake(ep.app_conn, ep.now_ms);
                if (hs.ok()) return 1;
                records.push_back(snapshot("handshake", ep, maj_ok, min_ok, rb_ok));
                continue;
            }

            nexus::core::interface::Hello peer_hello;
            Status cs;
            std::thread ct([&]() { cs = ep.core_sess->accept_hello(ep.core_conn, peer_hello); });
            Status hs = ep.host->handshake(ep.app_conn, ep.now_ms);
            ct.join();
            if (!cs.ok() || !hs.ok()) return 1;
            records.push_back(snapshot("handshake", ep, true, true, true));
            continue;
        }

        if (ph == AppPhase::adopting) {
            const unsigned pick = rng.below(5);
            if (pick == 0 || (pick == 4 && ep.host->can_mark_ready())) {
                Status rs = ep.host->mark_ready(ep.app_conn, "walk", ep.now_ms);
                if (rs.ok()) {
                    Message wire_msg;
                    if (!ep.core_sess->recv(ep.core_conn, wire_msg).ok() || wire_msg.kind != MessageKind::ready) return 1;
                }
                records.push_back(snapshot("mark_ready", ep));
            } else if ((pick == 1 || pick == 2) && !ep.host->handover_adopted()) {
                Message m;
                m.kind = MessageKind::handover;
                m.handover.side = ep.side;
                m.handover.generation = 1;
                m.handover.payload = {'h', 'o'};
                if (!ep.core_sess->send(ep.core_conn, m).ok()) return 1;
                if (!ep.host->recv_once(ep.app_conn, ep.handler, ep.now_ms).ok()) return 1;
                records.push_back(snapshot("adopt_handover", ep));
            } else if (ep.side == Side::server && ep.host->held_adopted() < ep.expected_held + 1) {
                Handle ha, hb;
                if (!local_pair(ha, hb).ok()) return 1;
                Message m;
                m.kind = MessageKind::process_notice;
                m.process_notice.op = ProcessNoticeOp::lent;
                m.process_notice.process_id = ep.host->held_adopted() + 1;
                m.handle = std::move(hb);
                if (!ep.core_sess->send(ep.core_conn, m).ok()) return 1;
                if (!ep.host->recv_once(ep.app_conn, ep.handler, ep.now_ms).ok()) return 1;
                records.push_back(snapshot("adopt_lent", ep));
            } else {
                Status rs = ep.host->mark_ready(ep.app_conn, "walk", ep.now_ms);
                if (rs.ok()) {
                    Message wire_msg;
                    if (!ep.core_sess->recv(ep.core_conn, wire_msg).ok()) return 1;
                }
                records.push_back(snapshot("mark_ready", ep));
            }
            continue;
        }

        if (ph == AppPhase::ready) {
            const unsigned pick = rng.below(10);
            if (pick <= 1 && ep.host->pending_outbound_count() < 16) {
                Channel ch;
                ch.op = ChannelOp::data;
                ch.id = 1;
                ch.name = "walk";
                ch.payload = {'d'};
                if (!ep.host->queue_channel(ch).ok()) return 1;
                records.push_back(snapshot("queue_ch", ep));
            } else if (pick == 2 && ep.host->pending_outbound_count() > 0) {
                const std::size_t n = ep.host->pending_outbound_count();
                if (!ep.host->flush_channels(ep.app_conn).ok()) return 1;
                for (std::size_t k = 0; k < n; ++k) {
                    Message wire_msg;
                    if (!ep.core_sess->recv(ep.core_conn, wire_msg).ok()) return 1;
                    records.push_back(rec("flush_one", ep.current_phase(), ep.require_handover, ep.expected_held,
                                          ep.beat_timeout, true, true, true, ep.now_ms, false,
                                          ep.host->handover_adopted(), ep.host->held_adopted(),
                                          n - k - 1, ep.handler.rescue_hits > 0,
                                          ep.host->last_beat_sent_ms(), ep.host->last_peer_beat_ms()));
                }
            } else if (pick == 3) {
                if (!ep.host->begin_drain().ok()) return 1;
                records.push_back(snapshot("begin_drain", ep));
            } else if (pick == 4) {
                const std::uint64_t dt = (rng.below(5) == 0 && ep.beat_timeout > 0) ? ep.beat_timeout + 10 : 20;
                ep.now_ms += dt;
                (void)ep.host->check_deadline(ep.now_ms);
                records.push_back(snapshot("tick_clock", ep));
            } else if (pick == 5) {
                Status bs = ep.host->send_heartbeat(ep.app_conn, 1, ep.now_ms);
                if (bs.ok()) {
                    Message wire_msg;
                    if (!ep.core_sess->recv(ep.core_conn, wire_msg).ok()) return 1;
                }
                records.push_back(snapshot("send_beat", ep));
            } else if (pick == 6) {
                Message m;
                m.kind = MessageKind::heartbeat;
                m.heartbeat.side = ep.side;
                m.heartbeat.round = 2;
                if (!ep.core_sess->send(ep.core_conn, m).ok()) return 1;
                (void)ep.host->recv_once(ep.app_conn, ep.handler, ep.now_ms);
                records.push_back(snapshot("recv_beat", ep));
            } else if (pick == 7 && ep.side == Side::window) {
                const bool send_rescue = rng.below(3) == 0;
                Message m;
                m.kind = MessageKind::input;
                m.input.kind = InputKind::key_down;
                if (send_rescue) {
                    const auto r = ep.host->config().limits.rescue;
                    m.input.modifiers = r.modifiers;
                    m.input.key_code = r.key_code;
                    m.input.key_sym = r.key_sym;
                } else {
                    m.input.key_code = 0x10;
                    m.input.key_sym = 'a';
                }
                Status ds = ep.host->dispatch_message(m, ep.handler, ep.now_ms);
                if (send_rescue && ds.ok()) return 1;
                records.push_back(snapshot("recv_input", ep, true, true, true, send_rescue));
            } else {
                // Keep stepping heartbeats or enter drain.
                Status bs = ep.host->send_heartbeat(ep.app_conn, 3, ep.now_ms);
                if (bs.ok()) {
                    Message wire_msg;
                    if (!ep.core_sess->recv(ep.core_conn, wire_msg).ok()) return 1;
                }
                records.push_back(snapshot("send_beat", ep));
            }
            continue;
        }

        if (ph == AppPhase::draining) {
            if (ep.host->pending_outbound_count() > 0 && rng.below(4) != 0) {
                const std::size_t n = ep.host->pending_outbound_count();
                if (!ep.host->flush_channels(ep.app_conn).ok()) return 1;
                for (std::size_t k = 0; k < n; ++k) {
                    Message wire_msg;
                    if (!ep.core_sess->recv(ep.core_conn, wire_msg).ok()) return 1;
                    records.push_back(rec("flush_one", ep.current_phase(), ep.require_handover, ep.expected_held,
                                          ep.beat_timeout, true, true, true, ep.now_ms, false,
                                          ep.host->handover_adopted(), ep.host->held_adopted(),
                                          n - k - 1, ep.handler.rescue_hits > 0,
                                          ep.host->last_beat_sent_ms(), ep.host->last_peer_beat_ms()));
                }
            } else {
                Status es = ep.host->emit_handover(ep.app_conn, 9, {'e', 'n', 'd'});
                if (es.ok()) {
                    Message wire_msg;
                    if (!ep.core_sess->recv(ep.core_conn, wire_msg).ok() || wire_msg.kind != MessageKind::handover) {
                        return 1;
                    }
                }
                records.push_back(snapshot("emit_handover", ep));
            }
        }
    }

    if (!walk::write(args.out, args.faulty.empty() ? "AppRuntimeTraceData" : "AppRuntimeTraceData", records, "")) {
        return 1;
    }
    return 0;
}
