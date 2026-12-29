#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>

#include "link/link.h"

namespace nexus::core::link {
namespace {

constexpr std::size_t kMaxRxPacketsPerTick = 256, kMaxOooChunks = 256, kMaxChannelNameBytes = 256, kMaxRetiredChannels = 512;
constexpr std::uint64_t kDirBit = std::uint64_t{1} << 63, kSeqMask = kDirBit - 1, kMaxSafeSeq = std::uint64_t{1} << 62;
std::uint64_t role_dir_bit(Role r) noexcept { return r == Role::client ? 0ULL : kDirBit; }
std::uint64_t peer_dir_bit(Role r) noexcept { return r == Role::client ? kDirBit : 0ULL; }
std::size_t buf_rem(const std::vector<std::uint8_t>& v, std::size_t head) noexcept { return v.size() - head; }
void compact_buf(std::vector<std::uint8_t>& v, std::size_t& head) {
    std::size_t rem = v.size() - head;
    if (head > 0) { if (rem > 0) std::memmove(v.data(), v.data() + head, rem); v.resize(rem); head = 0; }
}

}  // namespace

std::int64_t Session::monotonic_now_ms() {
    const std::int64_t raw = clock_.now_ms();
    if (!has_clock_ms_ || raw > last_clock_ms_) { last_clock_ms_ = raw; has_clock_ms_ = true; }
    return last_clock_ms_;
}

Status MemoryEpochStore::next_epoch(std::uint64_t& out) {
    out = ++next_;
    return Status{};
}

Status MemoryEpochStore::raise_peer_floor(std::uint64_t epoch) {
    floor_ = std::max(floor_, epoch);
    return Status{};
}

namespace {

bool parse_epoch_record(const std::string& text, std::uint64_t expected, std::uint64_t& next, std::uint64_t& floor) {
    // "nexus-link-epochs 1 <check, 16 hex> <next> <floor>\n", parsed by hand (MSVC's CRT deprecates sscanf).
    std::uint64_t check = 0;
    const std::string head = "nexus-link-epochs 1 ";
    const bool parsed = text.size() > head.size() && text.compare(0, head.size(), head) == 0 && text.back() == '\n';
    std::size_t at = head.size();
    auto number = [&](std::uint64_t& v, unsigned base, char end) {
        const std::size_t from = at;
        for (; at < text.size() && text[at] != end; ++at) {
            const char c = text[at];
            const int d = (c >= '0' && c <= '9') ? c - '0' : (base == 16 && c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
            if (d < 0 || v > (~std::uint64_t{0} - static_cast<unsigned>(d)) / base) return false;
            v = v * base + static_cast<unsigned>(d);
        }
        return at > from && at < text.size() && at - from <= 20 && text[at++] == end;
    };
    return parsed && number(check, 16, ' ') && at == head.size() + 17 && number(next, 10, ' ') &&
           number(floor, 10, '\n') && at == text.size() && check == expected;
}

}  // namespace

Status FileEpochStore::open(const std::string& path, const std::vector<std::uint8_t>& key, bool key_is_new, FileEpochStore& out) {
    out = FileEpochStore{};
    crypto::AesBlockCipher aes;
    std::uint8_t zero[crypto::kAesBlockSize] = {}, block[crypto::kAesBlockSize] = {};
    if (key.size() != kAes256KeyBytes || !aes.init(key.data(), key.size()).ok() || !aes.encrypt_block(zero, block).ok()) {
        return Status{Code::invalid, 0, "epoch store " + path + ": the key is not a 256-bit key"};
    }
    for (int i = 0; i < 8; ++i) out.check_ = (out.check_ << 8) | block[i];
    // Never reset under a key that may have been used: the file may be missing only if the key is new.
    auto refuse = [&](const char* why) {
        out.path_.clear();
        return Status{Code::protocol, 0, "epoch store " + path + why + "; the store is never reset (that could send "
            "a nonce twice): move both records aside only together with the link key, for a new one"};
    };
    std::string primary, highwater;
    const auto first = platform::read_file(path, 256, primary);
    const auto second = platform::read_file(path + ".highwater", 256, highwater);
    const bool missing = first.code == platform::Code::not_found;
    const bool single = second.code == platform::Code::not_found;
    if (!first.ok() && !missing) return Status{Code::os, first.os_error, first.what};
    if (!second.ok() && !single) return Status{Code::os, second.os_error, second.what};
    if (missing) {
        if (key_is_new && !single) return refuse(" is missing but a high-water record remains");
        out.path_ = path;
        return key_is_new ? out.save(0, 0) : refuse(" is missing but its link key is not new");
    }

    std::uint64_t next = 0, floor = 0, other_next = 0, other_floor = 0;
    if (!parse_epoch_record(primary, out.check_, next, floor)) return refuse(" is malformed or belongs to another link key");
    if (!single && !parse_epoch_record(highwater, out.check_, other_next, other_floor))
        return refuse(".highwater is malformed or belongs to another link key");

    // A single primary is also the legacy v1 layout. Repair either stale copy before use.
    // Restoring both files together is outside the protection of this local pair.
    out.path_ = path;
    out.next_ = std::max(next, other_next);
    out.floor_ = std::max(floor, other_floor);
    if (single || primary != highwater) return out.save(out.next_, out.floor_);
    return Status{};
}

Status FileEpochStore::save(std::uint64_t next, std::uint64_t floor) {
    if (path_.empty()) return Status{Code::closed, 0, "epoch store needs to be reopened"};
    char line[96];
    const int n = std::snprintf(line, sizeof line, "nexus-link-epochs 1 %016llx %llu %llu\n", static_cast<unsigned long long>(check_),
                                static_cast<unsigned long long>(next), static_cast<unsigned long long>(floor));
    // Primary first so an interrupted initial save leaves an upgradeable v1 file.
    // Neither counter may be used until both durable writes have succeeded.
    auto ws = platform::durable_replace(path_, line, static_cast<std::size_t>(n));
    if (ws.ok()) ws = platform::durable_replace(path_ + ".highwater", line, static_cast<std::size_t>(n));
    if (ws.ok()) return Status{};
    path_.clear();  // A rename may have landed. Reconcile on reopen before any more writes.
    return Status{Code::os, ws.os_error, ws.what};
}

Status FileEpochStore::next_epoch(std::uint64_t& out) {
    if (next_ == std::numeric_limits<std::uint64_t>::max())
        return Status{Code::nonce_exhausted, 0, "epoch store counter exhausted"};
    if (Status s = save(next_ + 1, floor_); !s.ok()) return s;
    out = ++next_;
    return Status{};
}

Status FileEpochStore::raise_peer_floor(std::uint64_t epoch) {
    if (path_.empty()) return Status{Code::closed, 0, "epoch store needs to be reopened"};
    if (epoch <= floor_) return Status{};
    if (Status s = save(next_, epoch); !s.ok()) return s;
    floor_ = epoch;
    return Status{};
}

// A new epoch for this sender: from the store, durable before use, and always above every one it had before.
Status Session::mint_epoch() {
#ifdef NEXUS_CORE_FAULT_NO_EPOCH  // planted only in core_link_epoch_walk_mut_noepoch: the old code, which kept no epoch,
    return Status{};             // so every run started its sequence at 0 and counted on, through the epoch bits
#endif
    std::uint64_t epoch = 0;
    if (Status s = opts_.epochs->next_epoch(epoch); !s.ok()) return s;
    if (epoch == 0 || epoch > (kMaxSafeSeq >> counter_bits_) - 1) {
        return Status{Code::nonce_exhausted, 0, "link epochs used up under this key: the link needs a new key"};
    }
    tx_seq_ = epoch << counter_bits_;
    return Status{};
}

// The peer is a new incarnation: it knows none of this session's channels or states, and its floor may cover this
// side's epoch, so every channel ends (its users open again), the states start over and this side takes a new epoch.
void Session::peer_restarted() {
    ++peer_restarts_;
    notify(Step::peer_restart, rx_highest_seq_, 0, peer_restarts_, peer_, 0);
    for (const auto& kv : channels_) notify(Step::close, rx_highest_seq_, kv.first, 0, peer_, 0);
    channels_.clear();
    retired_.clear();  // the new peer numbers its channels from the start again
    tx_rr_cursor_ = 0;
    ctl_rr_cursor_ = 0;
    rx_state_num_ = 0;
    peer_acked_state_ = 0;
    rx_needs_ack_ = true;
    assembly_.clear();
}

Session::Session(SessionOptions options, PacketCipher& cipher, DatagramTransport& transport, Clock& clock)
    : opts_(std::move(options)), cipher_(cipher), transport_(transport), clock_(clock), peer_(opts_.peer),
      rto_ms_(opts_.initial_rto_ms > 0 ? opts_.initial_rto_ms : 200) {
    rto_deadline_ms_ = next_tx_ms_ = ack_progress_ms_ = monotonic_now_ms();
    counter_bits_ = opts_.counter_bits;
    if (counter_bits_ == 0 || counter_bits_ > kCounterBits) {
        fatal_ = Status{Code::invalid, 0, "link session: counter_bits must be 1 to " + std::to_string(kCounterBits)};
    } else if (opts_.epochs == nullptr) {
        fatal_ = Status{Code::invalid, 0, "link session: no epoch store, so a restart could send a nonce twice"};
    } else {
        fatal_ = mint_epoch();
    }
    boot_epoch_ = tx_seq_ >> counter_bits_;
}

void Session::notify(Step step, std::uint64_t seq, ChannelId ch, std::uint64_t num, const Endpoint& ep, std::size_t bytes) {
    if (opts_.observer) opts_.observer->seen({step, seq, ch, num, ep, bytes});
}

bool Session::accept_replay(std::uint64_t seq) noexcept {
#ifdef NEXUS_CORE_FAULT_ACCEPT_REPLAY  // planted only in core_link_walk_mut_replay: the model must go red
    return true;
#endif
    if (!has_rx_ || seq > rx_highest_seq_) return true;
    return rx_highest_seq_ - seq < 64 && (rx_replay_mask_ & (std::uint64_t{1} << (rx_highest_seq_ - seq))) == 0;
}

bool Session::is_retired(ChannelId id) const noexcept { return std::find(retired_.begin(), retired_.end(), id) != retired_.end(); }

// A channel ended both ways (closed here, its end read here by the user, drained, every ack through) leaves the map,
// and its id is kept a while so a late copy of its open cannot bring it back (#1082 H-05: the map grew for ever). A
// user that never reads the end keeps its channel, so no user is told not_found where it would have read closed.
void Session::prune_retired() {
    for (auto it = channels_.begin(); it != channels_.end();) {
        const Channel& ch = it->second;
        const bool done = ch.local_closed && ch.close_acked && buf_rem(ch.tx_buf, ch.tx_buf_head) == 0 && ch.eof_read &&
                          ch.rx_contiguous >= ch.rx_eof_offset && buf_rem(ch.rx_ready, ch.rx_ready_head) == 0 && !ch.ack_dirty;
        if (!done) { ++it; continue; }
        if (retired_.size() >= kMaxRetiredChannels) retired_.pop_front();
        retired_.push_back(ch.id);
        it = channels_.erase(it);
    }
}

Status Session::open_channel(const std::string& name, ChannelId& out_id) {
    out_id = 0;
    if (name.empty() || name.size() > kMaxChannelNameBytes) return Status{Code::invalid, 0, "invalid channel name"};
    if (next_channel_num_ >= 0x7FFFFFFFu) return Status{Code::nonce_exhausted, 0, "channel id space used up"};  // #1082 H-05
    bool idle = !has_pending_tx();
    ChannelId id = (opts_.role == Role::client) ? (++next_channel_num_ * 2u - 1u) : (++next_channel_num_ * 2u);
    if (channels_.count(id) != 0 || is_retired(id)) return Status{Code::nonce_exhausted, 0, "channel id in use"};
    Channel ch;
    ch.id = id; ch.name = name; ch.open_local = true; ch.open_state = ++tx_state_num_;
    channels_.emplace(id, std::move(ch));
    out_id = id;
    std::int64_t now = monotonic_now_ms(); if (idle) ack_progress_ms_ = now; next_tx_ms_ = std::min(next_tx_ms_, now);
    notify(Step::open, tx_seq_, id, tx_state_num_, peer_, name.size());
    return Status{};
}

Status Session::write_channel(ChannelId id, const void* data, std::size_t size) {
    auto it = channels_.find(id);
    if (it == channels_.end()) return Status{Code::not_found, 0, "no such channel"};
    Channel& ch = it->second;
    if (!ch.open_local || ch.local_closed) return Status{Code::closed, 0, "channel closed"};
    if (!data && size > 0) return Status{Code::invalid, 0, "null data"};
    if (size == 0) return Status{};
    std::size_t pend = buf_rem(ch.tx_buf, ch.tx_buf_head);
    if (size > opts_.tx_queue_limit || pend > opts_.tx_queue_limit - size) return Status{Code::busy, 0, "tx queue full"};
    bool idle = !has_pending_tx();
    if (ch.tx_buf_head > 0 && ch.tx_buf.size() + size > ch.tx_buf.capacity()) compact_buf(ch.tx_buf, ch.tx_buf_head);
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    ch.tx_buf.insert(ch.tx_buf.end(), bytes, bytes + size);
    ++tx_state_num_;
    std::int64_t now = monotonic_now_ms(); if (idle) ack_progress_ms_ = now; next_tx_ms_ = std::min(next_tx_ms_, now);
    return Status{};
}

Status Session::read_channel(ChannelId id, void* data, std::size_t capacity, std::size_t& out_got) {
    out_got = 0;
    auto it = channels_.find(id);
    if (it == channels_.end()) return Status{Code::not_found, 0, "no such channel"};
    if (!data && capacity > 0) return Status{Code::invalid, 0, "null buffer"};
    Channel& ch = it->second;
    std::size_t avail = buf_rem(ch.rx_ready, ch.rx_ready_head);
    if (avail == 0 && ch.rx_eof_seen && ch.rx_contiguous >= ch.rx_eof_offset) {
        ch.eof_read = true;  // the user has seen the end: the channel may now retire
        return Status{Code::closed, 0, "eof"};
    }
    if (avail == 0) return Status{};
    std::size_t take = std::min(capacity, avail);
    if (take > 0) {
        std::memcpy(data, ch.rx_ready.data() + ch.rx_ready_head, take); ch.rx_ready_head += take;
        if (ch.rx_ready_head == ch.rx_ready.size()) { ch.rx_ready_head = 0; ch.rx_ready.clear(); }
        out_got = take; ch.ack_dirty = true;
        const std::size_t rem_rx = buf_rem(ch.rx_ready, ch.rx_ready_head);
        if ((ch.ack_sent_window == 0 && opts_.rx_window_bytes > rem_rx) ||
            (rem_rx <= opts_.rx_window_bytes / 2 && rem_rx + take > opts_.rx_window_bytes / 2)) {
            ch.ack_sent = false; next_tx_ms_ = std::min(next_tx_ms_, monotonic_now_ms());
        }
    }
    return Status{};
}

Status Session::read_channel_string(ChannelId id, std::size_t max_bytes, std::string& out) {
    out.assign(max_bytes, '\0');
    std::size_t got = 0;
    Status st = read_channel(id, out.empty() ? nullptr : out.data(), max_bytes, got);
    out.resize(got);
    return st;
}

Status Session::close_channel(ChannelId id) {
    auto it = channels_.find(id);
    if (it == channels_.end()) return Status{Code::not_found, 0, "no such channel"};
    Channel& ch = it->second;
    if (!ch.local_closed) {
        bool idle = !has_pending_tx();
        ch.local_closed = true; ch.close_sent = false; ch.close_acked = false; ch.close_state = ++tx_state_num_;
        std::int64_t now = monotonic_now_ms();
        if (idle) ack_progress_ms_ = now;
        next_tx_ms_ = std::min(next_tx_ms_, now);
        notify(Step::close, tx_seq_, id, ch.close_state, peer_, 0);
    }
    return Status{};
}

std::vector<ChannelId> Session::channels() const {
    std::vector<ChannelId> ids;
    ids.reserve(channels_.size());
    for (const auto& kv : channels_) ids.push_back(kv.first);
    return ids;
}

bool Session::channel_status(ChannelId id, ChannelStatus& out) const {
    auto it = channels_.find(id);
    if (it == channels_.end()) return false;
    const Channel& ch = it->second;
    std::size_t rx_avail = buf_rem(ch.rx_ready, ch.rx_ready_head);
    out = {ch.id, ch.name, ch.open_local, ch.local_closed,
           ch.rx_eof_seen && ch.rx_contiguous >= ch.rx_eof_offset && rx_avail == 0, rx_avail, buf_rem(ch.tx_buf, ch.tx_buf_head)};
    return true;
}

Status Session::process_packet(const Endpoint& from, const std::vector<std::uint8_t>& raw) {
    if (cipher_.key_size() != kAes256KeyBytes) return Status{Code::invalid, 0, "post-quantum 256-bit cipher required"};
    std::uint64_t direction_seq = 0;
    if (!cipher_.open(raw.data(), raw.size(), direction_seq, rx_plain_).ok()) {
        ++auth_drops_; notify(Step::auth_drop, 0, 0, 0, from, raw.size()); return Status{};
    }
    std::uint64_t seq = direction_seq & kSeqMask;
    if ((direction_seq & kDirBit) != peer_dir_bit(opts_.role)) {
        ++auth_drops_; notify(Step::auth_drop, seq, 0, 0, from, raw.size()); return Status{};
    }
    // The epoch first, then the window: a packet of an epoch this side has not taken in this run is taken only above
    // the floor kept on disk (a restart's replay never is), and a fresh run nudges the sender of a stale one, so a live
    // peer learns of the restart and moves to a new epoch instead of being dropped for ever.
    const std::uint64_t epoch = seq >> counter_bits_;
    const bool new_epoch = !has_rx_ || epoch != (rx_highest_seq_ >> counter_bits_);
#ifdef NEXUS_CORE_FAULT_NO_FLOOR  // planted only in core_link_epoch_walk_mut_nofloor: the old code, a fresh run takes all
    const bool stale = has_rx_ && new_epoch && epoch < (rx_highest_seq_ >> counter_bits_);
#else
    const bool stale = new_epoch && epoch <= opts_.epochs->peer_floor();
#endif
    if (stale) {
        ++replay_drops_;
        notify(Step::replay_drop, seq, 0, 0, from, raw.size());
#ifndef NEXUS_CORE_FAULT_NO_NUDGE  // planted only in core_link_epoch_walk_mut_nonudge: a fresh run says nothing
        if (!has_rx_ && from.valid() && transport_.can_send_to(from)) nudge_to_ = from;
#endif
        return Status{};
    }
    if (!new_epoch && !accept_replay(seq)) {
        ++replay_drops_; notify(Step::replay_drop, seq, 0, 0, from, raw.size()); return Status{};
    }
    DecodedFragment frag;
    if (!parse_fragment_frame(rx_plain_.data(), rx_plain_.size(), frag).ok()) {
        ++auth_drops_; notify(Step::auth_drop, seq, 0, 0, from, raw.size()); return Status{};
    }
    if (new_epoch) {
        if (Status fs = opts_.epochs->raise_peer_floor(epoch); !fs.ok()) return fs;
        has_rx_ = true; rx_highest_seq_ = seq; rx_replay_mask_ = 1ULL; assembly_.clear();
    } else if (seq > rx_highest_seq_) {
        std::uint64_t shift = seq - rx_highest_seq_;
        rx_replay_mask_ = (shift >= 64) ? 1ULL : ((rx_replay_mask_ << shift) | 1ULL);
        rx_highest_seq_ = seq;
    } else rx_replay_mask_ |= (std::uint64_t{1} << (rx_highest_seq_ - seq));

    std::int64_t now = monotonic_now_ms(); last_rx_ms_ = now;
    if (in_outage_) {
        in_outage_ = false; rto_ms_ = opts_.initial_rto_ms; next_tx_ms_ = now;
        for (auto& kv : channels_) if (kv.second.rto_deadline_ms > now) kv.second.rto_deadline_ms = now;
        notify(Step::outage_resume, seq, 0, 0, from, 0);
    }
    peer_timestamp_ms_ = frag.timestamp_ms; has_peer_timestamp_ = true;
    if (last_tx_ms_ >= 0 && frag.timestamp_reply_ms != 0) {
        std::uint16_t s16 = static_cast<std::uint16_t>(static_cast<std::uint16_t>(now & 0xFFFF) - frag.timestamp_reply_ms);
        if (s16 < 30000) {
            srtt_ms_ = (srtt_ms_ == 0) ? static_cast<std::int64_t>(s16) : ((srtt_ms_ * 7 + static_cast<std::int64_t>(s16)) / 8);
            std::int64_t lo = opts_.initial_rto_ms > 0 ? opts_.initial_rto_ms : 200;
            rto_ms_ = std::clamp(srtt_ms_ * 2 + 50, lo, std::max(lo, opts_.max_rto_ms));
        }
    }
    if (from.valid() && transport_.can_send_to(from) && from != peer_ && (!peer_.valid() || seq >= last_roam_seq_)) {
        bool had = peer_.valid();
        peer_ = from; last_roam_seq_ = seq;
        if (had) { ++roams_; rx_needs_ack_ = true; notify(Step::roam, seq, 0, 0, from, 0); }
    }
    notify(Step::rx, seq, 0, 0, from, raw.size());
    bool complete = false;
    if (!assembly_.feed(frag, complete, rx_msg_).ok() || !complete) return Status{};
    return decode_instruction(rx_msg_.data(), rx_msg_.size(), rx_inst_).ok() ? apply_instruction(rx_inst_) : Status{};
}

Status Session::apply_instruction(const WireInstruction& inst) {
    // The sender's boot epoch: a new one is a new incarnation of the peer (only its packets get past the epoch check
    // once one of them has, since its epochs are all above the old incarnation's).
    if (inst.chaff.size() == 12 && std::memcmp(inst.chaff.data(), "NXEP", 4) == 0) {
        std::uint64_t ep = 0;
        for (int i = 0; i < 8; ++i) ep = (ep << 8) | inst.chaff[4 + i];
        if (ep != 0 && ep != peer_boot_epoch_) {
            const bool restarted = peer_boot_epoch_ != 0;
            peer_boot_epoch_ = ep;
            if (restarted) {
                peer_restarted();
                if (Status ms = mint_epoch(); !ms.ok()) return ms;
            }
        }
    }
    bool ack_adv = inst.ack_num > peer_acked_state_;
    if (ack_adv) { peer_acked_state_ = inst.ack_num; ack_progress_ms_ = monotonic_now_ms(); }
    for (auto& kv : channels_) {
        Channel& ch = kv.second;
        if (!ch.open_acked && ch.open_sent && ch.open_state > 0 && peer_acked_state_ >= ch.open_state) ch.open_acked = true;
        if (ch.local_closed && ch.close_sent && !ch.close_acked && buf_rem(ch.tx_buf, ch.tx_buf_head) == 0 && ch.close_state > 0 && peer_acked_state_ >= ch.close_state) ch.close_acked = true;
        std::size_t readable = buf_rem(ch.rx_ready, ch.rx_ready_head);
        std::uint32_t cur_avail = opts_.rx_window_bytes > readable ? static_cast<std::uint32_t>(opts_.rx_window_bytes - readable) : 0u;
        if (ch.ack_dirty && ch.ack_sent && ch.ack_state > 0 && peer_acked_state_ >= ch.ack_state &&
            ch.ack_sent_offset == ch.rx_contiguous && ch.ack_sent_eof == ch.rx_eof_seen && ch.ack_sent_window == cur_avail) ch.ack_dirty = false;
    }
    if (inst.new_num > rx_state_num_) rx_state_num_ = inst.new_num;
    if (!inst.diff.empty() && detail::decode_diff_cached(inst.diff.data(), inst.diff.size(), rx_diff_, chunk_stash_).ok()) { Status s = apply_diff(rx_diff_, inst.new_num); if (!s.ok()) return s; }
    if (ack_adv) {
        std::int64_t base = std::max<std::int64_t>(opts_.initial_rto_ms > 0 ? opts_.initial_rto_ms : 200, srtt_ms_ * 2 + 50);
        rto_ms_ = std::min(rto_ms_, std::min(base, opts_.max_rto_ms));
    }
    prune_retired();
    return Status{};
}

Status Session::apply_diff(const WireDiff& diff, std::uint64_t pkt_state) {
    if (!diff.opens.empty() || !diff.chunks.empty() || !diff.closes.empty()) rx_needs_ack_ = true;
    for (const auto& op : diff.opens) {
        if (op.id == 0 || op.name.empty() || op.name.size() > kMaxChannelNameBytes || channels_.count(op.id) || is_retired(op.id)) continue;
        if (!opts_.peer_channels.empty()) {
            bool may = std::find(opts_.peer_channels.begin(), opts_.peer_channels.end(), op.name) != opts_.peer_channels.end();
            // This side may have opened one of the same name at the same moment: that is another id's parity.
            for (const auto& kv : channels_) may = may && !(kv.second.name == op.name && (kv.first & 1u) == (op.id & 1u));
            if (!may) return Status{Code::protocol, 0, "the peer opened a channel it may not"};
        }
        Channel ch;
        ch.id = op.id; ch.name = op.name;
        ch.open_local = ch.open_sent = ch.open_acked = ch.close_sent = ch.close_acked = true;
        channels_.emplace(op.id, std::move(ch));
        notify(Step::open, rx_highest_seq_, op.id, rx_state_num_, peer_, op.name.size());
    }
    for (const auto& chunk : diff.chunks) {
        auto it = channels_.find(chunk.id);
        if (it == channels_.end() || chunk.data.empty() || chunk.data.size() > opts_.rx_window_bytes) continue;
        Channel& ch = it->second;
        std::uint64_t end = chunk.offset + chunk.data.size();
        if (end < chunk.offset) continue;
        if (end <= ch.rx_contiguous) { ch.ack_dirty = true; continue; }
        if (end - ch.rx_contiguous > opts_.rx_window_bytes) continue;
        auto append_slice = [&](std::uint64_t off, const std::vector<std::uint8_t>& buf) -> std::size_t {
            std::size_t skip = static_cast<std::size_t>(ch.rx_contiguous - off), gain = buf.size() - skip;
            std::size_t readable = buf_rem(ch.rx_ready, ch.rx_ready_head);
            if (gain > opts_.rx_window_bytes || readable > opts_.rx_window_bytes - gain) return 0;
            if (ch.rx_ready_head > 0 && ch.rx_ready.size() + gain > ch.rx_ready.capacity()) compact_buf(ch.rx_ready, ch.rx_ready_head);
            ch.rx_ready.insert(ch.rx_ready.end(), buf.begin() + static_cast<std::ptrdiff_t>(skip), buf.end());
            ch.rx_contiguous = off + buf.size();
            return gain;
        };
        if (chunk.offset <= ch.rx_contiguous) {
            std::size_t gained = append_slice(chunk.offset, chunk.data);
            if (gained == 0) continue;
            while (!ch.rx_ooo.empty()) {
                auto oit = ch.rx_ooo.begin();
                if (oit->first <= ch.rx_contiguous && oit->second.size() <= ch.rx_contiguous - oit->first) { ch.rx_ooo.erase(oit); continue; }
                if (oit->first > ch.rx_contiguous) break;
                std::size_t g = append_slice(oit->first, oit->second);
                if (g == 0) break;
                gained += g; ch.rx_ooo.erase(oit);
            }
            ch.ack_dirty = true; ch.ack_state = ++tx_state_num_;
            notify(Step::deliver, rx_highest_seq_, ch.id, ch.rx_contiguous, peer_, gained);
        } else if (ch.rx_ooo.size() < kMaxOooChunks) {
            auto ex = ch.rx_ooo.find(chunk.offset);
            if (ex == ch.rx_ooo.end() || ex->second.size() < chunk.data.size()) {
                ch.rx_ooo[chunk.offset] = chunk.data; ch.ack_ooo = true;
            }
            ch.ack_dirty = true;
        }
    }
    for (const auto& cl : diff.closes) {
        auto it = channels_.find(cl.id);
        if (it == channels_.end()) continue;
        it->second.rx_eof_seen = true;
        it->second.rx_eof_offset = std::max(it->second.rx_eof_offset, cl.eof_offset);
        it->second.ack_dirty = true; it->second.ack_state = ++tx_state_num_;
        notify(Step::close, rx_highest_seq_, cl.id, it->second.rx_eof_offset, peer_, 0);
    }
    for (const auto& ack : diff.acks) {
        auto it = channels_.find(ack.id);
        if (it == channels_.end()) continue;
        Channel& ch = it->second;
        ch.open_acked = true;
        // The window from the newest instruction only (#1082, Stella's finding): a reordered older ack must not shut
        // a window a newer one opened. The same instruction may still move it when it acks data or opens it wider.
        if (pkt_state > ch.peer_window_state ||
            (pkt_state == ch.peer_window_state && (ack.received > ch.tx_base_offset || ack.window >= ch.peer_window))) {
            ch.peer_window = ack.window;
            ch.peer_window_state = pkt_state;
        }
        if (ack.received > ch.tx_base_offset) {
            std::size_t pend = buf_rem(ch.tx_buf, ch.tx_buf_head);
            std::uint64_t trim = std::min<std::uint64_t>(ack.received - ch.tx_base_offset, pend);
            ch.tx_buf_head += static_cast<std::size_t>(trim);
            if (ch.tx_buf_head == ch.tx_buf.size()) { ch.tx_buf_head = 0; ch.tx_buf.clear(); }
            ch.tx_base_offset += trim;
            if (ch.tx_send_cursor < ch.tx_base_offset) ch.tx_send_cursor = ch.tx_base_offset;
            ch.dup_ack_base = ch.tx_base_offset; ch.dup_ack_count = 0; ch.fast_retransmit = false;
            rto_ms_ = opts_.initial_rto_ms > 0 ? opts_.initial_rto_ms : 200;
            std::int64_t snow = monotonic_now_ms();
            ack_progress_ms_ = snow;
            rto_deadline_ms_ = (snow > 0 && rto_ms_ > std::numeric_limits<std::int64_t>::max() - snow) ? std::numeric_limits<std::int64_t>::max() : (snow + rto_ms_);
            const std::size_t rem_tx = buf_rem(ch.tx_buf, ch.tx_buf_head);
            ch.rto_deadline_ms = rem_tx == 0 ? -1 : rto_deadline_ms_;
            if (ch.tx_send_cursor < ch.tx_base_offset + rem_tx) next_tx_ms_ = snow;
        } else if (ack.received == ch.tx_base_offset && buf_rem(ch.tx_buf, ch.tx_buf_head) > 0 && ch.tx_send_cursor > ch.tx_base_offset) {
            if (ch.dup_ack_base != ack.received) { ch.dup_ack_base = ack.received; ch.dup_ack_count = 1; }
            else if (++ch.dup_ack_count >= 2) {
                ch.fast_retransmit = true; ch.dup_ack_count = 0; next_tx_ms_ = std::min(next_tx_ms_, monotonic_now_ms());
            }
        }
        if (ch.local_closed && ch.close_sent && buf_rem(ch.tx_buf, ch.tx_buf_head) == 0 && ack.received >= ch.tx_base_offset &&
            ch.close_state > 0 && peer_acked_state_ >= ch.close_state) ch.close_acked = true;
    }
    return Status{};
}

bool Session::has_pending_tx() const noexcept {
    for (const auto& kv : channels_) {
        const Channel& ch = kv.second;
        if (!ch.open_acked || buf_rem(ch.tx_buf, ch.tx_buf_head) > 0 || (ch.local_closed && !ch.close_acked) || ch.ack_dirty) return true;
    }
    return false;
}

Status Session::transmit(std::int64_t now, bool heartbeat_only, const Endpoint& to) {
    if (cipher_.key_size() != kAes256KeyBytes) return Status{Code::invalid, 0, "post-quantum 256-bit cipher required"};
    if (!to.valid()) return Status{};
    if (tx_seq_ >= kMaxSafeSeq) return Status{Code::nonce_exhausted, 0, "tx sequence limit reached"};
    for (auto& c : tx_diff_.chunks) if (c.data.capacity() > 0) chunk_stash_.push_back(std::move(c.data));
    tx_diff_.opens.clear(); tx_diff_.chunks.clear(); tx_diff_.closes.clear(); tx_diff_.acks.clear();
    bool sent_payload = false, omitted = false;
    auto add_ms = [](std::int64_t base, std::int64_t delta) noexcept {
        return (base > 0 && delta > std::numeric_limits<std::int64_t>::max() - base) ? std::numeric_limits<std::int64_t>::max() : (base + delta);
    };
    if (!heartbeat_only && !channels_.empty()) {
        bool bumped = false;
        auto ensure_fresh = [&]() -> std::uint64_t { if (!bumped) { ++tx_state_num_; bumped = true; } return tx_state_num_; };
        std::size_t budget = opts_.max_diff_bytes > 0 ? opts_.max_diff_bytes : 4096;
        tx_ids_.clear(); for (const auto& kv : channels_) tx_ids_.push_back(kv.first);
        // Controls before data (#1082 C-04), round-robin from the first one the last instruction had no room for, so
        // none waits behind the channels before it; one left out now keeps the pacing timer, not the RTO, running.
        const std::size_t n_ctl = tx_ids_.size();
        std::size_t next_ctl = ctl_rr_cursor_ % n_ctl;
        auto leave_out = [&](std::size_t idx) { if (!omitted) { omitted = true; next_ctl = idx; } };
        for (std::size_t step = 0; step < n_ctl; ++step) {
            const std::size_t idx = (ctl_rr_cursor_ + step) % n_ctl;
            Channel& ch = channels_.at(tx_ids_[idx]);
            bool opened_this_tick = false;
            if (!ch.open_acked) {
                if (budget >= ch.name.size() + 16) {
                    ch.open_state = ensure_fresh(); ch.open_sent = true; sent_payload = true;
                    if (ch.rto_deadline_ms < 0) ch.rto_deadline_ms = add_ms(now, rto_ms_);
                    tx_diff_.opens.push_back({ch.id, ch.name}); opened_this_tick = true; budget -= ch.name.size() + 16;
                } else { ch.open_sent = false; ch.open_state = 0; leave_out(idx); }
            }
            const bool can_close = ch.open_acked || opened_this_tick;
            const bool close_ready = ch.local_closed && !ch.close_acked && buf_rem(ch.tx_buf, ch.tx_buf_head) == 0 && can_close;
            if (close_ready && budget >= 24) {
                ch.close_state = ensure_fresh(); ch.close_sent = true; sent_payload = true;
                if (ch.rto_deadline_ms < 0) ch.rto_deadline_ms = add_ms(now, rto_ms_);
                tx_diff_.closes.push_back({ch.id, ch.tx_base_offset}); budget -= 24;
            } else if (ch.local_closed && !ch.close_acked) {
                ch.close_sent = false; ch.close_state = 0;
                if (close_ready) leave_out(idx);
            }
            std::size_t readable = buf_rem(ch.rx_ready, ch.rx_ready_head);
            std::uint32_t avail = opts_.rx_window_bytes > readable ? static_cast<std::uint32_t>(opts_.rx_window_bytes - readable) : 0u;
            const bool ack_changed = !ch.ack_sent || ch.ack_sent_offset != ch.rx_contiguous || ch.ack_sent_eof != ch.rx_eof_seen || (ch.ack_sent_window == 0 && avail > 0);
            const bool ack_due = ch.ack_tx_ms < 0 || (now >= ch.ack_tx_ms && static_cast<std::uint64_t>(now) - static_cast<std::uint64_t>(ch.ack_tx_ms) >= 25);
            const bool ack_ready = ch.ack_dirty && (ack_changed || ch.ack_ooo || ack_due);
            if (ack_ready && budget >= 24) {
                ch.ack_state = ensure_fresh(); ch.ack_sent = true; ch.ack_ooo = false; ch.ack_tx_ms = now;
                if (ch.rto_deadline_ms < 0) ch.rto_deadline_ms = add_ms(now, rto_ms_);
                ch.ack_sent_offset = ch.rx_contiguous; ch.ack_sent_eof = ch.rx_eof_seen; ch.ack_sent_window = avail;
                tx_diff_.acks.push_back({ch.id, ch.rx_contiguous, avail}); budget -= 24;
            } else if (ch.ack_dirty) {
                ch.ack_state = 0;
                if (ack_ready) leave_out(idx);
            }
        }
        ctl_rr_cursor_ = omitted ? next_ctl : 0;
        auto ch_limit = [](const Channel& c) noexcept { return std::min(c.tx_base_offset + buf_rem(c.tx_buf, c.tx_buf_head), c.tx_base_offset + c.peer_window); };
        auto emit_chunk = [&](Channel& ch, std::uint64_t offset, std::size_t cap) {
            ensure_fresh(); sent_payload = true;
            std::size_t rel = static_cast<std::size_t>(offset - ch.tx_base_offset) + ch.tx_buf_head;
            std::vector<std::uint8_t> d;
            if (!chunk_stash_.empty()) { d = std::move(chunk_stash_.back()); chunk_stash_.pop_back(); }
            d.assign(ch.tx_buf.begin() + static_cast<std::ptrdiff_t>(rel), ch.tx_buf.begin() + static_cast<std::ptrdiff_t>(rel + cap));
            tx_diff_.chunks.push_back({ch.id, offset, std::move(d)});
            budget -= (cap + 24);
        };
        const std::size_t n_ids = tx_ids_.size();
        for (std::size_t step = 0; step < n_ids && budget > 32; ++step) {
            std::size_t idx = (tx_rr_cursor_ + step) % n_ids; Channel& ch = channels_.at(tx_ids_[idx]);
            std::size_t rem_tx = buf_rem(ch.tx_buf, ch.tx_buf_head);
            if (ch.fast_retransmit && rem_tx > 0 && ch.peer_window > 0) {
                std::size_t cap = std::min<std::size_t>(budget - 24, std::min<std::size_t>(rem_tx, ch.peer_window));
                if (cap > 0) {
                    ch.fast_retransmit = false;
                    emit_chunk(ch, ch.tx_base_offset, cap);
                    ch.tx_send_cursor = std::max(ch.tx_send_cursor, ch.tx_base_offset + cap);
                    tx_rr_cursor_ = (idx + 1) % n_ids;
                }
            }
        }
        const std::size_t small_start = tx_rr_cursor_ % n_ids;
        std::size_t small_budget = budget / 2;
        for (std::size_t step = 0; step < n_ids && budget > 32 && small_budget > 32; ++step) {
            std::size_t idx = (small_start + step) % n_ids; Channel& ch = channels_.at(tx_ids_[idx]);
            std::uint64_t limit = ch_limit(ch), avail = ch.tx_send_cursor < limit ? (limit - ch.tx_send_cursor) : 0;
            if (avail > 0 && avail <= 512 && avail + 24 <= small_budget && avail + 24 <= budget) {
                if (ch.rto_deadline_ms < 0 || ch.tx_send_cursor == ch.tx_base_offset) ch.rto_deadline_ms = add_ms(now, rto_ms_);
                emit_chunk(ch, ch.tx_send_cursor, static_cast<std::size_t>(avail));
                ch.tx_send_cursor += avail; small_budget -= (static_cast<std::size_t>(avail) + 24); tx_rr_cursor_ = (idx + 1) % n_ids;
            }
        }
        const std::size_t bulk_start = tx_rr_cursor_ % n_ids;
        for (std::size_t step = 0; step < n_ids && budget > 32; ++step) {
            std::size_t idx = (bulk_start + step) % n_ids; Channel& ch = channels_.at(tx_ids_[idx]);
            std::uint64_t limit = ch_limit(ch);
            std::size_t cap = ch.tx_send_cursor < limit ? std::min<std::size_t>(budget - 24, static_cast<std::size_t>(limit - ch.tx_send_cursor)) : 0;
            if (cap > 0) {
                if (ch.rto_deadline_ms < 0 || ch.tx_send_cursor == ch.tx_base_offset) ch.rto_deadline_ms = add_ms(now, rto_ms_);
                emit_chunk(ch, ch.tx_send_cursor, cap);
                ch.tx_send_cursor += cap; tx_rr_cursor_ = (idx + 1) % n_ids;
            }
        }
    }
    tx_inst_.protocol_version = kProtocolVersion; tx_inst_.old_num = peer_acked_state_; tx_inst_.new_num = tx_state_num_; tx_inst_.ack_num = rx_state_num_; tx_inst_.throwaway_num = peer_acked_state_; tx_inst_.diff.clear();
    // A restart nudge carries no channel opens. Advertising the state of a
    // lost direct transmission here lets a returning peer acknowledge an
    // OPEN it never received, stranding the first channel after a route change.
    if (heartbeat_only) tx_inst_.new_num = peer_acked_state_;
    tx_inst_.chaff = {'N', 'X', 'E', 'P', 0, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) tx_inst_.chaff[4 + i] = static_cast<std::uint8_t>((boot_epoch_ >> ((7 - i) * 8)) & 0xFFu);
    if (!tx_diff_.empty()) { Status s = encode_diff(tx_diff_, tx_inst_.diff); if (!s.ok()) return s; }
    if (Status eis = encode_instruction(tx_inst_, tx_payload_); !eis.ok()) return eis;
    std::uint16_t ts16 = static_cast<std::uint16_t>(now & 0xFFFF);
    if (ts16 == 0) ts16 = 1;
    Status sfs = detail::slice_fragments_cached(next_fragment_id_++, ts16, has_peer_timestamp_ ? peer_timestamp_ms_ : 0,
                                                tx_payload_, opts_.max_fragment_payload, tx_frames_, tx_frame_pool_);
    if (!sfs.ok()) return sfs;
    std::uint64_t dir = role_dir_bit(opts_.role);
    const std::uint64_t counter_mask = (std::uint64_t{1} << counter_bits_) - 1;
    for (const auto& frame : tx_frames_) {
        if ((tx_seq_ & counter_mask) == counter_mask) {  // this epoch's counter is used up: a new epoch, never a wrap
            if (Status ms = mint_epoch(); !ms.ok()) return ms;
        }
        if (tx_seq_ >= kMaxSafeSeq) return Status{Code::nonce_exhausted, 0, "tx sequence limit reached"};
        std::uint64_t seq = ++tx_seq_;
        Status ss = cipher_.seal(dir | seq, frame.data(), frame.size(), tx_pkt_); if (!ss.ok()) return ss;
        Status ds = transport_.send(to, tx_pkt_.data(), tx_pkt_.size());
        if (ds.code == Code::busy) break;
        if (!ds.ok()) return ds;
        notify(Step::tx, seq, 0, tx_state_num_, to, tx_pkt_.size());
    }
    last_tx_ms_ = now;
    bool more = omitted;
    for (const auto& kv : channels_) {
        const Channel& ch = kv.second;
        if (ch.fast_retransmit || ch.tx_send_cursor < std::min(ch.tx_base_offset + buf_rem(ch.tx_buf, ch.tx_buf_head), ch.tx_base_offset + ch.peer_window)) { more = true; break; }
    }
    if (sent_payload || rto_deadline_ms_ <= now) rto_deadline_ms_ = add_ms(now, rto_ms_);
    if (more) next_tx_ms_ = add_ms(now, std::max<std::int64_t>(0, opts_.pacing_ms));
    else if (has_pending_tx()) next_tx_ms_ = rto_deadline_ms_;
    else next_tx_ms_ = add_ms(now, opts_.heartbeat_ms > 0 ? opts_.heartbeat_ms : 2500);
    return Status{};
}

Status Session::tick() {
    if (!fatal_.ok()) return fatal_;
    if (cipher_.key_size() != kAes256KeyBytes) return Status{Code::invalid, 0, "post-quantum 256-bit cipher required"};
    std::uint64_t pre_rx = rx_state_num_;
    rx_needs_ack_ = false;
    Endpoint from; bool got = false;
    for (std::size_t i = 0; i < kMaxRxPacketsPerTick; ++i) {
        Status rs = transport_.receive(from, rx_pkt_, got); if (rs.code == Code::busy) break; if (!rs.ok()) return rs; if (!got) break;
        Status ps = process_packet(from, rx_pkt_); if (!ps.ok()) return ps;
    }
    prune_retired();  // a channel whose user read its end since the last instruction
    std::int64_t now = monotonic_now_ms();
    auto elapsed_ok = [](std::int64_t cur, std::int64_t prev, std::int64_t thr) -> bool {
        return thr > 0 && cur >= prev && static_cast<std::uint64_t>(cur) - static_cast<std::uint64_t>(prev) >= static_cast<std::uint64_t>(thr);
    };
    if (has_rx_ && last_rx_ms_ >= 0 && !in_outage_ && elapsed_ok(now, last_rx_ms_, opts_.outage_threshold_ms)) {
        in_outage_ = true;
        notify(Step::outage_enter, tx_seq_, 0, 0, peer_, 0);
    }
    if (nudge_to_.valid()) {  // a heartbeat to the sender of a stale packet, at most one an RTO
        const Endpoint to = nudge_to_;
        nudge_to_ = Endpoint{};
        if (!has_rx_ && (last_nudge_ms_ < 0 || now - last_nudge_ms_ >= (opts_.initial_rto_ms > 0 ? opts_.initial_rto_ms : 200))) {
            last_nudge_ms_ = now;
            if (Status ns = transmit(now, true, to); !ns.ok()) return ns;
        }
    }
    if (!peer_.valid()) return Status{};
    auto add_ms = [](std::int64_t base, std::int64_t delta) noexcept {
        return (base > 0 && delta > std::numeric_limits<std::int64_t>::max() - base) ? std::numeric_limits<std::int64_t>::max() : (base + delta);
    };
    bool rx_needs_ack = (rx_state_num_ != pre_rx) || rx_needs_ack_, rto_fired = false;
    for (auto& kv : channels_) {
        Channel& ch = kv.second;
        bool ch_pend = !ch.open_acked || buf_rem(ch.tx_buf, ch.tx_buf_head) > 0 || (ch.local_closed && !ch.close_acked) || ch.ack_dirty;
        if (!ch_pend) { ch.rto_deadline_ms = -1; continue; }
        if (ch.rto_deadline_ms >= 0 && now >= ch.rto_deadline_ms) {
            rto_fired = true;
            if (ch.tx_send_cursor > ch.tx_base_offset && !ch.fast_retransmit) ch.tx_send_cursor = ch.tx_base_offset;
            ch.rto_deadline_ms = add_ms(now, rto_ms_);
        }
    }
    if (rto_fired && now >= rto_deadline_ms_) {
        const std::int64_t doubled = (rto_ms_ > std::numeric_limits<std::int64_t>::max() / 2) ? std::numeric_limits<std::int64_t>::max() : (rto_ms_ * 2);
        rto_ms_ = std::min(opts_.max_rto_ms > 0 ? opts_.max_rto_ms : 3000, std::max<std::int64_t>(opts_.initial_rto_ms, doubled));
        rto_deadline_ms_ = add_ms(now, rto_ms_);
    }
    bool hb_due = opts_.heartbeat_ms > 0 && (last_tx_ms_ < 0 ? has_rx_ : elapsed_ok(now, last_tx_ms_, opts_.heartbeat_ms));
    if (rx_needs_ack || rto_fired || (has_pending_tx() && now >= next_tx_ms_)) return transmit(now, false, peer_);
    if (hb_due) return transmit(now, !has_pending_tx(), peer_);
    return Status{};
}

}  // namespace nexus::core::link
