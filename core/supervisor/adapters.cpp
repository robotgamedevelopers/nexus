// Concrete Core Layer 3/4/5/6 adapters for Layer 7 Supervisor.
#include "supervisor/adapters.h"

#include <cstdlib>
#include <cstring>

namespace nexus::core::supervisor {
namespace {

constexpr const char* kSupMetaRow = "__sup_meta__";
constexpr const char* kHeldMetaRow = "__held_meta__";
constexpr const char* kHeldPrefix = "held:";

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu));
}
void put_str(std::vector<std::uint8_t>& out, const std::string& s) {
    put_u32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(s.data()),
               reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}
bool read_u32(const std::vector<std::uint8_t>& b, std::size_t& off, std::uint32_t& out) {
    if (off + 4 > b.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) out |= static_cast<std::uint32_t>(b[off + i]) << (i * 8);
    off += 4;
    return true;
}
bool read_str(const std::vector<std::uint8_t>& b, std::size_t& off, std::string& out) {
    std::uint32_t n = 0;
    if (!read_u32(b, off, n) || off + n > b.size()) return false;
    out.assign(reinterpret_cast<const char*>(b.data() + off), n);
    off += n;
    return true;
}
bool is_held_row(const std::string& id) {
    return id.compare(0, std::strlen(kHeldPrefix), kHeldPrefix) == 0;
}

std::vector<std::uint8_t> encode_strings(const std::string& head, const std::vector<std::string>& items) {
    std::vector<std::uint8_t> out;
    put_str(out, head);
    put_u32(out, static_cast<std::uint32_t>(items.size()));
    for (const std::string& s : items) put_str(out, s);
    return out;
}
bool decode_strings(const std::vector<std::uint8_t>& b, std::string& head, std::vector<std::string>& items) {
    std::size_t off = 0;
    std::uint32_t n = 0;
    if (!read_str(b, off, head) || !read_u32(b, off, n)) return false;
    items.clear();
    for (std::uint32_t i = 0; i < n; ++i) {
        std::string s;
        if (!read_str(b, off, s)) return false;
        items.push_back(std::move(s));
    }
    return off == b.size();
}

}  // namespace

Status CoreRecordStoreAdapter::load(SupervisorRecord& out) {
    out = SupervisorRecord{};
    record::CoreRecord rec;
    Status s = record::load(root_, rec, nullptr, true);
    if (!s.ok()) return s;
    out.last_good = rec.last_good.id;
    out.next_frame_seq = rec.last_good.store_version > 0 ? rec.last_good.store_version : 1;
    out.probation = rec.probation.active ? rec.probation.candidate.id : std::string{};
    out.handover = rec.has_handover ? rec.handover : std::vector<std::uint8_t>{};
    for (const record::ShunEntry& se : rec.shun) out.shun.push_back(ShunEntry{se.id, se.reason, se.at_ms});
    for (const record::HeldProcess& hp : rec.held_processes) {
        if (hp.id == kSupMetaRow) {
            out.rescue_build = hp.tag;
            if (hp.generation > 0) out.next_frame_seq = hp.generation;
            decode_strings(hp.metadata, out.rescue_reason, out.held_ids);
        }
    }
    return Status{};
}

Status CoreRecordStoreAdapter::save(const SupervisorRecord& sr) {
    return record::update(root_, [&](record::CoreRecord& rec) -> Status {
        rec.last_good.id = sr.last_good;
        rec.last_good.store_version = sr.next_frame_seq;
        rec.shun.clear();
        for (const ShunEntry& se : sr.shun) {
            if (!se.id.empty() && se.id != sr.last_good) rec.shun.push_back(record::ShunEntry{se.id, se.reason, se.at_ms, 1});
        }
        if (!sr.probation.empty() && sr.probation != sr.last_good) {
            rec.probation = {true, record::BuildInfo{sr.probation, "", 0, 0, 0, 0}, 0, 0, sr.last_good};
        } else {
            rec.probation = record::Probation{};
        }
        rec.has_handover = !sr.handover.empty();
        rec.handover = sr.handover;
        record::HeldProcess meta{kSupMetaRow, "sup", sr.rescue_build, 0, 0, sr.next_frame_seq,
                                 encode_strings(sr.rescue_reason, sr.held_ids)};
        return record::upsert_held(rec, meta);
    });
}

Status CoreHeldTableAdapter::load(held::HeldSnapshot& out) {
    out = held::HeldSnapshot{};
    record::CoreRecord rec;
    Status s = record::load(root_, rec, nullptr, true);
    if (!s.ok()) return s;
    for (const record::HeldProcess& hp : rec.held_processes) {
        if (hp.id == kHeldMetaRow) {
            if (hp.start_token > 0) out.next_id = hp.start_token;
            out.last_core_epoch = hp.generation;
        } else if (is_held_row(hp.id)) {
            held::HeldRecord hr{std::strtoull(hp.id.c_str() + std::strlen(kHeldPrefix), nullptr, 10),
                                hp.start_token, hp.tag, static_cast<std::int64_t>(hp.pid), hp.kind, {},
                                static_cast<held::State>(hp.generation), false, {}};
            std::string dummy;
            std::vector<std::string> parts;
            if (decode_strings(hp.metadata, dummy, parts) && parts.size() >= 3) {
                hr.has_exit_status = (parts[0] == "1");
                hr.exit_status.signaled = (parts[1] == "1");
                hr.exit_status.code = std::atoi(parts[2].c_str());
                hr.argv.assign(parts.begin() + 3, parts.end());
            }
            out.records.push_back(std::move(hr));
        }
    }
    return Status{};
}

Status CoreHeldTableAdapter::save_meta(held::HeldId next_id, held::Epoch core_epoch) {
    return record::update(root_, [&](record::CoreRecord& rec) -> Status {
        return record::upsert_held(rec, {kHeldMetaRow, "meta", "", 0, next_id, core_epoch, {}});
    });
}

Status CoreHeldTableAdapter::upsert(const held::HeldRecord& hr) {
    return record::update(root_, [&](record::CoreRecord& rec) -> Status {
        std::vector<std::string> parts{hr.has_exit_status ? "1" : "0", hr.exit_status.signaled ? "1" : "0",
                                       std::to_string(hr.exit_status.code)};
        parts.insert(parts.end(), hr.argv.begin(), hr.argv.end());
        record::HeldProcess hp{kHeldPrefix + std::to_string(hr.id), hr.kind, hr.token,
                               static_cast<std::uint64_t>(hr.pid), hr.core_epoch,
                               static_cast<std::uint64_t>(hr.state), encode_strings("", parts)};
        return record::upsert_held(rec, hp);
    });
}

Status CoreHeldTableAdapter::remove(held::HeldId id) {
    return record::update(root_, [&](record::CoreRecord& rec) -> Status {
        Status rs = record::remove_held(rec, kHeldPrefix + std::to_string(id));
        return rs.code == Code::not_found ? Status{} : rs;
    });
}

std::vector<std::string> CoreHeldHostAdapter::list_held() const {
    std::vector<std::string> ids;
    for (const held::HeldInfo& h : mgr_.list()) {
        if (h.record.state == held::State::running) ids.push_back(kHeldPrefix + std::to_string(h.record.id));
    }
    return ids;
}

Status CoreHeldHostAdapter::lend_to(PairId pair) {
    lent_handles_[pair].clear();
    const std::vector<held::HeldInfo> live = mgr_.list();
    bool any = false;
    for (const held::HeldInfo& h : live) {
        if ((h.record.state == held::State::running || h.record.state == held::State::exited) && !h.channels.empty()) any = true;
    }
    if (!any) return Status{};
    held::Epoch ep = 0;
    Status s = mgr_.begin_app(ep);
    if (!s.ok()) return s;
    platform::Handle send_end, recv_end;
    if (!(s = platform::local_pair(send_end, recv_end)).ok()) return s;
    for (const held::HeldInfo& h : live) {
        if ((h.record.state != held::State::running && h.record.state != held::State::exited) || h.channels.empty()) continue;
        held::LendResult lr;
        if (!(s = mgr_.lend(h.record.id, send_end, lr)).ok()) return s;
        for (std::size_t i = 0; i < lr.handles_sent; ++i) {
            platform::Handle dup_h;
            if (!(s = platform::recv_handle(recv_end, dup_h)).ok()) return s;
            lent_handles_[pair].push_back(std::move(dup_h));
        }
    }
    return Status{};
}

Status CoreHeldHostAdapter::activate(PairId pair) {
    if (lent_handles_.count(pair) == 0) {
        Status s = lend_to(pair);
        if (!s.ok()) return s;
    }
    active_pair_ = pair;
    return Status{};
}

void CoreHeldHostAdapter::revoke(PairId pair) {
    lent_handles_.erase(pair);
    if (active_pair_ == pair) active_pair_ = 0;
}

const std::vector<platform::Handle>* CoreHeldHostAdapter::pair_handles(PairId pair) const {
    auto it = lent_handles_.find(pair);
    return it == lent_handles_.end() ? nullptr : &it->second;
}

Status InterfaceAppPeer::start_pair(PairId pair, const std::string& build_id, const std::string& app_dir,
                                    const std::vector<std::uint8_t>& handover) {
    platform::Handle srv_core, srv_app, win_core, win_app;
    Status s = platform::local_pair(srv_core, srv_app);
    if (!s.ok() || !(s = platform::local_pair(win_core, win_app)).ok()) return s;
    PairState ps;
    ps.server.conn = std::move(srv_core);
    ps.server.session = interface::Session(interface::Role::core, limits_);
    ps.window.conn = std::move(win_core);
    ps.window.session = interface::Session(interface::Role::core, limits_);
    pairs_.emplace(pair, std::move(ps));
    if (launcher_ && !(s = launcher_(pair, build_id, app_dir, handover, std::move(srv_app), std::move(win_app))).ok()) {
        pairs_.erase(pair);
        return s;
    }
    return Status{};
}

Status InterfaceAppPeer::stop_pair(PairId pair) {
    if (stopper_) stopper_(pair);
    pairs_.erase(pair);
    return Status{};
}

Status InterfaceAppPeer::request_handover(PairId pair, std::vector<std::uint8_t>& out) {
    out.clear();
    return handover_fn_ ? handover_fn_(pair, out) : Status{Code::not_found, 0, "no handover handler"};
}

Status InterfaceAppPeer::send_handover_prompt(PairId pair) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) return Status{Code::not_found, 0, "pair not found"};
    interface::Message msg;
    msg.kind = interface::MessageKind::handover;
    msg.handover.side = interface::Side::server;
    return it->second.server.session.send(it->second.server.conn, msg);
}

void InterfaceAppPeer::send_frame_tick(PairId pair, std::uint64_t frame_seq) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end() || it->second.window.session.phase() != interface::Phase::ready) return;
    interface::Message msg;
    msg.kind = interface::MessageKind::frame_tick;
    msg.frame_tick = {frame_seq, 1280, 720, 1280.0f, 720.0f, 1.0f};
    (void)it->second.window.session.send(it->second.window.conn, msg);
}

void InterfaceAppPeer::switch_presentation(PairId active_pair, std::uint64_t surface_handle, std::uint64_t) {
    presented_pair_ = active_pair;
    presented_surface_ = surface_handle;
    ++switch_count_;
}

void InterfaceAppPeer::set_idle(PairId pair, bool idle) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) return;
    it->second.idle = idle;
    const std::string tag = idle ? "idle" : "active";
    std::vector<std::uint8_t> bytes(tag.begin(), tag.end());
    (void)send_channel_data(pair, AppRole::server, "core.state", bytes);
    (void)send_channel_data(pair, AppRole::window, "core.state", bytes);
}

Status InterfaceAppPeer::send_channel_data(PairId pair, AppRole role, const std::string& name,
                                           const std::vector<std::uint8_t>& data) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) return Status{Code::not_found, 0, "pair not found"};
    RoleLink& rl = (role == AppRole::server) ? it->second.server : it->second.window;
    if (rl.session.phase() != interface::Phase::accepted && rl.session.phase() != interface::Phase::ready) {
        return Status{Code::invalid, 0, "session not accepted"};
    }
    interface::Message msg;
    msg.kind = interface::MessageKind::channel;
    msg.channel = {interface::ChannelOp::data, 0, name, {}, data};
    return rl.session.send(rl.conn, msg);
}

Status InterfaceAppPeer::send_input(PairId pair, const interface::Input& input) {
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) return Status{Code::not_found, 0, "pair not found"};
    interface::Message msg;
    msg.kind = interface::MessageKind::input;
    msg.input = input;
    return it->second.window.session.send(it->second.window.conn, msg);
}

Status InterfaceAppPeer::step_receive(PairId pair, AppRole role, AppEvent& out_ev) {
    out_ev = AppEvent{};
    auto it = pairs_.find(pair);
    if (it == pairs_.end()) return Status{Code::not_found, 0, "pair not found"};
    RoleLink& rl = (role == AppRole::server) ? it->second.server : it->second.window;
    if (!rl.hello_done) {
        interface::Hello hello;
        Status s = rl.session.accept_hello(rl.conn, hello);
        rl.hello_done = true;
        out_ev = AppEvent{pair, role, s.ok() ? AppEvent::Kind::hello : AppEvent::Kind::exited,
                          {hello.major, hello.minor}, 0, 0, {}, {}, s.what};
        return s;
    }
    interface::Message msg;
    Status s = rl.session.recv(rl.conn, msg);
    if (!s.ok()) {
        out_ev = AppEvent{pair, role, AppEvent::Kind::exited, {}, 0, 0, {}, {}, s.what};
        return s;
    }
    out_ev.pair = pair;
    out_ev.role = role;
    switch (msg.kind) {
        case interface::MessageKind::ready:
            out_ev.kind = AppEvent::Kind::ready;
            out_ev.detail = std::move(msg.ready.detail);
            break;
        case interface::MessageKind::heartbeat:
            out_ev.kind = AppEvent::Kind::heartbeat;
            out_ev.frame_number = msg.heartbeat.round;
            break;
        case interface::MessageKind::surface:
            out_ev.kind = AppEvent::Kind::surface_frame;
            out_ev.frame_number = msg.surface.frame_number;
            out_ev.surface_handle = msg.surface.frame_number;
            break;
        case interface::MessageKind::handover:
            out_ev.kind = AppEvent::Kind::handover;
            out_ev.bytes = std::move(msg.handover.payload);
            break;
        case interface::MessageKind::channel:
            if (msg.channel.name == "core.self_check") {
                const std::string val(msg.channel.payload.begin(), msg.channel.payload.end());
                out_ev.kind = (val == "ok") ? AppEvent::Kind::self_check_passed : AppEvent::Kind::self_check_failed;
                out_ev.detail = std::move(msg.channel.reason);
            } else {
                out_ev.kind = AppEvent::Kind::heartbeat;
                out_ev.bytes = std::move(msg.channel.payload);
                out_ev.detail = std::move(msg.channel.name);
            }
            break;
        default:
            out_ev.kind = AppEvent::Kind::heartbeat;
            break;
    }
    return Status{};
}

void InterfaceAppPeer::enqueue_events(std::vector<AppEvent>& events) {
    for (AppEvent& ev : events) events_.push_back(std::move(ev));
    events.clear();
}

void InterfaceAppPeer::poll_events(std::vector<AppEvent>& out) {
    for (AppEvent& ev : events_) out.push_back(std::move(ev));
    events_.clear();
}

link::Status LinkChannelBridge::forward_to_app(link::ChannelId id, InterfaceAppPeer& peer, PairId pair,
                                               const std::string& ch_name) {
    std::string text;
    link::Status s = session_.read_channel_string(id, 65536, text);
    if (!s.ok() || text.empty()) return s;
    Status ps = peer.send_channel_data(pair, AppRole::server, ch_name, {text.begin(), text.end()});
    return ps.ok() ? link::Status{} : link::Status{link::Code::protocol, ps.os_error, ps.what};
}

}  // namespace nexus::core::supervisor
